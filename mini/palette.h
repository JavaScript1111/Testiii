/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_PALETTE_H
#define MINI_PALETTE_H

/* Mid-grey desktop layers. True black is reserved for the terminal,
 * pointer outline and caret. Every background colour carries a deeper
 * stop for the shared vertical gradient; box() picks the pair up. */
#define BLACK       0x000000
#define PAPER       0x2d2d2d
#define PAPER_DEEP  0x1e1e1e
#define CARD        0x414141
#define CARD_DEEP   0x333333
#define MIST        0x555555
#define EDGE        0x757575
#define GRAY        0xdadada
#define GRAY_DEEP   0xc2c2c2
#define PAGE_BG     0x16233f
#define PAGE_BG_DEEP 0x101a2f
#define INK         0xffffff
#define WHITE       0xffffff

/* Buttons have their own foregrounds, independent of the window theme.
 * Every face is a vertical ramp between the two named stops and every
 * label on a face is white; BUTTON_INK is the dark text for light
 * chips (keycaps) and custom light widgets. Disabled stays legible on
 * its lighter face. */
#define BUTTON_BG       0x6a6a6a
#define BUTTON_BG_DEEP  0x4c4c4c
#define BUTTON_TEXT     0xffffff
#define BUTTON_INK      0x222222
#define BUTTON_OFF      0xa8a8a8
#define BUTTON_OFF_DEEP 0x909090
#define BUTTON_DIM      0x484848
#define BUTTON_RISK     0x9c3a4c
#define BUTTON_RISK_DEEP 0x78293a
#define BUTTON_RED      0x94152a
#define BUTTON_ON       0x3f74a2
#define BUTTON_ON_DEEP  0x2f5a80
#define BUTTON_MARK     0x4fc3e8
#define KEYCAP          0xaaaaaa

/* Accents on dark surfaces, selection and the persistent root indicator. */
#define BLUE        0x9ed2ff
#define RED         0xffa4ad
#define SUCCESS     0x83eaba
#define HIGHLIGHT   0x33516e
#define PRIMARY     0x235698
#define DANGER      0xb92738

#endif
