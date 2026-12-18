/* SPDX-License-Identifier: GPL-2.0-only */
#include "vidc-opp.h"

static inline int vidc_power_domains_on(struct venus_hfi_device *device)
{
	static const char * const martini_names[] = { "venus", "vcodec0", "mx", "mmcx" };
	static const char * const sm7325_names[] = { "cx", "iris-ctl", "vcodec" };
	bool is_sm7325 = of_machine_is_compatible("qcom,sm7325");
	struct dev_pm_domain_attach_data data = {
		.pd_names = is_sm7325 ? sm7325_names : martini_names,
		.num_pd_names = is_sm7325 ? ARRAY_SIZE(sm7325_names) : ARRAY_SIZE(martini_names),
		.pd_flags = PD_FLAG_NO_DEV_LINK,
	};
	struct device *dev = &device->res->pdev->dev;
	struct dev_pm_domain_list *domains = device->power_domains;
	int count, i, ret;

	/* genpd rejects detachment after its system-sleep prepare step.
	 * Keep the attachment for the device lifetime, and balance only
	 * the runtime references and OPP votes across firmware sleep.
	 */
	if (!domains) {
		count = devm_pm_domain_attach_list(dev, &data, &domains);
		if (count < 0)
			return count;
		if (count != data.num_pd_names)
			return -ENODEV;
		device->power_domains = domains;
	}
	for (i = 0; i < domains->num_pds; i++) {
		ret = pm_runtime_resume_and_get(domains->pd_devs[i]);
		if (ret < 0)
			goto unwind;
	}
	if (is_sm7325) {
		/* Keep MVS0_GDSC ("vcodec") in SW mode while enabling clocks
		 * and loading/resuming Iris2.1 FW; hand off to HW mode later
		 * via vidc_power_domains_handoff_hw().
		 */
		u32 init_hz = max_t(u32, device->clk_freq, 335000001);

		ret = martini_vidc_vote(device, init_hz);
		if (!ret)
			return 0;
		martini_vidc_vote(device, 0);
		goto unwind;
	}
	ret = martini_vidc_vote(device, 240000000);
	if (!ret)
		return 0;
	martini_vidc_vote(device, 0);

unwind:
	while (i--)
		pm_runtime_put_sync(domains->pd_devs[i]);
	return ret;
}

static inline void vidc_power_domains_handoff_hw(struct venus_hfi_device *device)
{
	struct dev_pm_domain_list *domains = device->power_domains;

	if (!domains || !of_machine_is_compatible("qcom,sm7325") || domains->num_pds < 3)
		return;
	/* Hand MVS0_GDSC ("vcodec", index 2) to HW control after FW load/resume. */
	dev_pm_genpd_set_hwmode(domains->pd_devs[2], true);
}

static inline void vidc_power_domains_prepare_off(struct venus_hfi_device *device)
{
	struct dev_pm_domain_list *domains = device->power_domains;

	if (!domains || !of_machine_is_compatible("qcom,sm7325") || domains->num_pds < 3)
		return;
	/* Return MVS0_GDSC to SW control before disabling clocks on Iris2.1. */
	if (dev_pm_genpd_get_hwmode(domains->pd_devs[2]))
		dev_pm_genpd_set_hwmode(domains->pd_devs[2], false);
}

static inline void vidc_power_domains_off(struct venus_hfi_device *device)
{
	struct dev_pm_domain_list *domains = device->power_domains;
	int i;

	if (!domains)
		return;
	vidc_power_domains_prepare_off(device);
	martini_vidc_vote(device, 0);
	for (i = domains->num_pds - 1; i >= 0; i--)
		pm_runtime_put_sync(domains->pd_devs[i]);
}
