/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_PE_H
#define MINI_PE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define WIN_APP "/bin/winapp"
#define PE_LIMIT (8 * 1024 * 1024)

enum pe_type { NOT_EXE, PE_INVALID, PE_ARCH, PE_SUBSYSTEM, PE_MANAGED, PE_LARGE, PE_CONSOLE };

static inline bool exe_name(const char *name)
{
	const char *suffix = strrchr(name, '.');

	return suffix && !strcasecmp(suffix, ".exe");
}

/* This is a format/compatibility check, not a trust decision. Never run
 * files just because they end in .exe. Leave loading to a guest process.
 * Read only fixed-size fields, including when e_lfanew is beyond the hex
 * preview. PE fields and our x86-64 target are both little-endian.
 */
static inline uint16_t pe_word(const unsigned char *p)
{
	return p[0] | p[1] << 8;
}

static inline uint32_t pe_dword(const unsigned char *p)
{
	uint32_t n;

	memcpy(&n, p, sizeof(n));
	return n;
}

static inline enum pe_type pe_type(int fd, off_t size)
{
	unsigned char dos[64], header[24 + 96];
	const unsigned char *opt = header + 24;
	uint32_t pe, sections, length;

	if (size > PE_LIMIT)
		return PE_LARGE;
	if (pread(fd, dos, sizeof(dos), 0) != sizeof(dos) || memcmp(dos, "MZ", 2))
		return PE_INVALID;
	pe = pe_dword(dos + 60);
	if (pe < sizeof(dos) || pe > size ||
	    pread(fd, header, sizeof(header), pe) != sizeof(header) ||
	    memcmp(header, "PE\0\0", 4))
		return PE_INVALID;
	if (pe_word(header + 4) != 0x14c || pe_word(opt) != 0x10b)
		return PE_ARCH;
	length = pe_word(header + 20);
	sections = pe_word(header + 6);
	if (length < 96 || !sections || sections > 96 || pe + 24 + length + 40 * sections > size ||
	    !(pe_word(header + 22) & 2) || !pe_dword(opt + 16))
		return PE_INVALID;
	if ((pe_word(header + 22) & 0x2000) || pe_word(opt + 68) != 3)
		return PE_SUBSYSTEM;
	if (pe_dword(opt + 92) > 14) {
		uint32_t clr;

		if (length < 96 + 15 * 8 || pread(fd, &clr, 4, pe + sizeof(header) + 14 * 8) != 4)
			return PE_INVALID;
		if (clr)
			return PE_MANAGED;
	}
	return PE_CONSOLE;
}

#endif
