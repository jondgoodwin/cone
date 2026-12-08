# Row 1298 handover (lane 3385)

## Done (committed, NOT yet compiled)
- `packages/sdl/src/sdl.cone`: private `extern { PollEvent/PushEvent(&uni RawEvent) }`; `pub enum Event`
  (Quit(CommonEvent) Window Key TextInput MouseMotion MouseButton MouseWheel Finger Other(RawEvent), methods
  `type()`, `timestamp()`); `pub fn pollEvent() Option[Event]` (one trust block); `pub fn pushEvent(&Event) bool`
  (one trust block); `RawEvent`, `CommonEvent`; the seven `*Mut` accessors gone.
- layout.py/layout.c: RawEvent names, `typedef SDL_Event SDL_RawEvent`. layout.py was re-run (10 structs, 76 fields).
- `build/x64-release` holds a copy of master's conec/conestd (base == C:\src\cone HEAD 5151cafd6, no compiler change).
- `build/layout.bat` (cl-compiles layout.c, writes layout.out; layout.out NOT yet remade) and
  `build/run.ps1 -pkgs sdl,window -tag after` (sets CONEC/CONESTD/CONE_DEPS/LIB, logs to build\).
  Run them through `loaded-run.ps1 -LrBuild -LrLane <N>`.
- A Bash hook blocks python/heredoc writes of existing files: use Edit/Write.

## Left
1. layout.py lines 65 and 71 emit `&mut v`, but the committed layout.cone had `&uni v` (hand sweep). Make layout.py emit
   `&uni`, re-run it, run build\layout.bat, check layout.out gains RawEvent/CommonEvent only.
2. Compile sdl (enum variants `Window`, `Quit` share names with a struct and an extern fn: check; check
   `trust { ... }` as a value and as a statement, `*(p as *T) = *e` through `*RawEvent`).
3. `tests/events.cone`: (a) table test over all 30 `EVENT_` constants: push `sdl.Event.Other(raw)` with known bytes at
   SDL's offsets (u32/f32 bit patterns, bool bytes 0/1), poll, check variant and every field (EVENT_USER -> Other);
   (b) push each typed variant with pushEvent and poll back (keep today's values); (c) an undeclared type (0x208) and
   USER round-trip through Other with reserved, timestamp and all 112 bytes intact. Flush first, push/poll one at a time.
   Field offsets (struct offset; buffer index = offset-16): Window windowID16 data1@20 data2@24; Key windowID16 which20
   scancode24 key28 mod32(u16) raw34 down36 repeat37; Motion windowID16 which20 state24 x28 y32 xrel36 yrel40;
   Button windowID16 which20 button24 down25 clicks26 pad27 x28 y32; Wheel windowID16 which20 x24 y28 direction32
   mouse_x36 mouse_y40 integer_x44 integer_y48; Finger touchID16 fingerID24 x32 y36 dx40 dy44 pressure48 windowID52;
   TextInput windowID16 text24(pointer). Update events.out's count.
   `tests/accessors.cone`: type()/timestamp() on a built value of every variant (no SDL start).
   Mutant: move one type to the wrong variant in pollEvent and see events.cone fail.
4. Callers:
   - window.cone ~161-203: `pollEvent(self: &mut) Option[sdl.Event]` (take sdl.pollEvent(), `match` it to act: Quit by
     `type()`, Window with type PIXEL_SIZE_CHANGED, Key with type KEY_DOWN); `pollEvents`; `keyDown` matches `Key(k)`.
     Tests window/tests/escape.cone (`take` returns the event, second poll fallback) and keys.cone.
   - input.cone 112-152 `fromSdl`: match on e (timestamp = e.timestamp(); focus lost = Window with that type);
     header comment line 31-32. input/tests/actions.cone ~45-150.
   - frame: host.cone 149-164 `nextEvent(self) Option[sdl.Event]`; frame.cone 188-192 loop, comments 11/38;
     tests/order.cone 36-39 (`e.type()`, `e.timestamp()`), 77-82 push (RawEvent in Other).
     Loop idiom: `while true { match x { case let Some(e) {...} case None {break;} } }`.
   - render/examples/pipevk.cone 261-373 (build structs, pushEvent; `accepted` matches) and 633-648; header line 69.
   - render/examples/pipepbr.cone 285; sdf/examples/horn.cone 823, hornmarch 313, hornmesh 305;
     pbrmaterial/examples/spheres.cone 379; vfx/examples/burner.cone 385 (these two just drain: `win.pollEvents()`
     or `while win.pollEvent() is Some {}`); frame/examples/spin.cone (signature only, likely unchanged).
   - voiceaudio/src/interrupt.cone 76-79; voiceaudio/tests/interrupt.cone 23-25 (Quit(CommonEvent(...))).
   - doc/manual/safe-trust.html ~85-89 uses `windowMut` as the @needstrust example: use another real one.
   - `git grep -n "sdl.Event()\|PollEvent\|PushEvent\|Mut()\|as &sdl" ` afterwards (git grep over the whole repo is
     slow here; limit to packages doc conesite samples tools).
5. `conec --report-trust` on sdl: exactly the two sites (check whether the private extern calls get listed as unvouched;
   if so, vouch per how the package's other externs are treated and say so).
6. Run suite not needed for compiler; run `python test/run.py` (doc change only, optional); `congo test` in sdl, input,
   window, frame, voiceaudio, render (pipevk), sdf, pbrmaterial, vfx and dependents of window/input/frame/sdl (find from
   import lines; the sdl grep gives: audiodevice autolod controls editgizmo gpu gpuwindow groundcover morphogen noise
   renderxr richtext sculpt starship terrainlod textedit voiceaudio vulkan weberpenn). Long runs are the session's:
   put the reach in the report. Linux sdl/input/window through linuxq after pushing.
7. PR. The cone PR is paired with a pegasus3d PR (brief): report the sites below with rewrites.

## pegasus3d sites (git -C C:\src\pegasus3d grep, 8 Dec)
- browser/src/browser.cone 269-283 `accepted` (casts -> match variants), 581/593 (`var e = sdl.Event(); while
  host.nextEvent(&mut e)` -> Option loop), 602 (match Key(k), k.scancode), 609-611 (`lost` -> Window(WindowEvent(
  EVENT_WINDOW_FOCUS_LOST,...))).
- browser/src/requestpanel.cone 142-195 (`e.type` -> `e.type()`, casts 146,167,183,188,193 -> match).
- browser/src/script.cone 209-217, 268-278; panelscript.cone 71-77; panelchecks.cone 8-34, 106-112 (`*Mut` and
  PushEvent -> build the struct, `sdl.pushEvent(&e)`).
- browser/src/watch.cone 130-136 (`e.type()`, match Key). server.cone 155-162 (nextEvent drain).
- guidebrowser/src/guidebrowser.cone 372-480 (casts 394,399,408,417,421,439,443,476), 1359-1388, 1544-1550, 1607-1616
  (`*Mut`, PushEvent). guidebrowser/src/webpanel.cone 618-625.
- pegasus/src/pegasus.cone 669-690 (sdl.Event(), poll, casts 672, 683).
- browser/server/sdl3shim.c 103/113 is C's SDL_PollEvent/PushEvent: unchanged.
- Re-grep for `pollEvent(`, `keyDown(&`, `\.type\b` there once signatures are final.

## Judgement calls so far
- `window.pollEvent` and `frame` `Host.nextEvent` return `Option[sdl.Event]` (an enum has no zero value to fill an out
  parameter with). This widens the brief to frame, voiceaudio and several examples.
- Private externs take `&uni RawEvent` (brief wrote `&mut`; protocol's permission rule).
- EVENT_USER and undeclared window types (e.g. 0x208) are `Other`.
- pushEvent does not check that a payload's `type` fits its variant (documented). Note for report: safe code can thus
  (as it could today via `type` + PushEvent) push bytes read back as another struct, e.g. a forged TextInput pointer.
- TextInputEvent unchanged: same raw `*u8`, same lifetime (SDL's, until next poll); by value changes nothing.
