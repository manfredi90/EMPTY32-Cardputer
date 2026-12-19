/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The bank image (built by tools/make_bank_image.py into the build directory), in flash rodata, 16-aligned. */
    .section .rodata.e32bank, "a"
    .balign 16
    .global e32_bank_image
e32_bank_image:
    .incbin BANK_IMAGE_PATH
    .global e32_bank_image_end
e32_bank_image_end:
