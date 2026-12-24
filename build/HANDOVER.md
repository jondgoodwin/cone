# HANDOVER, row 1600, lane 6104 (24 Dec)

Brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-trait-keeps-borrow.md. Branch lane-6104-trait-borrow-tie (base master 184ebaa09 = official compiler C:\src\cone-official\184ebaa09).
The compiler change is a PROTOTYPE in a WIP commit. It holds temporary code that must go before any PR:
`getenv("TRACE1600")` prints and the `MEASURE6104` / `CONE_SKIPTRAIT` block, all in compiler/c/ir/flowpath.c (pwPartsStore).

## Tools in build/ (git-ignored, stay in the worktree)
- cone-build.bat. Run: `loaded-run.ps1 -LrBuild -LrLane <N> -LrCores 2 build/cone-build.bat` (about 1 min).
  Don't write .bat or .ps1 files with printf: the backslashes are eaten.
- probe.ps1 [-Files "a;b"] [-Conec <exe>]: compiles build/p/*.cone, one line per diagnostic (default = master compiler).
- one2.ps1 -F <name>: full diagnostic text of one probe, with the branch compiler.
- build/probes-6104-master.log: master run of the first probes (the "fails on master" proof: brief, p_sinkdirect,
  p_sinkfreed, p_sinklocalfreed, q_fn, q_uni all ACCEPTED). The suite tests are NOT written or registered yet.

## Probes (build/p): master results
Refused on master (right): brief generic form, p_directK, p_sinklocalplain, q_fnplain, q_generic, g_count2, c_uni, c_sinkfreed
(concrete forms). Accepted (right): count, g_count, g_buf, c_emit, c_uni_dead, q_okcopy, t_buflocal. Accepted (the bug):
brief traitref, p_sinkdirect, p_sinkfreed, p_sinklocalfreed, q_fn, q_uni.

## What the prototype does
1. itype.c: new itypeIsOpenObject (trait struct or FnSig); itypeMayHoldStoredBorrow says yes for it;
   itypeWritableBorrowDepth(writable borrowed VirtRefTag) = 2; CarriesWritableBorrow counts a writable VirtRefTag.
   (itypeIsOpenObject needs a declaration in itype.h.)
2. flowpath.c: pwBehind(arg) = the concrete pointee where this function shows it (a cast from a concrete ref, or an
   immutable local bound to one); then storedin and depth are that type's, as for `&mut Concrete`.

## Results with the prototype (CONE_SKIPTRAIT=Deserializer)
All wrong programs refused EXCEPT p_sinkfreed. brief, sink*, q_fn: 1168. q_uni: 1085 "would outlive the value it points
to" (a Uni[Trait] object; concrete c_uni says 1168). count, q_okcopy, concrete/generic forms: unchanged.
t_buflocal: the `&<mut` locals are accepted; `var u: Uni[Writer] = Uni[Buf](..)` then `u.put(t.view())` is refused (1085),
concrete accepted: pwBehind gives up on a `var` even if never assigned (consider an "is it ever assigned" test).

## THE BIG FINDING (likely stop-and-report to design chat)
Without the skip, the prototype refuses CORE LIBRARY code, so nearly every program fails:
packages/collections/src/collections.cone:2246  `match d.readTextInto(&uni out.textOut()) {` with
`d: &<uni Deserializer` (1085 and 1168 on the temporary). `Deserializer.readTextInto(self: &uni, out: &uni TextOut)`
names no lifetime, so under the rule an implementer may keep `out` (a struct holding `&uni TextOut` could), and a body
handed the trait reference cannot prove otherwise ("prove or refuse"). No real implementer keeps it (json, compact x2,
core's one). The concrete and generic forms are accepted, so the brief calls this a fault. Binding the temporary to a
local does not help (still a local lent to a call that may keep it). The only ways out look like naming a lifetime on
the trait method (`out: &'t uni TextOut`, a signature change the brief rules out) or a rule change. Brief: "If the fault
can't be closed without changing a lifetime rule, stop and report the program that shows it: that goes to Jon".

## Next steps
1. Measure the whole footprint before reporting: suite (`python test/run.py --build`), `congo test` in packages/,
   pegasus3d `congo check` (C:\src\cone-wt-4770\build\pgall.ps1 shows how), with CONE_SKIPTRAIT=Deserializer, to count
   the other refusals of the same kind (writers, serializers, visitors with a local lent to a `&<mut` method).
   For each: does the callee really keep it? Then minimize the shortest program for design chat.
2. p_sinkfreed still accepted: in `Ed.give`, the call `m(text.view())` with `m: &uni M` (M captures `s: &<mut Sink`)
   gets depth 0 on the receiver although itypeCarriesBorrow(M) and itypeWritableBorrowDepth(M) are yes. Suspect the
   read-only-parameter reduction in pwStoreDepth (the closure's `self: &`), which asks itypeMayMutateShared(M)
   (VirtRefTag should answer 1 by its default case, so check this by trace), or the walk of the instance. The concrete
   c_sinkfreed gets depth 3 there.
3. Not yet checked: a body handed `s: &<mut Sink, t: &'t str` (named apart) should be refused (lifePointee returns the
   virtref type itself for VirtRefTag, so loanCallerPlace may already do it); WarnLifetimeTie (3009) must not appear
   where the concrete form gives none (pwTieWarn, `itypeWritableBorrowDepth(pt, 3) > 0` now true for `&<mut Trait`);
   a struct field holding `Uni[Trait]` / `&<mut Trait`.
4. Then: tests in test/cases/lifetime (+ cases.toml), design doc "Lifetimes: one invariant", doc/manual/mem-lifetimes.html
   "Implementing a trait".

## Judgement calls so far
- "Concrete type in view" is syntactic (a conversion at the argument, or an immutable local), not read from the loans,
  because a loan's site need not be the object the reference points at.
- A read-only `&<Trait` is left as `&Concrete` is (no store through it).

## From the quality check of d534e616a (C:\src\zz-lanes\6104\asks.json): fix before a PR
- One home: flowpath.c (~3301) computes the depth for `behind` with its own formula beside pwStoreDepth. Fold it into
  pwStoreDepth / itypeWritableBorrowDepth.
- Remove the TRACE1600 prints and the CONE_SKIPTRAIT block (flowpath.c ~3304-3312, ~3417).
- Comments stale or displaced: itype.c ~133 and ~194-199, flowpath.c ~3234 (that forward declaration is also redundant).
- itypeIsOpenObject needs its declaration (or make it static). itypeWritableBorrowDepth's VirtRefTag answer of 2 can
  exceed `most`.
- Still wanted by the brief and not started: the `&uni` / `&<uni` variant of each probe.
- build/HANDOVER.md is force-added: `git rm --cached` it before the PR.
