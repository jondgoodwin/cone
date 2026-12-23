# HANDOVER lane 5913 -> successor (row 1695 remainder, part 5)
Worktree C:/src/cone-wt-5913, branch lane-5913-textfmt3 (from lane 5901's 9a2cb0a75; 5901's commit ab328f30b calendar rfc3339 is in it). Bench dir C:/src/zz-lane5913-bench (ab2.ps1 A=master packages vs B=this worktree, official compiler d284a43bf; t2.ps1 runs congo test calendar/csv/markup/format; test.ps1 <pkg>). Run through loaded-run.ps1 -LrLane 5913 -LrCores 2. Laptop is loaded: A/B ratios only, spreads 20-40%.
## Done (commits after 9a2cb0a75), tests pass: calendar 10/10, csv 6/6, markup 6/6, format 8/8, url 5/5, collections 79/79, language suite typemgmt_nbr_parse + typecheck pass
1. url: resolveRef seeds the merged path inside parseInto (param `pre`, base directory), `finish` removes dot segments in place (dotsInPlace/dotsBytes); `merge` deleted. 7 -> 5 Strings per join. Laptop A/B join 0.985 (noise, unresolved): needs VM figure.
2. core.cone nbrParseInt: <=19 digits loop with no overflow test. Laptop A/B parse_u64_5M 0.77 (noisy).
3. csv Reader.step: fast byte test in the unquoted-field loop; calendar scanDateTime skips the offset conversion when offset is 0. Not measured at all.
## Not done / findings
- csv read-all (Rows = List[List[String]]) and markup tree (public MarkupElement{name:String,attrs,children List[MarkupNode]}, MarkupNode enum by value): allocation per field / per node IS the public shape. Borrowed names, arena nodes, one-buffer records need a public type change: QUESTION for design chat (brief step 3). No ruling yet.
- f64 parse/shortest: already Eisel-Lemire and Ryu-style in conestd/floatfmt.cone; core validates the grammar then cone_parseF64 scans again (double scan). Needs a profile and a stdlib rebuild; not started.
- u64 to text 1.25x: appendUInt already optimised by #2653; not touched. url serialise: appends already word-wise; not touched.
- rfc3339 parse: only the Z shortcut; no profile. DateTime.fromParts + timestampOf is days*ns; a direct path could skip DateTime for the UTC case in parseTimestamp.
## To finish
Push branch, open NEW PR, VM run of the final head (timed request quiet:false via bench-vm-run.ps1 -BvLane 5913 bash C:/src/zz-pkgsweep-1695/vm-job.sh <master hash> <head hash> 7; master = d284a43bf's descendant origin/master base 'd284a43bf'), table with medians and spreads in PR (rows: url join/serialise, csv pull/readall, markup, f64, rfc3339 format/parse, u64 text/parse, httpdate parse), quality pass, result.json with left list.
