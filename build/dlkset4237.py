import os,sys,hashlib,collections
root=sys.argv[1]; app=0; byfile={}; names=collections.Counter(); h={}
for d,ds,fs in os.walk(root):
    ds[:]=[x for x in ds if x not in('.git',)]
    for f in fs:
        if f.lower().endswith('.dll'):
            p=os.path.join(d,f); s=os.stat(p); app+=s.st_size; names[f]+=1
            byfile[(s.st_dev,s.st_ino)]=s.st_size
            h.setdefault(hashlib.sha256(open(p,'rb').read()).hexdigest(),s.st_size)
print("root",root); print("dll files",sum(names.values()),"distinct names",len(names))
print("apparent bytes",app,"(%.2f GB)"%(app/1e9)); print("physical bytes (unique file id)",sum(byfile.values()))
print("distinct contents (sha256)",len(h),"bytes",sum(h.values()),"(%.1f MB)"%(sum(h.values())/1e6))
for n,c in names.most_common(40): print(" ",n,c)
