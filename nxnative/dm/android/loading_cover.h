// The loading cover's timing (loading_cover_android.c draws it): between the launcher's Start (front_android.c game_run, where the start screen closes and the window
// keeps its last frame, frozen) and the game's first presented frame (gfx_vk_present.c present_window: Romance of the Three Kingdoms XIV's modules, add-ons, memory pools
// and pipeline warm-up took about 5 s of it on a Retroid Pocket 6, a frozen launcher the player took for a hang). One state the main thread steps whenever it wakes (its
// timer, or the frame's signal); no Android here: tests/test_loading_cover.py runs it on the computer. Times are ms on CLOCK_MONOTONIC
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>

#define LC_DELAY_MS 150         // shown only once the gap took this long: a game whose first frame comes sooner never flashes it
#define LC_FADE_IN_MS 180
#define LC_FADE_OUT_MS 200
#define LC_HINT_MS 10000        // from Start: the second line ("the first run takes a little longer": the shader parts, the pipeline cache)
#define LC_TIMEOUT_MS 120000    // from Start: hidden without a frame too, so it never sticks over a game that draws through another path
enum { LC_WAIT, LC_SHOWN, LC_FADING, LC_GONE, LC_DONE };   // GONE: not on the screen (removed, or never shown) and the frame not seen yet; DONE: nothing left to do
enum { LC_OFF_NONE, LC_OFF_SWITCH, LC_OFF_FAILED };        // why it is not shown: DM_LOADING_COVER=0, or a Java call failed (the time is still logged)
enum { LC_A_SHOW = 1, LC_A_HIDE = 2, LC_A_REMOVE = 4, LC_A_FRAME = 8, LC_A_END = 16 };   // what lc_step asks of the caller, in this order
typedef struct { int state, off, timeout, frame_seen; int64_t t0, shown_at, hide_at, frame_at; } lc_cover;

static inline void lc_begin(lc_cover *c, int64_t now, int off) { *c = (lc_cover){.state = LC_WAIT, .off = off, .t0 = now}; }
// frame: when the game's first frame was presented (0: not yet). The frame is looked at first, so one that came before the delay ran out is never covered, however late the
// main thread wakes
static inline int lc_step(lc_cover *c, int64_t now, int64_t frame) {
    int a = 0;
    if (frame && !c->frame_seen) { c->frame_seen = 1; c->frame_at = frame; a |= LC_A_FRAME; }
    switch (c->state) {
    case LC_WAIT:
        if (frame) c->state = LC_GONE;
        else if (!c->off && now - c->t0 >= LC_DELAY_MS) { c->state = LC_SHOWN; c->shown_at = now; a |= LC_A_SHOW; }
        break;
    case LC_SHOWN:
        if (frame || now - c->t0 >= LC_TIMEOUT_MS) { c->state = LC_FADING; c->hide_at = now; c->timeout = !frame; a |= LC_A_HIDE; }
        break;
    case LC_FADING:
        if (now - c->hide_at >= LC_FADE_OUT_MS + 50) { c->state = LC_GONE; a |= LC_A_REMOVE; }   // (50 ms past the fade, which runs on the UI thread's own clock)
        break;
    }
    if (c->state == LC_GONE && c->frame_seen) { c->state = LC_DONE; a |= LC_A_END; }
    return a;
}
// the show failed (a Java call): not shown, the frame still waited for and its time logged (a show comes only while the frame is not seen)
static inline void lc_failed(lc_cover *c) { c->off = LC_OFF_FAILED; c->state = LC_GONE; c->shown_at = 0; }
// the next time to wake without the frame (-1: only the frame's signal)
static inline int64_t lc_next(const lc_cover *c) {
    return c->state == LC_WAIT ? (c->off ? -1 : c->t0 + LC_DELAY_MS) : c->state == LC_SHOWN ? c->t0 + LC_TIMEOUT_MS
         : c->state == LC_FADING ? c->hide_at + LC_FADE_OUT_MS + 50 : -1;
}
// The game's icon as the start screen draws it (startscreen.c image: a rounded square, radius 16 of its 72, the edge smoothed by its coverage): the start screen's copy
// (assets/start/icon.bin's RGBA) into Android's ARGB colours (Bitmap.createBitmap(int[], ...), not premultiplied), the corners' alpha cut
static inline void lc_icon_argb(const uint8_t *rgba, int w, int h, uint32_t *out) {
    float r = (w < h ? w : h) * (16.0f / 72), hw = w / 2.0f - r, hh = h / 2.0f - r;
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        float dx = (i + 0.5f > w / 2.0f ? i + 0.5f - w / 2.0f : w / 2.0f - i - 0.5f) - hw, dy = (j + 0.5f > h / 2.0f ? j + 0.5f - h / 2.0f : h / 2.0f - j - 0.5f) - hh;
        float ox = dx > 0 ? dx : 0, oy = dy > 0 ? dy : 0, in = dx > dy ? dx : dy, d = sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
        float cov = 0.5f - d; cov = cov < 0 ? 0 : cov > 1 ? 1 : cov;
        const uint8_t *p = rgba + ((size_t)j * w + i) * 4; uint32_t a = (uint32_t)(p[3] * cov + 0.5f);
        out[(size_t)j * w + i] = a << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
    }
}
