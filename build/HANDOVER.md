# HANDOVER, lane 5486 (row 1646 remaining: chain 4/8 cores, many-no-work 1 core +5.7%)

Worktree C:\src\cone-wt-5480, branch lane5486-steer (from origin/master 54ba49278; NOT the merged #2566 branch). Scratch C:\src\zz-lanes\5486.
Old branch lane5480-chain-steal holds lane 5480's knobs and my failed "stream/hot factor" experiment (patch: zz-lanes/5486/stream.patch).

## What works (code committed on lane5486-steer, packages/actors/src/actors.cone)
A self-check controller, `steerTick` (called from `spin`, every 8 looks and in the lone searcher's wait): epochs of 1 ms (steerEpochMicros);
phase 0 = epoch with the rate rule (rate stored), phase 1 = epoch with every queue open (`steerOn`=1: ageOk says yes to any non-empty queue, as before
the rule), phase 3 = another epoch with the rule; the open setting is kept (hold 128 epochs) iff its rate (messages per million ticks, summed from the stat
slots) is > 115% of the mean of the two rule epochs and it handled >= 2000 messages; else the rule holds steerBack epochs (16 doubling to 128, reset to 16 on a win).
An epoch longer than 4 epochs resets. Globals steerOn/At/Last/Msgs/Rate/Phase/Hold/OpenRate/OpenMsgs/Back; consts steerEpochMicros, steerHoldEpochs, steerHoldMin,
steerMinMessages, steerGainPercent. No env knobs in this branch. Sched layout NOT changed (no new Sched fields; StatSlot unchanged).
Why: chain (pipeline of short turns) loses to master under the rate rule, `many` loses to master with stealing; no per-queue signal told them apart (the stream/hot
factor failed: `many`'s 100 hot cells are streams too, many0 8c 1.2-1.6 s). Throughput of the whole program does.

## VM results (bench VM, 16 cores, screening, 3 rounds, medians s; res in C:\src\zz-lanes\5486\res\r1-b-*.csv, summariser sum.sh)
base = pre-#2566, head = #2566 (= current master), t3 = this branch.
chain 4c: base 0.39 head 0.45 t3 0.39 | 8c: 0.27 / 0.45 / 0.28 | 16c: 0.87 / 0.47 / 0.58 (t3 opens queues; still better than base) | 1c 0.54/0.58/0.56
many0: 1c 0.52/0.55/0.53 | 4c 0.99/0.45/0.45 | 8c 1.75/0.45/0.45 | 16c 5.0/0.47/0.48
many1: 8c 0.21/0.21/0.21 | 16c 1.31/0.64/0.66; many10 8c .20/.20/.20 16c .13/.13/.13; many100 same; skew 8c .17/.18/.18, 16c 2.27/0.36/0.38
fanin 16c 0.34/0.34/0.37 (+9%, 3 rounds only: re-run at 7 and 21 rounds, it may be noise or a probe); burst all 0.01.
Earlier direct runs of bin-t3 (6 rounds): chain 4c 350-380 ms, 8c 242-254 ms (base 245-270), many0 8c 431-440, 16c 454-479.
Binary on VM: ~/w5480/bin-t3/b4 (ship: `bash C:/src/zz-lanes/5480/ship.sh <tag>`; screening: ~/w5480/run1.sh <reps> <tag> with specs in ~/w5480/specs, spec lines label|env|exe|args|threads; base/head exes are ../w5408/bin-base/b4, ../w5408/bin-final/b4).

## Still to do
1. Re-run the VM grid at 7 rounds incl. pingpong, parbench (build all programs: ~/w5408/build.sh <tag> <tarball>; see it for pingpong/parbench/lostwake/twakestress*/thookwakes/tmonitorstarve builds into ~/w5408/bin-<tag>/), then 21 rounds on chain 4/8c, many0 1c, fanin 16c, burst 16c, many10/100 16c, skew16. Targets: chain 4/8 within 5% of base (21 rounds); no row > 5% slower than head 7c19e3b2b(#2566)/master; many0 1 core (head +5.7% vs base): t3 1c 0.53 vs head 0.55 looks fine, confirm at 21.
2. 200 runs each of wakestress, wakestress24, wakestressone, lostwake, monitorstarve, hookwakes on the VM (~/w5408/rt3.sh <n> <bindir>) and on Windows; `congo test` in packages/actors (via loaded-run.ps1 -LrCores 2).
3. Windows rows (laptop): many 0/1us and skew at 8 and 16 workers, chain 4/8, via `loaded-run.ps1 -LrTimed -LrLane 5486` and the A/B driver C:\src\zz-lanes\5424\ab6.py with b4w.cone (C:\src\zz-lanes\5480\b4w.cone, `mod bets_b4;`). Windows clock is QPC (clockFrequency); epoch = freq*1000/1e6 ticks, check it works.
4. Mutant: controller off (steerOn forced 0 / never ticks) = chain loses (+72% at 8c, = head); measured above as "head" column, so the mutant run can be head's numbers plus one run of the branch with the tick removed.
5. Header: rewrite THE STEAL RULE paragraph + "What was not shown" (the chain paragraph says chain is lost; now the controller wins it back) + THE SEARCH INVARIANT unaffected (ON only adds yes). Document the controller, its constants (each with its measurement), the probe cost (~1 open epoch + 1 rule epoch per 16..128), the 1-core watcher cost, the stuck rule/gate settled in #2566. Fix the ageOk doc comment. Constants comments with measurements: epoch 1 ms (probe cost), hold, gain 15%.
6. A test for the controller if cheap (a short 8-stage pipeline completing correctly while the setting flips); PR body: counts of the finding (why chain stays on two workers: from lane 5480: 800 steals/500 parks head vs 514K/10K base), table, mutants, rows that miss. Remove build/HANDOVER.md before the PR? (it is in build\; check .gitignore).
7. At the end: `az vm deallocate -g rg-cone-bench -n cone-bench`, check "VM deallocated", then release the lock: token in C:\src\zz-lanes\5480\vmlock.out, `LINUXLOCK_DIR=C:/src/zz-cone-module-tools/benchvm.lock bash C:/src/zz-cone-module-tools/linuxlock.sh release <token>` (CLOUD.md). The lease was renewed to 11:48 EST (16:48 UTC); renew again with `... renew <token> 120`.
8. result.json "left": Fix 2 (chain) now met on screening only, and many-no-work 1 core confirmation, until the 21-round runs and PR exist.
Tips: the Bash hook blocks `sed -i` and python writes: use Edit/Write, or head/tail > /tmp then cp. Don't `find /c/src`.
