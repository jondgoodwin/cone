import glob, re, sys
n = 0
for pkg in sys.argv[1:]:
    for p in glob.glob('C:/src/cone-wt-4714/packages/%s/**/*.cone' % pkg, recursive=True):
        if '/build/' in p.replace('\\', '/'):
            continue
        with open(p, encoding='utf8', newline='') as f:
            t = f.read()
        t2 = re.sub(r'&uni (?=[\w.*()\[\]]+ as \*)', '&mut ', t)
        t2 = re.sub(r'(Some|Ok|Err)\[&mut (\w+)\]\(&uni ', r'\1[&mut \2](&mut ', t2)
        if t2 != t:
            with open(p, 'w', encoding='utf8', newline='') as f:
                f.write(t2)
            n += 1
print('files', n)
