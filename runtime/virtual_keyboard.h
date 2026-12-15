/* Virtual Japanese keyboard / special-key bezel: shared key tables.
 *
 * Design (Chang, 2026-12-14): F2 per-game setting, default OFF; not every
 * game needs a keyboard. When enabled, cheat functions are disabled
 * (CAPS god mode, F12 resource/stage cheat, RT/LT cheats); filter and
 * Alt+Enter fullscreen stay available. The bezel lives in the fullscreen
 * 4:3 side bars (1920x1080: game 1440x1080, bars 240px each) so the game
 * picture is never covered; cover bezels yield to it.
 *
 * Setting format shared by RetroPC98 / RetroX68K:
 *   Info\<CODE>.ini  (or RetroPC98.ini [CODE] section)
 *   VirtualKeyboard=on|off        (default off)
 * Environment override for testing: RETRO_VIRTUAL_KEYBOARD=on|off.
 *
 * Scan codes are the guest keyboards' own codes (research report
 * GITHUB_RECOMP_INPUT_AUDIO_STUDY_20261214.md section 2), not SDL codes.
 * Only the interaction concept is borrowed from XM6/MPX68K/np2kai; the
 * tables and code here are original. Private research, no assets.
 */
#ifndef RETRO_VIRTUAL_KEYBOARD_H
#define RETRO_VIRTUAL_KEYBOARD_H

#include <stdint.h>
#include <string.h>
#include <strings.h>

#define VK_FLAG_MODIFIER 0x01 /* click toggles hold (GRPH / OPT.1 / OPT.2) */
#define VK_FLAG_LOCK     0x02 /* LED lock key (kana / zen-kaku / CAPS...) */
#define VK_FLAG_COMBO    0x04 /* code2 is sent together with code */
#define VK_FLAG_PROMINENT 0x08 /* drawn larger (X68K XF1-XF5) */

typedef struct {
    const char *label;  /* ASCII label (SDL debug font has no JP glyphs) */
    const char *jp;     /* Japanese key name, for docs / future font UI */
    uint8_t code;       /* guest scan code */
    uint8_t code2;      /* combo partner scan code, 0 = none */
    uint8_t flags;
} VkKey;

/* PC-98 first layer. KANJI is the Ctrl+XFER combination (no dedicated
 * kanji key on PC-98). ROLL UP/DOWN direction is opposite to PC:
 * ROLL UP ~= PageDown, ROLL DOWN ~= PageUp. */
static const VkKey vk_pc98_keys[] = {
    {"KANJI",  "漢字",     0x74, 0x35, VK_FLAG_COMBO},   /* Ctrl+XFER */
    {"KANA",   "かな",     0x72, 0,    VK_FLAG_LOCK},
    {"XFER",   "変換",     0x35, 0,    0},
    {"NFER",   "無変換",   0x51, 0,    0},
    {"GRPH",   "GRPH",     0x73, 0,    VK_FLAG_MODIFIER},
    {"STOP",   "STOP",     0x60, 0,    0},
    {"HELP",   "HELP",     0x3F, 0,    0},
    {"COPY",   "COPY",     0x61, 0,    0},
    {"HOME",   "HOME/CLR", 0x3E, 0,    0},
    {"ROLLdn", "ROLL DOWN",0x37, 0,    0}, /* ~= PageUp */
    {"ROLLup", "ROLL UP",  0x36, 0,    0}, /* ~= PageDown */
    {"INS",    "INS",      0x38, 0,    0},
    {"DEL",    "DEL",      0x39, 0,    0},
    {"vf.1",   "vf·1",     0x52, 0,    0},
    {"vf.2",   "vf·2",     0x53, 0,    0},
    {"vf.3",   "vf·3",     0x54, 0,    0},
    {"vf.4",   "vf·4",     0x55, 0,    0},
    {"vf.5",   "vf·5",     0x56, 0,    0},
};
#define VK_PC98_COUNT ((int)(sizeof(vk_pc98_keys) / sizeof(vk_pc98_keys[0])))

/* X68000 first layer (shared format; RetroX68K UI integration is the
 * next step). XF1-XF5 first and prominent: games repurpose them
 * (e.g. XF1=jump, XF2=sword). LED locks: zen-kaku/hiragana/kana/
 * romaji/code-input. Soft reset Ctrl+OPT.1+DEL is deliberately NOT a
 * bezel button in v1 (needs confirmation UI). */
static const VkKey vk_x68k_keys[] = {
    {"XF1",    "XF1",      0x55, 0, VK_FLAG_PROMINENT},
    {"XF2",    "XF2",      0x56, 0, VK_FLAG_PROMINENT},
    {"XF3",    "XF3",      0x57, 0, VK_FLAG_PROMINENT},
    {"XF4",    "XF4",      0x58, 0, VK_FLAG_PROMINENT},
    {"XF5",    "XF5",      0x59, 0, VK_FLAG_PROMINENT},
    {"OPT.1",  "OPT.1",    0x72, 0, VK_FLAG_MODIFIER},
    {"OPT.2",  "OPT.2",    0x73, 0, VK_FLAG_MODIFIER},
    {"BREAK",  "BREAK",    0x61, 0, 0},
    {"HELP",   "HELP",     0x54, 0, 0},
    {"COPY",   "COPY",     0x62, 0, 0},
    {"UNDO",   "UNDO",     0x3A, 0, 0},
    {"CLR",    "CLR",      0x3F, 0, 0},
    {"HOME",   "HOME",     0x36, 0, 0},
    {"INS",    "INS",      0x5E, 0, 0},
    {"DEL",    "DEL",      0x37, 0, 0},
    {"ROLLup", "ROLL UP",  0x38, 0, 0}, /* ~= PageUp (opposite of PC-98) */
    {"ROLLdn", "ROLL DOWN",0x39, 0, 0},
    {"ZEN",    "全角",     0x60, 0, VK_FLAG_LOCK},
    {"HIRA",   "ひらがな", 0x5F, 0, VK_FLAG_LOCK},
    {"KANA",   "かな",     0x5A, 0, VK_FLAG_LOCK},
    {"ROMAJI", "ローマ字", 0x5B, 0, VK_FLAG_LOCK},
    {"CODE",   "コード入力",0x5C, 0, VK_FLAG_LOCK},
    {"KIGOU",  "記号入力", 0x52, 0, VK_FLAG_LOCK},
    {"TOUROKU","登録",     0x53, 0, 0},
};
#define VK_X68K_COUNT ((int)(sizeof(vk_x68k_keys) / sizeof(vk_x68k_keys[0])))

/* "on"/"1"/"true"/"yes" -> 1, "off"/"0"/"false"/"no" -> 0, else -1. */
static int vk_parse_bool(const char *v)
{
    if (!v || !*v) return -1;
    if (!strcasecmp(v, "on") || !strcmp(v, "1") ||
        !strcasecmp(v, "true") || !strcasecmp(v, "yes")) return 1;
    if (!strcasecmp(v, "off") || !strcmp(v, "0") ||
        !strcasecmp(v, "false") || !strcasecmp(v, "no")) return 0;
    return -1;
}

#endif
