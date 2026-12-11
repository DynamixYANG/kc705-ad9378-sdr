#!/bin/bash
# run_c2h.sh <src> <decim_log2> <pkt_bytes> <seconds>
cd "$(dirname "$0")"
python3 - "$@" <<'PY'
import mmap,os,struct,sys
src,dec,pkt=int(sys.argv[1]),int(sys.argv[2]),int(sys.argv[3])
fd=os.open("/dev/xdma0_user",os.O_RDWR|os.O_SYNC);m=mmap.mmap(fd,0x20000)
w=lambda a,v:struct.pack_into("<I",m,a,v)
w(0x4004,0);w(0x1004,1);w(0x4030,src);w(0x4034,dec);w(0x4018,pkt);w(0x4024,0);w(0x4028,0);w(0x4004,2);struct.unpack_from("<I",m,0x4014)
PY
./c2h_aio ${5:-1048576} ${6:-16} $4 &
sleep 0.2
python3 -c "
import mmap,os,struct;fd=os.open('/dev/xdma0_user',os.O_RDWR|os.O_SYNC);m=mmap.mmap(fd,0x20000);struct.pack_into('<I',m,0x4004,1)"
wait
python3 -c "
import mmap,os,struct;fd=os.open('/dev/xdma0_user',os.O_RDWR|os.O_SYNC);m=mmap.mmap(fd,0x20000);struct.pack_into('<I',m,0x4004,0);print('OVERFLOWS',struct.unpack_from('<I',m,0x4014)[0],'PKT_BYTES',struct.unpack_from('<I',m,0x4018)[0])"
