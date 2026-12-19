/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_PALETTE_H
#define MINI_PALETTE_H

/* Mid-grey desktop layers. True black is reserved for the terminal,
 * pointer outline and caret. */
#define BLACK       0x000000
#define PAPER       0x2d2d2d
#define CARD        0x414141
#define MIST        0x555555
#define EDGE        0x757575
#define GRAY        0xdadada
#define INK         0xf6f6f6
#define WHITE       0xffffff

/* Buttons have their own foregrounds, independent of the window theme.
 * Keep destructive actions legible even without the red status badge. */
#define BUTTON_BG   0xc0c0c0
#define BUTTON_TEXT 0x222222
#define BUTTON_OFF  0x9a9a9a
#define BUTTON_DIM  0x484848
#define BUTTON_RISK 0xeccdd2
#define BUTTON_RED  0x94152a
#define BUTTON_ON   0xb8d7f2
#define BUTTON_MARK 0x126485
#define KEYCAP      0xaaaaaa

/* Accents on dark surfaces, selection and the persistent root indicator. */
#define BLUE        0x9ed2ff
#define RED         0xffa4ad
#define SUCCESS     0x83eaba
#define HIGHLIGHT   0x33516e
#define PRIMARY     0x235698
#define DANGER      0xb92738

#endif
