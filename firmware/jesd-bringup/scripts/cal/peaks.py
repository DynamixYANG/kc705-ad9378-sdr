import sys, numpy as np
for fn in sys.argv[1:]:
    r=np.fromfile(fn,dtype="<i2").astype(float); x=(r[0::2]+1j*r[1::2])/32768
    N=len(x); w=np.blackman(N); s=20*np.log10(np.abs(np.fft.fft(x*w))/w.sum()+1e-15); f=np.fft.fftfreq(N,1/491.52e6)
    out=[]
    for i in np.argsort(s)[::-1]:
        if all(abs(f[i]-g)>200e3 for g,_ in out): out.append((f[i],s[i]))
        if len(out)>=8: break
    print(fn, " ".join("%.2f:%.1f"%(a/1e6,b) for a,b in out))
