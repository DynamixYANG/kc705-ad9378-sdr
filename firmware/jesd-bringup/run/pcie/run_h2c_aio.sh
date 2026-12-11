#!/bin/bash
# run_h2c.sh <interp_log2> <payload_bytes> <seconds>: Tx1 only, zero samples
cd "$(dirname "$0")"
reg() { python3 - "$@" <<'PY'
import mmap,os,struct,sys
fd=os.open("/dev/xdma0_user",os.O_RDWR|os.O_SYNC);m=mmap.mmap(fd,0x20000)
a=sys.argv[1:]
for i in range(0,len(a),2):
    ad=int(a[i],0)
    if a[i+1]=="r": print(hex(ad),struct.unpack_from("<I",m,ad)[0])
    else: struct.pack_into("<I",m,ad,int(a[i+1],0))
PY
}
reg 0x3004 0 0x1004 1 0x3008 1 0x300C 0 0x3030 $1 0x3004 2 0x3014 r 0x3018 r 0x3020 r >/dev/null
reg 0x3004 1
./h2c_aio $2 ${4:-16} $3
sleep 0.2
reg 0x3010 r 0x3014 r 0x3018 r 0x301C r 0x3020 r 0x3024 r 0x3028 r 0x302C r
reg 0x3004 0
