// SPDX-License-Identifier: GPL-2.0
/*
 * paradise_check.c - does the Paradise driver answer?
 *
 *   paradise_check            # auto-detect the random /dev node
 *   paradise_check /dev/abc123
 *
 * Output on a healthy device:
 *
 *   [+] Driver connected
 *   [+] Address: /dev/abc123 (abi 0x00010000, features 0x00000fff)
 *   [+] Driver closed
 *
 * Exit code: 0 driver answered, 1 no driver node found, 2 ioctl rejected.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/ioctl.h>

#include "paradise_abi.h"

/* The struct layouts are the binary contract: verify them at build time. */
_Static_assert(sizeof(struct pdr_hello) == 0x20, "pdr_hello");
_Static_assert(sizeof(struct pdr_rw) == 0x20, "pdr_rw");
_Static_assert(sizeof(struct pdr_batch_read) == 0x20, "pdr_batch_read");
_Static_assert(sizeof(struct pdr_bp_record) == 0x350, "pdr_bp_record");
_Static_assert(sizeof(struct pdr_bp_config) == 0x198, "pdr_bp_config");
_Static_assert(sizeof(struct pdr_ipi_regs) == 0x118, "pdr_ipi_regs");

static int is_candidate(const char *name)
{
	size_t i;

	if (strlen(name) != 6)
		return 0;
	for (i = 0; i < 6; i++) {
		char c = name[i];

		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
			return 0;
	}
	return 1;
}

static int try_node(const char *path)
{
	struct pdr_hello hello;
	int fd;

	fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -1;

	memset(&hello, 0, sizeof(hello));
	hello.magic = PARADISE_ABI_MAGIC;

	if (ioctl(fd, PARADISE_IOC_HELLO, &hello) < 0) {
		close(fd);
		return -2;
	}

	if (hello.magic != PARADISE_ABI_MAGIC) {
		close(fd);
		return -2;
	}

	hello.node[sizeof(hello.node) - 1] = '\0';
	printf("[+] Driver connected\n");
	printf("[+] Address: %s (abi 0x%08x, features 0x%08x, node %s)\n",
	       path, hello.version, hello.features, (char *)hello.node);
	close(fd);
	printf("[+] Driver closed\n");
	return 0;
}

static int autodetect(void)
{
	DIR *d;
	struct dirent *de;

	d = opendir("/dev");
	if (!d)
		return -1;

	while ((de = readdir(d)) != NULL) {
		char path[PATH_MAX];
		struct stat st;
		int rc;

		if (!is_candidate(de->d_name))
			continue;

		snprintf(path, sizeof(path), "/dev/%s", de->d_name);
		if (stat(path, &st) != 0 || !S_ISCHR(st.st_mode))
			continue;
		if ((st.st_mode & 0777) != 0600)
			continue;

		rc = try_node(path);
		if (rc == 0) {
			closedir(d);
			return 0;
		}
	}

	closedir(d);
	return -1;
}

int main(int argc, char **argv)
{
	int rc;

	if (argc > 1) {
		rc = try_node(argv[1]);
		if (rc == -1) {
			fprintf(stderr, "[-] cannot open %s: %s\n", argv[1],
				strerror(errno));
			return 1;
		}
		if (rc == -2) {
			fprintf(stderr, "[-] %s did not answer the handshake\n",
				argv[1]);
			return 2;
		}
		return 0;
	}

	if (autodetect() != 0) {
		fprintf(stderr, "[-] no driver node found in /dev\n");
		return 1;
	}
	return 0;
}
