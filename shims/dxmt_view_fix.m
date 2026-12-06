/*
 * libdxmt_view_fix.dylib
 *
 * Lightweight macOS ObjC/Metal runtime fix & frame pacer for Wine + DXMT:
 *
 * 1. Black-screen fix (Wine 11.x winemac.drv + DXMT):
 *    Wine's macdrv_CreateClientSurface creates a nested WineContentView
 *    (client_view) that gets hidden (isHidden=YES), which hides the child
 *    WineMetalView / CAMetalLayer used by DXMT and produces a black screen
 *    even though Metal frames are rendering.
 *    - Keeps any WineContentView hosting a WineMetalView visible and sized
 *      to its superview bounds.
 *    - Blocks subsequent setHidden:YES calls on views hosting a WineMetalView.
 *
 * 2. Display-rate Metal frame pacing (eliminates 1,500+ FPS uncapped burn):
 *    Games that call IDXGISwapChain::Present(0, ...) leave CAMetalLayer with
 *    displaySyncEnabled=NO and recycle drawables at 1,500-3,000 FPS, burning
 *    CPU, GPU, battery, and wineserver IPC.
 *    - Auto-detects the main display's native refresh rate (e.g. 120 Hz on
 *      ProMotion, 60 Hz on standard panels), or honors DXMT_MAX_FPS=<N>
 *      (set DXMT_MAX_FPS=0 to disable pacing).
 *    - Sleeps cleanly with mach_wait_until() (zero busy-wait) and keeps
 *      CAMetalLayer.displaySyncEnabled=YES while pacing is active.
 *
 * 3. Zero overhead in Wine helper daemons:
 *    - Skips hooking in wineserver and avoids linking AppKit directly.
 */

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#import <mach-o/dyld.h>
#import <mach/mach_time.h>
#import <objc/runtime.h>
#import <stdatomic.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>

static int g_view_hooked = 0;
static int g_metal_hooked = 0;
static int g_log = 0;
static Class g_metal_view_cls = Nil;

static id (*orig_newMetalView)(id, SEL, id) = NULL;
static void (*orig_setHidden)(id, SEL, BOOL) = NULL;

static id (*orig_nextDrawable)(id, SEL) = NULL;
static void (*orig_setDisplaySync)(id, SEL, BOOL) = NULL;

static mach_timebase_info_data_t g_tb;
static uint64_t g_start_ns = 0;
static uint64_t g_frame_interval_ticks = 0;
static uint64_t g_next_frame_ticks = 0;
static atomic_int g_frames = 0;
static uint64_t g_last_log_ns = 0;
static int g_first_frame = 0;

static inline uint64_t now_ns(void)
{
    return mach_absolute_time() * g_tb.numer / g_tb.denom;
}

static double detect_target_fps(void)
{
    const char *env = getenv("DXMT_MAX_FPS");
    if (env && env[0] != '\0') {
        double v = atof(env);
        return v > 0.0 ? v : 0.0; /* 0 disables pacing */
    }
    double hz = 0.0;
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(CGMainDisplayID());
    if (mode) {
        hz = CGDisplayModeGetRefreshRate(mode);
        CGDisplayModeRelease(mode);
    }
    if (hz < 30.0 || hz > 480.0) hz = 60.0;
    return hz;
}

/* ---------- 1. WineContentView visibility fix ---------- */

/* Minimal protocol so the compiler emits the right ABI (objc_msgSend_stret on x86_64) without linking AppKit */
@protocol WineViewShim
- (NSArray *)subviews;
- (id)superview;
- (void)setAutoresizesSubviews:(BOOL)flag;
- (void)setAutoresizingMask:(NSUInteger)mask;
- (CGRect)bounds;
- (CGRect)frame;
- (void)setFrame:(CGRect)frame;
- (void)setHidden:(BOOL)flag;
@end

static BOOL view_hosts_metal(id v)
{
    if (!g_metal_view_cls) g_metal_view_cls = objc_getClass("WineMetalView");
    if (!g_metal_view_cls) return NO;
    NSArray *subs = [(id<WineViewShim>)v subviews];
    for (id sub in subs) {
        if ([sub isKindOfClass:g_metal_view_cls]) return YES;
    }
    return NO;
}

static id hooked_newMetalView(id self, SEL _cmd, id device)
{
    id mv = orig_newMetalView(self, _cmd, device);
    if (mv) {
        id<WineViewShim> v = (id<WineViewShim>)self;
        id<WineViewShim> sv = (id<WineViewShim>)[v superview];
        if (sv) {
            [sv setAutoresizesSubviews:YES];
            /* NSViewWidthSizable (2) | NSViewHeightSizable (16) = 18 */
            [v setAutoresizingMask:(NSUInteger)18];
            CGRect sb = [sv bounds];
            CGRect vf = [v frame];
            if (!CGRectEqualToRect(vf, sb) && sb.size.width > 0 && sb.size.height > 0) {
                [v setFrame:sb];
            }
        }
        orig_setHidden(self, @selector(setHidden:), NO);
        [(id<WineViewShim>)mv setHidden:NO];
        if (g_log) {
            fprintf(stderr, "dxmt-view-fix: newMetalView host=%p mv=%p\n", self, mv);
        }
    }
    return mv;
}

static void hooked_setHidden(id self, SEL _cmd, BOOL hidden)
{
    if (hidden && view_hosts_metal(self)) {
        if (g_log) {
            fprintf(stderr, "dxmt-view-fix: blocked setHidden:YES on Metal host view %p\n", self);
        }
        orig_setHidden(self, @selector(setHidden:), NO);
        return;
    }
    orig_setHidden(self, _cmd, hidden);
}

/* ---------- 2. CAMetalLayer frame pacing ---------- */

static void hooked_setDisplaySync(id self, SEL _cmd, BOOL enabled)
{
    orig_setDisplaySync(self, _cmd, g_frame_interval_ticks > 0 ? YES : enabled);
}

static id hooked_nextDrawable(id self, SEL _cmd)
{
    if (!g_first_frame) {
        g_first_frame = 1;
        if (g_log) {
            fprintf(stderr, "dxmt-view-fix: first_frame=%.2fs\n", (now_ns() - g_start_ns) / 1e9);
            fflush(stderr);
        }
    }

    if (g_frame_interval_ticks > 0) {
        CAMetalLayer *layer = (CAMetalLayer *)self;
        if (!layer.displaySyncEnabled && orig_setDisplaySync) {
            orig_setDisplaySync(self, @selector(setDisplaySyncEnabled:), YES);
        }
        uint64_t now = mach_absolute_time();
        if (g_next_frame_ticks > now) {
            uint64_t delta = g_next_frame_ticks - now;
            if (delta <= g_frame_interval_ticks * 2) {
                mach_wait_until(g_next_frame_ticks);
                now = g_next_frame_ticks;
            }
        }
        g_next_frame_ticks = now + g_frame_interval_ticks;
    }

    if (g_log) {
        atomic_fetch_add(&g_frames, 1);
        uint64_t t = now_ns();
        if (g_last_log_ns == 0) {
            g_last_log_ns = t;
        } else if (t - g_last_log_ns >= 1000000000ULL) {
            double dt = (double)(t - g_last_log_ns) / 1e9;
            int frames = atomic_exchange(&g_frames, 0);
            g_last_log_ns = t;
            fprintf(stderr, "dxmt-view-fix: fps=%.1f\n", frames / dt);
            fflush(stderr);
        }
    }

    return orig_nextDrawable(self, _cmd);
}

static void hook_metal_layer(void)
{
    if (g_metal_hooked) return;
    Class cls = objc_getClass("CAMetalLayer");
    if (!cls) return;

    double fps = detect_target_fps();
    if (fps > 0.0) {
        double interval_ns = 1e9 / fps;
        g_frame_interval_ticks = (uint64_t)(interval_ns * g_tb.denom / g_tb.numer);
    }

    if (g_frame_interval_ticks > 0 || g_log) {
        Method m_sync = class_getInstanceMethod(cls, @selector(setDisplaySyncEnabled:));
        if (m_sync) {
            orig_setDisplaySync = (void (*)(id, SEL, BOOL))method_setImplementation(m_sync, (IMP)hooked_setDisplaySync);
        }
        Method m_next = class_getInstanceMethod(cls, @selector(nextDrawable));
        if (m_next) {
            orig_nextDrawable = (id (*)(id, SEL))method_setImplementation(m_next, (IMP)hooked_nextDrawable);
        }
    }
    g_metal_hooked = 1;
    if (g_log) {
        fprintf(stderr, "dxmt-view-fix: hooked CAMetalLayer (target_fps=%.1f)\n", fps);
    }
}

static void try_hook_winemac(const struct mach_header *mh, intptr_t slide)
{
    (void)mh;
    (void)slide;
    if (g_view_hooked) return;

    Class cls = objc_getClass("WineContentView");
    if (!cls) return;

    Method m_new = class_getInstanceMethod(cls, @selector(newMetalViewWithDevice:));
    Method m_hid = class_getInstanceMethod(cls, @selector(setHidden:));
    if (!m_new || !m_hid) return;

    g_view_hooked = 1;
    g_metal_view_cls = objc_getClass("WineMetalView");

    orig_newMetalView = (id (*)(id, SEL, id))method_setImplementation(m_new, (IMP)hooked_newMetalView);

    if (class_addMethod(cls, @selector(setHidden:), (IMP)hooked_setHidden, method_getTypeEncoding(m_hid))) {
        orig_setHidden = (void (*)(id, SEL, BOOL))method_getImplementation(m_hid);
    } else {
        orig_setHidden = (void (*)(id, SEL, BOOL))method_setImplementation(m_hid, (IMP)hooked_setHidden);
    }

    hook_metal_layer();

    if (g_log) {
        fprintf(stderr, "dxmt-view-fix: hooked WineContentView (%p)\n", cls);
    }
}

__attribute__((constructor))
static void dxmt_view_fix_init(void)
{
    const char *prog = getprogname();
    if (prog && strcmp(prog, "wineserver") == 0) {
        return; /* Zero overhead in wineserver */
    }
    mach_timebase_info(&g_tb);
    g_start_ns = now_ns();
    g_log = getenv("DXMT_FIX_LOG") != NULL;
    _dyld_register_func_for_add_image(try_hook_winemac);
}
