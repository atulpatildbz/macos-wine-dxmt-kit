/*
 * libdxmt_view_fix.dylib
 *
 * Upstream Wine 11.x's macdrv_CreateClientSurface creates a nested
 * WineContentView (client_view) that Wine can later hide (setHidden:YES),
 * hiding the child WineMetalView / CAMetalLayer used by DXMT and producing
 * a black screen even while Metal frames render normally.
 *
 * Load via DYLD_INSERT_LIBRARIES when launching Wine + DXMT:
 *  - Hooks WineContentView as soon as winemac.so is loaded by dyld.
 *  - Keeps any WineContentView hosting a WineMetalView visible (isHidden=NO)
 *    and sized to its superview bounds.
 *  - Blocks subsequent setHidden:YES calls on views hosting a WineMetalView.
 *
 * Set DXMT_FIX_LOG=1 to print hook diagnostics to stderr.
 */

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <mach-o/dyld.h>
#import <objc/runtime.h>
#import <stdio.h>
#import <stdlib.h>

static int g_hooked = 0;
static int g_log = 0;
static Class g_metal_view_cls = Nil;
static id (*orig_newMetalView)(id, SEL, id) = NULL;
static void (*orig_setHidden)(id, SEL, BOOL) = NULL;

static BOOL view_hosts_metal(NSView *v)
{
    if (!g_metal_view_cls) g_metal_view_cls = objc_getClass("WineMetalView");
    if (!g_metal_view_cls) return NO;
    for (NSView *sub in [v subviews]) {
        if ([sub isKindOfClass:g_metal_view_cls]) return YES;
    }
    return NO;
}

static id hooked_newMetalView(id self, SEL _cmd, id device)
{
    id mv = orig_newMetalView(self, _cmd, device);
    NSView *v = (NSView *)self;
    if (mv) {
        NSView *sv = [v superview];
        if (sv) {
            [sv setAutoresizesSubviews:YES];
            [v setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
            NSRect sb = [sv bounds];
            if (!NSEqualRects([v frame], sb) && sb.size.width > 0 && sb.size.height > 0) {
                [v setFrame:sb];
            }
        }
        orig_setHidden(v, @selector(setHidden:), NO);
        [(NSView *)mv setHidden:NO];
        if (g_log) {
            NSRect f = [v frame];
            NSRect mf = [(NSView *)mv frame];
            CALayer *ml = [(NSView *)mv layer];
            fprintf(stderr,
                "dxmt-view-fix: newMetalView host=%p hidden=%d frame=(%.0f,%.0f,%.0f,%.0f) "
                "mv=%p mv_hidden=%d mv_frame=(%.0f,%.0f,%.0f,%.0f) layer=%p\n",
                v, [v isHidden], f.origin.x, f.origin.y, f.size.width, f.size.height,
                mv, [(NSView *)mv isHidden], mf.origin.x, mf.origin.y, mf.size.width, mf.size.height,
                ml);
        }
    }
    return mv;
}

static void hooked_setHidden(id self, SEL _cmd, BOOL hidden)
{
    if (hidden && view_hosts_metal((NSView *)self)) {
        if (g_log) {
            fprintf(stderr, "dxmt-view-fix: blocked setHidden:YES on Metal host view %p\n", self);
        }
        orig_setHidden(self, _cmd, NO);
        return;
    }
    orig_setHidden(self, _cmd, hidden);
}

static void try_hook_winemac(const struct mach_header *mh, intptr_t slide)
{
    (void)mh;
    (void)slide;
    if (g_hooked) return;

    Class cls = objc_getClass("WineContentView");
    if (!cls) return;

    Method m_new = class_getInstanceMethod(cls, @selector(newMetalViewWithDevice:));
    Method m_hid = class_getInstanceMethod(cls, @selector(setHidden:));
    if (!m_new || !m_hid) return;

    g_hooked = 1;
    g_log = getenv("DXMT_FIX_LOG") != NULL;
    g_metal_view_cls = objc_getClass("WineMetalView");

    orig_newMetalView = (id (*)(id, SEL, id))method_setImplementation(m_new, (IMP)hooked_newMetalView);

    /* Ensure WineContentView has its own setHidden: method before replacing
     * so we never modify NSView's implementation globally. */
    if (class_addMethod(cls, @selector(setHidden:), (IMP)hooked_setHidden, method_getTypeEncoding(m_hid))) {
        orig_setHidden = (void (*)(id, SEL, BOOL))method_getImplementation(m_hid);
    } else {
        orig_setHidden = (void (*)(id, SEL, BOOL))method_setImplementation(m_hid, (IMP)hooked_setHidden);
    }

    if (g_log) {
        fprintf(stderr, "dxmt-view-fix: hooked WineContentView (%p)\n", cls);
    }
}

__attribute__((constructor))
static void dxmt_view_fix_init(void)
{
    _dyld_register_func_for_add_image(try_hook_winemac);
}
