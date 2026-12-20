#!/usr/bin/env python3
"""sitecheck: compile every Cone sample on the website and in the manual.  (tools/sitecheck.README: see this header)

Extracts each <pre> block from conesite/public/*.html and doc/manual/*.html (HTML-unescaped, tags stripped), sorts
it, and runs `conec --check` (reports every error a compile would, writes nothing) on it, one scratch folder per
block, with the default compiler. Nothing in the repo or in any build is touched; no page is changed.

Classes (a block is a program if it has `fn main`, else a fragment):
  compiles            a program that checks (a `mod` line is added when the block has none)
  fragment            no `fn main`, and its declarations check as they stand (a `mod` line added)
  wrapped             no `fn main`, checks once its statements sit in `fn main() { ... }`, imports hoisted
  context             checks once the imports a page leaves out are added (LEVELS) and loose statements sit in fn main
  marked              `<pre class="frag">`: the page says it is a fragment (needs another block, shows a refusal or
                      core's own text); it is not checked and not counted as a failure
  fails               does not check; first error, line and a likely cause are given (also `context-fragment`: a fragment
                      whose names come from the page's text; `compiler hang`: conec --check ran over 30 s)
  not-code            program output, a shell command, a diagram: nothing of Cone's shape

Likely cause of a failure: `elided` (the sample has `...`), `not-built` (the page says "not built", "not yet built",
"planned" or "proposed" near the block), `stale-or-bug` (anything else: a stale sample or a compiler bug; read the
first error).

    python tools/sitecheck.py [--conec PATH] [--out report.md] [--jobs N] [--site DIR] [--manual DIR]

Writes the report (default sitecheck-report.md). Exit 0 whatever the failures (it is a measurement).
"""
import argparse, html, os, re, subprocess, sys, tempfile, shutil
from concurrent.futures import ThreadPoolExecutor
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _run import SHORT, run as run_limited  # noqa: E402
CONEC_LIMIT = 120  # conec --check of a few lines: under a second alone; gate machines run several times slower

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PRE = re.compile(r'<pre(\s[^>]*)?>(.*?)</pre>', re.S)
TAG = re.compile(r'<[^>]+>')
KW = r'(fn|struct|enum|trait|impl|import|mod|let|mut|const|extern|union|alias|type|static|macro|return|if|match|while|for|loop|region|share|class|pub|use|own|with|ref|extend|#\w+)'
CODE_LINE = re.compile(r'^\s*' + KW + r'\b.*([;{(,}]|=>)\s*$|^\s*//|^\s*\S.*;\s*$')
# a file's `mod` line: mod x; / pub mod x; / mod @c("P_") x; / mod x use Y; / mod x is T; / mod x extends y;
MODLINE = re.compile(r'^[ \t]*(?:pub[ \t]+)?mod[ \t]+(?:@\w+\([^)\n]*\)[ \t]*)?(?!trait\b|struct\b|enum\b)(\w+)\b[^;{\n]*;', re.M)
FNMAIN = re.compile(r'\bfn\s+main\s*\(')


def extract(text):
    """[(line, cls_attr, code)] for each <pre> block; code is unescaped and tag-free."""
    out = []
    for m in PRE.finditer(text):
        code = html.unescape(TAG.sub('', m.group(2)))
        code = code.strip('\r\n').replace('\r\n', '\n')
        out.append((text.count('\n', 0, m.start()) + 1, m.group(1) or '', code))
    return out


def is_code(attr, code):
    if 'cmd' in attr:
        return False
    return any(CODE_LINE.search(l) for l in code.split('\n'))


def classify(attr, code):
    """'not-code', 'program' or 'fragment'."""
    if re.search(r'class="[^"]*\bfrag\b', attr):
        return 'marked'     # the page marks it a fragment (needs other blocks, a shown refusal, core's own text...)
    if not is_code(attr, code):
        return 'not-code'
    return 'program' if FNMAIN.search(code) else 'fragment'


# imports a page leaves out, by level: each level adds to the one before
_A = ['import stdio use *;', 'import collections use *;', 'import actors;', 'import sync use *;']
LEVELS = [[], ['import actors;'], _A,
          _A + ['import iocore use *;', 'import iobuf use *;', 'import aio;', 'import time;', 'import http use *;',
                'import arena use *;', 'import testing use *;']]
DECL = re.compile(r'(pub\s+|actor\s+|async\s+)*(fn|struct|enum|trait|impl|actor|union|alias|type|const|extern|region|extend|macro|class|import|use|mod|#)\b')


def split(code, let_top):
    """(declarations, statements): a chunk starts at each unindented line."""
    chunks = []
    for l in code.split('\n'):
        if l.strip() and not l[0].isspace() and not l.startswith(('}', ')', '//')):
            chunks.append([l])
        elif chunks:
            chunks[-1].append(l)
        else:
            chunks.append([l])
    top, body = [], []
    for c in chunks:
        if DECL.match(c[0]) or (let_top and re.match(r'(let|var)\b', c[0])):
            top.append('\n'.join(c))
        else:
            body.append('\n'.join(c))
    return top, body


def variants(code, kind):
    """[(label, source, module)] to try, in order. The first that checks decides the class."""
    m = MODLINE.search(code)
    mod = m.group(1) if m else 'sample'
    pre = [] if m else ['mod sample;']
    vs = []
    if kind == 'program':
        vs.append(('compiles', '\n'.join(pre + [code]), mod))
    else:
        vs.append(('fragment', '\n'.join(pre + [code]), mod))
        lines = code.split('\n')
        imports = [l for l in lines if re.match(r'\s*(import|use)\b', l)]
        rest = [l for l in lines if not re.match(r'\s*(import|use)\b', l) and not MODLINE.match(l)]
        vs.append(('wrapped', 'mod sample;\n' + '\n'.join(imports) + '\nfn main() {\n' + '\n'.join(rest) + '\n}\n', 'sample'))
    # the page's own context: the imports a page leaves out, and loose statements put in `fn main`
    for lv in range(len(LEVELS)):
        extra = [l for l in LEVELS[lv] if l not in code]
        if kind == 'program':
            if lv:
                vs.append(('context', '\n'.join(pre + extra + [code]), mod))
            continue
        vs.append(('context', '\n'.join(pre + extra + [code]), mod))
        for let_top in (False, True):
            top, body = split(code, let_top)
            top = [t for t in top if not MODLINE.match(t)]
            vs.append(('context', '\n'.join(['mod sample;'] + extra + top + ['fn main() {'] + body + ['}']), 'sample'))
    return vs


def run_check(conec, src, mod, env):
    d = tempfile.mkdtemp(prefix='sitecheck-')
    try:
        p = os.path.join(d, mod + '.cone')
        with open(p, 'w', encoding='utf8', newline='\n') as f:
            f.write(src)
        try:
            r = run_limited([conec, '--check', mod + '.cone'], CONEC_LIMIT, cwd=d, env=env, capture_output=True, text=True,
                            encoding='utf8', errors='replace', stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired:
            return 1, 'Error 0: conec --check did not finish in 120 s (a hang: compiler bug?)\n\n --> \n --- x:1:'
        return r.returncode, (r.stdout or '') + (r.stderr or '')
    finally:
        shutil.rmtree(d, ignore_errors=True)


def first_error(out, offset):
    m = re.search(r'(Error \d+:.*)\n.*\n.*--- \S+:(\d+):', out)
    if m:
        return '%s (line %d of the checked text, a `mod` line added)' % (m.group(1).strip(), max(1, int(m.group(2)) - offset))
    m = re.search(r'Error \d+:.*', out)
    return m.group(0).strip() if m else (out.strip().split('\n')[0] if out.strip() else 'no output')


def judge(conec, attr, code, context, env):
    """-> (class, detail)"""
    kind = classify(attr, code)
    if kind in ('not-code', 'marked'):
        return kind, ''
    firsts = None
    for label, src, mod in variants(code, kind):
        rc, out = run_check(conec, src, mod, env)
        if rc == 0 and 'Error' not in out:
            return label, ''
        e = first_error(out, 0)
        if firsts is None or 'Error 1007' in firsts:   # statements at module level: the wrapped try's error says more
            firsts = e
    if '...' in code or '…' in code:
        cause = 'elided'
    elif re.search(r'not (yet )?built|planned|proposed|not implemented', context, re.I):
        cause = 'not-built'
    elif kind == 'fragment' and 'Error 1019' in firsts:
        cause = 'context-fragment (names from the page text)'
    elif 'did not finish' in firsts:
        cause = 'compiler hang'
    else:
        cause = 'stale-or-bug'
    return 'fails', '%s | cause: %s' % (firsts, cause)


def page_blocks(path):
    with open(path, encoding='utf8', errors='replace') as f:
        text = f.read()
    res = []
    for line, attr, code in extract(text):
        pos = 0
        res.append((line, attr, code))
    return text, res


def context_of(text, line):
    ls = text.split('\n')
    return '\n'.join(ls[max(0, line - 8):line])


def find_conec(arg):
    for c in [arg, os.environ.get('CONEC'), os.path.join(ROOT, 'build', 'x64-release', 'conec.exe'),
              os.path.join(ROOT, 'build', 'x64-release', 'conec')]:
        if c and os.path.exists(c):
            return os.path.abspath(c)
    g = run_limited(['git', '-C', ROOT, 'rev-parse', '--git-common-dir'], SHORT, capture_output=True,
                    text=True).stdout.strip()
    if g:
        top = os.path.dirname(os.path.abspath(os.path.join(ROOT, g)))
        for n in ('conec.exe', 'conec'):
            c = os.path.join(top, 'build', 'x64-release', n)
            if os.path.exists(c):
                return c
    sys.exit('sitecheck: no conec found (use --conec or CONEC)')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--conec')
    ap.add_argument('--out', default='sitecheck-report.md')
    ap.add_argument('--jobs', type=int, default=4)
    ap.add_argument('--site', default=os.path.join(ROOT, 'conesite', 'public'))
    ap.add_argument('--manual', default=os.path.join(ROOT, 'doc', 'manual'))
    a = ap.parse_args()
    conec = find_conec(a.conec)
    env = dict(os.environ)
    env['CONE_PACKAGES'] = os.path.join(ROOT, 'packages')
    jobs = []
    for d, tag in ((a.site, 'site'), (a.manual, 'manual')):
        for fn in sorted(os.listdir(d)):
            if fn.endswith('.html'):
                text, bl = page_blocks(os.path.join(d, fn))
                for line, attr, code in bl:
                    jobs.append((tag + '/' + fn, line, attr, code, context_of(text, line)))
    with ThreadPoolExecutor(a.jobs) as ex:
        results = list(ex.map(lambda j: judge(conec, j[2], j[3], j[4], env), jobs))
    counts = {}
    for r in results:
        counts[r[0]] = counts.get(r[0], 0) + 1
    progs = sum(1 for j in jobs if classify(j[2], j[3]) == 'program')
    frags = sum(1 for j in jobs if classify(j[2], j[3]) == 'fragment')
    pages = {}
    for j, r in zip(jobs, results):
        pages.setdefault(j[0], {}).setdefault(r[0], 0)
        pages[j[0]][r[0]] += 1
    real = sum(1 for r in results if r[0] == 'fails' and r[1].endswith('cause: stale-or-bug'))
    L = ['# sitecheck report', '',
         'Blocks: %d. Programs: %d. Fragments: %d. Not code: %d. Marked fragments: %d. Failures: %d '
         '(stale or bug: %d; the rest are not-built, elided, hang or names from the page text: %d).' % (
             len(jobs), progs, frags, counts.get('not-code', 0), counts.get('marked', 0), counts.get('fails', 0),
             real, counts.get('fails', 0) - real), '',
         'Results: ' + ', '.join('%s %d' % kv for kv in sorted(counts.items())), '',
         '## Per page', '', '| page | blocks | compiles | fragment | wrapped | context | marked | fails | not-code |',
         '|---|---|---|---|---|---|---|---|---|']
    for p, c in pages.items():
        L.append('| %s | %d | %d | %d | %d | %d | %d | %d | %d |' % (
            p, sum(c.values()), c.get('compiles', 0), c.get('fragment', 0), c.get('wrapped', 0), c.get('context', 0),
            c.get('marked', 0), c.get('fails', 0), c.get('not-code', 0)))
    L += ['', '## Failures', '', '| page:line | first error and likely cause |', '|---|---|']
    for j, r in zip(jobs, results):
        if r[0] == 'fails':
            L.append('| %s:%d | %s |' % (j[0], j[1], r[1].replace('|', '\\|', 1).replace('\n', ' ')))
    with open(a.out, 'w', encoding='utf8') as f:
        f.write('\n'.join(L) + '\n')
    print('\n'.join(L[2:6]))


if __name__ == '__main__':
    main()
