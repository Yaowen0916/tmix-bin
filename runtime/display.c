/* Host display and keyboard. With -DRUSTY_SDL: SDL3 window; the GPU path (gpu.c: decode and the F10
 * display filters as shaders) is the default, the CPU frame (video_render + filters.c in an SDL
 * renderer) is the fallback when no GPU device can be used, and RUSTY_RENDERER=cpu forces the CPU
 * path (RUSTY_RENDERER=gpu is the old spelling of the default). PC-98 key codes come from host keys.
 * Without RUSTY_SDL (tests, headless runs) all functions are empty. The 640x400 frame is shown at
 * 4:3 always (STRICT 4:3 RULE 2026-12-15; 16:10 retired), letterboxed with coffee 26,17,11 bars; RUSTY_SCALE sets the
 * window scale (default 2, so 1280x960). Sound goes to an SDL audio stream (the emulation keeps
 * about 70 ms queued, at most 0.2 s; RUSTY_MUTE=1 disables it). F5 saves and F4 loads a snapshot in
 * the current slot, F6/F7 select the slot (state.c), G or Caps Lock switches god mode, F8 sets MP
 * to max (cheats.c), F11 switches full screen.
 * P (keyboard) and Back/Select (gamepad) are the host pause (pc98.c): a press pauses at once and
 * shows PAUSE, the next press resumes. ESC is not intercepted: it goes to the game as a tap (TMix's
 * own pause/save menu, Rusty's own pause), with no host PAUSE over the game's menu. Gamepads (SDL3
 * gamepad API, hot plug) press the same PC-98 keys: D-pad and left stick = arrows, A (south) = Z
 * (jump), X (west) = X (whip), Y (north) = Z+X (special weapon, both keys in the same frame),
 * B (east) + left/right = run (the game runs on up+left / up+right), Start = Return,
 * Back/Select = pause (above), RB/LB = F1/F3 (game speed faster/slower; F2 resets the speed). Messages (display_message: missing
 * ROMs, saves, god mode, MP max, game speed, gamepads) are drawn over the game frame with the SDL
 * debug font for some seconds on the CPU path, and shown in the window title on the GPU path (not
 * in frame dumps); a fatal error also opens a message window (display_fatal).
 * Test hooks (frame = display_frame calls, which keep counting while paused): RUSTY_TEST_KEYS=
 * "frame:KEY,..." (KEY = P, ESC, F1, F2, F3, F8, F10, F12, Z, X, RETURN) pushes real SDL key events, and
 * RUSTY_SCREENSHOT="frame:path.ppm,..." writes the presented window (CPU path; with RUSTY_FAST only
 * the screenshot frames are rendered, so a dummy-driver run can check keys, filters and 4:3). */
#include "rt.h"
#include "sound.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_MESSAGES 4
#define MESSAGE_SIZE 256

typedef struct {
    char text[MESSAGE_SIZE];
    int seconds;
    uint64_t until_ms;
} Message;

/* Waiting or shown messages; the time of a message starts when it is first drawn (it can come before the window). */
static Message messages[MAX_MESSAGES];
static int message_count;

void display_message(const char *text, int seconds)
{
    if (message_count == MAX_MESSAGES) {
        memmove(messages, messages + 1, sizeof(messages[0]) * (MAX_MESSAGES - 1));
        message_count--;
    }
    Message *message = &messages[message_count++];
    snprintf(message->text, sizeof(message->text), "%s", text);
    message->seconds = seconds;
    message->until_ms = 0;
}

/* The host pause overlay (pc98.c): PAUSE stays on screen while paused, unlike the timed messages.
 * The CPU renderer draws it (draw_pause), the GPU present shader draws it too (present.frag). */
static int pause_overlay;

void display_set_pause(int on)
{
    pause_overlay = on != 0;
}

int display_pause_shown(void)
{
    return pause_overlay;
}

static uint8_t key_down[128];
static uint8_t key_queue[32];
static int queue_head;
static int queue_tail;

int display_key_down(uint8_t code)
{
    return code < 128 && key_down[code];
}

int display_key_queued(uint8_t *code, int remove)
{
    if (queue_head == queue_tail) return 0;
    *code = key_queue[queue_head];
    if (remove) queue_head = (queue_head + 1) % 32;
    return 1;
}

void display_key_push(uint8_t code)
{
    if ((queue_tail + 1) % 32 != queue_head) {
        key_queue[queue_tail] = code;
        queue_tail = (queue_tail + 1) % 32;
    }
}

void display_key_set(uint8_t code, int down)
{
    if (code >= 128) return;
    if (down && !key_down[code] && (queue_tail + 1) % 32 != queue_head) {
        key_queue[queue_tail] = code;
        queue_tail = (queue_tail + 1) % 32;
    }
    key_down[code] = (uint8_t)down;
}

/* A key held or released without a key press in the queue (after a load: input_after_load). */
void display_key_hold(uint8_t code, int down)
{
    if (code < 128) key_down[code] = (uint8_t)down;
}

/* Snapshot: the PC-98 keyboard (keys down and the key queue). */
void display_snapshot(StateStream *s)
{
    STATE(s, key_down);
    STATE(s, key_queue);
    STATE(s, queue_head);
    STATE(s, queue_tail);
}

#ifdef RUSTY_SDL
#include "filters.h"
#include "gpu.h"
#include "virtual_keyboard.h"

#define SRC_W 640
#define SRC_H 400
#define FRAME_PERIOD_MS (1000.0 / 56.4206)

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture_src;      /* 640x400, FILTER_NONE */
static SDL_Texture *texture_filtered; /* 1280x800, the F10 filters */
static SDL_AudioStream *audio;
static unsigned long audio_put_frames, audio_dropped_frames;
static int audio_peak;
static unsigned audio_stat_calls;
static int gpu_output;
static int filter_mode = FILTER_NONE;
static uint8_t filtered[1280 * 800 * 3];
static uint8_t previous_src[SRC_W * SRC_H * 3];
static int texture_mode = -1; /* the filter mode the textures hold, -1 = nothing yet */

#define PC98_RETURN 0x1C
#define PC98_Z 0x29
#define PC98_X 0x2A
#define PC98_UP 0x43
#define PC98_LEFT 0x46
#define PC98_RIGHT 0x48
#define PC98_DOWN 0x4B
#define PC98_F1 0x62
#define PC98_F10 0x6B
#define STICK_THRESHOLD 16000
#define SOURCE_STICK (1u << 31)
#define SOURCE_RUN (1u << 30)

/* The gamepad inputs that hold each PC-98 key (a bit per button, SOURCE_STICK for the left stick): the key goes up
 * when the last one is released, so the D-pad and the stick (or A and Y, both Z) do not cancel each other. */
static uint32_t gamepad_sources[128];
static int run_button;

#define TEXT_COLUMNS 78
#define LINE_HEIGHT 10.0f
#define TEXT_LEFT 8.0f

/* Game identity for the window title: the launcher passes
 * RETRO_GAME_TITLE / RETRO_GAME_ID; the compile-time default is set
 * per project in CMake (TMix / Rusty). Never hardcode one game here:
 * this runtime is shared, and TMix must not show "Rusty". */
#ifndef RETRO_GAME_NAME
#define RETRO_GAME_NAME "RetroPC98"
#endif
static const char *game_title(void)
{
    const char *t = getenv("RETRO_GAME_TITLE");
    if (t && *t) return t;
    t = getenv("RETRO_GAME_ID");
    if (t && *t) return t;
    return RETRO_GAME_NAME;
}

static int logical_height(void)
{
    return 480; /* 640x480 logical = 4:3 */
}

/* ---- Virtual Japanese keyboard bezel (PC-98 first layer) ---- */
static int vk_enabled;   /* F2 setting: feature on for this game */
static int vk_visible;   /* bezel currently shown (Right Ctrl+K) */
static int vk_pressed = -1;      /* button held by the mouse, -1 = none */
static uint32_t vk_held_mask;    /* modifier buttons toggled held */
static uint32_t vk_lock_mask;    /* lock buttons toggled (host-side state;
                                    guest LED readback is not wired yet) */
static uint64_t vk_release_at;   /* min-press guarantee for short clicks */
static int vk_release_index = -1;

static int vk_read_setting(void)
{
    int v = vk_parse_bool(getenv("RETRO_VIRTUAL_KEYBOARD"));
    if (v >= 0) return v;
    v = vk_parse_bool(getenv("RETROPC98_VIRTUAL_KEYBOARD"));
    if (v >= 0) return v;
    /* F2 per-game files, first hit wins. */
    static const char *paths[] = {"Info/KOUKAI2.ini", "RetroPC98.ini",
                                  "Info\\KOUKAI2.ini"};
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *f = fopen(paths[i], "r");
        if (!f) continue;
        char line[256];
        int found = -1;
        while (fgets(line, sizeof line, f)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            char *k = line;
            while (*k == ' ' || *k == '\t') k++;
            char *ke = k + strlen(k);
            while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = 0;
            if (strcasecmp(k, "VirtualKeyboard") != 0) continue;
            char *val = eq + 1;
            while (*val == ' ' || *val == '\t') val++;
            char *ve = val + strlen(val);
            while (ve > val && (ve[-1] == '\n' || ve[-1] == '\r' ||
                                ve[-1] == ' ' || ve[-1] == '\t')) *--ve = 0;
            found = vk_parse_bool(val);
            break;
        }
        fclose(f);
        if (found >= 0) return found;
    }
    return 0; /* default off: not every game needs a keyboard */
}

static void vk_send(int index, int down)
{
    const VkKey *key = &vk_pc98_keys[index];
    if (key->flags & VK_FLAG_COMBO) {
        if (down) {
            pc98_host_key(key->code, 1);
            pc98_host_key(key->code2, 1);
        } else {
            pc98_host_key(key->code2, 0);
            pc98_host_key(key->code, 0);
        }
    } else {
        pc98_host_key(key->code, down);
    }
    rt_log("vkeyboard: %s %s code=%02X%s", key->label, down ? "down" : "up",
           key->code, (key->flags & VK_FLAG_COMBO) ? " (combo)" : "");
}

static void vk_release_all(void)
{
    if (vk_pressed >= 0) { vk_send(vk_pressed, 0); vk_pressed = -1; }
    for (int i = 0; i < VK_PC98_COUNT; i++)
        if (vk_held_mask & (1u << i)) vk_send(i, 0);
    vk_held_mask = 0;
    vk_release_index = -1;
}

/* Button rectangles in window coordinates. The game viewport is the
 * centred 4:3 letterbox; keys split into the left and right bars.
 * STRICT 4:3 RULE (Chang, 2026-12-15): window mode is exactly 4:3 and
 * fullscreen keeps 4:3 centred with solid side bars. The virtual
 * keyboard lives ONLY in those fullscreen side bars: no bottom drawer
 * over the game in window mode, ever. */
typedef struct { float x, y, w, h; } VkRect;
static VkRect vk_rects[VK_PC98_COUNT];
static float vk_view_x, vk_view_y, vk_view_w, vk_view_h;

static void vk_layout(void)
{
    int width = 0, height = 0;
    SDL_GetWindowSize(window, &width, &height);
    if (width <= 0 || height <= 0) return;
    float aspect = 4.0f / 3.0f;
    vk_view_w = (float)width;
    vk_view_h = vk_view_w / aspect;
    if (vk_view_h > (float)height) {
        vk_view_h = (float)height;
        vk_view_w = vk_view_h * aspect;
    }
    vk_view_x = ((float)width - vk_view_w) / 2.0f;
    vk_view_y = ((float)height - vk_view_h) / 2.0f;
    int half = (VK_PC98_COUNT + 1) / 2;
    float bar = vk_view_x;
    int fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    if (fullscreen && bar >= 72.0f) { /* side bars: left half / right half */
        for (int i = 0; i < VK_PC98_COUNT; i++) {
            int side = i >= half;
            int row = side ? i - half : i;
            int rows = side ? VK_PC98_COUNT - half : half;
            float bh = vk_view_h / (float)rows;
            vk_rects[i] = (VkRect){side ? vk_view_x + vk_view_w + 4.0f : 4.0f,
                                   vk_view_y + row * bh + 2.0f,
                                   bar - 8.0f, bh - 4.0f};
        }
    } else { /* window mode / narrow bars: no bezel at all (see above) */
        for (int i = 0; i < VK_PC98_COUNT; i++)
            vk_rects[i] = (VkRect){-1.0f, -1.0f, 0.0f, 0.0f};
    }
}

static int vk_hit(float x, float y)
{
    if (!vk_enabled || !vk_visible) return -1;
    vk_layout();
    for (int i = 0; i < VK_PC98_COUNT; i++) {
        VkRect *r = &vk_rects[i];
        if (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h)
            return i;
    }
    return -1;
}

static int vk_in_bar(float x, float y)
{
    if (!vk_enabled || !vk_visible) return 0;
    vk_layout();
    return x < vk_view_x || x >= vk_view_x + vk_view_w ||
           y < vk_view_y || y >= vk_view_y + vk_view_h;
}

/* Returns 1 when the bezel was drawn (presentation left in window-sized
 * STRETCH; the caller must present before restoring LETTERBOX, see below). */
static int vk_draw(void)
{
    if (!vk_enabled || !vk_visible || gpu_output || !renderer) return 0;
    vk_layout();
    if (vk_rects[0].w <= 0.0f) return 0; /* not fullscreen side bars */
    /* Draw in window coordinates via a window-sized STRETCH presentation.
     * Switching to DISABLED mid-frame leaves the letterbox offset/scale
     * behind on the Windows renderer (fix10: only the first button showed,
     * pushed into the game area); STRETCH resets offset to 0 and scale to
     * 1, so SDL_SetRenderScale for the labels also stays exact. */
    int win_w = 0, win_h = 0;
    SDL_GetWindowSize(window, &win_w, &win_h);
    SDL_SetRenderLogicalPresentation(renderer, win_w, win_h,
                                     SDL_LOGICAL_PRESENTATION_STRETCH);
    SDL_SetRenderViewport(renderer, NULL);
    SDL_SetRenderClipRect(renderer, NULL);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < VK_PC98_COUNT; i++) {
        VkRect *r = &vk_rects[i];
        int active = i == vk_pressed || (vk_held_mask & (1u << i)) ||
                     (vk_lock_mask & (1u << i));
        SDL_FRect box = {r->x, r->y, r->w, r->h};
        if (active) SDL_SetRenderDrawColor(renderer, 90, 70, 20, 235);
        else SDL_SetRenderDrawColor(renderer, 24, 24, 32, 225);
        SDL_RenderFillRect(renderer, &box);
        SDL_SetRenderDrawColor(renderer, 200, 180, 120, 255);
        SDL_RenderRect(renderer, &box);
        /* Debug font is 8x8 ASCII: label centred, scaled by bar width. */
        float scale = r->w / 96.0f;
        if (scale < 1.0f) scale = 1.0f;
        if (scale > 2.5f) scale = 2.5f;
        SDL_SetRenderScale(renderer, scale, scale);
        float tw = (float)strlen(vk_pc98_keys[i].label) * 8.0f;
        SDL_SetRenderDrawColor(renderer, 255, 240, 200, 255);
        SDL_RenderDebugText(renderer, (r->x + (r->w - tw * scale) / 2.0f) / scale,
                            (r->y + (r->h - 8.0f * scale) / 2.0f) / scale,
                            vk_pc98_keys[i].label);
        SDL_SetRenderScale(renderer, 1.0f, 1.0f);
    }
    /* Do NOT restore LETTERBOX here: SDL draws the letterbox bars into the
     * framebuffer at SDL_RenderPresent time when logical presentation is
     * enabled, painting black over the bezel buttons in the side bars
     * (fix11 fullscreen: bezel invisible; window drawer over the game area
     * survived). Present in STRETCH, restore LETTERBOX after present. */
    return 1;
}

/* Mouse press/release on the bezel. Returns 1 when consumed (never
 * forwarded to the guest). */
static int vk_mouse_button(float x, float y, int down)
{
    if (!vk_enabled || !vk_visible) return 0;
    int index = vk_hit(x, y);
    if (down) {
        if (index < 0) return vk_in_bar(x, y);
        const VkKey *key = &vk_pc98_keys[index];
        if (key->flags & VK_FLAG_MODIFIER) {
            if (vk_held_mask & (1u << index)) {
                vk_held_mask &= ~(1u << index);
                vk_send(index, 0);
            } else {
                vk_held_mask |= 1u << index;
                vk_send(index, 1);
            }
        } else {
            if (key->flags & VK_FLAG_LOCK) vk_lock_mask ^= 1u << index;
            vk_pressed = index;
            vk_send(index, 1);
        }
        return 1;
    }
    if (vk_pressed >= 0) {
        /* Short clicks still register: hold at least ~100 ms. */
        vk_release_index = vk_pressed;
        vk_release_at = SDL_GetTicks() + 100;
        vk_pressed = -1;
        return 1;
    }
    return vk_in_bar(x, y);
}

static void vk_tick(void)
{
    if (vk_release_index >= 0 && SDL_GetTicks() >= vk_release_at) {
        vk_send(vk_release_index, 0);
        vk_release_index = -1;
    }
}

static void vk_toggle_visible(void)
{
    if (!vk_enabled) {
        display_message("Virtual keyboard: off (F2 per-game setting)", 2);
        rt_log("vkeyboard: Right Ctrl+K ignored, feature off in F2");
        return;
    }
    vk_visible = !vk_visible;
    if (!vk_visible) vk_release_all();
    display_message(vk_visible ? "Virtual keyboard: on (cheats disabled)"
                               : "Virtual keyboard: hidden", 2);
    rt_log("vkeyboard: bezel %s", vk_visible ? "shown" : "hidden");
}

static int vk_cheat_blocked(const char *what)
{
    if (!vk_enabled) return 0;
    display_message("Cheats disabled: virtual keyboard is on (F2)", 2);
    rt_log("vkeyboard: cheat blocked (%s)", what);
    return 1;
}


/* Drop expired messages (their time starts at the first frame that shows them); returns the count left. */
static int prune_messages(void)
{
    uint64_t now = SDL_GetTicks();
    int kept = 0;
    for (int i = 0; i < message_count; i++) {
        if (!messages[i].until_ms) messages[i].until_ms = now + (uint64_t)messages[i].seconds * 1000;
        if (messages[i].until_ms > now) messages[kept++] = messages[i];
    }
    message_count = kept;
    return kept;
}

/* The next line of text (at most TEXT_COLUMNS characters, broken at a space or a newline); returns its length and
 * sets *next to the start of the following line. */
static int next_line(const char *text, const char **next)
{
    int length = 0, space = -1;
    while (text[length] && text[length] != '\n' && length < TEXT_COLUMNS) {
        if (text[length] == ' ') space = length;
        length++;
    }
    if (text[length] && text[length] != '\n' && space > 0) length = space;
    *next = text + length + (text[length] == ' ' || text[length] == '\n');
    return length;
}

static void draw_messages(void)
{
    prune_messages();
    float y = 6.0f;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < message_count; i++) {
        const char *text = messages[i].text;
        while (*text) {
            const char *next;
            char line[TEXT_COLUMNS + 1];
            int length = next_line(text, &next);
            memcpy(line, text, (size_t)length);
            line[length] = 0;
            SDL_FRect box = {TEXT_LEFT - 4.0f, y - 1.0f, (float)length * 8.0f + 8.0f, LINE_HEIGHT};
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 200);
            SDL_RenderFillRect(renderer, &box);
            SDL_SetRenderDrawColor(renderer, 255, 255, 160, 255);
            SDL_RenderDebugText(renderer, TEXT_LEFT, y, line);
            y += LINE_HEIGHT;
            text = next;
        }
        y += 4.0f;
    }
}

static void draw_pause(void)
{
    if (!pause_overlay) return;
    float centre_y = (float)logical_height() / 2.0f;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_FRect box = {320.0f - 44.0f, centre_y - 12.0f, 88.0f, 24.0f};
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 200);
    SDL_RenderFillRect(renderer, &box);
    SDL_SetRenderDrawColor(renderer, 255, 255, 160, 255);
    /* The debug font is 8x8: draw PAUSE three times, offset by a pixel, for a bolder look. */
    SDL_RenderDebugText(renderer, 320.0f - 20.0f, centre_y - 4.0f, "PAUSE");
    SDL_RenderDebugText(renderer, 320.0f - 19.0f, centre_y - 4.0f, "PAUSE");
    SDL_RenderDebugText(renderer, 320.0f - 20.0f, centre_y - 3.0f, "PAUSE");
}

void display_after_load(void)
{
    if (audio) SDL_ClearAudioStream(audio);
    texture_mode = -1; /* the loaded frame may differ from the texture even if it matches previous_src */
}

void display_fatal(const char *text)
{
    if (getenv("RUSTY_HEADLESS") || getenv("RUSTY_FAST")) return;
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, game_title(), text, window);
}

static int pc98_code(SDL_Scancode scancode)
{
    switch (scancode) {
    case SDL_SCANCODE_UP: return 0x43;
    case SDL_SCANCODE_DOWN: return 0x4B;
    case SDL_SCANCODE_LEFT: return 0x46;
    case SDL_SCANCODE_RIGHT: return 0x48;
    case SDL_SCANCODE_KP_8: return 0x43;
    case SDL_SCANCODE_KP_2: return 0x4B;
    case SDL_SCANCODE_KP_4: return 0x46;
    case SDL_SCANCODE_KP_6: return 0x48;
    case SDL_SCANCODE_Z: return 0x29;
    case SDL_SCANCODE_X: return 0x2A;
    case SDL_SCANCODE_SPACE: return 0x34;
    case SDL_SCANCODE_RETURN: return 0x1C;
    case SDL_SCANCODE_F1: return 0x62;
    case SDL_SCANCODE_F10: return 0x6B;
    default: return -1;
    }
}

double display_audio_queued_seconds(void)
{
    if (!audio) return -1;
    return (double)SDL_GetAudioStreamQueued(audio) / (4.0 * sound_output_rate());
}

void display_audio(const int16_t *samples, int frames)
{
    if (!audio) return;
    for (int i = 0; i < frames * 2; i++) {
        int v = samples[i] < 0 ? -samples[i] : samples[i];
        if (v > audio_peak) audio_peak = v;
    }
    int queued = SDL_GetAudioStreamQueued(audio);
    int limit = (int)(sound_output_rate() * 4); /* 1 second of stereo s16 */
    if (queued > limit) {
        /* The device is not draining (wrong/paused device): drop the stale queue and
         * resume instead of silently discarding every new chunk forever. */
        rt_log("SDL audio: queue stuck at %d bytes, clearing and resuming", queued);
        SDL_ClearAudioStream(audio);
        SDL_ResumeAudioStreamDevice(audio);
        audio_dropped_frames += (unsigned long)frames;
        return;
    }
    if (SDL_PutAudioStreamData(audio, samples, frames * 4)) audio_put_frames += (unsigned long)frames;
    else audio_dropped_frames += (unsigned long)frames;
    if (++audio_stat_calls % 600 == 0)
        rt_log("SDL audio stats: put %lu frames, dropped %lu, peak %d, queued %d bytes, paused %d",
               audio_put_frames, audio_dropped_frames, audio_peak, SDL_GetAudioStreamQueued(audio),
               SDL_AudioStreamDevicePaused(audio) ? 1 : 0);
}

/* Open the audio stream before any window/renderer/GPU work (display_init), so a renderer
 * failure can never silence the game: fix1 made the GPU path the default and open_audio sat
 * after it, so any GPU/renderer failure path returned before audio was opened, with no log
 * line to show it. Idempotent; every outcome is logged with the driver and device name. */
static void open_audio(void)
{
    if (audio) return;
    if (getenv("RUSTY_MUTE")) {
        rt_log("SDL audio: RUSTY_MUTE set (no sound)");
        return;
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        rt_log("SDL audio init: %s (no sound)", SDL_GetError());
        return;
    }
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");
    SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, (int)sound_output_rate()};
    audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, 0, 0);
    if (!audio) {
        rt_log("SDL audio: %s (no sound)", SDL_GetError());
        return;
    }
    if (!SDL_ResumeAudioStreamDevice(audio)) rt_log("SDL audio resume: %s", SDL_GetError());
    sound_set_audio_output(1);
    const char *driver = SDL_GetCurrentAudioDriver();
    const char *device = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(audio));
    rt_log("build fix14+CRT-shader 2026-12-15 (real glslc: present.frag actually recompiled, GPU CRT now honours RETRO_CRT_* F2 params incl. curvature; fix13 normalised barrel k=curve*0.18; fullscreen virtual keyboard bezel; Alt+Enter/F11; Right Ctrl+K; title identity)");
    {
        const CrtParams *crt = crt_params();
        rt_log("CRT params: scan=%d curve=%d mask=%d glow=%d vignette=%d (RETRO_CRT_*)",
               crt->scan, crt->curve, crt->mask, crt->glow, crt->vignette);
    }
    rt_log("SDL audio: %d Hz stereo, driver %s, device %s", spec.freq, driver ? driver : "?",
           device ? device : "?");
}

/* The CPU filter workers: the frame is split into row bands (filters.h filter_apply_rows), one band
 * on the main thread and one per worker, so a filter costs about 1/(cores) of the single-thread
 * time. The pool is created on the first filtered frame; RUSTY_FILTER_THREADS=<n> sets the total
 * band count (1 = no workers). If thread creation fails the frame is filtered on the main thread. */
#define FILTER_WORKERS_MAX 7

typedef struct {
    SDL_Thread *thread;
    SDL_Semaphore *go;
    SDL_Semaphore *done;
    int mode;
    const uint8_t *src;
    uint8_t *dst;
    int dst_stride;
    int y0;
    int y1;
} FilterWorker;

static FilterWorker filter_workers[FILTER_WORKERS_MAX];
static int filter_worker_count = -1; /* -1 = pool not created yet */

static int filter_worker_main(void *data)
{
    FilterWorker *worker = data;
    for (;;) {
        SDL_WaitSemaphore(worker->go);
        filter_apply_rows(worker->mode, worker->src, SRC_W, SRC_H, worker->dst, worker->dst_stride,
                          worker->y0, worker->y1);
        SDL_SignalSemaphore(worker->done);
    }
    return 0;
}

static void create_filter_workers(void)
{
    int bands;
    const char *setting = getenv("RUSTY_FILTER_THREADS");
    if (setting) {
        bands = atoi(setting);
    } else {
        bands = SDL_GetNumLogicalCPUCores();
        if (bands > FILTER_WORKERS_MAX + 1) bands = FILTER_WORKERS_MAX + 1;
    }
    filter_worker_count = 0;
    for (int i = 0; i + 1 < bands && i < FILTER_WORKERS_MAX; i++) {
        FilterWorker *worker = &filter_workers[i];
        worker->go = SDL_CreateSemaphore(0);
        worker->done = SDL_CreateSemaphore(0);
        worker->thread = worker->go && worker->done ? SDL_CreateThread(filter_worker_main, "filter", worker) : 0;
        if (!worker->thread) break;
        filter_worker_count++;
    }
    rt_log("display: CPU filters on %d thread(s)", filter_worker_count + 1);
}

/* Filter src into dst (rows of dst_stride bytes), split over the worker pool. */
static void apply_filter(int mode, const uint8_t *src, uint8_t *dst, int dst_stride)
{
    if (filter_worker_count < 0) create_filter_workers();
    int bands = filter_worker_count + 1;
    if (bands == 1) {
        filter_apply_rows(mode, src, SRC_W, SRC_H, dst, dst_stride, 0, SRC_H);
        return;
    }
    for (int i = 0; i < filter_worker_count; i++) {
        FilterWorker *worker = &filter_workers[i];
        worker->mode = mode;
        worker->src = src;
        worker->dst = dst;
        worker->dst_stride = dst_stride;
        worker->y0 = SRC_H * (i + 1) / bands;
        worker->y1 = SRC_H * (i + 2) / bands;
        SDL_SignalSemaphore(worker->go);
    }
    filter_apply_rows(mode, src, SRC_W, SRC_H, dst, dst_stride, 0, SRC_H / bands);
    for (int i = 0; i < filter_worker_count; i++) SDL_WaitSemaphore(filter_workers[i].done);
}

static int open_cpu_renderer(void)
{
    renderer = SDL_CreateRenderer(window, 0);
    if (!renderer) {
        rt_log("SDL renderer: %s", SDL_GetError());
        return 0;
    }
    /* BUG 4 FIX: do NOT vsync. The game runs at the PC-98 rate 56.42 Hz
     * (FRAME_RATE 56.4206) and is paced to wall clock by the audio queue
     * (keep_to_wall_clock). A 60 Hz display vsync fights that pacing:
     * SDL_RenderPresent blocks up to a full 16.7 ms waiting for vsync, and
     * the 56.42-vs-60 mismatch repeats/skips frames (judder). With many
     * sprites a frame that overruns 16.7 ms misses a whole vsync slot, so
     * input feels delayed exactly when the screen is busy. Presenting
     * immediately (vsync off) shows each game frame at its own 56.42 Hz
     * pace with minimal latency; the cost is possible tearing, which is
     * far less noticeable than the judder/latency here. Override with
     * RUSTY_VSYNC=1 to re-enable vsync. */
    {
        const char *vsync = getenv("RUSTY_VSYNC");
        SDL_SetRenderVSync(renderer, (vsync && atoi(vsync) != 0) ? 1 : 0);
    }
    SDL_SetRenderLogicalPresentation(renderer, SRC_W, logical_height(), SDL_LOGICAL_PRESENTATION_LETTERBOX);
    texture_src = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, SRC_W, SRC_H);
    texture_filtered = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING,
                                          2 * SRC_W, 2 * SRC_H);
    if (!texture_src || !texture_filtered) {
        rt_log("SDL texture: %s", SDL_GetError());
        return 0;
    }
    /* At 4:3 the 400 lines stretch to 480, so nearest would make uneven rows: linear evens them out
     * (the GPU path's sharp bilinear does the same job). Square pixels keep exact nearest. */
    SDL_SetTextureScaleMode(texture_src, SDL_SCALEMODE_LINEAR);
    SDL_SetTextureScaleMode(texture_filtered, SDL_SCALEMODE_LINEAR);
    rt_log("display: CPU frame with SDL renderer %s", SDL_GetRendererName(renderer));
    return 1;
}

static void parse_test_hooks(void);

int display_init(void)
{
    parse_test_hooks();
    vk_enabled = vk_read_setting();
    vk_visible = vk_enabled;
    if (vk_enabled) {
        cheats_set_godmode(0);
        /* Share state with input.c cheat block (config-file enable too). */
#ifdef _WIN32
        _putenv_s("RETRO_VIRTUAL_KEYBOARD", "on");
#else
        setenv("RETRO_VIRTUAL_KEYBOARD", "on", 1);
#endif
        rt_log("vkeyboard: enabled by F2 setting, cheats disabled, "
               "Right Ctrl+K toggles bezel");
    }
    /* F2 starting filter: every F10 mode can be selected before launch
     * (F10 cycles on from there); the GPU path reads the same variable in
     * gpu.c. sharp/nearest/scanlines are GPU presentation modes and fall
     * back to Original on the CPU renderer. */
    const char *start_filter = getenv("RUSTY_FILTER");
    if (start_filter) {
        if (strcmp(start_filter, "original") == 0) filter_mode = FILTER_NONE;
        else if (strcmp(start_filter, "xbrz") == 0) filter_mode = FILTER_XBRZ;
        else if (strcmp(start_filter, "hqx") == 0) filter_mode = FILTER_HQX;
        else if (strcmp(start_filter, "supereagle") == 0) filter_mode = FILTER_SUPEREAGLE;
        else if (strcmp(start_filter, "crt") == 0) filter_mode = FILTER_CRT;
        else if (strcmp(start_filter, "scalefx") == 0) filter_mode = FILTER_SCALEFX;
    }
    /* STRICT 4:3 RULE: RUSTY_ASPECT / saved aspect=16:10 retired, ignored. */
    if (getenv("RUSTY_HEADLESS")) {
        if (!getenv("RUSTY_GPU_CHECK") || !SDL_Init(SDL_INIT_VIDEO)) return 0;
        gpu_output = gpu_init(0);
        return 0;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        rt_log("SDL init failed: %s (headless)", SDL_GetError());
        open_audio(); /* audio does not need the video subsystem */
        return 0;
    }
    open_audio(); /* before window/GPU/renderer: their failures must not silence the game */
    int scale = getenv("RUSTY_SCALE") ? atoi(getenv("RUSTY_SCALE")) : 2;
    if (scale < 1) scale = 1;
    int win_w = getenv("RUSTY_WINDOW_W") ? atoi(getenv("RUSTY_WINDOW_W")) : SRC_W * scale;
    int win_h = getenv("RUSTY_WINDOW_H") ? atoi(getenv("RUSTY_WINDOW_H")) : logical_height() * scale;
    if (!getenv("RUSTY_WINDOW_W") && !getenv("RUSTY_WINDOW_H")) {
        /* STRICT 4:3 RULE: the window itself is 4:3 by default. Fit the
         * scale-derived size into the usable display area (minus title
         * bar) shrinking both axes together; never let the OS clamp one
         * axis and leave a non-4:3 window with in-window bars. */
        SDL_Rect usable = {0, 0, 0, 0};
        SDL_DisplayID disp = SDL_GetPrimaryDisplay();
        if (disp && SDL_GetDisplayUsableBounds(disp, &usable) &&
            usable.w > 0 && usable.h > 0) {
            int max_w = usable.w, max_h = usable.h - 48; /* title bar */
            if (max_h < 240) max_h = usable.h;
            int num = 4, den = 3;
            if (win_w > max_w || win_h > max_h) {
                win_h = max_h;
                win_w = win_h * num / den;
                if (win_w > max_w) { win_w = max_w; win_h = win_w * den / num; }
                rt_log("display: window fitted to usable area %dx%d (scale %d)",
                       win_w, win_h, scale);
            }
        }
    }
    char win_title[512];
    snprintf(win_title, sizeof(win_title), "%s (recompiled)%s", game_title(),
             vk_enabled ? " - VKBD(cheats off)" : "");
    window = SDL_CreateWindow(win_title, win_w, win_h, SDL_WINDOW_RESIZABLE);
    if (!window) {
        rt_log("SDL window: %s (headless)", SDL_GetError());
        return 0;
    }
    /* The GPU path (shader filters, no per-frame CPU filter or texture upload) is the default;
     * RUSTY_RENDERER=cpu forces the CPU path, and any GPU failure falls back to it. */
    const char *choice = getenv("RUSTY_RENDERER");
    if (vk_enabled) rt_log("vkeyboard: CPU renderer (bezel overlay)");
    else if (!choice || strcmp(choice, "cpu") != 0) gpu_output = gpu_init(window);
    if (gpu_output) {
        rt_log("display: GPU renderer (RUSTY_RENDERER=cpu for the CPU path)");
    } else if (!open_cpu_renderer()) {
        return 0;
    }
    rt_log("display: SDL window %dx%d (%s, scale %d)", win_w, win_h,
           "4:3", scale);
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) rt_log("SDL gamepad: %s (no gamepads)", SDL_GetError());
    return 1;
}

static void gamepad_hold(uint8_t code, uint32_t source, int down)
{
    uint32_t before = gamepad_sources[code];
    uint32_t after = down ? before | source : before & ~source;
    gamepad_sources[code] = after;
    if (!before != !after) pc98_host_key(code, after != 0);
}

static int gamepad_button_keys(SDL_GamepadButton button, uint8_t *keys)
{
    switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: keys[0] = PC98_UP; return 1;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: keys[0] = PC98_DOWN; return 1;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: keys[0] = PC98_LEFT; return 1;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: keys[0] = PC98_RIGHT; return 1;
    case SDL_GAMEPAD_BUTTON_SOUTH: keys[0] = PC98_Z; return 1;
    case SDL_GAMEPAD_BUTTON_WEST: keys[0] = PC98_X; return 1;
    case SDL_GAMEPAD_BUTTON_NORTH: keys[0] = PC98_Z; keys[1] = PC98_X; return 2;
    case SDL_GAMEPAD_BUTTON_START: keys[0] = PC98_RETURN; return 1;
    /* Back/Select is the host pause, handled in handle_gamepad_button, not a PC-98 key. */
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: keys[0] = PC98_F1; return 1;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: keys[0] = PC98_F10; return 1;
    default: return 0;
    }
}

/* Run: the game runs on up+left / up+right, so B with a horizontal direction also holds up. */
static void update_run(void)
{
    int horizontal = gamepad_sources[PC98_LEFT] || gamepad_sources[PC98_RIGHT];
    gamepad_hold(PC98_UP, SOURCE_RUN, run_button && horizontal);
}

static void handle_gamepad_button(const SDL_GamepadButtonEvent *event)
{
    if (event->button == SDL_GAMEPAD_BUTTON_BACK) {
        pc98_pause_key(event->down);
        return;
    }
    if (event->button == SDL_GAMEPAD_BUTTON_EAST) run_button = event->down;
    uint8_t keys[2];
    int count = gamepad_button_keys((SDL_GamepadButton)event->button, keys);
    for (int i = 0; i < count; i++) gamepad_hold(keys[i], 1u << event->button, event->down);
    update_run();
}

static void handle_gamepad_axis(const SDL_GamepadAxisEvent *event)
{
    if (event->axis == SDL_GAMEPAD_AXIS_LEFTX) {
        gamepad_hold(PC98_LEFT, SOURCE_STICK, event->value < -STICK_THRESHOLD);
        gamepad_hold(PC98_RIGHT, SOURCE_STICK, event->value > STICK_THRESHOLD);
    } else if (event->axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER ||
               event->axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {
        if (vk_enabled && event->value > 16000)
            vk_cheat_blocked(event->axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER ? "RT" : "LT");
    } else if (event->axis == SDL_GAMEPAD_AXIS_LEFTY) {
        gamepad_hold(PC98_UP, SOURCE_STICK, event->value < -STICK_THRESHOLD);
        gamepad_hold(PC98_DOWN, SOURCE_STICK, event->value > STICK_THRESHOLD);
    }
    update_run();
}

static void handle_gamepad_device(const SDL_GamepadDeviceEvent *event)
{
    if (event->type == SDL_EVENT_GAMEPAD_ADDED) {
        SDL_Gamepad *gamepad = SDL_OpenGamepad(event->which);
        rt_log("gamepad: %s", gamepad ? SDL_GetGamepadName(gamepad) : SDL_GetError());
        if (gamepad) {
            char text[MESSAGE_SIZE];
            snprintf(text, sizeof(text), "Gamepad connected: %s", SDL_GetGamepadName(gamepad));
            display_message(text, 3);
        }
        return;
    }
    SDL_Gamepad *gamepad = SDL_GetGamepadFromID(event->which);
    if (gamepad) SDL_CloseGamepad(gamepad);
    run_button = 0;
    for (int code = 0; code < 128; code++) {
        if (gamepad_sources[code]) gamepad_hold((uint8_t)code, gamepad_sources[code], 0);
    }
    rt_log("gamepad removed");
    display_message("Gamepad removed", 3);
}

/* Test hooks: RUSTY_TEST_KEYS / RUSTY_SCREENSHOT, parsed in display_init. */
#define TEST_HOOKS_MAX 16
static struct { long frame; SDL_Scancode scancode; int done; } test_keys[TEST_HOOKS_MAX];
static int test_key_count;
static struct { long frame; char path[256]; int done; } screenshots[TEST_HOOKS_MAX];
static int screenshot_count;
static struct { long frame; int index; int done; } test_vk[TEST_HOOKS_MAX];
static int test_vk_count;
static long display_frames;

static void parse_test_hooks(void)
{
    static const struct { const char *name; SDL_Scancode scancode; } names[] = {
        {"P", SDL_SCANCODE_P}, {"ESC", SDL_SCANCODE_ESCAPE}, {"F1", SDL_SCANCODE_F1},
        {"F2", SDL_SCANCODE_F2}, {"F3", SDL_SCANCODE_F3}, {"F8", SDL_SCANCODE_F8},
        {"F10", SDL_SCANCODE_F10}, {"F12", SDL_SCANCODE_F12}, {"Z", SDL_SCANCODE_Z},
        {"X", SDL_SCANCODE_X}, {"RETURN", SDL_SCANCODE_RETURN},
    };
    const char *vk_text = getenv("RUSTY_TEST_VK");
    while (vk_text && *vk_text && test_vk_count < TEST_HOOKS_MAX) {
        char *end;
        long frame = strtol(vk_text, &end, 10);
        if (*end != ':') break;
        const char *label = end + 1;
        const char *semi = strchr(label, ';');
        size_t len = semi ? (size_t)(semi - label) : strlen(label);
        for (int i = 0; i < VK_PC98_COUNT; i++) {
            if (strlen(vk_pc98_keys[i].label) == len &&
                strncasecmp(vk_pc98_keys[i].label, label, len) == 0) {
                test_vk[test_vk_count].frame = frame;
                test_vk[test_vk_count].index = i;
                test_vk[test_vk_count].done = 0;
                test_vk_count++;
                break;
            }
        }
        vk_text = semi ? semi + 1 : 0;
    }
    const char *text = getenv("RUSTY_TEST_KEYS");
    while (text && *text && test_key_count < TEST_HOOKS_MAX) {
        char *end;
        long frame = strtol(text, &end, 10);
        if (*end != ':') break;
        text = end + 1;
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            size_t length = strlen(names[i].name);
            if (strncmp(text, names[i].name, length) == 0 &&
                (text[length] == ',' || text[length] == 0)) {
                test_keys[test_key_count].frame = frame;
                test_keys[test_key_count].scancode = names[i].scancode;
                test_keys[test_key_count].done = 0;
                test_key_count++;
                text += length;
                break;
            }
        }
        if (*text == ',') text++;
    }
    text = getenv("RUSTY_SCREENSHOT");
    while (text && *text && screenshot_count < TEST_HOOKS_MAX) {
        char *end;
        long frame = strtol(text, &end, 10);
        if (*end != ':') break;
        text = end + 1;
        const char *comma = strchr(text, ',');
        size_t length = comma ? (size_t)(comma - text) : strlen(text);
        if (length >= sizeof(screenshots[0].path)) length = sizeof(screenshots[0].path) - 1;
        screenshots[screenshot_count].frame = frame;
        memcpy(screenshots[screenshot_count].path, text, length);
        screenshots[screenshot_count].path[length] = 0;
        screenshots[screenshot_count].done = 0;
        screenshot_count++;
        text = comma ? comma + 1 : text + length;
    }
}

static void push_test_keys(void)
{
    for (int i = 0; i < test_key_count; i++) {
        if (test_keys[i].done || display_frames < test_keys[i].frame) continue;
        test_keys[i].done = 1;
        for (int down = 1; down >= 0; down--) {
            SDL_Event event = {0};
            event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            event.key.scancode = test_keys[i].scancode;
            event.key.down = down != 0;
            SDL_PushEvent(&event);
        }
        rt_log("test key at display frame %ld: scancode %d", display_frames, (int)test_keys[i].scancode);
    }
}

/* RUSTY_TEST_VK: real SDL mouse down/up at the bezel button centre. */
static void push_test_vk(void)
{
    for (int i = 0; i < test_vk_count; i++) {
        if (test_vk[i].done || display_frames < test_vk[i].frame) continue;
        test_vk[i].done = 1;
        vk_layout();
        VkRect *r = &vk_rects[test_vk[i].index];
        float cx = r->x + r->w / 2.0f, cy = r->y + r->h / 2.0f;
        for (int down = 1; down >= 0; down--) {
            SDL_Event event = {0};
            event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            event.button.windowID = SDL_GetWindowID(window);
            event.button.button = SDL_BUTTON_LEFT;
            event.button.down = down;
            event.button.x = cx;
            event.button.y = cy;
            SDL_PushEvent(&event);
        }
        rt_log("test vkeyboard at display frame %ld: %s at window %.1f,%.1f",
               display_frames, vk_pc98_keys[test_vk[i].index].label, cx, cy);
    }
}

static int screenshot_due(void)
{
    for (int i = 0; i < screenshot_count; i++) {
        if (!screenshots[i].done && display_frames >= screenshots[i].frame) return 1;
    }
    return 0;
}

/* Write the renderer's current output (window pixels, letterbox included) as a PPM. */
static void take_screenshots(void)
{
    for (int i = 0; i < screenshot_count; i++) {
        if (screenshots[i].done || display_frames < screenshots[i].frame) continue;
        screenshots[i].done = 1;
        int ww = 0, wh = 0;
        SDL_GetWindowSizeInPixels(window, &ww, &wh);
        SDL_Rect full = {0, 0, ww, wh};
        SDL_SetRenderLogicalPresentation(renderer, 0, 0,
                                         SDL_LOGICAL_PRESENTATION_DISABLED);
        SDL_Surface *surface = SDL_RenderReadPixels(renderer, &full);
        if (vk_enabled && vk_visible && !gpu_output) {
            int win_w = 0, win_h = 0;
            SDL_GetWindowSize(window, &win_w, &win_h);
            SDL_SetRenderLogicalPresentation(renderer, win_w, win_h,
                                             SDL_LOGICAL_PRESENTATION_STRETCH);
        } else {
            SDL_SetRenderLogicalPresentation(renderer, SRC_W, logical_height(),
                                             SDL_LOGICAL_PRESENTATION_LETTERBOX);
        }
        SDL_Surface *rgb = surface ? SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGB24) : 0;
        FILE *file = rgb ? fopen(screenshots[i].path, "wb") : 0;
        if (file) {
            fprintf(file, "P6\n%d %d\n255\n", rgb->w, rgb->h);
            for (int y = 0; y < rgb->h; y++) {
                fwrite((const uint8_t *)rgb->pixels + (size_t)y * (size_t)rgb->pitch, 1, (size_t)rgb->w * 3, file);
            }
            fclose(file);
            rt_log("screenshot %s (%dx%d) at display frame %ld", screenshots[i].path, rgb->w, rgb->h, display_frames);
        } else {
            rt_log("screenshot %s failed: %s", screenshots[i].path, SDL_GetError());
        }
        SDL_DestroySurface(rgb);
        SDL_DestroySurface(surface);
    }
}

static void handle_key(const SDL_KeyboardEvent *key)
{
    if (key->down && !key->repeat && key->scancode == SDL_SCANCODE_K &&
        (key->mod & SDL_KMOD_RCTRL)) {
        vk_toggle_visible();
        return;
    }
    /* Alt+Enter: host fullscreen toggle (same as F11, kept);
     * never sent to the guest, and release the Alt the guest
     * already saw so it cannot stick. */
    if (key->down && !key->repeat &&
        (key->scancode == SDL_SCANCODE_RETURN ||
         key->scancode == SDL_SCANCODE_KP_ENTER) &&
        (key->mod & SDL_KMOD_ALT)) {
        int fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
        SDL_SetWindowFullscreen(window, !fs);
        int alt = pc98_code(SDL_SCANCODE_LALT);
        if (alt >= 0) pc98_host_key((uint8_t)alt, 0);
        display_message(fs ? "Windowed" : "Fullscreen", 2);
        rt_log("fullscreen: %s (Alt+Enter)", fs ? "off" : "on");
        return;
    }
    /* ESC belongs to the game (its pause/save menu), P is the host pause. */
    if (key->scancode == SDL_SCANCODE_ESCAPE) {
        if (key->down && !key->repeat) pc98_esc_key(1);
        return;
    }
    if (key->scancode == SDL_SCANCODE_P) {
        if (!key->repeat) pc98_pause_key(key->down);
        return;
    }
    if (key->scancode == SDL_SCANCODE_F3 && !key->down) { pc98_host_key(PC98_F10, 0); return; }
    if (key->down && !key->repeat) {
        switch (key->scancode) {
        case SDL_SCANCODE_F5: state_request(0); return;
        case SDL_SCANCODE_F4: state_request(1); return;
        case SDL_SCANCODE_F10:
            filter_mode = filter_cycle(filter_mode);
            if (gpu_output) gpu_set_filter(filter_mode);
            display_message(filter_name(filter_mode), 2);
            rt_log("filter: %s", filter_name(filter_mode));
            return;
        case SDL_SCANCODE_F6: state_change_slot(-1); return;
        case SDL_SCANCODE_F7: state_change_slot(1); return;
        case SDL_SCANCODE_G: if (!vk_cheat_blocked("G god")) pc98_toggle_godmode(); return;
        case SDL_SCANCODE_CAPSLOCK:
            if (vk_enabled) { pc98_host_key(0x71, 1); pc98_host_key(0x71, 0); rt_log("vkeyboard: CAPS guest key 71"); }
            else pc98_toggle_godmode();
            return;
        case SDL_SCANCODE_F8: if (!vk_cheat_blocked("F8 MP")) pc98_mp_max(); return;
        case SDL_SCANCODE_F12:
            if (vk_enabled) { pc98_host_key(0x53, 1); pc98_host_key(0x53, 0); rt_log("vkeyboard: F12 guest vf.2 53, cheat disabled"); }
            else pc98_stage_clear();
            return;
        case SDL_SCANCODE_F2: pc98_speed_reset(); return; /* F2: game speed back to normal */
        case SDL_SCANCODE_F3: pc98_host_key(PC98_F10, 1); return; /* F3: game speed slower (PC-98 F10) */
        case SDL_SCANCODE_F11: {
            int fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
            SDL_SetWindowFullscreen(window, !fs);
            display_message(fs ? "Windowed" : "Fullscreen", 2);
            rt_log("fullscreen: %s (F11)", fs ? "off" : "on");
            return;
        }
        default: break;
        }
    }
    int code = pc98_code(key->scancode);
    if (code >= 0) pc98_host_key((uint8_t)code, key->down);
}

/* The window title: filter, PAUSE, and on the GPU path the current message (the CPU path draws
 * messages over the frame instead). */
static void update_title(void)
{
    static char shown[512];
    char title[512];
    const char *message = "";
    if (gpu_output && prune_messages() > 0) message = messages[message_count - 1].text;
    /* In CRT mode the title carries the curvature value, so an F2 change
     * is verifiable at a glance (fix14: the GPU shader once ignored it). */
    char filter_label[64];
    if (filter_mode == FILTER_CRT)
        snprintf(filter_label, sizeof(filter_label), "CRT (curve %d%%)", crt_params()->curve);
    else
        snprintf(filter_label, sizeof(filter_label), "%s", filter_name(filter_mode));
    snprintf(title, sizeof(title), "%s (recompiled)%s - %s%s%s%s", game_title(),
             vk_enabled ? " - VKBD(cheats off)" : "", filter_label,
             pause_overlay ? " - PAUSE" : "", message[0] ? " - " : "", message);
    if (strcmp(title, shown) != 0) {
        snprintf(shown, sizeof(shown), "%s", title);
        SDL_SetWindowTitle(window, title);
    }
}

/* Upload the frame to its texture, unless it is unchanged since the last upload in the same mode
 * (menus, the game's pause screen: the filter and the upload are skipped, the present still runs
 * so messages and PAUSE stay live). FILTER_NONE uploads the 640x400 frame itself; a filter writes
 * straight into the locked 1280x800 texture, with no intermediate copy. */
static void upload_frame(const uint8_t *src)
{
    if (texture_mode == filter_mode && memcmp(src, previous_src, sizeof(previous_src)) == 0) return;
    memcpy(previous_src, src, sizeof(previous_src));
    texture_mode = filter_mode;
    if (filter_mode == FILTER_NONE) {
        SDL_UpdateTexture(texture_src, 0, src, SRC_W * 3);
        return;
    }
    void *pixels;
    int pitch;
    if (SDL_LockTexture(texture_filtered, 0, &pixels, &pitch)) {
        apply_filter(filter_mode, src, pixels, pitch);
        SDL_UnlockTexture(texture_filtered);
    } else {
        apply_filter(filter_mode, src, filtered, 2 * SRC_W * 3);
        SDL_UpdateTexture(texture_filtered, 0, filtered, 2 * SRC_W * 3);
    }
}

void display_frame(void)
{
    if (!window) {
        if (gpu_output) gpu_frame();
        return;
    }
    display_frames++;
    push_test_keys();
    push_test_vk();
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT) {
            rt_log("window closed: stop");
            exit(0);
        }
        switch (event.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: handle_key(&event.key); break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: handle_gamepad_button(&event.gbutton); break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: handle_gamepad_axis(&event.gaxis); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (event.button.button == SDL_BUTTON_LEFT)
                vk_mouse_button(event.button.x, event.button.y, event.button.down);
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED: handle_gamepad_device(&event.gdevice); break;
        default: break;
        }
    }
    update_title();
    {
        static int last_w, last_h, last_fs;
        int cw = 0, ch = 0;
        SDL_GetWindowSizeInPixels(window, &cw, &ch);
        int fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
        if (cw > 0 && (cw != last_w || ch != last_h || fs != last_fs)) {
            last_w = cw; last_h = ch; last_fs = fs;
            int num = 4, den = 3;
            int vw = cw, vh = vw * den / num;
            if (vh > ch) { vh = ch; vw = vh * num / den; }
            rt_log("display: %s %dx%d game viewport %d,%d %dx%d (%s) "
                   "side bars %d/%d top/bottom %d/%d",
                   fs ? "fullscreen" : "window", cw, ch,
                   (cw - vw) / 2, (ch - vh) / 2, vw, vh,
                   "4:3",
                   (cw - vw) / 2, cw - vw - (cw - vw) / 2,
                   (ch - vh) / 2, ch - vh - (ch - vh) / 2);
        }
    }
    if (!gpu_output && !renderer) return; /* renderer failed: events polled, sound already open */
    if (gpu_output) {
        if (screenshot_due()) rt_log("screenshot: GPU path not supported, use RUSTY_RENDERER=cpu");
        gpu_frame();
        return;
    }
    /* With RUSTY_FAST the window exists only for the screenshot hook: render those frames only. */
    if (getenv("RUSTY_FAST") && screenshot_count && !screenshot_due() && !pause_overlay) return;
    /* If rendering a frame costs more than the frame period (a slow CPU filter on a weak machine),
     * the audio-queue pacing would turn the overrun into slow motion. Skip presenting instead, one
     * frame per period of accumulated overrun, so the emulation catches up and the game keeps its
     * speed; input above is still polled every frame. Never while paused (PAUSE must show). */
    static double render_debt_ms;
    static long skipped_frames;
    if (!pause_overlay && !screenshot_due() && render_debt_ms > FRAME_PERIOD_MS) {
        render_debt_ms -= FRAME_PERIOD_MS;
        if (++skipped_frames % 600 == 0) rt_log("display: %ld frames not presented (rendering too slow)", skipped_frames);
        return;
    }
    uint64_t render_start = SDL_GetTicksNS();
    upload_frame(video_render());
    SDL_SetRenderDrawColor(renderer, 26, 17, 11, 255); /* coffee side bars (RetroDOS 26,17,11); SDL letterbox bars take this clear colour, vk bezel draws over it */
    SDL_RenderClear(renderer);
    SDL_FRect dst = {0.0f, 0.0f, (float)SRC_W, (float)logical_height()};
    SDL_RenderTexture(renderer, filter_mode == FILTER_NONE ? texture_src : texture_filtered, 0, &dst);
    draw_messages();
    draw_pause();
    vk_tick();
    int vk_drawn = vk_draw();
    take_screenshots();
    SDL_RenderPresent(renderer);
    if (vk_drawn)
        SDL_SetRenderLogicalPresentation(renderer, SRC_W, logical_height(),
                                         SDL_LOGICAL_PRESENTATION_LETTERBOX);
    double render_ms = (double)(SDL_GetTicksNS() - render_start) / 1e6;
    render_debt_ms += render_ms - FRAME_PERIOD_MS;
    if (render_debt_ms < 0) render_debt_ms = 0;
    if (render_debt_ms > 4 * FRAME_PERIOD_MS) render_debt_ms = 4 * FRAME_PERIOD_MS;
    if (pause_overlay) render_debt_ms = 0;
}

#else

double display_audio_queued_seconds(void)
{
    return -1;
}

void display_audio(const int16_t *samples, int frames)
{
    (void)samples;
    (void)frames;
}

int display_init(void)
{
    return 0;
}

void display_fatal(const char *text)
{
    (void)text;
}

void display_after_load(void)
{
}

void display_frame(void)
{
}

#endif
