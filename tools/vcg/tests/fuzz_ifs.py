"""Random pixel shaders full of nested ifs, each run on gxptool's evaluator and
compared with its Cg source.

    python fuzz_ifs.py path/to/vcg [COUNT [FIRST_SEED]]

About 50 shaders a second. Those that are not the same stay in fuzz/ in the
current directory. "Don't fit" errors are normal for a few; a wrong result
("vcg's shader gives") or a refused program is a bug in vcg, but for a few
where the last bit decides: frac() of a smoothstep, acos or asin that is 1 in
one and just below 1 in the other. Those agree with 0.97 * in front of it.

Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
"""
import random,subprocess,sys,os,re
from concurrent.futures import ThreadPoolExecutor as T
V,N,S0=sys.argv[1],int(sys.argv[2]) if len(sys.argv)>2 else 500,int(sys.argv[3]) if len(sys.argv)>3 else 1; D=os.path.abspath("fuzz"); os.makedirs(D,exist_ok=True)
def shader(seed):
    R=random.Random(seed); vs=["a","b","c"]; ss=["s","t","u"]
    def sc(d=0):
        k=R.random()
        if d>2 or k<.3: return R.choice(ss+["p.x","p.y","q.z","q.w","uA.x","uB.y","uK","%.3f"%R.uniform(-2,2)])
        if k<.7: return "(%s %s %s)"%(sc(d+1),R.choice("+-*"),sc(d+1))
        if k<.8: return "%s(%s, %s)"%(R.choice(["min","max","step"]),sc(d+1),sc(d+1))
        if k<.9: return "%s(%s)"%(R.choice(["abs","frac","saturate","floor"]),sc(d+1))
        if k<.94: return "dot(%s, %s)"%(ve(d+1),ve(d+1))
        w=R.choice(["length(%s) * %.2f"%(ve(d+1),R.uniform(.1,3)),"sqrt(abs(%s) + 0.1)"%sc(d+1),"(abs(%s) + 0.1)"%sc(d+1)])
        if k<.96: return "smoothstep({0} - {1}, {0} + {1}, {2})".format(sc(d+2),w,sc(d+1))
        if k<.98: return "(%s / (%s + 0.0))"%(sc(d+1),w) if R.random()<.3 else "(%s / (%s))"%(sc(d+1),w)
        return R.choice(["acos","asin"])+"(%s)"%sc(d+1) if R.random()<.5 else "dot(%s, float4(0.0, %.1f, 0.0, 0.0))"%(ve(d+1),R.choice([1,2,-1]))
    def ve(d=0):
        k=R.random()
        if d>2 or k<.35: return R.choice(vs+["p","q","uA","uB","tx"])
        if k<.75: return "(%s %s %s)"%(ve(d+1),R.choice("+-*"),ve(d+1))
        if k<.85: return "lerp(%s, %s, %s)"%(ve(d+1),ve(d+1),sc(d+1))
        return "%s(%s)"%(R.choice(["abs","frac","saturate"]),ve(d+1)) if k<.95 else "%s.%s"%(R.choice(vs),R.choice(["wzyx","xxyy","yzwx"]))
    def co(d=0):
        k=R.random()
        if k<.4: return "uK %s %.2f"%(R.choice("<>"),R.uniform(-1,1))
        if k<.8 or d>1: return "%s %s %s"%(sc(2),R.choice(["<",">","<=",">="]),sc(2))
        return "(%s) %s (%s)"%(co(d+1),R.choice(["&&","||"]),co(d+1))
    def st(d,ind):
        o=[]
        for _ in range(R.randint(1,4)):
            k=R.random(); t="\t"*ind
            if k<.4 and d<4:
                o.append(t+"if (%s) {"%co()); o+=st(d+1,ind+1)
                if R.random()<.5: o.append(t+"} else {"); o+=st(d+1,ind+1)
                o.append(t+"}")
            elif k<.7: o.append(t+"%s = frac(%s);"%(R.choice(vs),ve()))
            elif k<.8: o.append(t+"%s.%s = frac(%s);"%(R.choice(vs),R.choice("xyzw"),sc()))
            elif k<.84 and d: o.append(t+"%s = tex2D(uT, frac(%s.xy));"%(R.choice(vs),R.choice(vs)))
            else: o.append(t+"%s = frac(%s);"%(R.choice(ss),sc()))
        return o
    b="\n".join(st(0,1)+st(0,1)+st(0,1))
    return "uniform sampler2D uT;\nuniform float4 uA;\nuniform float4 uB;\nuniform float uK;\nfloat4 main(float4 p : TEXCOORD0, float4 q : TEXCOORD1) : COLOR\n{\n\tfloat4 tx = tex2D(uT, p.xy);\n\tfloat4 a = p, b = q, c = tx;\n\tfloat s = 0.3, t = p.w, u = q.x;\n"+b+"\n\treturn frac(a) + frac(b) * 0.5 + c * s + t * u;\n}\n"
def one(i):
    f=os.path.join(D,f"f{i}.cg"); open(f,"w").write(shader(i))
    try: r=subprocess.run([V,f,"--eval","--seeds","150"],capture_output=True,text=True,timeout=30)
    except subprocess.TimeoutExpired: return i,"TIMEOUT",0
    s=(r.stdout+r.stderr).strip(); g=subprocess.run([V,f,"-o",f+".gxs"],capture_output=True,text=True); j=open(f+".gxs").read().count(" br ") if g.returncode==0 else 0
    if s.startswith("SAME"): os.remove(f)
    if os.path.exists(f+".gxs"): os.remove(f+".gxs")
    return i,s[:230],j
c=j=0; bad=[]
with T(6) as ex:
    for i,s,k in ex.map(one,range(S0,S0+N)):
        c+=s.startswith("SAME"); j+=k>0
        if not s.startswith("SAME"): bad.append((i,s))
print(c,"of",N,"same;",j,"have jumps")
kinds={}
for i,s in bad: kinds.setdefault(re.sub(r"[\d.]+","#",re.sub(r"^.*?: ","",s))[:110],[]).append(i)
for k,v in sorted(kinds.items(),key=lambda x:-len(x[1]))[:10]: print(len(v),k,v[:4])
sys.exit(any("gives" in s or "refuses" in s or s=="TIMEOUT" for i,s in bad))
