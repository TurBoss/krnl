// SPDX-License-Identifier: GPL-2.0
/*
 * Make a PReP boot partition image from a raw binary bootwrapper, to be
 * dd'd onto a type 0x41 PReP boot partition, a disk or a floppy.
 *
 * Based on the former arch/ppc/boot/utils/mkprep.c by Cort Dougan,
 * Matt Porter and Peter Wahl.
 *
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PREP_IMAGE_OFFSET	0x400
#define PREP_PART_TABLE		0x1be
#define PREP_BOOT_ACTIVE	0x80
#define PREP_SYSTEM_PREP	0x41

static void store_le32(unsigned int v, unsigned char *p)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

int main(int argc, char *argv[])
{
	unsigned char hdr[PREP_IMAGE_OFFSET], *pe = hdr + PREP_PART_TABLE;
	unsigned char buf[4096];
	FILE *in, *out;
	long size;
	size_t n;

	if (argc != 3) {
		fprintf(stderr, "usage: %s <binary> <prep-image>\n", argv[0]);
		return 1;
	}

	in = fopen(argv[1], "rb");
	if (!in || fseek(in, 0, SEEK_END)) {
		perror(argv[1]);
		return 1;
	}
	size = ftell(in);
	if (size < 0 || fseek(in, 0, SEEK_SET)) {
		perror(argv[1]);
		return 1;
	}
	if (size > 0xffffffffL - PREP_IMAGE_OFFSET) {
		fprintf(stderr, "%s: image too large\n", argv[1]);
		return 1;
	}

	memset(hdr, 0, sizeof(hdr));

	/* entry point and load image size, in the boot record ... */
	store_le32(PREP_IMAGE_OFFSET, hdr);
	store_le32(size + PREP_IMAGE_OFFSET, hdr + 4);

	/* a single active PReP partition, CHS as for a 1.44MB floppy */
	pe[0] = PREP_BOOT_ACTIVE;
	pe[1] = 0;
	pe[2] = 2;
	pe[3] = 0;
	pe[4] = PREP_SYSTEM_PREP;
	pe[5] = 1;
	pe[6] = 18;
	pe[7] = 79;
	/* the PowerStack requires the partition to start at sector 0 */
	store_le32(0, pe + 8);
	/* firmware may only read the image within the partition */
	store_le32((size + PREP_IMAGE_OFFSET + 511) / 512, pe + 12);

	hdr[510] = 0x55;
	hdr[511] = 0xaa;

	/* ... and again in the second sector */
	memcpy(hdr + 512, hdr, 8);

	out = fopen(argv[2], "wb");
	if (!out) {
		perror(argv[2]);
		return 1;
	}
	if (fwrite(hdr, sizeof(hdr), 1, out) != 1)
		goto write_error;

	while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
		if (fwrite(buf, 1, n, out) != n)
			goto write_error;
	if (ferror(in)) {
		perror(argv[1]);
		return 1;
	}

	fclose(in);
	if (fclose(out))
		goto write_error;
	return 0;

write_error:
	perror(argv[2]);
	return 1;
}
