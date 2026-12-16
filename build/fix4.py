import re, sys
# fix4.py <file> : aio raw-deref core places -> uniOf(&mut (*p).core as *OpCore)
p = sys.argv[1]
with open(p, encoding='utf8', newline='') as f:
    t = f.read()
t, a = re.subn(r'let core = &mut \(\*(\w+)\)\.core;', r'let core = uniOf(&mut (*\1).core as *OpCore);', t)
t, b = re.subn(r'fillCall\(&mut \(\*(\w+)\)\.core,', r'fillCall(uniOf(&mut (*\1).core as *OpCore),', t)
t, c = re.subn(r'\n(\s*)\(\*(\w+)\)\.core\.setPeer\(', r'\n\1uniOf(&mut (*\2).core as *OpCore).setPeer(', t)
print(a, b, c)
with open(p, 'w', encoding='utf8', newline='') as f:
    f.write(t)
