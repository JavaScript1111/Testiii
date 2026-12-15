// SPDX-License-Identifier: GPL-2.0-only
/* VirtIO KMS scanout. VirGL keeps a pointer-free texture on the host GPU,
 * separate from the displayed texture. A move is a pair of GPU blits, not
 * a readback or a new upload of the window. Without 3D, use a dumb buffer.
 */
#include "gpu.h"
#include "virgl.h"
#include <drm/virtgpu_drm.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct surface {
	uint32_t handle, resource, *map;
	size_t bytes;
};

static int card = -1;
static struct surface front, scene;
static struct surface color, depth, vertices;
static bool mesh_error, writing, required;
static enum gl_device device;
static char renderer[64];
static struct drm_mode_fb_cmd fb;
static struct drm_clip_rect damage;
static struct update {
	enum fb_op op;
	int x, y, w, h, sx, sy;
} queue[32];
static unsigned int queued;

static bool submit(unsigned long cmd, void *arg)
{
	int rc;

	do {
		rc = ioctl(card, cmd, arg);
	} while (rc && errno == EINTR);
	return !rc;
}

/* The VirtIO driver creates one connector, encoder and CRTC per output.
 * Use the first connected one that offers a native Mini Linux size.
 */
static bool find_mode(struct drm_mode_crtc *crtc, uint32_t *output)
{
	uint32_t ports[32], crtcs[32];
	struct drm_mode_card_res res = {
		.connector_id_ptr = (uintptr_t)ports, .count_connectors = ARRAY_SIZE(ports),
		.crtc_id_ptr = (uintptr_t)crtcs, .count_crtcs = ARRAY_SIZE(crtcs),
	};

	if (!submit(DRM_IOCTL_MODE_GETRESOURCES, &res) ||
	    res.count_connectors > ARRAY_SIZE(ports) || res.count_crtcs > ARRAY_SIZE(crtcs))
		return false;
	for (unsigned int i = 0; i < res.count_connectors; i++) {
		struct drm_mode_get_connector conn = { .connector_id = ports[i] };
		struct drm_mode_modeinfo modes[128];
		struct drm_mode_get_encoder encoder = { 0 };

		if (!submit(DRM_IOCTL_MODE_GETCONNECTOR, &conn) || conn.connection != 1)
			continue;
		conn.count_modes = ARRAY_SIZE(modes);
		conn.modes_ptr = (uintptr_t)modes;
		conn.count_encoders = 1;
		conn.encoders_ptr = (uintptr_t)&encoder.encoder_id;
		conn.count_props = 0;
		if (!submit(DRM_IOCTL_MODE_GETCONNECTOR, &conn) || conn.count_encoders != 1 ||
		    conn.count_modes > ARRAY_SIZE(modes) ||
		    !submit(DRM_IOCTL_MODE_GETENCODER, &encoder))
			continue;
		for (unsigned int j = 0; j < conn.count_modes; j++) {
			int w = modes[j].hdisplay, h = modes[j].vdisplay;

			if ((w == MAX_WIDTH && h == MAX_HEIGHT) ||
			    (!crtc->mode_valid && w == WIDTH && h == HEIGHT)) {
				crtc->mode = modes[j];
				crtc->mode_valid = 1;
			}
		}
		for (unsigned int j = 0; crtc->mode_valid && j < res.count_crtcs; j++) {
			if (encoder.possible_crtcs & (1U << j)) {
				*output = ports[i];
				crtc->crtc_id = crtcs[j];
				return true;
			}
		}
		crtc->mode_valid = 0;
	}
	return false;
}

static bool map_surface(struct surface *s, uint64_t offset)
{
	void *p = mmap(NULL, s->bytes, PROT_READ | PROT_WRITE, MAP_SHARED, card, offset);

	if (p == MAP_FAILED)
		return false;
	s->map = p;
	return true;
}

static bool dumb_buffer(void)
{
	struct drm_mode_create_dumb create = { .width = fb.width, .height = fb.height, .bpp = 32 };
	struct drm_mode_map_dumb map = { 0 };

	if (!submit(DRM_IOCTL_MODE_CREATE_DUMB, &create) || create.pitch < fb.width * 4 ||
	    create.pitch % 4 || create.size < (uint64_t)create.pitch * fb.height)
		return false;
	map.handle = front.handle = create.handle;
	front.bytes = create.size;
	fb.pitch = create.pitch;
	return submit(DRM_IOCTL_MODE_MAP_DUMB, &map) && map_surface(&front, map.offset);
}

/* VirGL v1 PIPE_BUFFER or PIPE_TEXTURE_2D. Map only textures shared
 * with the CPU; the depth buffer and inline vertex uploads need no map.
 */
static bool resource(struct surface *s, int w, int h, enum virgl_format format, uint32_t bind)
{
	bool buffer = s == &vertices;
	struct drm_virtgpu_resource_create create = {
		.target = buffer ? 0 : 2, .format = format, .bind = bind,
		.width = w, .height = h, .depth = 1, .array_size = 1,
		.stride = buffer ? w : w * 4, .size = buffer ? w : w * h * 4,
	};
	struct drm_virtgpu_map map = { 0 };

	if (!submit(DRM_IOCTL_VIRTGPU_RESOURCE_CREATE, &create))
		return false;
	map.handle = s->handle = create.bo_handle;
	s->resource = create.res_handle;
	s->bytes = create.size;
	if (buffer || s == &depth)
		return true;
	return submit(DRM_IOCTL_VIRTGPU_MAP, &map) && map_surface(s, map.offset);
}

static bool texture(struct surface *s, int w, int h)
{
	uint32_t bind = (1 << 1) | (1 << 3); /* render target + sampler view */

	if (s == &front)
		bind |= 1 << 18; /* scanout */
	return resource(s, w, h, BGRX8_UNORM, bind);
}

static bool sync_surface(const struct surface *s)
{
	struct drm_virtgpu_3d_wait wait = { .handle = s->handle };

	return submit(DRM_IOCTL_VIRTGPU_WAIT, &wait);
}

/* Keep GPU-only work on one ordered queue. An ordinary Studio frame
 * (shader constants, draw, both blits and optional cursor) fits in one
 * EXECBUFFER. Large one-time VBO uploads bypass the small command batch.
 */
static uint32_t batch[256];
static size_t used;

static bool execute(const uint32_t *words, size_t bytes)
{
	uint32_t handles[] = {
		scene.handle, front.handle, color.handle, depth.handle, vertices.handle
	};
	struct drm_virtgpu_execbuffer exec = {
		.command = (uintptr_t)words, .size = bytes, .bo_handles = (uintptr_t)handles,
		.num_bo_handles = vertices.handle ? ARRAY_SIZE(handles) : 2,
	};

	return submit(DRM_IOCTL_VIRTGPU_EXECBUFFER, &exec);
}

static bool flush_commands(void)
{
	if (used && !execute(batch, used))
		return false;
	used = 0;
	return true;
}

bool gpu_commands(const uint32_t *words, size_t bytes)
{
	if (bytes > sizeof(batch) - used && !flush_commands())
		return false;
	if (bytes > sizeof(batch))
		return execute(words, bytes);
	memcpy(batch + used / 4, words, bytes);
	used += bytes;
	return true;
}

static bool upload(const struct surface *s, int x, int y, int w, int h)
{
	struct drm_virtgpu_3d_transfer_to_host transfer = {
		.bo_handle = s->handle, .offset = y * fb.pitch + x * 4,
		.box = { .x = x, .y = y, .w = w, .h = h, .d = 1 },
	};

	/* A move must read its source before another upload overwrites it. */
	return flush_commands() && submit(DRM_IOCTL_VIRTGPU_TRANSFER_TO_HOST, &transfer);
}

/* The depth probe is the only readback of a 3D render target. */
static bool check_pixel(int w, int x, int y, uint32_t rgb)
{
	struct drm_virtgpu_3d_transfer_from_host readback = {
		.bo_handle = color.handle, .offset = (y * w + x) * 4,
		.box = { .x = x, .y = y, .w = 1, .h = 1, .d = 1 },
	};

	return flush_commands() && submit(DRM_IOCTL_VIRTGPU_TRANSFER_FROM_HOST, &readback) &&
	       sync_surface(&color) && (color.map[y * w + x] & 0xffffff) == rgb;
}

static bool start_mesh(int w, int h, const struct pointer_shape *pointer)
{
	if (!texture(&color, w, h) || !resource(&depth, w, h, Z24X8_UNORM, 1) ||
	    !resource(&vertices, VBO_BYTES, 1, R8_UNORM, 1 << 4) ||
	    !virgl_setup(w, h, color.resource, depth.resource, vertices.resource, front.resource,
			 pointer))
		return false;
	return check_pixel(w, w / 2, h / 4, PROBE_RGB);
}

bool gpu_mesh(const struct mesh *mesh, int w, int h, const struct pointer_shape *pointer)
{
	if (!scene.map || mesh_error || (required && device != GL_GPU))
		return false;
	if (!color.handle) {
		if (!start_mesh(w, h, pointer)) {
			fputs("VirGL triangle test failed; disabling VirGL\n", stderr);
			mesh_error = true;
			return false;
		}
		fputs("Mini Linux | 3D: VirGL transform, lighting and depth OK\n", stderr);
	}
	if (virgl_draw(vertices.resource, mesh))
		return true;
	mesh_error = true;
	return false;
}

static bool blit(int sx, int sy, int x, int y, int w, int h, enum fb_op op)
{
	/* VIRGL_CCMD_RESOURCE_COPY_REGION (17), 13 payload dwords:
	 * dst, level, xyz, src, level, xyz, extent. Only the first command
	 * is needed unless updating the cache after a move or 3D draw.
	 */
	bool update = op == FB_MOVE || op == FB_MESH;
	uint32_t src = op == FB_MESH ? color.resource : scene.resource;
	const uint32_t copy = (13U << 16) | 17;
	uint32_t cmds[] = {
		copy, front.resource, 0, x, y, 0, src, 0, sx, sy, 0, w, h, 1,
		copy, scene.resource, 0, x, y, 0, front.resource, 0, x, y, 0, w, h, 1,
	};

	return gpu_commands(cmds, update ? sizeof(cmds) : sizeof(cmds) / 2);
}

/* An advertised 3D feature alone is not proof that this command stream
 * works. Verify a translated blit with a one-pixel readback before use.
 */
static bool probe_3d(void)
{
	struct drm_virtgpu_3d_transfer_from_host readback = {
		.bo_handle = front.handle, .offset = 2 * fb.pitch + 4,
		.box = { .x = 1, .y = 2, .w = 1, .h = 1, .d = 1 },
	};

	scene.map[0] = 0x2381de;
	return upload(&scene, 0, 0, 1, 1) && blit(0, 0, 1, 2, 1, 1, FB_PAINT) &&
	       flush_commands() && submit(DRM_IOCTL_VIRTGPU_TRANSFER_FROM_HOST, &readback) &&
	       sync_surface(&front) && (front.map[readback.offset / 4] & 0xffffff) == scene.map[0];
}

bool gpu_required(void)
{
	return required;
}

enum gl_device gpu_device(void)
{
	return device;
}

const char *gpu_name(void)
{
	return renderer;
}

static void identify_host(void)
{
	struct virgl_caps caps = { 0 };
	struct drm_virtgpu_get_caps get = {
		.cap_set_id = VIRTGPU_DRM_CAPSET_VIRGL2, .cap_set_ver = 2,
		.addr = (uintptr_t)&caps, .size = sizeof(caps),
	};

	/* Optional metadata: older VirGL devices can still render. */
	if (submit(DRM_IOCTL_VIRTGPU_GET_CAPS, &get))
		device = virgl_device(&caps, renderer);
	if (renderer[0])
		fprintf(stderr, "Mini Linux | host OpenGL: %s\n", renderer);
}

void gpu_close(void)
{
	if (front.map)
		munmap(front.map, front.bytes);
	if (scene.map)
		munmap(scene.map, scene.bytes);
	if (color.map)
		munmap(color.map, color.bytes);
	front = scene = color = depth = vertices = (struct surface){ 0 };
	device = GL_UNKNOWN;
	renderer[0] = 0;
	mesh_error = writing = false;
	used = 0;
	if (card >= 0)
		close(card);
	card = -1;
	queued = 0;
	damage = (struct drm_clip_rect){ 0 };
}

enum gpu_backend gpu_open(bool allow_3d)
{
	char name[32] = { 0 };
	struct drm_version version = { .name = name, .name_len = sizeof(name) - 1 };
	uint32_t connector, virgl = 0;
	struct drm_mode_crtc crtc = {
		.count_connectors = 1, .set_connectors_ptr = (uintptr_t)&connector,
	};
	struct drm_virtgpu_getparam param = {
		.param = VIRTGPU_PARAM_3D_FEATURES, .value = (uintptr_t)&virgl,
	};

	/* A fallback or loss of the GL context must not clear the policy. */
	if (allow_3d)
		required = !access("/sys/firmware/qemu_fw_cfg/by_name/opt/mini/gpu-required/raw", F_OK);
	card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	if (card < 0)
		return NO_DRM;
	if (!submit(DRM_IOCTL_VERSION, &version) || strcmp(name, "virtio_gpu") ||
	    !find_mode(&crtc, &connector))
		goto fail;
	fb = (struct drm_mode_fb_cmd){
		.width = crtc.mode.hdisplay, .height = crtc.mode.vdisplay,
		.pitch = crtc.mode.hdisplay * 4, .bpp = 32, .depth = 24,
	};
	if (allow_3d && submit(DRM_IOCTL_VIRTGPU_GETPARAM, &param) && virgl) {
		if (!texture(&scene, fb.width, fb.height) ||
		    !texture(&front, fb.width, fb.height) || !probe_3d()) {
			fputs("VirGL blit test failed; using 2D scanout\n", stderr);
			gpu_close();
			return gpu_open(false);
		}
		identify_host();
	} else if (!dumb_buffer()) {
		goto fail;
	}
	fb.handle = front.handle;
	if (!submit(DRM_IOCTL_MODE_ADDFB, &fb))
		goto fail;
	crtc.fb_id = fb.fb_id;
	if (!submit(DRM_IOCTL_MODE_SETCRTC, &crtc))
		goto fail;
	fb_width = fb.width;
	fb_height = fb.height;
	return scene.map ? VIRGL : VIRTIO_2D;
fail:
	gpu_close();
	return NO_DRM;
}

bool gpu_present(const uint32_t *src, int x, int y, int w, int h,
		 enum fb_op op, int src_x, int src_y)
{
	struct surface *target = !scene.map || op == FB_CURSOR ? &front : &scene;

	if (queued == ARRAY_SIZE(queue) && !gpu_flush())
		return false;
	if (!damage.x2 || x < damage.x1)
		damage.x1 = x;
	if (!damage.y2 || y < damage.y1)
		damage.y1 = y;
	if (x + w > damage.x2)
		damage.x2 = x + w;
	if (y + h > damage.y2)
		damage.y2 = y + h;
	if (scene.map) {
		queue[queued++] = (struct update){ op, x, y, w, h, src_x, src_y };
		if (op != FB_PAINT && op != FB_CURSOR)
			return true;
		/* Only CPU writes to shared mappings need the previous fence.
		 * All GPU commands include front. Wait once, before the first
		 * such write, even if a GPU-only update was queued before it.
		 */
		if (!writing && !sync_surface(&front))
			return false;
		writing = true;
	}
	for (int i = y; i < y + h; i++)
		memcpy(target->map + i * (fb.pitch / 4) + x, src + (i - y) * MAX_WIDTH, w * 4);
	return true;
}

bool gpu_flush(void)
{
	struct drm_mode_fb_dirty_cmd dirty = {
		.fb_id = fb.fb_id, .num_clips = 1, .clips_ptr = (uintptr_t)&damage,
	};

	if (mesh_error) {
		errno = EIO;
		return false;
	}
	for (unsigned int i = 0; i < queued; i++) {
		const struct update *u = &queue[i];
		int x = u->x, y = u->y, w = u->w, h = u->h;

		if (u->op == FB_POINTER) {
			if (!virgl_pointer(x, y))
				return false;
		} else if (u->op == FB_CURSOR) {
			if (!upload(&front, x, y, w, h))
				return false;
		} else if (u->op == FB_PAINT) {
			if (!upload(&scene, x, y, w, h) || !blit(x, y, x, y, w, h, FB_PAINT))
				return false;
		} else if (!blit(u->sx, u->sy, x, y, w, h, u->op)) {
			return false;
		}
	}
	queued = 0;
	writing = false;
	if (!flush_commands())
		return false;
	if (damage.x2 && !submit(DRM_IOCTL_MODE_DIRTYFB, &dirty))
		return false;
	damage = (struct drm_clip_rect){ 0 };
	return true;
}
