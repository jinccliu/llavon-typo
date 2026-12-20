import struct, numpy as np, mmap
T={0:'B',1:'b',2:'H',3:'h',4:'I',5:'i',6:'f',7:'?',10:'Q',11:'q',12:'d'}
class GGUF:
    def __init__(s,p):
        s.f=open(p,'rb'); s.m=mmap.mmap(s.f.fileno(),0,access=mmap.ACCESS_READ); s.o=0
        assert s.m[:4]==b'GGUF'; s.o=4; ver=s.r('I'); nt=s.r('Q'); nk=s.r('Q'); s.kv={}
        for _ in range(nk):
            k=s.s(); s.kv[k]=s.v(s.r('I'))
        s.t={}
        for _ in range(nt):
            n=s.s(); nd=s.r('I'); dims=[s.r('Q') for _ in range(nd)]; ty=s.r('I'); off=s.r('Q'); s.t[n]=(dims,ty,off)
        al=s.kv.get('general.alignment',32); s.base=(s.o+al-1)//al*al
    def r(s,c):
        z=struct.calcsize('<'+c); v=struct.unpack_from('<'+c,s.m,s.o)[0]; s.o+=z; return v
    def s(s):
        n=s.r('Q'); b=s.m[s.o:s.o+n]; s.o+=n; return b.decode('utf-8','replace')
    def v(s,t):
        if t==8: return s.s()
        if t==9:
            e=s.r('I'); n=s.r('Q'); return [s.v(e) for _ in range(n)]
        return s.r(T[t])
    def tensor(s,n):
        d,ty,off=s.t[n]; cnt=int(np.prod(d)); o=s.base+off; shape=d[::-1]
        if ty==0: a=np.frombuffer(s.m,'<f4',cnt,o).copy()
        elif ty==1: a=np.frombuffer(s.m,'<f2',cnt,o).astype('f4')
        elif ty==8:
            b=np.frombuffer(s.m,np.uint8,cnt//32*34,o).reshape(-1,34); sc=b[:,:2].copy().view('<f2').astype('f4'); a=(b[:,2:].view(np.int8)*sc)
        elif ty==12: # Q4_K: 12B 6-bit scales/mins, d, dmin, 128B
            b=np.frombuffer(s.m,np.uint8,cnt//256*144,o).reshape(-1,144)
            D=b[:,0:2].copy().view('<f2').astype('f4'); M=b[:,2:4].copy().view('<f2').astype('f4')
            u=b[:,4:16].copy().view('<u4'); n=len(b)
            k1,k2,k3=0x3f3f3f3f,0x0f0f0f0f,0x03030303
            u0,u1,u2=u[:,0],u[:,1],u[:,2]
            m1=((u2&k2)|(((u1>>6)&k3)<<4)); 
            sc=np.stack([u0&k1,(u1&k2)|(((u0>>6)&k3)<<4)],1); 
            # layout per ggml: utmp[0]=u0&k1; utmp[1]=(u2&k2)|((u1>>6)&k3)<<4 ... see below
            b8=b[:,4:16]
            sc=np.concatenate([b8[:,0:4]&0x3f,(b8[:,8:12]&0x0f)|((b8[:,0:4]>>2)&0x30)],1).astype('f4')
            mn=np.concatenate([b8[:,4:8]&0x3f,(b8[:,8:12]>>4)|((b8[:,4:8]>>2)&0x30)],1).astype('f4')
            q=b[:,16:].reshape(n,4,32); q=np.concatenate([q&0xf,q>>4],2).reshape(n,8,32).astype('f4')
            a=q*(D*sc)[:,:,None]-(M*mn)[:,:,None]
        elif ty==14: # Q6_K
            b=np.frombuffer(s.m,np.uint8,cnt//256*210,o).reshape(-1,210); n=len(b)
            lo=b[:,:128].reshape(n,2,64); hi=b[:,128:192].reshape(n,2,32); sc=b[:,192:208].copy().view(np.int8).astype('f4'); D=b[:,208:210].copy().view('<f2').astype('f4')
            l0,l1=lo[:,:,:32],lo[:,:,32:]
            q=np.concatenate([(l0&0xf)|((hi&3)<<4),(l1&0xf)|(((hi>>2)&3)<<4),(l0>>4)|(((hi>>4)&3)<<4),(l1>>4)|(((hi>>6)&3)<<4)],2).reshape(n,16,16).astype('f4')-32
            a=q*(D*sc)[:,:,None]
        else: raise ValueError((n,ty))
        return a.reshape(shape)
