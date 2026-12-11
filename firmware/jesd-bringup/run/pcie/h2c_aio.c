// h2c_aio <payload_bytes> <depth> <seconds>: one Tx1 burst of zero sc16 packets, <depth> writes in flight (Linux AIO)
#include <fcntl.h>
#include <linux/aio_abi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec*1e-9;}
int main(int c,char**v){uint32_t pl=strtoul(v[1],0,0);int D=atoi(v[2]);double secs=atof(v[3]);size_t L=pl+32;
 int fd=open("/dev/xdma0_h2c_0",O_WRONLY);if(fd<0){perror("open");return 1;}
 aio_context_t ctx=0;if(syscall(SYS_io_setup,D,&ctx)){perror("io_setup");return 1;}
 struct iocb*cb=calloc(D,sizeof*cb);uint8_t**buf=malloc(D*sizeof*buf);
 long seq=0,done=0;double tot=0,t0=now();int last=0,inflight=0;
 for(int i=0;i<D;i++){buf[i]=aligned_alloc(4096,(L+4095)&~4095UL);memset(buf[i],0,L);}
 #define PREP(i) do{uint32_t*w=(uint32_t*)buf[i];last=now()-t0>=secs;w[0]=0xC7050001u;w[1]=1u|(1u<<4)|(seq==0?1u<<16:0)|(last?1u<<17:0);w[2]=(uint32_t)seq;w[3]=pl; \
   memset(&cb[i],0,sizeof cb[i]);cb[i].aio_fildes=fd;cb[i].aio_lio_opcode=IOCB_CMD_PWRITE;cb[i].aio_buf=(uint64_t)buf[i];cb[i].aio_nbytes=L;cb[i].aio_data=i;seq++;}while(0)
 // submit initial window one at a time so write order == seq order
 for(int i=0;i<D&&!last;i++){PREP(i);struct iocb*p=&cb[i];if(syscall(SYS_io_submit,ctx,1,&p)!=1){perror("submit");return 1;}inflight++;}
 struct io_event ev[64];
 while(inflight){int n=syscall(SYS_io_getevents,ctx,1,64,ev,NULL);if(n<0){perror("getevents");break;}
  for(int k=0;k<n;k++){inflight--;done++;if((long)ev[k].res!=(long)L){fprintf(stderr,"res=%lld\n",(long long)ev[k].res);last=1;}tot+=L;
   if(!last){int i=ev[k].data;PREP(i);struct iocb*p=&cb[i];if(syscall(SYS_io_submit,ctx,1,&p)!=1){perror("submit");last=1;}else inflight++;}}}
 double dt=now()-t0;printf("H2C AIO depth %d: %ld packets x %u B: %.1f MB/s over %.2f s\n",D,done,pl,tot/dt/1e6,dt);fflush(stdout);return 0;}
