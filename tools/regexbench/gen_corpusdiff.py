"""Make packages/regex/tests/corpusdiff.cone: 200 patterns over three haystacks, against the Rust `regex` crate.

The haystacks (a log of 4000 lines, a text of 40000 words with emails and non-ASCII words, and 1000 random short
strings one to a line) are made by the same small generator here and in the generated test, from a fixed seed. For
each pattern the Rust crate's answer (the match count and a digest of the spans; see `digest` and `digestlines` in
tools/regexbench/rust/src/main.rs) is stored in the test as a constant; the Cone package must give the same.

    cd tools/regexbench/rust && cargo build --release
    python tools/regexbench/gen_corpusdiff.py [path to regexbench.exe]
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "..", "packages", "regex", "tests", "corpusdiff.cone")
EXE = sys.argv[1] if len(sys.argv) > 1 else r"C:\src\zz-rusttwin-target\release\regexbench.exe"
M64 = (1 << 64) - 1

LEVELS = ["INFO", "INFO", "INFO", "INFO", "WARN", "ERROR", "FATAL", "DEBUG"]
PATHS = ["index", "login", "search", "api", "static", "users", "orders", "health"]
WORDS = ["alpha", "bravo", "charlie", "delta", "echo", "foxtrot", "golf", "hotel", "india", "juliet", "kilo",
         "lima", "mike", "november", "oscar", "papa", "quebec", "romeo", "sierra", "tango", "caf\u00e9", "na\u00efve"]
SHORT = ["a", "b", "c", "1", "2", " ", ".", "@", "-", "_", "E", "\u00e9", "Z"]


class Rng:
    def __init__(self, s):
        self.s = s

    def next(self):
        self.s = (self.s * 6364136223846793005 + 1442695040888963407) & M64
        return self.s >> 33


def log_hay():
    r = Rng(1)
    out = []
    for _ in range(4000):
        d = 1 + r.next() % 28
        h = r.next() % 24
        mi = r.next() % 60
        sec = r.next() % 60
        lvl = LEVELS[r.next() % 8]
        w = PATHS[r.next() % 8]
        n = r.next() % 100000
        t = r.next() % 5000
        out.append("2026-11-%02dT%02d:%02d:%02dZ %s /%s?x=%d took %d ms\n" % (d, h, mi, sec, lvl, w, n, t))
    return "".join(out)


def text_hay():
    r = Rng(2)
    out = []
    for _ in range(40000):
        k = r.next() % 40
        if k < 2:
            w1 = WORDS[r.next() % 22]
            num = r.next() % 100
            w2 = WORDS[r.next() % 22]
            out.append("%s%d@%s.com" % (w1, num, w2))
        else:
            w = WORDS[r.next() % 22]
            if r.next() % 7 == 0:
                w = w[0].upper() + w[1:]
            out.append(w)
        out.append(".\n" if r.next() % 12 == 0 else " ")
    return "".join(out)


def short_hay():
    r = Rng(3)
    out = []
    for _ in range(1000):
        n = r.next() % 25
        out.append("".join(SHORT[r.next() % 13] for _ in range(n)))
    return "\n".join(out)


PATTERNS = [
    "ERROR", "WARN", "ERROR|WARN|FATAL", "[0-9]+ ms", "[0-9]+", "\\d+", "\\w+", "\\s+", "[a-z]+", "[A-Z]+", "[A-Z][a-z]+",
    "(\\d{4})-(\\d\\d)-(\\d\\d)", "^(\\d{4})-(\\d\\d)-(\\d\\d) (\\w+) (.*)$", "(?m)^(\\d{4})-(\\d\\d)-(\\d\\d)T(\\S+) (\\w+) (.*)$",
    "(?m)^2026-11-\\d\\dT\\d\\d:\\d\\d:\\d\\dZ ERROR", "(?m)^2026-11-1\\d", "(?m)ms$", "(?m)^$", "^", "$", "\\b", "x*", "a|b",
    "[\\w.+-]+@[\\w-]+\\.[\\w.]+", "[a-z]+@[a-z]+\\.com", "\\w+@\\w+", "@", "\\.", "\\.\\n", "caf\u00e9", "na\u00efve", "\u00e9", "[\u00e9a]+",
    "(?i-u)error", "(?i-u)alpha|bravo", "(?i-u:CHARLIE)", "(?-u)ERROR", "(?-u)\\w+", "(?-u)\\bkilo\\b", "\\bkilo\\b", "\\bL\\w+",
    "took \\d+ ms", "took [0-9]{4} ms", "/\\w+\\?x=\\d+", "(GET|POST|PUT) /", "x=\\d+ took", "(INFO|DEBUG) /(\\w+)",
    "ERROR /(search|login)", "(?:alpha|bravo|charlie) \\w+", "(a|ab)(c|bcd)?", "(a*)*b", "a+?b*", "(?:a|b)*?c", "[ab]+", "[^a]+",
    "a.*b", "a.+?b", "a.{0,3}b", "[ab]{2,4}", "(?s).", ".", "..", ".*", ".+", ".*?", "\\n", "\\n\\n", "[^\\n]+", "[^\\n]*\\n",
    "1.2", "[12]{2}", "\\d\\d\\d\\d\\d", "\\d{5,}", "E[a-z]*", "E+", "Z+", "_+", "-+", " +", "\\s\\S", "[[:alpha:]]+", "[[:digit:]]+",
    "[\\d]+", "[^\\d\\s]+", "\\W+", "[a-c]\\d", "(?x) a b ", "\\x41", "\\u00e9", "\\Aa", "a\\z", "\\Ab", "b\\z",
]

LITS = ["ERROR", "WARN", "took", "alpha", "oscar", "x=", "INFO", "tango", "@", "ms", "2026-11-1", "e"]
MODS = ["{}", "{}\\w*", "\\w*{}", "{}\\d+", "[0-9]+{}", "({})+", "({})|zzz", "(?:{}|[0-9]{{3}}){{2}}", "{}$", "(?m){}$", "^{}", "{}.*", "\\b{}\\b"]


def build_patterns():
    pats = list(PATTERNS)
    i = 0
    while len(pats) < 200:
        lit = LITS[i % len(LITS)]
        mod = MODS[(i * 5 + i // len(LITS)) % len(MODS)]
        p = mod.format(lit)
        if p not in pats:
            pats.append(p)
        i += 1
    return pats


def hexed(s):
    return s.encode("utf-8").hex()


def rust_answers(pats, hays):
    lines = []
    for p in pats:
        for kind, text in hays:
            lines.append("\t".join([kind, hexed(p), hexed(text), ""]))
    out = subprocess.run([EXE, "cases"], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True)
    ans = [bytes.fromhex(l).decode("utf-8") for l in out.stdout.splitlines()]
    return ans


def cone_str(s):
    r = ['"']
    for ch in s:
        if ch == "\\":
            r.append("\\\\")
        elif ch == '"':
            r.append('\\"')
        elif ch == "\n":
            r.append("\\n")
        elif ord(ch) < 0x20 or ord(ch) == 0x7F:
            r.append("\\x%02x" % ord(ch))
        else:
            r.append(ch)
    r.append('"')
    return "".join(r)


TEMPLATE = open(os.path.join(HERE, "corpusdiff.template"), encoding="utf-8").read()


def main():
    hays = [("digest", log_hay()), ("digest", text_hay()), ("digestlines", short_hay())]
    pats = build_patterns()
    ans = rust_answers(pats, hays)
    keep = []
    rows = []
    for i, p in enumerate(pats):
        a = ans[3 * i:3 * i + 3]
        if "ERR" in a:
            print("Rust refuses:", p)
            continue
        keep.append(p)
        rows.append(a)
    print(len(keep), "patterns kept")
    pat_lines = ",\n".join("  " + cone_str(p) for p in keep)
    exp_lines = ",\n".join("  " + cone_str(" ".join(a)) for a in rows)
    src = (TEMPLATE.replace("@COUNT@", str(len(keep))).replace("@PATTERNS@", pat_lines).replace("@EXPECTED@", exp_lines))
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(src)


main()
