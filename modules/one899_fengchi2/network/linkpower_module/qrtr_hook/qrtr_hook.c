/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2018-2020 Oplus. All rights reserved.
 */

#include <linux/module.h>
#include "../linkpower_netlink/linkpower_netlink.h"

/* Netlink */
extern int netlink_send_to_user(int msg_type, char *data, int data_len);

/* Statistics */
#define QRTR_WAKEUP_ARRAY_LEN 30
struct qrtr_wakeup_st
{
	uint16_t service_id;
	uint16_t msg_id;
	uint32_t count;
};
static struct qrtr_wakeup_st qrtr_wakeup_array[QRTR_WAKEUP_ARRAY_LEN];

/**
 * @brief      The handler of request qrtr wakeup count from user space.
 *
 * @return     0 if successful, negative otherwise.
 */
static int request_qrtr_wakeup(void)
{
	int ret = 0;
	char msg_buf[sizeof(struct qrtr_wakeup_st) * QRTR_WAKEUP_ARRAY_LEN] = { 0 };

	memcpy(msg_buf, qrtr_wakeup_array, sizeof(struct qrtr_wakeup_st) * QRTR_WAKEUP_ARRAY_LEN);
	memset(qrtr_wakeup_array, 0x0, sizeof(struct qrtr_wakeup_st) * QRTR_WAKEUP_ARRAY_LEN);

	ret = netlink_send_to_user(NETLINK_RESPONSE_QRTR_WAKEUP, (char *)msg_buf, sizeof(msg_buf));
	if (ret < 0) {
		printk("[qrtr_hook] request_qrtr_wakeup failed, netlink_send_to_user ret=%d.\n", ret);
	}

	printk("[qrtr_hook] request and reset qrtr wakeup!");
	return ret;
}

/**
 * @brief      The handler of qrtr hook netlink message from user space.
 *
 * @param      skb   The socket buffer
 * @param      info  The information
 *
 * @return     0 if successful, negative otherwise.
 */
int qrtr_hook_netlink_nlmsg_handle(struct sk_buff *skb, struct genl_info *info)
{
	int ret = 0;

	struct nlmsghdr *nlhdr;
	struct genlmsghdr *genlhdr;
	struct nlattr *nla;

	nlhdr = nlmsg_hdr(skb);
	genlhdr = nlmsg_data(nlhdr);
	nla = genlmsg_data(genlhdr);

	switch (nla->nla_type) {
	case NETLINK_REQUEST_QRTR_WAKEUP:
		ret = request_qrtr_wakeup();
		break;
	default:
		printk("[qrtr_hook] qrtr_hook_netlink_nlmsg_handle failed, unknown nla type=%d.\n", nla->nla_type);
		ret = -EINVAL;
		break;
	}

	return ret;
}

/**
 * @brief      Initialize qrtr wakeup hook.
 *
 * @return     0 if successful, negative otherwise.
 */
int qrtr_hook_init(void)
{
	memset(qrtr_wakeup_array, 0x0, sizeof(struct qrtr_wakeup_st) * QRTR_WAKEUP_ARRAY_LEN);
	pr_debug("[qrtr_hook] downstream qrtr_print_wakeup_reason kprobe skipped on 6.18\n");
	return 0;
}

/**
 * @brief      Uninstall qrtr wakeup hook.
 */
void qrtr_hook_fini(void)
{
}
