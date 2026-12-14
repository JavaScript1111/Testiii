/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_PALETTE_H
#define MINI_PALETTE_H

/* Dark neutral layers. Keep true black and white for the terminal,
 * pointer, caret and high-contrast marks on saturated backgrounds. */
#define BLACK     0x000000
#define PAPER     0x131313
#define CARD      0x242424
#define MIST      0x383838
#define EDGE      0x525252
#define DIM       0x999999
#define GRAY      0xc2c2c2
#define INK       0xeeeeee
#define WHITE     0xffffff

/* Light accents for text and focus, deeper fills for white labels. */
#define BLUE      0x87c2ff
#define RED       0xff8a94
#define SUCCESS   0x69e0b3
#define HIGHLIGHT 0x1b3c60
#define PRIMARY   0x1559dc
#define DANGER    0xb92738

#endif
