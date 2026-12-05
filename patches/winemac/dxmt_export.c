/*
 * Export the macdrv hooks that DXMT (D3D11 -> Metal) looks up with
 * dlsym(RTLD_DEFAULT, "macdrv_functions"), mirroring the interface that
 * CrossOver-style Wine builds expose.
 *
 * Wine 11.x's struct macdrv_win_data keeps the client view as its 3rd member,
 * while DXMT reads a 4th member (client_cocoa_view). get_win_data is therefore
 * wrapped and returns a DXMT-layout record that keeps the real record (and its
 * lock) alive until release_win_data.
 *
 * Usage:
 *   1. Copy into dlls/winemac.drv/dxmt_export.c in a matching Wine 11.x tree.
 *   2. Add `dxmt_export.c \` to SOURCES in dlls/winemac.drv/Makefile.in.
 *   3. Build `make dlls/winemac.drv/winemac.so`, then `strip -x` and ad-hoc
 *      codesign the resulting winemac.so.
 *   4. Pair with libdxmt_view_fix.dylib so Wine does not hide client_view
 *      after fullscreen display mode switches.
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <stdio.h>
#include <stdlib.h>

#include "macdrv.h"

struct dxmt_win_data
{
    HWND                    hwnd;
    void                   *cocoa_window;
    void                   *cocoa_view;
    void                   *client_cocoa_view;
    struct macdrv_win_data *real;
};

struct macdrv_functions_t
{
    void  (*macdrv_init_display_devices)(BOOL);
    void *(*get_win_data)(HWND hwnd);
    void  (*release_win_data)(void *data);
    void *(*macdrv_get_cocoa_window)(HWND hwnd, BOOL require_on_screen);
    void *(*macdrv_create_metal_device)(void);
    void  (*macdrv_release_metal_device)(void *d);
    void *(*macdrv_view_create_metal_view)(void *v, void *d);
    void *(*macdrv_view_get_metal_layer)(void *v);
    void  (*macdrv_view_release_metal_view)(void *v);
    void  (*on_main_thread)(void *b);
};

static int dxmt_trace_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("DXMT_ADAPTER_TRACE") != NULL;
    return enabled;
}

static void *dxmt_get_win_data(HWND hwnd)
{
    struct macdrv_win_data *real = get_win_data(hwnd);
    struct dxmt_win_data *data;

    if (real && !real->client_view)
    {
        /* Wine 11 only creates a client view on demand through a client
         * surface (as its own Vulkan/GL paths do). Create one so the Metal
         * view gets a properly tracked, auto-resized parent. The surface is
         * intentionally kept alive for the lifetime of the window. */
        release_win_data(real);
        macdrv_CreateClientSurface(hwnd, 0, FALSE);
        real = get_win_data(hwnd);
    }

    if (dxmt_trace_enabled())
        fprintf(stderr, "dxmt-adapter: get_win_data(%p) -> %p view %p\n",
                hwnd, real, real ? (void *)real->client_view : NULL);

    if (!real) return NULL;
    if (!(data = calloc(1, sizeof(*data))))
    {
        release_win_data(real);
        return NULL;
    }
    data->hwnd = real->hwnd;
    data->cocoa_window = (void *)real->cocoa_window;
    data->cocoa_view = (void *)real->client_view;
    data->client_cocoa_view = (void *)real->client_view;
    data->real = real;
    return data;
}

static void dxmt_release_win_data(void *ptr)
{
    struct dxmt_win_data *data = ptr;

    if (!data) return;
    release_win_data(data->real);
    free(data);
}

static void *dxmt_create_metal_view(void *view, void *device)
{
    void *r = (void *)macdrv_view_create_metal_view((WineContentView *)view, (id_MTLDevice)device);
    if (dxmt_trace_enabled())
        fprintf(stderr, "dxmt-adapter: create_metal_view(%p, %p) -> %p\n", view, device, r);
    return r;
}

static void *dxmt_get_metal_layer(void *view)
{
    return (void *)macdrv_view_get_metal_layer((WineMetalView *)view);
}

static void dxmt_release_metal_view(void *view)
{
    macdrv_view_release_metal_view((WineMetalView *)view);
}

__attribute__((visibility("default"), used))
const struct macdrv_functions_t macdrv_functions =
{
    NULL,
    dxmt_get_win_data,
    dxmt_release_win_data,
    NULL,
    NULL,
    NULL,
    dxmt_create_metal_view,
    dxmt_get_metal_layer,
    dxmt_release_metal_view,
    NULL,
};
