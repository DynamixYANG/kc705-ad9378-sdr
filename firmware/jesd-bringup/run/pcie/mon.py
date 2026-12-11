import mmap,os,struct,time,sys
fd=os.open("/dev/xdma0_user",os.O_RDWR|os.O_SYNC);m=mmap.mmap(fd,0x20000)
r=lambda a:struct.unpack_from("<I",m,a)[0]
time.sleep(1.0);lv=[];u0=r(0x3014);t=time.time()
while time.time()-t<float(sys.argv[1]): lv.append(r(0x3024))
lv.sort();print("FIFO_LEVEL samples",len(lv),"min",lv[0],"p1",lv[len(lv)//100],"median",lv[len(lv)//2],"max",lv[-1],"underflow delta in window",r(0x3014)-u0)
