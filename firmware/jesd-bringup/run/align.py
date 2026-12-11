import sys, numpy as np
for fn in sys.argv[1:]:
    r=np.fromfile(fn,dtype="<i2"); iq=r[0::2]+1j*r[1::2]
    p=np.abs(iq[:512])**2; idx=np.arange(512)
    m=p>p.max()*0.05
    c=(p[m]*idx[m]).sum()/p[m].sum()
    k=int(np.argmax(p))
    print(f"{fn}: peak idx {k} ({iq[k].real:.0f},{iq[k].imag:.0f}), power centroid {c:.2f}, nonzero span {idx[m][0]}..{idx[m][-1]}")
