# unw.py <pkg>... : `let x = pool.borrowUni[At](a).unwrap();` -> match form (Option[&uni T].unwrap is refused, Error 1064).
# Lines are already recorded in orig-<pkg>.json (the borrowMut swap), so a revert still restores the original.
import re, sys, glob
W = 'C:/src/cone-wt-4714/packages/'
for pkg in sys.argv[1:]:
    n = 0
    for path in glob.glob(W + pkg + '/**/*.cone', recursive=True):
        if '/build/' in path.replace('\\', '/'):
            continue
        with open(path, encoding='utf8', newline='') as f:
            t = f.read()
        t2, k = re.subn(r'let (\w+) = ([\w.]+)\.(borrowUni(?:At)?)\(([^()]*(?:\([^()]*\))?[^()]*)\)\.unwrap\(\);',
                        r'let \1 = match \2.\3(\4) {case let Some(v) {v} case is None {panic("unwrap of None")}};', t)
        if k:
            with open(path, 'w', encoding='utf8', newline='') as f:
                f.write(t2)
        n += k
    print(pkg, n)
