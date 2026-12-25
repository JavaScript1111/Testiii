/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_PALETTE_H
#define MINI_PALETTE_H

/* Deep charcoal desktop layers. True black is reserved for the terminal,
 * pointer outline and caret. Every background colour carries a deeper
 * stop for the shared vertical gradient; box() picks the pair up. Any
 * colour is either exactly grey or clearly chromatic (channel spread
 * above 12) — neutral() snaps everything in between to pure grey. */
#define BLACK       0x000000
#define PAPER       0x232323
#define PAPER_DEEP  0x1a1a1a
#define CARD        0x2d2d2d
#define CARD_DEEP   0x232323
#define MIST        0x3c3c3c
#define EDGE        0x565656
#define GRAY        0xd0d0d0
#define GRAY_DEEP   0xb8b8b8
#define PAGE_BG     0x16232c
#define PAGE_BG_DEEP 0x101a21
#define INK         0xffffff
#define WHITE       0xffffff

/* Blue-charcoal shell surfaces: the taskbar, menus, window title bars
 * and sidebars of the reference desktop. Their slight blue tint stays
 * because the channel spread is large enough to survive neutral(). */
#define BAR_BG      0x1b232b
#define MENU_BG     0x1e262e
#define TITLE_BG    0x232c35
#define PANEL_BG    0x161d24
#define EDGE_SOFT   0x39434d

/* Buttons have their own foregrounds, independent of the window theme.
 * Every face is a vertical ramp between the two named stops and every
 * label on a face is white; BUTTON_INK is the dark text for light
 * chips (keycaps) and custom light widgets. Disabled stays legible on
 * its lighter face. */
#define BUTTON_BG       0x3d3d3d
#define BUTTON_BG_DEEP  0x2e2e2e
#define BUTTON_TEXT     0xffffff
#define BUTTON_INK      0x222222
#define BUTTON_OFF      0x767676
#define BUTTON_OFF_DEEP 0x626262
#define BUTTON_DIM      0x363636
#define BUTTON_RISK     0x9c3a4c
#define BUTTON_RISK_DEEP 0x78293a
#define BUTTON_RED      0x94152a
#define BUTTON_ON       0x3f74a2
#define BUTTON_ON_DEEP  0x2f5a80
#define BUTTON_MARK     0x4fc3e8
#define KEYCAP          0x8c8c8c

/* Accents on dark surfaces, selection and the persistent root indicator.
 * The power menu keeps its own warm tones. */
#define BLUE        0x9ed2ff
#define RED         0xffa4ad
#define SUCCESS     0x83eaba
#define HIGHLIGHT   0x33516e
#define PRIMARY     0x235698
#define DANGER      0xb92738
#define POWER_ORANGE 0xe8913a
#define POWER_RED    0xe05454
#define FOLDER_BLUE  0x3f7fd4

#endif
