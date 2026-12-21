#!/usr/bin/env python3
"""Write every Cone code block of doc/manual/*.html (sitecheck's extract and classify, not 'not-code') to
test/out/blocks/, with index.json listing them (the files of an earlier run that are not in it are stale and ignored).
Run: python test/extract.py [outdir]"""
import glob, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from sitecheck import extract, classify  # the one extractor of the manual's code blocks


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, 'out', 'blocks')
    os.makedirs(out, exist_ok=True)
    counts, pages, index = {}, 0, []
    for f in sorted(glob.glob(os.path.join(ROOT, 'doc', 'manual', '*.html'))):
        pages += 1
        with open(f, encoding='utf-8') as h:
            blocks = extract(h.read())
        for line, attr, code in blocks:
            kind = classify(attr, code)
            counts[kind] = counts.get(kind, 0) + 1
            if kind == 'not-code':
                continue
            name = '%s-%d.cone' % (os.path.splitext(os.path.basename(f))[0], line)
            with open(os.path.join(out, name), 'w', encoding='utf-8', newline='\n') as w:
                w.write(code + '\n')
            index.append({'file': name, 'kind': kind})
    with open(os.path.join(out, 'index.json'), 'w') as w:
        json.dump({'pages': pages, 'counts': counts, 'files': index}, w)
    print('pages %d, classify counts %s, written %d' % (pages, counts, len(index)))


main()
