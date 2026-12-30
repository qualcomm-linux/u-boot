/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */

ENTRY(CONFIG_PLATFORM_ELFENTRY)

PHDRS {
	data PT_LOAD FLAGS(7);
}

SECTIONS {
	. = CONFIG_PLATFORM_ELFENTRY;
	.data : {
		*(.data*)
		/* TME IMGAUTH needs p_filesz to be a multiple of 4K. */
		. = ALIGN(0x1000);
	} :data
}
