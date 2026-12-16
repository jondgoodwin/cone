# loop.py : check network packages bottom-up; blame each error on a converted function and put it back; repeat to fixpoint.
# State: orig-<pkg>.json (file -> {line: original text}) from conv.py; reverted.txt logs each revert with reason.
import re, sys, json, subprocess, glob, os
W = 'C:/src/cone-wt-4714/packages/'
S = 'C:/src/zz-lane4714/'
ORDER = 'ioerror bufpool iocore aio netmsg http http1 http2 http3 quic tls httpconn httpclient sse actorhttp stageio h3driver httpdecode chatapi'.split()
tag = sys.argv[1]
only = sys.argv[2:] or ORDER
FN = re.compile(r'\bfn\s+(?:@c(?:\([^)]*\))?\s+)?(\w+)')

def lines(f):
    with open(f, encoding='utf8', newline='') as fh:
        return fh.read().split('\n')

def load():
    rec = {}
    for p in ORDER:
        fn = S + 'orig-%s.json' % p
        if os.path.exists(fn):
            for f, d in json.load(open(fn)).items():
                Lc = lines(f)
                rec[f] = {int(k): v for k, v in d.items() if Lc[int(k) - 1] != v}
    return rec
rec = load()   # file -> {line1: orig}

def lines(f):
    with open(f, encoding='utf8', newline='') as fh:
        return fh.read().split('\n')
def save(f, L):
    with open(f, 'w', encoding='utf8', newline='') as fh:
        fh.write('\n'.join(L))
def fn_of(L, i):
    k = i
    while k >= 0:
        if not L[k].lstrip().startswith('//'):
            m = FN.search(L[k])
            if m:
                return m.group(1), k
        k -= 1
    return None, None

# group converted lines by function
groups = {}   # (file, fnline0) -> set of line1
names = {}    # name -> set of (file, fnline0)
for f, d in rec.items():
    L = lines(f)
    for ln in d:
        nm, k = fn_of(L, ln - 1)
        if nm is None:
            nm, k = '?', -1
        groups.setdefault((f, k), set()).add(ln)
        names.setdefault(nm, set()).add((f, k))
log = open(S + 'reverted-%s.txt' % tag, 'a', encoding='utf8')

def revert(key, why):
    if key not in groups:
        return False
    f, k = key
    L = lines(f)
    for ln in groups[key]:
        L[ln - 1] = rec[f][ln]
        del rec[f][ln]
    save(f, L)
    nm = FN.search(L[k]).group(1) if k >= 0 else '?'
    log.write('%s:%d %s %d lines | %s\n' % (f.replace(W, ''), k + 1, nm, len(groups[key]), why))
    log.flush()
    del groups[key]
    return True

def check(pkg, rnd):
    out = S + 'lp-%s-%s-%d.log' % (tag, pkg, rnd)
    subprocess.run(['pwsh', '-NoProfile', '-File', 'C:/src/factory/tools/loaded-run.ps1', '-LrBuild', '-LrLane', '4714',
                    'bash', S + 'chk.sh', pkg, 'x'], capture_output=True)
    with open(S + 'chk-%s-x.log' % pkg, encoding='utf8', errors='replace') as fh:
        txt = fh.read()
    with open(out, 'w', encoding='utf8') as fh:
        fh.write(txt)
    return txt, out

def blame(txt):
    done = 0
    unblamed = []
    items = []
    L = txt.split('\n')
    for i, ln in enumerate(L):
        m = re.match(r'Error (\d+): (.*)', ln)
        if not m:
            continue
        code, msg = m.group(1), m.group(2)
        src = L[i + 1] if i + 1 < len(L) else ''
        lm = re.search(r'--- (C:/\S+?\.cone):(\d+):\d+', L[i + 2] if i + 2 < len(L) else '')
        items.append((code, msg, src, lm.group(1) if lm else None, int(lm.group(2)) if lm else 0))
    for code, msg, src, f, ln in items:
        if code == '1401':
            mm = re.search(r"takes `self: &uni`, but \w+'s `(\w+)` takes", msg) or re.search(r"`(\w+)` takes `self: &mut`", msg)
            if mm:
                for key in list(names.get(mm.group(1), ())):
                    if key in groups:
                        done += revert(key, '1401 trait/impl mismatch on ' + mm.group(1))
            continue
        if f is None:
            continue
        f = f.replace('\\', '/')
        if f not in rec:
            # file with no converted lines: look for converted callees named on the line
            pass
        Lf = lines(f)
        i = ln - 1
        nm, k = fn_of(Lf, i)
        if (f, k) in groups and code != '1013':
            done += revert((f, k), 'error %s at %s:%d' % (code, f.replace(W, ''), ln))
            continue
        # callee blame (1013 argument mismatch etc.): converted functions named on the error line
        hit = False
        txtline = Lf[i]
        for cn in set(re.findall(r'(\w+)', txtline)):
            for key in list(names.get(cn, ())):
                if key in groups and key[1] >= 0 and key[0] != f or (key in groups and key[0] == f and key != (f, k)):
                    if key in groups:
                        done += revert(key, 'callee %s refused at %s:%d (error %s)' % (cn, f.replace(W, ''), ln, code))
                        hit = True
        if not hit and (f, k) in groups:
            done += revert((f, k), 'error %s at %s:%d' % (code, f.replace(W, ''), ln))
        elif not hit:
            unblamed.append((code, f.replace(W, ''), ln))
    return done, unblamed

for pkg in only:
    for rnd in range(1, 40):
        txt, out = check(pkg, rnd)
        n = len(re.findall(r'^Error \d+', txt, re.M))
        if n == 0:
            print(pkg, 'clean after', rnd, 'rounds, left groups', len(groups), flush=True)
            break
        done, unb = blame(txt)
        print(pkg, 'round', rnd, 'errors', n, 'reverted', done, 'left', len(groups), 'unblamed', len(unb), unb[:3], flush=True)
        if not done:
            print('stuck', pkg, out, flush=True)
            break
