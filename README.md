# macos-wine-dxmt-kit

A reusable toolkit and engineering playbook for running Direct3D 10/11 Windows games natively through Metal on Apple Silicon Macs using upstream **Wine** + **DXMT** (Direct3D 11 → Metal), without maintaining a full Wine fork.

## What's Inside

| Path | Purpose |
|---|---|
| `patches/winemac/dxmt_export.c` | Minimal 5-hook `macdrv_functions` export for upstream Wine 11.x `winemac.drv` so DXMT can attach a `CAMetalLayer` to Wine windows |
| `shims/dxmt_view_fix.m` + `shims/Makefile` | Tiny `DYLD_INSERT_LIBRARIES` Objective-C shim (`libdxmt_view_fix.dylib`) that fixes Wine's hidden `WineContentView` black screen, skips `wineserver`, and paces `CAMetalLayer` to the display's native refresh rate (`DXMT_MAX_FPS`) |
| `shims/d3dcompiler_cache.c` + `shims/d3dcompiler_46.def` | Optional 32-bit Windows proxy DLL that caches `D3DCompile` / `D3DCompileFromFile` HLSL → DXBC bytecode on disk (`%LOCALAPPDATA%\d3dcompiler_cache`) so games don't recompile HLSL on every launch |
| `scripts/set_nx_compat.py` | Audits PE headers (`NX_COMPAT`, `LAA`, `ASLR`) and safely sets `NX_COMPAT` on legacy 32-bit DLLs/EXEs to eliminate Rosetta RWX slowdowns |
| `scripts/tune_prefix.py` | Sandboxes a Wine prefix (removes `Z:` drive), optionally disables unneeded background Wine services (`Eventlog`, `winebus`), APFS clone-deduplicates identical DLLs (`--dedup-dlls`), and strips disabled `gecko`/`mono` |
| `scripts/create_app_bundle.sh` | Generates an ad-hoc signed macOS `.app` launcher bundle in `~/Applications` with Apple Silicon Game Mode (`LSSupportsGameMode`), `VK_ICD_FILENAMES=/dev/null` (skips redundant MoltenVK probes for DXMT titles), `DXMT_SHADER_CACHE=1`, and `libdxmt_view_fix.dylib` |
| `scripts/inspect_cocoa_views.sh` | Attaches `lldb` to a live Wine process and dumps its `NSWindow` / `NSView` / `CAMetalLayer` subtree (visibility, frames, hidden flags) |
| `docs/troubleshooting.md` | Profiling (`sample`, `vmmap`, `lsof`), Metal frame trace inspection, VSync/fullscreen pitfalls, and sync (`msync`) notes |

---

## Choosing the Right Graphics Layer on Apple Silicon

Avoid Wine's legacy OpenGL backend on macOS. Match the game's graphics API directly to Metal:

- **Direct3D 10 / 11:** **DXMT** (`d3d11.dll`, `d3d10core.dll`, `dxgi.dll`, `winemetal.dll`, `winemetal.so`) — native Metal shaders with persistent disk shader caching.
- **Direct3D 12:** **D3DMetal** (Apple Game Porting Toolkit).
- **Direct3D 8 / 9:** **DXVK + MoltenVK** (or `d8vk` → DXVK for D3D8).
- **Vulkan:** **MoltenVK**.

---

## Quick Start (D3D10 / D3D11 Game on Upstream Wine 11.x + DXMT)

### 1. Prepare a private Wine + DXMT runtime

1. Clone a working macOS Wine x86_64 installation into a private directory (e.g. `~/Games/Runtime/wine`, using `cp -cR` on APFS to avoid duplicating blocks).
2. Drop a DXMT builtin release into `runtime/wine/lib/wine/`:
   - `x86_64-unix/winemetal.so`
   - `i386-windows/{d3d10core,d3d11,dxgi,winemetal}.dll`
   - `x86_64-windows/{d3d10core,d3d11,dxgi,winemetal}.dll`
3. If your Wine build does not already export `_macdrv_functions` in `winemac.so` (check with `nm -gU winemac.so | grep macdrv_functions`), add `patches/winemac/dxmt_export.c` to `dlls/winemac.drv/Makefile.in` in the matching Wine source tree, build `dlls/winemac.drv/winemac.so`, strip it (`strip -x`), ad-hoc sign it (`codesign -f -s -`), and copy it into `runtime/wine/lib/wine/x86_64-unix/winemac.so`.

### 2. Build the Cocoa view visibility & frame pacing shim

Upstream Wine 11.x can call `setHidden:YES` on the nested `WineContentView` hosting `WineMetalView` after a display mode switch (producing a black screen), and games passing `SyncInterval=0` can spin Metal at 1,500+ FPS. Build and install `libdxmt_view_fix.dylib`:

```bash
make -C shims
cp shims/libdxmt_view_fix.dylib ~/Games/Runtime/wine/lib/
```

It auto-locks `CAMetalLayer` to your main display's refresh rate (e.g. 120 Hz on ProMotion, 60 Hz on standard panels). Override with `DXMT_MAX_FPS=60` (or `DXMT_MAX_FPS=0` for uncapped).

### 2b. (Optional) Cache runtime HLSL shader compilation (`d3dcompiler_46.dll`)

Games that compile HLSL shaders at every launch via native `d3dcompiler_46.dll` pay 1–3+ seconds of CPU work and compiler heap allocation on every startup. If `mingw-w64` is installed (`brew install mingw-w64`), build the disk-cache proxy:

```bash
make -C shims d3dcompiler-cache
mv /path/to/game/d3dcompiler_46.dll /path/to/game/D3DCOMPILER_46_real.dll
cp shims/d3dcompiler_46.dll /path/to/game/d3dcompiler_46.dll
```

Disable anytime with `D3DCOMPILER_CACHE=0` or inspect hit/miss counts with `D3DCOMPILER_CACHE_LOG=1`.

### 3. Fix missing `NX_COMPAT` flags on legacy 32-bit binaries

Older 32-bit Windows DLLs/EXEs built without `IMAGE_DLLCHARACTERISTICS_NX_COMPAT` cause Wine to map memory `RWX`, which severely degrades Rosetta 2 translation performance (often single-digit FPS).

Audit first, then patch with backups:

```bash
python3 scripts/set_nx_compat.py --dry-run "/path/to/game/dir"
python3 scripts/set_nx_compat.py --backup-dir "/path/to/backups/nx" "/path/to/game/dir"
```

### 4. Sandbox and slim the prefix & runtime

```bash
python3 scripts/tune_prefix.py \
  --prefix ~/Games/MyGame/prefix \
  --runtime ~/Games/Runtime/wine \
  --remove-z-drive \
  --disable-services Eventlog winebus \
  --strip-gecko-mono
```

> Only pass `--disable-services winebus` for mouse/keyboard games that do not use gamepads or joysticks.

### 5. Generate a macOS `.app` launcher

```bash
scripts/create_app_bundle.sh \
  --name "My Game" \
  --runtime ~/Games/Runtime/wine \
  --prefix ~/Games/MyGame/prefix \
  --game-dir 'C:\Games\My Game' \
  --exe game.exe \
  --overrides 'mscoree,mshtml='
```

This creates and ad-hoc signs `~/Applications/My Game.app` with `libdxmt_view_fix.dylib` automatically injected.

---

## Known Limits

- **Kernel-level anti-cheat** (Vanguard, Ricochet, kernel-enforced EAC/BattlEye) will not run under Wine/Rosetta.
- **Kernel-driver DRM** (legacy SafeDisc/SecuROM drivers) is unsupported; modern tamper-protection varies by title.
- **CPU-heavy modern games:** Upstream Wine on macOS lacks `msync` (Mach-semaphore sync), so every cross-thread wait round-trips through `wineserver`. For heavily multithreaded modern titles, prefer an `msync`-enabled Wine build (e.g. CrossOver / WineCX) once compatible with your macOS version.

---

## License

MIT — see [LICENSE](LICENSE).
