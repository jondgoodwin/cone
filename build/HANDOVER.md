# Lane 3011 (row 1211) handover

Brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-1211.md. Protocol: cone-agent-protocol.md (result file: C:/src/zz-lanes/3011/result.json).
Worktree C:\src\cone-wt-3011, branch lane-3011-latency, base master 131e03ad1 (conec copied, no compiler change). Scratch: C:\src\zz-lat3011.

## Done
- Part A example `packages/stages/examples/piecelatency.cone` (committed cb49c41a3). Compiles, runs, digest ok on all arms.
  Args: `<old|new|gen> <gz|raw> <pieces> <MB/s, 0=unpaced> [n] [delayMs]`. One output line:
  `... | lat p50 p99 max over10ms | late p50 p99 max over10ms | first <us> us | MB/s X | ok` (microseconds).
  Latency = tap-stage stamp minus SCHEDULED send (base = accept time + k*interval); `late` = actual write call minus scheduled.
  First 20 pieces are warm-up, excluded. Tap = pass-through Transform between hash and file, in all arms (old: TransformStage, new: TransformPass, gen: transformed).
  Per-piece gzip members (Deflater has no sync flush; judgement call). Piece = 64 KiB plaintext, wire piece smaller (gz); 32 distinct pieces cycled.
  "old" = adapters (GenSource/TransformStage/HashStage) and "new" = TransformPass/HashPass/FileTo, both from today's master 131e03ad1 in the same program (not batch 1's f4b535af0 tree).
- Delay check works: `new gz 3000 40 2 30` -> p99 lat 30 ms, over10ms 221 vs `new gz 3000 40` p99 3.9 ms, over10ms 10. (every 250th piece held 30 ms after its scheduled time; also gen n=2: p99 114 ms.)
- Unpaced capacity (8000 pieces, 2 passes, MB/s, plain bytes; Windows, loaded-run -LrBuild so not timed): gz: old 843/854, new 758/851, gen n=0 373/454, n=1 731/553, n=2 788/885, n=4 903/907;
  raw: old 1219/861, new 781/1026, gen n=0 791/721, n=1 951/1308, n=2 1020/1155, n=4 1289/960. Slowest = gen gz n=0 (~400). Plan: rates 40, 200, 360 MB/s (10/50/90 % of 400), 6000 pieces/row.
  Windows timer looks about 1 ms not 15.6 (late p50 ~0.6 ms at 40 MB/s); verify in timed run.
- Part B example `packages/h3driver/examples/latreq.cone` WRITTEN, NOT YET COMPILED SUCCESSFULLY (first compile hit name clash cstr -> renamed argText; fix not yet rebuilt/uncommitted).
  Args: `<h1|h2|h3> <per second, 0=one at a time> <requests> <certs dir> [delayMs]`; certs dir e.g. C:/src/cone-wt-3011/packages/tls/tests/certs/ (needs server.pem, server.key, ca.pem).
  Design: one Loop, client + server drivers (httpconn for h1/h2 cleartext, h2 by prior knowledge both sides; h3driver as latbench), request = GET with ~1 KiB query URL, answer 1 KiB; open-loop schedule (request k asked at start+k/rate, several at once if behind), latency = event timing.ended minus scheduled; late = ask time minus scheduled.

## Left
1. Run piece compile: `pwsh -NoProfile -File C:/src/zz-cone-module-tools/loaded-run.ps1 -LrBuild -LrLane 3011 pwsh -NoProfile -File C:/src/zz-lat3011/run1.ps1 packages/h3driver/examples/latreq.cone h1 1000 3000 <certs dir>` (run1.ps1 wraps vcvars + LIB/CONE_DEPS + congo run --release). Fix compile errors, check h1/h2/h3 each give bad 0; do the delay check (delayMs arg); find max rate with rate 0 per protocol; choose 1000/s and 10000/s (or lower). Commit.
2. Write round scripts in C:\src\zz-lat3011 (model: C:\src\zz-lane1675\round.ps1/batch1.ps1/summarize.ps1): one round = A: 12 rows (old,new,gen n=0,1,2,4 x gz,raw) x rates 40,200,360 with 6000 pieces, rotated per round; B: h1,h2,h3 x two rates; prints one line each with CPU load (`[cpu a/b %]`). 5 Windows rounds each its own `loaded-run.ps1 -LrTimed -LrLane 3011` window (<60 min each), alternated order; summary script giving median/min-max over rounds of p50/p99/max/over10ms/late/first per row. Round est. ~6-8 min.
   Could use timed-request.json (outcome checkpoint, timed true) if a successor should wait for the dispatcher's quiet window; else run via loaded-run -LrTimed directly.
3. Linux (3 rounds): commit+push branch (git push origin lane-3011-latency), upload as lane 1675's linux-build.sh does (git archive over ssh to ubuntu@40.87.21.70, key ~/.ssh/id_ed25519_azure_jondgoodwin, build conec with cmake under caps) and run through linuxlock.sh (take exclusive for timed), caps `systemd-run --user --scope -q -p MemoryMax=1200M -p MemorySwapMax=0 nice -n 19 ionice -c3`; report the server's load average. Scripts to copy: C:\src\zz-lane1675\linux-run.sh, linux-remote.sh, linux-build.sh. Rates on Linux: derive from Linux's own slowest throughput (run cap.ps1-like unpaced first); certs path for latreq on Linux = repo packages/tls/tests/certs/.
4. Results report (a .md in Incubator\Cone\Ruminations, e.g. aio-latency-results-2026-12-05.md): tables p50/p99/max/over10ms per version, rate, protocol; MB/s used; pacer lateness beside each; first-piece latency; delay-check row; CPU load; overlap statement; answers to: does run-ahead cost latency at low rates; do generators add latency vs old; how much of Windows p99 is the send timer (compare late vs lat). Then PR (examples only, no gate beyond suite? brief: "test-only gate if an example lands") or report-only per dispatcher; result.json outcome pr or report.

## Judgement calls so far
- Per-piece gzip members instead of sync flush (Deflater lacks it; header says "left out"). Piece = 64 KiB of plaintext; the wire piece is smaller.
- A tap stage (pass-through) sits between hash and file in every arm to stamp the byte count; adds one stage to all.
- Versions are old/new adapters from today's master plus gen n, not batch 1's f4b535af0 tree.
- Part B: new example latreq.cone (one file for all three protocols) beside latbench, which is unchanged. "1 KiB request" = ~1 KiB URL query.
