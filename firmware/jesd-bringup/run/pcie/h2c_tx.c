// h2c_tx <payload_bytes> <seconds>: stream zero-amplitude Tx1 sc16 packets to /dev/xdma0_h2c_0 as one burst
// (SOB on the first, EOB on the last), report MB/s. Caller sets TX regs and keeps Tx attenuation high.
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec*1e-9;}
int main(int c,char**v){uint32_t pl=strtoul(v[1],0,0);double secs=atof(v[2]);
 int fd=open("/dev/xdma0_h2c_0",O_WRONLY);if(fd<0){perror("open");return 1;}
 uint8_t*b=aligned_alloc(4096,((pl+32+4095)/4096)*4096);memset(b,0,pl+32);uint32_t*w=(uint32_t*)b;
 long n=0;double tot=0,t0=now();int last=0;
 while(!last){last=now()-t0>=secs;
  w[0]=0xC7050001u;w[1]=1u|(1u<<4)|(n==0?1u<<16:0)|(last?1u<<17:0);w[2]=(uint32_t)n;w[3]=pl;
  ssize_t r=write(fd,b,pl+32);if(r!=(ssize_t)(pl+32)){perror("write");fprintf(stderr,"r=%zd\n",r);break;}
  n++;tot+=r;}
 double dt=now()-t0;printf("H2C %ld packets x %u B: %.1f MB/s over %.2f s\n",n,pl,tot/dt/1e6,dt);fflush(stdout);return 0;}
