/* Hypervisor Fixup
 * SPDX-License-Identifier: GPL-2.0+
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 *
 * Copyright (c) 2009-2021, The Linux Foundation. All rights reserved.
 *
 * Copyright (c) 2009, Google Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of The Linux Foundation nor
 *       the names of its contributors may be used to endorse or promote
 *       products derived from this software without specific prior written
 *       permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NON-INFRINGEMENT ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 * OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 * ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <asm/system.h>
#include <fdt_support.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/libfdt.h>
#include <linux/sizes.h>
#include "qcom_fixup_handlers.h"

#define HYP_BOOTINFO_MAGIC 0xC06B0071
#define HYP_MAX_NUM_DTBOS 4
#define SMC_HYPERVISOR_PARAM_ID (u32)0x42000609
#define SCM_HYP_DTB_RESULT 1

struct __packed hyp_boot_info {
	u32 hyp_boot_info_magic;
	u32 hyp_boot_info_version;
	u32 hyp_boot_info_size;
	u32 pil_enable;
	struct {
		u32 vm_type;
		u32 num_dtbos;
		union {
			struct {
				u64 dtbo_base;
				u64 dtbo_size;
			} linux_aarch64[HYP_MAX_NUM_DTBOS];
			/* union padding */
			u32 vm_info[16];
		} info;
	} primary_vm_info;
};

struct boot_param_list {
	u32 num_hyp_dtbos;
	u64 *hyp_dtbo_base_addr;
};

static bool is_vm_enabled;
static struct hyp_boot_info *hyp_info;

static void smc_wrapper_call(u32 *regs_ptr);
static int check_and_set_vm_data(struct boot_param_list *pboot_param_list_ptr);
static struct hyp_boot_info *get_vm_data(void);
static int set_hyp_info(struct boot_param_list *pboot_param_list_ptr,
			struct hyp_boot_info *hyp_info_ptr);

/**
 * map_unmapped_region() - ensure a hypervisor-supplied physical range is
 * mapped before it is dereferenced.
 * @addr: physical address to map
 * @size: size of the range to map
 *
 * hyp_info and the DTBO overlays it points to live in a hypervisor-owned
 * carve-out that falls outside the usable-RAM ranges U-Boot's static
 * mem_map is built from (see build_mem_map() in board.c), so they have no
 * MMU mapping yet. mmu_map_region() is a no-op for ranges that are already
 * mapped, so this is safe to call unconditionally.
 */
static void map_unmapped_region(phys_addr_t addr, u64 size)
{
	phys_addr_t start = ALIGN_DOWN(addr, SZ_4K);

	mmu_map_region(start, ALIGN(addr + size - start, SZ_4K), false, false);
}

/**
 * smc_wrapper_call() - issue the secure monitor call
 * @regs_ptr: pointer to an array of 8 u32 values representing the input and
 * output arguments x0~x7: input arguments x0~x3: output arguments
 *
 * This function issues a secure monitor call using the SMC instruction.
 * It loads the input arguments into the registers and then calls the SMC
 * instruction. The output arguments are stored in the registers.
 */
static void smc_wrapper_call(u32 *regs_ptr)
{
	register u64 x0 asm("x0") = regs_ptr[0];
	register u64 x1 asm("x1") = regs_ptr[1];
	register u64 x2 asm("x2") = regs_ptr[2];
	register u64 x3 asm("x3") = regs_ptr[3];
	register u64 x4 asm("x4") = regs_ptr[4];
	register u64 x5 asm("x5") = regs_ptr[5];
	register u64 x6 asm("x6") = regs_ptr[6];

	asm volatile("smc #0"
		     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
		       "+r"(x4), "+r"(x5), "+r"(x6)
		     :
		     : "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14",
		       "x15", "x16", "x17", "memory");

	regs_ptr[0] = x0;
	regs_ptr[1] = x1;
	regs_ptr[2] = x2;
	regs_ptr[3] = x3;
}

/**
 * hyp_boot_info() - Retrieves the Hypervisor Boot Information.
 *
 * This function issues a secure monitor call to retrieve the Hypervisor Boot
 * Information. If the Hypervisor is enabled, it returns the Hypervisor Boot
 * Information. Otherwise, it issues the secure monitor call and retrieves the
 * Hypervisor Boot Information.
 *
 * Return: A pointer to the Hypervisor Boot Information structure.
 */
static struct hyp_boot_info *get_vm_data(void)
{
	u32 l_param[32] = { 0 };

	l_param[0] = SMC_HYPERVISOR_PARAM_ID;
	if (is_vm_enabled)
		return hyp_info;

	smc_wrapper_call(l_param);

	debug("get_vm_data: SMC return R[0-3]: 0x%x | 0x%x | 0x%x | 0x%x\n",
	      l_param[0], l_param[1], l_param[2], l_param[3]);

	if ((int32_t)l_param[0] != 0) {
		log_err("get_vm_data: SMC not supported or failed, status=%d\n",
			(int32_t)l_param[0]);
		return NULL;
	}

	hyp_info = (struct hyp_boot_info *)(uintptr_t)l_param[SCM_HYP_DTB_RESULT];
	if (!hyp_info)
		return hyp_info;

	/*
	 * hyp_info points into a hypervisor-owned carve-out that is not part
	 * of the usable-RAM ranges U-Boot's static mem_map is built from
	 * (see build_mem_map() in board.c), so it has no MMU mapping yet.
	 * Map it before dereferencing, same as cmd-db.c/smem.c do for other
	 * firmware-supplied physical pointers that may be unmapped.
	 */
	map_unmapped_region((phys_addr_t)(uintptr_t)hyp_info, sizeof(*hyp_info));

	debug("get_vm_data: hyp_info ptr=%p\n", hyp_info);
	is_vm_enabled = true;

	return hyp_info;
}

/**
 * set_hyp_info() - Set the Hypervisor Boot Information
 * @pboot_param_list_ptr: Pointer to the BootParamlist structure
 * @hyp_info_ptr: Pointer to the HypBootInfo structure
 *
 * This function sets the Hypervisor Boot Information based on the provided
 * BootParamlist and HypBootInfo.
 *
 * Return: 0 on success, -1 on failure
 */
static int set_hyp_info(struct boot_param_list *pboot_param_list_ptr,
			struct hyp_boot_info *hyp_info_ptr)
{
	u32 idx;
	u32 num_dtbos;
	u64 *dtbo_base_addr_ptr;

	debug("set_hyp_info: hyp_info_ptr=%p\n", hyp_info_ptr);

	if (hyp_info_ptr->hyp_boot_info_magic != HYP_BOOTINFO_MAGIC)
		return log_msg_ret("Invalid HYP MAGIC\n", -1);

	log_debug("hypervisor_fixup: vm_type=%u num_dtbos=%u pil_enable=%u\n",
		  hyp_info_ptr->primary_vm_info.vm_type,
		  hyp_info_ptr->primary_vm_info.num_dtbos,
		  hyp_info_ptr->pil_enable);

	num_dtbos = hyp_info_ptr->primary_vm_info.num_dtbos;
	if (num_dtbos > HYP_MAX_NUM_DTBOS) {
		log_err("hyp_info_ptr: Invalid number of dtbos: %d max supported: %d\n",
			num_dtbos, HYP_MAX_NUM_DTBOS);
		num_dtbos = HYP_MAX_NUM_DTBOS;
	}

	dtbo_base_addr_ptr = (u64 *)calloc(num_dtbos, sizeof(u64));
	if (!dtbo_base_addr_ptr)
		return log_msg_ret("hyp_info_ptr: Failed to allocate memory\n",
				   -1);

	for (idx = 0; idx < num_dtbos; idx++) {
		dtbo_base_addr_ptr[idx] = hyp_info_ptr->primary_vm_info
					  .info.linux_aarch64[idx].dtbo_base;
		log_debug("hypervisor_fixup: dtbo[%u] base=0x%llx size=0x%llx\n",
			  idx, dtbo_base_addr_ptr[idx],
			  hyp_info_ptr->primary_vm_info
			  .info.linux_aarch64[idx].dtbo_size);
	}

	pboot_param_list_ptr->num_hyp_dtbos = num_dtbos;
	pboot_param_list_ptr->hyp_dtbo_base_addr = dtbo_base_addr_ptr;

	return 0;
}

/**
 * check_and_set_vm_data() - Checks if the VM data is available and updates the BootParamlist if it
 * is.
 * @pboot_param_list_ptr: Pointer to the BootParamlist structure to be updated
 *
 * This function calls the secure monitor call to retrieve the VM data and then
 * updates the BootParamlist with the retrieved data.
 *
 * Return: 0 on success, -1 on failure
 */
static int check_and_set_vm_data(struct boot_param_list *pboot_param_list_ptr)
{
	int status;
	struct hyp_boot_info *hyp_boot_info_ptr = get_vm_data();

	if (!hyp_boot_info_ptr)
		return log_msg_ret("hyp_info_ptr is NULL\n", -1);

	status = set_hyp_info(pboot_param_list_ptr, hyp_boot_info_ptr);
	if (status != 0)
		log_err("Failed to update HypInfo!! Status:%d\n", status);

	return status;
}

/**
 * in_fragment() - check whether an overlay path refers to a fragment
 * @path: "/<fragment>/..." node path or "/<fragment>:<prop>:<offset>" fixup
 * @frag: fragment node name
 *
 * Return: true if @path points into fragment @frag.
 */
static bool in_fragment(const char *path, const char *frag)
{
	size_t len = strlen(frag);

	return path[0] == '/' && !strncmp(path + 1, frag, len) &&
	       (path[len + 1] == '/' || path[len + 1] == ':');
}

/**
 * build_fragment_overlay() - extract a single fragment as its own overlay
 * @dtbo: hypervisor-supplied overlay (read only)
 * @ovl: output buffer
 * @size: size of @ovl
 * @frag: name of the fragment to keep
 *
 * Copies @dtbo into @ovl, then drops every other fragment along with the
 * __symbols__, __fixups__ and __local_fixups__ entries that point into
 * them. libfdt rejects an overlay whose metadata references a missing
 * fragment, so all three have to be filtered.
 *
 * Return: 0 on success, negative libfdt error otherwise.
 */
static int build_fragment_overlay(const void *dtbo, void *ovl, int size,
				  const char *frag)
{
	const char *name, *val, *p, *end;
	int node, prop, parent, off, len, out, ret;
	char *buf;

	ret = fdt_open_into(dtbo, ovl, size);
	if (ret)
		return ret;

	fdt_for_each_subnode(node, dtbo, 0) {
		name = fdt_get_name(dtbo, node, NULL);
		if (!name || !strncmp(name, "__", 2) || !strcmp(name, frag))
			continue;
		off = fdt_subnode_offset(ovl, 0, name);
		if (off >= 0) {
			ret = fdt_del_node(ovl, off);
			if (ret)
				return ret;
		}
	}

	parent = fdt_path_offset(dtbo, "/__local_fixups__");
	if (parent >= 0) {
		fdt_for_each_subnode(node, dtbo, parent) {
			name = fdt_get_name(dtbo, node, NULL);
			if (!name || !strcmp(name, frag))
				continue;
			off = fdt_path_offset(ovl, "/__local_fixups__");
			if (off >= 0)
				off = fdt_subnode_offset(ovl, off, name);
			if (off >= 0) {
				ret = fdt_del_node(ovl, off);
				if (ret)
					return ret;
			}
		}
	}

	parent = fdt_path_offset(dtbo, "/__symbols__");
	if (parent >= 0) {
		fdt_for_each_property_offset(prop, dtbo, parent) {
			val = fdt_getprop_by_offset(dtbo, prop, &name, &len);
			if (!val || !name ||
			    (len > 0 && !val[len - 1] && in_fragment(val, frag)))
				continue;
			off = fdt_path_offset(ovl, "/__symbols__");
			if (off >= 0) {
				ret = fdt_delprop(ovl, off, name);
				if (ret)
					return ret;
			}
		}
	}

	parent = fdt_path_offset(dtbo, "/__fixups__");
	if (parent < 0)
		return 0;

	fdt_for_each_property_offset(prop, dtbo, parent) {
		val = fdt_getprop_by_offset(dtbo, prop, &name, &len);
		if (!val || !name || len <= 0)
			continue;

		buf = malloc(len);
		if (!buf)
			return -FDT_ERR_NOSPACE;

		/* Keep only the stringlist entries that target @frag */
		out = 0;
		end = val + len;
		for (p = val; p < end; p += strnlen(p, end - p) + 1) {
			int slen = strnlen(p, end - p);

			if (p + slen == end)
				break;	/* not NUL-terminated */
			if (in_fragment(p, frag)) {
				memcpy(buf + out, p, slen + 1);
				out += slen + 1;
			}
		}

		off = fdt_path_offset(ovl, "/__fixups__");
		if (off < 0)
			ret = off;
		else if (out)
			ret = fdt_setprop(ovl, off, name, buf, out);
		else
			ret = fdt_delprop(ovl, off, name);
		free(buf);
		if (ret)
			return ret;
	}

	return 0;
}

/**
 * try_apply_overlay() - apply an overlay to a scratch copy of the base FDT
 * @fdt: base FDT, updated only if the overlay applies cleanly
 * @work: scratch buffer of @fdt_size bytes
 * @fdt_size: total size of @fdt
 * @ovl: scratch buffer of @dtbo_size bytes for the overlay copy
 * @dtbo: hypervisor-supplied overlay (read only)
 * @dtbo_size: total size of @dtbo
 * @frag: apply only this fragment, or NULL for the whole overlay
 *
 * fdt_overlay_apply() modifies the overlay and, on failure, leaves the
 * base tree in an undefined state. Work on copies of both and commit to
 * @fdt only on success.
 *
 * Return: 0 on success, negative libfdt error otherwise.
 */
static int try_apply_overlay(void *fdt, void *work, int fdt_size, void *ovl,
			     const void *dtbo, int dtbo_size, const char *frag)
{
	int ret;

	if (frag)
		ret = build_fragment_overlay(dtbo, ovl, dtbo_size, frag);
	else
		ret = fdt_open_into(dtbo, ovl, dtbo_size);
	if (ret)
		return ret;

	ret = fdt_open_into(fdt, work, fdt_size);
	if (ret)
		return ret;

	ret = fdt_overlay_apply(work, ovl);
	if (ret)
		return ret;

	return fdt_move(work, fdt, fdt_size);
}

/**
 * add_overlay_fdt() - Adds overlay FDT to base FDT.
 * @fdt_ptr: A pointer to the device tree header.
 * @dtbo_base_addr_ptr: The address of the new entry.
 *
 * The hypervisor DTBO carries several fragments: the /hypervisor node,
 * plus fixups for existing nodes such as rmlog-address/rmlog-size on
 * &qcom_tzlog (the Resource Manager log buffer), the watchdog, arch timer
 * and SCM nodes. Apply the whole overlay, as ABL does. If that fails
 * (e.g. one fragment targets a node this kernel DT doesn't have), fall
 * back to applying each fragment on its own so one bad fragment doesn't
 * cost the rest.
 *
 * Return: true if at least part of the overlay was applied.
 */
static bool add_overlay_fdt(struct fdt_header *fdt_ptr, void *dtbo_base_addr_ptr)
{
	const void *dtbo = dtbo_base_addr_ptr;
	void *work = NULL, *ovl = NULL;
	int ret, node, fdt_size, dtbo_size;
	int applied = 0, failed = 0;
	const char *name;

	/*
	 * dtbo_base_addr_ptr is a physical address from the hypervisor's
	 * primary_vm_info, in the same unmapped carve-out as hyp_info
	 * (see get_vm_data()) - map it before touching the FDT header.
	 */
	map_unmapped_region((phys_addr_t)(uintptr_t)dtbo, SZ_4K);

	ret = fdt_check_header(dtbo);
	if (ret) {
		log_err("hypervisor_fixup: bad DTBO header at %p: %s\n", dtbo,
			fdt_strerror(ret));
		return false;
	}

	dtbo_size = fdt_totalsize(dtbo);

	log_debug("hypervisor_fixup: applying DTBO overlay, base=0x%p size=0x%x\n",
		  dtbo, dtbo_size);

	/* Now that the real size is known, ensure the whole overlay is mapped */
	map_unmapped_region((phys_addr_t)(uintptr_t)dtbo, dtbo_size);

	/*
	 * Stay within the blob's current totalsize. boot_relocate_fdt()
	 * sized it to its LMB allocation (DTB + CONFIG_SYS_FDT_PAD), which
	 * may end right below the 4 GiB boundary; growing it with
	 * fdt_increase_size() would claim memory past that allocation, and
	 * copying the blob would then fault on unmapped memory.
	 */
	fdt_size = fdt_totalsize(fdt_ptr);

	work = malloc(fdt_size);
	ovl = malloc(dtbo_size);
	if (!work || !ovl) {
		log_err("hypervisor_fixup: out of memory\n");
		goto out;
	}

	ret = try_apply_overlay(fdt_ptr, work, fdt_size, ovl, dtbo, dtbo_size,
				NULL);
	if (!ret) {
		applied = 1;
		goto out;
	}

	log_warning("hypervisor_fixup: DTBO overlay failed (%s)%s, applying fragments individually\n",
		    fdt_strerror(ret),
		    ret == -FDT_ERR_NOSPACE ? ", increase CONFIG_SYS_FDT_PAD" :
		    fdt_path_offset(fdt_ptr, "/__symbols__") < 0 ?
		    ", base FDT has no /__symbols__" : "");

	fdt_for_each_subnode(node, dtbo, 0) {
		name = fdt_get_name(dtbo, node, NULL);
		if (!name || !strncmp(name, "__", 2) ||
		    fdt_subnode_offset(dtbo, node, "__overlay__") < 0)
			continue;

		ret = try_apply_overlay(fdt_ptr, work, fdt_size, ovl, dtbo,
					dtbo_size, name);
		if (ret) {
			log_warning("hypervisor_fixup: skipping DTBO %s: %s\n",
				    name, fdt_strerror(ret));
			failed++;
		} else {
			applied++;
		}
	}

out:
	free(ovl);
	free(work);

	log_debug("hypervisor_fixup: DTBO overlay %s (%d fragment(s) skipped), fdt size=0x%x\n",
		  applied ? "applied" : "failed", failed,
		  fdt_totalsize(fdt_ptr));

	return applied > 0;
}

/**
 * hypervisor_fixup_handler() - This function is responsible for updating
 * the device tree with the hypervisor boot information.
 * @fdt_ptr: A pointer to the device tree header.
 *
 * Return: None
 */
void hypervisor_fixup_handler(struct fdt_header *fdt_ptr)
{
	struct boot_param_list boot_params_list;
	int idx;
	int status = check_and_set_vm_data(&boot_params_list);

	log_debug("hypervisor_fixup_handler called\n");
	if (status != 0) {
		log_err("Failed to update HypData!! Status:%d\n", status);
		return;
	}

	if (is_vm_enabled) {
		if (!boot_params_list.hyp_dtbo_base_addr) {
			log_err("Error: HypOverlay DT is NULL\n");
			return;
		}

		for (idx = 0; idx < boot_params_list.num_hyp_dtbos; idx++) {
			bool ok;

			if (!boot_params_list.hyp_dtbo_base_addr[idx]) {
				log_err("Not overlaying hyp Dtbo :%d is null or Bad DT header\n",
					idx);
				continue;
			}

			ok = add_overlay_fdt(fdt_ptr,
					     (void *)boot_params_list
					     .hyp_dtbo_base_addr[idx]);
			log_debug("hypervisor_fixup: dtbo[%d] overlay %s\n",
				  idx, ok ? "applied" : "failed");
		}
	}
	log_debug("%s: Dtb apply overlay is success\n", __func__);
}
