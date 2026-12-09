// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (c), Vaisala Oyj
 */

#include <dm.h>
#include <dm/device_compat.h>
#include <dm/devres.h>
#include <event.h>
#include <exports.h>
#include <reboot-mode/reboot-mode.h>

int dm_reboot_mode_update(struct udevice *dev)
{
	struct reboot_mode_ops *ops = reboot_mode_get_ops(dev);
	u32 rebootmode;
	int ret, i;

	assert(ops);

	if (!ops->get)
		return -ENOSYS;

	ret = ops->get(dev, &rebootmode);
	if (ret < 0) {
		dev_err(dev, "Failed to retrieve the reboot mode value\n");
		return ret;
	}

	const struct reboot_mode_uclass_platdata *plat_data =
		dev_get_uclass_plat(dev);

	for (i = 0; i < plat_data->count; i++) {
		if (plat_data->modes[i].magic[0] == rebootmode) {
			ret = env_set(plat_data->env_variable,
				      plat_data->modes[i].mode_name);
			if (ret) {
				dev_err(dev, "Failed to set env: %s\n",
					plat_data->env_variable);
				return ret;
			}
		}
	}

	if (ops->set) {
		/* Clear the value */
		rebootmode = 0;
		ret = ops->set(dev, rebootmode);
		if (ret) {
			dev_err(dev, "Failed to clear the reboot mode\n");
			return ret;
		}
	}

	return 0;
}

int reboot_mode_request(const char *name)
{
	const struct reboot_mode_uclass_platdata *plat_data;
	struct reboot_mode_ops *ops;
	struct udevice *dev;
	int i;

	uclass_foreach_dev_probe(UCLASS_REBOOT_MODE, dev) {
		ops = reboot_mode_get_ops(dev);
		if (!ops || !ops->trigger)
			continue;

		plat_data = dev_get_uclass_plat(dev);
		for (i = 0; i < plat_data->count; i++) {
			if (strcmp(plat_data->modes[i].mode_name, name))
				continue;

			/* Does not return on success. */
			return ops->trigger(dev, plat_data->modes[i].magic,
					    plat_data->modes[i].count);
		}
	}

	return -ENOENT;
}

int reboot_mode_list(void)
{
	const struct reboot_mode_uclass_platdata *plat_data;
	struct reboot_mode_ops *ops;
	struct udevice *dev;
	int i;

	printf("Available reset modes:\n");

	uclass_foreach_dev_probe(UCLASS_REBOOT_MODE, dev) {
		ops = reboot_mode_get_ops(dev);
		if (!ops || !ops->trigger)
			continue;

		plat_data = dev_get_uclass_plat(dev);
		for (i = 0; i < plat_data->count; i++)
			printf("  %s\n", plat_data->modes[i].mode_name);
	}

	return 0;
}

int dm_reboot_mode_pre_probe(struct udevice *dev)
{
	struct reboot_mode_uclass_platdata *plat_data;

	plat_data = dev_get_uclass_plat(dev);
	if (!plat_data)
		return -EINVAL;

#if CONFIG_IS_ENABLED(OF_CONTROL)
	const char *mode_prefix = "mode-";
	const int mode_prefix_len = strlen(mode_prefix);
	struct ofprop property;
	const u32 *propvalue;
	const char *propname;
	int len, cells, i;

	plat_data->env_variable = dev_read_string(dev, "u-boot,env-variable");
	if (!plat_data->env_variable)
		plat_data->env_variable = "reboot-mode";

	plat_data->count = 0;

	dev_for_each_property(property, dev) {
		propvalue = dev_read_prop_by_prop(&property, &propname, NULL);
		if (!propvalue) {
			dev_err(dev, "Could not get the value for property %s\n",
				propname);
			return -EINVAL;
		}

		if (!strncmp(propname, mode_prefix, mode_prefix_len))
			plat_data->count++;
	}

       /* No modes: nothing to allocate or parse */
        if (!plat_data->count) {
                plat_data->modes = NULL;
                return 0;
        }  

	plat_data->modes = devm_kcalloc(dev, plat_data->count,
					sizeof(struct reboot_mode_mode), 0);
	if (!plat_data->modes)
		return -ENOMEM;

	struct reboot_mode_mode *next = plat_data->modes;

	dev_for_each_property(property, dev) {
		propvalue = dev_read_prop_by_prop(&property, &propname, &len);
		if (!propvalue) {
			dev_err(dev, "Could not get the value for property %s\n",
				propname);
			return -EINVAL;
		}

		if (strncmp(propname, mode_prefix, mode_prefix_len))
			continue;

		/*
		 * A mode may carry 1 to REBOOT_MODE_MAX_MAGIC 32-bit cells.
		 * Cells beyond the maximum are ignored.
		 */
		cells = len / sizeof(u32);
		if (cells < 1) {
			dev_err(dev, "Mode %s has no magic value\n", propname);
			return -EINVAL;
		}
		if (cells > REBOOT_MODE_MAX_MAGIC)
			cells = REBOOT_MODE_MAX_MAGIC;

		next->mode_name = &propname[mode_prefix_len];
		next->count = cells;
		for (i = 0; i < cells; i++)
			next->magic[i] = fdt32_to_cpu(propvalue[i]);

		next++;
	}
#else
	if (!plat_data->env_variable)
		plat_data->env_variable = "reboot-mode";

#endif

	return 0;
}

/*
 * reboot_mode_last_stage_init() - Update reboot-mode env variable at last
 * stage init.
 *
 * Called via EVT_LAST_STAGE_INIT, which fires after the environment is fully
 * initialized. Every reboot-mode device is offered the chance to update the
 * env variable from its backing store; trigger-only devices (e.g. the PSCI
 * backend, which has no get() op) return -ENOSYS and are skipped, so their
 * probe order relative to a backing-store device (nvmem/gpio/rtc) does not
 * matter.
 */
static int reboot_mode_last_stage_init(void)
{
	struct udevice *dev;
	int ret;

	if (!CONFIG_IS_ENABLED(REBOOT_MODE_ENV_UPDATE))
		return 0;

	uclass_foreach_dev_probe(UCLASS_REBOOT_MODE, dev) {
		ret = dm_reboot_mode_update(dev);
		if (ret && ret != -ENOSYS)
			dev_dbg(dev, "reboot-mode update failed: %d\n", ret);
	}

	return 0;
}
EVENT_SPY_SIMPLE(EVT_LAST_STAGE_INIT, reboot_mode_last_stage_init);

UCLASS_DRIVER(reboot_mode) = {
	.name		= "reboot-mode",
	.id		= UCLASS_REBOOT_MODE,
	.pre_probe	= dm_reboot_mode_pre_probe,
	.per_device_plat_auto =
		sizeof(struct reboot_mode_uclass_platdata),
};
