How to find out what this compiler actually does, rather than what it looks like
it does. Every claim in these notes marked *measured* was produced this way.

Use this when a design note says something you cannot confirm by reading, when
you need to know whether a code path runs at all, or when a change's effect is
not visible in the diagnostics.

## Principles — [derived]

**The source code is the truth for current behaviour; a note is not.** ▸
**Forbids** citing a design note as evidence about what the compiler does. A
note explains and states the aim, and the whole `[planned]` / `[differs]`
vocabulary exists because the two can legitimately disagree.

**A claim marked *measured* was produced by running the compiler, never by
reading it.** ▸ **Settles** what the mark means and **forbids** promoting a
careful reading to a measurement. A note that says *read from source* is
reporting its own confidence, and that is load-bearing rather than a hedge.

**Unreachable paths stay unproven, and say so.** ▸ **Forbids** asserting on the
strength of the code alone that a branch never runs.

## The technique

**Instrument the thing under test to report instead of act, compile every
corpus source, and read what comes out.**

```bash
for f in $(find test/cases -name "*.cone"); do
  ./build/x64-release/conec.exe -o build/probe "$f" 2>&1 | grep "^PROBE"
done
```

**Silence is the result you want when the claim is "nothing does this".** That
is the shape most worth measuring, because reading cannot establish a negative.
The kinds of thing it catches: a clone function carrying analysis marks into its
copy, a walk leaking a scope counter on one of its exits, a dispatch arm that
fires nowhere in the corpus at all, and a release that never happens.

For a question about *order* — which declaration is analyzed when, and from
where — print declaration-level entry to `inodeNameRes` and `inodeTypeCheck`,
including its early return when the work is already done, plus the `blockFlow`
call in `fnDclTypeCheck`.

For "is this arm reachable?", put a `fprintf(stderr, ...)` in it, rebuild, and
compile against it — the suite first, then sources written to try to get there.
**Never an `assert`**: `NDEBUG` compiles it out of the Release build, which is
the only build the runner uses. This is how the audit of the twenty-two
"unreachable" sites found the three a source actually reaches; reading the code
had not found them.

For the inverse question — "does the report still look right when it fires?" —
there is nothing to run. `ErrorUnreachable` is the one diagnostic that
deliberately has no scenario, because a source that provoked it would be a bug
report rather than a test case, so nothing in the corpus exercises its reporting
path. Provoke it by hand: put a line *ahead of* the switch in a function that is
reached constantly, intercepting a tag that certainly arrives.

```c
// temporary, ahead of _genlType's switch
if (typ->tag == FloatNbrTag) errorUnreachable(typ, "provoked");
```

Rebuild, compile anything, and check all four parts: the code, the source
position, the "as instantiated by" trace where the site is reached inside a
generic expansion, and exit 6. Pick a tag the switch already handles — the point
is to fire from somewhere real source reaches, not to find a gap.

**Then take the line out.** A probe of this shape is a compile error on any
branch where `errorUnreachable` is not yet declared, so one left behind breaks
the build for whoever picks that tree up next, and looks like deliberate work
rather than a leftover.

## Reading what the compiler produced

| Flag | Writes | Use it for |
| --- | --- | --- |
| `--ir` | a Cone IR/AST dump, written to `<srcname>.ast` — `inodePrint` names it after the source compiled, not after the empty `init` pseudo-source the program node's own lexer points at | what a phase built or lowered a construct into |
| `--sanitize=address\|thread\|leak` | no file; adds `sanitize_address` (`thread`: `sanitize_thread`) to every function the module defines, before `.preir` is written, and runs that sanitizer's pass at the end of the pipeline, so the loads and stores in Cone code are checked (`.ir` shows the checks); `leak` takes the address attribute and runs no pass, since it only looks for lost blocks at exit | the compile half of a sanitizer build. The link needs the matching `-fsanitize` (`congo --sanitize=` adds it). Anything but the three kinds is refused (ExitOpts) |
| `--llvmir` | **two** files, `<name>.preir` before optimization and `<name>.ir` after | what generation emitted. Read `.preir` — `.ir` has been through the optimizer (in a release build, LLVM's whole `default<O2>` pipeline) and no longer resembles the emission |
| `--checktree` | nothing, unless it finds a hole | an expression node with no `vtype`, a block with no statements, or (in a program with no errors) a module function with no body that is not `extern`, or a literal and the like left with the unknown type. `test/run.py` passes it on every compile |
| `--verify` | LLVM's own module verification | malformed IR — a phi with the wrong predecessors, a truncation of a pointer |
| `--asm` | `.asm`/`.s`, or `.wat` under `--wasm` | the final instruction selection |

**`--verify` is off by default**, so malformed IR is written out silently unless
you ask. No corpus scenario fails it today, but the corpus is the only thing it
has been run over. Turn it on whenever a change touches basic blocks or phis.

The output directory must already exist and each run writes several files, so
use a git-ignored directory such as `build/probe/`.

Counting adjustments in `.preir` is how ownership questions get settled: an
allocation that emits `call ptr @cone_rawBlockAlloc` (the raw blocks layer's
allocate, which `Uni`, `Rc` and `Arc` call) and no matching `cone_rawBlockRelease`, or no count
decrement (`sub i64 ..., 1`) for an `Rc` one, leaks.

## Running the suite

```powershell
python test/run.py
```

`--list` prints what would run; a group, scenario, check name or `tag:<phase>`
narrows it. `--build` builds first. [Test Suite](test-suite.md) is the authoring
guide.

**A stale `conec` fails good sources in ways indistinguishable from a language
regression** — a binary predating a merge reports errors by the dozen on input
the current compiler accepts, and nothing in the output says why. The runner
refuses to run against a binary older than any compiler source; outside the
runner, build before believing any failure.

One caveat: **in a fresh git worktree every file's mtime is the checkout time**,
so the staleness guard fires against a binary that is in fact current. Either
build inside the worktree, or verify individual sources by compiling them
directly.

## Provenance

Each design note states near the top whether its claims were measured or read.
That is not a formality. A note that is merely plausible is worse than no note,
because it gets trusted — and in this compiler a confident reading is not
evidence: the dispatch is by tag, the phases mutate what they walk, and the
paths that matter are the ones a reader assumes are unreachable.

Read carefully, measure where you are uncertain, and say which you did. A claim
a reader would act on destructively gets measured.

**Provenance labels the note's live claims, not its history.** It says how what
the note now asserts was established. It does not record what an earlier version
of the note said, or that something it once listed has since been fixed — when a
claim stops being true, the claim is deleted, not annotated.
