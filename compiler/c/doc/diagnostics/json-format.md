# `conec --diag-format json`

`conec --diag-format json` writes every diagnostic as one line of JSON (JSON Lines) on stderr, in the order the
diagnostics occur, instead of the text form. `--diag-format text` is the default and is today's output, unchanged.
This is a contract other tools read (agents, Congo, a language server): a change that is not an addition needs a new
`schema` number.

Only diagnostics are records. Anything else the compiler prints (`--version`, `--help`, a bad option, `--verbose`
progress, `--stats`) is not, and goes where it always went (mostly stdout). A reader takes stderr line by line and
skips a line that is not JSON.

## Diagnostic record

```json
{"schema":1,"severity":"error","code":1234,"message":"...","file":"src/a.cone","line":17,"col":11,
 "endLine":17,"endCol":17,"notes":[{"message":"... ","file":"src/a.cone","line":11,"col":3}]}
```

(One line in the real output.)

| field | meaning |
|---|---|
| `schema` | `1`. |
| `severity` | `"error"` (code below 3000), `"warning"` (3000 to 8999) or `"note"` (see below). |
| `code` | The number in `error.h`, as the text form's `Error N:`. `null` for a stop with no code (out of memory, a failed link step, "Compile abandoned"). |
| `message` | The message, without the `Error N:` prefix, as one string. |
| `file` | The path as the text form prints it after `^---`. `null` when the diagnostic has no source position. |
| `line`, `col` | 1-based. `col` counts characters, not bytes, as the text form's caret does. `null` with `file`. |
| `endLine`, `endCol` | The end of the span (exclusive). Equal to the start when the end is not known; see below. `null` with `file`. |
| `notes` | The lines the text form prints after the diagnostic (`... declared here`, `... as instantiated by this part of the source code`, `... in pass 2 of 3 of this '#each'`, the line of generated code). Possibly empty. |

A note is `{"message","file","line","col"}`; `file`, `line` and `col` are `null` for a note the text form prints with no
position (`... and N further instantiations not shown`, and the generated-code line, which has none of its own).

`severity: "note"` as a record of its own is only a note that follows no diagnostic (none is known to occur).

## Spans

`line`/`col` is where the text form's caret stands. The end is real only where the compiler knows the extent of what
it reports:

- reported at the lexer's current token (`errorMsgLex`, most parse errors): the end is the end of that token, when it
  is on one line;
- reported at a node (`errorMsgNode`, almost every type-check and flow error), after the token (`errorMsgLexAfter`),
  or at a byte position (`errorMsgPos`): the compiler keeps only the start, so the end equals the start;
- a position in compiler-generated code is reported at the declaration it was generated from, with the end equal to the
  start.

## Summary record

The last record is the count line, in place of the text form's `Unsuccessful compile: ...` or `Compile finished ...`:

```json
{"schema":1,"summary":{"errors":1,"warnings":1}}
```

A compile stopped before its summary (out of memory, the abandoned-compile stop) ends with a diagnostic record with
`"code":null` and no summary.

## Order and duplicates

Records are in the order the diagnostics were reported. The duplicate rule of the text form (a diagnostic with the
same code, place and message as an earlier one is dropped, with its notes) applies equally.
