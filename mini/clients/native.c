// SPDX-License-Identifier: GPL-2.0-only
/* A VM can boot x86-64 Linux but fail to run 32-bit code under wibo.
 * Run one controller per process, with the same UID and packet interface
 * as main.c. There is no native substitute for a user or imported EXE.
 */
#include "api.h"
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

typedef enum item controller(const struct app_event *, struct app_reply *);

#define CLIENT(name, image) extern controller update_##name;
#include "bundled.inc"
#undef CLIENT

static const struct {
	const char *path, *image;
	size_t size;
	controller *update;
} apps[] = {
#define CLIENT(name, image) { APP_DIR "/" #name ".exe", image, sizeof(image) - 1, update_##name },
#include "bundled.inc"
#undef CLIENT
};

_Static_assert(sizeof(apps) / sizeof(*apps) == APP_COUNT, "missing desktop client");

/* FD 3 is the checked, read-only PE, not a path to reopen. Compare bytes
 * as well as the name: even another valid system PE is not a match. */
static controller *identify(const char *path)
{
	struct stat st;

	if (fstat(3, &st) || !S_ISREG(st.st_mode))
		return NULL;
	for (int i = 0; i < APP_COUNT; i++) {
		size_t size = apps[i].size;
		void *image;
		int different;

		if (strcmp(path, apps[i].path) || st.st_size != (off_t)size)
			continue;
		image = mmap(NULL, size, PROT_READ, MAP_PRIVATE, 3, 0);
		if (image == MAP_FAILED)
			return NULL;
		different = memcmp(image, apps[i].image, size);
		munmap(image, size);
		return different ? NULL : apps[i].update;
	}
	return NULL;
}

int main(int argc, char **argv)
{
	struct app_event event;
	controller *update;

	if (argc != 3 || strcmp(argv[2], "--desktop"))
		return 1;
	update = identify(argv[1]);
	close(3);
	if (!update) {
		fputs("not the bundled desktop image\n", stderr);
		return 126;
	}
	while (recv(0, &event, sizeof(event), MSG_TRUNC) == sizeof(event)) {
		struct app_reply reply = { .version = CLIENT_VERSION };

		reply.item = update(&event, &reply);
		if (send(1, &reply, sizeof(reply), MSG_NOSIGNAL) != sizeof(reply))
			return 1;
	}
	return 0;
}
