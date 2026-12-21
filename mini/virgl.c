// SPDX-License-Identifier: GPL-2.0-only
/* VirGL command stream (virgl_protocol.h, virgl_hw.h). Object-space
 * geometry stays in the VBO until a different model is selected.
 */
#include "virgl.h"
#include <ctype.h>
#include <string.h>

#define CMD(op, type, len) ((op) | ((type) << 8) | ((len) << 16))
#define CREATE(type, len) CMD(1, type, len)
#define BIND(type) CMD(2, type, 1)

enum object { BLEND = 1, RASTER = 2, DSA = 3, SHADER = 4, ELEMENTS = 5, SURFACE = 8 };
enum handle {
	TARGET = 1, ZBUF, VS, FS, ATTRIBUTES, OPAQUE, DEPTH_TEST, FILL, SCANOUT, NO_DEPTH
};

static unsigned int points, resident;
static uint32_t view_x, view_y;

_Static_assert(sizeof(struct vertex) == 28, "Expected position, normal and RGBA8");
_Static_assert(sizeof(struct transform) == 80, "Expected five vec4 uniforms");
#define SET_CONSTANTS CMD(12, 0, 22), 0, 0
#define AFTER_CONSTANTS (3 + sizeof(struct transform) / 4)

/* VirGL alone proves neither hardware nor software rendering. Look for
 * known software paths first (including LLVMPIPE in upper case). Leave
 * unknown or missing renderer strings unclassified. Never display escapes.
 */
enum gl_device virgl_device(const struct virgl_caps *caps, char name[64])
{
	static const char *const software[] = {
		"llvmpipe", "softpipe", "swrast", "lavapipe", "swiftshader", "software",
		"microsoft basic", "warp", "swr (", "gdi generic", "cpu",
	};
	static const char *const hardware[] = {
		"intel", "radeon", "nvidia", "geforce", "adreno", "mali-", "apple m", "v3d",
	};
	char lower[sizeof(caps->renderer)];
	size_t n = strnlen(caps->renderer, sizeof(lower));

	name[0] = 0;
	if (caps->max_version != 2 || n == sizeof(lower))
		return GL_UNKNOWN;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = caps->renderer[i];

		if (c < 32 || c > 126)
			return GL_UNKNOWN;
		lower[i] = tolower(c);
	}
	lower[n] = 0;
	memcpy(name, caps->renderer, n + 1);
	for (size_t i = 0; i < ARRAY_SIZE(software); i++)
		if (strstr(lower, software[i]))
			return GL_CPU;
	if (strstr(lower, "virgl") || strstr(lower, "virtual") || strstr(lower, "svga"))
		return GL_UNKNOWN;
	for (size_t i = 0; i < ARRAY_SIZE(hardware); i++)
		if (strstr(lower, hardware[i]))
			return GL_GPU;
	return GL_UNKNOWN;
}

static uint32_t bits(float f)
{
	uint32_t word;

	memcpy(&word, &f, sizeof(word));
	return word;
}

static bool shader(uint32_t handle, uint32_t stage, const char *text)
{
	uint32_t bytes = strlen(text) + 1, words = (bytes + 3) / 4;
	uint32_t cmd[128] = {
		CREATE(SHADER, 5 + words), handle, stage, bytes, 128, 0,
	};

	if (words > ARRAY_SIZE(cmd) - 6)
		return false;
	memcpy(cmd + 6, text, bytes);
	return gpu_commands(cmd, (6 + words) * 4);
}

/* RESOURCE_INLINE_WRITE owns the data until the ioctl copies it. Reuse
 * the same staging area for the initial probe, pointer and model changes.
 */
static uint32_t upload[12 + POINTER_FIRST * sizeof(struct vertex) / 4];

static void put_vertex(unsigned int i, struct vertex v)
{
	memcpy(upload + 12 + i * (sizeof(v) / 4), &v, sizeof(v));
}

static bool write_vertices(uint32_t vertices, unsigned int first, unsigned int count)
{
	unsigned int bytes = count * sizeof(struct vertex);
	uint32_t header[] = {
		CMD(9, 0, 11 + bytes / 4), vertices, 0, 0, bytes, 0,
		first * sizeof(struct vertex), 0, 0, bytes, 1, 1,
	};

	memcpy(upload, header, sizeof(header));
	return gpu_commands(upload, sizeof(header) + bytes);
}

/* Cache the cursor in the unused end of the vertex buffer. Keep the
 * antialiased white fill over a solid black silhouette, like a hardware
 * pointer. Blending a translucent outline with the changing scene leaves
 * a tinted fringe that cannot be neutralized without sampling the scene.
 */
static bool upload_pointer(uint32_t vertices, const struct pointer_shape *shape)
{
	if (shape->width > POINTER_SIDE || shape->height > POINTER_SIDE)
		return false;
	points = 0;
	for (int y = 0; y < shape->height; y++) {
		for (int x = 0; x < shape->width; x++) {
			int i = y * shape->width + x;
			unsigned int gray = shape->fill[i];

			if (shape->outline[i] < 128 && gray < 128)
				continue;
			put_vertex(points++, (struct vertex){
				.position = { (2 * x + 1.f) / POINTER_SIDE - 1,
					      (2 * y + 1.f) / POINTER_SIDE - 1, 0 },
				.rgba = 0xff000000 | gray * 0x010101,
			});
		}
	}
	return points && write_vertices(vertices, POINTER_FIRST, points);
}

bool virgl_pointer(int x, int y)
{
	/* Same shader, but no lighting or camera transform on the cursor. */
	static const struct transform identity = {
		.x.xyz.x = 1, .y.xyz.y = 1, .z.xyz.z = 1, .w.w = 1, .light.w = 1,
	};
	float half = POINTER_SIDE * .5f;
	uint32_t s = bits(half), z = bits(.5f);
	uint32_t cmd[] = {
		SET_CONSTANTS,
		[AFTER_CONSTANTS] = CMD(5, 0, 3), 1, 0, SCANOUT,
		CMD(4, 0, 7), 0, s, s, z, bits(x + half), bits(y + half), z,
		BIND(DSA), NO_DEPTH,
		CMD(8, 0, 12), POINTER_FIRST, points, 0, 0, 1, 0, 0, 0, 0,
		POINTER_FIRST, POINTER_FIRST + points - 1, 0,
		/* Keep both the scene texture and the depth attachment cursor-free. */
		CMD(5, 0, 3), 1, ZBUF, TARGET,
		CMD(4, 0, 7), 0, view_x, view_y, z, view_x, view_y, z,
		BIND(DSA), DEPTH_TEST,
	};

	memcpy(cmd + 3, &identity, sizeof(identity));
	return gpu_commands(cmd, sizeof(cmd));
}

/* One small submission per frame: vertex constants, CLEAR with depth 1,
 * DRAW_VBO TRIANGLES. No per-frame mapping, VBO writes or pixel reads.
 */
static bool render(const struct transform *transform, unsigned int count)
{
	uint32_t cmd[] = {
		SET_CONSTANTS,
		[AFTER_CONSTANTS] = CMD(7, 0, 8), 5,
		bits((SKY >> 16) / 255.f), bits((SKY >> 8 & 255) / 255.f),
		bits((SKY & 255) / 255.f), bits(1), 0, 0x3ff00000, 0,
		CMD(8, 0, 12), 0, count, 4, 0, 1, 0, 0, 0, 0, 0, count - 1, 0,
	};

	memcpy(cmd + 3, transform, sizeof(*transform));
	return gpu_commands(cmd, sizeof(cmd));
}

/* Only the transformed, depth-tested, half-lit near triangle produces
 * PROBE_RGB at (width/2,height/4). Draw the far green triangle last.
 */
static bool probe(uint32_t vertices)
{
	static const struct transform t = {
		.x.xyz.x = 1, .y.xyz.y = -1, .z.xyz.z = 1, .w.w = 1,
		.light = { { 0, 0, .25f }, .25f },
	};
	static const struct vec corners[] = { { -.8f, .8f, 0 }, { 0, -.1f, 0 }, { .8f, .8f, 0 } };

	for (int i = 0; i < 6; i++) {
		struct vec p = corners[i % 3];

		p.z = i < 3 ? 0 : .5f;
		put_vertex(i, (struct vertex){ p, { 0, 0, 1 }, i < 3 ? 0xff4080ec : 0xff00ff00 });
	}
	return write_vertices(vertices, 0, 6) && render(&t, 6);
}

bool virgl_setup(int w, int h, uint32_t color, uint32_t depth, uint32_t vertices,
		 uint32_t front, const struct pointer_shape *pointer)
{
	/* RGB32 vertex input supplies an implicit W of 1. Normal and material
	 * are constant per face. The GPU also does back-face culling and depth.
	 */
	const char *vs = "VERT\nDCL IN[0..2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
			 "DCL CONST[0..4]\nDCL TEMP[0]\n"
			 "DP4 OUT[0].x, IN[0], CONST[0]\nDP4 OUT[0].y, IN[0], CONST[1]\n"
			 "DP4 OUT[0].z, IN[0], CONST[2]\nDP4 OUT[0].w, IN[0], CONST[3]\n"
			 "DP3_SAT TEMP[0], IN[1], CONST[4]\n"
			 "ADD_SAT TEMP[0], TEMP[0], CONST[4].wwww\n"
			 "MUL OUT[1], IN[2], TEMP[0]\nEND\n";
	const char *fs = "FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR[0]\n"
			 "MOV OUT[0], IN[0]\nEND\n";
	uint32_t x = bits(w * .5f), y = bits(h * .5f), z = bits(.5f);
	uint32_t setup[] = {
		CREATE(SURFACE, 5), SCANOUT, front, BGRX8_UNORM, 0, 0,
		CREATE(DSA, 5), NO_DEPTH, 0, 0, 0, 0,
		CREATE(SURFACE, 5), TARGET, color, BGRX8_UNORM, 0, 0,
		CREATE(SURFACE, 5), ZBUF, depth, Z24X8_UNORM, 0, 0,
		CMD(5, 0, 3), 1, ZBUF, TARGET,
		CMD(4, 0, 7), 0, x, y, z, x, y, z,
		CREATE(ELEMENTS, 13), ATTRIBUTES,
		0, 0, 0, RGB32_FLOAT,
		offsetof(struct vertex, normal), 0, 0, RGB32_FLOAT,
		offsetof(struct vertex, rgba), 0, 0, RGBA8_UNORM,
		BIND(ELEMENTS), ATTRIBUTES,
		CMD(6, 0, 3), sizeof(struct vertex), 0, vertices,
		CREATE(BLEND, 11), OPAQUE, 0, 0, 15 << 27, 0, 0, 0, 0, 0, 0, 0,
		BIND(BLEND), OPAQUE,
		CREATE(DSA, 5), DEPTH_TEST, 1 | 2 | (1 << 2), 0, 0, 0, /* LESS + write */
		BIND(DSA), DEPTH_TEST,
		/* Clip depth, cull back faces, CCW front in window coordinates. */
		CREATE(RASTER, 9), FILL, 2 | (2 << 8) | (1 << 15) | (3 << 29),
		bits(1), 0, 0, bits(1), 0, 0, 0,
		BIND(RASTER), FILL,
		CMD(31, 0, 2), VS, 0, CMD(31, 0, 2), FS, 1,
	};

	view_x = x;
	view_y = y;
	resident = UINT32_MAX;
	return shader(VS, 0, vs) && shader(FS, 1, fs) &&
	       gpu_commands(setup, sizeof(setup)) && upload_pointer(vertices, pointer) &&
	       probe(vertices);
}

bool virgl_draw(uint32_t vertices, const struct mesh *mesh)
{
	static struct transform last;

	if (!mesh->count || mesh->count > MAX_TRIANGLES)
		return false;
	/* A paused scene survives full desktop repaints, even behind Start. */
	if (resident == mesh->id && !memcmp(&last, &mesh->transform, sizeof(last)))
		return true;
	if (resident != mesh->id) {
		for (unsigned int i = 0; i < mesh->count; i++) {
			const struct triangle *f = &mesh->faces[i];
			uint32_t c = f->color;
			uint32_t rgba = 0xff000000 | (c & 255) << 16 | (c & 0xff00) | (c >> 16);

			for (int j = 0; j < 3; j++) {
				struct vec p = mesh->positions[f->index[j]];

				put_vertex(3 * i + j, (struct vertex){ p, f->normal, rgba });
			}
		}
		if (!write_vertices(vertices, 0, 3 * mesh->count))
			return false;
		resident = mesh->id;
	}
	if (!render(&mesh->transform, 3 * mesh->count))
		return false;
	last = mesh->transform;
	return true;
}
