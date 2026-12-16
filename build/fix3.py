import glob, re, sys
# fix3.py <pkg>... : `let r = &uni *p;` / `let r = p as &mut T;` / `let r = rp as *T as &mut T;` / `f(p as &mut T)` -> uniOf(p)
n = 0
for pkg in sys.argv[1:]:
    for p in glob.glob('C:/src/cone-wt-4714/packages/%s/**/*.cone' % pkg, recursive=True):
        if '/build/' in p.replace('\\', '/'):
            continue
        with open(p, encoding='utf8', newline='') as f:
            t = f.read()
        t2, k = re.subn(r'let (\w+) = &uni \*(\w+);', r'let \1 = uniOf(\2);', t)
        t2, k2 = re.subn(r'let (\w+) = (\w+(?: as \*\w+)?) as &mut (\w+);', r'let \1 = uniOf(\2);', t2)
        t2, k3 = re.subn(r'\((\w+) as &mut (\w+)\)', r'(uniOf(\1))', t2)
        if k + k2 + k3:
            n += k + k2 + k3
            with open(p, 'w', encoding='utf8', newline='') as f:
                f.write(t2)
print('sites', n)
