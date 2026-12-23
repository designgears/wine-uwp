# vramlive.py LOG : wined3d memory blocks still allocated at the end of a WINEDEBUG=+timestamp,trace+d3dperf log, by device,
# memory type and age (15 s buckets), the sizes behind the largest group, and the D3D11On12 resources left over time
import re,sys,collections
live={};last=None;t0=None;chunks=[]
o12=[]
for l in open(sys.argv[1],errors='replace'):
    m=re.match(r'(\d+\.\d+):',l)
    if m: t=float(m[1]); t0=t0 or t
    if 'memory type' in l and 'from' in l:
        m=re.search(r'^\S+?:([0-9a-f]{4}):.*device (\S+) memory type (\d+).*?, ([0-9a-f]+|\S+) bytes',l)
        if m: last=(m[2],m[3],m[4])
    elif ' block ' in l and 'allocated' in l:
        m=re.search(r'device (\S+) block (\S+) allocated, order (\d+), from (\S+)\.',l)
        if m: live[m[2]]=(t-t0,m[1],last[1] if last else '?',int(m[3]),m[4])
    elif ' block ' in l and 'freed' in l:
        m=re.search(r'block (\S+) freed',l); live.pop(m[1],None) if m else None
    elif 'wrapped resources left' in l:
        o12.append((round(t-t0,1),int(re.search(r'(-?\d+) wrapped',l)[1])))
end=t-t0
print('span %.0f s, %d live'%(end,len(live)))
g=collections.defaultdict(lambda: collections.Counter())
for b,(ts,d,mt,o,f) in live.items(): g[(d,mt)][int(ts//15)*15]+= 64/2**o
for k,c in sorted(g.items(),key=lambda x:-sum(x[1].values()))[:8]: print(k,'%.1f MB'%sum(c.values()),{a:round(v,1) for a,v in sorted(c.items())})
print('on12 left minima per 10 s:',[(a,min(n for x,n in o12 if x//10==a//10)) for a in sorted({int(x//10)*10 for x,_ in o12})])
top=max(g,key=lambda k: sum(v for a,v in g[k].items() if 30<=a<=60))
c=collections.Counter(); 
for b,(ts,d,mt,o,f) in live.items():
    if (d,mt)==top and 30<=ts<=62: c[(o,f)]+=1
if g: print(top); [print('  order %d (%.3f MB) x%d = %.1f MB from %s'%(o,64/2**o,n,n*64/2**o,f)) for (o,f),n in sorted(c.items(),key=lambda x:-x[1]*64/2**x[0][0])[:8]]
big=sorted(ts for b,(ts,d,mt,o,f) in live.items() if (d,mt)==top and o<=5)
print('large ones at',[round(x,1) for x in big])
