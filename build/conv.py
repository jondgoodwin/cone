# usage: conv.py <pkg>... : whole-package &mut->&uni (params, receivers, args, bindings); saves original lines to orig-<pkg>.json
# revert.py restores lines named by check errors.
import glob, re, sys, json
W = 'C:/src/cone-wt-4714/packages/'
for pkg in sys.argv[1:]:
    rec = {}
    n = 0
    for path in glob.glob(W + pkg + '/**/*.cone', recursive=True):
        p = path.replace('\\', '/')
        if '/build/' in p:
            continue
        with open(path, encoding='utf8', newline='') as f:
            old = f.read()
        out = []
        ch = {}
        for i, line in enumerate(old.split('\n')):
            new = line
            if not line.lstrip().startswith('//'):
                if re.search(r'\bfn\b', line):
                    new = re.sub(r'(?<![\w&])(\w+): &mut(?=[ ,)])(?! Array)', r'\1: &uni', new)
                new = re.sub(r'(?<=[(,] )&mut (?=[a-z_])|(?<=\()&mut (?=[a-z_])', '&uni ', new)
                new = re.sub(r'\.borrowMutAt\(', '.borrowUniAt(', new)
                new = re.sub(r'\.borrowMut\(', '.borrowUni(', new)
                new = re.sub(r'(?<== )&mut (?=[a-z_*])|(?<=match )&mut (?=[a-z_*])|(?<=in )&mut (?=[a-z_*])', '&uni ', new)
            if new != line:
                ch[i + 1] = line
                n += 1
            out.append(new)
        if ch:
            with open(path, 'w', encoding='utf8', newline='') as f:
                f.write('\n'.join(out))
            rec[p] = ch
    with open('C:/src/zz-lane4714/orig-%s.json' % pkg, 'w') as f:
        json.dump(rec, f)
    print(pkg, 'changed', n)
