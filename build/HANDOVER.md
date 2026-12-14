# Row 1522 handover (lane 4448)
Done (UNCOMPILED, never built): packages/http/src/headers_more.cone (cookies, SetCookie, parseAuthorization,
MediaType, Accept/negotiate), packages/http/tests/headers_more.cone (no .out yet; expected last line "N checks passed"),
`import binarytext use decodeBase64;` in http.cone. Compiler copied to build/x64-release (base == master 09efc065e).
Blocked: every loaded-run.ps1 -LrBuild waited 30+ min on a dispatcher quiet window held until 07:36 (log build/master-4448-proof.log).
Next: (1) PROVE ON MASTER: move src/headers_more.cone aside (copy kept at build/hm.cone), run `congo test` in packages/http via
loaded-run -LrBuild (script build/run4448.ps1 does master proof then head), save log, put back. (2) compile head, fix errors
(guesses: Option/Result match syntax, `&SetCookie.make(..)` temporaries in tests, `out <- a, b` on String, `continue`/`break`
in while, tuple-free). (3) bless headers_more.out after hand-checking counts. (4) check list in brief; `python tools/library/check_catalogue.py`
only if a package is added (none). (5) merge origin/master, test_congo, PR listing every new public name.
Judgement calls: parseCookieHeader returns CookieHeader{cookies,skipped} not List of tuples; SetCookie has public fields +
toHeader() Result (not toText; toText(out) convention is printing); expires is an HTTP-date String (no calendar dependency);
Credentials is a struct with AuthScheme kind (no enum payloads); non-UTF-8 Basic refused; q>1 clamped; malformed q skips the member;
empty Accept accepts the first offered; Accept params ignored in matching except as specificity tie-break; http now imports binarytext.
