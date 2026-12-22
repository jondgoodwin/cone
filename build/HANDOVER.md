# HANDOVER, lane 5419 (successor of 5418), row W530 rest (D3D11 -> Vulkan shared memory)
Branch lane5419-w530-shared, worktree C:/src/cone-wt-5419 (from lane5418's branch; no PR yet). Design: C:/src/zz-lane-checkpoints/row-5418-design.md (with "Revision after the design check").
Setup done in the worktree (git-ignored build\): official compiler copied (a6499b459 = base); `. build\env.ps1` sets CONEC/CONESTD/CONE_DEPS/LIB;
`pwsh -NoProfile -File C:\src\cone-wt-5419\build\t.ps1 <pkg> [filter] [tag]` runs `congo test` through loaded-run (lane 5419, 2 cores), log in build\<pkg>-<tag>-5419-<HHmm>.log.
A hook blocks shell commands that write files in place (sed -i, python open(w)): use the Edit/Write tools.

## Done (committed)
- vulkan: win32 external memory structs/consts/fn (5418's; compiles with gpu).
- gpu: instance.cone makeDevice enables VK_KHR_external_memory_win32 when offered (non-external devices), sets Device.win32Sharing and Device.adapterLuid (LUID via Vulkan11Properties);
  device.cone: `Device.importWin32Texture(handle, w, h, format)`. Compiles; it WORKS on this machine (RTX 4060 + Intel hybrid, LUID match).
- screencapture: winrt.cone (CreateDXGIFactory1, CloseHandle, adapterByLuid, makeSharedTexture, sharedHandle), screencapture.cone: `Capture.startShared(device: &uni Device, target, w, h)`,
  `isShared()`, `blitTo(device: &uni Device, encoder: &uni CommandEncoder, texture: &Texture) bool`, begin() factored out of start, frameTexture/followSize factored out of take;
  createTexture now also COPY_SRC; congo.toml gets "dxgi". startShared probes a 16x16 shared import and falls back to `start` on any failure. In shared mode `pixels()` is EMPTY (not zero-filled).
- tests/shared.cone + tests/shared.out ("14 checks passed"; it ran the real path, not a skip): shared desktop capture at the monitor's size vs CPU capture, mean abs diff <= 4.
- Prove-first: C:/src/cone-wt-5419/build/screencapture-master-5419-0549.log (startShared undeclared => test fails to compile); passing run: build/screencapture-bless-5419-0600.log.
  NOT YET COMMITTED/UNCOMMITTED at hand-over: check `git status` (shared.out, README untouched).

## Left (in order)
1. Mutant: make blitTo skip `encoder.blitTexture(...)` (in the code under test, screencapture.cone), run `t.ps1 screencapture shared mutant`, the test must FAIL (texture all zero => "not all black"); save the log, restore the line, rerun passing on head (tag head) AFTER the last code change: that log is the "on head" evidence.
2. Example `examples/capture.cone` (currently CPU path only; read it first): add an optional 6th arg `shared`: use `Capture.startShared` with a headless gpu device as in tests/shared.cone, createTexture,
   per frame `waitFrame` + `blitTo` + `copyTextureToBuffer` (readback buffer w*h*4, MAP_READ|COPY_DST, `mappedRange`) + submit/endFrame/waitIdle, then save the BMP from the readback; print ms per frame and the path used ("shared"/"cpu").
   Acceptance 1 and 2: Notepad 1600x1000 and the desktop at a chosen size, saved to C:\Users\jondg\MyDrive\Incubator\3D Web\Sessions\ via `congo run examples/capture.cone -- Notepad 1600 1000 <path>.bmp 1 shared` (never run an .exe directly; the earlier lane ran Notepad through congo;
   Notepad must already be open: do not open windows or send keys yourself - check `findWindow("Notepad")`, and if none, say so and use another window / report). ms per frame vs the CPU path's 6.4 / 12.3 ms (README), both paths measured by the example, with the CPU load beside them
   (use `loaded-run.ps1 -LrTimed -LrLane 5419` for a number you time; exit 76 = hand to dispatcher, see protocol).
3. README (packages/screencapture/README.md): replace the "left"/CPU-only paragraph with the shared path (design, measured cost, linear-light blit: a shrink beyond ~2x skips pixels rather than averaging, unlike the CPU box average in gamma space; hybrid-GPU LUID match; fallback to CPU; stop before device drop; pixels() empty in shared mode). Also update the `//!` guide in screencapture.cone ("How a frame reaches the program": it still says sharing is "not done here") and the library catalogue line if it mentions the path (doc/library/*.html; run `python tools/library/check_catalogue.py` only if you add/rename a package: you don't).
4. Regression runs through `t.ps1`: `t.ps1 vulkan`, `t.ps1 gpu blit`, `t.ps1 gpu headless`, `t.ps1 gpu external`, `t.ps1 gpu offscreen`, `t.ps1 screencapture` (all tests; desktop, scale, shared). Not all.ps1. Run `C:\src\factory\tools\names-check.ps1 C:\src\cone-wt-5419` (names: win32Sharing, adapterLuid, importWin32Texture, startShared, isShared, blitTo).
5. `git fetch origin`, merge origin/master (a merge alone does not stale evidence), quality-pass.md, commit, push, `gh pr create --base master` (body ends with the Claude Code line; commit messages end with Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>), result.json (checks with logs; `left`: anything undone).

## Judgement calls for the report
- gpu gets new public Windows-only names (Device.win32Sharing, adapterLuid, importWin32Texture) and enables VK_KHR_external_memory_win32 on every device gpu itself makes when the GPU offers it (pegasus makes devices via gpuwindow with no option): owner-level choice, flag it to design chat.
- startShared takes `&uni Device` (importWin32Texture records a layout transition on the queue), not `&Device`.
- createTexture's usage gained COPY_SRC (readable back; harmless).
- Shrink is one linear blit in linear light, unlike the CPU path's box average in gamma space.
- Shared mode: pixels() is empty; poll() only holds the newest frame, blitTo copies it (CopyResource) into one of two shared textures by turns, Flush + event-query wait on the CPU, then blits. No keyed mutex.
- Public names for the report (pegasus3d half): Capture.startShared, isShared, blitTo, createTexture (now COPY_SRC), plus gpu Device.win32Sharing/adapterLuid/importWin32Texture.
