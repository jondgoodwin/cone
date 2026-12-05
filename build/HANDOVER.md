# Lane 3006/3007 handover (row 1008 PR 2). Written by lane 3007 at ~122k context.

Worktree C:/src/cone-wt-3006, branch lane3006-math2, base 131e03ad1. Work is committed (two "wip:" commits). Baseline compiler build in
build/x64-release (base, from before my changes; the compiler source has changed since: rebuild needed). Baseline suite NOT yet run.
Checkpoint: C:/src/zz-lane-checkpoints/lane-3007.md. Result: C:/src/zz-lanes/3007/result.json (outcome checkpoint).

## Done
- f32 ports (CORE-MATH, written but NOT yet tested for values; they all COMPILE under `build/x64-release/conec.exe --output=build/probe packages/conestd/conestd.cone`, 1 s):
  - packages/conestd/math32inv.cone: cone_asinf, cone_acosf, cone_atanf
  - math32exp.cone: cone_exp2f, cone_log2f, cone_log10f
  - math32hyp.cone: cone_sinhf, cone_coshf, cone_tanhf, cone_hypotf, cone_cbrtf
  These .cone files are GENERATED from C:/src/zz-lane3006-src/in/*.in by `python tools/hexconv.py in/X.in OUT.cone` (run in C:/src/zz-lane3006-src; H(..)/F(..) hexfloat literals and `@table` lines read the C arrays from core-math/src/binary32). Edit the .in and regenerate (the committed .cone is the generated output). Python scripts must be written with the Write tool then run (bash hook blocks inline open(...,'w') and sed -i); CRLF repo files: use Edit tool, not PowerShell Replace.
- Compiler (compiler/c/genllvm/genlexpr.c): genlConeMathName now maps Asin Acos Atan Exp2 Log2 Log10 Sinh Cosh Tanh Hypot Cbrt Powi; nargs=2 for Hypot, Powi; genlCallConeMath's powi has an i32 second parameter (not extracted per lane). NOT yet built or tested. The old Hypot/Cbrt genlCallLibm paths stay for wasm/gpu (gpu has its own formula above).
- Judgement calls: tiny-argument fmaf paths replaced: atanf/tanhf |x|<2^-13 return x; sinhf |x|<2^-25 returns x; coshf |x|<2^-24 returns 1; sinh/cosh middle-tiny use m32tFmaf (exact fma emulation, math32trig.cone), hypotf's double fma by Dekker m32a_prodErr (math32aeg.cone), roundeven by (a+2^52)-2^52. All to be verified by the exhaustive 2^32 run against the C source (MSVC /fp:strict build of core-math with __builtin shims) AND mpmath sampling in the tiny regions (C may be fused or not; correct rounding is the judge).

## Left (in order)
1. f64 from musl (C:/src/zz-lane3006-src/musl/src/math): asin, acos (atan = m64_atan exists in math64.cone line 475; cone_atan pub export missing), exp2, log2, log10, sinh, cosh (need expm1 + exp: musl's expm1 and its own exp (scalar path here: cone_exp exists)), tanh, hypot, cbrt. New files math64inv.cone etc; tables with hexconv `@table NAME f64|u64 file cname`. Idioms: see math64.cone (m64_ helpers: m64_scalbn, m64_hiWord, m64_dbl); musl's fma use must be avoided (hypot uses sq() with Dekker split already in musl, no fma; log2/log10 use split by clearing low bits, no fma).
   powi: new `pub fn cone_powi(x: f64, n: i32) f64` and `cone_powif(x: f32, n: i32) f32` in conestd, square-and-multiply (exact to multiplies' rounding; negative n = 1/(x^|n|), as compiler-rt __powidf2: `r=1; recip = n<0; loop: if n&1 r*=a; n/=2; if n==0 break; a*=a; return recip ? 1/r : r`). Use the same for f32 in f32 arithmetic. Run the probe C:/src/zz-lane1249/probe.cone first if wanted.
2. Add all new files to CMakeLists.txt CONESTD_CONE (line ~248) and Conestd.vcxproj (+ .filters: lines 105, 113, 46) — math32inv, math32exp, math32hyp, and the f64 files. (The standalone conec probe compiles the directory without CMake.)
3. Build: `pwsh -NoProfile -File C:\src\zz-cone-module-tools\loaded-run.ps1 -LrBuild -LrLane 3007 build\cone-build.bat` (build\cone-build.bat exists). Then run the suite baseline-vs-after (`python test/run.py --build 2>&1 | Tee-Object build\suite-3007-HHmm.log`), also record baseline on master first if possible.
4. Exhaustive f32 check: C harness (MSVC cl via vcvars64) of core-math functions vs Cone program, all 2^32 inputs per function (hash or diff); f64 accuracy vs mpmath (installed) 10^7 random; hard cases; mutant (change one coefficient, show identity test and accuracy check fail).
5. Extend test/cases/intrinsic/intrinsic_math_bits (.cone, .out; f32 oracle = mpmath 500-bit correct rounding; f64 oracle = musl via MSVC /fp:strict; header describes) with the new functions incl. literal-operand lines (constant folding) and powi.
6. libc.<fn> call-site migration: `git grep -nE "libc\.(asin|acos|atan|exp2|log2|log10|sinh|cosh|tanh|hypot|cbrt)f?\("` (step 0 found none for most), by script keeping widths.
7. Docs: doc/manual/guide-numbers.html (ulp table, bounds, WebAssembly keeps LLVM intrinsic/no conestd; GPU outside), compiler/c/doc/phases/generation.md ("The C library's math", "The CPU never fuses"), compiler/c/doc/nodes/intrinsic.md line ~65.
8. Speed table (loaded-run -LrTimed, 7 rounds), Linux via linuxq, test_congo.py + Cone Congo, PR. Reach = everything (FULL gate; session runs it). Notes for 3D Web: pegasus3d detmath corecheck.cone, row status, W115 re-run.
9. f64 atan2 1.41 ulp stays documented.

## Gotchas
- `git config core.autocrlf` true: C and repo files CRLF; Edit tool works; PowerShell .Replace of multi-line strings does not.
- Cone u32/u64 arithmetic wraps (used deliberately); `x as i32` casts; `n.leadingZeros()`; `f32.from(i32)`, `f64.from(f32)`, `usize.from(u32)` all compile.
