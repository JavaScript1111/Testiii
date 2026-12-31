/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_PALETTE_H
#define MINI_PALETTE_H

/* Mid-grey desktop layers, deliberately dark and flat: surfaces are
 * single colours now, no vertical gradient ramps. The *_DEEP stops
 * remain as named darker shades for callers that want them. True
 * black is reserved for the terminal, pointer outline and caret. */
#define BLACK       0x000000
#define PAPER       0x2b2b2b
#define PAPER_DEEP  0x1f1f1f
#define CARD        0x3d3d3d
#define CARD_DEEP   0x2f2f2f
#define MIST        0x4a4a4a
#define EDGE        0x5c5c5c
#define GRAY        0xdadada
#define GRAY_DEEP   0xc2c2c2
#define PAGE_BG     0x16233c
#define PAGE_BG_DEEP 0x111b2c
/* Larger shell surfaces outside the four families above. */
#define PANEL_BLUE      0x283e56
#define PANEL_BLUE_DEEP 0x1e3044
#define WARN_BG         0x3c2b14
#define WARN_BG_DEEP    0x2e1f0f
#define CODE_BG         0x18263a
#define CODE_BG_DEEP    0x121c29
#define INK         0xffffff
#define WHITE       0xffffff

/* Buttons have their own foregrounds, independent of the window theme.
 * Faces are flat single colours; every label on a face is white.
 * BUTTON_INK is the dark text for light chips (keycaps) and custom
 * light widgets. Disabled stays legible on its lighter face. */
#define BUTTON_BG       0x404040
#define BUTTON_BG_DEEP  0x2e2e2e
#define BUTTON_TEXT     0xffffff
#define BUTTON_INK      0x222222
#define BUTTON_OFF      0x949494
#define BUTTON_OFF_DEEP 0x7d7d7d
#define BUTTON_DIM      0x3a3a3a
#define BUTTON_RISK     0x8c3444
#define BUTTON_RISK_DEEP 0x6d2a35
#define BUTTON_RED      0x94152a
#define BUTTON_ON       0x335f85
#define BUTTON_ON_DEEP  0x27496a
#define BUTTON_MARK     0x4fc3e8
#define KEYCAP          0x8f8f8f

/* Accents on dark surfaces, selection and the persistent root indicator. */
#define BLUE        0x9ed2ff
#define RED         0xffa4ad
#define SUCCESS     0x83eaba
#define HIGHLIGHT   0x33516e
#define PRIMARY     0x235698
#define DANGER      0xb92738

#endif
