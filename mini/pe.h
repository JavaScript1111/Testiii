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

/* A DOS stub with a copied PE header is not an application. Require a
 * complete section table, in-bounds data and an entry point backed by
 * actual bytes in executable code. Never allocate based on SizeOfImage.
 */
static inline bool pe_sections(int fd, off_t size, const unsigned char *opt,
			       uint32_t table, uint32_t count)
{
	unsigned char records[96][40];
	uint32_t headers = pe_dword(opt + 60), image = pe_dword(opt + 56);
	uint32_t start = pe_dword(opt + 16);
	bool entry = false;

	if (!count || count > 96 || headers > size || headers < table + count * 40 ||
	    start < headers || start >= image ||
	    pread(fd, records, count * 40, table) != count * 40)
		return false;
	for (uint32_t i = 0; i < count; i++) {
		const unsigned char *r = records[i];
		uint32_t addr = pe_dword(r + 12), len = pe_dword(r + 8);
		uint32_t offset = pe_dword(r + 20), raw = pe_dword(r + 16);

		if (addr > image || len > image - addr ||
		    (raw && (offset < headers || offset > size || raw > size - offset)))
			return false;
		if (start >= addr && start - addr < raw && (!len || start - addr < len) &&
		    (pe_dword(r + 36) & 0x20000000)) /* IMAGE_SCN_MEM_EXECUTE */
			entry = true;
	}
	return entry;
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
	if (length < 96 || pe_dword(opt + 92) > (length - 96) / 8 ||
	    !(pe_word(header + 22) & 2))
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
	return pe_sections(fd, size, opt, pe + 24 + length, sections) ? PE_CONSOLE : PE_INVALID;
}

#endif
