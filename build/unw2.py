# unw2.py <pkg>... : remaining `X.borrowUni[At](a).unwrap()` expressions -> parenthesised match expression.
import re, sys, glob
W = 'C:/src/cone-wt-4714/packages/'
for pkg in sys.argv[1:]:
    n = 0
    for path in glob.glob(W + pkg + '/**/*.cone', recursive=True):
        if '/build/' in path.replace('\\', '/'):
            continue
        with open(path, encoding='utf8', newline='') as f:
            t = f.read()
        t2, k = re.subn(r'([\w.]+)\.(borrowUni(?:At)?)\(((?:[^()]|\([^()]*(?:\([^()]*\))?[^()]*\))*)\)\.unwrap\(\)',
                        r'(match \1.\2(\3) {case let Some(v) {v} case is None {panic("unwrap of None")}})', t)
        if k:
            with open(path, 'w', encoding='utf8', newline='') as f:
                f.write(t2)
        n += k
    print(pkg, n)
