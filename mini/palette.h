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
#define INK         0xffffff
#define WHITE       0xffffff

/* Buttons have their own foregrounds, independent of the window theme.
 * Every face is a monochrome vertical ramp: the top colour is named, the
 * deeper stop gives the shared light-from-above shading. Keep destructive
 * actions legible even without the red status badge. */
#define BUTTON_BG       0xb4b4b4
#define BUTTON_BG_DEEP  0x9c9c9c
#define BUTTON_TEXT     0x222222
#define BUTTON_OFF      0x909090
#define BUTTON_OFF_DEEP 0x828282
#define BUTTON_DIM      0x484848
#define BUTTON_RISK     0xeccdd2
#define BUTTON_RISK_DEEP 0xdcb4bc
#define BUTTON_RED      0x94152a
#define BUTTON_ON       0xb8d7f2
#define BUTTON_ON_DEEP  0xa6c4e2
#define BUTTON_MARK     0x126485
#define KEYCAP          0xaaaaaa

/* Accents on dark surfaces, selection and the persistent root indicator. */
#define BLUE        0x9ed2ff
#define RED         0xffa4ad
#define SUCCESS     0x83eaba
#define HIGHLIGHT   0x33516e
#define PRIMARY     0x235698
#define DANGER      0xb92738

#endif
