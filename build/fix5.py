import re, sys
# fix5.py <file> : `(&mut *x)` receivers of a raw pointer -> uniOf(x); adds the helper before the first top-level fn
p = sys.argv[1]
with open(p, encoding='utf8', newline='') as f:
    t = f.read()
t, n = re.subn(r'\(&mut \*([\w.]+)\)', r'uniOf(\1)', t)
print(n)
with open(p, 'w', encoding='utf8', newline='') as f:
    f.write(t)
