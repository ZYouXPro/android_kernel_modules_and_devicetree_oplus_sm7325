// SPDX-License-Identifier: GPL-2.0
/*
 * walle_sched_opt.ko - SM7325 (OPPO K9s / Walle) CPU/Scheduler/Binder
 * optimizations using standard Android Vendor Hooks (zero vmlinux/KMI changes).
 *
 * Sole owner of android_rvh_uclamp_eff_get:
 *  - Inherits Binder UX uclamp_min via WALLE_BINDER_UX_TAG ("WALLUX")
 *    on android_oem_data1[5], matching oplus_bsp_sched_assist.ko.
 *  - Caps default RT task uclamp_min (stock 1024 -> 256) to keep light RT
 *    workloads off Prime CPU7 while respecting explicit userspace uclamp.
 *  - Caps fresh non-UX task initial util_avg to keep workers on Silver.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/atomic.h>
#include <trace/hooks/sched.h>
#include <trace/hooks/binder.h>

#define WALLE_BINDER_UX_MASK   0xFFFFFFFFFFFF0000ULL
#define WALLE_BINDER_UX_TAG    0x57414C4C55580000ULL  /* "WALLUX\0\0" */
#define OEM_SLOT               5

#define UCLAMP_BUCKET_DELTA_VAL DIV_ROUND_CLOSEST(SCHED_CAPACITY_SCALE, UCLAMP_BUCKETS)

static int opt_enable = 1;
static unsigned int binder_ux_uclamp = 384;   /* Gold cluster mid-freq, avoids Prime spike */
static unsigned int rt_default_uclamp = 256;  /* Walle SM7325 default RT uclamp_min cap */
static unsigned int new_task_util_cap = 128;  /* Keep fresh non-UX worker threads on Silver */

static atomic64_t stat_binder_boost = ATOMIC64_INIT(0);
static atomic64_t stat_binder_uclamp_hit = ATOMIC64_INIT(0);
static atomic64_t stat_rt_uclamp_capped = ATOMIC64_INIT(0);
static atomic64_t stat_new_task_capped = ATOMIC64_INIT(0);

static void vh_binder_set_priority(void *data, struct binder_transaction *t,
				   struct task_struct *task)
{
	unsigned int boost;

	if (!READ_ONCE(opt_enable) || !task)
		return;

	if (rt_task(task) || task->prio < 115) {
		boost = min_t(unsigned int, READ_ONCE(binder_ux_uclamp), 1024U);
		if (boost > 0) {
			WRITE_ONCE(task->android_oem_data1[OEM_SLOT],
				   WALLE_BINDER_UX_TAG | (u64)boost);
			atomic64_inc(&stat_binder_boost);
		}
	}
}

static void vh_binder_restore_priority(void *data, struct binder_transaction *t)
{
	if (current &&
	    (READ_ONCE(current->android_oem_data1[OEM_SLOT]) & WALLE_BINDER_UX_MASK) == WALLE_BINDER_UX_TAG) {
		WRITE_ONCE(current->android_oem_data1[OEM_SLOT], 0);
	}
}

static void rvh_uclamp_eff_get(void *data, struct task_struct *p,
			       enum uclamp_id clamp_id,
			       struct uclamp_se *uc_max,
			       struct uclamp_se *uc_eff, int *ret)
{
	u64 tag;
	unsigned int boost, req, val, bucket, rt_cap;

	if (clamp_id != UCLAMP_MIN || !p || !READ_ONCE(opt_enable))
		return;

	tag = READ_ONCE(p->android_oem_data1[OEM_SLOT]);
	if ((tag & WALLE_BINDER_UX_MASK) == WALLE_BINDER_UX_TAG) {
		boost = (unsigned int)(tag & 0x3FFU);
		req = p->uclamp_req[UCLAMP_MIN].value;
		val = max(boost, req);
		if (uc_max && val > uc_max->value)
			val = uc_max->value;

		bucket = min_t(unsigned int, val / UCLAMP_BUCKET_DELTA_VAL, UCLAMP_BUCKETS - 1);
		uc_eff->value = val;
		uc_eff->bucket_id = bucket;
		uc_eff->active = 0;
		uc_eff->user_defined = 1;
		*ret = 1;
		atomic64_inc(&stat_binder_uclamp_hit);
		return;
	}

	if (rt_task(p) && !p->uclamp_req[UCLAMP_MIN].user_defined) {
		rt_cap = min_t(unsigned int, READ_ONCE(rt_default_uclamp), 1024U);
		if (rt_cap < SCHED_CAPACITY_SCALE) {
			val = rt_cap;
			if (uc_max && val > uc_max->value)
				val = uc_max->value;
			bucket = min_t(unsigned int, val / UCLAMP_BUCKET_DELTA_VAL, UCLAMP_BUCKETS - 1);
			uc_eff->value = val;
			uc_eff->bucket_id = bucket;
			uc_eff->active = 0;
			uc_eff->user_defined = 0;
			*ret = 1;
			atomic64_inc(&stat_rt_uclamp_capped);
		}
	}
}

static void rvh_post_init_entity_util_avg(void *data, struct sched_entity *se)
{
	struct task_struct *p;
	unsigned int cap;

	if (!READ_ONCE(opt_enable) || !se)
		return;
#ifdef CONFIG_FAIR_GROUP_SCHED
	if (se->my_q)
		return;
#endif
	p = container_of(se, struct task_struct, se);
	WRITE_ONCE(p->android_oem_data1[OEM_SLOT], 0);

	if (rt_task(p) || p->prio < 120)
		return;

	cap = READ_ONCE(new_task_util_cap);
	if (cap > 0 && se->avg.util_avg > cap) {
		se->avg.util_avg = cap;
		if (se->avg.runnable_avg > cap)
			se->avg.runnable_avg = cap;
		atomic64_inc(&stat_new_task_capped);
	}
}

/* /proc/walle_sched_opt/status */
static int status_show(struct seq_file *m, void *v)
{
	seq_puts(m, "version=walle-v3\n");
	seq_printf(m, "enable=%d\n", READ_ONCE(opt_enable));
	seq_printf(m, "binder_ux_uclamp=%u\n", READ_ONCE(binder_ux_uclamp));
	seq_printf(m, "rt_default_uclamp=%u\n", READ_ONCE(rt_default_uclamp));
	seq_printf(m, "new_task_util_cap=%u\n", READ_ONCE(new_task_util_cap));
	seq_printf(m, "stat_binder_boost=%lld\n", atomic64_read(&stat_binder_boost));
	seq_printf(m, "stat_binder_uclamp_hit=%lld\n", atomic64_read(&stat_binder_uclamp_hit));
	seq_printf(m, "stat_rt_uclamp_capped=%lld\n", atomic64_read(&stat_rt_uclamp_capped));
	seq_printf(m, "stat_new_task_capped=%lld\n", atomic64_read(&stat_new_task_capped));
	return 0;
}

static int status_open(struct inode *inode, struct file *file)
{
	return single_open(file, status_show, NULL);
}

static ssize_t status_write(struct file *file, const char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	char kbuf[64];
	unsigned int val;

	if (count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';

	if (sscanf(kbuf, "enable=%u", &val) == 1)
		WRITE_ONCE(opt_enable, val ? 1 : 0);
	else if (sscanf(kbuf, "binder_ux_uclamp=%u", &val) == 1 && val <= 1024)
		WRITE_ONCE(binder_ux_uclamp, val);
	else if (sscanf(kbuf, "rt_default_uclamp=%u", &val) == 1 && val <= 1024)
		WRITE_ONCE(rt_default_uclamp, val);
	else if (sscanf(kbuf, "new_task_util_cap=%u", &val) == 1 && val <= 1024)
		WRITE_ONCE(new_task_util_cap, val);
	else
		return -EINVAL;

	return count;
}

static const struct proc_ops status_ops = {
	.proc_open    = status_open,
	.proc_read    = seq_read,
	.proc_write   = status_write,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};

static struct proc_dir_entry *proc_dir;

static int __init walle_sched_opt_init(void)
{
	int ret;

	ret = register_trace_android_vh_binder_set_priority(vh_binder_set_priority, NULL);
	if (ret)
		pr_warn("walle_sched_opt: binder_set_priority hook failed (%d)\n", ret);

	ret = register_trace_android_vh_binder_restore_priority(vh_binder_restore_priority, NULL);
	if (ret)
		pr_warn("walle_sched_opt: binder_restore_priority hook failed (%d)\n", ret);

	ret = register_trace_android_rvh_uclamp_eff_get(rvh_uclamp_eff_get, NULL);
	if (ret)
		pr_warn("walle_sched_opt: rvh_uclamp_eff_get hook failed (%d)\n", ret);

	ret = register_trace_android_rvh_post_init_entity_util_avg(rvh_post_init_entity_util_avg, NULL);
	if (ret)
		pr_warn("walle_sched_opt: post_init_entity_util_avg hook failed (%d)\n", ret);

	proc_dir = proc_mkdir("walle_sched_opt", NULL);
	if (proc_dir)
		proc_create("status", 0644, proc_dir, &status_ops);

	pr_info("walle_sched_opt v3 loaded (binder_ux=%u rt_cap=%u new_cap=%u)\n",
		binder_ux_uclamp, rt_default_uclamp, new_task_util_cap);
	return 0;
}

/* No module_exit: android_rvh_* hooks cannot be safely unregistered. */
module_init(walle_sched_opt_init);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Walle local build");
MODULE_DESCRIPTION("Walle SM7325 Scheduler/Binder/RT-uclamp Optimizations");
MODULE_ALIAS("martini_sched_opt");
