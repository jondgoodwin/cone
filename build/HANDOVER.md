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

---
# HANDOVER 2 (lane 5483 -> successor). Read the brief's last section ("Rulings on lane 5470's stop") first: they override the first handover above where they differ.

## Done and committed/uncommitted in C:/src/cone-wt-5470 (branch lane-5470-fswatch, merged origin/master 0d0eb753f at start)
- Compiler: official copy is in build/x64-release (commit 0d0eb753f = merge-base; copied, mtimes set). Re-copy via official-cone.ps1 -Pick if master moved and you must rebuild nothing (no compiler change in this row).
- COMMITTED (not compiled yet, not tested): aio/iocore/diag change, in one commit "aio.adoptRaw, Pipe.changes and diag.kindDirChanges":
  diag.kindDirChanges=16 (+kindName); iocore/windows.cone: ReadDirectoryChangesW FFI + `dirChangeFilter`; iocore/shared.cone: kindDirChanges added at the 6 kind lists (two bufRoom checks, `pipe` at ~1439 and ~1591,
  bufGrow ~1896, dispatch ~2380) and a DirChanges branch in winIssuePipe (subtree = OpCore.at != 0; 0-byte completion = overflow, reader's rescan); aio.cone: opDirChanges=23, added to the two op lists (answerLentIn/answerNowIn),
  `Pipe.changes(buf, subtree)` / `changesIn(buf, subtree, lim)` (on Linux it is the pipe read: kind chosen by `#if #os == .windows`, UNVERIFIED that #if as an argument expression compiles), `pub fn adoptRaw(raw: usize)`.
  Linux needs nothing else (an inotify fd is adopted and read with Pipe.read; callerAdoptPipe makes it non-blocking).
- UNCOMMITTED: fs: `pub fn matchName(pattern: &str, name: &str) bool` (wraps private nameMatches; hidden-name rule: a leading '.' matches only a pattern starting with '.') + packages/fs/tests/matchname.cone (needs matchname.out = "9 checks passed\n", check format against glob.out). This is the "make the matcher public" option of ruling 2.
- NOTHING compiled yet. First action: build check of aio (`congo test` in packages/aio with a trivial test, or `congo build`) via loaded-run.ps1 -LrLane 5483 -LrCores 2, fix compile errors.

## Still to do (in order)
1. Compile aio/iocore change; write aio tests: `aio/tests/dirchanges.cone` (+ .out, .linux.out if differing): ONE test, same printed lines on both OSes:
   Windows: CreateFileW(dir, FILE_LIST_DIRECTORY=1, share 7, null, OPEN_EXISTING=3, FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OVERLAPPED=0x42000000) -> adoptRaw -> changesIn(until +200ms) TimedOut; create a file -> bytes with
   FILE_NOTIFY_INFORMATION (Action u32 at offset 4 == 1 added); cancelRead -> Cancelled.  Linux: pipe2 fds via libc/posix, adoptRaw read end, same three steps with write end. Also adoptRaw read test (can reuse pipechild/workerpipe
   pattern: `aio.adoptRaw(end.intoRaw())` instead of adoptStdout) -> same bytes as adoptStdout.  (tests use `import testing use *; initAll(); ... finalAll(); done()`, actors with `async fn`, Channel to main: see aio/tests/stat.cone.)
2. New package `fswatch` (own package, imports fs, aio, actors, iocore, time, collections, path, iobuf). Files: packages/fswatch/congo.toml ([package] name/version/output="library"), src/fswatch.cone (root: `mod fswatch;` + //! guide, imports; other src files are
   fragments with `//` header, no mod/imports), tests/*.cone with .out. Add to its library domain page doc/library/*.html and run `python tools/library/check_catalogue.py`; run C:\src\factory\tools\names-check.ps1 on the worktree.
   Cone syntax learned: enum with payload variants: `enum Change { Created(Path); Modified(Path); Removed(Path); Renamed(Path, Path); Rescanned(Path); }` built as `Change.Created(p)`, matched `case let Created(p) {..}` (doc/manual/examples/guide-enums.cone);
   `Instant.fromNanos`, `Duration.fromMillis`, `Instant +/- Duration`, `Clock.synth()`; Dict[String,V] has insert/get/remove/contains/keys/entries/drain; List push/len/view/sortBy; fs.readDir (entries have name,path,isDir,isFile,isLink), fs.lstat (size i64, modified Timestamp whole seconds, isDir,isFile), fs.tempDir().path().
   Tools: no `python - <<EOF` scripts that open() for write (a hook blocks it): use the Edit/Write tools.
3. DESIGN (refines the first handover; uniform "pump" design so every backend yields batches):
   - Types: WatchBackend{Auto,Native,Poll}; WatchOptions{recursive,debounce,include,exclude,maxEntries(100000),backend,interval(1s)} + defaults(); Change enum above; WatchError{kind TooManyEntries|NotFound|Io, code, text} is Error.
   - `Pending` (private): Dict[String path, Entry{kind: created/modified/removed/renamed, from: String, last: Instant}], `add(kind, path, now)` with coalescing: Created+Modified=Created; Created+Removed=nothing; Removed+Created=Modified; Modified+Removed=Removed;
     Renamed(from,to) where `from` is Created-unreported -> Modified(to) (editor write-then-rename); `due(now, debounce)` returns entries quiet >= debounce, sorted by path, and removes them; `nextDue(debounce) Option[Instant]`.
   - `PollWatcher` (public Move struct, no actors): over(paths, &WatchOptions) Result[PollWatcher, WatchError] (baseline snapshot taken here), `poll(self: &uni, now: Instant) Result[List[Change], WatchError]`: scan when now >= nextScan (first poll scans at once), nextScan = now + interval,
     diff snapshot (path -> size,mtime sec,kind via readDir + lstat, not following links; kind change reported Modified; dir mtime ignored) into Pending, then return Pending.due(now). skipped() counts unreadable dirs (EACCES etc., skipped not fatal). maxEntries exceeded -> Err TooManyEntries.
     include applies to non-directories only, exclude to every entry (an excluded dir is not descended); both by entry NAME via fs.matchName (no `**`; say so in docs); exclude wins; recursive=false lists only each root's own entries.
     Polling sees no renames (Removed+Created) and misses a same-size same-second rewrite: document.
   - `Watcher` (actor): `Watcher.over(paths, opts)`; `next()` returns actors.Awaitable[Result[List[Change], WatchError]] built with `actors.Awaitable[R].make(fn(rp: actors.ReplyOf[R]) [me] {me.waitNext(rp);})` (pattern: actorhttp/src/clientactor.cone ~2376) over a behaviour `waitNext(self, rp)` that answers at once from a queue of
     batches or keeps rp; pumps are actors (PollPump: sleepUntil next scan/due then PollWatcher.poll; WinPump one per root: open dir handle, adoptRaw, loop `pipe.changesIn(IoBuf(64KiB), recursive, IoLimits.until(due))`, parse FILE_NOTIFY_INFORMATION, Pending, deliver due batches to the Watcher
     with `deliver`; 0-byte answer => rescan (diff via a PollWatcher-style scan, report Rescanned(root)); root removed (read fails) => poll for reappearance every 250 ms, reopen, Rescanned; LinuxPump: one inotify fd (inotify_init1 NONBLOCK|CLOEXEC; add FFI like iocore/linux.cone ~146), adoptRaw, `pipe.readIn`, parse
     struct inotify_event (wd i32, mask u32, cookie u32, len u32, name), wd->dir table, per-dir inotify_add_watch (ENOSPC => rescan), IN_Q_OVERFLOW => rescan + Rescanned, IN_MOVED_FROM/TO paired by cookie => Renamed, new subdirs watched and scanned). `Watcher.close()` stops pumps (flag + cancelRead). Auto = Native on Windows/Linux, Poll elsewhere.
   - Windows buffer 64 KiB; reads loop until closed; keep at most one outstanding read per pump.
4. Tests (acceptance 1-4 in the brief; prove-first: run the new fswatch tests with the official compiler before the package exists and save that log path), polling tests with explicit Instants (no sleeping); native tests wait on next() with a deadline; 1-worker ping test; idle-CPU bench (10,000 files, 10 s, per backend) + full-scan time (timed run: write timed-request.json per protocol "Result file"); bench VM runs under bench lock, deallocate after.
5. examples/reload.cone; docs: new doc/manual page (or section on lib-fs.html pointing to it; say which); PR body lists every new public name with its reason + the aio/iocore additions (`adoptRaw`, `Pipe.changes/changesIn`, `diag.kindDirChanges`) + package name `fswatch` with its reason (fs must not import actors/aio) + matchName. Remove build/HANDOVER.md from the branch before the PR (ruling 7). Never `git stash`.

---
# HANDOVER 3 (lane 5485 -> successor)
Done (committed on branch lane-5470-fswatch): aio change COMPILES; packages/aio/tests/dirchanges.cone (+.out "4 checks passed") PASSES on Windows (log build/aio-dirchanges-5485-b.log); fs.matchName + tests/matchname PASS (build/fs-matchname-5485.log).
NOT yet run: the rest of aio's tests (regression, needs full `congo test` in packages/aio, ~long) and Linux side of dirchanges (pipe(2) variant; needs linuxq).
New package packages/fswatch (congo.toml, src/fswatch.cone = guide + types + name filters + Pending coalescer, src/poll.cone = PollWatcher, tests/poll.cone+.out):
 poll test: 31 checks pass on Windows (all lines matched; .out says 31 - rerun once to confirm "ok").
 Compile syntax learned: `include` is a keyword -> field named `only`; enum variant with 2 fields must be `struct Renamed {pub from: Path; pub to: Path;}` (match `case let Renamed(r)`, use `&r.from`);
 `each x in &*list` for a List param; `||` panic idiom doesn't work on Result[TempDir,..] (use match); String/Dict APIs: see src files; sed/python write-open are blocked by a hook: use Edit/Write.
 Run tests: cd packages/fswatch; env CONEC/CONESTD (build/x64-release) + CONE_DEPS=C:\src\cone\deps; pwsh -NoProfile -File C:\src\factory\tools\loaded-run.ps1 -LrLane <N> -LrCores 2 python ..\..\tools\congo\congo.py test <name>
Remaining (in order):
 1. Watcher actor (src/watcher.cone): `Watcher.over(paths,&opts)`, `next()` via actors.Awaitable[Result[List[Change],WatchError]].make(fn(rp: ReplyOf[R]) [me] {me.waitNext(rp);}) over a behaviour keeping Option[ReplyOf] waiter + a queue of delivered batches (pattern: actorhttp/src/clientactor.cone ~2376),
    `close()`; pumps: PollPump (aio.sleepUntil(pw.wake()) then pw.poll(Instant.now()) -> deliver), WinPump per root (CreateFileW dir handle: FILE_LIST_DIRECTORY=1, share 7, OPEN_EXISTING 3, flags 0x42000000 as in aio/tests/dirchanges.cone rawOf(); aio.adoptRaw; loop pipe.changesIn(IoBuf(65536), recursive, IoLimits.until(pending due)) ; TimedOut = report due; 0-byte answer = overflow -> Pending.add(kRescanned, root); parse FILE_NOTIFY_INFORMATION (NextEntryOffset u32, Action u32 [1 add,2 remove,3 modify,4 rename old,5 rename new], FileNameLength u32 bytes, UTF-16 name; use pathAllowed(rel, &opts) to filter, then Pending.add / addRename); root removed -> read errors -> poll 250 ms for reappearance, reopen, Rescanned),
    LinuxPump (inotify_init1 via `fn @c` FFI like iocore/src/linux.cone ~146; adoptRaw; pipe.readIn; parse struct inotify_event; wd->dir table; IN_Q_OVERFLOW/ENOSPC -> Rescanned; IN_MOVED_FROM/TO by cookie; new subdirs watched+scanned). Auto = Native on Windows/Linux, Poll else; Native on macOS -> WatchErrorKind.Unsupported. maxEntries for native: count watched dirs (Linux) / not enforced on Windows beyond pending size (say so).
 2. Tests: tests/native.cone (create/modify/delete/rename, nothing changed, debounce, recursive vs not, exclude, root removed+recreated, forced overflow -> Rescanned; wait on next() with deadline via a timeout), tests/ping.cone (1-worker runtime keeps answering pings while next() waits; see how aio tests set 1 worker), Linux via linuxq after push. Mutants for missed rename / lost overflow per Coding in Cone "Tests".
 3. examples/reload.cone; docs: new doc/manual page or a section on lib-fs page pointing to it (say which); add fswatch to its doc/library/*.html domain page + `python tools/library/check_catalogue.py`; names-check: `C:\src\factory\tools\names-check.ps1 C:\src\cone-wt-5470`.
 4. Idle-CPU bench (10,000 files, 10 s, per backend) + one full poll scan time: timed request (see protocol "Result file", timed-request.json) or loaded-run -LrTimed.
 5. Full aio `congo test`, fswatch+fs on Windows and bench VM (bench lock, deallocate after), test_congo; remove build/HANDOVER.md from the branch before the PR (ruling 7); PR body lists every new public name with reason (aio.adoptRaw, Pipe.changes/changesIn, diag.kindDirChanges, fs.matchName, package fswatch and WatchBackend/WatchOptions(.only: `include` is a keyword)/Change/WatchErrorKind/WatchError/PollWatcher/Watcher), says include/exclude match name only (no `**`), Rescanned reports only the root (native backends hold no snapshot), the docs choice; "Co-Authored-By" trailer; quality-pass.md before handing back.
