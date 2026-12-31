/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_PALETTE_H
#define MINI_PALETTE_H

/* Mid-grey desktop layers, deliberately dark and flat: surfaces are
 * single colours now, no vertical gradient ramps. The *_DEEP stops
 * remain as named darker shades for callers that want them. True
 * black is reserved for the terminal, pointer outline and caret. */
#define BLACK       0x000000
#define PAPER       0x1e1e1e
#define PAPER_DEEP  0x151515
#define CARD        0x2c2c2c
#define CARD_DEEP   0x202020
#define MIST        0x3a3a3a
#define EDGE        0x4d4d4d
#define GRAY        0xdadada
#define GRAY_DEEP   0xc2c2c2
#define PAGE_BG     0x101a2a
#define PAGE_BG_DEEP 0x0b1220
/* Larger shell surfaces outside the four families above. */
#define PANEL_BLUE      0x1d2c3e
#define PANEL_BLUE_DEEP 0x14202f
#define WARN_BG         0x2e2110
#define WARN_BG_DEEP    0x211709
#define CODE_BG         0x121c2a
#define CODE_BG_DEEP    0x0d141f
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
