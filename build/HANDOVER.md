# Row 1502 handover (lane 4850), no code change yet; worktree C:\src\cone-wt-4850, branch lane4850-json-typed at master e9274d82d

## Baseline, Linux VM (cone-bench), master e9274d82d, 66,000 records, core 15, median of 9 interleaved rounds, VM load ~1.3 (own run)
| phase | cone-sys | rust-sys | ratio | cone-cn | rust-mi | ratio |
|---|---|---|---|---|---|---|
| typed write ms | 62.7 | 34.5 | 1.82 | 66.4 | 29.2 | 2.27 |
| typed read ms | 154.0 | 100.8 | 1.53 | 148.0 | 75.9 | 1.95 |
Allocations (count run): write 2 allocs + 21 grows (serde 1 + 17), 508 bytes/rec output; read 578,601 allocs (8.77/rec) on BOTH sides, 84.1 MB vs serde 64.5 MB (1274 vs 978 bytes/rec). Output hash equal on all arms (4456127274707819359 in count mode). Tree parse: Cone 191 ms vs serde Value 277 (Cone ahead). Raw: C:\src\zz-jsontyped-1502\vmres\res\ (time-base.log/json, count-base.json), perf tops top1.txt (write) top2.txt (read).
Spread: 5-10% per arm at 9 rounds (cn arm 10% on read).

## Profile (perf cpu-clock, dwarf, on VM)
WRITE: String.appendBytes 25.7% (about 5.6M calls, ~3 ns each: 3 calls per key/string = open, text, close), Writer.quotedWith (inlined appendQuoted) 24.8% (byte loop table lookup; about half the scanned bytes are constant key names), appendDecimal 11.4%, lead 5.9, key 5.4, utf8Length 3.6.
READ: JsonDeserializer.pull 15.7% (Reader.next returns Result[Event,JsonError] then re-wrapped as Result[Event,DataError]; JsonError holds a String), Reader.readString 9, Reader.step 6, fromJson[List[Rec]] 5, appendBytes 4.5, scanNumber 4.2, matchField 4.2, String.deserialize 3.4, glibc malloc/free ~10, numberMagnitude 2.4.

## Tried (reverted, no gain)
exp1: String.appendBytes fast path up to 32 bytes with overlapping word moves + json appendRun passing whole run: write 62.6 vs 62.7: no change. So call overhead is not the lever alone.

## Ideas not tried (estimates, unmeasured)
- write: compose key text (open+name+close) in one stack buffer and one appendBytes (saves 2 of 3 calls per key and short string); appendDecimal two digits per step; cache "plain key" (but pointer identity is unsafe for non-literal keys). Estimated total 62.7 -> ~50; within 10% of serde (38 ms) probably needs a staged writer buffer (design change).
- read: avoid the double Result wrap in pull (return Event with the failure kept in the reader and only built on error); matchField compares all names linearly with FieldNames.at(i) calls.

## How to continue (VM method)
Lock: `LINUXLOCK_DIR=C:/src/zz-cone-module-tools/benchvm.lock bash C:/src/zz-cone-module-tools/linuxlock.sh take lane<N> 90 120` in a background command with timeout 7200000 (a default background command is killed at 10 min; lane 4848 held the VM for 1.5 h), then `az vm start -g rg-cone-bench -n cone-bench`. VM has ~/j1502 (bin/{rust-sys,rust-mi,cone-base-*}, drive.py, setup.sh, rustb.sh, jl.cone) and ~/c4850 (git worktree at e9274d82d with its own built conec, build/x64-release). `bash C:/src/zz-jsontyped-1502/sync.sh <label> <rounds>` copies json/collections/core files from C:\src\cone-wt-4850 to ~/c4850, builds sys+cn arms, runs count + time (cone-sys vs rust-sys, cone-cn vs rust-mi). IP 40.117.135.22, key ~/.ssh/id_ed25519_azure_jondgoodwin, user cone. At the end: az vm deallocate, release lock, log hours in Incubator\Cloud\CLOUD.md (session 18 already logged for this lane; add a Session 19 line).
Then json tests green (`congo test` in packages/json, through loaded-run.ps1 -LrLane), byte-identical output (hash above), one commit per cause with its re-measure, PR table before/after per commit. Hooks block `sed -i` and python write-mode open in Bash: use the Edit/Write tools.
