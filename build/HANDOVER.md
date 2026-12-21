# HANDOVER row 1308 lane 5219 (worktree C:\src\cone-wt-5219, branch lane5219-fromutf8, base f6f362783)
Brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-1308.md. No design file (brief gives the design).
## Done (all committed, WIP commits; squash is fine)
- core.cone: `pub struct Utf8Error is Error { pub at: usize }`, private `utf8BadAt` (8-bytes-at-a-time ASCII, then strCharWidth), `str.fromUtf8`, `str.utf8Width`.
- collections.cone: `String.fromUtf8`; doc comments of fromBytes/fromList name fromUtf8.
- Tests: packages/core/tests/fromutf8.cone/.out (hand-derived; passes), packages/collections/tests/fromutf8.cone/.out ("9 checks passed"; RFC-table plain check exhaustive 1/2/3-byte + 1M random 4-byte; passes).
- Prove-first: build/proof-master-5219.log (fails Error 1019 on master core); head: build/core-fromutf8-5219-a.log, build/coll-fromutf8-5219-b.log.
- Copies replaced (functions deleted, call sites use `str.fromUtf8(x)` / `str.utf8Width`): env, tarfile, zipfile (uses `(str.fromUtf8(utf) is Ok)` in `&&`: a Result can't be a right operand of &&, error 1561), http, csv, json (reader+writer), toml (writer utf8Length; badUtf8Line -> `lineAt` helper + fromUtf8 in parse), bpetokenize. Left on purpose: logsink utf8Run, decoders, unicode utf8Width(b: u8), etc.
- Docs: doc/manual/lib-string.html (fromUtf8 listed first), doc/manual/safe-trust.html.
- Package tests on head (build/pk-5219-b.log): core 19, collections 79, env 5, tarfile 5, http 8, csv 6, json 20, toml 8, bpetokenize 8 all pass; zipfile did NOT build in that run (1561) - fixed after, not yet re-run.
## Left
1. Re-run build/runpk2.ps1 (zipfile tests + `python test/run.py` compiler suite) through `loaded-run.ps1 -LrLane <N> pwsh -NoProfile -File build\runpk2.ps1`; the queue waits up to 30 min. Run it in background and poll <4 min steps. A run was started as bxk0kugig, log build/pk-5219-c.log, and is lost on handover: check that log, else re-run. Also record a baseline suite count if the log shows a failure.
2. Acceptance 4 benchmarks, timed (`loaded-run.ps1 -LrTimed -LrLane N ...`; exit 76 => checkpoint with timed:true per protocol): files in build/bench: utf8bench.cone (new vs old tarfile check, ASCII + mixed 1MB; run with `congo run --release build\bench\utf8bench.cone` from packages\tarfile or any package folder, with CONEC/CONESTD/CONE_DEPS env set to build\x64-release), utf8bench.rs (rustc -O), csvbench.cone (csv.readAll + json.parse ~1MB; run on head AND on base worktree C:\src\cone-wt-5219-base (detached f6f362783, its own compiler copy in build\x64-release) to show <=3% slower). Bench files are untested (never compiled): fix them as needed. Report table with CPU load.
3. PR (`gh pr create --base master`, body lists public names: str.fromUtf8, String.fromUtf8, str.utf8Width, Utf8Error and `at`; ends with the Claude Code line), merge origin/master first, `git status --ignored test/ packages/`, run C:\src\factory\tools\names-check.ps1 on the worktree, quality-pass.md, result.json (checks table, left: []; maybe note "Not in this job" items dropped).
4. Remove base worktree C:\src\cone-wt-5219-base at the end (`git worktree remove --force`).
## Judgement calls
- Utf8Error written as a struct `is Error` with `toText`; text "the bytes are not UTF-8 at byte N". `utf8Width` returns 0 for at >= len. toml helper named `lineAt`. Used `is Ok` / `!` conversions of Result at call sites rather than a helper fn (grep must show no utf8 helper).
- Reads 8 bytes as eight single-byte loads ORed (no unaligned u64 load primitive found); speed unmeasured yet - if it does not beat the old check, try other shape.
- The official compiler folder C:\src\cone-official\f6f362783 is gone; my copy in build\x64-release is the base compiler (head only changes packages).
