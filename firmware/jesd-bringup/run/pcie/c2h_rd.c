// c2h_rd <readbytes> <seconds>: read /dev/xdma0_c2h_0 as a byte stream, parse KC705 packets
// (32-byte header, magic 0xC7050001, length word 3), report MB/s, packets, seq gaps, DISCONT.
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec*1e-9;}
int main(int c,char**v){size_t bs=strtoul(v[1],0,0);double secs=atof(v[2]);
 int fd=open("/dev/xdma0_c2h_0",O_RDONLY);if(fd<0){perror("open");return 1;}
 size_t cap=bs*2+(1<<20);uint8_t*b=aligned_alloc(4096,cap);size_t have=0;
 long reads=0,pk=0,seqerr=0,disc=0,resync=0,shortr=0;double tot=0;uint32_t last=0;int hs=0;double t0=now();
 while(now()-t0<secs){ssize_t r=read(fd,b+have,bs);if(r<=0){perror("read");break;}
  reads++;tot+=r;have+=r;if((size_t)r<bs)shortr++;size_t p=0;
  while(have-p>=32){uint32_t*w=(uint32_t*)(b+p);
   if(w[0]!=0xC7050001u||w[3]>(1u<<24)){p+=4;resync++;continue;}
   if(have-p<32+w[3])break;
   if(w[1]&(1u<<19))disc++;if(hs&&w[2]!=last+1)seqerr++;last=w[2];hs=1;pk++;p+=32+w[3];}
  memmove(b,b+p,have-p);have-=p;}
 double dt=now()-t0;printf("reads %ld (short %ld), %.1f MB/s, packets %ld, seq gaps %ld, DISCONT %ld, resync words %ld\n",reads,shortr,tot/dt/1e6,pk,seqerr,disc,resync);return 0;}
