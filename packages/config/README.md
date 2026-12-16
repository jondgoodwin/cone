# config

Layered settings for a server: defaults written in code, a TOML file, environment variables and
the command line, lowest priority first. Built on `toml`, `env` and `args`; no C library.

```cone
var s = Settings();
s.setDefault("server.port", "8080");
s = s.merge(&Settings.fromToml(&doc));                 // [server] port = 9000  ->  server.port
s = s.merge(&Settings.fromEnv("APP", &keys));          // APP_SERVER_PORT       ->  server.port
s = s.merge(&Settings.fromMatches(&matches, &names));  // --server.port=N, only if given
match s.requireUInt("server.port") { ... }             // Err text: server.port: "abc" is not an integer (from environment APP_SERVER_PORT)
```

`examples/server.cone` is a complete program. The header of `src/config.cone` lists each choice
made: how keys map to environment names (`.` and `-` become `_`, `_` becomes `__`), why `fromEnv`
takes the keys the program expects (the `env` package cannot list the environment), that a value
that is present and bad is always an error even in the `OrDefault` form, and what `dump` shows.

Settings never calls `env.set`. A value is kept as text with its layer and its origin (the file
line, the variable name, the option) so an error and `dump` can say where it came from.
