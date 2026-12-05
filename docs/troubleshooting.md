# Troubleshooting & Profiling Playbook (Wine + DXMT on Apple Silicon)

## 1. Black Screen While Audio/Game Runs

Don't trust offscreen GPU trace textures alone—DXMT can render valid frames into a `CAMetalLayer` whose ancestor `NSView` is hidden.

1. Run `scripts/inspect_cocoa_views.sh <pid>` against the running game process.
2. Look for `H` (`hidden`) or `h` (`hidden by ancestor`) next to `WineContentView` / `WineMetalView`:
   ```text
   [  HAF  PW ] WineContentView ...
     [  hA O PW ] WineMetalView ... => <CAMetalLayer>
   ```
3. Make sure `DYLD_INSERT_LIBRARIES=/path/to/libdxmt_view_fix.dylib` is set in the launcher, and test with `DXMT_FIX_LOG=1` to confirm the shim hooks `WineContentView` and blocks `setHidden:YES`.

## 2. Single-Digit FPS (2–5 FPS) on Older 32-bit Games

If a 32-bit game runs at ~2 FPS under Rosetta 2 even with DXMT active:

1. Run `python3 scripts/set_nx_compat.py --dry-run /path/to/game`.
2. If any EXE or DLL is missing `NX_COMPAT`, Wine maps guest memory `RWX`, forcing Rosetta into its slow self-modifying-code path.
3. Patch the binaries (with `--backup-dir`) and re-test.

## 3. Slow Startup (10–30+ Seconds on Black Screen)

Profile file-open gaps with `WINEDEBUG=+timestamp,+file` to find where startup stalls:

- **Wine's builtin `msxml3.dll` O(N²) slowdown:** Games that parse large XML data tables via MSXML can stall for 20+ seconds in Wine's builtin `msxml3.dll`. Installing native `msxml3` (`winetricks -q msxml3`) can speed up XML loading by 50–100×. **Important:** always run `scripts/set_nx_compat.py` on the newly installed `syswow64/msxml3*.dll` right afterward (older Microsoft resource DLLs like `msxml3r.dll` lack `NX_COMPAT`), and clean up `~/.cache/winetricks/` when finished.
- **Runtime HLSL compilation:** Games shipping loose `.hlsl`/`.fx` shaders often recompile them via `d3dcompiler_*.dll` on each launch (typically 1–3 seconds).

## 4. Measuring Real CPU & Memory Overhead

Always measure **after** the game finishes loading and settles at the main menu or in-game (don't compare loading-screen snapshots to settled states):

```bash
# Memory footprint + per-thread CPU hotspots
sample <pid> 3 -f /tmp/game_sample.txt
grep -E 'Physical footprint' /tmp/game_sample.txt

# Detailed region breakdown (WINE_RESERVE vs Metal graphics vs Rosetta JIT)
vmmap --summary <pid>

# Check which graphics/shader-cache libraries are actually mapped
lsof -p <pid> | grep -iE 'metal|dxmt|vulkan|molten|opengl|winemac'
```

## 5. Common Pitfalls to Avoid

- **Windowed/borderless mode (`Fullscreen=0`):** Some older D3D11 engines ignore `VSync=1` in windowed mode and spin uncapped at 90–100% CPU, inflating Metal command-buffer memory. Verify steady-state CPU/RAM after switching modes.
- **`VK_ICD_FILENAMES=/dev/null`:** While it stops Wine's `win32u/d3dkmt` adapter probe from loading `libMoltenVK.dylib`, test startup time carefully—on some titles it can add 10+ seconds of startup delay.
- **Large Address Aware (`LAA`) on 2000s-era 32-bit engines:** Only enable `LAA` if a game actually hits the 2 GB virtual-address ceiling; older 32-bit engines sometimes contain signed-pointer bugs above `0x80000000`.
- **DXMT Metal capture hotkey:** Only set `MTL_CAPTURE_ENABLED=1` during debugging, never in the daily launcher (F10 triggers `.gputrace` dumps, which can both collide with in-game hotkeys and eat gigabytes of disk space).
- **Stopping a stuck prefix cleanly:** Always pass `WINEPREFIX` to `wineserver -k`:
  ```bash
  WINEPREFIX=/path/to/prefix /path/to/runtime/bin/wineserver -k
  ```

## 6. `msync` vs Upstream Wine

Upstream Wine on macOS does not include Apple/CrossOver `msync` (Mach semaphores), so cross-thread Windows synchronization round-trips over Unix sockets through `wineserver`. For heavily multithreaded titles, test a `msync`-enabled Wine build (`WINEMSYNC=1`) if one is available for your macOS version—always validate it in a staging directory first before replacing a working runtime, since major macOS updates occasionally require newer upstream Wine Rosetta fixes.
