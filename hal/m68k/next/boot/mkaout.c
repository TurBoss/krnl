// SPDX-License-Identifier: GPL-2.0-only
/*
 * Prepend the OMAGIC a.out header the NeXT ROM requires to a raw binary.
 *
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put_be32(unsigned char *p, uint32_t v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}

int main(int argc, char **argv)
{
	unsigned char hdr[32] = { 0 }, buf[65536];
	FILE *in, *out;
	long size;
	size_t n;

	if (argc != 4) {
		fprintf(stderr, "usage: %s binary entry output\n", argv[0]);
		return 1;
	}

	in = fopen(argv[1], "rb");
	if (!in || fseek(in, 0, SEEK_END) || (size = ftell(in)) < 0) {
		perror(argv[1]);
		return 1;
	}
	rewind(in);

	/* a_magic, a_text, a_data, a_bss, a_syms, a_entry, a_trsize, a_drsize */
	put_be32(hdr, 0x00000107);
	put_be32(hdr + 4, (uint32_t)size);
	put_be32(hdr + 20, (uint32_t)strtoul(argv[2], NULL, 0));

	out = fopen(argv[3], "wb");
	if (!out || fwrite(hdr, sizeof(hdr), 1, out) != 1) {
		perror(argv[3]);
		return 1;
	}
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
		if (fwrite(buf, 1, n, out) != n) {
			perror(argv[3]);
			return 1;
		}
	}
	if (ferror(in) || fclose(out)) {
		perror(argv[3]);
		return 1;
	}
	fclose(in);
	return 0;
}
