s = open('loop.py', encoding='utf8').read()
a = s.index('def blame(txt):')
b = s.index('for pkg in only:')
new = open('blame2.txt', encoding='utf8').read()
s = s[:a] + new + s[b:]
s = s.replace("for p in ORDER:\n        fn = S", "for p in ORDER:\n        if p in ('ioerror', 'bufpool', 'iocore', 'aio'): continue\n        fn = S")
s = s.replace("'lp-%s-%s-%d.log'", "'lq-%s-%s-%d.log'").replace("'reverted-%s.txt'", "'reverted2-%s.txt'")
with open('loop2.py', 'w', encoding='utf8') as f:
    f.write(s)
