# Test suite

Use this when a compiler change needs test coverage added or updated. It answers,
in order: which group to touch, which scenario in it, what to write, what to
assert, and how to update expectations.

Run the full suite before every merge. `python test/run.py` takes a few seconds
and is the default for a reason.

`python test/run.py --lto` builds each `run` scenario with ThinLTO (`conec --lto`
for its compile, which writes bitcode, then `conec --lto-link` over the bitcode,
which makes the objects it links): it checks that the opt-in release mode keeps
every program's output. It skips what cannot be so built (a scenario with a debug
build description, WebAssembly, GPU, library) and the checks of the optimised IR
and the assembly, which are a different pipeline's under `--lto`. A scenario whose
options name `--lto` is built so in every run (`module_lto`). Both runs must pass.
A `compile` run that names `--lto` is expected to write bitcode, not an object
(`driver_sanitize_ir`).

`python test/run.py --debug` builds the whole suite as debug builds: it adds `--debug`
to each compile whose options do not already carry `--debug` or `-d`, and to the
libraries a scenario builds. A debug build is what a user reaches for when something
is wrong, so a miscompile there is met at the worst moment; the result of a clean
tree is 0 failures. Two things are skipped, and the summary counts them as skipped:
by rule, the optimised-IR (`llvmir`) and assembly (`asm`) checks of a run `--debug`
changed, as under `--lto` (the optimiser is off, so the post-optimisation dump is not
optimised; those runs still compile, run and pass their other checks); and by key, a
scenario or a `[[scenario.x.run]]` entry carrying `release_only = true`. Give a test
`release_only` only when its expected output is a release build's by design: it
asserts `#debug` is false, that no debug information is made, the release-only code
path (`cone.dropslow`), a pre-optimisation IR that quotes release code, or a release
behaviour a debug build differs from on purpose (a sort given a bad comparison
panics). Mark the narrowest thing: the run entry where the scenario has a debug run
of its own. A test that merely happens to fold under the optimiser, such as an
out-of-bounds read the optimiser hides, is a test to fix, not to mark.

**Method bodies on demand.** `conec` makes a generic type instance's method, and a
trait default's copy, only if something refers to it ([generic](../nodes/generic.md), "Method bodies on demand"), so
the suite runs both ways: `python test/run.py` and `python test/run.py --allmethods`,
which adds `--allmethods` to every compile. A scenario that expects an error or a symbol
from a method nothing refers to names `--allmethods` in a `[[scenario.x.run]]` entry,
or calls the method; one that expects a method not to be made carries
`on_demand_only = true` and is skipped under `--allmethods`.
`python test/allmethods.py` (`--packages`, `--tree <dir>`) compiles each program both
ways and fails on any diagnostic only the usual compile gives.

The suite tests the compiler, not the packages. What a package does — `libc`'s
bindings, `geomath`'s values — is tested by the package's own `tests/` folder,
which `congo test` runs against the package compiled on its own
(`tools/congo/README.md`, "Testing a package"): from `packages/`,
`python ../tools/congo/congo.py test`. A scenario here that imports a package
asserts what the compiler makes of it, such as the symbols its declarations
become (`module_package_libc`), not what its functions return.

A whole-suite run ends with two checks that are no scenario: the notes the compiler's rules
are written in (`test/notecheck.py`), and, on Windows, that the SPIR-V embedded in
`packages/gpuwork/tests/kernels.cone` is what the compiler under test makes of its kernels
(`kernels.py --check`). A change to how a kernel compiles fails the second until
`python packages/gpuwork/tests/kernels.py` is run and the result committed.

## Principles — [derived]

**An unknown widens the run; it never narrows it.** An unmapped path, or a change
to something like `shared/error.h`, expands `--since` to the whole suite rather
than being skipped. ▸ **Forbids** a filter that can silently omit coverage —
the failure mode of every selective test runner, and the reason this one is safe
to use in the inner loop.

**A scenario asserts a code, so a diagnostic's identity is a test interface.** ▸
**This is why [Error Codes](error-codes.md) forbids reusing a code for an
unrelated condition**: two conditions sharing one cannot be told apart by any
test, whatever their messages say.

**Where a rule is unenforced, a scenario establishes the opposite** — a
violation that compiles clean, pinned deliberately. ▸ **Settles** how to read a
scenario that starts failing: it may be one a fix correctly invalidated, not a
regression. [Safety](../../../../doc/design/safety.md) and [Flow Analysis](../phases/flow.md)
both depend on this convention.

**While working, `--since` narrows it.** It reads the changed paths from git, maps
them through `test/tags.toml`, prints which paths chose which tags and why, and
runs that. An unmapped path widens to the whole suite rather than being skipped,
and so does a change to something like `shared/error.h` that invalidates every
expectation at once.

**It is an inner-loop filter, not a substitute for the full run**, and the reason
is worth understanding. A scenario's tags say what it is *about*, not every phase
it passes through — `typemgmt_success` is tagged `typecheck, genllvm, runtime`
even though its source obviously goes through the parser. So a parser change
selects the scenarios written to exercise parsing, not every scenario a parser
change could conceivably break. Widening the map until it could would select
almost everything and buy nothing. The full run before merge is what closes that
gap; keep it.

## 1. Pick the group

Coverage is organized into groups following the reference manual. **A construct
is covered in depth in exactly one group.** Elsewhere it appears only as deeply
as that group's own subject requires.

| Tier | Group | Owns |
| --- | --- | --- |
| 0 | `lexical` | Literals, identifiers, comments, operators as tokens, statement termination |
| 0 | `core` | Operators and expressions, blocks and statements, functions and function overload, `if`, `while`/`break`/`continue`, number types, void, tuples, local and global vars |
| 1 | `struct` | Structs, method definition, operator methods, initializers and finalizers, delegated inheritance |
| 1 | `enum` | Enums in both size varieties, `Option`, `Result`, pattern matching |
| 1 | `array` | Arrays |
| 1 | `vector` | SIMD vectors, `Vector[T, N]`: the type, its operators, lanes (picked, named and joined), masks, reductions, conversions and loads and stores of slices, and the arrays and numbers they meet |
| 1 | `closure` | Closures |
| 1 | `ref` | Borrowed references, static permissions, lifetime annotations, function references |
| 1 | `move` | Move types and semantics |
| 2 | `region` | Owning references, region strategies, lock permissions, weak references |
| 2 | `lifetime` | The lifetime and borrow scenario corpus: one small case per point -- the bands (global, the caller's, the function's blocks), returns and stores, borrows inside values, and when a borrowed source is free again. Each case cites the basis of its verdict; a wrong verdict on master is `xfail`, naming the stage of the lifetimes plan that fixes it. `ref` keeps the per-diagnostic files; this group is organised by case, not by stage |
| 2 | `trait` | Traits, virtual references and the dispatch through them, closure references |
| 2 | `collection` | Collection types, array references and slices |
| 2 | `each` | `each` and iteration |
| 2 | `corout` | Co-routines, as built: generators, functions declared `yields` that hand their caller values with `yield` and `yield each`, walked by the `next` of the value they give |
| 2 | `stream` | `each` inside `<-`: a source drained into a collection, and a loop's header with `yield` building one |
| 2 | `typemgmt` | Conversion and coercion, alias and extend |
| 2 | `generic` | Generics, macros |
| 2 | `module` | Modules, namespaces, `import`/`extern` |
| 2 | `exception` | Exception handling |
| 2 | `concurrency`, `safety`, `meta` | Concurrency; trust and raw pointers; metaprogramming |
| 2 | `intrinsic` | Intrinsics: `@intrinsic` declarations, the registry's checks, each intrinsic's meaning, lowered and through its fallback body |

`stream` is `each` drawing from a source inside a `<-` list: `xs <- each src`
and `xs <- each x in src if cond yield v`, the source being an iterator chain too
(`xs <- each src.iter().filter(f).map(g)`; the parallel builder refuses a chain, in
`concurrency`). The `<-` list itself -- its other
entries, a collection's contents after a construction -- is `collection`'s,
beside the manual's collection chapter, an array's contents are `array`'s, and
the loop header the entry reads is `each`'s.

Two of the rows above have no group directory, and the reasons differ.
`exception` is unimplemented down to the keyword table — a real chapter, a real
feature, nothing to test yet; its row stays and the group appears when the
feature does. `concurrency` has a group for what the compiler knows of it,
atomic values (the `AtomicValue` marker's rules, and core's `Atomic[T]`, which
declares it); the thread and sync packages are library code, tested by their own `tests/` folders. `meta` is different: the `#` meta-language of `mod-generativity.html#meta` is built
only as far as `#if` on the facts of the build, and the metaprogramming that is
older — `macro`, and all of `ir/meta/` — belongs to `generic` by the row
above, which the manual agrees with by describing macros (`mod-generativity.html#macros`)
on its generics page. **The `meta` row is reserved for `mod-generativity.html#meta`'s `#`
language.** Do not resolve the apparent overlap by moving macros out of
`generic`.

`driver` is a group with no row here at all, and deliberately so: it tests the
compiler's command line rather than the language, so it follows no chapter. It is
the only such exception.

Tier 0 spans several manual chapters because operators, functions and control
flow cannot be tested apart. Tiers 1 and 2 test only their delta over the tiers
below.

**Choosing:** put the change where the manual puts the feature. If a change
affects several groups, the group that owns the feature gets the depth; the
others get only what their own subject needs to exercise.

**Interaction coverage is not replication.** Do not re-test a construct for its
own sake outside its home group. Do test its interaction with your group's
subject — compilers break at intersections. `struct` must not verify `while`
semantics, but must have a struct mutated in a loop and returned from a branch.

A feature with no group means a new group and a new manual chapter. Say so rather
than filing it somewhere convenient.

## 2. Pick the scenario

Each group is a directory. Scenario files carry the group name as a prefix, so
they stay unambiguous when opened by name or compiled by hand into a shared
output directory. A name is written with underscores, never hyphens, so that a
scenario's file name is also the name of the module it compiles to:

```
test/cases/core/
  cases.toml                    every scenario: category, tags, runs, file-level expectations
  core_success.cone             the group's success program
  core_success.out              expected stdout, for a run scenario
  exception_panic.err           expected stderr, only where a run scenario's program
                                writes it on purpose (a panic's report); otherwise
                                stderr is not compared
  core_success.linux.out        the same on Linux, only where the C library spells a
                                value differently (.windows.out and .macos.out
                                likewise, and the .err): the host's own file is
                                used where there is one, else the plain one
  core_parse_delimiters.cone    parse-stage rejects, expectations annotated inline
  core_parse_decls.cone
  core_typecheck.cone
```

A group holds one success program plus one failure scenario per compiler stage it
needs. Not every group needs every stage.

`cases.toml` lists every scenario and every support module — a file imported by a
scenario and never compiled on its own. A `.cone` file that is neither is an
error, so a forgotten registration fails loudly instead of sitting unrun.

**Extend the success program before adding a file.** Split it only at a natural
seam — one parse error zeroes a whole file's coverage.

### A scenario that is a folder

A module is the files of a folder, so some scenarios are folders. **A name the
suite uses reaches either `<name>.cone` or `<name>/<name>.cone`** — the designated
file of a folder named for it. That is the compiler's own lookup, so a name means
the same thing to the runner and to `conec`, and it holds for a scenario and for a
support module alike:

```
test/cases/module/
  module_folder_sweep/          a folder scenario
    module_folder_sweep.cone      its designated file: what the runner compiles
    module_folder_sweep.out       expected stdout, beside its source as always
    sibling.cone                  swept in by the compiler
    deep/nested.cone              and at any depth
  module_submodule/             a folder scenario holding a module TREE
    module_submodule.cone         the root module
    geometry/geometry.cone        a submodule of it, drawn by its own name
    geometry/scaling/scaling.cone and a submodule of that
  modfolder/                    a folder support module, imported by a scenario
    modfolder.cone
    helper.cone
```

- **The designated file is what the runner compiles**, and the compiler finds the
  rest. Output filenames and the `.out` file derive from it exactly as from a flat
  scenario's source.
- **`cases.toml` registers the folder under its own name** — as a scenario table,
  or in `support` — and registers nothing inside it. The sweep is what finds those
  files; listing them would restate the thing under test. A folder in a group
  directory that is registered under neither is an error, as a stray `.cone` file
  is, and so is a folder with no designated file.
- **Both spellings of one name is an error.** The compiler takes `<name>.cone` and
  never looks in the folder, so the folder's files would sit unread while looking
  like coverage.
- **An annotation may live in any file of the folder**, for the reason it may live
  in a support module: a diagnostic carries the path of the file it was reported
  against, and an annotation matches only a diagnostic reported against its own
  file. A support module that is a folder contributes every file of it the same
  way.
- **A folder scenario may be a `run` scenario**, which a scenario spanning an
  `import` of a LOADED module may not: what a folder holds, module tree and all,
  this compile *defines*, so it links like any single-file program. A module an
  `import` reached by a path is declared and never generated, which is what stops
  those from running — while an import of a SISTER loads nothing and links like
  the rest of the tree, which `module_import_sister` runs.
- **A subfolder holding its own designated file is a submodule**, not more of the
  scenario's own files, and so is a file whose first statement is `mod` — a
  scenario file that opens with `mod` is a one-file module, not one of the
  scenario's files. So a folder scenario may hold a whole module tree. It is
  registered the same way — under the scenario folder's name, with nothing inside
  it listed — and an annotation in a submodule's file works exactly as one in a
  swept file does.

**A folder scenario may instead hold a build description**, `<name>/<name>.conebuild`,
and no designated file — both is an error. The runner hands `conec` the
description, which lists the package's files and modules itself, so nothing in
the folder is swept: a file it does not list is not compiled. Output filenames
and the `.out` file derive from the description's name as from any source.
Annotations live in the description, which the compiler reads with the Cone
lexer and so reports against, and in every `.cone` file beneath the folder — the
ones it lists and the ones its import lines name. `module_build_lib` and
`module_build_exe` are the pair: a library and a program.

**Write a folder scenario when the file layout is the subject** — which files a
module holds, what names them, what collides, what a subfolder draws. Anything
else belongs in a flat scenario, because a folder costs a reader a directory
listing before they can see what the case says.

**Never mix compiler stages in one failure scenario.** Analysis halts between
phases: parse errors skip semantic analysis, name-resolution errors return before
type checking. A type-check expectation sharing a file with a parse error never
runs, and the scenario silently covers half of what it claims. Same-stage errors
accumulate, so one file carries several distinct codes of one stage.

**Both error gates within type check are per declaration**, so neither
constrains how a file is written:

- **`fndcl.c` skips a function's body when that function's own signature did
  not type check.** The skip is local to that function; every other declaration
  in the file is analyzed whole.
- **`fndcl.c` runs `blockFlow` on a function whose own signature and body type
  checked**, whatever failed elsewhere.

So flow diagnostics — `ErrorMove`, the lifetime checks in `assign.c` and
`return.c`, and `ErrorNoMut` on an assignment, which is a flow diagnostic and not
a type-check one despite appearances — may appear in several functions of one
file, and after an earlier declaration has failed at either stage.
`core_flow_gate` pins both gates, and is the one file in the corpus that
deliberately mixes a signature failure, a body failure and flow diagnostics.

Several flow scenarios are one function each, and `closure_typecheck_sig` is
split from `closure_typecheck_use` and `closure_typecheck_call`. Those splits
are simplifications rather than requirements.

**One gate is global**: name resolution returns before type checking begins if it
reported anything (`conec.c`). A file whose subject is a type-check or flow
diagnostic cannot contain a name-resolution error.

If a scenario reports fewer diagnostics than it should and the missing ones are
all late in the file, check that gate first.

**Split a stage into several files when any of these applies:**

- **Recovery interference.** The parser resynchronizes by skipping forward, so
  recovery from one error can swallow the construct holding the next. If two
  conditions cannot be spaced far enough apart to recover independently, separate
  them. Known offenders: `ErrorNoRParen` and "Unknown struct statement" each eat
  the following declaration, and the parser abandons an entire `match` at the
  first arm that is neither `case` nor `else`. Each must be last in its file.
- **Mutually exclusive structure.** `ErrorNoEof` needs the file to end wrongly.
  There is one end of file, so it is one per file and it must be last.
- **Aborting diagnostics.** `errorExit` terminates immediately instead of
  accumulating — `ExitNF`, `ExitMem`. Nothing after one of these
  runs, so it gets its own file and never shares with accumulating errors.
- **One diagnostic's whole story.** Where a single `ErrorCode` covers several
  distinct causes with different remedies, the cases belong side by side, so that
  a reader can check each cause names the right advice and a change that reworded
  one is visible against the others. `struct_typecheck_nosize` is that file for
  `ErrorNoSize` and its six causes.

**Length is not a reason to split.** Ten scenarios carry more than six
diagnostics and one carries fifteen, so any threshold would describe nothing the
corpus does. Split for one of the reasons above, or because the file stops being
about one thing; never for a count.

**A scenario whose subject is a crash guard is not a reason to split either**,
though it costs something worth writing down in the file. If that guard
regresses, the scenario does not fail an assertion — the process dies and
every expectation in the file is lost with it, including coverage of unrelated
things. `generic_typecheck_macro` carries both arity and non-termination and says
so at the top. Accepting that cost is the ordinary choice; a separate file buys
only the isolation.

Name the split for what it covers — `core_parse_delimiters`, not `core_parse_1`.

### What cannot be a scenario at all

**A construct that crashes the compiler.** An access violation fails no
assertion, so it cannot even be `xfail`. Exclude it with a written reason in its
group's `cases.toml` rather than leaving it to be rediscovered — and file the
crash, because the exclusion is a placeholder for a fix and not a verdict. The
corpus currently excludes no scenario for a crash.

**A construct that silently parses as something else.** `xfail` asserts that a
case fails; a construct the lexer or parser quietly reads as something valid
fails nothing. Exclude it and say why.

**A construct that hangs.** The runner's timeout survives it, but a scenario
whose assertion is "this takes twenty seconds" asserts nothing worth having.

## 3. Write the source

**Braces and semicolons.** A block is delimited by braces and every statement
that does not end in a block ends with `;`, except the last line of a block
whose value is used, which leaves it off; a block whose value is not used keeps
it (`core_parse_tailvalue` pins both). The language has no other way to write
either, so a scenario that omits a `;` elsewhere is asserting `ErrorNoSemi`.

**The header.** A file the compiler builds as a module — a flat scenario, a
support module, a folder's designated file, a one-file module — opens, after its
comments, with its `mod` line naming the file or the folder, and its imports
come right after that. A scenario that leaves either out is asserting
`ErrorNoModDcl` or `ErrorImportLate`. The other files of a folder module carry
no `mod` line, since one would make the file a module of its own, and so no
import either: every import of the module is in its designated file.

**Use no construct you are not testing.** Simplest syntax that exercises the
feature. Incidental scaffolding is what a language change has to be dragged
through.

**Name a scenario for what breaks when it fails.**

Runtime programs print one `name = value` line per fact established, through
`import stdio`. `stdio`, like `core`, is a package: a folder module in the
repository's `packages/` folder, which a `conec` built by CMake finds by default,
with no option and no setup. The runner passes nothing to find it. A run that
needs another package of the same name adds a `--path` folder in its `options`,
which is searched ahead of `packages/` (`module_package_path`); the
`CONE_PACKAGES` environment variable, which replaces `packages/` itself, is not
something a scenario can set.

A runnable program spans **modules** only where they are compiled into its one
object — the files of one folder, a module tree, a package the search path
finds (so `stdio` links) — or where it is **linked with a package compiled on
its own**. That is what a scenario's `link` key is for: each build description
or source it names, relative to the scenario's folder, is compiled first with
the scenario's options, to an object of its own in the same output folder, and
linked in beside the program's object. A diagnostic or a failing compile there
fails the scenario. It belongs to a folder `run` scenario only, and a linked
source may not share the scenario's own basename, since its object would take
the same name (`module_build_link`). A named check with an `object` key reads
what a linked compile generated (section 4, "`cases.toml` keys").

A `link` entry ending `.c` is C, compiled by the platform's C compiler
(`cl /O2 /MD` from the Visual Studio environment the linker uses; `cc -O2`
elsewhere) and linked in the same way. It stands in for a C library, so a
scenario checks a C-named function against the calling convention C really
uses, in both directions (`module_c_byvalue`). With no C compiler the scenario
is skipped, as a `run` scenario with no linker is.

A run with a skip for want of a linker exits non-zero, naming the reason and the
count on its last line. On a machine with no linker on purpose, `--allow-no-link`
exits 0. On Windows the probe (`link.exe /?`) has 120 s and is tried again after a
timeout. `test/run.py --selftest` checks the retry and the exit status.

A scenario whose `options` name a `--triple` is skipped where this `conec`'s LLVM
was built without that triple's back end: `conec` reports error 1002, "No
available targets are compatible with triple", and the run is noted as such
rather than failed (`module_c_byvalue_arm64_shape` needs AArch64). Any other
error 1002 still fails.

**The round trip** of a package's include file is the `include` key beside
`link`. A linked package compiled as a library writes its include file,
`<package>.cone`, beside its object; each golden file `include` names — named
for its package, `include/q.cone` for `q/q.conebuild` — must be that file byte
for byte, checked as soon as the package is compiled and before anything else
is, and the scenario's build descriptions name the golden file where they import
the package. So the program, and any later package, compiles against exactly
what the package generated, and a change to the generator shows as a diff of
the golden file. `--bless` records a generated file that differs as its golden
file, and nothing else in that pass (`module_include_roundtrip`).

`link_options` gives the options the `link` packages are built with where they
are not the run's own, so a package built with one set of facts and a program
importing it with another can be tested (`meta_if_include_facts`).

## 4. Assert

Every scenario declares a **category** in `cases.toml`. It tells the runner what
to do with the source and what to assert.

Never hand-assert what a category already covers.

| Category | Runner does | Runner asserts |
| --- | --- | --- |
| `compile` | Compiles | Exit 0, no diagnostics, zero warnings, object emitted |
| `run` | Compiles, links against `conestd`, executes | The above, plus the program exits 0 (or `program_exit`) and stdout matches the `.out` file, and stderr the `.err` file where there is one |
| `warn` | Compiles | Exit 0, every annotated warning matched, no unannotated ones, no errors |
| `reject` | Compiles | Exit exactly 1, every annotated diagnostic matched by code and location, and no unannotated ones |
| `recover` | Compiles | Exit exactly 1, the expected diagnostic count, no crash and no hang |
| `driver` | Invokes `conec` without valid Cone source | The exact exit code — bad option, missing file, `--version` |

`compile` is for valid code that cannot run — no `main`, library-shaped, or no
codegen path yet. Never add a synthetic `main` to satisfy a category.

A `compile` or `run` scenario may annotate a warning (code 3000 and up) with `//~`
where the program is written, for a program whose point is a signature that warns:
the warnings are then asserted exactly as a `warn` scenario's are, and an
unannotated one still fails. It may annotate nothing else.

Mark anything not yet implemented `xfail`: it reports as an expected failure and
**fails the suite if it starts passing**.

### Located diagnostics: annotate the line

```cone
fn scale(v: f32) f32 { v * 2. }

fn main() {
  let a = scale(1, 2)      //~ ErrorManyArgs:17
  let b = add(pt, 3)       //~ ErrorNoCandidate:11 "accepts the call's arguments"
                           //~^ ErrorInvType:11 follow-on
}
```

- `//~` applies to its own line; `//~^` to the line above, `//~^^` two lines
  above, and so on. Carets count lines, and an annotation-only line is a line, so
  successive annotations for one code line each take one more caret.
- Name the code symbolically. Never write the number.
- The column after `:` and any quoted substring are written by bless. You write
  the code name — and you decide whether either field is there at all, since
  bless corrects the fields you wrote and never adds one you left off.
- Mark `follow-on` for a diagnostic that exists only as a consequence of another.
  Without it, an unrelated change to error recovery breaks the scenario.
- `//~! "text"` is the negative: the scenario fails if any diagnostic reported on
  that line (own line; `//~!^` the line above, as for `//~`) contains the text.
  It names no code or column, claims no diagnostic, and bless never touches it.
  Use it to prove an explanation is absent, e.g. `//~! "does not declare `is`"`.
  It is allowed wherever `//~` is, plus `compile`/`run` scenarios. The runner's
  `--selftest` pins its behaviour.

**An annotation may live in a support module.** A diagnostic carries the path of
the file the offending node came from, and an annotation matches only a
diagnostic reported against its own file — so a diagnostic the compiler reports
inside an imported file is annotated *there*, not in the scenario that pulls it
in. The runner works out which support modules a scenario reaches, following
`import` transitively, and reads their annotations as
part of that scenario's expectations. Bless rewrites them in place like any
other, and a failure names the file so it is clear where the expectation lives.

Two consequences worth knowing. A support module carrying annotations imposes
them on **every** scenario that imports it, which is the honest reading: if two
scenarios both pull in a module that fails, both must say so. And a scenario
whose annotations are all in a support module still has none of its own —
`module_typecheck_provenance` is the case, and its whole assertion is which file
gets named.

Two constraints follow from annotations living on lines:

- **Where two diagnostics share a code, a line and a column**, the quoted
  substring is the only thing that tells them apart, so it is required rather
  than decorative. The lexer does this: a bad hex digit reports both the escape
  and the literal it could not finish, at one position.
- **A diagnostic reported at end-of-file has no line to carry it.** Some are
  reported at the token that should have followed, which is the next
  declaration's first token — so arrange for that declaration to exist rather
  than ending the file there. Where the position really is the end of file, it is
  a file-level expectation.

### File-level expectations: put them in `cases.toml`

Some facts belong to the file rather than a line:

- **Diagnostics with no location.** `ErrorNoLoop` and the `ErrorGenErr` family
  are raised through `errorMsg`, which prints no source line. There is nothing to
  annotate.
- **Total diagnostic count**, which `recover` asserts.
- **Expected exit status**, where it is not the category's default.
- **The program's own exit status**, `program_exit = <n>`, for a `run`
  scenario whose program returns other than 0. `exit` is the compiler's
  status; a `run` program is expected to return 0 unless this says otherwise.
  A program that panics ends through the C library's `abort`, whose status
  differs by platform, so it writes `program_exit = "abort"`; its report on
  stderr is pinned in its `.err` file. On Windows that `abort` is a
  fail-fast, which Windows hands to Windows Error Reporting, and WER holds
  the dying program, and its executable locked, while it writes a report:
  one service for the whole machine, so many panics at once (another suite,
  another agent's) took many seconds each and timed scenarios out. So the
  runner starts every `run` program as its debuggee (`Debuggee` in
  `test/run.py`): a crash comes to the runner first, which ends the program
  at once with the crash's own code, the status Windows would have given
  it, 0xC0000409 for a panic, and WER never sees it. A job object's
  `DIE_ON_UNHANDLED_EXCEPTION` and an inherited `SetErrorMode` were each
  measured and keep nothing from WER. A program that runs out of time shows
  what it wrote to stderr, a panic's line among it. Run as a debuggee, a
  program gets Windows' checking debug heap, and the runner keeps it: a
  block freed twice, used once freed or written past its end ends the
  program with 0xC0000374 (STATUS_HEAP_CORRUPTION) where the normal heap
  would carry on, so a miscompiled count or release fails its scenario.
  A program started without a DLL it needs would stop at the loader's modal
  dialog on the desktop, which being a debuggee does not prevent; the runner
  sets the process error mode (`SEM_FAILCRITICALERRORS`) once at start-up,
  every program it starts inherits it, and the program ends with 0xC0000135
  (STATUS_DLL_NOT_FOUND) instead, which the failure message names.
- **What differs from run to run on stderr**, `stderr_mask`, a list of
  regular expressions for a `run` scenario: each match in the program's stderr
  is written `<masked>` before it is compared with the `.err` file, which
  writes `<masked>` in its place (a thread's identity in a panic's report,
  `exception_thread`).
- **Lines in a `.err` file.** In the `.err` comparison the `:LINE` and `:COLUMN` after a source
  file's name (`.cone`, `.c`, `.h`, `.cpp`, `.rs`) are ignored, expected and actual alike, unless
  the file is a `.cone` file under the scenario source's folder (the test's own, where the line is
  what the test pins). A panic inside a library thus survives an edit above it; the file name and
  the message are compared exactly. Congo's package tests follow the same rule (`tools/congo/README.md`).
  `.out` files are compared exactly.
- **Lines under a diagnostic that are no diagnostic**, `notes`, a list of strings for a `reject`
  scenario: each must appear in the compiler's output. An error in a pass of a `#each` is followed by
  `... in pass 2 of 3 of this '#each', where #x is 2.5`, a line that an annotation cannot pin
  (`meta_each_reject_check`).
- **A longer limit for a scenario that needs one**, `timeout = <seconds>`, a
  positive finite number (an integer or a float), for a scenario of any
  category. The runner gives every process it starts 20 seconds (`--timeout`
  changes that); a program that is slow when the machine is busy would
  otherwise read as a failure, so the scenario states what it needs. The key
  applies to every process the scenario starts: the compile of each package it
  `link`s, the C compiler for a `.c` it links, its own compile, the link and the
  program. It replaces the default. An explicit `--timeout` replaces the
  default as well, and where a scenario has a key too the larger of the two
  applies, so `--timeout 90` lengthens a scenario that asked for 60 and
  `--timeout 5` leaves it at 60. A boolean, a string, 0, a negative number,
  `inf` and `nan` are refused, with a message naming the scenario. Say why on
  the same line: a raised limit hides a slowdown, so the key is for a cost
  that varies with the machine's load, not for one that has grown.
- **A longer limit for the compiler alone**, `compile_timeout = <seconds>`, read
  as `timeout` is, on the scenario or on one `run` entry (the entry's wins, so a
  scenario whose release compile is the slow one raises only that mode). It
  bounds each `conec` process of the run (each linked package's compile, the
  scenario's own, `--report-trust`, the LTO link, a driver's invocation) and
  nothing else: the C compiler, the link and the program stay on `timeout`, so a
  slow compile gets time and a hung program gets none. An explicit
  `--compile-timeout` acts as `--timeout` does for it (the larger of it and the
  key); without one, `--timeout` lengthens it the same way. Size it from the
  compile's measured time under load, with several times of margin.

### Two choices, for lowering and codegen defects

**Assert what the program prints.** Use the generated artifacts only for what
runtime cannot see: whether a symbol was emitted at all and with what linkage
(`symbols`), what a vtable slot points at (`llvmir`), how a type was laid out
or what instruction flow analysis injected (`preir`), whether an imported
overload name's candidates were each declared (`symbols`).

**Pin the fragment that identifies a diagnostic, not the sentence.**

### Generated-artifact assertions: named checks

An assertion against LLVM IR, the symbols it declares, the target's assembly, or a run's stdout has no
source line to attach to. Write it as a named check in `cases.toml`:

```toml
[[scenario.struct_methods.check]]
name = "methods-lower-to-concrete-symbols"
target = "symbols"
contains = ["define internal Point.addValue comdat nodeduplicate"]
excludes = ["Point.add "]
```

The name is what failure output reports and what selection matches.

A check may also carry `within = "<text>"`, which narrows the artifact to the
lines holding the text (a `define` line brings its whole body), and
`matches = [{ pattern = "<regex>", count = <n> }]`, which requires exactly `n`
lines (by `re.search`, after `within`) to match the regex. Use `matches` to pin
an instruction by shape and number with no LLVM value names in it, so an
unrelated edit or another platform's numbering leaves the check alone; too few
and too many both fail. `test/run.py --selftest` checks the counting and the
refusal of a malformed entry.

A bug fix lands with a scenario that fails without the fix.

#### `llvmir`

Matches against the **post-optimization** dump, `<name>.ir` — the IR that
reaches the object file. Use it for what must survive the optimizer, or what
it must make of the code: the `$main = comdat` line, a library's export, a
compare the optimizer removes. **A program's definitions are all internal, so
only what `main` reaches survives**: a release build runs LLVM's standard
pipeline, which deletes an internal definition or declaration nothing
references, folds the rest into `main`, and calls a method straight where it
sees the vtable a virtual reference was made from, deleting the vtable. That
leaves a `compile` scenario's dump empty of functions and a `run` scenario's
holding little but `main`, its globals and its constants; a check on anything
else belongs on `preir`, or on a scenario compiled with `--library`, whose
public functions are exported (`core_genllvm_shift`). The optimizer also adds
attributes of its own to a definition's line (`noundef`, `local_unnamed_addr`),
so a check matches from the part generation decides.
**Never write an encoded symbol's bytes into it** — `@_CNvNt2Pt3get` is a
`symbols` assertion, below, and the reader of a check is owed `Pt.get`. Bare
names (`@main`, a root `fn`, a C name) are their own spelling and may appear
where the check is about a `$name = comdat` line or a call.

#### `preir`

Matches against the **pre-optimization** dump, `<name>.preir` — what
generation wrote, before the optimizer deletes or folds it. Use it for an
instruction, a type or a signature that is the claim: the `icmp` a slice index
emits against its runtime count, the constant a global's array contents
become, `%Node = type { i64, ptr }`,
`%some = alloca ptr`. LLVM's pointers carry no type, so a signature shows only
`ptr` for every reference: what a reference points at is asserted where a body
uses it — the struct a field address is taken in, the value a local holds.
Register numbers are the pre-optimization ones — allocas and
loads are still there, and an inline method's body is pasted in whole, its
parameters stored to allocas of their own — and are read out of the dump
rather than chosen. The same rule about symbol bytes
applies.

#### `meta`

Matches against what `--meta-ir` wrote, `<name>.meta`: each outermost `#each` and the IR of every pass
the parser made of it, before name resolution (`meta_each_dump`). For a `compile` or `run` scenario;
the runner adds the option.

#### `asm`

Matches against what `--asm` wrote, the target's own assembly: `<name>.spvasm`
on a SPIR-V target, `<name>.wat` on WebAssembly, the CPU's otherwise. Use it
for what only the back end decides: the instruction LLVM's SPIR-V back end
selects for an intrinsic (`OpExtInst ... Floor`, GLSL.std.450's), which no
IR dump shows. It reads the scenario's own compile, never a linked object's.

#### `symbols`

Matches against one line per global symbol, derived from the
**pre-optimization** dump, `<name>.preir`. A symbol's spelling and linkage are
generation's facts, so they are read where generation wrote them: the optimizer
deletes an internal definition nothing references, and a check on an uncalled
definition — a generic type's method instance nobody used, say — must still see
it. The runner writes the derived lines beside the dump as `<name>.symbols`, so
a failing check can be read against them.

Each line is, in order, separated by single spaces:

1. the **kind**: `define` or `declare` for a function; `global` or `constant`
   for a variable defined here, `external global` or `external constant` for
   one merely declared;
2. the **linkage, visibility, storage-class and calling-convention words**
   exactly as LLVM prints them, in LLVM's order, and only those it prints —
   so nothing for `external` linkage or `default` visibility: `internal`,
   `dllimport x86_stdcallcc`; a program compiled with no build description
   sets no visibility and asks nothing to merge, so `hidden` and `linkonce` are
   what an `excludes` guards against there. A library's export is external and
   so prints no word — `define q.addOne comdat nodeduplicate` — which is what
   tells it apart from the `define internal` a program gives the same
   definition. In a described build a generic's instance and a vtable are
   `linkonce_odr` — `define linkonce_odr q.larger[i64] comdat any`;
3. the **demangled name**: the symbol read back through the scheme in
   `doc/design/names-and-namespaces.md`, "Symbols" — `sub.SubPt.get`,
   `Holder[i64].tally`, `pick[Uni[imm, i32]]`, `Vec.+`, a vtable as
   `Gauge as Meter (vtable)`, a vtable list as `Meter (vtable list)`, a name
   Cone source could only write in backticks in its backticks. A symbol the
   scheme does not spell — `main`, a root `fn`, a C name, `string`, `anon` — is
   its own reading, and LLVM's `.1` uniquifier is kept on whatever it landed on;
4. `comdat <kind>` — `comdat nodeduplicate` or `comdat any` — when the symbol
   leads a COMDAT, which every definition does on the default triple.

```
define main comdat nodeduplicate
define internal Pt._hid comdat nodeduplicate
define internal Holder[i64].tally comdat nodeduplicate
declare sub.subFn
declare dllimport x86_stdcallcc GetTickCount
global internal _privGlobal comdat nodeduplicate
external global sub.subGlobal
constant internal Gauge as Meter (vtable) comdat nodeduplicate
constant internal Meter (vtable list) comdat nodeduplicate
```

Since a definition's name is followed by its COMDAT and a declaration's ends
the line, an `excludes` for a name that is a prefix of another — `Pair.sum`
beside `Pair.sumValue` — writes the trailing space or newline:
`"Pair.sum "`, `"modulesub.scale\n"`.

The demangler lives in `test/run.py`, and every run begins by reading the
scheme's worked examples through it (`--selftest` does only that). A grammar
change that broke a reading therefore stops the run as one fault, and the
scenarios then check conec's encoder against the demangler on the symbols it
actually emits; `struct_methods` is where a punycoded name does so. The same
start-up check covers the `timeout` key (`timeout_selftest`): what is accepted,
each refusal, the limit chosen against `--timeout`, and the key read through a
`cases.toml` for every category; and `compile_timeout`: read on a scenario and on
a run entry, each refusal, and the compiler's limit against both command-line
options.

### `cases.toml` keys

One table per scenario, keyed by the source's basename — or by the folder's name,
for a folder scenario — plus a `support` list of modules that are imported and
never compiled on their own, each of which may likewise be a file or a folder.

```toml
support = []

[scenario.core_overload]
category    = "run"          # required; one of the six categories
description = "..."          # one line, for failure output
tags        = ["typecheck", "genllvm", "runtime"]
diagnostics = 0              # total count; required for 'recover'
exit        = 0              # only where it is not the category's default
xfail       = false          # omit unless true

[scenario.exception_thread]
category     = "run"
program_exit = "abort"       # the program's own status; "abort" for a panic
stderr_mask  = ['(?<=panic in thread )\d+']  # each match compared as '<masked>'

[scenario.concurrency_actors_fanin]
category = "run"
timeout  = 60                # seconds per process, where the default 20 is too few under load

[scenario.concurrency_await_manual]
category = "run"
[[scenario.concurrency_await_manual.run]]
name = "release"
compile_timeout = 60         # seconds for each conec of this run only; the program keeps 'timeout'

[scenario.module_build_link]
category    = "run"
link        = ["q/q.conebuild"]  # compiled alone first, and linked in (section 3)
include     = ["include/q.cone"] # what q's compile must generate, which the program compiles against

[scenario.driver_bad_option]
category    = "driver"       # a driver scenario has no .cone file
argv        = ["--bogus"]    # the whole invocation; nothing is appended
exit        = 4              # required: asserting it is the whole category
                                 # an argv with '--check' and '-o <dir>' also asserts that <dir> is unchanged

[[scenario.core_overload.run]]   # omit entirely for a single default run
name    = "debug"                # declare all of them once you declare any
options = ["--debug"]

[[scenario.core_overload.unlocated]]   # diagnostics errorMsg prints with no line,
code    = "ErrorNoLoop"                # or located in a file the compile wrote under
message = "may not be used as an expression"  # the output folder, which has no source to annotate

[[scenario.core_overload.check]]
name     = "overload-lowers-to-concrete"
target   = "symbols"           # or "llvmir", "preir", "asm", or "stdout" for a 'run' scenario
contains = ["define internal scaleInt comdat nodeduplicate"]
excludes = ["scale "]          # a definition's name is followed by its COMDAT

[[scenario.module_build_link.check]]
name     = "the-library-shares-its-own-instances"
target   = "symbols"
object   = "q"                 # read what a 'link' entry's compile generated
contains = ["define linkonce_odr q.larger[i64] comdat any"]
```

`object` names a `link` entry by its stem, and the check reads that package's
dump — `q.preir`, from `q/q.conebuild` — in place of the scenario's own; the
runner then compiles that entry with `--llvmir`. It is how a scenario that
links two objects asserts on both: that a symbol both define has the same
linkage in each, say.

`hosts = ["windows", "linux", "macos"]` (any of them) limits a check to those hosts
(`HOST_OS` in `test/run.py`); without it a check runs everywhere. It is for what one
platform's compiler output holds and the others' cannot: `each_adapters_fused` asks
for the x86 vectorizer's `mul <2 x i64>` on Windows and Linux only, since arm64
vectorizes the loop into other instructions.

`cpus = ["x86_64", "arm64"]` (either or both) on a scenario, or on a `[[scenario.x.run]]`
entry, limits it to hosts of those CPU families (`HOST_CPU` in `test/run.py`, from
`platform.machine()`); on any other host the run reports `skip` with the reason. It is
for a test that cannot be built on the other family: `intrinsic_sha_run` calls x86 SHA
intrinsics, which the arm64 compiler rightly refuses (Error 1642). Any other name is a
suite error, as with `hosts`.

**COMDATs on macOS.** Mach-O has no COMDATs, and conec writes none for an Apple target
(`genlComdatSupport`), so a `symbols` check that spells `comdat nodeduplicate` or
`comdat any` would fail there for want of what the platform cannot hold. The checks
stay written for the COMDAT platforms, and for a compile whose target is Mach-O the
runner (`host_needle` in `test/run.py`) removes the COMDAT part from each `contains`
needle before it reads. The target decides, not the host (`target_has_comdats`): an
explicit `--triple=` naming apple, darwin or macos is Mach-O on every host, any other
explicit triple (a `module_c_system` run for `i686-pc-windows-msvc` on a Mac) keeps its
COMDATs, and with no triple it is the host's format. What stays in the needle: the kind, the linkage and the name must still be present, so a definition that
is lost, or whose linkage changes, still fails. A needle that asks only for a COMDAT
(`$f = comdat ...`) is dropped there. What this loses: an `excludes` needle that names
a COMDAT is true on macOS whatever the code does (nothing can carry one), so it guards
nothing on that host; it guards Windows and Linux. What keeps a symbol discardable on
macOS is its linkage plus the assembler's `.subsections_via_symbols` (each non-private
symbol is an atom `dead_strip` may drop), which `core_genllvm_macho_atoms` pins in the
assembly for an Apple triple on every host: a vtable turned `private`, or the
directive lost, is what would make macOS binaries keep every vtable's methods.

The `trust` target (a `compile` or `run` scenario) is the output of a second run
of the same source with `--report-trust`, which generates no code; its lines are
`<kind> <file>:<line> <function> [<what>]`, so a check names a site by kind, line
and function (`doc/design/safety.md` says what the kinds are).

The `file` target (a `compile` or `run` scenario) asserts the name of a file the
compile produced: the check's `file` key names a file in the scenario's output
folder, which must exist; `contains` and `excludes` read what it holds, and may be
left out when the name is all that matters. `file` is a name, not a path, and a
`file` check takes no `object`, `within` or `matches`. The run passes whatever
option writes the file, in its `options`. `module_ir_artifact_name` pins that `--ir`
writes `<srcname>.ast`, named for the source compiled:

```toml
[[scenario.module_ir_artifact_name.check]]
name = "the-dump-is-named-for-the-source"
target = "file"
file = "module_ir_artifact_name.ast"
contains = ["tallyIrArtifact"]
```

**Several runs of one source** is how an option matrix avoids duplicating a
`.cone` file. Every run is compared against the same expectations, so what a
second run buys is the assertion that those expectations do not depend on the
option. `core_success` declares `release` and `debug`, the second passing
`--debug` to turn optimization off — which is the only way the corpus can catch
code generation that is wrong in a way the optimizer happens to repair. Declaring
one run means declaring all of them; the default run disappears.

`argv` belongs to a `driver` scenario and to nothing else. Such a scenario is the
one kind with no `.cone` file, so the rule that a listed scenario without a
source is an error does not reach it, and it is the one kind whose group —
`driver` — follows no manual chapter, because the command line is not a language
feature.

The group directory supplies the feature tag, so `tags` carries only pipeline
phases. A scenario with no annotations and no checks still needs its table: a
`.cone` file that is neither a listed scenario nor a listed support module is an
error, which is what keeps a forgotten registration from sitting unrun.

### Running the suite with the compiler's asserts

`build\x64-release` compiles `assert` out (`NDEBUG`), so an error path that goes
on with a node of the wrong kind can still print the expected diagnostics there,
by luck. Build a second compiler that keeps them, into its own directory, and hand
it to the runner:

```powershell
cmake -S . -B build\x64-assert -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_C_FLAGS_RELWITHDEBINFO=/MD /Zi /O2 /Ob1" -DLLVM_DIR=<llvm root>\lib\cmake\llvm
cmake --build build\x64-assert
python test/run.py --conec build\x64-assert\conec.exe --conestd build\x64-assert\conestd.lib
```

(The Visual Studio project's `Debug|x64`, `x64\Debug\conec.exe`, keeps them too.)
A failed assert prints `Assertion failed:` on stderr and exits with a status
outside the `ErrorCode` taxonomy, so the scenario fails. A fix for one lands with
the scenario that reaches it, which fails only under this build.

## 5. Update expectations

Blessing records what the compiler actually produced as the new expectation.

```bash
python test/run.py --bless core
```

It rewrites exactly two things: the tail of each `//~` annotation in place —
column and quoted substring — and the `.out` file of a `run` scenario. Your
source, your code names, your caret runs, your `follow-on` flags and your
`cases.toml` are left alone, and so is any field that is still right, so the
diff is the size of the change. A substring it does have to rewrite becomes the
whole message; trim it back to the fragment that identifies the diagnostic if
you want one.

Read the failures first, bless second, then review the diff. **Bless checks
nothing; the review is the safety mechanism.**

Bless never adds an annotation and never deletes one. It cannot know the code
name of a diagnostic that appeared, and an annotation nothing produced may be a
regression rather than a stale expectation, so it reports both and writes
neither. It never adjusts a `diagnostics` count either: a changed set of
diagnostics is a decision, not a bless.

It refuses a scenario outright — recording nothing in it, while the rest of the
suite still blesses — in four cases:

- **The exit status changed.** Something behavioral broke; do not work around it.
- **The run crashed**, timed out, or was killed by the output budget.
- **Two annotations on one line share a code and cannot be told apart.** Bless
  pairs an annotation with a diagnostic by code and line, and falls back on the
  quoted substring when a line carries two of one code. Where that still leaves
  a choice it refuses rather than guess, and names the group. Give the
  annotations substrings that distinguish them.
- **The scenario is marked `xfail`.** Its expectations record a defect rather
  than claim to be current.

After a syntax change: rewrite sources, bless the whole suite, review. A correct
rewrite comes back green.

## Not doing

Deliberate exclusions, each with its reason. Reopen one on purpose, not by
accident — and update this list when you do.

- **No unit tests.** Everything reachable through the CLI; `--checktree` and
  `--verify` cover internal invariants. `--checktree` runs on every compile of
  any category, because what it looks for — a node an error path left with no
  type or no body — only appears where a diagnostic was reported. `--verify`
  runs on `compile` and `run`, where there is a generated module to verify.
- **No AST-dump assertions.** `--ir` output has no stability contract.
- **No WebAssembly tier** until there is a runtime to run against.
- **No performance or memory regression tests.**
- **Multi-object runtime scenarios only through `link`**, which compiles each
  package or C file alone and links its object in (section 3). Nothing else of separate
  compilation is exercised: there is no Congo run in the suite. Congo is
  checked by its own script, `tools/congo/test_congo.py`, which builds and runs
  programs against the packages folder's `libc`, `core`, `stdio`, `posix` and
  `geomath`, each compiled alone; and the packages' own tests are `congo test`'s,
  run from `packages/`, each against its package compiled alone.
