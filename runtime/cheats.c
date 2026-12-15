/* Debug cheats for exploring the game (not part of the original), and a message for the game speed.
 * God mode (G or Caps Lock, or RUSTY_GODMODE=1): at every frame boundary, while JO.EXE (Rusty) or TM.EXE
 * (Totsugeki! Mix) is loaded, player_health and MP are set to full, player_lives to 9 and time_left to full
 * (1F3Fh frames). Rusty addresses come from the naming work (tools/recomp/names/JO.EXE.tsv, data segment
 * 06E7h of the image): health 29E2h (full 6), lives 29E3h, time 29ECh. TMix addresses were found by
 * memory-diffing live gameplay (TMIX_CHEAT.md): data segment 0885h, health 3836h (full 3, max held in
 * [3926]), lives 3837h, time 3840h (16-bit). A pit or a deadly tile still kills in one step,
 * but no life is lost. The switch is a recorded input event, so replays stay exact.
 * MP max (F8): mind power is set to its maximum once, at the next frame boundary. Rusty: mind_power
 * 29EBh, max 50 (add_mind_power 5C18h clamps at 32h, use_mind_power 5C33h spends it, the HUD draws it
 * as a number; a stage starts at 10). TMix: MP 383Fh, max held in [3927] (20 at the start, raised by
 * MP-container items through 7573h, capped at 50; add 7558h clamps at [3927], spend 758Eh, the HUD
 * draws [383F]/[3927]). F8 writes the current maximum, not a fixed 20, so a raised maximum is kept.
 * The HUD redraw flag is set the way the game's own add functions set it. Also a recorded input event.
 * Stage clear (F12, recorded event F2h): first removes the enemies on screen, then sets the same
 * flag the enemy module's clear service sets
 * (TMix esvc 05h: [3886]=1; Rusty: [2A2A]=1), so the main loop runs the normal AREA CLEAR sequence
 * (story outro, clear flag, back to stage select / next stage). TMix progress [3925] normally advances
 * only when the special item (ENEMY wrapper DF8h: esvc 45h+44h) is picked up, which F12 bypasses, so
 * when this clear completes the current group of three stages (7-9, 4-6, 1-3; 0 is the final stage)
 * and the group is the current progress group, [3925] is advanced here as well (capped at 3), and the
 * stage's item flag [3928+stage] is set like the pickup does. Pressing it in a menu leaves the flag
 * set, so the next stage entered clears at once; that is the player's choice, like MP max on the title.
 * Enemy removal: both games keep 25 objects of 80h bytes (Rusty DS:745Dh, TMix DS:8318h) with the
 * same head layout: +00 on-screen, +01 kind (low nibble; 1 = item, 3 = foreground, 4/5 = enemy;
 * bit 7 is facing), +02 active (1 = live), +03 health/substate (FFh = harmless). Contact damage
 * only comes from kind >= 4, and the enemy module's own destroy-all (boss death) selects kind >= 4
 * as well, so that is the enemy set; items, foreground and other objects are left alone. Removal is
 * silent deactivation (+02 = 0, +00 = 0), the same write the object update makes when an object
 * leaves the camera area, not the death path: no item drops, no score, no killed/respawn flags, no
 * boss-death goal spawn or music fade. The boss is kind >= 4 too and is removed with the rest:
 * F12 is a skip, and leaving the boss alive through the outro would keep the original bug (it can
 * still hit the player while the clear sequence runs). The spawn flags are deliberately not
 * cleared, so nothing respawns during the outro.
 * Game speed: the games' own F1/F10 keys adjust game_speed_frames (0-10 vsync frames per game frame;
 * Rusty [2A8C] default 3, TMix [3940] default 2). Host keys: F1 faster (PC-98 F1), F3 slower (PC-98 F10),
 * F2 resets to the default (recorded event F3h, written here). A change shows the speed (10 - frames). */
#include "rt.h"

#include <stdio.h>

#define JO_DATA_SEGMENT 0x06E7
#define PLAYER_HEALTH 0x29E2
#define PLAYER_LIVES 0x29E3
#define PLAYER_MP 0x29EB
#define PLAYER_MP_HUD_SHOWN 0x2969
#define PLAYER_MP_HUD_PAGE 0x296A
#define PLAYER_INPUT_BITS 0x2A90
#define STAGE_TRANSITION_FLAG 0x2A2A
#define TIME_LEFT 0x29EC
#define FULL_HEALTH 6
#define FULL_MP 50
#define LIVES 9
#define FULL_TIME 0x1F3F
#define GAME_SPEED_FRAMES 0x2A8C
#define DEFAULT_SPEED_FRAMES 3
#define SLOWEST_SPEED_FRAMES 10
#define JO_OBJECTS 0x745D

/* Totsugeki! Mix (TM.EXE): same god mode, different addresses (TMIX_CHEAT.md). */
#define TM_DATA_SEGMENT 0x0885
#define TM_PLAYER_HEALTH 0x3836
#define TM_PLAYER_LIVES 0x3837
#define TM_PLAYER_MP 0x383F
#define TM_PLAYER_MP_MAX 0x3927
#define TM_PLAYER_MP_HUD_SHOWN 0x37A9
#define TM_PLAYER_MP_HUD_PAGE 0x37AA
#define TM_PLAYER_INPUT_BITS 0x3947
#define TM_TIME_LEFT 0x3840
#define TM_FULL_HEALTH 3
#define TM_MAX_HEALTH 0x3926 /* current health cap: grows with heart containers, clamp 6 */
#define TM_MP_MAX_CAP 50
#define TM_STAGE_CLEAR_FLAG 0x3886
#define TM_STAGE_VALUE 0x393D
#define TM_PROGRESS 0x3925
#define TM_ITEM_FLAGS 0x3928
#define TM_CLEAR_FLAGS 0x3932
#define TM_OBJECTS 0x8318
#define TM_GAME_SPEED_FRAMES 0x3940
#define TM_DEFAULT_SPEED_FRAMES 2

/* Object table shared by both games: 25 slots of 80h bytes. */
#define OBJECT_COUNT 25
#define OBJECT_SIZE 0x80
#define OBJECT_ON_SCREEN 0x00
#define OBJECT_KIND 0x01
#define OBJECT_ACTIVE 0x02
#define OBJECT_KIND_ENEMY 4 /* kind 4/5: enemies (and the boss); 1 = item, 3 = foreground */

static int godmode;
static int mp_max_pending;
static int stage_clear_pending;
static int speed_reset_pending;
static int shown_speed_frames = -1;

void cheats_set_godmode(int on)
{
    if (godmode == on) return;
    godmode = on;
    rt_log("god mode %s", on ? "on" : "off");
    display_message(on ? "God mode on" : "God mode off", 3);
}

/* F8 (recorded event F1h): the write itself happens in cheats_frame, which has the CPU; this only
 * remembers the request and tells the player. Pressing it on the title screen is harmless: the
 * stage start resets MP anyway. */
void cheats_request_mp_max(void)
{
    mp_max_pending = 1;
    rt_log("MP max");
    display_message("MP max", 2);
}

/* F12 (recorded event F2h): like MP max, the write happens in cheats_frame. */
void cheats_request_stage_clear(void)
{
    stage_clear_pending = 1;
    rt_log("stage clear");
    display_message("Stage clear", 2);
}

/* F2 (recorded event F3h): reset game_speed_frames to the game's default, in cheats_frame. */
void cheats_request_speed_reset(void)
{
    speed_reset_pending = 1;
    rt_log("game speed reset");
    display_message("Game speed reset", 2);
}

static void show_speed_change(Cpu *c, uint16_t data, uint16_t speed_addr)
{
    int frames = rd16(c, data, speed_addr);
    if (frames > SLOWEST_SPEED_FRAMES) return;
    if (shown_speed_frames >= 0 && frames != shown_speed_frames) {
        char text[64];
        snprintf(text, sizeof(text), "Game speed %d/%d", SLOWEST_SPEED_FRAMES - frames, SLOWEST_SPEED_FRAMES);
        rt_log("game speed frames %d", frames);
        display_message(text, 2);
    }
    shown_speed_frames = frames;
}

/* Silently deactivate every live enemy (kind >= 4, boss included) before the stage-clear flag is
 * set, so nothing is left on screen or able to hit the player during the AREA CLEAR sequence.
 * Items and other objects keep their slots. Returns how many were removed. */
static int clear_enemies(Cpu *c, uint16_t data, uint16_t objects)
{
    int removed = 0;
    for (int i = 0; i < OBJECT_COUNT; i++) {
        uint16_t object = (uint16_t)(objects + i * OBJECT_SIZE);
        if (rd8(c, data, (uint16_t)(object + OBJECT_ACTIVE)) != 1) continue;
        if ((rd8(c, data, (uint16_t)(object + OBJECT_KIND)) & 0x0F) < OBJECT_KIND_ENEMY) continue;
        wr8(c, data, (uint16_t)(object + OBJECT_ACTIVE), 0);
        wr8(c, data, (uint16_t)(object + OBJECT_ON_SCREEN), 0);
        removed++;
    }
    rt_log("stage clear: removed %d enemies", removed);
    return removed;
}

void cheats_frame(Cpu *c)
{
    uint16_t load_seg;
    if (rt_instance_segment("JO.EXE", &load_seg) || rt_instance_segment("en/JO.EXE", &load_seg)) {
        uint16_t data = (uint16_t)(load_seg + JO_DATA_SEGMENT);
        show_speed_change(c, data, GAME_SPEED_FRAMES);
        if (speed_reset_pending) {
            speed_reset_pending = 0;
            wr16(c, data, GAME_SPEED_FRAMES, DEFAULT_SPEED_FRAMES);
            rt_log("game speed frames reset to %d", DEFAULT_SPEED_FRAMES);
        }
        if (mp_max_pending) {
            mp_max_pending = 0;
            wr8(c, data, PLAYER_MP, FULL_MP);
            wr8(c, data, PLAYER_MP_HUD_SHOWN, 0xFF);
            wr8(c, data, PLAYER_MP_HUD_PAGE, 0);
        }
        if (stage_clear_pending) {
            stage_clear_pending = 0;
            clear_enemies(c, data, JO_OBJECTS);
            wr8(c, data, STAGE_TRANSITION_FLAG, 1);
        }
        if (!godmode) return;
        wr8(c, data, PLAYER_HEALTH, FULL_HEALTH);
        wr8(c, data, PLAYER_LIVES, LIVES);
        wr16(c, data, TIME_LEFT, FULL_TIME);
        /* God mode includes MP max (Chang 2026-12-14): MP refilled every frame, HUD redrawn. */
        if (rd8(c, data, PLAYER_MP) != FULL_MP) {
            wr8(c, data, PLAYER_MP, FULL_MP);
            wr8(c, data, PLAYER_MP_HUD_SHOWN, 0xFF);
            wr8(c, data, PLAYER_MP_HUD_PAGE, 0);
        }
        return;
    }
    if (rt_instance_segment("TM.EXE", &load_seg)) {
        uint16_t data = (uint16_t)(load_seg + TM_DATA_SEGMENT);
        show_speed_change(c, data, TM_GAME_SPEED_FRAMES);
        if (speed_reset_pending) {
            speed_reset_pending = 0;
            wr16(c, data, TM_GAME_SPEED_FRAMES, TM_DEFAULT_SPEED_FRAMES);
            rt_log("game speed frames reset to %d", TM_DEFAULT_SPEED_FRAMES);
        }
        if (mp_max_pending) {
            mp_max_pending = 0;
            int max = rd8(c, data, TM_PLAYER_MP_MAX);
            if (max > TM_MP_MAX_CAP) max = TM_MP_MAX_CAP;
            wr8(c, data, TM_PLAYER_MP, (uint8_t)max);
            wr8(c, data, TM_PLAYER_MP_HUD_SHOWN, 0xFF);
            wr8(c, data, TM_PLAYER_MP_HUD_PAGE, 0);
        }
        if (stage_clear_pending) {
            stage_clear_pending = 0;
            int stage = rd8(c, data, TM_STAGE_VALUE);
            if (stage <= 9 && rd8(c, data, TM_STAGE_CLEAR_FLAG) != 1) {
                wr8(c, data, TM_ITEM_FLAGS + stage, 1);
                /* Groups are 7-9, 4-6, 1-3 and the final stage 0. The game's own clear path
                 * (5C92h) sets this stage's clear flag after the outro; advance the progress
                 * only when that completes the current progress group. */
                static const int8_t group_of[10] = {3, 2, 2, 2, 1, 1, 1, 0, 0, 0};
                static const int8_t group_first[4] = {7, 4, 1, 0};
                static const int8_t group_count[4] = {3, 3, 3, 1};
                int group = group_of[stage];
                int complete = 1;
                for (int i = 0; i < group_count[group]; i++) {
                    int member = group_first[group] + i;
                    if (member != stage && rd8(c, data, TM_CLEAR_FLAGS + member) != 1) complete = 0;
                }
                int progress = rd8(c, data, TM_PROGRESS);
                if (complete && progress == group && progress < 3)
                    wr8(c, data, TM_PROGRESS, (uint8_t)(progress + 1));
                clear_enemies(c, data, TM_OBJECTS);
                wr8(c, data, TM_STAGE_CLEAR_FLAG, 1);
            }
        }
        if (!godmode) return;
        uint8_t cap = rd8(c, data, TM_MAX_HEALTH);
        wr8(c, data, TM_PLAYER_HEALTH, cap >= TM_FULL_HEALTH && cap <= 6 ? cap : TM_FULL_HEALTH);
        wr8(c, data, TM_PLAYER_LIVES, LIVES);
        wr16(c, data, TM_TIME_LEFT, FULL_TIME);
        /* God mode includes MP max (Chang 2026-12-14): MP refilled to current cap every frame. */
        int mpmax = rd8(c, data, TM_PLAYER_MP_MAX);
        if (mpmax > TM_MP_MAX_CAP) mpmax = TM_MP_MAX_CAP;
        if (mpmax > 0 && rd8(c, data, TM_PLAYER_MP) != mpmax) {
            wr8(c, data, TM_PLAYER_MP, (uint8_t)mpmax);
            wr8(c, data, TM_PLAYER_MP_HUD_SHOWN, 0xFF);
            wr8(c, data, TM_PLAYER_MP_HUD_PAGE, 0);
        }
        return;
    }
    shown_speed_frames = -1;
}

/* The game's input bits are exactly ESC (100h): the ESC tap in pc98.c is released as soon
 * as the game has seen it, so TMix's pause/save menu (which exits while ESC is still held) stays open
 * and Rusty's handle_pause sees the release it waits for. */
int cheats_esc_seen(Cpu *c)
{
    uint16_t load_seg;
    if (rt_instance_segment("JO.EXE", &load_seg) || rt_instance_segment("en/JO.EXE", &load_seg))
        return rd16(c, (uint16_t)(load_seg + JO_DATA_SEGMENT), PLAYER_INPUT_BITS) == 0x0100;
    if (rt_instance_segment("TM.EXE", &load_seg))
        return rd16(c, (uint16_t)(load_seg + TM_DATA_SEGMENT), TM_PLAYER_INPUT_BITS) == 0x0100;
    return 0;
}

void cheats_snapshot(StateStream *s)
{
    STATE(s, godmode);
}
