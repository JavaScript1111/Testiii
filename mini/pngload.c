// SPDX-License-Identifier: GPL-2.0-only
/* Minimal PNG loader for the desktop background import:8-bit
 * truecolour (with or without alpha), non-interlaced images up to
 * MAX_PNG bytes. The whole file arrives in one preview reply, so the
 * decoder walks the chunk list, checks every CRC, inflates the image
 * data with a small RFC1951 decoder and unhooks the scanlines. */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PNG (512 * 1024)
#define MAX_DIM 4096

/* --- crc32 (PNG section 3.4) -------------------------------------------- */

static uint32_t crc_table[256];
static bool crc_ready;

static void crc_build(void)
{
	for (uint32_t n = 0; n < 256; n++) {
		uint32_t c = n;

		for (int k = 0; k < 8; k++)
			c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
		crc_table[n] = c;
	}
	crc_ready = true;
}

static uint32_t crc32_buf(const uint8_t *p, size_t n)
{
	uint32_t c = 0xffffffffu;

	while (n--)
		c = crc_table[(c ^ *p++) & 0xff] ^ (c >> 8);
	return c ^ 0xffffffffu;
}

/* --- inflate (RFC 1950 wrapper, RFC 1951 codes) -------------------------- */

struct bits {
	const uint8_t *buf;
	size_t n, pos;
	unsigned acc;
	int have;
	bool bad;
};

static int getbit(struct bits *b)
{
	int bit;

	if (!b->have) {
		if (b->pos >= b->n) {
			b->bad = true;
			return 0;
		}
		b->acc = b->buf[b->pos++];
		b->have = 8;
	}
	b->have--;
	bit = (int)(b->acc & 1u);
	b->acc >>= 1;
	return bit;
}

static unsigned getbits(struct bits *b, int n)
{
	unsigned v = 0;

	for (int i = 0; i < n; i++)
		v |= (unsigned)getbit(b) << i;
	return v;
}

#define MAXBITS 15

struct huff {
	uint16_t counts[16];
	uint16_t symbols[288];
};

static int huff_build(struct huff *h, const uint8_t *lengths, int n)
{
	int offs[16], left = 1;

	memset(h, 0, sizeof(*h));
	for (int i = 0; i < n; i++)
		h->counts[lengths[i] & 15]++;
	if (h->counts[0] == (uint16_t)n)
		return 0;
	if (h->counts[1] & 1)
		return -1;
	h->counts[0] = 0;
	for (int i = 1; i < 16; i++) {
		left = (left << 1) - h->counts[i];
		if (left < 0)
			return -1;
	}
	offs[1] = 0;
	for (int i = 1; i < 15; i++)
		offs[i + 1] = offs[i] + h->counts[i];
	for (int i = 0; i < n; i++)
		if (lengths[i])
			h->symbols[offs[lengths[i]]++] = (uint16_t)i;
	return 0;
}

static int huff_sym(struct bits *b, const struct huff *h)
{
	int code = 0, first = 0, index = 0;

	for (int len = 1; len <= MAXBITS; len++) {
		int count;

		code |= getbit(b);
		count = h->counts[len];
		if (code - first < count)
			return h->symbols[index + (code - first)];
		index += count;
		first = (first + count) << 1;
		code <<= 1;
	}
	return -1;
}

static int inflate(const uint8_t *src, size_t n, uint8_t *dst, size_t cap,
		   size_t *out)
{
	static const uint16_t lbase[29] = {
		3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35,
		43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
	};
	static const uint8_t lext[29] = {
		0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
		4, 4, 4, 4, 5, 5, 5, 5, 0
	};
	static const uint16_t dbase[30] = {
		1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
		257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
		12289, 16385, 24577
	};
	static const uint8_t dext[30] = {
		0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8,
		9, 9, 10, 10, 11, 11, 12, 12, 13, 13
	};
	struct bits b;
	struct huff lit, dist;
	size_t o = 0, start = 2;
	bool done = false;

	/* RFC 1950 wrapper: validate the zlib header, honour FDICT. */
	if (n < 2 || (src[0] & 15) != 8 || ((unsigned)src[0] * 256 + src[1]) % 31)
		return -1;
	if (src[1] & 32)
		start += 4;
	if (start >= n)
		return -1;
	b.buf = src + start;
	b.n = n - start;
	b.pos = 0;
	b.acc = 0;
	b.have = 0;
	b.bad = false;

	while (!done) {
		int final = getbit(&b);
		int type = getbit(&b) | (getbit(&b) << 1);

		if (b.bad)
			return -1;
		if (type == 0) {
			unsigned len;

			b.have = 0;
			b.acc = 0;
			if (b.pos + 4 > b.n)
				return -1;
			len = (unsigned)b.buf[b.pos] | ((unsigned)b.buf[b.pos + 1] << 8);
			b.pos += 4;
			if (b.pos + len > b.n || o + len > cap)
				return -1;
			memcpy(dst + o, b.buf + b.pos, len);
			o += len;
			b.pos += len;
		} else if (type == 1 || type == 2) {
			if (type == 1) {
				uint8_t lengths[288];

				for (int i = 0; i < 144; i++)
					lengths[i] = 8;
				for (int i = 144; i < 256; i++)
					lengths[i] = 9;
				for (int i = 256; i < 280; i++)
					lengths[i] = 7;
				for (int i = 280; i < 288; i++)
					lengths[i] = 8;
				if (huff_build(&lit, lengths, 288))
					return -1;
				for (int i = 0; i < 30; i++)
					lengths[i] = 5;
				if (huff_build(&dist, lengths, 30))
					return -1;
			} else {
				static const uint8_t order[19] = {
					16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11,
					4, 12, 3, 13, 2, 14, 1, 15
				};
				uint8_t clen[19] = { 0 }, lengths[320];
				struct huff cl;
				int hlit, hdist, hclen, nlen = 0;

				hlit = (int)getbits(&b, 5) + 257;
				hdist = (int)getbits(&b, 5) + 1;
				hclen = (int)getbits(&b, 4) + 4;
				for (int i = 0; i < hclen; i++)
					clen[order[i]] = (uint8_t)getbits(&b, 3);
				if (huff_build(&cl, clen, 19))
					return -1;
				while (nlen < hlit + hdist) {
					int sym = huff_sym(&b, &cl);

					if (sym < 0 || b.bad)
						return -1;
					if (sym < 16) {
						lengths[nlen++] = (uint8_t)sym;
					} else if (sym == 16) {
						int rep = 3 + (int)getbits(&b, 2);

						if (!nlen)
							return -1;
						while (rep-- && nlen < 320)
							lengths[nlen] = lengths[nlen - 1],
							nlen++;
					} else {
						int rep = (sym == 17 ? 3 + (int)getbits(&b, 3)
								  : 11 + (int)getbits(&b, 7));

						while (rep-- && nlen < 320)
							lengths[nlen++] = 0;
					}
				}
				if (nlen < hlit || huff_build(&lit, lengths, hlit))
					return -1;
				if (huff_build(&dist, lengths + hlit, hdist))
					return -1;
			}
			for (;;) {
				int sym = huff_sym(&b, &lit);

				if (sym < 0 || b.bad)
					return -1;
				if (sym < 256) {
					if (o >= cap)
						return -1;
					dst[o++] = (uint8_t)sym;
				} else if (sym == 256) {
					break;
				} else {
					int len, dsym, distv;

					sym -= 257;
					if (sym >= 29)
						return -1;
					len = lbase[sym] + (int)getbits(&b, lext[sym]);
					dsym = huff_sym(&b, &dist);
					if (dsym < 0 || dsym >= 30 || b.bad)
						return -1;
					distv = dbase[dsym] + (int)getbits(&b, dext[dsym]);
					if (distv <= 0 || (size_t)distv > o)
						return -1;
					while (len--) {
						if (o >= cap)
							return -1;
						dst[o] = dst[o - (size_t)distv];
						o++;
					}
				}
			}
		} else {
			return -1;
		}
		done = final != 0;
	}
	if (b.bad)
		return -1;
	*out = o;
	return 0;
}

/* --- PNG container ------------------------------------------------------- */

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

/* Decode into a fresh buffer with a padded stride, or NULL on anything
 * outside the supported profile. The caller takes ownership. */
uint32_t *png_load(const void *data, size_t bytes, int *out_w, int *out_h)
{
	static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	const uint8_t *p = data;
	uint8_t *idat = NULL, *raw = NULL;
	uint32_t *px = NULL;
	size_t off = 8, idat_len = 0, raw_len = 0, need;
	int w = 0, h = 0, depth = 0, color = 0, interlace = 0;
	bool header = false;
	int cpp;

	if (!crc_ready)
		crc_build();
	if (bytes < 8 || memcmp(p, sig, 8) || bytes > MAX_PNG)
		return NULL;
	while (off + 12 <= bytes) {
		uint32_t len = rd32(p + off);
		const uint8_t *type, *body;
		uint32_t want, got;

		if ((uint64_t)off + 12 + len > bytes)
			goto fail;
		type = p + off + 4;
		body = p + off + 8;
		want = rd32(p + off + 8 + len);
		got = crc32_buf(type, (size_t)len + 4);
		if (want != got)
			goto fail;
		if (!memcmp(type, "IHDR", 4)) {
			if (len != 13)
				goto fail;
			w = (int)rd32(body);
			h = (int)rd32(body + 4);
			depth = body[8];
			color = body[9];
			interlace = body[12];
			header = true;
		} else if (!memcmp(type, "IDAT", 4)) {
			if ((uint64_t)idat_len + len > bytes)
				goto fail;
			uint8_t *grown = realloc(idat, idat_len + len);

			if (!grown)
				goto fail;
			idat = grown;
			memcpy(idat + idat_len, body, len);
			idat_len += len;
		} else if (!memcmp(type, "IEND", 4)) {
			break;
		}
		off += 12 + len;
	}
	if (!header || w <= 0 || h <= 0 || w > MAX_DIM || h > MAX_DIM)
		goto fail;
	if (depth != 8 || interlace != 0)
		goto fail;
	if (color != 2 && color != 6)
		goto fail;
	cpp = color == 6 ? 4 : 3;
	need = (size_t)h * ((size_t)w * cpp + 1);
	raw = malloc(need);
	if (!raw || !idat || inflate(idat, idat_len, raw, need, &raw_len) ||
	    raw_len != need)
		goto fail;
	/* Un-filter in place: each scanline starts with its filter byte. */
	for (int y = 0; y < h; y++) {
		uint8_t *row = raw + (size_t)y * ((size_t)w * cpp + 1) + 1;
		uint8_t *up = y ? raw + (size_t)(y - 1) * ((size_t)w * cpp + 1) + 1 : NULL;
		int filt = raw[(size_t)y * ((size_t)w * cpp + 1)];
		int stride = w * cpp;

		if (filt > 4)
			goto fail;
		for (int x = 0; x < stride; x++) {
			int a = x >= cpp ? row[x - cpp] : 0;
			int b = up ? up[x] : 0;
			int c = up && x >= cpp ? up[x - cpp] : 0;
			int v = row[x];

			switch (filt) {
			case 0:
				break;
			case 1:
				v += a;
				break;
			case 2:
				v += b;
				break;
			case 3:
				v += (a + b) >> 1;
				break;
			default: {
				int pr = a + b - c;
				int pa = pr > a ? pr - a : a - pr;
				int pb = pr > b ? pr - b : b - pr;
				int pc = pr > c ? pr - c : c - pr;

				v += pa <= pb && pa <= pc ? a : (pb <= pc ? b : c);
				break;
			}
			}
			row[x] = (uint8_t)v;
		}
	}
	/* Convert to padded RGBA rows, compositing alpha over white. */
	{
		int stride = (w + 3) & ~3;

		px = calloc((size_t)stride * h, sizeof(uint32_t));
		if (!px)
			goto fail;
		for (int y = 0; y < h; y++) {
			const uint8_t *row = raw + (size_t)y * ((size_t)w * cpp + 1) + 1;
			uint32_t *dst = px + (size_t)y * stride;

			for (int x = 0; x < w; x++) {
				const uint8_t *s = row + (size_t)x * cpp;
				unsigned alpha = cpp == 4 ? s[3] : 255;
				unsigned inv = 255 - alpha;

				dst[x] = 0xff000000u |
					 ((unsigned)((s[0] * alpha + 255 * inv) / 255) << 16) |
					 ((unsigned)((s[1] * alpha + 255 * inv) / 255) << 8) |
					 (unsigned)((s[2] * alpha + 255 * inv) / 255);
			}
		}
	}
	free(raw);
	free(idat);
	*out_w = w;
	*out_h = h;
	return px;
fail:
	free(raw);
	free(idat);
	free(px);
	return NULL;
}
