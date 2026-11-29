// Android port: the loading cover between the launcher's Start and the game's first frame (loading_cover.h holds when it shows and hides). The start screen closes at
// game_run (datasync_android.c dm_start_screen_close: its EGL lets the window go for Vulkan), and the window then keeps the launcher's last frame, frozen, until the game
// presents: about 5 s for Romance of the Three Kingdoms XIV from an SD card (its modules, add-ons, memory pools, the pipeline warm-up, the game's own start), which players
// took for a hang. Over it, once the gap took LC_DELAY_MS: a dark scrim, the game's icon and name, a spinner and "게임을 불러오는 중", after LC_HINT_MS a second line; it fades
// out at the first frame the present thread hands to the display (or at LC_TIMEOUT_MS).
// What it is: Android views in a panel window of the activity's own (TYPE_APPLICATION_PANEL over the activity's window token), built through JNI with framework classes
// only, on the main thread: the ordinary APK's activity is android.app.NativeActivity itself (GameActivity and ExternalActivity only come with --native-keyboard and
// --external-display), so no Java of ours runs, and porter apk-update brings it to a released APK with the host library alone. NativeActivity takes its window's surface
// (Window.takeSurface: the game's Vulkan swapchain is made on it), so nothing in its view tree is ever drawn: the cover is a window of its own above it, which leaves that
// surface alone (not resized or made again: the host's swapchain stays as it is). It takes no input (FLAG_NOT_TOUCHABLE: the touches go to the window under it, the game's
// input queue; FLAG_NOT_FOCUSABLE: the keys and the gamepad stay with the activity's window, which keeps the focus, so onWindowFocusChanged does not fire and the input
// method's target does not move: GameKeyboard's dialog is a window of its own above it). A window that cannot take the focus does not decide the system bars either; it
// asks for them hidden anyway, as front_android.c immersive does, and lays itself out over the whole screen (the cutout and the bars' places too), the content centred,
// landscape or portrait. It is a child of the activity's window: hidden with it at a pause and back with it at the resume, its state unchanged (still shown until the frame).
// The colours and the typeface are the start screen's (startscreen.c's BG, INK, DIM, DIM2, ACC; assets/font/start-*.ttf, Noto Sans KR), the icon its copy
// (assets/start/icon.bin), its language the launcher's (Korean when the APK's font has Hangul). DM_LOADING_COVER=0: no cover (the frozen frame, as before); its log line
// still gives the time from Start to the game's first frame. Logged once a run: shown, hidden and why, and that time ("Start → game N ms"), the start's figure per game
#include "dm.h"
#include "loading_cover.h"
#include "pixel_font.h"
#include <android/asset_manager.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <errno.h>
#include <jni.h>
#include <stdarg.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define LC_SCRIM 0xD20F1115u   // startscreen.c BG, 82 %: the launcher's last frame shows faintly through
#define LC_INK 0xE8EAEDu       // startscreen.c INK (the game's name)
#define LC_DIM 0x9AA1ACu       // startscreen.c DIM ("게임을 불러오는 중")
#define LC_DIM2 0x8A919Cu      // startscreen.c DIM2 (the second line)
#define LC_ACC 0x5B9BFFu       // startscreen.c ACC (the spinner)

const uint8_t *dm_overlay_font(void);   // overlay_theme.c
static struct {
    lc_cover s;
    ANativeActivity *act; ALooper *lp;
    int tfd, efd_read;   // the timer (the main thread's); the eventfd's one write was read (only then is it closed: the present thread writes it after the frame's time)
    jobject wm, root;    // global references while the cover is on the screen
} C = {.tfd = -1};
static _Atomic int g_efd = -1;          // the frame's signal to the main thread's looper (dm_cover_frame)
static _Atomic int64_t g_frame_ms;      // when the game's first frame was presented (CLOCK_MONOTONIC ms), 0 before
static const char *g_bad;               // the first Java call that failed: the steps after it are not made, and the log names it

static int64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static int korean(void) { const pf_index *g = pf_find(dm_overlay_font(), 0xAC00); return g && (g->cp_adv >> 8) == 0xAC00; }   // (datasync_android.c's: the launcher's language)
static const char *L(const char *ko, const char *en) { return korean() ? ko : en; }

// ---- JNI: each call names the class that declares the method or field (tests/test_loading_cover.py checks them against an SDK's android.jar); after a failure nothing more is called ----
static int jx(JNIEnv *E) { if (!(*E)->ExceptionCheck(E)) return 0; (*E)->ExceptionClear(E); return 1; }
static int fail(const char *what) { if (!g_bad) g_bad = what; return 0; }
static jmethodID jm(JNIEnv *E, jclass *c, const char *cls, const char *name, const char *sig, int stat) {
    if (g_bad) return NULL;
    *c = (*E)->FindClass(E, cls); if (jx(E) || !*c) { *c = NULL; fail(cls); return NULL; }
    jmethodID m = stat ? (*E)->GetStaticMethodID(E, *c, name, sig) : (*E)->GetMethodID(E, *c, name, sig);
    if (jx(E) || !m) { fail(name); return NULL; }
    return m;
}
// (each FindClass's reference is let go after its call: a cover is some 150 calls, and the local frame stays small)
static jobject jobj(JNIEnv *E, jobject o, const char *cls, const char *name, const char *sig, ...) {   // o.name(...), an object (NULL: failed, or the call gave none)
    jclass c = NULL; jmethodID m = o ? jm(E, &c, cls, name, sig, 0) : NULL; if (!o) fail(name);
    jobject r = NULL;
    if (m) { va_list ap; va_start(ap, sig); r = (*E)->CallObjectMethodV(E, o, m, ap); va_end(ap); if (jx(E) || !r) { fail(name); r = NULL; } }
    if (c) (*E)->DeleteLocalRef(E, c);
    return r;
}
static void jvoid(JNIEnv *E, jobject o, const char *cls, const char *name, const char *sig, ...) {
    jclass c = NULL; jmethodID m = o ? jm(E, &c, cls, name, sig, 0) : NULL; if (!o) fail(name);
    if (m) { va_list ap; va_start(ap, sig); (*E)->CallVoidMethodV(E, o, m, ap); va_end(ap); if (jx(E)) fail(name); }
    if (c) (*E)->DeleteLocalRef(E, c);
}
static jobject jstatic(JNIEnv *E, const char *cls, const char *name, const char *sig, ...) {
    jclass c = NULL; jmethodID m = jm(E, &c, cls, name, sig, 1); jobject r = NULL;
    if (m) { va_list ap; va_start(ap, sig); r = (*E)->CallStaticObjectMethodV(E, c, m, ap); va_end(ap); if (jx(E) || !r) { fail(name); r = NULL; } }
    if (c) (*E)->DeleteLocalRef(E, c);
    return r;
}
static jobject jnew(JNIEnv *E, const char *cls, const char *sig, ...) {
    jclass c = NULL; jmethodID m = jm(E, &c, cls, "<init>", sig, 0); jobject r = NULL;
    if (m) { va_list ap; va_start(ap, sig); r = (*E)->NewObjectV(E, c, m, ap); va_end(ap); if (jx(E) || !r) { fail(cls); r = NULL; } }
    if (c) (*E)->DeleteLocalRef(E, c);
    return r;
}
static jfieldID jf(JNIEnv *E, jclass *c, const char *cls, const char *name, const char *sig, int stat) {
    if (g_bad) return NULL;
    *c = (*E)->FindClass(E, cls); if (jx(E) || !*c) { *c = NULL; fail(cls); return NULL; }
    jfieldID f = stat ? (*E)->GetStaticFieldID(E, *c, name, sig) : (*E)->GetFieldID(E, *c, name, sig);
    if (jx(E) || !f) { fail(name); return NULL; }
    return f;
}
static jobject jsfield(JNIEnv *E, const char *cls, const char *name, const char *sig) {
    jclass c = NULL; jfieldID f = jf(E, &c, cls, name, sig, 1); jobject r = f ? (*E)->GetStaticObjectField(E, c, f) : NULL;
    if (f && (jx(E) || !r)) { fail(name); r = NULL; }
    if (c) (*E)->DeleteLocalRef(E, c);
    return r;
}
// an instance field (sig: "F", "I" or an object's); get: its value into *out, else v (or o) is stored
static void jfield(JNIEnv *E, jobject o, const char *cls, const char *name, const char *sig, void *out, jint v, jobject ov) {
    jclass c = NULL; jfieldID f = o ? jf(E, &c, cls, name, sig, 0) : NULL; if (!o) fail(name);
    if (f) {
        if (out && sig[0] == 'F') *(float *)out = (*E)->GetFloatField(E, o, f);
        else if (out) *(jint *)out = (*E)->GetIntField(E, o, f);
        else if (sig[0] == 'I') (*E)->SetIntField(E, o, f, v);
        else (*E)->SetObjectField(E, o, f, ov);
        if (jx(E)) fail(name);
    }
    if (c) (*E)->DeleteLocalRef(E, c);
}
static jstring jtext(JNIEnv *E, const char *s) { if (g_bad) return NULL; jstring r = (*E)->NewStringUTF(E, s); if (jx(E) || !r) fail("NewStringUTF"); return r; }   // (ours: Hangul and ASCII, the same in modified UTF-8)

// ---- the views ----
static jobject font(JNIEnv *E, jobject assets, const char *name) {   // the start screen's typeface; NULL without it (an APK ported before its fonts): the system's
    if (g_bad) return NULL;
    jobject tf = jstatic(E, "android/graphics/Typeface", "createFromAsset", "(Landroid/content/res/AssetManager;Ljava/lang/String;)Landroid/graphics/Typeface;", assets, jtext(E, name));
    if (!tf) { LOG("loading cover: no %s in the APK (%s): the system's typeface", name, g_bad ? g_bad : "?"); g_bad = NULL; }
    return tf;
}
static jobject icon_bitmap(JNIEnv *E) {   // assets/start/icon.bin ("NXIC", u16 w, h, RGBA) in the start screen's rounded square; NULL without it (then no icon, as the start screen)
    AAsset *as = C.act->assetManager ? AAssetManager_open(C.act->assetManager, "start/icon.bin", AASSET_MODE_BUFFER) : NULL; if (!as || g_bad) { if (as) AAsset_close(as); return NULL; }
    const uint8_t *b = AAsset_getBuffer(as); size_t n = (size_t)AAsset_getLength(as); jobject bm = NULL;
    int w = b && n >= 8 && !memcmp(b, "NXIC", 4) ? b[4] | b[5] << 8 : 0, h = w ? b[6] | b[7] << 8 : 0;
    uint32_t *px = w > 0 && h > 0 && w <= 1024 && h <= 1024 && (size_t)w * h * 4 + 8 <= n ? malloc((size_t)w * h * 4) : NULL;
    if (px) {
        lc_icon_argb(b + 8, w, h, px);
        jintArray a = (*E)->NewIntArray(E, w * h);
        if (jx(E) || !a) fail("NewIntArray");
        else {
            (*E)->SetIntArrayRegion(E, a, 0, w * h, (const jint *)px);
            jobject cfg = jsfield(E, "android/graphics/Bitmap$Config", "ARGB_8888", "Landroid/graphics/Bitmap$Config;");
            bm = jstatic(E, "android/graphics/Bitmap", "createBitmap", "([IIILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;", a, w, h, cfg);
        }
        free(px);
    }
    AAsset_close(as);
    if (!bm && g_bad) { LOG("loading cover: the icon could not be made (%s): shown without it", g_bad); g_bad = NULL; }
    return bm;
}
static jobject text(JNIEnv *E, jobject ctx, jobject s, uint32_t rgb, float dp_size, jobject tf, int style, int lines, int max_w) {   // style: Typeface.BOLD (1) to embolden tf
    jobject t = jnew(E, "android/widget/TextView", "(Landroid/content/Context;)V", ctx);
    jvoid(E, t, "android/widget/TextView", "setText", "(Ljava/lang/CharSequence;)V", s);
    jvoid(E, t, "android/widget/TextView", "setTextColor", "(I)V", (jint)(0xFF000000u | rgb));
    jvoid(E, t, "android/widget/TextView", "setTextSize", "(IF)V", 1, (double)dp_size);   // COMPLEX_UNIT_DIP: as the start screen, the player's font scale aside
    jvoid(E, t, "android/widget/TextView", "setTypeface", "(Landroid/graphics/Typeface;I)V", tf, style);
    jvoid(E, t, "android/widget/TextView", "setGravity", "(I)V", 17);   // Gravity.CENTER
    jvoid(E, t, "android/widget/TextView", "setMaxLines", "(I)V", lines);
    jvoid(E, t, "android/widget/TextView", "setEllipsize", "(Landroid/text/TextUtils$TruncateAt;)V",
          jsfield(E, "android/text/TextUtils$TruncateAt", "END", "Landroid/text/TextUtils$TruncateAt;"));
    jvoid(E, t, "android/widget/TextView", "setMaxWidth", "(I)V", max_w);
    return t;
}
static void put(JNIEnv *E, jobject col, jobject v, int w, int h, int top) {   // a child of the column, top px below the one before
    jobject lp = jnew(E, "android/widget/LinearLayout$LayoutParams", "(II)V", w, h);
    jvoid(E, lp, "android/view/ViewGroup$MarginLayoutParams", "setMargins", "(IIII)V", 0, top, 0, 0);
    jvoid(E, col, "android/view/ViewGroup", "addView", "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V", v, lp);
}
static void fade(JNIEnv *E, jobject v, float to, int ms, int delay) {   // View.animate(): the UI thread runs it; nothing to call back (the removal has its own time)
    jobject an = jobj(E, v, "android/view/View", "animate", "()Landroid/view/ViewPropertyAnimator;");
    an = jobj(E, an, "android/view/ViewPropertyAnimator", "alpha", "(F)Landroid/view/ViewPropertyAnimator;", (double)to);
    an = jobj(E, an, "android/view/ViewPropertyAnimator", "setDuration", "(J)Landroid/view/ViewPropertyAnimator;", (jlong)ms);
    if (delay > 0) jobj(E, an, "android/view/ViewPropertyAnimator", "setStartDelay", "(J)Landroid/view/ViewPropertyAnimator;", (jlong)delay);
}
// The cover's window over the activity's (the main thread); 0 when a Java call failed (g_bad names it; nothing is left on the screen)
static int show(JNIEnv *E) {
    g_bad = NULL;
    if ((*E)->PushLocalFrame(E, 128)) { jx(E); g_bad = "PushLocalFrame"; return 0; }
    jobject a = C.act->clazz; int sdk = C.act->sdkVersion;
    jobject dm = jobj(E, jobj(E, a, "android/content/Context", "getResources", "()Landroid/content/res/Resources;"), "android/content/res/Resources", "getDisplayMetrics", "()Landroid/util/DisplayMetrics;");
    float dp = 0; jint sw = 0; jfield(E, dm, "android/util/DisplayMetrics", "density", "F", &dp, 0, NULL); jfield(E, dm, "android/util/DisplayMetrics", "widthPixels", "I", &sw, 0, NULL);
    if (!g_bad && !(dp > 0)) dp = 1;
#define DP(x) ((jint)lroundf((x) * dp))
    jobject assets = jobj(E, a, "android/content/Context", "getAssets", "()Landroid/content/res/AssetManager;");
    jobject regular = font(E, assets, "font/start-regular.ttf"), bold = font(E, assets, "font/start-bold.ttf");
    jobject pm = jobj(E, a, "android/content/Context", "getPackageManager", "()Landroid/content/pm/PackageManager;");
    jobject ai = jobj(E, a, "android/content/Context", "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
    jobject label = jobj(E, ai, "android/content/pm/PackageItemInfo", "loadLabel", "(Landroid/content/pm/PackageManager;)Ljava/lang/CharSequence;", pm);
    // the root: the scrim over the whole window, the column centred in it
    jobject root = jnew(E, "android/widget/FrameLayout", "(Landroid/content/Context;)V", a);
    jvoid(E, root, "android/view/View", "setBackgroundColor", "(I)V", (jint)LC_SCRIM);
    jvoid(E, root, "android/view/View", "setAlpha", "(F)V", 0.0);
    { const char *im = getenv("DM_IMMERSIVE"); if (!(im && *im == '0'))   // the bars as immersive asks them (IMMERSIVE_STICKY FULLSCREEN HIDE_NAVIGATION LAYOUT_*), never shown for it
        jvoid(E, root, "android/view/View", "setSystemUiVisibility", "(I)V", 0x1000 | 0x4 | 0x2 | 0x100 | 0x400 | 0x200); }
    jobject col = jnew(E, "android/widget/LinearLayout", "(Landroid/content/Context;)V", a);
    jvoid(E, col, "android/widget/LinearLayout", "setOrientation", "(I)V", 1);   // VERTICAL
    jvoid(E, col, "android/widget/LinearLayout", "setGravity", "(I)V", 1);       // CENTER_HORIZONTAL
    jvoid(E, root, "android/view/ViewGroup", "addView", "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V", col,
          jnew(E, "android/widget/FrameLayout$LayoutParams", "(III)V", -2, -2, 17));   // WRAP_CONTENT, Gravity.CENTER
    int max_w = sw > 0 ? sw * 4 / 5 : DP(480), gap = 0;
    jobject bm = icon_bitmap(E);
    if (bm) { jobject iv = jnew(E, "android/widget/ImageView", "(Landroid/content/Context;)V", a);
              jvoid(E, iv, "android/widget/ImageView", "setImageBitmap", "(Landroid/graphics/Bitmap;)V", bm); put(E, col, iv, DP(72), DP(72), 0); gap = DP(18); }
    if (label) { put(E, col, text(E, a, label, LC_INK, 20, bold ? bold : regular, bold ? 0 : 1, 2, max_w), -2, -2, gap); gap = DP(24); }   // bold, two lines at most: the start screen's name (Typeface.BOLD: no bold face)
    jobject pb = jnew(E, "android/widget/ProgressBar", "(Landroid/content/Context;)V", a);   // the theme's indeterminate circle, in the accent
    jvoid(E, pb, "android/widget/ProgressBar", "setIndeterminate", "(Z)V", JNI_TRUE);
    jvoid(E, pb, "android/widget/ProgressBar", "setIndeterminateTintList", "(Landroid/content/res/ColorStateList;)V",
          jstatic(E, "android/content/res/ColorStateList", "valueOf", "(I)Landroid/content/res/ColorStateList;", (jint)(0xFF000000u | LC_ACC)));
    put(E, col, pb, DP(32), DP(32), gap);
    put(E, col, text(E, a, jtext(E, L("게임을 불러오는 중", "Loading the game")), LC_DIM, 15, regular, 0, 1, max_w), -2, -2, DP(14));
    jobject hint = text(E, a, jtext(E, L("처음 실행은 조금 더 걸려요", "The first start takes a little longer")), LC_DIM2, 13, regular, 0, 2, max_w);
    jvoid(E, hint, "android/view/View", "setAlpha", "(F)V", 0.0);   // its place kept from the start: nothing moves when it shows
    put(E, col, hint, -2, -2, DP(6));
    // the window: a panel on the activity's window token, over the whole screen, taking no input and no focus
    jobject lp = jnew(E, "android/view/WindowManager$LayoutParams", "(IIIII)V", -1, -1, 1000,   // MATCH_PARENT, TYPE_APPLICATION_PANEL
                      0x8 | 0x10 | 0x100 | 0x200 | 0x400 | 0x01000000, -3);   // NOT_FOCUSABLE NOT_TOUCHABLE LAYOUT_IN_SCREEN LAYOUT_NO_LIMITS FULLSCREEN HARDWARE_ACCELERATED; TRANSLUCENT
    jobject decor = jobj(E, jobj(E, a, "android/app/Activity", "getWindow", "()Landroid/view/Window;"), "android/view/Window", "getDecorView", "()Landroid/view/View;");
    jfield(E, lp, "android/view/WindowManager$LayoutParams", "token", "Landroid/os/IBinder;", NULL, 0, jobj(E, decor, "android/view/View", "getWindowToken", "()Landroid/os/IBinder;"));
    jfield(E, lp, "android/view/WindowManager$LayoutParams", "windowAnimations", "I", NULL, 0, NULL);   // (the fades are its own)
    jfield(E, lp, "android/view/WindowManager$LayoutParams", "layoutInDisplayCutoutMode", "I", NULL, sdk >= 30 ? 3 : 1, NULL);   // ALWAYS (Android 11 on), else SHORT_EDGES
    jvoid(E, lp, "android/view/WindowManager$LayoutParams", "setTitle", "(Ljava/lang/CharSequence;)V", jtext(E, "nx2a loading cover"));   // (its name in dumpsys window)
    if (sdk >= 30) jvoid(E, lp, "android/view/WindowManager$LayoutParams", "setFitInsetsTypes", "(I)V", 0);   // over the bars' places too (the bars are hidden)
    jobject wm = jobj(E, a, "android/app/Activity", "getWindowManager", "()Landroid/view/WindowManager;");
    jvoid(E, wm, "android/view/ViewManager", "addView", "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V", root, lp);
    int ok = !g_bad;
    if (ok) {
        C.root = (*E)->NewGlobalRef(E, root); C.wm = (*E)->NewGlobalRef(E, wm);
        fade(E, root, 1, LC_FADE_IN_MS, 0);
        int64_t at = C.s.shown_at - C.s.t0; fade(E, hint, 1, 300, at < LC_HINT_MS ? (int)(LC_HINT_MS - at) : 1);
        if (g_bad) { LOG("loading cover: its fade-in could not start (%s): shown at once", g_bad); g_bad = NULL; jvoid(E, root, "android/view/View", "setAlpha", "(F)V", 1.0); g_bad = NULL; }   // (the helpers call nothing while g_bad is set)
    }
#undef DP
    jx(E); (*E)->PopLocalFrame(E, NULL);
    return ok;
}
static void cover_remove(JNIEnv *E) {
    if (!C.root) return;
    if (E) { g_bad = NULL; if (!(*E)->PushLocalFrame(E, 16)) { jvoid(E, C.wm, "android/view/ViewManager", "removeView", "(Landroid/view/View;)V", C.root); (*E)->PopLocalFrame(E, NULL); } else jx(E);
             if (g_bad) LOG("[RED] loading cover: its window could not be removed (%s)", g_bad);
             (*E)->DeleteGlobalRef(E, C.root); (*E)->DeleteGlobalRef(E, C.wm); }
    C.root = C.wm = NULL;
}

// ---- the main thread's wakes: the timer and the frame's signal ----
static void arm(int64_t at) {   // the timer at `at` (CLOCK_MONOTONIC ms; a time already past fires at once), or off (-1)
    if (C.tfd < 0) return;
    struct itimerspec t = {{0, 0}, {0, 0}};
    if (at >= 0) { if (at < 1) at = 1; t.it_value.tv_sec = (time_t)(at / 1000); t.it_value.tv_nsec = (long)(at % 1000) * 1000000; }
    if (timerfd_settime(C.tfd, TFD_TIMER_ABSTIME, &t, NULL)) LOG("[RED] loading cover: its timer could not be set (errno %d)", errno);
}
static void frame_line(void) {
    const lc_cover *c = &C.s; long long ms = (long long)(c->frame_at - c->t0);
    if (c->timeout) LOG("loading cover: the game's first frame came after the cover's timeout: Start → game %lld ms", ms);
    else if (c->shown_at) LOG("loading cover: hidden at the game's first frame: Start → game %lld ms (shown %lld ms after Start)", ms, (long long)(c->shown_at - c->t0));
    else if (c->off == LC_OFF_SWITCH) LOG("loading cover: off (DM_LOADING_COVER=0): Start → game %lld ms", ms);
    else if (c->off == LC_OFF_FAILED) LOG("loading cover: not shown (it failed): Start → game %lld ms", ms);
    else LOG("loading cover: not needed: Start → game %lld ms (under %d ms)", ms, LC_DELAY_MS);
}
static int cover_wake(int fd, int events, void *data) {
    (void)events; (void)data; uint64_t v;
    if (fd != C.tfd && fd != atomic_load(&g_efd)) return 1;   // (a wake of a fd closed earlier in the same poll: its number may be another's now)
    if (read(fd, &v, sizeof v) == (ssize_t)sizeof v && fd == atomic_load(&g_efd)) C.efd_read = 1;
    if (C.s.state != LC_DONE) {
        JNIEnv *E = NULL; if ((*C.act->vm)->GetEnv(C.act->vm, (void **)&E, JNI_VERSION_1_6) != JNI_OK) E = NULL;   // (the main thread's own: the looper runs there)
        int a = lc_step(&C.s, now_ms(), atomic_load(&g_frame_ms));
        if (a & LC_A_SHOW) {
            int64_t t = now_ms();
            if (E && show(E)) LOG("loading cover: shown %lld ms after Start (the game has no frame yet; made in %lld ms on the main thread)", (long long)(C.s.shown_at - C.s.t0), (long long)(now_ms() - t));
            else { lc_failed(&C.s); LOG("[RED] loading cover: cannot be shown (%s): the launcher's last frame stays until the game's first", E ? g_bad : "no JNI on the main thread"); }
        }
        if (a & LC_A_HIDE) {
            if (E) { g_bad = NULL; if (!(*E)->PushLocalFrame(E, 16)) { fade(E, C.root, 0, LC_FADE_OUT_MS, 0); (*E)->PopLocalFrame(E, NULL); } else jx(E); }
            if (C.s.timeout) LOG("loading cover: hidden at its timeout: no frame of the game %d s after Start", LC_TIMEOUT_MS / 1000);
        }
        if (a & LC_A_FRAME) frame_line();
        if (a & LC_A_REMOVE) cover_remove(E);
        arm(lc_next(&C.s));
    }
    if (C.s.state == LC_DONE) {   // the timer goes; the eventfd once its one write is read
        if (C.tfd >= 0) { ALooper_removeFd(C.lp, C.tfd); close(C.tfd); C.tfd = -1; }
        int efd = atomic_load(&g_efd);
        if (efd >= 0 && C.efd_read) { atomic_store(&g_efd, -1); ALooper_removeFd(C.lp, efd); close(efd); }
    }
    return 1;   // (a removed fd is not called again: the looper checks its registration's sequence)
}

// front_android.c game_run (fork_hooks_android.inc fork_game_run), on the main thread, at the Start: the time from here; nothing is drawn before LC_DELAY_MS
void dm_cover_begin(ANativeActivity *act) {
    static int once; if (once++) return;
    const char *e = getenv("DM_LOADING_COVER"); int off = e && *e && !atoi(e) ? LC_OFF_SWITCH : LC_OFF_NONE;
    lc_begin(&C.s, now_ms(), off); C.act = act; C.lp = ALooper_forThread();
    int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC); C.tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    int ok = C.lp && efd >= 0 && C.tfd >= 0 && ALooper_addFd(C.lp, efd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, cover_wake, NULL) == 1;
    if (ok && ALooper_addFd(C.lp, C.tfd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, cover_wake, NULL) != 1) { ALooper_removeFd(C.lp, efd); ok = 0; }
    if (!ok) {
        LOG("[RED] loading cover: no looper, timer or eventfd on the main thread (errno %d): no cover, the launcher's last frame stays until the game's first", errno);
        if (efd >= 0) close(efd);
        if (C.tfd >= 0) close(C.tfd);
        C.tfd = -1; C.s.state = LC_DONE; return;
    }
    atomic_store(&g_efd, efd);   // (before the host thread starts: game_run starts it after this)
    arm(lc_next(&C.s));
    if (off) LOG("loading cover: off (DM_LOADING_COVER=0): the launcher's last frame stays until the game's first, as before");
}
// The present thread, at the game's first frame on the display (fork_draw_android.inc fork_presented): its time and one write; no JNI, nothing per frame
void dm_cover_frame(void) {
    int64_t z = 0; if (!atomic_compare_exchange_strong(&g_frame_ms, &z, now_ms())) return;
    int fd = atomic_load(&g_efd); uint64_t one = 1;
    if (fd >= 0) { ssize_t w = write(fd, &one, sizeof one); (void)w; }
}
