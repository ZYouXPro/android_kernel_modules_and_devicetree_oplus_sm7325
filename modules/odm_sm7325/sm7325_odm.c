// SPDX-License-Identifier: GPL-2.0-only
/*
 * sm7325_odm.ko - OPPO K9s (walle / PERM10, SM7325) GKI 2.0 odm_dlkm board module
 *
 * Publishes board metadata under /sys/kernel/sm7325_odm for first-stage /
 * post-fs-data ODM verification without modifying vmlinux KMI.
 */

#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/sysfs.h>

static struct kobject *sm7325_odm_kobj;

static ssize_t board_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	const char *model = "unknown";

	of_property_read_string(of_root, "model", &model);
	return sysfs_emit(buf, "%s\n", model);
}

static struct kobj_attribute board_attr = __ATTR_RO(board);

static struct attribute *sm7325_odm_attrs[] = {
	&board_attr.attr,
	NULL,
};

static const struct attribute_group sm7325_odm_group = {
	.attrs = sm7325_odm_attrs,
};

static int __init sm7325_odm_init(void)
{
	int ret;

	if (!of_machine_is_compatible("qcom,sm7325"))
		return -ENODEV;

	sm7325_odm_kobj = kobject_create_and_add("sm7325_odm", kernel_kobj);
	if (!sm7325_odm_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(sm7325_odm_kobj, &sm7325_odm_group);
	if (ret) {
		kobject_put(sm7325_odm_kobj);
		sm7325_odm_kobj = NULL;
		return ret;
	}

	pr_info("sm7325_odm: OPPO K9s (walle) GKI 2.0 odm_dlkm module loaded\n");
	return 0;
}

static void __exit sm7325_odm_exit(void)
{
	if (sm7325_odm_kobj) {
		sysfs_remove_group(sm7325_odm_kobj, &sm7325_odm_group);
		kobject_put(sm7325_odm_kobj);
		sm7325_odm_kobj = NULL;
	}
}

module_init(sm7325_odm_init);
module_exit(sm7325_odm_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("OPPO K9s (walle / SM7325) GKI 2.0 odm_dlkm board module");
