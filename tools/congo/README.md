# Congo, the Cone build tool

Congo builds Cone packages and programs. It reads a package's manifest, finds
every package the source imports, compiles each package **on its own** with
`conec`, and links the objects into an executable. It is version 1: Python 3.11
or later, standard library only, living in the Cone repository beside
`packages/` and the compiler.

```
congo new hello            make a program package, hello/
congo new geometry --lib   make a library package
congo init                 make a package of the folder you are in, named by the folder
congo init name --lib      the same, with a name (a file already there is not overwritten)
congo build                build the package this folder is in (debug)
congo build --release      the same, optimised, across its packages too (ThinLTO)
congo check                report the package's errors as a build would, writing nothing for it
congo native               say where each native library comes from, and its version and licence ("Native libraries")
congo run                  build it and run it
congo run hello.cone       build and run one lone file, no manifest needed
congo run --example tour   build and run examples/tour.cone of this package
congo run --example        list this package's examples
congo run -- a b           arguments after '--' go to the program
congo test                 build the package, run its tests, build its examples
congo test vec             only the tests and examples with 'vec' in their name
congo test --clean-passed  delete each passed test's and example's build folder
congo test --bless         write a new test's expected output from a run
congo bench                build the programs of bench/ in release, run each, save bench/results/<tag>.txt
congo bench --compare F    also print old, new and new/old against a results file F ("Benchmarks")
congo update               bring an installed Cone to the newest release ("Updating an installed Cone")
congo update --check       say what is installed and what is newest, and change nothing
congo update --rollback    go back to the release the last update replaced
congo clean                delete the package's build/ folder
congo clean hello.cone     delete a lone file's build
congo run -D FAST -D N=2   a constant for #defined and #define
congo build --no-cache     compile everything, whatever an earlier build left
congo build --no-cnmalloc  Windows: link the C runtime's heap, not cnmalloc (build, run, test, check, bench)
congo build --release --strip   no debug info, and no .pdb beside the .exe
congo build --release --no-lto  optimise each package alone, not across them at link time
congo test --release --lto      optimise across the packages in a test build too
congo test --allmethods         check every method of every instance, used or not
congo test --sanitize=address   build under a sanitizer (address, thread or leak; Linux only for now)
congo layout               build the package and print each struct's size, alignment, field offsets and
                           padding bytes (a struct padded by a quarter of its size or more is marked
                           PADDED); it changes nothing
congo publish              point an index registry at this package's current commit
```

`congo check` builds what the package imports, as `build` does, and runs `conec --check` on the package
itself: every error a compile of it gives, with the same exit status, and no object, no include file, no
cache entry and no link. It takes `--release`, `-D` and `--no-cache`, and prints `Checked`. Tests and
examples are not checked (`congo test` builds them). A marked package's kernels are checked too. A link
error (a missing C library, a symbol nothing defines) is not found, since nothing is linked. `check` runs
the compiler's analysis, generation and verification in memory, and stops before optimising and emitting.

`-D NAME` and `-D NAME=123`, given to `build`, `run`, `check` or `test`, are passed to
every `conec` compile of the build, the packages it imports included, where
`#defined("NAME")` and `#define("NAME")` read them in an `#if`
(`doc/manual/mod-generativity.html#meta`).

A native build carries debug information, release or debug: each function the
program defines, with its file and lines, so that a profiler can name the
functions of a release program. On Windows a link (`/DEBUG`), debug or release, writes it
as a `.pdb` beside the `.exe` (`build\release\hello.pdb`), which the program
does not read and a profiler (WPA, `llvm-pdbutil`) does; on Linux it stays in
the ELF. `--strip`, given to `build`, `run` or `test`, passes `--strip` to every
`conec` compile, so the objects carry none, and writes no `.pdb` (and removes
the one an earlier link left).

**cnmalloc** (row 1459): on Windows every program links cnmalloc's `cn.lib` in place of the C runtime's heap
(the Windows heap loses badly to it on concurrent allocation). Congo builds `cn.lib`, with
`packages/cnmalloc/shim/build-cn.ps1`, into a `cnmalloc` folder beside conestd, and puts it last on the link line,
where `_LINK_` would. It rebuilds only when its inputs change: `cnmalloc/cn.stamp` records the path, size and time of conec,
conestd and each cnmalloc source, and cn.lib is fresh while they match (file times are never compared with cn.lib's own,
since an install's times come from the zip). To opt out: `--no-cnmalloc` on `build`, `run`, `test`, `check` or `bench`; a `[build]` table in
`congo.toml` with `cnmalloc = false` (no program of the package takes it) or `nocnmalloc = ["alloc"]` (those tests or
examples, by name, do not: for a test that defines its own `malloc` family). A `_LINK_` that already names `cn.lib` is
respected: Congo adds none and says so once. Linux is opt-in for now (`CONGO_LINK_EXTRA`, packages/cnmalloc/README.md).

On Windows no link is incremental: Congo passes `/INCREMENTAL:NO`, debug and
release. It deletes the program before every link, so there is nothing to reuse,
and without incremental linking no `.ilk` is written and the `.exe` and `.pdb`
are smaller. `congo.toml` has no key for link options; to link incrementally all
the same, set the environment variable `_LINK_=/INCREMENTAL`, which `link.exe`
reads after Congo's own options, so it wins (the `LINK` variable is read before
them, and does not). A
WebAssembly or SPIR-V release build carries none either way. A debug build also
describes parameters and locals, and keeps each in its stack slot (conec's debug
passes promote none), so a debugger reads it anywhere in its function.

**Link-time optimisation** (ThinLTO) is on in a release build that `build` or
`run` makes, of a package, an example or a lone file. Every native compile is
passed `--lto` and writes ThinLTO bitcode, `<name>.bc`, where it would write an
object; the link is then preceded by one `conec --lto-link` over all the
packages' bitcode, which writes the objects (`<program>.lto/<i>.obj`) the linker
takes. The program is optimised as one: a call into another package is inlined,
a generic instance only one module uses is the program's own and specialised,
and what nothing reaches is dropped. A clean build is quicker and the program
smaller than without it. It costs a longer relink where much of the program
imports from what changed (the link makes those modules' objects again, and
keeps the rest in `<program>.lto/cache`); the measurements are in
`compiler/c/doc/phases/generation.md`, "Link-time optimisation". The GPU kernels
of a package are built as ever.

What decides, and where the build goes:

| Command | ThinLTO | Folder |
|---|---|---|
| `build --release`, `run --release` | yes, unless `--no-lto` or `--sanitize` | `build/release/` |
| `test --release`, `layout --release`, a `--sanitize` release build | only with `--lto` | `build/release-nolto/`, with `--lto` `build/release/` |
| `bench`, `check --release` | no (`--lto` is not taken) | `build/release-nolto/` |
| any debug build | no (`--lto` is refused; `--no-lto` changes nothing) | `build/debug/` |

A release build without ThinLTO has its own folder, `build/release-nolto/`, so
that neither build's files are the other's to rebuild, and a built program's
path is `build/release/` unless it was built without. `test` links one program
for each test and each would take its own ThinLTO link, so it leaves it off.
`--lto` with `--no-lto` is refused. `conec` run by hand keeps its own default,
off.

A build shows the warnings of the project's own packages and none of the library's (the
install's `packages` folder, or Congo's home), as Cargo does for dependencies; errors are always
shown. `--all-warnings`, given to `build`, `run` or `test`, shows them all. The package under
`congo test` is built as the project, so its own warnings show. A package whose `os` leaves out
the build's system is refused before anything compiles: `sdl runs on Windows only`.

`--allmethods`, given to `build`, `run` or `test`, passes `--allmethods` to every `conec`
compile. `conec` compiles a generic type instance's method, and a type's copy of a trait's
default, only if something refers to it (`compiler/c/doc/nodes/generic.md`, "Method bodies
on demand"), so a mistake in a method a program does not use goes unreported; with the
option every one is made and checked.

`--sanitize=address|thread|leak`, given to `build`, `run` or `test`, passes `--sanitize=<kind>`
to every `conec` compile, which marks each function it defines with `sanitize_address` or
`sanitize_thread` and adds that sanitizer's checks to the loads and stores in Cone code
(`leak` takes the address mark and checks none: it only looks for lost blocks at exit), and
adds `-fsanitize=<kind>` to the link line. The kind is on `conec`'s command line, so it is part of
every compile's build-cache key, and of the name of the shared build folder: a sanitized build
never stands in for a plain one. Linux only for now: on Windows Congo stops with "--sanitize is
Linux only for now". `conestd` is instrumented too: Congo builds a second copy beside the plain
one, in `conestd-sanitize-<kind>/libconestd.a` (its Cone module through `conec --sanitize=<kind>`,
its C files with `-fsanitize=<kind>`), rebuilds it when conec or a conestd, core or libc source
changes, and links it instead of the plain `libconestd.a`, which a plain build still links. The
C files, and the link, use `clang-23` or `clang` (`CONGO_SANITIZE_CC` names another), so the
sanitizer runtime is the compiler's own.

Run it as `tools/congo/congo` (a shell script) or `tools\congo\congo.bat`, or
as `python tools/congo/congo.py`. Put `tools/congo/` on `PATH` to type `congo`.

```
> congo new hello
     Created executable package hello (hello)
> cd hello
> congo run
   Compiling libc v0.1.0 (C:\src\cone\packages\libc)
   Compiling core v0.1.0 (C:\src\cone\packages\core)
   Compiling stdio v0.1.0 (C:\src\cone\packages\stdio)
   Compiling hello v0.1.0 (C:\work\hello)
     Linking build\debug\hello.exe
    Finished debug build\debug\hello.exe
     Running build\debug\hello.exe
Hello, world!
```

## Updating an installed Cone

`congo update` brings a Cone that `install.ps1` or `install.sh` installed to the newest release. It
works on the install this Congo runs from, wherever that is (`CONE_HOME` is the installers' setting and
is not read here). A checkout of the repository is not an install, and is updated with git.

It reads `latest.json` from https://cone.jondgoodwin.com, which names the newest release's commit, that
commit's time, and each system's archive with its SHA-256. Where the commit is the one in the install's
`VERSION`, it says so and stops. A release whose commit is older than the installed one is refused:
`--rollback` is the way back. Otherwise it downloads the archive, refuses it unless its SHA-256 matches,
unpacks it beside the install, and moves it into the install's place, so `PATH` and the links to
`conec` and `congo` point where they did.

`congo update --check` prints what is installed and what is newest, and changes nothing.
`congo update --rollback` swaps the install with the one the last update replaced, without the network;
run again, it swaps them back. One release is kept.

Beside the install, `<install>` being its folder:

- `<install>.previous/`: the release an update replaced. Delete it to take back its space; then there is
  nothing to roll back to.
- `<install>.update/`: the download and unpacking, gone when the run ends (a killed run's is deleted by
  the next).
- `<install>.lock`: an empty file, locked while an update or rollback runs.

A download or unpack that fails or is killed leaves the install as it was. On Linux the new folder and
the old are exchanged in one step. **Windows** has no such step, so the install is renamed to
`<install>.previous` and the new folder renamed into its place. Windows allows this while this Congo and
any `conec` are running, and refuses it while a terminal's current folder is inside the install or a
program holds one of its files open (then nothing changes). A build running at that moment can read
files of both releases: run it again. Should the machine stop between the two renames, the install
folder is missing: rename `<install>.previous` (after a rollback, `<install>.rollback`) back to it, or
run the install command again.

`CONE_UPDATE_URL` names another place to read releases from: an `https://` or `file://` URL, or a
folder, holding `latest.json` and `downloads/<hash8>/<archive>`; where it is set, `congo update` prints
the place before reading from it. Whoever can write there chooses what is installed, since the SHA-256
comes from the same place.

## A package

A package is a folder holding a manifest and `src/`. Nothing else is required.

```
hello/
    congo.toml          the manifest
    src/hello.cone      the root module's designated file, named for the package
    src/...             the root module's other files, and its submodules
    gpu/                optional: modules that run on the GPU too (below, "A package's gpu/ folder")
    tests/              the package's tests, one program each (congo test runs them)
    examples/           programs showing the package's API, each a lone file
    build/debug/        what a build writes; build/release/ for --release (release-nolto/ without ThinLTO)
```

There is no include file to write: a library's build generates it (below,
"Include files").

- **`src/<name>.cone` is the root**, where `<name>` is the package's name as the
  manifest gives it. The outer folder's name does not matter.
- **Under `src/` the module rules are the compiler's, unchanged** (the reference
  manual's *Modules* page): the other `.cone` files in `src/` are files of the
  root module, a file opening with its own `mod` line is a one-file submodule, a
  subfolder holding its own designated file (`src/fmt/fmt.cone`) is a submodule,
  and any other subfolder is organisational, its files joining the module around
  it.
- **The compiler never sweeps a Congo package's folders.** Its own folder sweep
  starts only from a designated file named for its folder, `<folder>/<folder>.cone`,
  and `src/hello.cone` is not that — `src` is not `hello`. So Congo walks the
  folders itself and hands the compiler every file by name in the build
  description, and the root's name comes from the manifest, not the folder.
- **Build output goes in the package, in `build/<mode>/`**: each package's build
  description, each package's object, each library's generated include file,
  each compile's key (below, "What a build does"), and the executable,
  `build/debug/<name>.exe`. The packages a program imports
  are compiled into the program's `build/<mode>/` too, so a registry folder is
  only ever read. `congo clean` deletes the folder, include files and all.
- **A package's example programs live in its `examples/` folder**, which no
  build of the package reads. Each is a lone file, run with
  `congo run examples/<file>.cone` or, inside the package, `congo run --example
  <file>` (with no name it lists them; the package is resolved as the first
  does), and imports the package by name like any
  other program, so the package is found through the registries: the
  examples of `packages/geomath` run as they stand, while a package in no
  registry cannot yet run its own that way (`congo test` builds them, below,
  since it finds the package under test first). `congo new` does not make the
  folder.
- **A package's tests live in its `tests/` folder**, which no build of the
  package reads either: below, "Testing a package".

## The manifest: `congo.toml`

```toml
[package]
name = "hello"
version = "0.1.0"
output = "executable"
```

| Key | Value |
| --- | --- |
| `name` | the package's name, a Cone name; the root is `src/<name>.cone` |
| `version` | `MAJOR.MINOR.PATCH`. Recorded and checked for form; never compared yet |
| `output` | `"executable"` or `"library"`: what the package builds into |
| `quiet` | a list of the package's test names (`quiet = ["pipeline"]`) that depend on timing and fail when the machine is loaded. `congo test` runs them last, one at a time, with nothing else running (below, "Testing a package"). Optional; each name must be a file in `tests/` |
| `os` | the systems the package runs on, from `"windows"`, `"linux"` and `"macos"` (`os = ["windows"]`). Optional: `["windows", "linux"]` where it is not written. `congo test` on a system the list leaves out prints `<name>: skipped, [package] os is ...` as its Result line and runs nothing, counting it neither passed nor failed; the nightly Linux run lists such packages as skipped, with the comment above the `os` line as the reason; the library catalogue prints the systems beside each package; and `tools/platforms/package_platforms.py static` fails a package that claims Linux but has `@c(system)` externs with no `#os` guard, or imports a package that does not claim Linux |
| `reaches` | the heavy packages the package's library may reach (`reaches = ["sdl", "vulkan"]`). Optional: none where it is not written. A heavy package is one whose `[link]` or `[native]` names a library not every system has (`sdl`, `tls`, `quic`, `llvmc`), and `vulkan` and `openxr`, which open a loader. The library is the `import` lines of `src/` and `gpu/`, followed through every package they name; tests and examples are not part of it. Congo checks only the form; `tools/platforms/package_platforms.py static` fails a package that reaches one it does not list, naming the chain of imports, and one that lists one it no longer reaches. Nothing is inherited: each package lists its own, and a package does not list itself. It switches nothing on or off |
| `targets` | what the package may be compiled for: `"native"`, the machine Congo runs on, and `"gpu"`. `["native", "gpu"]` marks a library for the GPU, all of it (below, "Kernels for the GPU"); a package with GPU code beside the rest puts it in its `gpu/` folder instead, and names no target for it. Optional: `["native"]` where it is not written |

A package that needs C libraries linked adds a `[link]` table (below, "C
packages"):

```toml
[link]
libraries = ["SDL3", "user32"]
paths = ["clib"]
runtime = ["SDL3"]
```

| Key | Value |
| --- | --- |
| `libraries` | the C libraries to link, each by its bare name: `SDL3`, not `SDL3.lib` or `libSDL3.a` |
| `paths` | folders the linker searches for them first; a relative one is relative to the package folder. Optional |
| `runtime` | the DLLs a program using the package loads when it runs, each by its bare name: `SDL3` for `SDL3.dll`. Congo copies them beside every program it links (below, "Runtime libraries"). Optional |

**What differs by system goes in a section of `[link]` for that system**:
`[link.windows]`, `[link.linux]` and `[link.macos]`, each with the same keys.
The plain `[link]` applies on every system, and the section for the system
Congo runs on adds to it: each list is the plain one's entries, then the
section's. A section for another system contributes nothing (it is still
read, so a mistake in it is found on every machine). A package with nothing
common writes no plain `[link]`:

```toml
[link.windows]
libraries = ["crypt32"]
```

A library that is not the OS's own (OpenSSL, SDL3) is declared in a `[native]`
table instead, by name and version (below, "Native libraries").

That is the whole manifest (`[package]`, `[link]`, `[native]` and `[build]`);
any other key or table is an error. **There is no
dependencies section**: the `import` lines in the source are the dependency
list, and the registries say where each dependency is.

`output` decides executable versus library. A module trait on the root's `mod`
line (`mod hello is Shell;`) says something else — that the program conforms to
the framework that calls it — and Congo does not read it.

## Imports, the registries, and the machine config

Congo reads the **header** of every module's designated file: its leading
comments, its `mod` line, its `import` lines, and nothing after them. That is
the language's rule too: a module's designated file opens with its `mod` line,
and the module's imports come right after it, ahead of everything else. A file
of a folder module other than its designated file has no `mod` line, and so no
imports: Congo reads its header only to see that it has no `mod` line. An
`import` further down, or in such a file, is not seen by Congo; the compiler
refuses it (`ErrorImportLate`), and reports it too as an import the build
description gives no line for.

An import names a module. Congo answers each one this way:

1. `core` is the prelude, which every module has without importing it.
2. In a submodule, the name of a sister module is answered inside the package;
   Congo leaves it to the compiler. Any other name no registry answers is taken
   as a name of the parent, which is a loop (below).
3. Otherwise it is **another package**, looked up by name in the registries.
   An import of the root module that no registry answers is an error naming the
   folders searched. An import by quoted path is an error: a Congo build imports
   packages by name.

**A registry is a folder of package folders**, each subfolder with a
`congo.toml` being one package, known by the name its manifest gives. Congo
searches, in order:

1. the Cone repository's own `packages/` (`core`, `stdio`, `libc`, `posix`,
   `sdl`, `vulkan`, `openxr`, `gpu`, `geomath`, `mesh`, `sculpt`, `noise`, `testing`, `collections`, `arena`, `pool`, `collector`, `thread`, `render`, `window` and `frame` are
   there), then
2. each folder the **machine config** lists.

The machine config is `config.toml` in the Congo home, which is the folder
`CONGO_HOME` names, else `~/.congo` (`%USERPROFILE%\.congo` on Windows):

```toml
[registry]
folders = ["D:/cone/mypackages", "~/cone/vendor"]
```

A relative folder is relative to the config file. The first package of a name
found wins. There is no version choice yet: the copy the registries find is the
one used.

### Index registries: a package fetched by name

A registry of the other kind is an **index**: a git repository of one TOML file
per package, `<name>.toml`, which says where the package's source is. Indexes
are listed in the machine config, and are searched after every folder, in the
order listed, for a name no folder holds:

```toml
[registry]
folders = ["D:/cone/mypackages"]
indexes = ["https://example.com/team/registry.git"]
```

An index file holds four keys, and any other is an error:

```toml
name = "noise"
git = "https://github.com/jondgoodwin/cone.git"
commit = "0123456789abcdef0123456789abcdef01234567"
path = "packages/noise"
```

`git` is the repository the source is in, `commit` the one full commit hash
that is fetched (a push to that repository changes nothing a build gets), and
`path`, which may be left out, the package's folder in that repository, since
one repository can hold many packages (the Cone repository does). The file is
named for the package, and the manifest at `path` must name the same package.

Before a build, Congo's **restore** step walks the imports of the package, and
of each package it imports, and for every name no folder holds asks the
indexes. A package found is fetched by `git`: the repository at that commit,
alone (`--depth 1`), into `<Congo home>/src/<repository>-<hash>/<commit>/`,
shared by every package of that repository at that commit, and taken from there
on later builds. The build then resolves every import as it always did, so a
fetched package is built, linked and cached like any other; `core` is fetched
too when no folder holds it. An index is cloned into `<Congo home>/registry/`
the first time a name needs it and brought up to date once in each run that
looks in it; with no network the clone already there is used, with a warning.
Nothing is looked up when no index is configured.

**Congo needs `git` on `PATH` for this, and uses whatever credentials git has
for the URLs**, which is how an index and the repositories it names can be
private. It never prompts for a password: with none, git fails and Congo says
so. The fetched packages are plain checkouts: a package whose C library is not
in the package itself (`tls` expects OpenSSL under the repository's `deps/`,
which `tools/deps/fetch.py` fills) has to be set up as it says before it builds.

```
congo publish                 write <name>.toml for this package into the first index, and push it
congo publish --registry URL  the same, into this index (its URL, or a folder)
```

`congo publish`, run in a package's folder, records where the package is: the
remote `origin` of its repository, its folder in it, and the current commit.
It refuses a package with uncommitted changes, and a commit on no remote
branch, since nobody could fetch it. Publishing again moves the pin; it is for
whoever can push to the index, which is whoever git lets. `tools/registry/make_index.py`
writes the entries for the Cone repository's own packages at one commit, and
`tools/registry/exit_bar.py` is the clean-machine test of all this.

**Imports between packages must not loop.** Congo orders the packages so that
each is built after everything it imports, and refuses a loop, naming it:

```
congo: error: import loop between packages: ping -> pong -> ping. Imports between
packages must not loop (ping imports pong at ...\ping.cone:3; pong imports ping at ...).
```

**Nor between the modules of a package** [Jon 23 Sep]. From the same header
scan, a module depends on each sister it imports or extends (`mod a extends b`
is read from the `mod` line), on its parent where it imports a name no registry
answers — a name of the parent — and on each of its own submodules. So a child
importing a name of its parent is a loop of two:

```
congo: error: import loop between modules of package tree: tree -> tree.parser -> tree.
Imports between modules must not loop (tree contains tree.parser; tree.parser imports
shared of tree at src\parser\parser.cone:3). A module may not depend on a module that
contains it: move what they share into a sister both import.
```

The compiler refuses the same loops with the same shape of message
(`ErrorImportLoop`), which is what a direct `conec` run meets.

## Include files

**Every package is compiled on its own, and imported only through its include
file**, which that compile **generates** from the package's own source:
`build/<mode>/<name>.cone`, beside the package's object, in the build folder of
the package being built. Congo compiles each package before whatever imports
it, and every importer's build description names that generated file, never one
written by hand; `core`'s and `stdio`'s are generated the same way. A
`<name>.cone` left at a package's root from before is not read, and Congo warns
that it is not. The include file is Cone source, the package's root module as
an importer needs to see it, with a banner saying it is generated:

- each function, method, operator and global the package's object defines is
  declared `extern` and without a body, and spelled with the package's Cone
  name, which is the name its object exports;
- its types are written with their fields, and what an importer must have the
  body of — an `inline` or generic function, a generic type's methods, a macro,
  a generator an importer can reach (a function or method declared `yields`,
  `pub` or named by such a body: the importer makes its struct and frame from the
  body) — is written whole;
- a private name that such a body reaches is declared too;
- a global whose members the package folds into its namespace
  (`pub var config: Config = ... pub use *;`) is declared `extern` with the same
  clause (`pub extern var config: Config pub use *;`), so an importer reaches
  the folded names as the package does;
- what the root reaches in one of the package's submodules — a type a public
  function names, what an `inline` body calls, what a `pub use` re-exports — is
  declared in a private nested block, `mod vec { ... }`, holding only that, so
  a package laid out as a root re-exporting its submodules' API works as it is.
  No importer can name the submodule itself;
- a comment such as `//#line 24 "loc.cone"` marks each line where the file's
  lines stop being the source's, so an error or a panic in a body a program
  compiles from the include file names the package's source file and line.

**An include file is a module file like any other** [Jon 25 Sep]: it opens with
its `mod` line, and its imports follow. So a package whose public functions
take or return another package's types imports that package in its include
file, as its source does:

```
mod a;

import b;

pub extern fn start(n: i64) b.Counter;
```

A program that imports `a` alone can then use the `b.Counter` that `start`
returns, its fields and its methods, without importing `b`. It cannot name `b`
itself: `b` is a name of `a`'s include file, private to it unless the import
says `pub`. A program that wants `b`'s names writes `import b`.

A build of any program that prints leaves `build/<mode>/stdio.cone` to read as
the example. Since it is generated on every build from the source, it cannot
fall out of step with it. The reference manual's *import and extern* page,
"Declaring a Cone package", is the rule, and `compiler/c/doc/nodes/module.md`,
"Generating the include file", is how it is made.

## C packages

A **C package** wraps a C library, so that a program imports it by name and
writes no C declarations of its own. Its source is `src/<name>.cone`, a C-named
module (`@c` on its `mod` line) declaring what the library defines, and its
manifest names the library:

```
winstr/
    congo.toml          [package] ... and [link] libraries = ["shlwapi"]
    src/winstr.cone     mod @c("Str") winstr;  pub extern { fn ToIntA(s: *u8) i32; }
```

- **Its include file is generated, as any package's is.** A C library's
  declarations are already an include file's shape (public, no bodies, the
  symbols supplied elsewhere), so the generated file is the source with its
  banner, `@c` line and all. It used to be the source itself; one rule for every
  package is simpler, and a C package may now hold a Cone helper beside its
  declarations, which its own object defines.
- **It is compiled and linked like any package.** Compiled on its own, a module
  of `extern` declarations is an empty object, as `core`'s is; Congo links it
  rather than skipping it, which keeps it right when the `@c` module holds a Cone
  body too.
- **Every library a package of the build names is linked into the executable**,
  once each, after the objects and `conestd`, in the order the objects are:
  the program's first, then what it imports (a package's plain `[link]` ones
  before those of its section for the system). On Windows `SDL3` becomes `SDL3.lib`
  and each path `/LIBPATH:`; elsewhere `-lSDL3` and `-L`. The linker looks in
  `[link] paths` first, then where it always looks: on Windows the folders the
  `LIB` environment variable lists, which Visual Studio's environment sets to
  the Windows SDK's (so `user32`, `shlwapi` or `synchronization` need no path);
  on macOS Congo adds Homebrew's `lib` folder after them (`HOMEBREW_PREFIX`'s,
  else `/opt/homebrew`).
- **Any package may have `[link]`**, a program's too. A program importing a C
  package names nothing itself: `frame/examples/spin.cone` imports `sdl`
  (through `window`), and its manifest names `SDL3`.

A library that is not installed is the linker's to report, and Congo adds which
package named which library.

**The packages folder holds two C packages**, `libc` (the ISO C library) and
`posix` (the POSIX functions beyond it, built on `libc`): raw bindings, C names,
C types and C strings, Windows first. They name no `[link]` library, since the C
runtime they bind is on every link line already. `core` imports `libc` for its
allocator, so every build compiles `libc` first. `samples/oslayer` is a tour of
both, and each package's source says what it binds and how. `geomath`, 2-D
and 3-D math in Cone, is built on `libc` for its trigonometry and on
`collections` for the lists its polygon functions return, and its example is
`packages/geomath/examples/tour.cone`. `mesh`, over `geomath`, holds the
surfaces: indexed triangles, the editable half-edge mesh, their generators
and `.obj` export; its example is `packages/mesh/examples/cage.cone`.
`sculpt`, over `mesh`, builds solids procedurally: profiles, paths with
rotation-minimizing frames, extrude, lathe and sweep, and the bend, twist,
taper and curve deformers, and Catmull-Clark subdivision; its examples are
`packages/sculpt/examples/pipe.cone`, `pipedemo.cone` (the pipe smoothed at
three levels of detail) and `creasedcube.cone`. `noise`, over
`geomath`, is coherent noise seeded by integer hashing (PCG hashes, value,
gradient and cellular noise, fractal sums, domain warp, Phacelle stripes),
with a Slang twin, `noise.slang`, for shaders; its example is
`packages/noise/examples/images.cone`, which writes BMPs, and its README
holds the determinism rules.

One more binds a library beyond the C runtime, and names it: `sdl` (SDL3: a
window for Vulkan, its events and clocks, and loading Vulkan; `[link]` names
`SDL3`, which is not part of the Windows SDK, so the `lib\x64` folder of
SDL3's development kit must be on `LIB`; its `runtime` names `SDL3` too, so
Congo finds `SDL3.dll` in that folder and copies it beside every program that
imports `sdl`, at any depth). `window` opens its window through
`sdl`, and `frame`, the loop a world runs in, drives it, so building
`frame`'s example, as `congo test` does, needs `SDL3.lib` on `LIB`, and
running it needs a display. The tests of `sdl`, `window` and `frame` push
events through SDL's own queue and need `SDL3.dll` but no display.

`vulkan` binds Vulkan 1.3 and links nothing: every function is found at run
time through the `vkGetInstanceProcAddr` SDL hands out, so no Vulkan SDK is
needed. `gpu`, the thin WebGPU-shaped layer over it, draws into a window
`window` opens for Vulkan, and `render` draws lit meshes through `gpu`.
Their layout, constants, loader, camera, image and LOD tests run anywhere;
`vulkan`'s `runtime` test, all of `gpu`'s (`headless`, `pipelines`,
`offscreen`), `render`'s `offscreen` and `noise`'s `parity` run against the real Vulkan loader
with no window, so testing `packages/` needs a GPU driver with Vulkan 1.3
and SDL3's `lib\x64` folder on `LIB`, but no display. The shaders of `gpu` and `render`
are Slang compiled ahead of time to SPIR-V, committed and embedded in the
Cone source (`tools/shaders/`), so building and testing needs no Vulkan SDK
either; where the SDK's validation layer is installed, the tests run under
it, synchronization validation included, and fail on any message.
`render`'s example `pipevk.cone`, the pipe demo, imports `sculpt` and
`window` besides.

`openxr` binds OpenXR the way `vulkan` binds Vulkan and links nothing: the
first use of the package (`openxr.load()`, which `openxr.available()` calls)
opens `openxr_loader.dll` at run time, so a program that never opens a headset
never asks for it, every function is found through `xrGetInstanceProcAddr`,
and `openxr.available()` is false on a machine without the loader. No loader,
header or runtime is in the repository. Its tests (`layout`, checked against
the C compiler's layout of Khronos's own headers, `constants`, `loader`,
`noruntime`, `lazy`) need neither a loader nor a runtime. `renderxr` imports it
for `Headset`, which draws into a headset's swapchain images and can mirror
the left eye into a window; that and `openxr`'s `probe` example need a runtime
to run, so `congo test` only builds them: run them by hand, for Meta's PC
simulator with `XR_RUNTIME_JSON` and `PATH` set for that one process
(`xrstereo --mirror` opens a small window).

`sync` (the futex and the locks built on it, which `thread` imports) is Cone
code over `extern` declarations of the C runtime and Windows, not a C package.
Its futex calls `WaitOnAddress` and its wakes on Windows, which the Windows
SDK's `Synchronization.lib` defines and the C runtime's default link line
lacks; so `sync`'s own `[link.windows]` names `synchronization`, and a program
that imports nothing that needs it takes nothing from it. The same goes for
`process` (`shell32`, whose `CommandLineToArgvW` its `args` calls on Windows)
and `iocore` (`ws2_32` and `ntdll`, Winsock and the wait completion packet): each names its Windows
SDK libraries in its own `[link.windows]`. Congo's Windows link line adds
only the C runtime's, `msvcrt.lib` and `legacy_stdio_definitions.lib`, which
belong to the toolchain and not to any package. A release link on Windows also
says `/OPT:REF,ICF` (given by name: `/DEBUG`, which it also says unless the build
is `--strip`ped, would turn the folding off by default), so the linker drops what nothing reaches and folds
identical functions: the net under the compiler's keeping each of a release
program's generic instance functions as the program's own copy
(`--private-instances` caps that by size). A release link on Linux says
`-Wl,--gc-sections`, and on macOS `-Wl,-dead_strip`, to the same end (the compiler
gives each symbol a section of its own); a debug link says neither. `tls` is the example of a
package whose libraries differ by system, with no plain `[link]`: on Windows
OpenSSL's import libraries and `crypt32`, on Linux the system's `ssl` and
`crypto` (Ubuntu's `libssl-dev`).

## Runtime libraries

A program that calls into a DLL needs the DLL where Windows looks when the
program starts: beside the program, first. A package's `[link] runtime` list
names the DLLs its importers need, and **Congo copies each one into the
folder of every executable it links**: `congo build` and `congo run`, a lone
file's build, and each test and example `congo test` builds (each in a folder
of its own, so the DLLs go beside each). A library's own build links nothing
and copies nothing.

**An importer inherits the list.** The DLLs copied are those of every package
of the build, at any depth, each once, in the order the libraries are linked:
a program that imports `window` gets `SDL3.dll`, which `sdl` names, and a
program importing a TLS package gets OpenSSL's DLLs, naming nothing itself.

**Where Congo looks for a DLL**, `<name>.dll`, the first copy found being the
one copied:

1. the folders the build's `[link] paths` and `[native]` paths name, in the order
   the linker is given them, the folders of a fetched native library (below,
   "Native libraries") among them;
2. each folder in the **fetched-dependencies folder** (`deps/` at the
   repository's root, or the folder `CONE_DEPS` names), by name: where
   `python tools/deps/fetch.py` puts the prebuilt libraries it fetches,
   pinned and verified (`deps/openssl/` holds OpenSSL 3.5's `libssl-3.dll`
   and `libcrypto-3.dll`, with their import libraries; the script's header
   says what it fetches and how it checks it). Packages no longer need it for
   OpenSSL (their `[native]` fetch does it); only `tools/deps/build_ngtcp2.py`
   still builds over it. Git ignores the folder;
3. the folders `LIB` lists, where an import library's own DLL usually sits
   beside it (SDL3's development kit keeps `SDL3.dll` beside `SDL3.lib`);
4. the folders `PATH` lists.

**A DLL found nowhere is an error** naming the DLL, the package whose list
names it, and the places searched; the program is not linked, and one an
earlier build left is removed:

```
congo: error: tls's [link] runtime names libssl-3, but libssl-3.dll is in none of
the folders Congo looks in: [link] paths (none), then each folder in C:\src\cone\deps
(python tools/deps/fetch.py fills it), then the folders LIB lists, then the folders
PATH lists
```

**A DLL is copied only when it has changed**: where the copy beside the
program is the same, byte for byte, it is left alone. Each copy made prints a
`Copying` line naming where it came from (a test's or an example's does not).

Windows only: elsewhere the list is read and checked, and nothing is copied.

## Native libraries

A package that wraps a C library declares the library **by name and version**
in `[native.<name>]`, and never copies it into its own tree. The rule (design
chat, 22 Dec 2026):

1. A package declares each native library it needs by name and version.
2. **The system's copy is the default.**
3. Where the system lacks it, or has too old a version, the package names a
   **pinned, hash-verified download**. Congo fetches it, checks it and caches
   it, the same way for every package.
4. **Every build reports** each native library's version, where it came from,
   and its licence.

(Building from source as the fallback is not built yet.) `[link]` stays, for
the OS's own libraries (`ws2_32`, `crypt32`) and for anything not yet moved.

```toml
[native.openssl]
version = "3.0"                  # the least version the package works with
licence = "Apache-2.0"
install = "apt install libssl-dev"   # said when the system has none

[native.openssl.linux]
libraries = ["ssl", "crypto"]    # found on the system

[native.openssl.windows]
libraries = ["libssl", "libcrypto"]
runtime = ["libssl-3", "libcrypto-3"]

[native.openssl.windows.fetch]   # Windows has none: this is the download
url = "https://raw.githubusercontent.com/python/cpython-bin-deps/openssl-bin-3.5.9/amd64/"
version = "3.5.9"                # what the pin is: never less than `version`
signer = "Python Software Foundation"
files = [                        # a folder URL: each file, its SHA-256 and its name
  "8957...  libssl-3.dll",
  "0175...  libssl.lib",
]
```

| Key | Value |
| --- | --- |
| `[native.<name>]` | a Cone name, the library's own (`openssl`, `sdl`, `llvm`), not the package's |
| `version` | required, plain only: the least version the package works with, `"3.5"`; compared by its numbers (`3.10` is later than `3.9`) |
| `licence` | required, plain only: an SPDX identifier or expression, reported as it is written |
| `libraries`, `paths`, `runtime` | as in `[link]`, plain (every system) and in `.windows`, `.linux`, `.macos`, which add to the plain ones. `paths` are relative to the package folder |
| `pkgconfig` | the pkg-config module to ask the version and folders of; the library's name where not written; `""` says there is none |
| `install` | free text said when the system has no copy and no fetch is named: what usually has it |
| `[...<system>.fetch]` | the download for that system, only inside a system's section: `url`, `version`, then either `sha256` (and `root`, the folder inside the archive that holds the files) for a `.zip`, `.tar.gz`, `.tgz` or `.conda` (conda-forge's package; unpacking it needs Python 3.14 or the `zstd` program) at `url`, or a `files` list for a folder URL, each entry a file's SHA-256, a space and its name (the name is appended to the URL). It is a list, not a table of `name = hash`, because the Cone Congo's TOML reads no quoted keys. Optional `paths`, the folders of the fetched tree that hold libraries and DLLs (`["."]` where not written), and `signer`, the Authenticode signer each fetched `.dll` must have (Windows) |

Two packages that declare one library (`tls` and `quic` both declare `openssl`)
are linked once: the higher `version` wins, and its section is used.

**How a library is found**, at link time (never when the manifest is read, so
`congo check` never touches the network):

- **Windows**: the OS's own libraries are always there. A native library with a
  `fetch` is fetched; one with none is looked for as `<library>.lib` in its
  `paths`, then in the folders `LIB` lists (as `[link]` does), and a library
  found nowhere stops the link naming it (a program says `needs sdl`).
- **Linux and macOS**: `pkg-config --modversion` and `--libs-only-L` for the
  module; failing that, the `paths`, on macOS Homebrew's `lib` folder, and the
  linker's search (`cc -print-file-name`), with the version `unknown` (accepted, and reported as unchecked). A
  library missing, or older than `version`, is fetched if a fetch is named for
  this system. Otherwise the build stops with a message naming the library,
  the version wanted, the version found and the package that usually has it
  (the `install` text).
- **A system no section names** (and no plain `libraries`) links nothing for
  that library, so a program built there fails to link with undefined symbols,
  which is a failure and not a skip. So name every system a program using the
  package is built on, whether or not the package's `os` lists it: `sdl` names
  Linux, though its `os` leaves Linux out.

**A fetch is pinned and verified.** Each file (or the archive) is downloaded
into the cache once, to a `.part` file, and its SHA-256 is checked before it is
put in place; a download that fails the check is not kept. A cached file is
checked again **every time it is used**, and one that no longer matches is an
error, never skipped. A `signer` is checked on each `.dll` through PowerShell's
`Get-AuthenticodeSignature`. The cache is `%LOCALAPPDATA%\congo\native\` on
Windows and `~/.cache/congo/native/` elsewhere (`CONGO_NATIVE_CACHE` names
another folder), one folder for each name, version and hash:
`openssl/3.5.9-<12 hex>/`. An archive is kept as downloaded and extracted once
beside it, refusing any path that leaves the folder. With the copy cached, a
build uses **no network**; with no network and no copy, the build stops
saying what to download from where. A fetched library's runtime DLLs are copied
beside the program as `[link] runtime` DLLs are (above). Linux fetched shared
libraries are linked by their path but not put on a run path: `quic` fetches
OpenSSL 3.5 on Linux, and its `build_ngtcp2.py` copies the libraries it needs
beside ngtcp2.

**Every build reports.** A build that links writes `build/native.txt` (beside
`debug/` or `release/`), one line for each native library of the program and
what it imports, sorted by name, four tab-separated fields:

```
openssl	3.5.9	fetch https://raw.githubusercontent.com/python/cpython-bin-deps/openssl-bin-3.5.9/amd64/ sha256:feb22e96...	Apache-2.0
sdl	unknown	system C:\SDL3\lib\x64	Zlib
```

Name, version, source and licence. The source is `system` and the path or
module that found it, or `fetch`, the URL, and the SHA-256 of the pin (for a
`files` list, the SHA-256 of its sorted `name=hash` lines). `congo native`
prints the same for the package in this folder (or one lone file) and what it
imports, with nothing compiled; a fetch is done if it has to be.

**When a library is missing on a system**, a package author adds a section for
that system: `[native.<name>.linux]` with the library names the system's
package provides, and an `install` line that names that package. If the library
has no system package, or the system's is too old, add a `fetch` with a pinned
URL and hashes (take the SHA-256 of each file from the download you checked by
hand, and the signer from its signature). Prebuilt downloads only; building
from source is a later step.

## Kernels for the GPU

**GPU compatibility is declared per package, and Congo enforces it before
compiling** [Jon 3 Oct 2026]. A library marks itself in its manifest:

```toml
[package]
name = "gpusample"
version = "0.1.0"
output = "library"
targets = ["native", "gpu"]
```

The spelling is a placeholder. `targets` must name `"native"` (a package for
the GPU alone is not built yet), and only a library may name `"gpu"`: a
program has a `main`, which a GPU does not run, so a program's kernels go in
its `gpu/` folder (below), or in a library it imports. Marking suits a library
that is GPU-safe throughout (`noise`, `geomath`, `sdf`, `libc`); a package
whose GPU code sits beside code that is not uses a `gpu/` folder instead.

**A marked package's kernels are its compute entry points**, written in its
`src/` like any function (`fn @compute(64) shade(inv: Invocation, ...)`; the
reference manual's *GPU Compute* page). There is no list of them: Congo reads
a marked package's source to its end, with the header scan's tokens, for
`fn @compute`, so one in a comment or a string does not count. Compiled for
the CPU, the package is what it always was, each entry point an ordinary
function, the kernel's twin. A marked package with entry points is also
**compiled for the GPU, into `build/<mode>/<name>.spv`**, beside its object:
one SPIR-V module for Vulkan 1.3 (`conec --triple=spirv1.6-unknown-vulkan1.3`)
holding every kernel of the package, each named as its function is. A marked
package with none, such as `geomath`, has nothing to build for the GPU.

```
> congo build
   Compiling libc v0.1.0 (C:\src\cone\packages\libc)
   Compiling core v0.1.0 (C:\src\cone\packages\core)
   Compiling geomath v0.1.0 (C:\src\cone\packages\geomath)
   Compiling gpusample v0.1.0 (C:\src\cone\packages\gpusample)
   Compiling gpusample v0.1.0 for the GPU (C:\src\cone\packages\gpusample)
    Finished debug library object build\debug\gpusample.obj and kernels build\debug\gpusample.spv
```

**Every package a GPU build imports must be marked**, at any depth. Before
anything is compiled, Congo refuses each one that is not, with the imports
that pulled it in:

```
congo: error: kern is compiled for the GPU, and so is every package it imports, each of
which must be marked for the GPU with targets = ["native", "gpu"] in its congo.toml; these
are not:
    plain: kern imports mid at src\kern.cone:3; mid imports plain at C:\pkgs\mid\src\mid.cone:3
    loose: kern imports loose at src\kern.cone:4
```

The check is made for each package compiled for the GPU, and for a marked
package being built, kernels or none, so a marking that cannot hold is found
where it is written. `core`, the prelude, is imported by nobody and is not
asked. `libc` is marked, since `geomath`, `noise` and `sdf` import it for their
maths: its functions are declarations with no bodies, and which of them a
kernel may call is the compiler's to say (its maths, as a GPU's built-ins; the
rest refused). Inside a marked package, what a GPU cannot do is the compiler's
to refuse too, as an error where it is written; Congo decides only which
packages may be compiled for the GPU. `libc`, `geomath`, `noise`, `sdf` and
`gpusample` are marked.

**Each package a kernel imports is compiled from its source, not against its
include file.** On a GPU every function is inlined into the kernel that calls
it (the memory-kinds ruling, 3 Oct), so a kernel's build needs the bodies of
what it calls, and the include file has none. `conec` compiles from source
every package it finds on its package search path (`compiler/c/doc/nodes/module.md`,
"The packages folder"), so the GPU build is the one compile Congo does not
describe: it writes `build/<mode>/gpu/<name>/<name>_gpu.cone`, a module of one
line that imports the package, and compiles that alone for the GPU, with
`--path` naming the folder each package of the build is in (the packages
folder aside, which `conec` searches last anyway) and `CONE_PACKAGES` the one
`core` came from. Only what a kernel reaches is generated, since everything
else is inlined nowhere and dropped. `conec` finds a package by its folder's
name, so Congo checks first that it will find each one where Congo did, which
needs a package compiled for the GPU to be in a folder named for it:

```
congo: error: kern's GPU build compiles kern from its source, which conec finds by its name
on its package search path (C:\pkgs, C:\src\cone\packages): there it finds no kern, not
C:\pkgs\kernels\src\kern.cone; it looks for a package in a folder named for it, and kern is in
C:\pkgs\kernels
```

**A program finds the kernels beside it.** Every program Congo links gets the
`.spv` of each package of its build that has kernels, at any depth, copied
into its folder as a runtime DLL is (above): `congo build` and `congo run` of a
package or a lone file, and each test and example `congo test` builds. A
program's build compiles those packages' kernels as it compiles the packages,
so a program that imports `gpusample` needs nothing more. `gpuwork`'s
`readSpirv` reads one from the program's own folder, wherever the program is
run from:

```
let spirv = readSpirv("gpusample.spv");
var kernel = Kernel.make(&device, spirv.view(), "shade", &[READ, READ, READ_WRITE]);
```

A kernel binds its buffers in the order of its parameters, and its error
buffer after them (the *GPU Compute* page), which gpuwork gives each dispatch
and reads itself. `packages/gpusample` is the
sample: a kernel over `geomath`, and a test, `tests/dispatch.cone`, that loads
it, runs it on the GPU and as its twin on the CPU, and compares the two.

**`congo test` validates a package's kernels**, where it has them, with the
Vulkan SDK's `spirv-val --target-env vulkan1.3`, and counts that as a test:
`kernels gpusample.spv ... valid`, or `FAILED` with what `spirv-val` said.
Where `spirv-val` is not on `PATH` the kernels are only built, and the line
says so; that is never a failure. A name filter (`congo test vec`) skips it.

### A package's gpu/ folder

**A package's GPU half goes in a `gpu/` folder beside `src/`** [Jon 3 Oct
2026]. A part of a 3-D world is often both: code that runs on the CPU and
calls into the GPU, and the kernels it dispatches. The CPU half is `src/`, as
always. The GPU half is `gpu/`, and **being in the folder is what marks it**:
no manifest key, and no marker on any function. Congo checks everything in
`gpu/` against the GPU's rules, compiles it into the package for the CPU, so
that `src/` calls the same functions and both halves share one declaration of
each buffer's struct, and compiles it for the GPU, without `src/`, into the
package's one `.spv`. A program can have one as well as a library: its `main`
stays in `src/`, which never reaches the GPU build.

```
gpupart/
    congo.toml              output = "executable"; no targets
    src/gpupart.cone        the root: mod gpupart; its imports; 'use pattern Settings, Cell;'
    src/main.cone           main: calls pattern.cell on the CPU, dispatches 'fill' on the GPU
    gpu/pattern.cone        mod pattern; import noise ...; cell, and fn @compute(64) fill
```

```
> congo run
   ...
   Compiling gpupart v0.1.0 (C:\src\cone\packages\gpupart)
   Compiling gpupart v0.1.0 for the GPU (C:\src\cone\packages\gpupart\gpu)
     Linking build\debug\gpupart.exe
```

**`gpu/` holds submodules of the package's root**, laid out as they would be
in `src/`: a file opening with its own `mod` line is a module of one file
(`gpu/pattern.cone`, the module `pattern`), and a subfolder holding its
designated file is a module folder (`gpu/mesher/mesher.cone` and the files
beside it), under the usual rules inside. `src/` names them as it names any
submodule (the reference manual's *Modules* page): by path, `pattern.cell(i,
s)`, or folded, `use pattern Settings, Cell;`, and a library re-exports them
to its importers with `pub use`. A module of `src/` may import one of `gpu/`'s,
its sister, by name. So nothing new is written to reach `gpu/`, and the
package's root file is still the one place the root's imports are written.

The rules, each checked before anything is compiled:

- **A file directly in `gpu/` opens with its own `mod` line, and a folder
  there holds its designated file.** A file with none would join no module,
  and a folder with none would organise nothing; each is refused, naming it.
  A module of `gpu/` named as one of `src/`'s is refused too.
- **`gpu/` may not use `src/`**: a module of `gpu/` that imports or extends a
  module of `src/`, or imports a name of the root, is refused, since `gpu/` is
  compiled for the GPU without `src/`. Its modules import one another as
  sisters, and `src/` may use all of them.

  ```
  congo: error: gpu\kern.cone:3: import helpers: helpers is a module of lib's src/
  (src\helpers.cone), and gpu/ may not use src/: gpu/ is compiled for the GPU without
  src/. Move what both need into gpu/, which src/ may use
  ```

- **Every package `gpu/` imports must be marked for the GPU**, at any depth,
  as every package a marked package imports must be (above). So I/O, threads,
  actors, locks and collections, whose packages are not marked, are refused
  where `gpu/` imports them, while `src/` imports what it likes:

  ```
  congo: error: lib's gpu/ folder is compiled for the GPU, and so is every package it
  imports, each of which must be marked for the GPU with targets = ["native", "gpu"] in
  its congo.toml; these are not:
      stdio: lib imports stdio at gpu\kern.cone:4
  ```

- **What a GPU cannot do inside `gpu/` is the compiler's to refuse**, as it is
  inside a marked package: everything in `gpu/` is compiled for the GPU,
  called by a kernel or not (a function calling itself, say, is `conec`'s
  error 1256).
- **A package marked for the GPU has no `gpu/` folder**: all of it is compiled
  for the GPU already, so the folder is refused there.

**The kernels are the compute entry points of `gpu/`**, all of them in one
`build/<mode>/<name>.spv`, copied beside every program of the build as a
marked package's is (above), and validated by `congo test` the same way. A
`gpu/` folder with no entry point builds no `.spv`; its imports are checked
all the same when the package is the one being built.

**How the GPU build finds `gpu/`.** It is the marked package's build (above)
with `gpu/` in place of the package: Congo writes
`build/<mode>/gpu/<name>/<name>_gpu.cone`, a module that imports each module
of `gpu/` by its name, each after those of them it imports, and compiles it
for the GPU with `gpu/` first on `--path`, so that `conec` finds each module
there and compiles it from source, with the marked packages they import. (The
order matters: a sister `conec` meets first beside its importer's file, rather
than on the search path, is declared and not compiled.) A module of `gpu/`
named as a package that build compiles (`libc`, say) would hide it, and is
refused with the folder-name message above.

`packages/gpupart` is the sample, a program: `gpu/pattern.cone` hashes each
cell's index with `noise`'s PCG and makes floats from the hash by additions
and multiplications, and `main` runs its kernel `fill` on the GPU through
`gpuwork` and the same `cell` function on the CPU, and compares every word:
all 12,288 are identical. A test program cannot import a program, so
`test_congo.py` runs it, where SDL3's `lib` folder is on `LIB`.

## Testing a package

**This is the first phase of testing, and deliberately thin** [Jon 26 Sep]:
enough to test a package through its interface today, deciding nothing about
how tests will be scaffolded, mocked or asserted later.

```
packages/geomath/
    src/geomath.cone
    tests/operations.cone     one test: a program
    tests/operations.out      what it must print
    examples/tour.cone        built by congo test, not run
```

`congo test`, in a package's folder (or any folder below it, as for `build`):

1. **Builds the package** as `congo build` does. A package that does not build
   is reported, and nothing of it is tested.
2. **Runs each test.** A test is one program, `tests/<name>.cone`, a lone file
   with its own `mod` line and a `main`, that **imports the package by name**
   as any user's program does. So it is compiled against the package's
   generated include file and linked with the package's object, compiled on
   its own: the path every importer takes, reaching only what the package
   makes `pub`. The package under test is found first under its name, before
   the registries, so a package in no registry can be tested where it stands,
   and a test reaches the copy being tested. Each test is built in
   `build/<mode>/tests/<name>/` and run there, with no arguments and no input,
   for at most 180 seconds (`tests/<name>.timeout`, below, sets another). On Windows it runs as Congo's debuggee, so that a
   crash, a panic's fail-fast above all, ends at once with the exit status
   Windows would have given it, rather than being held by Windows Error
   Reporting, which takes many seconds when many programs crash at once
   (`congo.py`'s `Debuggee`; the `process` package's "A crash"). A test that
   runs out of time shows what it wrote to stderr. Congo sets the process error
   mode (`SEM_FAILCRITICALERRORS`) when it starts, which every program it runs
   inherits (a test, an example, `congo run`), so a program missing a DLL it
   needs ends with 0xC0000135 and Congo says so, rather than the loader's
   modal dialog stopping it on the desktop.
3. **Compares** what the test printed with `tests/<name>.out`, line ends and
   trailing blank lines aside, and its exit status with 0, or with the number
   in `tests/<name>.exit` where there is one. A test that writes to stderr on
   purpose -- a panic's line, whose exit status is abort's, 3221226505 on
   Windows (read as death by SIGABRT, -6, elsewhere) -- pins that too, in `tests/<name>.err`, written by hand; without
   one, stderr is not compared. A test whose text must differ by OS, where
   the OS itself makes it differ, has a file of its own for that host,
   `tests/<name>.linux.out` (`windows` and `macos` likewise, and `.err`), which is
   compared in place of the plain one on that host: the compiler suite's rule.
   A mismatch prints a diff of the output, or both statuses.
   **Lines in a `.err` file.** In the `.err` comparison (expected and actual alike) the `:LINE`
   and `:COLUMN` after a source file's name (`.cone`, `.c`, `.h`, `.cpp`, `.rs`) are ignored, so
   `panic at bufpool.cone:652: ...` matches the same panic at any line of `bufpool.cone`; the file
   name and the message are compared exactly. A `.cone` file under the test's own `tests` folder keeps its
   line (a test of where a panic is reported must pin it). The compiler suite does the same, for
   the folder of a scenario's source. `.out` files are compared exactly.
   **A panic's backtrace.** Congo sets `CONE_BACKTRACE=1` for each program it runs
   (`congo run` too), unless the caller has set it, so a panic writes `stack
   backtrace:` and its frames (`N: 0xADDRESS module+0xOFFSET`). The block is left out
   of the `.err` comparison, since addresses cannot be pinned, and a failing test
   (and `congo run`, in `congo.py`) shows it named by `llvm-symbolizer`, or
   `addr2line` on Linux: `N: function at file:line`, an inlined call on a line of
   its own, marked `(inlined)`. With neither tool, the raw lines stay and one note says so.
   (The Cone Congo's `run` shares the program's stderr, so its frames stay raw.)
4. **Builds each example**, `examples/<name>.cone`, the same way, and does not
   run it. An example that does not build is a failure.

Each result prints as `test <name> ... ok` or `FAILED` (or, for a debug-only
test in a release test, `skipped (debug only)`, below), then a summary line;
`congo test` exits 1 if anything failed. A package with no `tests/` folder says
so, and still builds its examples.

- **`congo test <text>`** runs only the tests and examples whose file name
  contains the text. One that matches nothing is an error.
- **`--bless`** writes `tests/<name>.out` from a run, for a test that has **no**
  expected file yet, and makes `.exit` match that run: written if the status is
  not 0, removed if it is 0 and an older status is left there. It never rewrites
  one that exists: to change an expected file, edit it, or delete it and bless
  again. **Blessed output is a claim that the package is right; check every
  line of it by hand against the source before committing it.** A value worked
  out from the math catches what a copied run cannot (`geomath`'s first test
  found two errors in the Pegasus code it was ported from that way).
- **A quiet test** is one the package's `congo.toml` lists under `quiet`: a
  test whose result depends on the wall clock, which another test running
  beside it can disturb. In one package it runs after the package's other
  tests; over a folder of packages, after every package's other tests, one at a
  time, so no other test is running beside it. `congo test <text>` orders them
  the same way.

  **Quiet is the class for timing-sensitive tests.** Over a folder, packages
  run in parallel (`--jobs`, half the logical processors by default), so a test
  that asserts on a clock, a deadline, a latency or a "fast enough" bound can
  fail on load alone. List such a test under `quiet` as soon as it fails in the
  parallel run and passes alone: every package's tests have run and every
  example is built before the first quiet test starts. Then fix its window
  (give every short window a margin; poll instead of sleeping), and take it off
  the list only after the fix has held under load. Congo runs nothing else
  beside a quiet test; other programs on the machine are not its to stop.
- **At a folder of packages**, such as the repository's `packages/`, `congo
  test` tests each package in it in turn, and ends with a summary of them all.
  Each package's builds go in its own `build/` folder, as a build of it would.
- **A test of an executable package** cannot import it, since only a library
  can be imported; `congo test` says so and fails the tests.
- **A debug-only test** has a file `tests/<name>.debug` beside it; what the
  file holds does not matter. It is for a test of a check made only in a debug
  build, `assertDebug` or `assertDebugMsg`: a debug build panics on the broken
  check, which the test expects, while a release build leaves the check out,
  so the test has nothing to say there. `congo test` runs it as any other
  test; `congo test --release` does not build or run it (nor bless it), and
  reports it as skipped rather than passed or failed:

  ```
          test outoforder ... skipped (debug only)
        Result frame: 4 tests: 3 passed, 0 failed, 1 skipped (debug only); 1 example: 1 built, 0 failed to build
  ```

  A skipped test is not a failure. Where nothing is skipped, the summary
  reads as before.
- **A test that skips itself** cannot run its checks on this machine (a file
  it needs is absent) and returns `testing.skip(reason)`, which prints
  `skipped: <reason>` and exits with status 77. `congo test` compares nothing
  for it and blesses nothing, and reports it as skipped with the last line it
  printed, so a passing run never counts checks that did not run:

  ```
          test tokenizer ... skipped (the model files in C:/src/llm-models are absent)
        Result llmrun: 5 tests: 2 passed, 0 failed, 3 skipped (the model files in C:/src/llm-models are absent); ...
  ```

  A test whose `.exit` holds 77 is compared as any other (a test of `skip`
  itself).
- **A test or example whose C library this machine lacks** is skipped, never
  passed: where the link of one fails because the linker cannot find a library
  that a package of the program names in `[link]` (or, on Windows, a DLL it
  names in `runtime` is nowhere), `congo test` prints it with the package and
  library and counts it as skipped. The libraries every system has (`ws2_32`,
  `ntdll`, `advapi32`, `shell32`, `synchronization`, `crypt32`, `dl`) are not
  excused: one of those missing fails as any link does. So a machine without
  SDL3 still runs every test that does not link it. `vulkan` and `openxr` link
  nothing and open their loader at run time, so nothing is skipped for them
  here. `congo build` and `congo run` fail as before. A test or example is also
  skipped when the library's pinned download fails and no copy is cached, and its line then
  says why the download failed:
  `needs openssl <version>: the download failed (<why>), and no copy is cached`.

  ```
          test window ... skipped (needs sdl: SDL3.dll is not found)
       example clear ... skipped (needs sdl: SDL3.dll is not found)
        Result gpu: 9 tests: 8 passed, 0 failed, 1 skipped (needs sdl: SDL3.dll is not found); 3 examples: 2 built, 0 failed to build, 1 skipped (needs sdl: SDL3.dll is not found)
  ```

### Writing checks with `testing`

A test may print whatever it likes for its `.out` file to pin, as
`geomath`'s `operations` test does. Or it may check values itself with the
`testing` package, an ordinary library in `packages/`, and print only what
fails:

```
mod rotations;

import testing use *;
import geomath use *;

fn main() i32 {
  let q = Quat.angleAxis(pi / 2., Vec3(0., 0., 1.));
  requireFloat(q.dot(q), 1., 0.00001, "a unit quaternion");
  expectFloat(q.rotate(Vec3(1., 0., 0.)).y, 1., 0.00001, "x turns to y");
  expectInt(IRect(10, 20, 640, 480).w, 640, "width");
  done()
}
```

- **`expect(cond, label)`**, and **`expectInt`**, **`expectUInt`**,
  **`expectFloat`** (with a tolerance), **`expectStr`** and **`expectBool`**,
  each `(got, want, label)`, `expectFloat` `(got, want, within, label)`. A
  check that passes prints nothing; one that fails prints
  `label: expected W, got G` (`x turns to y: expected 1.000000 within 1e-05, got 0.000000`)
  and the test goes on, so a run reports every failing check.
- **`require…`**, the same six, stops the test when its check fails: it prints
  the failure, then `stopped:` and the summary, and exits with status 1
  through the C library's `exit`.
- **`done()`** prints `3 checks passed` or `3 checks, 1 failed` and returns the
  exit status, 0 or 1, for `main` to return. So a passing test's `.out` is its
  one summary line, which pins how many checks ran as well; a test expected to
  fail says `1` in its `.exit`.

Integers print exactly, floats to six decimal places, strings in double
quotes. The package's source, `packages/testing/src/testing.cone`, documents
each function, and `packages/testing/examples/sums.cone` is a test to read.

It is **the first phase** [Jon 26 Sep]: a library, nothing known to the
compiler. Deferred to the design of testing: a failure naming the expression
it checked and its line, which needs the compiler to hand a function its
caller's expression text and location; test functions marked in source
(`@test`) and a test build; a test reaching a package's private submodules;
fixtures, setup and teardown; and mocks.

### Benchmarks

`congo bench [name] [--tag T] [--compare FILE]`, in a library package, builds each
program of its `bench/` folder (beside `tests/`) in release, as a test is built, and runs it alone
(a quiet machine is the user's affair). A program calls `testing.bench` or `benchWith`; Congo
sets `CONE_BENCH_LINES` so each bench prints one line for Congo to read, shows it as
`name: 12.4 ns/call (median of 21, MAD 0.3)` and saves `bench/results/<tag>.txt` (default tag: the
date and time): one UTF-8 line a bench, tab-separated `name`, `medianNs`, `madNs`, `rounds`.
Other lines a program prints are passed through. `--compare FILE` prints, for each bench in
either file, the old and new median and `new/old` (`new` or `gone` where a name is in one file
only). A program may run for 600 seconds; `bench/<name>.timeout`, one positive whole number of
seconds (as `tests/<name>.timeout`, below), sets another, and a program past its time is stopped and
fails with "timed out after N seconds". The command exits 1 if a program does not build, fails or
times out. A package with no `bench/` folder is refused, and so is an executable package (a bench
imports the library it times; an executable has none to import). There is no allocation column: counting allocations needs a hook in core's allocator.
The Cone Congo has no `bench` yet; its scenarios are skipped with that reason.

### When a test hangs

A test that runs past its time (180 seconds, or the seconds in its
`tests/<name>.timeout`: one positive whole number, for a test that needs more,
such as voicechat's `bargein`, which retries up to three runs of about 65 s) is
stopped and fails with "timed out after N seconds", followed by the last 40
lines of what it wrote to stderr, so that a log of the run says how far it got.
With the environment variable `CONE_HANG_DIR` set to a folder,
Congo first saves what the program was doing, so that a hang that cannot be
repeated still leaves something to read. Unset, nothing changes. Files are
named `<package>-<test>-<head>-<yyyymmdd-HHMMSS>`, the head being
`git rev-parse --short=8 HEAD` in the package's repository, or `unknown`:

- Windows: a `.dmp`, a full-memory minidump of the process (written through
  `MiniDumpWriteDump`; tens of megabytes), and a `.txt` with the process id,
  the thread count, and each thread's id and start time. The stacks are in
  the dump; reading them needs a debugger, and Visual Studio opens `.dmp`
  files (Debug > Start Debugging, then Parallel Stacks).
- Linux: a `.txt` with `gdb -p <pid> -batch -ex "thread apply all bt"` when
  gdb is installed; else each thread's `comm`, `wchan`, `stat` and (when
  readable, usually only as root) kernel `stack` from `/proc`.
- macOS: a `.txt` with every thread's stack, from the system's own
  `/usr/bin/sample` over one second.

A capture that fails prints one line on stderr and goes on: the test is still
stopped and still reported as timed out.

### When a test crashes

With `CONE_HANG_DIR` set, a test that dies of a crash it does not expect
leaves a record in the same folder, named `crash-<package>-<test>-<head>-<time>`
(a test whose `.exit` expects the crash, a panic's, leaves none, and neither
does a passing test). The failure's output says `crash record: <path>` and
shows the last 40 lines of the test's stderr. Neither changes the exit status
or the verdict.

- Windows (a second-chance exception, seen by Congo as the test's debugger):
  a `.txt` with the exception code, for an access violation the address and
  whether it was read or written, the fault's module, offset and function (with
  file and line from the `.pdb`), and every thread's stack with symbols; and a
  full-memory `.dmp` as for a hang.
- Linux (SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE): the test is started
  through `sh -c 'ulimit -c unlimited; exec ...'` and its core is read as the
  box allows without root: a `core` or `core.<pid>` in the test's folder, or,
  where `core_pattern` pipes to Ubuntu's apport, the report it writes to
  `/var/crash` when `~/.config/apport/settings` holds `unpackaged=true` under
  `[main]` (kept beside the record as `.crash`, and unpacked with
  `apport-unpack`). The `.txt` has every thread's stack from `gdb -batch`, else
  `lldb -b`. With no readable core it says which part is missing.

### Testing the repository's packages

The repository's packages are tested with

```
cd packages
python ../tools/congo/congo.py test
```

beside the compiler's suite, `python test/run.py`, which tests the compiler.

## What a build does

1. **Find the package**: the nearest `congo.toml` in this folder or one above
   it; or, for `congo run file.cone`, the lone file, a program of one module
   named by its `mod` line or else by the file.
2. **Scan**: walk `src/`, and `gpu/` where there is one, read each file's
   header, and make the module tree.
   Each module's name comes from a name Congo can read without parsing: the
   manifest's for the root, a one-file module's file, a module folder, and a
   lone file's `mod` line, or else the file. Each must be a Cone name that is
   not a keyword, a reserved word or a permission: the language refuses one on
   a `mod` line, and the build description writes each name bare, where the
   compiler's lexer would not read it as a name. So Congo refuses it, naming
   the file.
3. **Resolve**: answer each import through the registries, scan each package
   found the same way, and order them all, each after what it imports: `core`
   first, after what `core` itself imports (`libc`).
4. **Describe and compile**: for each package, write its **build description**,
   `build/<mode>/<package>.conebuild`, and run `conec` on it alone. The one
   being built gets the `output` its manifest says; every package it imports is
   a `library`, and each library's compile writes its include file,
   `build/<mode>/<package>.cone`, which Congo checks is there. Each description
   lists the package's modules and their files and, per module, where each
   import's include file is — the one that package's compile generated; and,
   at its top, a **package line** for every package in the package's
   dependency closure, direct or indirect, `core` first and each after what it
   imports, which is where an include file's own imports are found, and, for
   `core`, where the prelude is loaded from. The package's own modules import
   only what their own lines give them. The format is the compiler's:
   `compiler/c/doc/nodes/module.md`, "A described build". **The compile is
   skipped when its key is unchanged** (below).
5. **Compile the kernels** of each package marked for the GPU whose source
   holds compute entry points, and of each package whose `gpu/` folder holds
   them, into `build/<mode>/<name>.spv`, once its imports are known to be
   marked (above, "Kernels for the GPU" and "A package's gpu/ folder"),
   skipped too when its key is unchanged.
6. **Link** the objects, the program's first, with `conestd`, the C libraries
   the packages' `[link]` tables name, and the C runtime,
   into `build/<mode>/<name>.exe`, and copy beside it the DLLs their `[link]
   runtime` lists name (above, "Runtime libraries") and the packages'
   kernels. A library stops at its object, `build/<mode>/<name>.obj`, and its
   kernels.

**A compile is skipped when nothing it reads has changed** since the last
compile of it that succeeded in that build folder, and each of its outputs is
still the file that compile wrote; it prints no `Compiling` line then. Each
compile has a **key**, a SHA-256 over:

- the content of every file `conec` reads: the package's source files, its
  `congo.toml`, the build description Congo wrote for it (which names its
  modules, its files and the include files of what it imports), and the
  include file of every package the description names. So a change to an
  import's interface compiles its importers again, while a change to a body
  that leaves its include file byte for byte the same compiles the import
  alone, and the program links its new object. Where `conec` loads the
  prelude from its packages folder rather than from `core`'s include file
  (`core`'s own compile, and `libc`'s), `core`'s source is read too. Also
  every file a source names with `#embed("path")` (provisional), by content
  (`embed <hash> <path>` lines in the key): `conec` has no dependency list, so
  Congo reads the sources for the call, and a changed embedded file compiles
  that package again;
- the content of `conec` and of `conestd`, never their times: a rebuilt
  compiler compiles everything again;
- `conec`'s whole command line, which holds the mode, every `-D` define and
  every path, and the environment variables `conec` reads (`CONE_PACKAGES`,
  `CONE_LLVM_OPTIONS`).

The key, the hashes it was made from and the hash of each output are written
beside the outputs, `build/<mode>/<package>.key` (a test's or an example's in
its own folder), only after the compile succeeds; the one there before is
removed before `conec` starts, so a compile that fails or is killed leaves no
key and is done again. Debug and release have folders of their own, so a
cache each; a build with other `-D` defines compiles everything again in the
same folder. A GPU build's key is
`build/<mode>/gpu/<name>/<name>_gpu.key`: as `conec` finds and compiles the
packages a kernel reaches from their source, it holds every `.cone` file in
the `src/` and `gpu/` of each, more than `conec` reads, never less. A build
whose order holds no `core` (`libc` built on its own) is never skipped, since
Congo then cannot say where `conec` loads the prelude from.

**`congo test` over a folder of packages shares its libraries (both Congos;
the Cone Congo's is in `test.cone` and `build.cone`, its `Homes` in
`order.cone`, and a `--jobs` run builds every package and what its tests import
in the parent first, then tells each child the folder in `CONGO_SHARED`).** Each package's own build is in
its `build/<mode>/` as above, but every other package that build reaches
(`core`, `libc`, `stdio`, `collections`, whatever it imports) is compiled into
`.congo-shared/<mode>-<hash>/<name>-<hash>/` in the folder tested, once for the
run, and each package's description names those include files. The folder
name holds the mode, the `-D` defines and `--strip`, and each library's own
folder the name and root of its package; and the key, which holds every path
and define as above, still decides, so a library whose key differs is built
afresh, and a build whose key cannot be worked out is never shared. A library
that failed to compile is reported once, and each package needing it fails
without running `conec` on it again. One package's `congo test` or `congo build`
is unchanged. The shared folder is in the folder tested, so two runs in
different checkouts share nothing, and it is kept as `build/` is.
`.congo-shared` is git-ignored.

Linking (step 6) always runs (on Windows in the environment `vcvars64.bat`
sets, which Congo keeps: below, "What Congo needs on the machine").
`congo clean` deletes the keys with the folder,
and `--no-cache`, given to `build`, `run` or `test`, compiles everything as if
no build had been there before, and records the keys of what it compiled; on
Windows it captures Visual Studio's environment again too. If a build seems
to use what it should not, `--no-cache` is the check.

Every compile's cache is in a build folder: a package's `build/`, in whatever
copy of the repository it is built, or a lone file's in the Congo home
(below), which every copy of the repository shares for a lone file of one
path; a key holding `conec`'s content, a compiler of another copy compiles
everything again there. The one thing kept for every build on the machine is
Visual Studio's environment, in the Congo home (below).

## What Congo needs on the machine

- **`conec`**: the one `CONEC` names; else the repository's own build,
  `build/x64-release/conec.exe`, on macOS `build/arm64-release/conec` (Congo warns when it is older than the
  compiler's sources — a stale compiler fails good code); else `conec` on
  `PATH`.
- **`conestd`**, the runtime library: the one `CONESTD` names, else the one
  built beside `conec` (`conestd.lib`, or `libconestd.a`).
- **A linker.** On Windows, Microsoft's `link.exe`: Congo uses the one on `PATH`
  when it is Microsoft's and links for x64, as `conec`'s objects are (an x64
  Developer Command Prompt), and otherwise finds Visual Studio's `vcvars64.bat`
  and takes its environment, so no Developer Command Prompt is needed. What a
  `link.exe` links for is its folder's name, `bin\Host<host>\<target>`, else
  `VSCMD_ARG_TGT_ARCH`. Visual Studio's default Developer Command Prompt links
  for x86: from there Congo, saying nothing, takes out of `LIB` the folders
  under the Visual Studio and Windows SDK folders that environment names,
  keeping the rest (SDL3's `lib`, say), and runs `vcvars64.bat` over it, which
  puts its x64 folders in front of what `LIB` still lists. When no Microsoft
  `link.exe` is found even so, the error names the `vcvars64.bat` run, the end
  of what it printed, and the folders searched. Elsewhere, `cc` or `gcc`.

  **What `vcvars64.bat` sets is captured once and kept**, in
  `msvc-env.json` in the Congo home, since each run of it takes seconds and
  every build folder's link needed one. The file holds each variable it sets
  as it set it, with a mark where the value before it ran goes, so that a
  link's environment is Congo's own with Visual Studio's folders around what
  `PATH`, `LIB` and the rest already list, as a run would make it, and no
  batch file runs. Its key is `vcvars64.bat`'s path and the content of the
  files that decide what it sets (`vcvars64.bat`, `vcvarsall.bat`,
  `VsDevCmd.bat`, the default tools version beside them) and the Windows SDK
  versions installed, so a Visual Studio update captures it again. So does a
  folder its `LIB` names that is gone, no Microsoft `link.exe` found with it,
  a link that fails as a stale environment makes one fail (`link.exe` could
  not run, or could not open a library no package of the build names; the
  link is then done once more, and its error says so), and `--no-cache`.
  An inherited x64 environment is used as it is, and an x86 one is converted
  by a run of `vcvars64.bat` each time, as before.

  **`CONE_VCVARS_NOCACHE=1`** in the environment captures it again, as
  `--no-cache` does: for a test, or after a Visual Studio install changed in a
  way the key does not see. A run of `vcvars64.bat` is stopped after
  **`CONGO_VCVARS_TIMEOUT`** seconds (default 120) with an error that says so,
  so a hung run fails plainly instead of holding the build. `test/run.py` keeps
  its own copy of the captured environment, `%LOCALAPPDATA%\cone\vcvars-env.json`
  (it applies the changes to the environment it starts from, as the file here
  does), and takes both variables too; callers starting together there take a
  lock, so one runs the batch file and the others read what it wrote.

What these tools print, Congo reads in the encoding each writes: `conec`'s
messages, and `vswhere`'s answer (asked with `-utf8`), as UTF-8; what
`link.exe` and `vcvars64.bat` print, in the code page of the console Congo
shares with them (the OEM code page, 437 or 850, say, of the console Windows
makes for them when Congo has none), which cannot hold every character, so a
path beyond it shows as `?` where the linker wrote one; and the environment
`vcvars64.bat` leaves, which a nested `cmd /u` lists in UTF-16, whole.
- **The prelude.** Every package compiled after `core` loads the prelude from
  `core`'s generated include file, which its description's package line for
  `core` names, after a line for `libc`, which `core`'s include file imports.
  `libc` itself is compiled before `core`, with no line for it: a C-named
  module gets no prelude, so `libc` needs nothing of `core`, and its compile
  loads `core` from the packages folder as `core`'s own compile does. Built on
  its own, `libc` is the whole build. `core`'s own compile has no such line, and `conec` loads the
  prelude from its packages folder: Congo sets `CONE_PACKAGES` to the registry
  folder it found `core` in, so the prelude is the very file Congo compiles
  `core` from.

A lone file's build goes in the Congo home, `lone/<file>-<hash>/<c8>/<mode>/`,
not beside the file. `<c8>` is the first 8 hex digits of the content hash of the
`conec` that builds it, so two compilers building one file keep a build each and
switching between them recompiles nothing. (A build made before this, in
`lone/<file>-<hash>/<mode>/`, is not read again; `congo clean <file>` removes
the whole `lone/<file>-<hash>/` folder, old and new.)

## Checking Congo

```
python tools/congo/test_congo.py
```

Each run is isolated, so several can run at once, in different worktrees or in
one. It sets `CONGO_HOME` to a fresh temporary folder (removed at exit) before
any test, so `~/.congo` (`msvc-env.json`, `config.toml`, the caches) is neither
read nor written. The Cone Congo that two classes drive is built from a copy
of `tools/congo` into a folder of its own under `build/`, not into the shared
`tools/congo/build/debug`. `CONGO_HOME=<a fresh folder> python
tools/congo/test_congo.py` also checks that the run left that folder as it was.

The suite builds real programs in a temporary folder with the repository's `conec` (build
it first, `python test/run.py --build`): `congo new` then `congo run`, a
package with submodules printing through `stdio`, a lone file, a library from a
registry folder that itself imports `stdio` (beside a stale hand-written include
file, which is not read), three packages chained through an include file that
imports another package's, a library of submodules re-exported at its root whose
include file holds nested blocks, a C package linking a Windows system library
(shlwapi), a C library built in the test and found through `[link] paths`, a
DLL built in the test and copied beside the program by `[link] runtime` (a
program that cannot start without it, the copy made again only when the DLL
has changed, an importer inheriting the list, the four places searched in
order, a missing DLL refused, and the copies beside each test and example),
`libc` built before `core` with no prelude line, the `samples/oslayer` tour of
`libc` and `posix` (Windows), `geomath`'s example run where it stands (Windows),
the loop refusals between packages and between
modules, the manifest's checks, `congo test` itself (a passing test, a
failing output with its diff, an exit status, a filter, bless, an example that
does not build, a package with no tests, and a folder of packages), and the
GPU build (`targets` checked; a marked package's kernel over `geomath`
compiled into a module whose entry point is read back, in debug and release,
and copied beside a lone file, a package's program, a test and an example;
its validation by `spirv-val`, and the note where it is not on `PATH`;
`fn @compute` in a comment or a string, or in a package not marked, building
nothing; an import not marked refused with its chain, before any compile; and
a package in a folder not named for it refused), and the `gpu/` folder (a
library's and a program's, a module of one file and a module folder, one
importing the other, a module of `src/` importing one of `gpu/`; the
description listing them, the GPU build's module importing them in order, the
entry point read back, and the `.spv` beside an importer; `gpu/` refused its
use of `src/` three ways, an unmarked import, a function calling itself, and
the layout's refusals; no `.spv` without an entry point; and, where SDL3's
`lib` folder is on `LIB`, `packages/gpupart` run on the GPU, every word
identical), and the build cache (exactly the compiles that read a change done
again: a line of the program, a body of an import whose include file stays
the same, an import's interface, a manifest, a file added; an object, an
include file or a key gone or changed; debug, release and `-D` defines;
`conec` and `conestd` changed where they stand; a compile that fails, and
Congo killed while `conec` runs, leaving no key; `--no-cache`; `congo clean`;
a test program compiled only when it changes; and a kernel compiled again when
the source of a package it inlines changes, though its own object is not), and
the kept Visual Studio environment (Windows: a variable's template keeping
what the environment lists around Visual Studio's folders; the key following
an update of the batch files or the tools version; captured once, then used
with no run of `vcvars64.bat`, and captured again for another key, a `LIB`
folder gone, no `link.exe`, a link that cannot open the C runtime's libraries,
and `--no-cache`, but not for a library a package names that is missing).
Each program is compiled against the include files its packages' compiles
generated. The test suite (`test/run.py`) does not run Congo, and does not run
the packages' tests: `congo test` in `packages/` does.

## Congo in Cone

Congo is being ported to Cone, in stages, so that nothing needs Python. The
port is a package here, beside `congo.py`: `tools/congo/congo.toml`, its root
`src/congo.cone` (the only file that imports) and the files joining its module
(`commands.cone`, `header.cone`, `paths.cone`, `registry.cone`, `modules.cone`,
`index.cone`, `order.cone`, `linker.cone`, `msvcenv.cone`, `cache.cone`, `build.cone`, `gpu.cone`, `test.cone`, `sha1.cone`, `util.cone`). `congo.py`
builds it first:

```
cd tools/congo
python congo.py build
```

which writes `tools/congo/build/debug/congo.exe` (`--release`,
`build/release/congo.exe`). After that it builds itself, `build\debug\congo.exe
build` in `tools/congo`, into the same place. Windows will not remove a
running program's file but will rename it, so when the executable a build
links is the Congo running, that Congo is first moved aside to
`congo.exe.old` (one left there before is removed). It cannot `clean` its own
build folder while it runs from it; `congo.py clean` can. Windows only, as its
`process` package and its linking are for now.

(`congo update` is in `congo.py` only so far; the Cone port has not got it yet.
A release carries `congo.py`.)

The hang and crash record (`CONE_HANG_DIR`, see "When a test hangs" and "When a
test crashes") is in the Cone Congo too, on Windows: `src/crashrec.cone` writes the
same files (`<label>-<head>-<time>.txt` and `.dmp`, `crash-...`) with every thread's
stack, walked with dbghelp. It gets the child at the stop through the `process`
package's `Options.watch` ("Watching a child"). On Linux the Cone Congo does not run
yet, so the gdb and core-file paths of `crashrec.cone` are written but not used or
tested.

**It does everything `congo.py` does:** `congo new` (the manifest and the
template, byte for byte), `congo build` (debug and `--release`, `-D`, a
program linked or a library's object, the build folder, the descriptions, the
build cache and `--no-cache`, and the kept Visual Studio environment),
`congo run` of the current package or a lone file, `congo test` (above, "Testing a
package": the package built, each test built, run within its time and
compared with its `.out`, `.exit` and `.err`, a `.debug` test skipped in a
release test, a test that skips itself, `--bless`, the name filter, the
examples built, a folder of packages), a marked package's kernels and a
`gpu/` folder's (above, "Kernels for the GPU"), and `congo clean` of either, matching
`congo.py` message for message, file for file and exit status for exit status
— the current package's manifest found by walking up and checked as
`congo.py` checks it, the header scan, the package's folder module tree and its
loop refusals, the registries (the repository's `packages/` and the machine
config's folders, every manifest in them read and checked), the build order
and its loop refusals, `conec`, `[link]`, the linker found through
`vcvars64.bat`, and the program run with its exit status passed back. It keeps
the build cache of "What a build does" (above) and the Visual Studio
environment file `congo.py` writes (`msvc-env.json`). The repository is the
nearest folder above the executable holding `packages/core`, as `conec` finds
its packages folder.

Cone has no exceptions, so what `congo test` goes on after (a source it
cannot scan or resolve, a compile or link that fails, no `conec` or linker)
is answered as a value, a `Result` whose `Err` is the message `congo.py`'s
`CongoError` carries; `build` and `run` end on the first, as `congo.py` does.
As in `congo.py`, a test's build shares one session with the package's: each
package is compiled into the build folder once, and the linker is found once.

`CONGO_EXE` points `test_congo.py` at it:

```
$env:CONGO_EXE = "tools\congo\build\debug\congo.exe"; python tools/congo/test_congo.py
```

runs every scenario against the Cone Congo. Without it, `test_congo.py` still
builds the Cone Congo and runs it over the scenarios where it once fell behind
`congo.py` (the build cache, a test that skips itself, the kept Visual Studio
environment): `ConeCongoParity` and `ConeCongoMsvcEnvironment`.

Where it differs from `congo.py`:

- `congo test --jobs N` over a folder of packages tests N packages at once on
  threads of Cone's `thread` package, each waiting on a child Congo (this
  program again, started in the package's folder, its output captured; it is told
  by the environment variable `CONGO_JOB_TALLY`, the file to write its counts to). A package's
  output is printed as one block, in folder order, as `congo.py`'s is. `congo.py`
  builds every package first, one at a time, into the folder `.congo-shared`; the
  Cone Congo has no shared folder, so each child builds its package into its own
  `build/` and `--jobs` saves less there. `--sanitize` is read and refused off Linux
  with `congo.py`'s message; the Cone Congo itself runs only on Windows for now.

- A manifest or machine config outside the TOML subset the `toml` package reads
  is refused with that package's reason (`line 2: a list may hold only
  strings`), where `tomllib` either reads it or words its error its own way.
- A lone file's build folder is named from its path lower-cased in ASCII only;
  `congo.py` lower-cases the whole of Unicode, so a path with an upper-case
  letter beyond ASCII (`Ü`) gets another folder from each.
- The header scan reads every byte beyond ASCII as a letter of a name, where
  Python's `isalpha()` takes most such characters but not all.
- A path is made absolute from its text (`..` read off), and a symbolic link,
  junction or short (8.3) name in it is kept as written, where `Path.resolve()`
  follows it; and a source file's time is in whole seconds when Congo asks
  whether `conec` is stale.
- A path from `CONEC`, `CONESTD`, `CONGO_HOME`, `LIB` or `PATH` is read as a
  `Path`: `..` is read off it, as `Path.normalize` does, and a `PATH` folder
  written with `/` is shown with `\` before a tool's name, where `congo.py` keeps
  both as written.
- Where `congo.py` stops with a Python traceback (a folder or file it cannot
  make, write, read or remove, a test program it cannot start), it says
  `congo: error:` and why, and exits 1.
- `congo test` puts a folder's tests and examples in order by their names
  lower-cased in ASCII only, as it lower-cases a lone file's path.
- A `.exit` file is read as an optional sign and the digits 0 to 9 (with
  `_` between two of them), between spaces and control characters: Python's
  `int()` and `strip()` take other Unicode digits (`٣`) and spaces (a
  no-break space) too, which the Cone Congo refuses as not an integer.
- An expected `.out` or `.err` file that is not UTF-8 is compared byte for
  byte, where `congo.py` stops with a decoding traceback.
- A failing test's diff is `textdiff`'s minimal edit. Where several edits
  are equally small, or `difflib`'s is not the smallest, the two can pair
  lines differently and print other hunks; where the edit is forced, as for
  one changed, added or removed run of lines, they print the same.

## Not built yet

- `bench` in the Cone Congo (`congo.py` has it); its two scenarios are skipped under `CONGO_EXE`.
- Runtime libraries anywhere but Windows, where the dynamic loader finds a
  shared library by its own rules (`rpath`, `LD_LIBRARY_PATH`).
- A package of C sources, which Congo would compile; a C package whose root
  reaches a C-named submodule (untried); library names per platform (`opengl32` on Windows is `GL`
  elsewhere); and link folders in the machine config, where a machine's own
  install location belongs.
- Anything of testing past its first phase, above: how a test is scaffolded,
  what it may reach of a package beyond its interface, mocks and integration
  environments, checks the compiler knows of (the `testing` package's are a
  library), and running examples. That is a design of its own, not yet made.
- WebAssembly (`--target`), which the prototype's `web` mode did.
- Of the GPU build: a package for the GPU alone (`targets = ["gpu"]`); a
  module per kernel, or a choice of which kernels to build (a package's one
  `.spv` holds them all, and those of every marked package it imports that
  has kernels too, since each is compiled into it from source); the GPU build
  described to `conec` like every other compile, rather than found on its
  search path; and another GPU target than Vulkan 1.3's SPIR-V (WebGPU's
  WGSL). Of the `gpu/` folder: one package's `gpu/` using another's (a
  part's kernel over a mesher in `sdfmesh/gpu/`, say). Only a marked package
  can be imported into GPU code today, and a marked package has no `gpu/`.
- A static library file (`.lib`/`.a`) for a library package; it builds an object.
- A lockfile and version selection; a registry with accounts or public
  registration (an index is written by whoever can push to it).
- An index on Linux with the Cone Congo, which is Windows only; `congo.py` fetches
  on any system with git.
- Of incremental builds: a cache for each set of `-D` defines (a build with
  other defines compiles everything again in the same folder); compiles in
  parallel.
