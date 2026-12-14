# Row 1501 handover (lane 4471)
Done: base compiler built (build/x64-release); bench pareach (C:\src\zz-pareach-1501\pareach, built release) and Rust twin (zz-pareach-1501\rs\target\release\pareachrs.exe) built; IR emitted (zz-pareach-1501/ir/pareach.ir), findings in zz-pareach-1501/findings-step2.md:
master's piece loops ALREADY read the captures once at entry and LLVM vectorises map (<2 x double> sqrt) and u64 sum; f64 sum stays scalar (strict FP, as Rust). So fixes (a)(b)(c) look unneeded.
New test test/cases/concurrency/concurrency_parallel_map_sizes (+.out, cases.toml) passes release+debug on master compiler (zz-pareach-1501/test4471c.log). The OOB-index-panic part of the brief's test is NOT written yet.
Next: timed run zz-pareach-1501/run-bench.ps1 (7 rounds x 1/8/24 workers, cone vs rust; log bench-1501.log), then compare map/sum/fill ratios; if within 10% at 1 and 8 workers, report "no fix needed, cause gone"; else find what differs (fill memset?, thread startup) before changing the compiler. Then add OOB panic test, PR.
Tips: use PowerShell tool for loaded-run (bash nests); run.py needs --compile-timeout 300 under load; builds run slow behind gates (5-10 min).
