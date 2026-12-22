# W530 handover (lane 5401) - screencapture package

Worktree C:\src\cone-wt-5401, branch w530-screencapture (base origin/master 93187b667). Design: C:\src\zz-lane-checkpoints\row-W530-design.md
(checked by a fresh agent; resize() dropped). Env helper: `. C:\src\zz-lane5401\env.ps1` (CONEC/CONESTD/CONE_DEPS/LIB; official compiler copy already in build\x64-release).
Run: from packages\screencapture, `pwsh -NoProfile -File C:\src\factory\tools\loaded-run.ps1 -LrLane <N> -LrCores 2 python C:\src\cone-wt-5401\tools\congo\congo.py test`.

## Done
- packages/screencapture: congo.toml (os windows, [link] d3d11 runtimeobject user32 dwmapi), src/scale.cone (pub scalePixels, tested),
  src/winrt.cone (extern + COM vtable aliases + helpers), src/screencapture.cone (Target, TargetKind, listWindows, listMonitors, findWindow,
  Capture.start/poll/waitFrame/pixels/createTexture/uploadTo/stop/final, `//!` guide).
- tests/scale.cone (12 checks) PASSES on head (log C:\src\zz-lane5401\build2.log); fails on master copy (C:\src\zz-lane5401\scale-master.log: Error 1019 scalePixels undeclared).
- The whole package COMPILES (link of WinRT not yet exercised at runtime - tests only link the scale test; nothing has called the WinRT code yet).
- Vtable indices verified from SDK headers; interop CreateForWindow 3 / CreateForMonitor 4, DxgiInterfaceAccess GetInterface 3 (GUIDs from headers).

## Left (in order)
1. examples/capture.cone: `capture <window title|desktop> <w> <h> <out.bmp>`: findWindow / listMonitors()[0], Capture.start, waitFrame(2000) then a few polls, time ms
   per poll with time.Instant, print "path: CPU copy (D3D11 staging -> CPU scale)" and ms/frame, then renderdata `Image.fromTexels(cap.pixels(), w, h, true)` and `.save(&Path.from(file))`
   (add renderdata, time, path, stdio imports to the root file ONLY: "imports belong in the root"; the example is its own module with its own imports). Note Image rows are bottom-up,
   fromTexels handles the flip. Run via `congo run` (never the .exe directly).
2. A test needing a display (tests/enumerate.cone): listMonitors non-empty, primary size > 0, capture desktop 160x100 gets a frame (skip quietly when no monitor).
3. Acceptance run: Notepad 1600x1000 + desktop at chosen size saved to C:\Users\jondg\MyDrive\Incubator\3D Web\Sessions\ (names e.g. capture-notepad-w530.bmp, capture-desktop-w530.bmp).
   Launch Notepad off-screen (Start-Process, then SetWindowPos far off-screen, no activation), put text via WM_SETTEXT/SendMessage to its edit control (no real keystrokes), capture, update the text,
   capture again to show the update lands within a frame or two (poll loop count), close Notepad by the process id YOU started. Protocol says "never open windows / send keystrokes": brief's acceptance
   requires Notepad, so do it minimally off-screen and say so in the report. Timing: ms per frame (use -LrTimed? measure plain, report load); report path used = CPU copy; why not shared memory (gpu pkg device creation lacks external-memory extensions).
4. README.md for the package carrying the design (brief: "the package's README carries its design"): path choice, why CPU copy, limits (yellow border, polling not events because Cone has no C callbacks, DPI, apartment), public names.
5. Library catalogue: add a line to the doc/library/*.html domain page (graphics/windowing area) and run `python tools/library/check_catalogue.py` clean. Run `C:\src\factory\tools\names-check.ps1 C:\src\cone-wt-5401`.
   Check `tools/platforms/package_platforms.py static` (reaches = ["vulkan"] listed since it imports gpu; gpu reaches vulkan) and that other-OS gate skips an os=["windows"] package.
6. Quality pass (quality-pass.md), commit, push, `gh pr create --base master`, result.json (outcome pr, checks table: scale test master/head logs, example runs, timing), report with public names list for pegasus3d:
   Target{kind,handle,title,x,y,width,height}, TargetKind.Window/Monitor, listWindows(), listMonitors(), findWindow(&str)->Option[Target], Capture.start(&Target,w,h)->Result[Capture,String],
   poll()->bool, waitFrame(ms)->bool, pixels()->&Array[u8] (BGRA, top row first), createTexture(&uni Device)->Texture (BGRA8_UNORM_SRGB), uploadTo(&uni Device,&Texture), stop(), fields width,height,frames,sourceWidth,sourceHeight, scalePixels(*u8,stride,sw,sh,*u8,dw,dh).

## Risks to check first at runtime
- COM calls were never run: check HRESULTs of each step via the Err string. Possible trouble: `entry()` pointer arithmetic casts; `&uni c.d3d` out-parameters on struct fields; `RoInitialize(1)`;
  `Capture.start` returns `Ok(c)` by moving c (final must not double release: moved value). Struct `Capture` `final` + move out of Result: verify no double-stop.
- `let v = bytes.view(); &v[0] as *u8` is written through (poll): works on this compiler? (compiled, untested at runtime).
- listMonitors: DEVMODE offsets (position 76, size 172/176) and DISPLAY_DEVICEW (StateFlags at 324) unverified; MonitorFromPoint takes a POINT by value as i64.
