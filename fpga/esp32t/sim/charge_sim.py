# Runs the real polling_master.v + i2c_master.sv (translated to Python) against a fake bus.
import re,sys
TOK=re.compile(r"\s*(\d*'[bdh][0-9a-fA-F_]+|\d+|[A-Za-z_]\w*|<=|==|!=|&&|\|\||[-+*?:;,(){}\[\]<>=!~&|^@#.])")
def toks(s):
    s=re.sub(r'//.*','',s); s=re.sub(r'/\*.*?\*/','',s,flags=re.S); out=[];i=0;s=s.rstrip()
    while i<len(s):
        m=TOK.match(s,i); assert m,s[i:i+40]; out.append(m.group(1)); i=m.end()
    return out
def num(t):
    if "'" in t:
        w,v=t.split("'"); return int(v[1:].replace('_',''),{'b':2,'d':10,'h':16}[v[0]])
    return int(t)
class P:
    def __init__(s,t,names): s.t=t;s.i=0;s.n=names
    def pk(s): return s.t[s.i] if s.i<len(s.t) else None
    def nx(s): s.i+=1; return s.t[s.i-1]
    def ex(s,x): t=s.nx(); assert t==x,(t,x,s.t[s.i-8:s.i+4])
    def expr(s):
        c=s.bin(0)
        if s.pk()=='?': s.nx();a=s.expr();s.ex(':');b=s.expr();return f'({a} if {c} else {b})'
        return c
    L=[['||'],['&&'],['|'],['^'],['&'],['==','!='],['<','>','<='],['+','-']]
    def bin(s,l):
        if l==len(s.L): return s.un()
        a=s.bin(l+1)
        while s.pk() in s.L[l]:
            o=s.nx();b=s.bin(l+1)
            a=f"int(bool({a}) {'or' if o=='||' else 'and'} bool({b}))" if o in('||','&&') else (f'int({a}{o}{b})' if o in('==','!=','<','>','<=') else f'({a}{o}{b})')
        return a
    def un(s):
        t=s.nx()
        if t=='!': return f'int(not {s.un()})'
        if t=='~': a=s.un(); return f'inv1({a})'
        if t=='(' : e=s.expr();s.ex(')');return f'({e})'
        if t=='{':
            e=s.expr();s.ex(',');z=s.nx();s.ex('}');w,v=z.split("'");return f'(({e})<<{w}|{num(z)})'
        if t[0].isdigit() or t[0]=="'": return str(num(t))
        r=s.n(t)
        if s.pk()=='[':
            s.nx();a=s.expr()
            if s.pk()==':': s.nx();b=s.expr();s.ex(']');return f'(({r}>>({b}))&((1<<(({a})-({b})+1))-1))'
            s.ex(']');return f'(({r}>>({a}))&1)'
        return r
    def st(s,ind,o):
        p='    '*ind
        if s.pk()=='begin':
            s.nx();o.append(p+'pass')
            while s.pk()!='end': s.st(ind,o)
            s.nx();return
        if s.pk()=='if':
            s.nx();s.ex('(');c=s.expr();s.ex(')');o.append(p+f'if {c}:');s.st(ind+1,o)
            if s.pk()=='else': s.nx();o.append(p+'else:');s.st(ind+1,o)
            return
        if s.pk()=='case':
            s.nx();s.ex('(');c=s.expr();s.ex(')');v=f'c{s.i}';o.append(p+f'{v}={c}');k='if'
            while s.pk()!='endcase':
                l=s.expr();s.ex(':');o.append(p+f'{k} {v}=={l}:');s.st(ind+1,o);k='elif'
            s.nx();return
        d=s.nx();bit=None
        if s.pk()=='[': s.nx();bit=s.expr();s.ex(']')
        op=s.nx();e=s.expr();s.ex(';');tgt='N' if op=='<=' else 'V'
        if bit: o.append(p+f"{tgt}['{d}']=({tgt}['{d}']&~(1<<({bit})))|((({e})&1)<<({bit}))")
        else: o.append(p+f"{tgt}['{d}']=({e})&W['{d}']")
def inv1(x): assert x in(0,1); return x^1
def load(path,over,start,end='endmodule'):
    src=open(path,encoding='utf-8').read(); src=re.sub(r'//.*','',src)
    C={'DATA_WIDTH':8,'REGISTER_WIDTH':8,'ADDRESS_WIDTH':7,'I2C_DATA_WIDTH':8}
    for n,v in re.findall(r'localparam\s+(\w+)\s*=\s*([^;]+);',src): C[n]=num(v.strip())
    W={}
    for w,ns in re.findall(r'(?:input|output|inout)?\s*(?:reg|logic|wire|input\s+wire|output\s+reg)\s*(\[[^\]]+\])?\s*([\w ,]+?)\s*(?=[;,=\n)])',src):
        k=1
        if w: a,b=w[1:-1].split(':');k=eval(a,{},C)-int(b)+1
        for n in ns.split(','):
            n=n.strip()
            if n: W[n.split()[-1]]=max(W.get(n.split()[-1],1),1) if not w else (1<<k)-1
    body=src[src.index(start):]; return src,C,W
def comp(code,C,V):
    p=P(toks(code),lambda n:str(C[n]) if n in C else f"V['{n}']");o=[]
    while p.pk() is not None: p.st(1,o)
    return 'def f(V,N,W):\n    pass\n'+'\n'.join(o)
def mk(code,C):
    g={'inv1':inv1};exec(comp(code,C,0),g);return g['f']
B=sys.argv[1]
ms,mc,mw=load(B+'/i2c_master.sv',{},'always_comb')
comb=ms[ms.index('always_comb')+11:ms.index('always_ff')]
seq=ms[ms.index('always_ff @(posedge clock)')+26:ms.rindex('endmodule')]
ps,pc,pw=load(B+'/polling_master.v',{},'always@')
pseq=ps[ps.index('always@(posedge clk)')+20:ps.rindex('endmodule')]
wire=re.search(r'wire temp_ok = ([^;]+);',ps)
temp=eval('lambda V:'+P(toks(wire.group(1)),lambda n:f"V['{n}']").expr()) if wire else None
fc,fs,fp=mk(comb,mc),mk(seq,mc),mk(pseq,pc)
from collections import defaultdict
class Dev:
    'an I2C target set: address -> registers (or None = no answer)'
    def __init__(s,regs): s.r=regs;s.w=[];s.reads=[];s.st='idle';s.drive=1;s.c=s.d=1
    def step(s,c,d):
        if s.c and c and s.d and not d: s.st='addr';s.sh=0;s.n=0;s.ph=0;s.drive=1       # start
        elif s.c and c and not s.d and d and s.drive: s.st='idle'
        elif s.st!='idle':
            if c and not s.c:
                if s.ph==0 and s.st in('addr','reg','data'): s.sh=(s.sh<<1|d)&255;s.n+=1
                elif s.ph==0 and s.st=='read': s.n+=1
                elif s.st=='read' and s.ph==1: s.st='wait'
            if s.c and not c:
                if s.st=='wait': s.drive=1
                elif s.ph==1:
                    s.ph=0;s.n=0;s.drive=1
                    if s.st=='addr':
                        s.a=s.sh>>1
                        if s.sh&1: s.st='read';s.v=s.r[s.a].get(s.p,0);s.reads.append((s.a,s.p));s.drive=s.v>>7&1
                        else: s.st='reg'
                    elif s.st=='reg': s.p=s.sh;s.st='data'
                    elif s.st=='data': s.r[s.a][s.p]=s.sh;s.w.append((s.a,s.p,s.sh))
                    s.sh=0
                elif s.n==8:
                    s.ph=1;s.drive=1
                    if s.st=='addr' and s.r.get(s.sh>>1) is None: s.st='idle'
                    elif s.st!='read': s.drive=0
                elif s.st=='read' : s.drive=s.v>>(7-s.n)&1
        s.c,s.d=c,d
def run(newer,temps,stuck=False):
    regs={0x18:{117:0x40,51:2},0x6B:{8:0x24,9:0x10,0:0x33,2:0x60,5:0x9A},0x48:{0:temps[0]} if temps[0] is not None else None}
    D=Dev(regs);M=defaultdict(int);Q=defaultdict(int);out=[]
    Q.update(newer_board=newer,enable=1,clk=0,rst=1);cyc=0;i=0
    for cyc in range(4000000):
        M.update(enable=Q['i2c_enable'],read_write=Q['i2c_read_write'],mosi_data=Q['i2c_mosi_data'],register_address=Q['i2c_register_address'],device_address=Q['i2c_device_address'],divider=3,reset_n=int(cyc>3))
        scl=M['serial_clock'] if M['state']!=mc['S_IDLE'] and M['process_counter'] not in(1,2) else 1
        md=M['serial_data'] if M['state'] not in(mc['S_IDLE'],mc['S_CHECK_ACK'],mc['S_READ_REG'],mc['S_READ_REG_MSB']) else 1
        D.step(scl,md&D.drive)
        M['external_serial_clock'],M['external_serial_data']=scl,0 if stuck else md&D.drive
        fc(M,M,mw)
        Q.update(i2c_busy=M['busy'],i2c_miso_data=M['miso_data'],i2c_no_answer=M['no_answer'],rst=int(cyc<=3))
        if temp: Q['temp_ok']=temp(Q)
        nq=defaultdict(int,Q);nm=defaultdict(int,M);fp(Q,nq,pw);fs(M,nm,mw)
        was=Q['state'];Q,M=nq,nm
        if was!=pc['S_IDLE'] and Q['state']==pc['S_IDLE'] and cyc>10:
            out.append(dict(ch=regs[0x6B][2],w=list(D.w),r=list(D.reads),vol=Q['volume'],gpio=Q['gpio'],st=Q['pmic_sys_status'],ok=Q['charge_ok'],nx=Q['i2c_mosi_data']));D.w.clear();D.reads.clear();i+=1
            if i==len(temps): return out
            regs[0x48]=None if temps[i] is None else {0:temps[i]}
    raise SystemExit('no end')
if __name__=='__main__':
    T=[25,25,15,15,16,16,43,43,44,44,25,None,None,25,25,0xF6,0xF6,60,60,100,0,0x90,0xFF,0xFF,30,30]
    r=run(1,T); print('newer:',[(t if t is None or t<128 else t-256,hex(x['ch'])) for t,x in zip(T,r)])
    for i in range(1,len(T)):
        t=T[i-1]; want=0x20 if t is not None and 16<=t<=43 else 0x45
        assert r[i]['ch']==want,(i,t,hex(r[i]['ch']))
    assert r[0]['ch']==0x45
    pm=lambda x:[(hex(a),hex(p),hex(v)) for a,p,v in x['w'] if a!=0x18]
    print('charger writes, newer:',pm(r[1])); assert all(x['vol']==0x40 and x['gpio']==2 and x['st']==0x24 for x in r)
    o=run(0,[25,None,60,25]); print('charger writes, older:',pm(o[1])); assert all(x['ch']==0x20 and (0x48,0) not in x['r'] and x['vol']==0x40 for x in o)
    assert not any(a not in(0x18,0x6B) or (a==0x6B and p not in(2,5)) for x in r+o for a,p,v in x['w'])
    if len(sys.argv)<3: sys.exit(print('PASS basic'))
    allt=list(range(256)); a=run(1,allt+[25]); ok=[(t if t<128 else t-256) for t in allt if a[t+1]['ch']==0x20]; print('normal speed at',ok[0],'to',ok[-1],'C'); assert ok==list(range(16,44))
    s=run(1,[25]*4,stuck=True); assert all(x['ok']==0 for x in s); g=run(1,[25]*3); assert g[-1]['ok']==1; print('data line stuck low: stays slow')
    print('ALL PASS')
