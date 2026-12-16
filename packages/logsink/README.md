# logsink

A console sink for the `trace` package: `logsink.install(Level.Info)` and every event of a kind no more detailed
than that is written as one text line on standard output (RFC 3339 UTC time, level, target, text,
`name=value` fields). The source's header comment (`src/logsink.cone`) is the account of the package, the line
layout and how lines stay whole; `doc/manual/lib-logsink.html` is the page for its users. It imports `trace`,
`calendar`, `time`, `collections` and `stdio`.

## Structured output

`installJson(max)`, `installJsonFile(path, max)` and `installRotatingJsonFile(path, max, maxBytes, keep)` write one
JSON object a line for a collector (Loki, Elastic, Datadog), sharing the text sinks' file, lock and rotation. A line
(static fields from `StaticFields`, then time, level, target, message, then the event's fields by name):

```
{"service":"api","time":"2026-11-11T09:30:15.250Z","level":"INFO","target":"fetcher","message":"fetched","bytes":5120,"took":830000}
```

A NaN or infinite float is `null`, a duration is nanoseconds, ill-formed UTF-8 becomes U+FFFD, and private values are
shown as `<private>` as in the text lines. `formatJson` / `formatJsonWith` are the pure layout. Tests: `json` (the
layout, on events built by hand) and `jsonfile` (child processes: threads, rotation, console, a second install).

## Run

```
congo test        # in this folder
```

`whole` starts child processes of itself (8 threads, then 8 actors, logging at once) and checks their captured
output line by line.

## Not here

Rotation by time, colour, another stream than standard output. (`installFile(path, max)` is the file sink, `installRotatingFile(path, max, maxBytes, keep)` rotates it by size: see the source's
header comment, "THE FILE SINK".) It also imports `fs`, `path`, `posix` and `sync`.
