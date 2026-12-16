# errs.py <log> [pkgdir-filter] : one line per distinct error: code, file:line, msg, source line
import re, sys
lines = open(sys.argv[1], encoding='utf8', errors='replace').read().split('\n')
seen = set()
cnt = {}
i = 0
while i < len(lines):
    m = re.match(r'Error (\d+): (.*)', lines[i])
    if m:
        code, msg = m.group(1), m.group(2)
        src = lines[i + 1].replace('-->', '').strip() if i + 1 < len(lines) else ''
        loc = lines[i + 2] if i + 2 < len(lines) else ''
        lm = re.search(r'--- (\S+):(\d+):(\d+)', loc)
        where = ''
        if lm:
            where = lm.group(1).split('/packages/')[-1] + ':' + lm.group(2)
        key = (code, where)
        cnt[code] = cnt.get(code, 0) + 1
        if key not in seen:
            seen.add(key)
            print(code, where, '|', msg[:90], '|', src[:110])
    i += 1
print(cnt)
