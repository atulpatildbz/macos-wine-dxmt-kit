/*
 * d3dcompiler_cache.c
 *
 * Generic HLSL -> DXBC disk cache proxy for d3dcompiler_46.dll (and compatible
 * d3dcompiler_4x.dll versions).
 *
 * Forwards all non-compile exports directly to d3dcompiler_46_real.dll via
 * the .def export table (zero call overhead).
 * Intercepts D3DCompile and D3DCompileFromFile:
 *   - Computes a 128-bit content hash over source bytes, local #include files,
 *     entrypoint, target profile, compile flags, and preprocessor macros.
 *   - Serves cache hits from %LOCALAPPDATA%\d3dcompiler_cache\<hash>.dxbc
 *     via D3DCreateBlob() in <0.1 ms instead of recompiling HLSL on every start.
 *   - On cache miss, forwards to d3dcompiler_46_real.dll and atomically writes
 *     the resulting DXBC bytecode to disk.
 *
 * Environment variables:
 *   D3DCOMPILER_CACHE=0      Disable caching (direct passthrough)
 *   D3DCOMPILER_CACHE_LOG=1  Log hits/misses to stderr
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct _D3D_SHADER_MACRO {
    LPCSTR Name;
    LPCSTR Definition;
} D3D_SHADER_MACRO;

/* Minimal COM vtable for ID3DBlob / ID3D10Blob */
typedef struct ID3DBlob ID3DBlob;
typedef struct ID3DBlobVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(ID3DBlob *This, REFIID riid, void **ppvObject);
    ULONG   (STDMETHODCALLTYPE *AddRef)(ID3DBlob *This);
    ULONG   (STDMETHODCALLTYPE *Release)(ID3DBlob *This);
    LPVOID  (STDMETHODCALLTYPE *GetBufferPointer)(ID3DBlob *This);
    SIZE_T  (STDMETHODCALLTYPE *GetBufferSize)(ID3DBlob *This);
} ID3DBlobVtbl;

struct ID3DBlob {
    const ID3DBlobVtbl *lpVtbl;
};

typedef HRESULT (WINAPI *PFN_D3DCompile)(
    LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
    const D3D_SHADER_MACRO *pDefines, void *pInclude,
    LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
    ID3DBlob **ppCode, ID3DBlob **ppErrorMsgs);

typedef HRESULT (WINAPI *PFN_D3DCompileFromFile)(
    LPCWSTR pFileName, const D3D_SHADER_MACRO *pDefines, void *pInclude,
    LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
    ID3DBlob **ppCode, ID3DBlob **ppErrorMsgs);

typedef HRESULT (WINAPI *PFN_D3DCreateBlob)(SIZE_T Size, ID3DBlob **ppBlob);

static HMODULE g_real = NULL;
static PFN_D3DCompile g_pD3DCompile = NULL;
static PFN_D3DCompileFromFile g_pD3DCompileFromFile = NULL;
static PFN_D3DCreateBlob g_pD3DCreateBlob = NULL;
static int g_enabled = 1;
static int g_log = 0;
static WCHAR g_cache_dir[MAX_PATH] = {0};
static LONG g_init_done = 0;
static LONG g_hits = 0;
static LONG g_misses = 0;

/* 128-bit dual FNV-1a hash (two independent 64-bit lanes with cross-mixing) */
typedef struct {
    uint64_t h1;
    uint64_t h2;
} Hash128;

static void hash_init(Hash128 *h)
{
    h->h1 = 0xcbf29ce484222325ULL;
    h->h2 = 0x84222325cbf29ce4ULL;
}

static void hash_update(Hash128 *h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h1 = h->h1;
    uint64_t h2 = h->h2;
    for (size_t i = 0; i < len; i++) {
        uint8_t b = p[i];
        h1 ^= b;
        h1 *= 0x100000001b3ULL;
        h2 ^= (uint8_t)(b ^ (uint8_t)(i & 0xff));
        h2 *= 0x10000000233ULL;
    }
    h1 ^= (uint64_t)len;
    h1 *= 0x100000001b3ULL;
    h2 ^= h1 >> 32;
    h2 *= 0x10000000233ULL;
    h->h1 = h1;
    h->h2 = h2;
}

static void hash_cstr(Hash128 *h, const char *s)
{
    if (!s) {
        uint8_t zero = 0xff;
        hash_update(h, &zero, 1);
    } else {
        hash_update(h, s, strlen(s) + 1);
    }
}

static void hash_u32(Hash128 *h, uint32_t v)
{
    hash_update(h, &v, sizeof(v));
}

static void ensure_init(void)
{
    if (InterlockedCompareExchange(&g_init_done, 1, 0) == 0) {
        const char *en = getenv("D3DCOMPILER_CACHE");
        if (en && strcmp(en, "0") == 0) g_enabled = 0;
        const char *lg = getenv("D3DCOMPILER_CACHE_LOG");
        if (lg && strcmp(lg, "1") == 0) g_log = 1;

        /* Load sibling D3DCOMPILER_46_real.dll from same directory as this DLL */
        WCHAR dll_path[MAX_PATH];
        HMODULE self = NULL;
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCWSTR)&ensure_init, &self);
        if (self && GetModuleFileNameW(self, dll_path, MAX_PATH)) {
            WCHAR *slash = wcsrchr(dll_path, L'\\');
            if (slash) {
                wcscpy(slash + 1, L"D3DCOMPILER_46_real.dll");
                g_real = LoadLibraryW(dll_path);
            }
        }
        if (!g_real) {
            g_real = LoadLibraryW(L"D3DCOMPILER_46_real.dll");
        }
        if (g_real) {
            g_pD3DCompile = (PFN_D3DCompile)GetProcAddress(g_real, "D3DCompile");
            g_pD3DCompileFromFile = (PFN_D3DCompileFromFile)GetProcAddress(g_real, "D3DCompileFromFile");
            g_pD3DCreateBlob = (PFN_D3DCreateBlob)GetProcAddress(g_real, "D3DCreateBlob");
        }

        WCHAR base[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH - 32);
        if (n == 0 || n >= MAX_PATH - 32) {
            n = GetTempPathW(MAX_PATH - 32, base);
        }
        if (n > 0) {
            size_t len = wcslen(base);
            if (len > 0 && base[len - 1] == L'\\') base[len - 1] = L'\0';
            _snwprintf(g_cache_dir, MAX_PATH, L"%ls\\d3dcompiler_cache", base);
            CreateDirectoryW(g_cache_dir, NULL);
        }
        InterlockedExchange(&g_init_done, 2);
    } else {
        while (InterlockedCompareExchange(&g_init_done, 2, 2) != 2) {
            Sleep(0);
        }
    }
}

static uint8_t *read_entire_file(LPCWSTR path, size_t *out_size)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER li;
    if (!GetFileSizeEx(h, &li) || li.QuadPart < 0 || li.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    size_t sz = (size_t)li.QuadPart;
    uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, sz + 1);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }
    DWORD got = 0;
    BOOL ok = (sz == 0) || (ReadFile(h, buf, (DWORD)sz, &got, NULL) && got == sz);
    CloseHandle(h);
    if (!ok) {
        HeapFree(GetProcessHeap(), 0, buf);
        return NULL;
    }
    buf[sz] = 0;
    *out_size = sz;
    return buf;
}

/* Hash local #include "..." dependencies relative to base_dir (1 level + nested) */
static void hash_includes(Hash128 *h, const char *src, size_t len, LPCWSTR base_dir, int depth)
{
    if (!src || !base_dir || !base_dir[0] || depth > 3) return;
    const char *p = src;
    const char *end = src + len;
    while (p < end) {
        const char *inc = strstr(p, "#include");
        if (!inc || inc >= end) break;
        const char *q1 = inc + 8;
        while (q1 < end && (*q1 == ' ' || *q1 == '\t')) q1++;
        if (q1 < end && *q1 == '"') {
            q1++;
            const char *q2 = q1;
            while (q2 < end && *q2 != '"' && *q2 != '\n' && *q2 != '\r') q2++;
            if (q2 < end && *q2 == '"' && q2 > q1 && (size_t)(q2 - q1) < 200) {
                char rel[256];
                size_t rlen = (size_t)(q2 - q1);
                memcpy(rel, q1, rlen);
                rel[rlen] = '\0';
                WCHAR wrel[256];
                int wn = MultiByteToWideChar(CP_ACP, 0, rel, -1, wrel, 256);
                if (wn > 0) {
                    for (int i = 0; wrel[i]; i++) {
                        if (wrel[i] == L'/') wrel[i] = L'\\';
                    }
                    WCHAR full[MAX_PATH];
                    _snwprintf(full, MAX_PATH, L"%ls\\%ls", base_dir, wrel);
                    size_t isz = 0;
                    uint8_t *ibuf = read_entire_file(full, &isz);
                    if (ibuf) {
                        hash_cstr(h, rel);
                        hash_update(h, ibuf, isz);
                        hash_includes(h, (const char *)ibuf, isz, base_dir, depth + 1);
                        HeapFree(GetProcessHeap(), 0, ibuf);
                    }
                }
            }
            p = q2 + 1;
        } else {
            p = inc + 8;
        }
    }
}

static void hash_defines(Hash128 *h, const D3D_SHADER_MACRO *pDefines)
{
    if (!pDefines) {
        hash_u32(h, 0);
        return;
    }
    uint32_t count = 0;
    for (const D3D_SHADER_MACRO *m = pDefines; m->Name != NULL; m++) {
        hash_cstr(h, m->Name);
        hash_cstr(h, m->Definition);
        count++;
    }
    hash_u32(h, count);
}

static void build_cache_path(const Hash128 *h, WCHAR *out_path, size_t cap)
{
    _snwprintf(out_path, cap, L"%ls\\%016I64x%016I64x.dxbc", g_cache_dir, h->h1, h->h2);
}

static BOOL try_load_cache(const Hash128 *h, ID3DBlob **ppCode)
{
    if (!g_pD3DCreateBlob || !g_cache_dir[0] || !ppCode) return FALSE;
    WCHAR path[MAX_PATH];
    build_cache_path(h, path, MAX_PATH);
    size_t sz = 0;
    uint8_t *buf = read_entire_file(path, &sz);
    if (!buf || sz < 32) {
        if (buf) HeapFree(GetProcessHeap(), 0, buf);
        return FALSE;
    }
    /* Sanity check DXBC magic header */
    if (memcmp(buf, "DXBC", 4) != 0) {
        HeapFree(GetProcessHeap(), 0, buf);
        return FALSE;
    }
    ID3DBlob *blob = NULL;
    HRESULT hr = g_pD3DCreateBlob(sz, &blob);
    if (FAILED(hr) || !blob) {
        HeapFree(GetProcessHeap(), 0, buf);
        return FALSE;
    }
    memcpy(blob->lpVtbl->GetBufferPointer(blob), buf, sz);
    HeapFree(GetProcessHeap(), 0, buf);
    *ppCode = blob;
    return TRUE;
}

static void save_cache(const Hash128 *h, ID3DBlob *blob)
{
    if (!blob || !g_cache_dir[0]) return;
    SIZE_T sz = blob->lpVtbl->GetBufferSize(blob);
    LPVOID ptr = blob->lpVtbl->GetBufferPointer(blob);
    if (!ptr || sz < 32 || memcmp(ptr, "DXBC", 4) != 0) return;

    WCHAR final_path[MAX_PATH];
    WCHAR tmp_path[MAX_PATH];
    build_cache_path(h, final_path, MAX_PATH);
    _snwprintf(tmp_path, MAX_PATH, L"%ls.%lu.tmp", final_path, (unsigned long)GetCurrentThreadId());

    HANDLE f = CreateFileW(tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    BOOL ok = WriteFile(f, ptr, (DWORD)sz, &written, NULL) && written == (DWORD)sz;
    CloseHandle(f);
    if (ok) {
        if (!MoveFileExW(tmp_path, final_path, MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp_path);
        }
    } else {
        DeleteFileW(tmp_path);
    }
}

HRESULT WINAPI D3DCompile(
    LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
    const D3D_SHADER_MACRO *pDefines, void *pInclude,
    LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
    ID3DBlob **ppCode, ID3DBlob **ppErrorMsgs)
{
    ensure_init();
    if (!g_pD3DCompile) return E_FAIL;

    /* If disabled or caller passes a custom ID3DInclude pointer, only cache standard/NULL include */
    BOOL can_cache = g_enabled && ppCode && pSrcData && SrcDataSize > 0 &&
                     (pInclude == NULL || pInclude == (void *)(UINT_PTR)1);

    Hash128 h;
    if (can_cache) {
        hash_init(&h);
        hash_u32(&h, 1); /* tag: D3DCompile */
        hash_update(&h, pSrcData, SrcDataSize);
        if (pSourceName) {
            /* Extract base dir if pSourceName contains a path */
            WCHAR wname[MAX_PATH];
            if (MultiByteToWideChar(CP_ACP, 0, pSourceName, -1, wname, MAX_PATH) > 0) {
                for (int i = 0; wname[i]; i++) if (wname[i] == L'/') wname[i] = L'\\';
                WCHAR *sl = wcsrchr(wname, L'\\');
                if (sl) {
                    *sl = L'\0';
                    hash_includes(&h, (const char *)pSrcData, SrcDataSize, wname, 0);
                }
            }
        }
        hash_defines(&h, pDefines);
        hash_cstr(&h, pEntrypoint);
        hash_cstr(&h, pTarget);
        hash_u32(&h, Flags1);
        hash_u32(&h, Flags2);

        if (try_load_cache(&h, ppCode)) {
            if (ppErrorMsgs) *ppErrorMsgs = NULL;
            LONG hits = InterlockedIncrement(&g_hits);
            if (g_log) fprintf(stderr, "[d3dcompiler_cache] HIT  #%ld D3DCompile %s/%s\n",
                               hits, pEntrypoint ? pEntrypoint : "", pTarget ? pTarget : "");
            return S_OK;
        }
    }

    HRESULT hr = g_pD3DCompile(pSrcData, SrcDataSize, pSourceName, pDefines, pInclude,
                               pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs);
    if (can_cache && SUCCEEDED(hr) && *ppCode) {
        save_cache(&h, *ppCode);
        LONG misses = InterlockedIncrement(&g_misses);
        if (g_log) fprintf(stderr, "[d3dcompiler_cache] MISS #%ld D3DCompile %s/%s\n",
                           misses, pEntrypoint ? pEntrypoint : "", pTarget ? pTarget : "");
    }
    return hr;
}

HRESULT WINAPI D3DCompileFromFile(
    LPCWSTR pFileName, const D3D_SHADER_MACRO *pDefines, void *pInclude,
    LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
    ID3DBlob **ppCode, ID3DBlob **ppErrorMsgs)
{
    ensure_init();
    if (!g_pD3DCompileFromFile) return E_FAIL;

    BOOL can_cache = g_enabled && ppCode && pFileName &&
                     (pInclude == NULL || pInclude == (void *)(UINT_PTR)1);

    Hash128 h;
    if (can_cache) {
        size_t fsz = 0;
        uint8_t *fbuf = read_entire_file(pFileName, &fsz);
        if (fbuf) {
            hash_init(&h);
            hash_u32(&h, 2); /* tag: D3DCompileFromFile */
            hash_update(&h, fbuf, fsz);

            WCHAR dir[MAX_PATH];
            wcsncpy(dir, pFileName, MAX_PATH - 1);
            dir[MAX_PATH - 1] = L'\0';
            for (int i = 0; dir[i]; i++) if (dir[i] == L'/') dir[i] = L'\\';
            WCHAR *sl = wcsrchr(dir, L'\\');
            if (sl) {
                *sl = L'\0';
                hash_includes(&h, (const char *)fbuf, fsz, dir, 0);
            } else {
                hash_includes(&h, (const char *)fbuf, fsz, L".", 0);
            }
            HeapFree(GetProcessHeap(), 0, fbuf);

            hash_defines(&h, pDefines);
            hash_cstr(&h, pEntrypoint);
            hash_cstr(&h, pTarget);
            hash_u32(&h, Flags1);
            hash_u32(&h, Flags2);

            if (try_load_cache(&h, ppCode)) {
                if (ppErrorMsgs) *ppErrorMsgs = NULL;
                LONG hits = InterlockedIncrement(&g_hits);
                if (g_log) fprintf(stderr, "[d3dcompiler_cache] HIT  #%ld D3DCompileFromFile %ls (%s/%s)\n",
                                   hits, pFileName, pEntrypoint ? pEntrypoint : "", pTarget ? pTarget : "");
                return S_OK;
            }
        } else {
            can_cache = FALSE;
        }
    }

    HRESULT hr = g_pD3DCompileFromFile(pFileName, pDefines, pInclude, pEntrypoint, pTarget,
                                       Flags1, Flags2, ppCode, ppErrorMsgs);
    if (can_cache && SUCCEEDED(hr) && *ppCode) {
        save_cache(&h, *ppCode);
        LONG misses = InterlockedIncrement(&g_misses);
        if (g_log) fprintf(stderr, "[d3dcompiler_cache] MISS #%ld D3DCompileFromFile %ls (%s/%s)\n",
                           misses, pFileName, pEntrypoint ? pEntrypoint : "", pTarget ? pTarget : "");
    }
    return hr;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}
