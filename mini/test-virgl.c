// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the exact guest command stream with a headless host GL driver.
 * This tests VirGL, not the presence of physical GPU hardware on the runner.
 */
#include "models.h"
#include "virgl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <virglrenderer.h>

#define REQUIRE(expr) do { \
	if (!(expr)) { \
		fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
		exit(1); \
	} \
} while (0)

enum { COLOR = 1, DEPTH, VERTICES, FRONT };
static uint32_t image[VIEW_H][VIEW_W], cpu[VIEW_H][MAX_WIDTH];
static int writes;
static size_t sent;

static void fence(void *cookie, uint32_t id)
{
	(void)cookie;
	(void)id;
}

static void surface(int id, int format, int bind)
{
	struct virgl_renderer_resource_create_args args = {
		.handle = id, .target = id == VERTICES ? 0 : 2, .format = format, .bind = bind,
		.width = id == VERTICES ? VBO_BYTES : VIEW_W,
		.height = id == VERTICES ? 1 : VIEW_H, .depth = 1, .array_size = 1,
	};

	REQUIRE(!virgl_renderer_resource_create(&args, NULL, 0));
	virgl_renderer_ctx_attach_resource(1, id);
}

bool gpu_commands(const uint32_t *words, size_t bytes)
{
	REQUIRE(bytes && !(bytes % 4));
	for (size_t i = 0; i < bytes / 4;) {
		writes += (words[i] & 255) == 9;
		i += 1 + (words[i] >> 16);
		REQUIRE(i <= bytes / 4);
	}
	sent += bytes;
	return !virgl_renderer_submit_cmd((void *)words, 1, bytes / 4);
}

static void readback(int id)
{
	struct iovec iov = { .iov_base = image, .iov_len = sizeof(image) };

	virgl_renderer_get_rect(id, &iov, 1, 0, 0, 0, VIEW_W, VIEW_H);
}

static void compare(const struct mesh *mesh)
{
	int pixels = 0, errors = 0;

	readback(COLOR);
	rasterize(cpu[0], VIEW_W, VIEW_H, mesh, false);
	for (int i = 0; i < VIEW_H; i++) {
		for (int j = 0; j < VIEW_W; j++) {
			uint32_t a = cpu[i][j], b = image[i][j] & 0xffffff;

			pixels += a != SKY;
			for (int k = 0; k < 3; k++, a >>= 8, b >>= 8) {
				if (abs((int)(a & 255) - (int)(b & 255)) > 2) {
					errors++;
					break;
				}
			}
		}
	}
	/* Allow small differences in the coverage of boundary pixels. */
	printf("Model %u: %d pixels; %d differences; %zu bytes\n", mesh->id, pixels, errors, sent);
	REQUIRE(pixels > 4000 && errors < pixels / 100);
}

static void check_names(void)
{
	static const struct {
		char name[64];
		enum gl_device expected;
	} cases[] = {
		{ "Mesa Intel(R) UHD Graphics 620", GL_GPU },
		{ "AMD Radeon RX 6600 (radeonsi, LLVM 18.1.3)", GL_GPU },
		{ "NVIDIA GeForce GTX 1080/PCIe/SSE2", GL_GPU },
		{ "LLVMPIPE (LLVM 18, 256 bits)", GL_CPU },
		{ "softpipe", GL_CPU },
		{ "ANGLE (Intel, SwiftShader Device)", GL_CPU },
		{ "virgl (Mesa Intel(R))", GL_UNKNOWN },
		{ "SVGA3D; build: RELEASE", GL_UNKNOWN },
		{ "OpenGL", GL_UNKNOWN },
		{ "", GL_UNKNOWN },
	};
	struct virgl_caps caps = { .max_version = 2 };
	char name[64];

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		memcpy(caps.renderer, cases[i].name, sizeof(caps.renderer));
		REQUIRE(virgl_device(&caps, name) == cases[i].expected);
		REQUIRE(!strcmp(name, cases[i].name));
	}
	memset(caps.renderer, 'a', sizeof(caps.renderer));
	REQUIRE(virgl_device(&caps, name) == GL_UNKNOWN && !name[0]);
	strcpy(caps.renderer, "NVIDIA\n");
	REQUIRE(virgl_device(&caps, name) == GL_UNKNOWN && !name[0]);
	caps.max_version = 1;
	strcpy(caps.renderer, "NVIDIA");
	REQUIRE(virgl_device(&caps, name) == GL_UNKNOWN && !name[0]);
}

static void check_driver(void)
{
	uint32_t version, size;
	struct virgl_caps *caps;
	char name[64];
	enum gl_device kind;

	/* Ask the live renderer, not just synthetic strings. Older hosts may
	 * expose no name. A software-only run must never identify as a GPU.
	 */
	virgl_renderer_get_cap_set(2, &version, &size);
	REQUIRE(version >= 2 && size);
	caps = calloc(1, size > sizeof(*caps) ? size : sizeof(*caps));
	REQUIRE(caps);
	virgl_renderer_fill_caps(2, 2, caps);
	kind = virgl_device(caps, name);
	printf("Host OpenGL: %s (%s)\n", name,
	       kind == GL_GPU ? "GPU" : kind == GL_CPU ? "CPU" : "unknown");
	if (getenv("LIBGL_ALWAYS_SOFTWARE") && !strcmp(getenv("LIBGL_ALWAYS_SOFTWARE"), "1"))
		REQUIRE(kind != GL_GPU);
	free(caps);
}

int main(void)
{
	struct virgl_renderer_callbacks cb = { .version = 1, .write_fence = fence };
	static const unsigned char mask[] = { 255, 255 };
	struct pointer_shape pointer = { 2, 1, mask, mask };
	int flags = VIRGL_RENDERER_USE_EGL | VIRGL_RENDERER_USE_SURFACELESS;

	setvbuf(stdout, NULL, _IOLBF, 0);
	check_names();
	REQUIRE(!virgl_renderer_init(&cb, flags, &cb));
	check_driver();
	REQUIRE(!virgl_renderer_context_create(1, 4, "mini"));
	surface(COLOR, BGRX8_UNORM, VIRGL_RES_BIND_RENDER_TARGET | VIRGL_RES_BIND_SAMPLER_VIEW);
	surface(DEPTH, Z24X8_UNORM, VIRGL_RES_BIND_DEPTH_STENCIL);
	surface(VERTICES, R8_UNORM, VIRGL_RES_BIND_VERTEX_BUFFER);
	surface(FRONT, BGRX8_UNORM, VIRGL_RES_BIND_RENDER_TARGET | VIRGL_RES_BIND_SAMPLER_VIEW);
	REQUIRE(virgl_setup(VIEW_W, VIEW_H, COLOR, DEPTH, VERTICES, FRONT, &pointer));
	readback(COLOR);
	printf("Probe: %#x\n", image[VIEW_H / 4][VIEW_W / 2]);
	REQUIRE((image[VIEW_H / 4][VIEW_W / 2] & 0xffffff) == PROBE_RGB);
	for (int i = 0; i < MODEL_COUNT; i++) {
		for (int j = 0; j < 4; j++) {
			float yaw = -.45f + j, pitch = .33f - j * .4f;
			const struct mesh *mesh = model_frame(i, yaw, pitch, 1 + .2f * j);
			int x = 10 * (1 + i * 4 + j);
			uint32_t under;

			writes = 0;
			sent = 0;
			REQUIRE(virgl_draw(VERTICES, mesh));
			REQUIRE(writes == (j == 0));
			REQUIRE(!j || sent == 180);
			compare(mesh);
			under = image[101][x];
			REQUIRE(virgl_pointer(x, 101));
			readback(FRONT);
			REQUIRE((image[101][x] & 0xffffff) == 0xffffff);
			/* Exposing a paused model must reuse the cursor-free image. */
			sent = 0;
			REQUIRE(virgl_draw(VERTICES, mesh));
			REQUIRE(!sent);
			readback(COLOR);
			REQUIRE(image[101][x] == under);
		}
	}
	virgl_renderer_cleanup(&cb);
	return 0;
}
