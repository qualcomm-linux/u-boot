// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm board-variant DTB selection for U-Boot.
 *
 * Boards that ship multiple hardware variants from one U-Boot-proper
 * binary, distinguished by an SMEM chip_id, implement
 * board_fit_config_name_match() here to pick the matching DTB from a
 * CONFIG_MULTI_DTB_FIT appended FIT. qcom_dtb_variants[] is the shared
 * table - add new chip_id/DTB-name rows rather than new files.
 *
 * Copyright (c) Qualcomm Technologies, Inc. All rights reserved.
 */

#include <dm.h>
#include <fdtdec.h>
#include <init.h>
#include <log.h>
#include <serial.h>
#include <asm/byteorder.h>
#include <dm/root.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <soc/qcom/smem.h>
#include <soc/qcom/socinfo.h>

DECLARE_GLOBAL_DATA_PTR;

struct qcom_dtb_variant {
	u32 chip_id;
	const char *of_name;
};

static const struct qcom_dtb_variant qcom_dtb_variants[] = {
	{ 0x2f7, "shikra-iqs-evk" },
	{ 0x2f6, "shikra-cqs-evk" },
};

static int qcom_dtb_select_get_chip_id(u32 *chip_id)
{
	struct socinfo *soc_info;
	size_t size;

	qcom_smem_init();

	soc_info = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_HW_SW_BUILD_ID, &size);
	if (IS_ERR_OR_NULL(soc_info)) {
		/*
		 * Expected on the first pass, before SMEM is usable
		 */
		log_debug("qcom_dtb_select: failed to get SOC info from SMEM (err=%ld)\n",
			  PTR_ERR(soc_info));
		return -ENODEV;
	}

	*chip_id = le32_to_cpu(soc_info->id) & 0xffff;

	return 0;
}

int board_fit_config_name_match(const char *name)
{
	u32 chip_id;
	int ret, i;

	ret = qcom_dtb_select_get_chip_id(&chip_id);
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(qcom_dtb_variants); i++) {
		if (chip_id == qcom_dtb_variants[i].chip_id) {
			if (strcmp(name, qcom_dtb_variants[i].of_name))
				return -EINVAL;

			log_info("qcom_dtb_select: selected %s (chip_id=0x%x)\n",
				 qcom_dtb_variants[i].of_name, chip_id);
			return 0;
		}
	}

	log_warning("qcom_dtb_select: unrecognized chip_id 0x%x\n", chip_id);
	return -EINVAL;
}

/*
 * board_fit_config_name_match() can't read chip_id on the first pass -
 * gd->fdt_blob is still the raw FIT, so SMEM has no DT node to find. By
 * the time this runs, board_fdt_blob_setup() has resolved gd->fdt_blob to
 * a real DTB, so SMEM is usable and the match can succeed.
 */
#if CONFIG_IS_ENABLED(DTB_RESELECT)
int embedded_dtb_select(void)
{
	int ret, rescan;
	bool serial_was_ready = gd->flags & GD_FLG_SERIAL_READY;

	ret = fdtdec_resetup(&rescan);
	if (!ret && rescan) {
		dm_uninit();
		dm_init_and_scan(true);

		/*
		 * dm_uninit() unbinds the console device serial_init() found
		 * and cached in gd->cur_serial_dev earlier in this same
		 * initcall list (board_f.c). Without this, that pointer is
		 * left dangling after the rescan and every printf()/log_*()
		 * call after this point corrupts/hangs instead of printing.
		 */
		if (serial_was_ready) {
			gd->flags &= ~GD_FLG_SERIAL_READY;
			serial_init();
		}
	}

	return 0;
}
#endif
