# HANDOVER, lane 5403 (row 1646, fixes to PR #2566), first agent. Worktree C:\src\cone-wt-5384, branch lane5384-steal-rule, head 7c19e3b2b + this note. No actors code changed in the branch yet.
Brief: Briefs\row-steal-rule-build.md, last section "Fixes to PR #2566". Checkpoint: C:\src\zz-lane-checkpoints\lane-5403.md. Scratch: C:\src\zz-lanes\5403 (res\ = scripts and results; inst\ = instrumented copy of the actors package, now holding the sustained-backlog experiment; instb\ = instrumented master).

## Fix 1 DONE: the chain finding (VM, `chain 8 1000000 8`, 8 cores, instrumented: Header.lastw, counters migs / wakeAway / wakeAll in StatSlot; results `C:\src\zz-lanes\5403\res\c1.csv` and `.log`, and `e2.csv.log`)
| 8 cores | steals | turns on a worker other than the actor's last | wakes queued on another worker than the actor's last / all wakes | wall | CPU |
|---|---|---|---|---|---|
| master 87b4555e9 | 514k | 1.09M of 1.38M turns | 1.07M / 1.27M (84%) | 0.27 | 1.85 |
| head | 0.8k | 6.5k of 1.32M | 5.8k / 1.32M (0.4%) | 0.43 | 0.85 |
Finding: the guess (a steal pays once because a wake pulls the actor back) is REFUTED. In master the wakes go to the waker's queue, so a stolen actor's stream follows its thief and the stages keep spreading (2 actors per steal, 514k steals). In head after the first split the actors stay (0.4% of wakes away), no queue is ever "worth" a steal (about 15 actors at 0.7 us a turn = 10 us against the 24 us cost), so the 72 actors stay on two workers (CPU 0.85 s over 0.43 s). So (b) (wake back to the last worker) would change nothing in head: it does not apply.

## Fix 2 tried, (a) FAILS (VM 3 rounds, `e2.csv`, `e3.csv`; the code is in inst\packages\actors\src\actors.cone: `sustained`, `notBusy`, Worker.obsBusy/obsSeen in gap7, consts susTake/susOn)
Sustained backlog = queue seen non-empty at every look for a window (200 us; 50 us in sus50), then a thief may take (1 actor: sus1, half: sush). Wall, seconds, medians:
| row | master | head | sus1 (200 us, take 1) | sush (200 us, half) | sus50 (50 us, half) |
|---|---|---|---|---|---|
| chain 4 cores | 0.38 | 0.44 | 0.50 | 0.50 | 0.53 |
| chain 8 cores | 0.28 | 0.45 | 0.49 | 0.49 | 0.50 |
| many 0 us, 8 | 1.71 | 0.44 | 0.58 | 0.54 | 0.68 |
| many 0 us, 16 | 4.98 | 0.46 | 1.44 | 1.40 | 2.28 |
Chain gets slower (more steals: 12k, migrations 223k, parks 10k, CPU 1.1) and many 0 us loses 3x. Cost constant instead (rate rule only, no sustained): cost 6 us: chain 4/8 0.49/0.47, many0 8/16 1.01/2.46; cost 12 us: chain 0.44/0.43 (no change), many0 16 2.38. So no setting of cost or sustained recovers chain; the 24 us cost is needed for many0 at 16 (12 us gives 2.38 s).
Open question I did not answer: why master's chain with 510k steals is fast (0.27) while head with 12k to 53k steals is slower than head with 800. The lone searcher, the window and the gate are not tried one by one on chain. Next probe: build mutants of head (window off, gate off, lone searcher off) and run `chain` at 4/8 to see which machinery, if any, holds chain at two workers; the VM scripts are `res\bi.sh` (build a tarball's b4 into ~/w5403/bin-<tag>), `res\mx2.sh` (rounds), spec files `res\e*.txt`, b4i.cone (b4 with the chain's stats printed; it needs the instrumented package: for a clean build use b4.cone from `C:\src\zz-lanes\5351\res`). summ.py needs `C:\Python313\python -I`.
If no mutant gets chain within 5% at 4 and 8 cores, brief step 2 says: stop and put the best numbers in the PR (the table above, and head's chain 0.43/0.43, master 0.36/0.25).

## Not started
- Fix 3: the long-turn test (header's case 3): one actor in a 20 ms turn, 100 actors queued behind it on that worker, 4 workers; fails if the 100 have not all run within 5 ms of the turn's start. Write it in packages/actors/tests/ (register as the others are; see tests/stopduring.cone or hookwakes.cone for style), run it with the stuck rule off: in ageOk drop `if hd == h0 { return dt >= bound; }` (then 0 heads moved = infinite rate, so after the gate's quarter bound = 12.5 us the queue is taken; I expect it passes and the stuck rule goes, with `stealStuckMicros` kept only as the bound for the gate/slide, and its header lines).
- Fix 4: the gate: find a row or test that loses with `if hd - h0 < stealGateHeads && dt < bound / 4u64 {return false;}` removed (the earlier mutant said none: many 0/1 us unchanged); if none, remove it and `stealGateHeads`.
- Fix 5: full VM grid on the final head (7 rounds, 21 on rows that miss; harness `C:\src\zz-lanes\5387\res` grid.sh/mx2.sh/hg*.txt, build.sh builds everything for a tag; VM dir ~/w5387 has b4.cone, bin-base for master), Windows rows (`C:\src\zz-lanes\5391\ab2.py`, loaded-run -LrTimed; was run once, the PR body has the table), the 200-run tests (`rt3.sh` on the VM, `C:\src\zz-lanes\5387\res\rt200.py` on Windows), header (THE STEAL RULE, "What was not shown", Room left) and PR description.
- Whatever is removed or changed: the PR body (build\PR-body.md may be stale; the live body is `gh pr view 2566`).

## VM state
Deallocated and lock released at the end of this lane (the lane took it at 04:30, token in `C:\src\zz-lanes\5403\vmlock.out`). ~/w5403 on the VM holds the builds (bin-base, bin-head, bin-sus1, bin-sush, bin-sus50, bin-cost6, bin-cost12) and csvs; ~/cone/packages/actors there is restored with git checkout (the build scripts swap a tarball in again). The CLOUD.md line for this session (Session 42) is written.
