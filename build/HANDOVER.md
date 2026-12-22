# HANDOVER, row 1529 (fs watcher), lane 5470 -> successor
Brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-1529.md (read it, then the protocol, then work/code.md; you start at step 6 of code.md:
step 0-5 are DONE, nothing is coded yet). Worktree C:/src/cone-wt-5470, branch lane-5470-fswatch (from origin/master 312d9de8a). Design + review below.

## Step 0 result (read from code; file:line approximate)
- fs (packages/fs/src/fs.cone, 2490 lines) imports only libc, posix, collections, iobuf, path, env, sync, time, ioerror. Other .cone files in a package's
  src/ are fragments of the same module (iocore does it): no `mod`, no imports in them (imports live in the root). So put the watcher in
  packages/fs/src/watch.cone (plain `//` header) and add imports (actors, aio, iocore, diag, ...) to fs.cone's root. `nameMatches(seg, name)` (fs.cone ~1195,
  private, glob's segment matcher) is reusable from watch.cone. FileInfo.modified is whole seconds; `lstat` exists; `walk` does not follow links, readDir gives isLink.
- No import cycle: nothing aio/iocore/actors/process need imports fs (only tests of aio/process/env do).
- aio has NO public way to put a raw HANDLE/fd in its table. Pipe (aio.cone ~3594) only comes from process ends: `adoptStdout` -> `AdoptPipeJob`
  (aio.cone ~2919) -> `callerAdoptPipe(sh, actors.workerPort(), raw)`. `Pipe.read(buf)` = takeRec(opPipeRead, diag.kindPipeRead, h, lim).
  Linux: adopting an inotify fd (callerAdoptPipe makes it non-blocking, waits by epoll) and Pipe.read works with NO iocore change.
  Windows: callerAdoptPipe does CreateIoCompletionPort on the handle, so a directory handle (CreateFileW, FILE_LIST_DIRECTORY,
  FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OVERLAPPED, share read|write|delete) can be adopted, but its read is ReadFile in `winIssuePipe`
  (iocore/src/shared.cone ~2501) which fails on a directory.
- Multi-step awaitables: aio builds them with an actor driver + `actors.Awaitable[R].make(closure)` (RunDriver, aio.cone ~4075-4140). An `await` stands only in an
  actor behaviour. `aio.sleepIn(d, IoLimits.until(...))`, `p.readIn(buf, lim)` give deadlines.
- Tests of aio use `import aio use IoLimits, File`, actors with `async fn`, channels (sync.Channel) to hand results to main; see aio/tests/stat.cone.

## The small change to aio/iocore (judged small: ~60-80 lines, additive, mirrors pipe read; say so in the report so design chat can object)
1. aio: `pub fn adoptRaw(raw: usize) actors.Awaitable[Result[Pipe, IoError]]` = controlAwaitable[AdoptPipeJob,...](AdoptPipeJob(raw, actors.Reply())). Doc it (the OS handle's
   ownership passes to aio's table).
2. Windows only: `diag.kindDirChanges = 16u32` (+ kindName line, diag/src/diag.cone ~167-190); aio `opDirChanges` code + `Pipe.changes(buf, subtree: bool)` (+ `changesIn(buf, subtree, lim)`)
   setting `p.at = 1` for subtree (OpCore.at is a spare u64) ; aio.cone ~2517/2557 lists opPipeRead (add the new op to both lists, they decide buffer handling).
3. iocore/src/shared.cone: add `kindDirChanges` wherever `kindPipeRead` is listed (lines ~1439, 1445, 1591, 1615, 1896 bufGrow, 2380 dispatch to winIssuePipe; 1901/2654 are the pipe-broken and
   cancel cases: read them to decide). In winIssuePipe call `ReadDirectoryChangesW(raw, base+len, room, subtree, filter=0x1FF all, null, p as *u8, null)` (declare in iocore/src/windows.cone next to ReadFile line 81).
   0 bytes completed = the kernel's buffer overflowed (ERROR_NOTIFY_ENUM_DIR) -> Done(0) = "rescan". linux.cone needs nothing.
   If the change turns out larger than ~100 lines or touches the Loop path beyond kind lists, STOP and report (brief step 0).

## Design of fs (as reviewed; corrections from the review agent are included)
Public names (brief's names stand: Watcher, WatchOptions, Change; others narrowed): `WatchBackend {Auto, Native, Poll}`; `WatchOptions {recursive: bool, debounce: Duration,
include: List[String], exclude: List[String], maxEntries: usize (100000), backend: WatchBackend, interval: Duration (1 s)}` with a `defaults()`; `Change {Created(Path), Modified(Path), Removed(Path),
Renamed(Path,Path), Rescanned(Path root)}` (Rescanned is the way "the rescan is reported, not lost": after overflow / IN_Q_OVERFLOW / watch limit the watcher rescans, reports the differences as Created/Modified/Removed, plus Rescanned(root)); `WatchError` (kind
TooManyEntries | NotFound | Io(code); `is Error`).
- `PollWatcher` (plain Move struct, NOT an actor; this meets the brief's synchronous `watcher.poll(now)` for non-actor programs and tests with explicit Instants): `PollWatcher.over(paths, &WatchOptions) Result[PollWatcher, WatchError]`,
  `poll(self: &uni, now: Instant) List[Change]` (scan if now >= nextScan, diff against snapshot of path -> (size, mtime sec, kind) via lstat, hold changes in a pending map path -> (Change, lastChange Instant) and release the ones quiet for >= debounce), `skipped() usize`.
  maxEntries exceeded in a scan => Err(TooManyEntries) from over / next.
- `Watcher` (actor): `Watcher.over(paths, opts)` -> Result[Watcher, WatchError]; `next(self) -> Result[List[Change], WatchError]` async behaviour (awaited by the user; await is the Awaitable the brief asks for: if
  the brief's literal `actors.Awaitable` is wanted, wrap with Awaitable.make like RunDriver). Backend Auto = Native on Windows and Linux, Poll on macOS (`#os`); Native on macOS => Err; Poll uses PollWatcher + aio.sleepIn(until next scan or next debounce due).
  Native backends hold NO snapshot (memory = pending map only; brief: "costs nothing between changes"): coalesce per path from the events: Created+Modified = Created; Created+Removed = nothing; Removed+Created = Modified; Modified+Removed = Removed;
  Renamed(from,to) kept as Renamed when both names pass the filters (Windows FILE_ACTION_RENAMED_OLD/NEW_NAME pair; inotify IN_MOVED_FROM/IN_MOVED_TO same cookie); a Renamed whose `from` is Created-and-unreported in the same debounce window (the write-then-rename save)
  is reported as Modified(to). A rename out of the watched tree = Removed, into it = Created. Debounce: a path is reported when quiet for >= debounce: wait with `p.readIn(buf, IoLimits.until(due))`, a timeout means report what is due.
  After the debounce lstat each reported path only to drop Created/Modified for a path that is gone (then Removed) / a directory that is now a file etc.
- include/exclude: fs.glob's own matcher `nameMatches(seg, name)` applied to the entry NAME (not the relative path; no `**`); documented; exclude wins; an excluded directory is not watched/descended.
- Windows native: one handle per root path, `Pipe.changes(IoBuf(64 KiB), recursive)` loop in the actor; parse FILE_NOTIFY_INFORMATION (NextEntryOffset u32, Action u32, FileNameLength u32 bytes, UTF-16 name). Root removed: the read fails/ends (ACCESS_DENIED/ERROR_NOTIFY_CLEANUP) -> poll for the root to reappear (aio.sleep 250 ms steps), reopen, report Rescanned. 0-byte completion = overflow -> rescan.
- Linux native: inotify_init1(IN_NONBLOCK|IN_CLOEXEC) via libc (check `posix`/`libc` packages for what exists, else declare `fn @c` like iocore/linux.cone line 146), one watch per dir with IN_DONT_FOLLOW-style handling (do not follow symlinks), mask IN_CREATE|IN_DELETE|IN_MODIFY|IN_CLOSE_WRITE|IN_MOVED_FROM|IN_MOVED_TO|IN_DELETE_SELF|IN_MOVE_SELF|IN_ONLYDIR; wd->dir table; new subdirs get a watch and are scanned (report their contents as Created); ENOSPC from inotify_add_watch or IN_Q_OVERFLOW => rescan (+Rescanned) ; root IN_DELETE_SELF => same recreate-poll as Windows. EACCES on a subdir: skip and count in skipped().
- Symlinks: not followed by default: lstat classification everywhere; (no option unless trivial).
- Edge cases to test: root removed+recreated; file replaced by a directory of the same name; permission denied (skip on Linux with chmod 000; Windows: just assert skipped()==0 or test with an ACL-less case, say so).
- Deliverables: examples/reload.cone; doc/manual page for fs (find the fs library page, add a "Watching" section: what each backend reports (renames, overflow, rescans), the example); tests (fs/tests/watch*.cone, each with .out; polling tests with explicit Instants (Clock.synth/Instant.fromNanos), native tests wait on next() with a deadline via a timeout);
  one test that a 1-worker runtime keeps answering pings while a watcher awaits next() (see how other aio tests set 1 worker); idle-CPU bench over 10,000 files for 10 s per backend + one full scan time (timed row; via loaded-run -LrTimed or the dispatcher's timed-request.json mechanism; report numbers with CPU load).
  Acceptance 4: `congo test` of fs on Windows and bench VM (bench lock, foreground, deallocate VM after), full test_congo. PR lists every new public name with its reason. Run `C:\src\factory\tools\names-check.ps1 C:\src\cone-wt-5470`. Doc comments `///` on every new public item.
- Teardown: ASan/LSan gate and CONE_ACTORGC_STRESS=1 for the inotify fd / dir handles (Coding in Cone.md); a mutant for each silent failure (missed rename, lost overflow) per "Tests".
- Process: tests first (prove-first: run the new tests with the default compiler on master first and save the log path — they cannot compile without the API, so record that refusal), then code. All builds/tests via
  `pwsh -NoProfile -File C:\src\factory\tools\loaded-run.ps1 -LrLane <N> -LrCores 2 ...`. Also follow protocol-parts: build-and-baseline.md, writing-code.md, timed-runs.md, linux-runs.md (Linux runs through linuxq after pushing).

## Review agent's open questions (owner's to rule; my judgement: proceed, state them in the PR/report)
1. Is the aio/iocore change "small" (step 0 said stop if aio needs change)? Judged small, additive (see sizes above).
2. fs now imports actors+aio+iocore: new coupling and link weight for every fs user. Alternative: a separate package. Brief says `fs`.
3. New public concepts: Rescanned, adoptRaw, WatchError, WatchBackend, PollWatcher (PollWatcher is my addition so `poll(now)` works outside actors).
4. Name-only include/exclude (brief allows saying which matcher).
