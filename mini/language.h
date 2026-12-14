/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_LANGUAGE_H
#define MINI_LANGUAGE_H

#include <wchar.h>

/* The interface language is independent of the per-field keyboard layout. */
enum language { ENGLISH, RUSSIAN };
enum message {
	UI_NONE,
#define MSG(key, ...) UI_##key,
#include "messages.def"
#undef MSG
};

void set_language(enum language choice);
const wchar_t *tr(enum message key);
/* Pass the original errno or the waitpid status of a failed child. */
void describe_failure(wchar_t *out, size_t len, int error, int status);

#endif
