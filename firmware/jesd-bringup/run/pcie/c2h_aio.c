// c2h_aio <readbytes> <depth> <seconds>: keep <depth> AIO reads queued on /dev/xdma0_c2h_0,
// consume them in submission order as one byte stream, parse KC705 packets, report MB/s and gaps.
#define _GNU_SOURCE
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
static long io_setup_(unsigned n,aio_context_t*c){return syscall(SYS_io_setup,n,c);}
static long io_submit_(aio_context_t c,long n,struct iocb**p){return syscall(SYS_io_submit,c,n,p);}
static long io_getevents_(aio_context_t c,long mn,long mx,struct io_event*e,struct timespec*t){return syscall(SYS_io_getevents,c,mn,mx,e,t);}
int main(int argc,char**v){size_t bs=strtoul(v[1],0,0);int D=atoi(v[2]);double secs=atof(v[3]);
 int fd=open("/dev/xdma0_c2h_0",O_RDONLY);if(fd<0){perror("open");return 1;}
 aio_context_t ctx=0;if(io_setup_(D,&ctx)){perror("io_setup");return 1;}
 uint8_t**buf=calloc(D,sizeof*buf);struct iocb*cb=calloc(D,sizeof*cb);long*res=calloc(D,sizeof*res);int*done=calloc(D,sizeof*done);
 for(int i=0;i<D;i++){buf[i]=aligned_alloc(4096,bs);}
 size_t scap=bs*4+(1<<20);uint8_t*s=malloc(scap);size_t have=0;
 long pk=0,gap=0,disc=0,resync=0,nread=0;double tot=0;uint32_t last=0;int hs=0;
 for(int i=0;i<D;i++){memset(&cb[i],0,sizeof cb[i]);cb[i].aio_fildes=fd;cb[i].aio_lio_opcode=IOCB_CMD_PREAD;cb[i].aio_buf=(uint64_t)buf[i];cb[i].aio_nbytes=bs;cb[i].aio_data=i;struct iocb*p=&cb[i];if(io_submit_(ctx,1,&p)!=1){perror("submit");return 1;}}
 int next=0;double t0=now();struct io_event ev[64];
 while(now()-t0<secs){long n=io_getevents_(ctx,1,64,ev,NULL);if(n<0){perror("getevents");break;}
  for(long k=0;k<n;k++){int i=ev[k].data;res[i]=ev[k].res;done[i]=1;}
  while(done[next]){long r=res[next];done[next]=0;
   if(r<0){fprintf(stderr,"read err %ld\n",r);return 1;}
   nread++;tot+=r;if(have+r>scap){scap=(have+r)*2;s=realloc(s,scap);}memcpy(s+have,buf[next],r);have+=r;
   size_t p=0;while(have-p>=32){uint32_t*w=(uint32_t*)(s+p);
    if(w[0]!=0xC7050001u||w[3]>(1u<<24)){p+=4;resync++;continue;}
    if(have-p<32+w[3])break;if(w[1]&(1u<<19))disc++;if(hs&&w[2]!=last+1)gap++;last=w[2];hs=1;pk++;p+=32+w[3];}
   memmove(s,s+p,have-p);have-=p;
   struct iocb*pp=&cb[next];if(io_submit_(ctx,1,&pp)!=1){perror("resubmit");return 1;}
   next=(next+1)%D;}}
 double dt=now()-t0;printf("depth %d x %zu B: reads %ld, %.1f MB/s, packets %ld, seq gaps %ld, DISCONT %ld, resync words %ld\n",D,bs,nread,tot/dt/1e6,pk,gap,disc,resync);
 fflush(stdout);_exit(0);}
