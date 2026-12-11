import mmap,os,struct,sys,time,re,termios
U="/dev/serial/by-id/usb-Silicon_Labs_CP2103_USB_to_UART_Bridge_Controller_0001-if00-port0"
LOG="/home/yang/work/jesd/firmware/jesd-bringup/run/uart.log"
fd=os.open("/dev/xdma0_user",os.O_RDWR|os.O_SYNC);m=mmap.mmap(fd,0x20000)
X=0x10000
def W(o,v): struct.pack_into("<I",m,X+o,v)
def R(o): return struct.unpack_from("<I",m,X+o)[0]
u=os.open(U,os.O_WRONLY|os.O_NOCTTY)
def cmd(s,wait=0.25):
    p=os.path.getsize(LOG); os.write(u,(s+"\r").encode()); time.sleep(wait)
    with open(LOG,"rb") as f: f.seek(p); return f.read().decode(errors="replace")
def spi_r(a):
    t=cmd("r %x"%a); mm=re.search(r"0x%04x = 0x([0-9a-f]+)"%a,t); return int(mm.group(1),16) if mm else -1
GT={7:1,15:2,31:4}; TA={7:1,15:2,31:3}
def setup(order):
    W(0x180,GT[order])            # TXPRBSSEL, prbs counter reset released
    cmd("w 162e %x"%(TA[order]<<2)) # deframer PRBS checker at lane data
def point(diff,post,pre,dwell=0.5):
    W(0xC0,diff);W(0xC4,post);W(0xC8,pre)
    time.sleep(0.05)
    cmd("w 162f 0"); cmd("w 1631 0")   # clear
    time.sleep(dwell)
    cmd("w 1631 0")                     # latch counts
    return [spi_r(0x1631+i) for i in range(4)]
def off():
    W(0x180,0x100); W(0xC0,8);W(0xC4,0);W(0xC8,0); cmd("w 162e 0")
if __name__=="__main__":
    a=sys.argv[1]
    if a=="off": off(); print("prbs off, defaults restored"); sys.exit()
    order=int(sys.argv[2]) if len(sys.argv)>2 else 7
    setup(order)
    if a=="point": print(point(*[int(x) for x in sys.argv[3:6]]))
    elif a=="sweep":
        print("order",order,"pre 0; cells: errors lane0..3 (255 = saturated)")
        for post in (0,4,8,12,16,20):
            for diff in (0,2,4,6,8,10,12,14,15):
                print("post %2d diff %2d"%(post,diff), point(diff,post,0), flush=True)
    off()
