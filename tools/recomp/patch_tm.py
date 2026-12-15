#!/usr/bin/env python3
"""Apply the three TMix menu fixes to the generated tm_gen.c.

The fixes live in generated code (they patch the game's own menu loops),
so they cannot be committed as source. Instead CMake runs this script
right after recomp.py generates tm_gen.c, before compilation. A fresh
clone therefore builds the fixed game with no manual step.

Each fix is an exact text replacement anchored on the generated code
around it. If an anchor is missing or ambiguous the script fails and
the build stops, rather than silently producing a game with broken
menus. Running it on an already patched file is a no-op.

The three fixes (see TMIX_BUGS.md / TMIX_CHARSELECT.md in the project
history):

1. Main-menu edge detection (tm_menu_prev_in): the main_loop menu at
   0x05eb steps [0x3865] on every iteration while a direction is held,
   so a tap races to the end. Only step on a fresh press.
2. Difficulty-screen edge detection (tm_diff_prev_dir): two_frame_anim
   at 0x09a4 toggles [0x393c] (EASY<->NOMAL) on every iteration while
   a direction is held. Only toggle on a fresh press.
3. Keyboard debounce relaxation (tm_289e at 0x28ee): the keyboard
   sampling loop accepted a new input only when all 10 samples differed
   (CH==10), but the joystick poll is throttled, so the first samples
   can carry the pre-change value and a normal tap was swallowed.
   Accept at CH>=7, like the joystick loop.
4. Stage-select initial cursor (char_stage_select_menu at 0x764c): the
   game always starts the cursor at lower-bound+2 (the last stage of
   the current group, e.g. 9), regardless of the clear flags, so after
   clearing a stage the cursor sits on a finished stage and a held /
   repeated confirm re-enters it; on first entry Right also appears
   dead (already at the maximum) while the highlighted pad is not the
   rightmost option. Start on the first unfinished stage of the group
   (clear flags at [0x3932+stage]) instead.
5. Character/stage-select edge detection (0x767e / 0x7706 loops): both
   loops step on every poll while a direction is held, so the cursor
   auto-repeats. Only step on a fresh press of that direction; the
   opposite direction still works without releasing first.
6. Pause/save-menu edge detection (tm_0a82 at 0x0ab5): holding a
   direction toggles the save yes/no choice on every poll and redraws
   the text each time, so alternate frames show different text and the
   glyphs visually overlap. Only toggle on a fresh direction press.
"""

import pathlib
import sys

# (name, anchor in freshly generated tm_gen.c, patched replacement)
PATCHES = [
    (
        "menu/difficulty state declarations",
        '#include "rt.h"\n\nstatic void entry_main(Cpu *c);',
        '#include "rt.h"\n'
        "\n"
        "/* BUG 2 FIX (difficulty menu edge detection): the game's difficulty menu\n"
        " * (main_loop 0x05eb) moves [0x3865] on EVERY iteration while the direction\n"
        " * is held, with no edge detection. A tap therefore races to the max and a\n"
        " * hold auto-fires. We remember the previous poll's input here and only\n"
        " * allow a step on a fresh press (prev != current direction). Applied\n"
        " * automatically at build time by tools/recomp/patch_tm.py. */\n"
        "static int tm_menu_prev_in = 0;\n"
        "\n"
        "/* DIFFICULTY-SCREEN EDGE DETECTION (two_frame_anim 0x09a4): the difficulty\n"
        " * screen toggles [0x393c] (EASY<->NOMAL) on EVERY loop iteration while any\n"
        " * direction is held, with no edge detection. Holding a direction therefore\n"
        " * toggles it ~8 times per second and the result is unpredictable, so the\n"
        " * user can never reliably select NOMAL. We remember the previous poll's\n"
        " * direction here and only toggle on a fresh press (prev == 0). Applied\n"
        " * automatically at build time by tools/recomp/patch_tm.py. */\n"
        "static uint16_t tm_diff_prev_dir = 0;\n"
        "\n"
        "static void entry_main(Cpu *c);",
    ),
    (
        "select/save-menu state declarations",
        "static uint16_t tm_diff_prev_dir = 0;\n",
        "static uint16_t tm_diff_prev_dir = 0;\n"
        "\n"
        "/* SELECT-MENU EDGE DETECTION (char_stage_select_menu 0x75d7): the\n"
        " * character loop (0x767e) and stage loop (0x7706) step [0x393e] /\n"
        " * [0x393d] on EVERY poll while a direction is held, so the cursor\n"
        " * auto-repeats and a held confirm direction can re-enter a finished\n"
        " * stage. Remember the previous poll's input and only step on a fresh\n"
        " * press of that direction (release required before it steps again;\n"
        " * the opposite direction is not blocked). */\n"
        "static int tm_sel_prev_in = 0;\n"
        "\n"
        "/* PAUSE/SAVE-MENU EDGE DETECTION (tm_0a82): holding a direction\n"
        " * toggles the save choice [0x1df] on every poll and redraws the text,\n"
        " * so alternate frames show different glyphs and they visually\n"
        " * overlap. Only toggle on a fresh direction press. */\n"
        "static int tm_save_prev_in = 0;\n",
    ),
    (
        "main-menu prev-input capture (L_05eb)",
        "L_05eb:\n    /* 05eb: call 0x2263 */",
        "L_05eb:\n"
        "    /* BUG 2 FIX: capture input before this iteration's poll (tm_289e at\n"
        "     * 0x05ee) so the inc/dec below can detect a fresh press. */\n"
        "    tm_menu_prev_in = rd16(c, c->ds, 0x3947);\n"
        "    /* 05eb: call 0x2263 */",
    ),
    (
        "main-menu Up edge gate (0x062d)",
        "    if (FLAG_ZF(c)) goto L_0662;\n    /* 062d: dec word ptr [0x3865] */",
        "    if (FLAG_ZF(c)) goto L_0662;\n"
        "    /* BUG 2 FIX: only step on a fresh Up press (edge), not while held. */\n"
        "    if (tm_menu_prev_in == 1) goto L_0662;\n"
        "    /* 062d: dec word ptr [0x3865] */",
    ),
    (
        "main-menu Down edge gate (0x064c)",
        "    if (FLAG_ZF(c)) goto L_0662;\n    /* 064c: inc word ptr [0x3865] */",
        "    if (FLAG_ZF(c)) goto L_0662;\n"
        "    /* BUG 2 FIX: only step on a fresh Down press (edge), not while held. */\n"
        "    if (tm_menu_prev_in == 2) goto L_0662;\n"
        "    /* 064c: inc word ptr [0x3865] */",
    ),
    (
        "difficulty-screen prev-dir reset (two_frame_anim entry)",
        "    wr8(c, c->ds, 0x393c, 0x00);\nL_09c2:",
        "    wr8(c, c->ds, 0x393c, 0x00);\n"
        "    /* DIFFICULTY-SCREEN EDGE DETECTION: reset prev-direction on entry so a\n"
        "       stale value from a previous visit cannot swallow the first press. */\n"
        "    tm_diff_prev_dir = 0;\n"
        "L_09c2:",
    ),
    (
        "difficulty-screen toggle edge gate (0x09e4)",
        "    /* 09e4: je 0x9fb */\n    if (FLAG_ZF(c)) goto L_09fb;",
        "    /* 09e4: je 0x9fb */\n"
        "    /* DIFFICULTY-SCREEN EDGE DETECTION: only toggle [0x393c] on a fresh\n"
        "       direction press (prev dir == 0). A held direction must not re-toggle\n"
        "       every iteration. (Replaces the plain je: _dir==0 and held-dir both\n"
        "       skip the toggle.) */\n"
        "    {\n"
        "        uint16_t _dir = rd16(c, c->ds, 0x3947);\n"
        "        uint16_t _prev = tm_diff_prev_dir;\n"
        "        tm_diff_prev_dir = _dir;\n"
        "        if (_dir == 0 || _prev != 0) goto L_09fb;\n"
        "    }",
    ),
    (
        "keyboard debounce CH>=7 (0x28ee)",
        "    /* 28ee: je 0x28f4 */\n    if (c->cx.b.h == 0x0a) goto L_28f4;",
        "    /* 28ee: je 0x28f4 (relaxed: CH>=7)\n"
        "     * DEBOUNCE FIX: the keyboard loop here required CH==10 (all 10 samples\n"
        "     * differ) before accepting a new input, but the joystick hardware poll\n"
        "     * is throttled (only every 3rd tm_2d42 call re-reads the ports), so the\n"
        "     * first 1-3 samples of a call can still carry the pre-change cached\n"
        "     * joystick value. The joystick loop tolerates this (>=7) but the\n"
        "     * keyboard loop rejected the transition and restored BX=[0x3947],\n"
        "     * discarding the joystick loop's accepted value. A normal tap was\n"
        "     * therefore often swallowed entirely, and a release often rejected,\n"
        "     * leaving [0x3947] stuck so the Bug 2 edge detection blocked the next\n"
        "     * press too (\"always cannot select\"). Accept at >=7 like the joystick\n"
        "     * loop (28c9), tolerating up to 3 stale samples. Applied automatically\n"
        "     * at build time by tools/recomp/patch_tm.py. */\n"
        "    if (c->cx.b.h >= 0x07) goto L_28f4;",
    ),
    (
        "stage-select initial cursor = first unfinished (0x764c)",
        "    /* 764c: add al, 2 */\n"
        "    c->ax.b.l = alu_add8(c, c->ax.b.l, 0x02);\n"
        "    /* 764e: mov byte ptr [0x393d], al */\n"
        "    wr8(c, c->ds, 0x393d, c->ax.b.l);",
        "    /* 764c: add al, 2 (replaced: first unfinished stage)\n"
        "     * STAGE-SELECT INITIAL CURSOR: al is the group's lower bound\n"
        "     * (cs:[0x77c7], from progress [0x3925]); the game always started\n"
        "     * at lower+2, the group's last stage, even when it was already\n"
        "     * cleared, so a repeated confirm re-entered a finished stage and\n"
        "     * Right looked dead on first entry. Start on the first stage at\n"
        "     * or above the lower bound whose clear flag [0x3932+stage] is not\n"
        "     * set; if the whole group is cleared keep the original start\n"
        "     * (lower+2, or the final stage 0). */\n"
        "    {\n"
        "        int _lo = c->ax.b.l;\n"
        "        int _s = _lo;\n"
        "        while (_s <= 9 && rd8(c, c->ds, (uint16_t)(0x3932 + _s)) == 1) _s++;\n"
        "        if (_s > 9) _s = _lo == 0 ? 0 : (_lo + 2 > 9 ? 9 : _lo + 2);\n"
        "        c->ax.b.l = (uint8_t)_s;\n"
        "    }\n"
        "    /* 764e: mov byte ptr [0x393d], al */\n"
        "    wr8(c, c->ds, 0x393d, c->ax.b.l);",
    ),
    (
        "character-select prev-input capture (L_767e)",
        "L_767e:\n    /* 767e: call 0x289e */",
        "L_767e:\n"
        "    /* SELECT-MENU EDGE DETECTION: capture input before this poll. */\n"
        "    tm_sel_prev_in = rd16(c, c->ds, 0x3947);\n"
        "    /* 767e: call 0x289e */",
    ),
    (
        "character-select Right edge gate (0x76a4)",
        "L_76a4:\n    /* 76a4: cmp byte ptr [0x393e], 2 */",
        "L_76a4:\n"
        "    /* SELECT-MENU EDGE DETECTION: held Right must not step again. */\n"
        "    if (tm_sel_prev_in == 8) goto L_76d4;\n"
        "    /* 76a4: cmp byte ptr [0x393e], 2 */",
    ),
    (
        "character-select Left edge gate (0x76bd)",
        "L_76bd:\n    /* 76bd: cmp byte ptr [0x393e], 0 */",
        "L_76bd:\n"
        "    /* SELECT-MENU EDGE DETECTION: held Left must not step again. */\n"
        "    if (tm_sel_prev_in == 4) goto L_76d4;\n"
        "    /* 76bd: cmp byte ptr [0x393e], 0 */",
    ),
    (
        "stage-select prev-input capture (L_7706)",
        "L_7706:\n    /* 7706: call 0x289e */",
        "L_7706:\n"
        "    /* SELECT-MENU EDGE DETECTION: capture input before this poll. */\n"
        "    tm_sel_prev_in = rd16(c, c->ds, 0x3947);\n"
        "    /* 7706: call 0x289e */",
    ),
    (
        "stage-select Right/Down edge gate (0x773a)",
        "L_773a:\n    /* 773a: cmp byte ptr [0x393d], 9 */",
        "L_773a:\n"
        "    /* SELECT-MENU EDGE DETECTION: held Right/Down must not step again. */\n"
        "    if (tm_sel_prev_in == 8 || tm_sel_prev_in == 2) goto L_776d;\n"
        "    /* 773a: cmp byte ptr [0x393d], 9 */",
    ),
    (
        "stage-select Left/Up edge gate (0x7753)",
        "L_7753:\n    /* 7753: mov al, byte ptr cs:[0x77c7] */",
        "L_7753:\n"
        "    /* SELECT-MENU EDGE DETECTION: held Left/Up must not step again. */\n"
        "    if (tm_sel_prev_in == 4 || tm_sel_prev_in == 1) goto L_776d;\n"
        "    /* 7753: mov al, byte ptr cs:[0x77c7] */",
    ),
    (
        "pause/save-menu prev-input capture (L_0ab5)",
        "L_0ab5:\n    /* 0ab5: call 0x289e */",
        "L_0ab5:\n"
        "    /* PAUSE/SAVE-MENU EDGE DETECTION: capture input before this poll. */\n"
        "    tm_save_prev_in = rd16(c, c->ds, 0x3947);\n"
        "    /* 0ab5: call 0x289e */",
    ),
    (
        "pause/save-menu toggle edge gate (0x0ad9)",
        "L_0ad9:\n    /* 0ad9: and word ptr [0x3947], 0xf */",
        "L_0ad9:\n"
        "    /* PAUSE/SAVE-MENU EDGE DETECTION: a held direction must not\n"
        "       re-toggle the save choice (and redraw alternating text) every\n"
        "       poll; require release before the next toggle. */\n"
        "    if (tm_save_prev_in & 0x0f) goto L_0af5;\n"
        "    /* 0ad9: and word ptr [0x3947], 0xf */",
    ),
]

MARKERS = [
    "static int tm_menu_prev_in = 0;",
    "static uint16_t tm_diff_prev_dir = 0;",
    "tm_menu_prev_in = rd16(c, c->ds, 0x3947);",
    "if (tm_menu_prev_in == 1) goto L_0662;",
    "if (tm_menu_prev_in == 2) goto L_0662;",
    "tm_diff_prev_dir = 0;",
    "if (_dir == 0 || _prev != 0) goto L_09fb;",
    "if (c->cx.b.h >= 0x07) goto L_28f4;",
    "static int tm_sel_prev_in = 0;",
    "static int tm_save_prev_in = 0;",
    "while (_s <= 9 && rd8(c, c->ds, (uint16_t)(0x3932 + _s)) == 1) _s++;",
    "if (tm_sel_prev_in == 8) goto L_76d4;",
    "if (tm_sel_prev_in == 4) goto L_76d4;",
    "if (tm_sel_prev_in == 8 || tm_sel_prev_in == 2) goto L_776d;",
    "if (tm_sel_prev_in == 4 || tm_sel_prev_in == 1) goto L_776d;",
    "tm_save_prev_in = rd16(c, c->ds, 0x3947);",
    "if (tm_save_prev_in & 0x0f) goto L_0af5;",
]


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: patch_tm.py <tm_gen.c>", file=sys.stderr)
        return 2
    path = pathlib.Path(sys.argv[1])
    text = path.read_text()

    if all(marker in text for marker in MARKERS):
        print(f"patch_tm: {path} already patched, nothing to do")
        return 0

    applied = 0
    for name, anchor, replacement in PATCHES:
        if replacement in text:
            continue  # already applied (incremental patching of an older gen)
        count = text.count(anchor)
        if count != 1:
            print(
                f"patch_tm: ERROR: anchor for '{name}' found {count} times "
                f"(expected exactly 1) in {path}; the generated code has "
                "changed, refusing to build with unpatched menus",
                file=sys.stderr,
            )
            return 1
        text = text.replace(anchor, replacement)
        applied += 1

    missing = [marker for marker in MARKERS if marker not in text]
    if missing:
        print(f"patch_tm: ERROR: markers missing after patching: {missing}", file=sys.stderr)
        return 1

    path.write_text(text)
    print(f"patch_tm: applied {applied} menu-fix patches to {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
