# HANDOVER lane 5871 (row 1664, PR 2631, branch lane-5680-trust-e; worktree C:/src/cone-wt-5859 branch lane-5859-trust-e)
Remote lane-5680-trust-e is at 153a159d9 (examples narrowed; verified: trustmap 0, congo 6 pkgs ok, h3driver ok on Linux).
Local head 8dcfc5501 (NOT pushed) drops header trust on 428 of 703 test `fn` headers that have no site (measured with all test headers stripped: tm3.log, sites-stripped.txt; scripts zz-lanes/5871/hdr.py, unmark2.py). Reason: brief acceptance 4 "whole-function trust only where the function has a site"; printStr etc. are no longer sites on master.
Not covered: async/actor-member/`yields` headers (hdr.py matched only top-level `fn`), left as they were.
NEXT: 1) trustmap run is in progress -> C:/src/zz-lanes/5871/tm4.log (ends DONE rc=0); verify zero non-provable sites in tests/examples of the 7 pkgs (grep sites.txt in build/trustmap, as the earlier check). If sites appear, restore that header.
2) congo test the 7 pkgs on head: pwsh loaded-run.ps1 -LrLane N -LrCores 2 pwsh -File C:/src/zz-lanes/5871/pk.ps1 (6 pkgs) and io.ps1 (iocore); h3driver via linuxq "<head>|h3driver" after pushing.
3) git push origin HEAD:lane-5680-trust-e; edit PR 2631 body (zz-lanes/5871/body.md has the text; add the 428 headers line, 942->514 header count); result.json: update checks with new logs, drop the `left` entry about test headers.
Quality-pass asks: re-run check-asks.
