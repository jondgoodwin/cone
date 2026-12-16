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
        if p in ('ioerror', 'bufpool', 'iocore', 'aio'): continue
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
log = open(S + 'reverted2-%s.txt' % tag, 'a', encoding='utf8')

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
    out = S + 'lq-%s-%s-%d.log' % (tag, pkg, rnd)
    subprocess.run(['pwsh', '-NoProfile', '-File', 'C:/src/factory/tools/loaded-run.ps1', '-LrBuild', '-LrLane', '4714',
                    'bash', S + 'chk.sh', pkg, 'x'], capture_output=True)
    with open(S + 'chk-%s-x.log' % pkg, encoding='utf8', errors='replace') as fh:
        txt = fh.read()
    with open(out, 'w', encoding='utf8') as fh:
        fh.write(txt)
    return txt, out

def pkgof(f):
    return f.replace(W, '').split('/')[0]

def callees(src, col):
    """names of calls the error column may refer to: the call enclosing it, and a method called on the token at col"""
    out = []
    i = col - 1
    depth = 0
    k = i - 1
    while k >= 0:
        c = src[k]
        if c == ')':
            depth += 1
        elif c == '(':
            if depth == 0:
                m = re.search(r'(\w+)\s*$', src[:k])
                if m:
                    out.append(m.group(1))
                break
            depth -= 1
        k -= 1
    m = re.match(r'[\w.\[\]]*?\.(\w+)\(', src[i:])
    if m:
        out.append(m.group(1))
    m = re.match(r'(\w+)\(', src[i:])
    if m:
        out.append(m.group(1))
    return out

def pick(name, f):
    keys = [k for k in names.get(name, ()) if k in groups]
    same = [k for k in keys if k[0] == f]
    if same:
        return same
    pk = [k for k in keys if pkgof(k[0]) == pkgof(f)]
    return pk or keys

def blame(txt):
    done = 0
    unblamed = []
    L = txt.split('\n')
    for i, ln in enumerate(L):
        m = re.match(r'Error (\d+): (.*)', ln)
        if not m:
            continue
        code, msg = m.group(1), m.group(2)
        lm = re.search(r'--- (C:/\S+?\.cone):(\d+):(\d+)', L[i + 2] if i + 2 < len(L) else '')
        if code == '1401':
            mm = re.search(r"takes `self: &uni`, but \w+'s `(\w+)` takes", msg) or re.search(r"`(\w+)` takes `self: &mut`", msg)
            if mm:
                for key in list(names.get(mm.group(1), ())):
                    if key in groups:
                        done += revert(key, '1401 trait/impl mismatch on ' + mm.group(1))
            continue
        if not lm:
            continue
        f = lm.group(1).replace('\\', '/')
        ln_ = int(lm.group(2))
        col = int(lm.group(3))
        Lf = lines(f)
        text = Lf[ln_ - 1]
        nm, k = fn_of(Lf, ln_ - 1)
        if code == '1056':
            mm = re.search(r'declared by `(\w+)`', msg)
            if mm:
                ks = pick(mm.group(1), f)
                for key in ks:
                    done += revert(key, 'callee %s refused at %s:%d (1056)' % (mm.group(1), f.replace(W, ''), ln_))
                if ks:
                    continue
        if code == '1034' and text[col - 1:col + 4] != '&uni ':
            hit = False
            for cn in callees(text, col):
                for key in pick(cn, f):
                    done += revert(key, 'callee %s refused at %s:%d (1034 receiver)' % (cn, f.replace(W, ''), ln_))
                    hit = True
                if hit:
                    break
            if hit:
                continue
        if code == '1034' and text[col - 1:col + 4] == '&uni ' and f in rec and ln_ in rec[f]:
            # an argument or binding that cannot be lent uniquely: keep this one place as it was
            Lf[ln_ - 1] = text.replace('&uni ', '&mut ')
            save(f, Lf)
            log.write('%s:%d line &uni -> &mut (1034)\n' % (f.replace(W, ''), ln_))
            log.flush()
            done += 1
            continue
        if code == '1013':
            hit = False
            for cn in callees(text, col):
                for key in pick(cn, f):
                    done += revert(key, 'callee %s refused at %s:%d (1013)' % (cn, f.replace(W, ''), ln_))
                    hit = True
                if hit:
                    break
            if hit:
                continue
        if (f, k) in groups:
            done += revert((f, k), 'error %s at %s:%d' % (code, f.replace(W, ''), ln_))
        else:
            unblamed.append((code, f.replace(W, ''), ln_))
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
