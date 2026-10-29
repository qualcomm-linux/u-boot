// SPDX-License-Identifier: GPL-2.0+
/*
 * Common SPL code for Qualcomm Snapdragon boards.
 *
 * Copyright (c) 2026 Michael Srba <Michael.Srba@seznam.cz>
 */

#include <asm/sections.h>
#include <blk.h>
#include <dm/device.h>
#include <dm/uclass.h>
#include <blk.h>
#include <dm/uclass.h>
#include <hang.h>
#include <init.h>
#include <linux/kernel.h>
#include <linux/err.h>
#include <mach/qclib.h>
#include <mach/spl.h>
#include <memalign.h>
#include <mmc.h>
#include <part.h>
#include <spl.h>
#include <soc/qcom/smem.h>

DECLARE_GLOBAL_DATA_PTR;

/* in SPL, we always use internal DT */
int __weak board_fdt_blob_setup(void **fdtp)
{
	return -EEXIST;
}

__weak void reset_cpu(void)
{
	/* This should currently not get called in non-error paths, so just hang */
	printf("reset_cpu called, going to hang()\n");
	hang();
}

__weak u32 spl_boot_device(void)
{
	/* TODO: check boot reason to support UFS and sdcard */
	u32 boot_device = BOOT_DEVICE_DFU;

	return boot_device;
}

void __weak qcom_spl_soc_shrm_reset(void)
{
}

void __weak qcom_spl_soc_rpm_reset(void)
{
}

#if (IS_ENABLED(CONFIG_QCOM_SPL_CDT_SUPPORTED))
/**
 * qcom_spl_cdt_load() - Load the CDT from the boot medium.
 *
 * This functions read the boot medium for CDT information which gets saved
 * in IMEM location.
 *
 * Return: 0 on success, or a negative error code on failure.
 */
int qcom_spl_cdt_load(void)
{
	struct blk_desc *desc;
	struct disk_partition info;
	lbaint_t blocks;
	bool hwpart_switched = false;
	int ret;
	void *blk_buf = NULL;

	ret = qcom_spl_get_boot_blk_desc(&desc);
	if (ret) {
		pr_debug("CDT: boot device not supported for CDT staging (%d)\n",
			 ret);
		return ret;
	}

	if (desc->uclass_id == UCLASS_MMC) {
		struct udevice *mmc_dev = dev_get_parent(desc->bdev);
		struct mmc *mmc = mmc_get_mmc_dev(mmc_dev);

		if (mmc && !IS_SD(mmc) &&
		    mmc->part_config != MMCPART_NOAVAILABLE) {
			ret = blk_dselect_hwpart(desc, CONFIG_QCOM_SPL_CDT_MMC_PARTITION_NUM);
			if (ret) {
				return ret;
			}

			hwpart_switched = true;
			part_init(desc);
		}
	}

#if defined(CONFIG_QCOM_SPL_CDT_USE_PARTITION_NAME)
	ret = part_get_info_by_name(desc, CONFIG_QCOM_SPL_CDT_PARTITION_NAME, &info);
#elif defined(CONFIG_QCOM_SPL_CDT_USE_PARTITION_GUID)
	ret = part_get_info_by_type_guid(desc, CONFIG_QCOM_SPL_CDT_PARTITION_GUID,
					 &info);
#else
	ret = -EINVAL;
#endif
	if (ret < 0) {
		pr_err("CDT: partition not found (%d)\n", ret);
		goto restore_hwpart;
	}

	blocks = DIV_ROUND_UP(CONFIG_QCOM_SPL_BOOTIMEM_CDT_SIZE, info.blksz);
	if (blocks > info.size)
		blocks = info.size;

	{
		blk_buf = malloc_cache_aligned(blocks * info.blksz);

		if (!blk_buf) {
			ret = -ENOMEM;
			goto restore_hwpart;
		}

		size_t read_size = blocks * info.blksz;
		size_t copy_size = min_t(size_t, CONFIG_QCOM_SPL_BOOTIMEM_CDT_SIZE,
					 read_size);

		if (blk_dread(desc, info.start, blocks, blk_buf) != blocks) {
			pr_err("CDT: failed to read CDT partition\n");
			ret = -EIO;
			goto restore_hwpart;
		}

		memcpy((u8 *)CONFIG_QCOM_SPL_BOOTIMEM_CDT_BASE, blk_buf, copy_size);
	}

	ret = 0;

restore_hwpart:
	free(blk_buf);

	/* Restore the default hardware partition, if eMMC. */
	if (hwpart_switched) {
		int rc = blk_dselect_hwpart(desc, 0);

		if (rc) {
			if (!ret)
				ret = rc;
			return ret;
		}

		part_init(desc);
	}

	return ret;
}
#endif

/**
 * qcom_spl_get_boot_blk_desc() - Get the boot medium's block device.
 * @descp: Set to the resolved block device on success.
 *
 * Maps the already-detected boot device to the uclass/devnum pair.
 *
 * Return: 0 on success, or a negative error code if the boot device is
 * unsupported or its block device cannot be found.
 */
int qcom_spl_get_boot_blk_desc(struct blk_desc **descp)
{
	enum uclass_id uclass_id;
	int devnum;

	switch (spl_boot_device()) {
	case BOOT_DEVICE_MMC1:
		uclass_id = UCLASS_MMC;
		devnum = 0;
		break;
	case BOOT_DEVICE_MMC2:
	case BOOT_DEVICE_MMC2_2:
		uclass_id = UCLASS_MMC;
		devnum = 1;
		break;
	case BOOT_DEVICE_UFS:
		uclass_id = UCLASS_SCSI;
		devnum = 0;
		break;
	default:
		return -ENOSYS;
	}

	*descp = blk_get_devnum_by_uclass_id(uclass_id, devnum);
	if (!*descp)
		return -ENODEV;

	return 0;
}

#if (IS_ENABLED(CONFIG_QCOM_DDR_TRAINING_SUPPORTED))
/**
 * qcom_spl_ddr_training_restore() - Restore the DDR training data from the boot
 * medium.
 *
 * This function reads the boot medium for DDR training data which gets saved
 * in IMEM location.
 *
 * Return: 0 on success, or a negative error code on failure.
 */
int qcom_spl_ddr_training_restore(void)
{
	struct blk_desc *desc;
	struct disk_partition info;
	lbaint_t blocks;
	int ret;
	void *blk_buf = NULL;

	ret = qcom_spl_get_boot_blk_desc(&desc);
	if (ret) {
		pr_debug("DDR training: boot device not supported (%d)\n", ret);
		return ret;
	}

#if defined(CONFIG_QCOM_DDR_TRAINING_USE_PARTITION_NAME)
	ret = part_get_info_by_name(desc, CONFIG_QCOM_DDR_TRAINING_PARTITION_NAME,
				    &info);
#elif defined(CONFIG_QCOM_DDR_TRAINING_USE_PARTITION_GUID)
	ret = part_get_info_by_type_guid(desc, CONFIG_QCOM_DDR_TRAINING_PARTITION_GUID,
					 &info);
#else
	ret = -EINVAL;
#endif
	if (ret < 0) {
		pr_debug("DDR training: partition not found (%d)\n", ret);
		return ret;
	}

	blocks = DIV_ROUND_UP(CONFIG_QCOM_SPL_BOOTIMEM_DDR_TRAINING_SIZE,
			      info.blksz);
	if (blocks > info.size)
		blocks = info.size;

	{
		blk_buf = malloc_cache_aligned(blocks * info.blksz);

		if (!blk_buf) {
			return -ENOMEM;
		}

		size_t read_size = blocks * info.blksz;
		size_t copy_size = min_t(size_t, CONFIG_QCOM_SPL_BOOTIMEM_DDR_TRAINING_SIZE,
					 read_size);

		if (blk_dread(desc, info.start, blocks,
			     (void *)blk_buf) != blocks) {
			pr_err("DDR training: failed to read partition '%s'\n",
			       CONFIG_QCOM_DDR_TRAINING_PARTITION_NAME);
			free(blk_buf);
			return -EIO;
		}

		memcpy((u8 *)CONFIG_QCOM_SPL_BOOTIMEM_DDR_TRAINING_BASE, blk_buf, copy_size);
		free(blk_buf);
	}

	return 0;
}

/**
 * qcom_spl_ddr_training_save() - Persist DDR training data QCLIB asked to
 * save.
 * @address:	Address of the blob to save (as updated by QCLIB on return).
 * @size:	Size of the blob to save, in bytes.
 *
 * Return: 0 on success, or a negative error code on failure.
 */
int qcom_spl_ddr_training_save(u64 address, u32 size)
{
	struct blk_desc *desc;
	struct disk_partition info;
	lbaint_t blocks;
	int ret;

	if (!address || !size) {
		pr_err("DDR training: QCLIB requested save with no data\n");
		return -EINVAL;
	}

	ret = qcom_spl_get_boot_blk_desc(&desc);
	if (ret) {
		pr_err("DDR training: boot device not supported for save (%d)\n",
		       ret);
		return ret;
	}

#if defined(CONFIG_QCOM_DDR_TRAINING_USE_PARTITION_NAME)
	ret = part_get_info_by_name(desc, CONFIG_QCOM_DDR_TRAINING_PARTITION_NAME,
				    &info);
#elif defined(CONFIG_QCOM_DDR_TRAINING_USE_PARTITION_GUID)
	ret = part_get_info_by_type_guid(desc, CONFIG_QCOM_DDR_TRAINING_PARTITION_GUID,
					 &info);
#else
	ret = -EINVAL;
#endif
	if (ret < 0) {
		pr_err("DDR training: partition not found for save (%d)\n", ret);
		return ret;
	}

	blocks = DIV_ROUND_UP(size, info.blksz);
	if (blocks > info.size) {
		pr_err("DDR training: data (%u bytes) too large for partition\n",
		       size);
		return -ENOSPC;
	}

	if (blk_dwrite(desc, info.start, blocks,
		      (void *)(uintptr_t)address) != blocks) {
		pr_err("DDR training: failed to write partition '%s'\n",
		       CONFIG_QCOM_DDR_TRAINING_PARTITION_NAME);
		return -EIO;
	}

	return 0;
}
#endif /*CONFIG_QCOM_DDR_TRAINING_SUPPORTED) */

#if IS_ENABLED(CONFIG_SPL_SMEM)
/**
 * qcom_spl_populate_smem() - Populate shared memory (SMEM) information.
 * @ctx:	Pointer to the global SPL context.
 *
 * This function initializes and populates various SMEM items with boot-related
 * information, such as flash type.
 * Return: 0 on success, or a negative error code on failure.
 */
static int qcom_spl_populate_smem(void *ctx)
{
	int ret;
	size_t size;
	struct udevice *smem;
	u32 *fltype;

	ret = qcom_smem_init();
	if (ret) {
		pr_err("Failed init SMEM (%d)\n", ret);
		return ret;
	}

	size = sizeof(u32);

	fltype = (u32 *)smem_get(-1, SMEM_BOOT_FLASH_TYPE, &size);
	if (!fltype) {
		pr_err("Failed to get item: SMEM_BOOT_FLASH_TYPE\n");
		return -ENOENT;
	}

	if (IS_ENABLED(CONFIG_SPL_MMC)) {
		*fltype = SMEM_BOOT_MMC_FLASH;
		wmb();
		return 0;
	}

	pr_err("Boot medium not specified\n");

	return -ENOENT;
}
#endif /* IS_ENABLED(CONFIG_SPL_SMEM) */

#if CONFIG_IS_ENABLED(MMC)

#define QCOM_SPL_FIT_IMG_PARTITION	"0:BOOTLDR"

/**
 * spl_mmc_boot_mode() - Determine the boot mode for MMC
 * @mmc:	Pointer to the MMC device
 * @boot_device:	Boot device ID
 *
 * Return: MMCSD_MODE_RAW to use raw partition access
 */
u32 spl_mmc_boot_mode(struct mmc *mmc, const u32 boot_device)
{
	return MMCSD_MODE_RAW;
}

/**
 * spl_mmc_boot_partition() - Determine which partition to boot from
 * @boot_device:	Boot device ID
 *
 * Return: Partition number to boot from, or default partition on error
 */
int __weak spl_mmc_boot_partition(struct mmc *mmc, const u32 boot_device)
{
	int p_no;
	struct blk_desc *desc;
	struct disk_partition info;

	desc = blk_get_devnum_by_uclass_id(UCLASS_MMC, 0);
	if (!desc) {
		pr_err("%s: Block device not found\n", __func__);
		return -ENODEV;
	}

	p_no = part_get_info_by_name(desc, QCOM_SPL_FIT_IMG_PARTITION, &info);
	if (p_no < 0) {
		pr_err("Partition " QCOM_SPL_FIT_IMG_PARTITION " not found\n");
		return -ENOENT;
	}

	pr_debug("Found " QCOM_SPL_FIT_IMG_PARTITION " at %d\n", p_no);

	if (p_no < 0) {
		printf("Using default MMC partition %d\n",
		       CONFIG_SYS_MMCSD_RAW_MODE_U_BOOT_PARTITION);
		return CONFIG_SYS_MMCSD_RAW_MODE_U_BOOT_PARTITION;
	}

	return p_no;
}

unsigned long spl_mmc_get_uboot_raw_sector(struct mmc *mmc, ulong raw_sect)
{
	return 0;
}
#endif /* CONFIG_IS_ENABLED(MMC) */

void qcom_spl_malloc_init_f(void)
{
	if (!CONFIG_IS_ENABLED(SYS_MALLOC_F))
		return;
	/*
	 * Set up by crt0.S
	 */
	assert(gd->malloc_base);
	gd->malloc_limit = CONFIG_VAL(SYS_MALLOC_F_LEN);
	gd->malloc_ptr = 0;

	mem_malloc_init(gd->malloc_base, gd->malloc_limit);
	gd->flags |= GD_FLG_FULL_MALLOC_INIT;
}

/**
 * spl_get_load_buffer() - Allocate a cache-aligned buffer for image loading.
 * @offset:	Offset (unused, typically 0 for SPL).
 * @size:	Size of the buffer to allocate.
 *
 * Return: Pointer to the allocated buffer, or NULL on failure.
 */
struct legacy_img_hdr *spl_get_load_buffer(ssize_t offset, size_t size)
{
#ifdef CONFIG_SPL_LOAD_FIT_ADDRESS
	return (void *)CONFIG_SPL_LOAD_FIT_ADDRESS;
#else
	return NULL;
#endif
}

/**
 * board_spl_fit_buffer_addr() - Get the address of the FIT image buffer.
 * @fit_size:	Size of the FIT image.
 * @sectors:	Number of sectors.
 * @bl_len:	Block length.
 *
 * Return: Address of the FIT image buffer.
 */
void *board_spl_fit_buffer_addr(ulong fit_size, int sectors, int bl_len)
{
	return spl_get_load_buffer(0, sectors * bl_len);
}

/**
 * qcom_spl_loader_pre_ddr() - SPL loader for pre-DDR stage.
 * @boot_device: Type of boot device.
 *
 * Return: 0 on success, or a negative error code on failure.
 */
int qcom_spl_loader_pre_ddr(u8 boot_device)
{
	struct spl_image_loader *loader, *drv;
	struct spl_image_info spl_image = { 0 };
	struct spl_boot_device boot_dev = { .boot_device = boot_device, };
	int ret = -ENODEV, n_ents;

	drv = ll_entry_start(struct spl_image_loader, spl_image_loader);
	n_ents = ll_entry_count(struct spl_image_loader, spl_image_loader);

	for (loader = drv; loader && (loader != drv + n_ents); loader++) {
		if (boot_device != loader->boot_device)
			continue;

		ret = loader->load_image(&spl_image, &boot_dev);
		if (!ret)
			break;

		printf("%s: Error: %d\n", __func__, ret);
	}

	return ret;
}

/**
 * board_fit_config_name_match() - Select the FIT config for the current
 *				   boot stage.
 * @name:	Candidate FIT config name.
 *
 * Generic default: match "pre-ddr" before DRAM is up, "post-ddr" after.
 * A SoC with additional/different FIT configs should provide a strong
 * override.
 *
 * Return: 0 on match, -EINVAL otherwise.
 */
int __weak board_fit_config_name_match(const char *name)
{
	if (!(gd->flags & GD_FLG_SPL_INIT)) {
		if (!strcmp(name, "pre-ddr")) {
			printf("Selected FIT Config: %s\n", name);
			return 0;
		}

		return -EINVAL;
	}

	if (IS_ENABLED(CONFIG_QCOM_SPL_RAMDUMP_ENABLE) &&
	    qcom_spl_soc_is_ramdump_cookie_set()) {
		if (!strcmp(name, "post-ddr-ramdump"))
			return 0;

		return -EINVAL;
	}

	if (!strcmp(name, "post-ddr")) {
		printf("Selected FIT Config: %s\n", name);
		return 0;
	}

	return -EINVAL;
}

/**
 * board_init_f() - Generic SPL entry point.
 * @dummy:	Unused.
 *
 * Generic default: clear BSS, set up malloc, run early init, load the
 * pre-DDR image and invoke QCLIB when booting from PBL, then hand off to
 * board_init_r(). A SoC with additional bring-up steps should provide a
 * strong override.
 */
void __weak board_init_f(ulong dummy)
{
	int ret = 0;

	memset(__bss_start, 0, __bss_end - __bss_start); /* Clear BSS */

	qcom_spl_malloc_init_f();

	ret = spl_early_init();
	if (ret) {
		pr_debug("spl_early_init() failed (%d)\n", ret);
		goto fail;
	}

	event_notify_null(EVT_LAST_STAGE_INIT);

	preloader_console_init();

	ret = qcom_spl_loader_pre_ddr(spl_boot_device());
	if (ret) {
		pr_debug("qcom_spl_loader_pre_ddr() failed (%d)\n", ret);
		goto fail;
	}

	ret = qcom_spl_invoke_qclib();
	if (ret) {
		pr_debug("qcom_spl_invoke_qclib() failed (%d)\n", ret);
		goto fail;
	}

	board_init_r(NULL, 0);

fail:
	if (ret)
		reset_cpu();
}

bool __weak qcom_spl_soc_is_ramdump_cookie_set(void)
{
	return false;
}