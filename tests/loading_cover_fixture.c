// The loading cover's timing and icon (nxnative/dm/android/loading_cover.h) on the computer: tests/test_loading_cover.py compiles and runs this
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "loading_cover.h"

int main(void) {
    lc_cover c; int a;
    // a first frame before the delay: never shown, however late the main thread wakes (its timer at 1150, run at 1160); the time logged once, then nothing
    lc_begin(&c, 1000, LC_OFF_NONE); assert(c.state == LC_WAIT && lc_next(&c) == 1000 + LC_DELAY_MS);
    assert(lc_step(&c, 1100, 0) == 0 && c.state == LC_WAIT);
    a = lc_step(&c, 1160, 1090); assert(a == (LC_A_FRAME | LC_A_END) && c.state == LC_DONE && !c.shown_at && c.frame_at == 1090);
    assert(lc_next(&c) == -1 && lc_step(&c, 99999, 1090) == 0);
    // a slow game: shown at the delay, hidden at its frame, removed after the fade; a wake mid-fade does nothing
    lc_begin(&c, 0, LC_OFF_NONE);
    assert(lc_step(&c, 149, 0) == 0);
    a = lc_step(&c, 150, 0); assert(a == LC_A_SHOW && c.state == LC_SHOWN && c.shown_at == 150 && lc_next(&c) == LC_TIMEOUT_MS);
    assert(lc_step(&c, 2000, 0) == 0 && c.state == LC_SHOWN);   // (a pause and a resume: the main thread wakes for nothing; the state stands until the frame)
    a = lc_step(&c, 5300, 5234); assert(a == (LC_A_HIDE | LC_A_FRAME) && c.state == LC_FADING && !c.timeout && c.hide_at == 5300 && c.frame_at == 5234);
    assert(lc_next(&c) == 5300 + LC_FADE_OUT_MS + 50);
    assert(lc_step(&c, 5400, 5234) == 0 && c.state == LC_FADING);
    a = lc_step(&c, 5550, 5234); assert(a == (LC_A_REMOVE | LC_A_END) && c.state == LC_DONE && lc_next(&c) == -1);
    // the timeout: hidden without a frame and removed; the frame's time logged when it comes, marked as after the timeout
    lc_begin(&c, 0, LC_OFF_NONE); assert(lc_step(&c, 150, 0) == LC_A_SHOW);
    assert(lc_step(&c, LC_TIMEOUT_MS - 1, 0) == 0);
    a = lc_step(&c, LC_TIMEOUT_MS, 0); assert(a == LC_A_HIDE && c.timeout && c.state == LC_FADING);
    a = lc_step(&c, LC_TIMEOUT_MS + LC_FADE_OUT_MS + 50, 0); assert(a == LC_A_REMOVE && c.state == LC_GONE && lc_next(&c) == -1);
    a = lc_step(&c, 130000, 129000); assert(a == (LC_A_FRAME | LC_A_END) && c.state == LC_DONE && c.timeout && c.frame_at == 129000);
    // the frame during the timeout's fade: logged at once, the removal still after the fade
    lc_begin(&c, 0, LC_OFF_NONE); lc_step(&c, 150, 0); lc_step(&c, LC_TIMEOUT_MS, 0);
    a = lc_step(&c, LC_TIMEOUT_MS + 100, LC_TIMEOUT_MS + 90); assert(a == LC_A_FRAME && c.state == LC_FADING);
    a = lc_step(&c, LC_TIMEOUT_MS + 300, LC_TIMEOUT_MS + 90); assert(a == (LC_A_REMOVE | LC_A_END) && c.state == LC_DONE);
    // DM_LOADING_COVER=0: never shown, no timer; the time still logged
    lc_begin(&c, 0, LC_OFF_SWITCH); assert(lc_next(&c) == -1);
    assert(lc_step(&c, 5000, 0) == 0 && c.state == LC_WAIT);
    a = lc_step(&c, 6000, 5900); assert(a == (LC_A_FRAME | LC_A_END) && c.state == LC_DONE && !c.shown_at);
    // the show failed (a Java call): not shown (its shown_at cleared: the log says so), no timer, the frame's time still logged
    lc_begin(&c, 0, LC_OFF_NONE); assert(lc_step(&c, 151, 0) == LC_A_SHOW);
    lc_failed(&c); assert(c.state == LC_GONE && c.off == LC_OFF_FAILED && !c.shown_at && lc_next(&c) == -1);
    a = lc_step(&c, 3000, 2900); assert(a == (LC_A_FRAME | LC_A_END) && c.state == LC_DONE);

    // the icon: the start screen's rounded square (radius 16 of 72), ARGB, the corners cut, the sides' middles and the middle whole
    enum { N = 72 }; static uint8_t rgba[N * N * 4]; static uint32_t out[N * N];
    for (int i = 0; i < N * N; i++) { rgba[4 * i] = 0x10; rgba[4 * i + 1] = 0x20; rgba[4 * i + 2] = 0x30; rgba[4 * i + 3] = 0xff; }
    lc_icon_argb(rgba, N, N, out);
    assert(out[N / 2 * N + N / 2] == 0xff102030u);
    assert(out[0] >> 24 == 0 && out[N - 1] >> 24 == 0 && out[(N - 1) * N] >> 24 == 0 && out[N * N - 1] >> 24 == 0);
    assert(out[N / 2 * N] >> 24 == 0xff && out[N / 2] >> 24 == 0xff && out[N / 2 * N + N - 1] >> 24 == 0xff && out[(N - 1) * N + N / 2] >> 24 == 0xff);
    for (int j = 0; j < N; j++) for (int i = 0; i < N; i++) {   // the same at each corner (mirrored), and the colour kept wherever the alpha is cut
        assert(out[j * N + i] == out[j * N + (N - 1 - i)] && out[j * N + i] == out[(N - 1 - j) * N + i]);
        assert((out[j * N + i] & 0xffffff) == 0x102030u);
    }
    int edge = 0; for (int i = 0; i < N; i++) { uint32_t al = out[i * N + i] >> 24; if (al > 0 && al < 255) edge = 1; }   // the diagonal crosses a smoothed edge
    assert(edge);
    static uint8_t half[4 * 4]; memset(half, 0x80, sizeof half); uint32_t h4[4]; lc_icon_argb(half, 2, 2, h4);   // (a pixel's own alpha scales, not replaced)
    for (int i = 0; i < 4; i++) assert(h4[i] >> 24 <= 0x80);
    puts("loading cover ok");
    return 0;
}
