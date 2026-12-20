# Documentation output: `conec --docs`

The contract other tools read (`congo doc`, `tools/library/build_docs.py`). Row 1456, decided by Jon on 12 Dec 2026.

## The rule

- `///` lines directly above an item are its documentation. Nothing but the item's own line may follow them.
- `//!` lines at the top of a module file, before its first item, are the module's documentation. The package root
  module's `//!` is the package's guide.
- Plain `//`, `/* */` and `////` are never documentation, under any tool. A plain `//` line between a `///` run and
  its item breaks the attachment.
- The text is Markdown; the first paragraph is the summary. The marker is stripped from each line (`/// ` or `///`).
- Warning 3011 (`WarnDocStray`) fires for a `///` run not directly followed by a declaration, and for a `//!` run
  after the module's first item.
- Attributes in Cone follow the keyword, so none can sit between a doc and its item.

## `conec --docs` and `--docs-public`

`conec --docs` parses the files compiled and prints one JSON document on standard output; `--docs-public` is the same
with public items only. Private items are otherwise included, with their `visibility`, so a renderer can choose.

```
{"schema": 1, "package": "<name>",
 "modules": [{"path", "file", "doc"}],
 "items": [{"kind", "name", "path", "visibility", "signature", "doc", "file", "line", "members": [...]}]}
```

- `schema`: 1. Changes that remove or rename a field raise it.
- `modules[]`: every module, `path` dotted, `file` relative to the package source folder, `doc` the `//!` text ("" if none).
- `items[]`: in source order. `kind` is one of `fn global field variant struct enum trait alias const macro mod-trait
  actor actor-trait`. `path` is dotted from the package root. `visibility` is `pub` or `private`.
  `signature` is the source text from the span start to the body or header end the span records (no resolved types yet).
  `doc` is the marker-stripped Markdown, `""` when the item has none: the missing-docs list is a filter on this.
  `line` is 1-based. `members[]` holds items of the same shape for fields, variants, methods, trait members and the
  items of an `extern` block.

Under `--docs` an `import` does not load the imported module: the JSON holds only the package's own source text, and
a name an import would bring in is never needed. So a package may have a file named like its own import (`src/core.cone`
beside `import core`) and still be documented. The one exception is `actors` (and what it imports), which is still
loaded, because the parser needs it for an `actor` or an async generator (otherwise Error 1252).

The spans come from `dclSpanAdd` (`compiler/c/ir/dclspan.c`); the printer is beside it. The golden file
`tools/congo/golden/doc_two_modules.json` is the output for a two-module package.
