# Packaging and install, step 0 (row 1494, lane 4873, 19 Dec 2026)

A report. It changes no code and decides nothing. Where it says "run", the command and its output are given; "read, not run" means
the code or document was read only. Sizes are of the published release `61287980` (17 Dec), downloaded from
`https://cone.jondgoodwin.com/downloads/61287980/cone-61287980-windows-x64.zip` (54,179,165 bytes, SHA-256 equal to `latest.json`'s:
`sha256sum` printed `44139ff5...1889`). "MB" is 1,000,000 bytes.

## 5 first: Jon's questions, in plain words

**Are we forcing people to download the source of all the packages, used or not?** Yes, today. The zip holds all 196 package folders
(195 Congo packages with a `congo.toml`; `conestd`, the runtime, is the 196th and is not a Congo package) because the October brief asked for it: "ALL packages, 3D ones included,
so a builder needs no fetching" (`Ruminations\brief-downloads-and-registry-2026-10-13.md`, PUBLIC item 1; read). The reason was
simple: with everything inside, a program builds with no network, and nothing depends on a package index being reachable. The
cost is real but smaller than it sounds: the package *sources* are 7.9 MB of the 54.2 MB download. The compiler is 20.4 MB.

**Isn't that how Cargo / rustup does it?** Yes. `rustup` installs the toolchain (the compiler, the standard library, Cargo); a
library crate is fetched only when a project's `Cargo.toml` names it, and then kept in a local cache. (Cargo book, "Cargo home": the Cargo home "functions as a download and source cache"; section 2.) What I measured on their side: `rustup-init.exe` is 12.9 MB, and one Rust
1.90.0 Windows toolchain is a 200 MB `.tar.xz` (HEAD requests, below). So Rust's first download is far larger than ours; what it
does not carry is every library anybody wrote. Our "standard library" is 195 packages because our domain libraries (render, sculpt,
sdl, tls...) live beside it; Rust's equivalents are crates fetched on demand.

**Why do we repackage OpenSSL and SDL, and why again every time?** Those are C libraries that packages wrap (`sdl` wraps SDL3; `tls`
and `quic` wrap OpenSSL). On Windows nobody has them, and the linker needs the import library and the program needs the DLL beside
it. Putting the prebuilt files in the package that needs them (`packages/tls/clib/`) is what lets `congo run` work on a fresh
machine. "Every time" is the part that is wrong: `quic` carries its own copy of `tls`'s four OpenSSL files (2.8 MB compressed), and
Python carries a third `libcrypto-3.dll`, its own build. The two package copies are plain duplication and could go with no
design decision. The files are never committed to git (`git ls-files packages` summed by size: 0 bytes under any `clib/`; run); `release.py windows`
copies them in from `tools/deps/fetch.py`'s pinned download at release-build time.

**And Python?** Congo today is a Python program (`tools/congo/congo.py`; `bin\congo.cmd` runs `python\python.exe congo.py`).
Python's embeddable zip is 10.9 MB of the download (21 MB unpacked). It leaves when the Cone Congo replaces `congo.py`
(rows 1460, 1463, 1464, held, as the brief says; read, not checked).

**What does an update download again?** All of it: `congo update` fetches the whole archive, checks its SHA-256, unpacks beside
the install and swaps (`congo.py` `cmd_update` and `fetch_release`; README "Updating an installed Cone"; read, not run against a newer release as there is none
newer than the installed one). So 54 MB, whether one line of one package changed or not. `rustup update` does the same in kind: it
downloads the new toolchain's components (the rustup book's `basics` page shows `info: downloading component 'rustc'` and the like; the
basics, channels and components pages say nothing about deltas or fetching only what changed: docs silent, so "no delta" is not claimed). Cargo's crates are
not part of that: the Cargo book's "Cargo home" page says downloaded dependencies are stored in `registry/cache` under `$HOME/.cargo/` (`CARGO_HOME`), as `.crate` archives.

### The download by part (Windows zip, compressed; measured with `zipfile` over the published file)

| Part | Compressed | Unpacked | Note |
|---|---|---|---|
| compiler (`bin\`: `conec.exe`, `conestd.lib`, `congo.cmd`) | 20.35 MB | 46.2 MB | `conec.exe` alone 45.8 MB: LLVM is linked in |
| Python (embeddable) | 10.85 MB | 21.1 MB | goes with the Cone Congo |
| package sources (`src/`, `examples/`, manifests) | 7.91 MB | 32.0 MB | 195 packages |
| package tests (`packages/*/tests/`) | 7.02 MB | 21.1 MB | |
| C libraries (`clib/`: quic 2.98, tls 2.83, sdl 1.21) | 7.02 MB | 21.2 MB | quic's OpenSSL copy = 2.82 MB of the quic figure |
| Congo (`tools/congo`), licences | 0.13 MB | 0.4 MB | |
| total (plus zip bookkeeping) | 53.28 MB | 142.0 MB | file is 54.18 MB; installed folder 153 MB (`du -sm`) |

Command: `python zs.py` over `cone-61287980-windows-x64.zip` (scratch script, in lane folder `C:\src\zz-lane4873`). The Linux
tarball is 56,994,733 bytes (`curl -I`, Content-Length); it has no Python and no C libraries but a statically linked `conec`
(read, not unpacked).

So: if every package source, test and C library left the download, it would shrink by about 22 MB of 54 (to roughly 32 MB, 21 MB once
Python is gone). Most of what is left is the compiler.

### The options, side by side (Windows; sizes compressed)

| | First download | No network | A C library on Windows | We host and keep |
|---|---|---|---|---|
| 1. Everything inside (now) | 54.2 MB | everything works, sdl and tls included | prebuilt files inside the package that wraps it | 2 archives per release, install scripts, `latest.json` |
| 2. Compiler + small standard set; rest fetched on first import, as now by git | about 32 MB (21 MB without Python) + the set (floor 0.3 MB: core, stdio, collections; the chosen set is unmeasured) | the set, plus whatever was fetched before | **not solved**: a fetch gives a checkout with no `clib/`, so `tls` and `sdl` do not link | a public index, and the public repository's commits |
| 3. As 2, one archive per package, its prebuilt C libraries inside | same as 2; a fetched package is its own size (tls about 3 MB with its OpenSSL, sdl 1.2, quic 3.0, a plain package well under 1) | same as 2 | inside the archive, per system | an archive per package per version (about 15 MB per release in all: 7.9 sources + 7.0 C libraries), their hashes in the index, a release step to build them |

Option 1 with the tests and the duplicate OpenSSL removed (D7) is a fourth: about 44 MB, everything else as option 1. Sizes of
rows 2 and 3 are computed from the table above, not downloaded; no archive per package exists yet.

### Your findings, checked

- *All packages in the zip by choice*: confirmed (the brief's item 1, read).
- *Index is private*: confirmed. `gh repo view jondgoodwin/cone-registry --json visibility,name` printed
  `{"name":"cone-registry","visibility":"PRIVATE"}`. The `jondgoodwin/cone` repository is PUBLIC (`gh repo view ... -q .visibility`). So the
  only gate on fetching by name is the index.
- *Jon, 12 Oct*: the brief quotes him as above; whether "I don't want people registering" also meant "nobody may read the index" is
  not stated anywhere I read. An index anyone can read and only we can write is a different thing from registration, and is
  an option to put to him (decision 5 below).
- *A fetch clones the whole Cone repository at the commit (74 MB)*: README says "the repository at that commit, alone (`--depth 1`)"
  (read). The tracked files at master `e9274d82` total 79.4 MB (`git ls-files` summed with `getsize`: packages 54.3, test 9.7,
  compiler 9.5, doc 3.1, tools 1.5), so about the session's figure. **Measured transfer:** `git clone --depth 1 https://github.com/jondgoodwin/cone.git` into a scratch folder produced a single pack of
  22.88 MiB (24.0 MB; `git count-objects -vH`, `size-pack`), `.git` 25.4 MB on disk. So the 74-79 MB figure is the checked-out size, not what crosses the network; the transfer is about 24 MB.
  The point stands: to get a 0.5 MB package you receive the compiler and the test suite.
- *`tls`'s OpenSSL is not in the checkout*: confirmed by `packages/tls/congo.toml`: `paths = ["../../deps/openssl"]`, "from
  `python tools/deps/fetch.py`, ... (git ignores it)". The README says so too ("has to be set up as it says before it builds").
  So a fetch by name today gives a `tls` that does not link on Windows.
- *`libcrypto-3.dll` three times*: confirmed: `tls/clib` 6,021,880 B, `quic/clib` 6,021,880 B (same size; 2.09 MB compressed
  each), `python/` 5,231,472 B (1.86 MB; a different build). Python's goes when Python does.
- *20 MB of tests*: 21.1 MB unpacked, 7.0 MB compressed. **Can the tests simply go?** For a person writing programs, yes. Two
  things use them: `smoke.py` runs `actors/tests/defaults.cone` and the `sdl` and `tls` tests *from the archive* (read), and
  `congo test` of a repository package needs its `tests/` (in an install, there would be nothing to run). **Run:** I copied the installed tree (153 MB), deleted every `packages/*/tests/` and `quic/clib`'s four OpenSSL files
  (`libcrypto-3.dll`, `libcrypto.lib`, `libssl-3.dll`, `libssl.lib`): 111 MB. With that tree, `congo.cmd new hello` then `congo run` printed `Hello, world!`;
  `congo test loopback` in `packages/tls` printed `test loopback ... ok` (1 passed) once `tls/tests/loopback.*` and `tls/tests/certs` were put back (without `certs` it failed with
  "certificate chain could not be loaded from ../../../../tests/certs/server.pem": the test reads its own fixtures, so `smoke.py` must keep or fetch those); `quic` compiled
  (`Finished debug library object build\debug\quic.obj`) but has no tests, I did not link an executable that uses quic, and the `paths` change for quic was **not made**, so quic's *link* without its OpenSSL copy is unproven. Logs: `C:/src/zz-lane4876/{new,hello,tls,tls-full}.log`. **Can the duplicate OpenSSL go?** `quic` could point its `paths` at `tls`'s `clib`, or the release could
  put OpenSSL in one shared folder; that is a manifest and `release.py` change, not run. Both together save about 9.8 MB of the
  54.2 (18%), with no change to what a download holds in kind.

## 1. Inventory

### Versions
- `congo.toml` has `version = "MAJOR.MINOR.PATCH"`; the README's table says "Recorded and checked for form; never compared yet". Run:
  `grep -h '^version' packages/*/congo.toml | sort | uniq -c` printed `195 version = "0.1.0"`. Every package is 0.1.0.
- A package imports another by name only (`import tls`); there is no `[dependencies]` table and no version in an import
  (README "Imports": "There is no version choice yet: the copy the registries find is the one used").
- An index entry is `name`, `git`, `commit`, optional `path` (README, "Index registries"): one commit per name, so there is
  one version of a package in the index at a time. `congo publish` "moves the pin" (read, `cmd_publish`).
- Cone itself has no version number: a release is a commit. `VERSION` says `Cone, commit <40 hex>`, platform, commit time;
  `latest.json` names the newest. Run: `congo.cmd update --check` on the installed copy printed
  `Installed Cone 61287980 of 2026-12-17 05:37:30 UTC` / `Newest Cone 61287980 ...` / `Up to date`.
- **Cannot:** express "needs `noise` at least X"; keep two versions of a package; say which Cone a package was written for.

### Lock file
- Nothing. README "Not built yet": "A lockfile and version selection". `Backlog\build-experience.md` requirement 5:
  "`congo.lock` pins every dependency; the same lock gives the same build... with the registry work"; `Backlog\congo.md`
  (Flows, "Package Retrieval") describes a "buildstate file" and semver narrowing, none built (read).
- What stands in for one: an index entry pins an exact commit (a push elsewhere changes nothing), and Congo's build cache keys on a
  SHA-256 of everything `conec` reads (README "What a build does", read). The cache key holds absolute paths, so two checkouts
  share nothing.
- **Cannot:** record what a build used; make a second machine build the same; detect that the index moved a pin under you.

### Release builds
- `tools/release/release.py` (710 lines): `export`, `windows`, `linux`, `stage`, `fetch-python`. Run: `python tools/release/release.py --help`
  printed those five subcommands. It builds both archives from `git archive REV`, writes VERSION, SHA-256s, `latest.json`,
  `install.ps1`, `install.sh`, `download.html`; "Nothing here uploads anything" (docstring). Windows needs LLVM 23, CMake, Ninja,
  VS 2022, SDL3's kit, the fetched OpenSSL, ngtcp2 built by `build_ngtcp2.py`, and the pinned Python zip (`pins.toml`, SHA-256-checked).
  Linux builds in a Docker image (`linux-build.Dockerfile`) so that LLVM links statically.
- `smoke.py` unpacks an archive in a clean environment, runs `congo new hello; congo run`, an actors test, and on Windows the sdl and tls tests
  (read, not run: it needs a built archive and a long run).
- A live release exists: `curl https://cone.jondgoodwin.com/latest.json` printed commit `61287980dbe6...`, 17 Dec 05:37 UTC, both archives.
- **A package has no release build at all.** The unit is the Cone commit; the packages are files inside it.
- **Cannot:** build one package's archive; build for macOS or Linux ARM or Windows ARM; sign the Windows executables (they say so);
  say what changed between two releases (an archive is replaced whole).

### One install command
- `irm https://cone.jondgoodwin.com/install.ps1 | iex` and `curl ... | sh`. The script is per release: the commit and SHA-256 are
  written into it. Run: I fetched `install.ps1` (`curl`), then
  `pwsh -NoProfile -Command '$env:CONE_HOME=...\inst\cone; $env:CONE_NO_PATH="1"; $env:CONE_ARCHIVE=<the zip>; & install.ps1'` printed
  `cone: SHA-256 verified`, `installed Cone 61287980 in ...\inst\cone`, `found the Microsoft C++ build tools`. (Windows PowerShell 5 in
  this sandbox lacked `Get-FileHash`; pwsh worked. A user's PowerShell 5 has it; I did not test on one.) The installed tree is 153 MB.
- It installs the compiler, Congo, Python and all packages; adds `bin` to the user PATH; checks for Microsoft's C++ Build Tools but
  does **not** install them (it prints Microsoft's bootstrapper link and arguments, and a `winget` line where `winget` is found). On Linux, `build-essential`, `python3`, `git` and, for `tls`, `libssl-dev` are
  prerequisites the user installs (`release.py` README text, read). The Build Tools it asks for are the C++ workload with `--includeRecommended`. An explicit set (the workload
  with the MSVC x64 tools and one Windows SDK, 22621) is not smaller or faster: measured on fresh Windows 11 machines it took 522-526 s,
  1.83 GB downloaded and 6.95 GB on disk, against 519 s, 2.04 GB and 6.38 GB for the workload with `--includeRecommended`. `hello` and the `tls` example link with both (row 1640 report).
- `congo update` (`--check`, `--rollback`): run `--check` as above. Whole-archive replace, one release kept as `<install>.previous`
  (README, read; the swap itself not run, as no newer release exists).
- **Cannot:** install a single package or a different release than the newest; upgrade the Build Tools; work with no network.
- A project's build shows the warnings of its own packages and not of the library's; `--all-warnings` shows them all. A package's `congo.toml` may name the systems it runs on, which Congo checks before compiling.

## 2. How others do it
Each claim is from the tool's own documentation, read on 19 Dec; the page is named. Quotes are short.

- **Cargo.** Version requirements: "`1.2` := >=1.2.0, <2.0.0"; "Caret requirements are the default version requirement strategy" (Cargo book, *Specifying Dependencies*,
  doc.rust-lang.org/cargo/reference/specifying-dependencies.html). `Cargo.lock` "contains exact information about your dependencies"; "When in doubt, check `Cargo.lock` into the
  version control system" (*Cargo.toml vs Cargo.lock*, .../guide/cargo-toml-vs-cargo-lock.html; that page does not split binaries from libraries; *Specifying Dependencies*
  says exact pins may suit a package nobody depends on, "e.g. it only has a `[[bin]]`"). The cache: "The 'Cargo home' functions as a download and source cache", default `$HOME/.cargo/`;
  `registry/cache` holds "compressed gzip archives named with a `.crate` extension", unpacked into `registry/src` when needed (*Cargo Home*, .../guide/cargo-home.html). `cargo install`
  builds a Rust binary from source and puts it in the installation root's `bin` folder, using the package's `Cargo.lock` by default (*cargo install*, .../commands/cargo-install.html).
  The index: the sparse protocol "downloads each index file using an individual HTTP request"; each entry has a `cksum`, "A SHA256 checksum of the `.crate` file" (*Registry Index*,
  .../reference/registry-index.html). Cost to a small team: a solver, range syntax, and a hosted registry (an index and archives). The payoff is that users' habits already match.
- **Go modules.** "the highest required versions comprise the build list: they are the minimum versions that satisfy all requirements"; "MVS is deterministic, and the build list doesn't
  change when new versions of dependencies are released"; "Unlike other dependency management systems, the build list is not saved in a 'lock' file" (go.dev/ref/mod, *Minimal version
  selection*). `go.sum`: "After downloading a `.mod` or `.zip` file, the `go` command computes a cryptographic hash and checks that it matches a hash in the main module's `go.sum`
  file"; on a mismatch it "reports a security error and does not install the file in the module cache" (same page). A proxy answers `$module/@v/list`, `.info`, `.mod` and `.zip` requests,
  and `GOPROXY` is "a comma-separated list of proxy URLs or the keywords `direct` or `off`" (same page, *GOPROXY protocol*). "Starting with major version 2, module paths must have a major version
  suffix like `/v2`". Cost: the least machinery; the price is that updating is an explicit command.
- **Zig.** The only page I could read that describes packages is the 0.11.0 release notes, *Package Management* (ziglang.org/download/0.11.0/release-notes.html), so it may be out of date:
  a `build.zig.zon` lists `.dependencies`, each with `.url = "...tar.gz"` and `.hash = "12200f41..."`; "The hash is not of the archive itself, but of its contents"; with the hash left out, "`zig build` will emit an
  error containing the expected hash". Version ranges and resolution: the notes are silent. They say "The package manager is in its early stages, and will likely undergo significant
  changes before 1.0." The `build.zig.zon.md` page on GitHub returned 404 and the *Build System* learn page has no package section. Cost: almost nothing to build; every update is a hand edit.
- **rustup / ghcup.** rustup book: "Many `rustup` commands deal with *toolchains*, a single installation of the Rust compiler" (concepts/toolchains.html); "`rustup` assists with installing
  different channels, keeping them up-to-date, and easily switching between them" (concepts/channels.html); "When a new version of Rust is released, simply type `rustup update`", with example output
  showing components downloaded (basics.html); `rustup self update` "will not download new toolchains" (same page). The *minimal* profile "includes as few
  components as possible to get a working compiler (`rustc`, `rust-std`, and `cargo`)" (concepts/profiles.html). The book is silent on deltas or changed-only downloads.
  rustup-init is 12.9 MB and one Rust 1.90.0 Windows toolchain 199.9 MB (`HEAD` Content-Length, measured). ghcup is "the main installer for the general purpose language Haskell"; its guide shows
  installing a specific GHC version and setting the active one, `ghcup upgrade` ("update ghcup itself"), and a cache in `~/.ghcup/cache` (haskell.org/ghcup/guide/). Cost: a channel manifest,
  per-component archives, hosting several releases; it buys the installer and the toolchain separate lifetimes.

## 3. The decisions

**D1. Version syntax and ranges.**
- (a) Exact pins only: `noise = "0.1.2"` means that version. Cheapest (about 8 h: a dependency table in `congo.toml`, the index keyed by
  name and version, and a check). Wrong if two packages need different versions of a third and one cannot be bumped; that is the
  moment to move to (b) or (c), and exact pins are a subset of both.
- (b) Cargo ranges and "newest that fits". About 30 h plus its tests; needs a solver and a decision on 0.x rules. Wrong if the
  ecosystem stays at a dozen packages written by us, where its flexibility is never used.
- (c) Go's minimal selection: a written version is a minimum; the build uses the oldest that satisfies all. About 15 h, no solver;
  results never change without an edit. Wrong if people expect "update picks the newest" without a command.
- **Recommend (a) now, designed so that (c) is a later change in the lock and resolver only.** Why: every package is 0.1.0 today,
  there is one pin per name in the index, and nobody outside publishes. The syntax cost is small, but the *index format* change
  (one entry per name *and version*) is what the later choice also needs, so build that once. Do not build ranges for packages that do not exist.

**D2. Where the lock lives and what it records.**
- (a) `congo.lock` beside the root package's `congo.toml`, TOML, one table per package: `name`, `version`, `source` (index URL or
  `git+<url>#<commit>`, or `cone-release`), `sha256` of the package's tree. Written by `congo build` when absent or when
  dependencies changed, checked on every build. About 12 h with D1(a).
- (b) A file in the Congo home keyed by package path (like today's cache). About 6 h, but not in the repository, so it is no
  lock: two machines differ. Wrong for the stated purpose (requirement 5 of `build-experience.md`, "the same lock gives the same build").
- (c) Hashes in the manifest (Zig). About 8 h, no new file; wrong because a program's manifest then mixes what the author asked for
  with what a build found.
- What would make (a) wrong: a tree hash that differs between Windows and Linux checkouts (line ends: `release.py` builds from
  `git archive`, so hash the archive's bytes of each file, not a working tree's).
- **Recommend (a),** committed for executables and optional for libraries. Record the hash of the *source tree*, not of an archive,
  so that D3's archives and a git checkout verify against the same value. This also fixes the "cache key holds absolute paths" problem
  only if the key moves to the tree hash, which is a separate row (requirement 4); say so rather than fold it in.

**D3. What a release build means for a package, and for Cone.**
- Cone itself: keep today's, a commit's archive per system (it works; run above). It needs one addition for the install: a
  version label people can say. A commit's 8 hex digits is not one. Options: keep the hash; add a date (`2026.12.17`); add a number.
  **Recommend** the commit time as the visible name (it already is in `latest.json`), no decision on numbering until there is
  something to be compatible with.
- A package: (a) none (a package is a commit in a repository, as now); (b) a source archive per package version: the package folder
  (without `tests/`), plus per system the `clib/` files it needs, with a SHA-256, listed in the index; (c) a built library
  per package per Cone release. (c) costs a Windows and a Linux build per package and breaks when the compiler changes; not recommended.
  **Recommend (b).** Cost: a `release.py packages` step, about 16 h, and hosting: all 195 package archives are about 8 MB of sources
  plus 7 MB of C libraries per release, which is nothing; the real cost is that every release writes 195 hashes into the index.
  Wrong if packages split across several repositories (then who builds the archive?): the answer is the author's CI, not ours; build
  `congo publish` to upload an archive, which is the future row, not this one.

**D4. What the one install command installs, and where.**
- (a) As now: compiler, Congo, Python, all packages. 54 MB; works with no network.
- (b) Compiler, Congo (and Python until the Cone Congo), the packages `congo new hello` and the tutorial reach; others on first
  import, from the index, each one archive (D3b). About 32 MB now, 21 MB later, plus the standard set (**the set is not chosen**; as a floor,
  the import closure of `core`, `stdio`, `collections` and `conestd` is `collections, conestd, core, libc, stdio, trace` and measures 0.29 MB compressed, 1.0 MB unpacked, tests excluded; the
  packages `congo new hello` and the tutorials reach would add to that, and cannot be measured until they are chosen). Run: `python clos.py <zip>` (follows `import name` lines in each `src/*.cone`).
- (c) (b), plus an `all` command that fetches everything for an offline machine.
- **Recommend (b), with (c) as a later convenience,** if Jon wants smaller first downloads; **not before** the C libraries have a
  home (D3b carries them), because today's fetch by name gives an unbuildable `tls` and `sdl`. Platforms: Windows x64 and Linux
  x86-64, as now; macOS has no archive, no LLVM build and `os` lists in manifests only name it. The install should keep *not*
  installing the Microsoft Build Tools: they need administrator rights and Microsoft's licence terms.
- What would make (b) wrong: a user's first `congo run` of a 3D sample fetching 20 packages over a slow link; or the index host being down
  the day of a demonstration. Mitigation: `all`, and the cache.

**D5. Who can read the index.**
- (a) Private, as now (nobody outside can fetch by name). (b) Public read, our write: the repository is public, writes by our account only;
  Jon's 12 Oct words ("I don't want people registering ... private GitHub repo for now") were about registration; this is
  not registration. (c) A served `index.json` on the site, built from the repository (no git for a user at all).
- Cost: (b) about 3 h (change the repository's visibility and `index` setting); (c) about 12 h. (b) is wrong if Jon wants the list
  of packages hidden, which is the thing he may have meant.
- **Recommend (b)** if D4(b) is chosen: without it nobody can fetch, and it is needed by D4. (c) is a later step: it removes `git` from the
  user's list of prerequisites, which matters more on Windows than on Linux. **Jon's decision**, because he said otherwise once.

**D6. How an installed Cone updates.**
- (a) As now: whole archive, checked, swapped, one rollback. 54 MB each time; but it exists and works.
- (b) (a) after D4(b): the compiler (32 MB) on each release; packages fetched when their pins change.
- (c) A delta or per-file update. Not recommended: no one has asked, and it is a hard thing to get right on Windows' locked files.
- **Recommend (a), then (b) falling out of D4.** One addition: `congo update` should say how big the download is before it starts
  (`curl https://cone.jondgoodwin.com/latest.json` printed, per archive, only `file` and `sha256`: no size field; adding one is part of the work).
  Wrong if releases come daily to users; they do not.

**D7 (small, independent). The duplicate OpenSSL and the tests.** Remove `quic`'s copy of OpenSSL and the `tests/` folders from the
archive (saves 9.8 MB compressed, 18%; section 5 shows hello and tls's loopback test run without them, but quic's link without its copy is unproven), keeping `smoke.py` working by running its tests from the source tarball. **Recommend: do it
now, whatever D4 says** (about 6 h, row A). It is wrong if someone builds a package from the installed tree and needs its
`tests/`; the install has nothing to run them for. The one reason to keep tests in an archive is that people read them as examples; `examples/` stay.

## 4. Row plan, if the recommendations stand

| # | Lane | Hours | Depends on | Needs from Jon |
|---|---|---|---|---|
| A | Trim the archive: share OpenSSL between `tls` and `quic`; leave `tests/` out; `smoke.py` runs from the source tarball; check on a built release | 6 | none | go-ahead for D7 |
| B | `[dependencies]` with exact versions in `congo.toml`; the index keyed by name and version; `make_index.py` and `congo publish` write versions; checks | 10 | none | D1(a) |
| C | `congo.lock`: write, check, tree hash of each package; `--locked` build | 12 | B | D2 |
| D | Package archives: `release.py packages` writes one archive per package (source, `clib/` per system), SHA-256, into the index and the site | 16 | B, A | D3(b) |
| E | Fetch from the archive on first import (replaces the git clone for packages that have one); cached in the Congo home; offline uses the cache | 14 | D | D4(b), D5 |
| F | The small install: the standard set chosen and measured; `release.py` leaves the rest out; `smoke.py` covers a first import; `congo update --check` shows size | 10 | E | the standard set; D4 |
| G | Open the index to read (public repository or served file) | 3 | E | D5; his word on it |
| H | Python out of the download | held | rows 1460, 1463, 1464 | none |

About 71 hours if everything stands; A alone is a day and is worth doing first. B and A can start with no further design.
C-G follow in that order. The Cone Congo (H) changes where B, C and E are written (Cone, not Python): sequencing B-E in Python first and
porting is a cost that design chat should weigh against waiting for the Cone Congo, which I did not size.

## Evidence (commands run in this lane)
- `curl -s https://cone.jondgoodwin.com/latest.json`: commit 61287980, 2026-12-17 05:37:30 UTC, both archives.
- `curl -O .../cone-61287980-windows-x64.zip` then `sha256sum`: `44139ff5...1889`, equal to `latest.json`.
- `python zs.py`: the size table above (zip contents, compressed and raw).
- `pwsh ... install.ps1` with `CONE_ARCHIVE`, `CONE_HOME` in a scratch folder, `CONE_NO_PATH=1`: installed, 153 MB (`du -sm`).
- `congo.cmd update --check` on that install: up to date; `congo.cmd --help` lists `publish` and `update`.
- `python tools/release/release.py --help`: five subcommands.
- `curl -sIL` on `rustup-init.exe` (12,873,728 B), `rust-1.90.0-...windows-msvc.tar.xz` (199,904,472 B), `...linux-gnu.tar.xz` (202,999,512 B), `.msi` (285,101,056 B).
- `gh repo view jondgoodwin/cone-registry`: PRIVATE; `jondgoodwin/cone`: PUBLIC.
- `git ls-files` sizes at `e9274d82`: 79.4 MB (packages 54.3 MB; 21.7 MB of it `tests/`; `clib/` 0).
- Not run: `release.py windows|linux|stage`, `smoke.py` (need a build machine and an hour), a clone of the repository by `congo` (would
  write into a Congo home), a Linux install.
- Added on the send-back (lane 4876): `git clone --depth 1` of the repository: pack 22.88 MiB; `curl latest.json`: no size field; `clos.py` over the zip: standard-set floor 0.29 MB;
  trimmed install (no `tests/`, no quic OpenSSL copy): hello runs, `congo test loopback` of `tls` passes (logs `C:/src/zz-lane4876/*.log`); the docs of Cargo, Go, Zig (0.11 notes), rustup and ghcup read by page (section 2).
