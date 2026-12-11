# Lane 3910 handover (row 1343)
Worktree C:\src\cone-wt-3910, branch lane3910-small-items, base d72b57910. Runner: `pwsh -NoProfile -File build/pt.ps1 <pkg> [test]` (runs congo test through loaded-run, log in build\).
Edit files with the Edit/Write tools (a hook blocks in-place shell edits and python writes).

DONE and committed (each tested; package tests pass):
1. stdinput.nextLine, in stdinput (actors imports no stdinput, so no cycle). Test stdinput/tests/nextline.cone. Not tested: a read pending at shutdown. waitQuiet does not wait for the pending read (the test waits on flags). The "ticker runs while the read waits" case is weak (reads from a file answer at once).
2. httpclient Request.reuse + noReuse(); core connDone(pc,f,keep) retires politely when !keep (HTTP/1 only; h2 ignores it). Test: a section in httpclient/tests/retry.cone (68 -> 78 checks).
3. aio IoLimits.both(group, deadline). Test aio/tests/both.cone.
5. deflate Deflater.makeWindow(format, level, windowBits 9..15) (head List[u32] and prev List[u16] of 1<<wbits, mask wm threaded through the matcher; zlib header CINFO; slide uses the window) and Inflater.setUnlimited(). Test deflate/tests/window.cone (38 checks); all 21 deflate tests pass (byte-identity ones included). Table memory per Deflater: wbits 15 = 192 KiB (4+2 B x 32768), wbits 9 = 3 KiB (computed from the code, not measured with a tool).
6. fs.rename via MoveFileExW(REPLACE_EXISTING) on Windows (renameWindows). fs/tests/files.cone changed (76 -> 81 checks); fs 12/12 and logsink 5/5 pass. No in-repo caller relied on the Windows refusal (logsink rotate removes then renames; its held-file test still passes).

LEFT:
- Item 7: http.acceptsEncoding (packages/http/src/fields.cone, near listHas line 83), format.hexBytes / parseHexBytes (packages/format/src/format.cone near hex ~452), Url.queryValue + url.queryPairs (packages/url/src/url.cone). Tests as in the brief.
- Docs: a one-line manual entry with example per new public name in doc/manual/library.html (stdinput.nextLine, Request.noReuse, IoLimits.both, Deflater.makeWindow, Inflater.setUnlimited, the fs.rename change, item 7 names): none written yet. The header comment of fs/tests/files.cone (line ~13) still says Windows refuses rename onto a file: update.
- Before/after line counts per item (brief asks): estimate only.
- Linux runs (linuxq) of the new tests: not done (needs a push first).
- Finishing: merge origin/master, rerun touched packages (stdinput, httpclient, aio, deflate, fs, logsink, http, format, url), `git status --ignored packages/`, push, PR (one PR is fine; brief allows one per item), report.
- Judgement calls so far: nextLine placed in stdinput; h2 ignores noReuse; makeWindow clamps a window outside 9..15; a small setLimit stops at a match boundary (999751 of 1000000 seen) while the 1 GiB cap gave exactly 1 GiB.
- Prove-first: the tests fail on master by construction (the new names do not exist; fs test's old Windows branch expected refusal). No master log saved.
- Items 4 (moved to row 1384), 19-21 are out of scope per the brief.
