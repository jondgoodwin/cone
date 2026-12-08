# Row 1351 handover (lane 3336 -> successor)

## Step 0: chosen (b), once per handle (and side). Put this at the top of the report.
Why: iocore's `endWaiting` already ends a listed record safely from any thread on both platforms, so a handle-level
watch is safe. (a) (watchHere per read) would still take the server group's one lock, and allocate, on every read.

## As built (commit 7f466fcbf)
- iocore/shared.cone, section comment CANCEL WATCHES on `claimWatch`: SEntry gains rwatched/wwatched (gid) and
  rwatchNo/wwatchNo (64 -> 88 bytes; lock words stay >64 bytes apart). New: `claimWatch`, `watchedBy`,
  `endCancelled` (walks one side's list, ends records whose group isCancelled), `endListed` (split out of
  `endWaiting`), `onWriteSide`, consts watchCovered/watchSide/watchRecord. Claims reset in `registerAs`.
- cancelgroups: `watchHereUp` (watchHere at each level up to a shield: no walk, no dedup) and TEST-ONLY
  `testEntries()` (this group's registry length).
- aio: `udpWatch(..., write)` claims, registers `SideWake` (or `UdpWake` per record when others wait on the side under
  another group), then `if g.isCancelled()` walks the side. `watchKindUdp` const removed (watchKeyOf's default branch
  still serves testWatchKey kind 2; the comment above `kindBits` / "A test's way to the key" may mention a
  socket read's key: check and trim it).
- Invariant: a side's claim moves to another group only while the claiming record waits alone on that side. Every
  listing path (connectHere, waitHere, startedHere, readAnyNext -> waitHere) goes through udpWatch.
- Mutant: `-D MUT_NO_WATCH` (in udpWatch) drops the registration, keeps the after-check.

## Left
1. Tests (aio/tests, `name.cone` + `name.out`; run `congo test <name>`; mutants run by hand with `-D`, see
   lapsedeadline.cone's header for the convention). Brief "How to check it":
   - 1,000 sockets each waiting on a read under one group: cancel ends all promptly;
   - same via an ancestor's cancel, and via the group's deadline (TimedOut);
   - a shield stops an ancestor's cancel;
   - a read started after the cancel ends at once;
   - 100,000 reads on 100 connections: print `g.testEntries()`, stays bounded (expect ~100 per side used);
   - also worth pinning: claim moving between two groups on one handle, then cancel each; two concurrent waits on
     one UDP socket under different groups (the watchRecord path); a handle closed and its index reused.
   - Guard so the mutant FAILS rather than hangs (a timeout in the test, e.g. a watchdog sleep that prints and
     exits). Check each blessed line by hand.
2. Micro-benchmark: 1,024 connections reading under one group, reads/s and lock waits, before (origin/master) and
   after. Through `loaded-run.ps1 -LrTimed -LrLane 3336`. Then B1 on Windows at 256 and 1,024, untimed, before and
   after; ceiling = row 1346's probe (Ruminations\row-1346-http-scale-diagnosis-2026-12-08.md). Find the B1 harness
   (row 1346 / row 1213 material; C:\src\zz-row1346\). Don't start the bench VM.
3. Run aio, iocore, cancelgroups, actors, actorhttp, h3driver, httpclient on Windows and Linux (linuxq: push first).
   Suite + test_congo + Cone Congo baseline per protocol. FULL gate (iocore) is the session's.
   No compiler change, so no build: compiler copied to build\x64-release (done).
4. Grep for docs that describe per-record watching (aio.cone header ~line 857/883 mentions UdpWake: still broadly
   true, but reword "(UdpWake, told by cancelgroups...)" to SideWake; iocore comments above endWaiting;
   packages' READMEs). 
5. Merge origin/master, push, PR, result.json outcome "pr".

## Env for runs (PowerShell)
$w='C:\src\cone-wt-3336'; $env:CONEC="$w\build\x64-release\conec.exe"; $env:CONESTD="$w\build\x64-release\conestd.lib";
$env:CONE_DEPS="C:\src\cone\deps"; $env:LIB="C:\libs\SDL3-3.4.16\lib\x64;C:\src\cone\deps\openssl;C:\src\cone\deps\ngtcp2;"+$env:LIB
pwsh -NoProfile -File C:\src\zz-cone-module-tools\loaded-run.ps1 -LrBuild -LrLane 3336 python $w\tools\congo\congo.py test <name>   # in packages\aio

## Notes
- A hook blocks write-mode open() in shell commands: edit with Edit/Write.
- Coding in Cone.md read; no `&mut` references added to signatures beyond `out: &mut List[*OpCore]` on
  `endCancelled`/`endListed`, which copies `endWaiting`'s existing spelling (consider `&uni`: cancelSide uses it).
  List it under "Shared mutable" or change it to &uni.

## Judgement calls so far
- (b) with a fallback to a per-record watch when concurrent waiters on one side have different groups.
- New runtime-internal pub names: cancelgroups.watchHereUp, testEntries; iocore claimWatch, watchedBy,
  endCancelled, onWriteSide, watchSide/watchRecord/watchCovered. No program-facing names.
- 24 more bytes per handle in iocore's table.
- A read with its own deadline (a fresh child group per read) moves the claim each time: it takes the parent's lock
  once per such read, O(1), no walk (such a read already takes the global timer lock to arm).

## Seen, outside the task (not measured)
- Pool jobs (PoolWake) and parked-for-room reads still use `g.watch` with a fresh key: a walk of the group's whole
  registry per job / per park.
