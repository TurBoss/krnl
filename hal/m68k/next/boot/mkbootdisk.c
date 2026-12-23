// SPDX-License-Identifier: GPL-2.0-only
/*
 * Make a disk image or device bootable by the NeXT ROM: a label in block 0,
 * the nextboot image behind it and one partition over the rest of the disk.
 *
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 */

#include <arpa/inet.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <linux/fs.h>

#define LABEL_V3	0x646c5633	/* "dlV3" */
#define LABEL_SIZE	0x230
#define SECSIZE		1024
#define BOOT_SECTOR	32		/* behind the label copies the ROM looks for */

struct partition {
	uint32_t offset, size;
	uint16_t bsize, fsize;
	char opt, pad1;
	uint16_t cpg, density;
	int8_t minfree, newfs;
	char mountpt[16];
	int8_t automnt;
	char type[8];
	char pad2;
} __attribute__((packed));

struct label {
	uint32_t version, label_blkno, size;
	char label[24];
	uint32_t flags, tag;
	char name[24], type[24];
	uint32_t secsize, ntracks, nsectors, ncylinders, rpm;
	uint16_t front, back, ngroups, ag_size, ag_alts, ag_off;
	uint32_t boot_blkno[2];
	char kernel[24], hostname[32];
	char rootpartition, rwpartition;
	struct partition part[8];
	uint16_t checksum;
} __attribute__((packed));

static void die(const char *what)
{
	perror(what);
	exit(1);
}

static uint64_t disk_size(int fd)
{
	struct stat st;
	uint64_t size;

	if (fstat(fd, &st))
		die("stat");
	if (!S_ISBLK(st.st_mode))
		return st.st_size;
	if (ioctl(fd, BLKGETSIZE64, &size))
		die("BLKGETSIZE64");
	return size;
}

static uint16_t label_sum(const void *data, size_t size)
{
	const uint8_t *p = data;
	uint32_t sum = 0;
	size_t i;

	for (i = 0; i < size; i += 2)
		sum += (p[i] << 8) + p[i + 1];
	sum += sum >> 16;
	return sum;
}

int main(int argc, char **argv)
{
	uint32_t total, boot_secs, front;
	struct label l = {};
	struct stat st;
	int disk, image;
	ssize_t len;
	char *buf;

	if (sizeof(l) != LABEL_SIZE || argc != 3) {
		fprintf(stderr, "usage: %s DISK NEXTBOOT\n", argv[0]);
		return 1;
	}
	disk = open(argv[1], O_RDWR);
	if (disk < 0)
		die(argv[1]);
	image = open(argv[2], O_RDONLY);
	if (image < 0 || fstat(image, &st))
		die(argv[2]);

	total = disk_size(disk) / SECSIZE;
	boot_secs = (st.st_size + SECSIZE - 1) / SECSIZE;
	front = BOOT_SECTOR + boot_secs;
	if (front > 0x7fff || front >= total) {
		fprintf(stderr, "image of %u KiB does not fit\n", boot_secs);
		return 1;
	}

	l.version = htonl(LABEL_V3);
	l.size = htonl(total - front);
	strcpy(l.label, "krnl");
	strcpy(l.name, "krnl");
	strcpy(l.type, "fixed_rw_scsi");
	l.secsize = htonl(SECSIZE);
	l.ntracks = htonl(1);
	l.nsectors = htonl(16);
	l.ncylinders = htonl(total / 16);
	l.rpm = htonl(3600);
	l.front = htons(front);
	l.boot_blkno[0] = htonl(BOOT_SECTOR);
	l.boot_blkno[1] = htonl(-1);
	strcpy(l.kernel, "nextboot");
	strcpy(l.hostname, "krnl");
	l.rootpartition = 'a';
	l.rwpartition = 'a';
	memset(l.part, 0xff, sizeof(l.part));
	l.part[0] = (struct partition){
		.offset = 0, .size = htonl(total - front),
		.bsize = htons(8192), .fsize = htons(1024), .opt = 't',
		.cpg = htons(16), .density = htons(4096), .minfree = 5,
		.type = "ext2",
	};
	strcpy(l.part[0].mountpt, "/");
	l.checksum = htons(label_sum(&l, sizeof(l)));

	if (pwrite(disk, &l, sizeof(l), 0) != sizeof(l))
		die("label");

	buf = malloc(st.st_size);
	if (!buf)
		die("malloc");
	len = read(image, buf, st.st_size);
	if (len != st.st_size)
		die("read image");
	if (pwrite(disk, buf, len, (off_t)BOOT_SECTOR * SECSIZE) != len)
		die("boot image");
	printf("%s: boot image %u KiB, partition a at %u KiB, %u KiB\n",
	       argv[1], boot_secs, front, total - front);
	return close(disk) ? 1 : 0;
}
