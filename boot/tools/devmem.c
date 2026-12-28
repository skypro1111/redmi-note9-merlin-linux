#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
/* devmem ADDR [COUNT] | devmem ADDR w VALUE  -- 32-bit MMIO peek/poke through /dev/mem */
int main(int c, char **v){ if(c<2) return 1; unsigned long a=strtoul(v[1],0,0); int w=(c==4&&v[2][0]==119); unsigned long n=(c==3)?strtoul(v[2],0,0):1;
 int fd=open("/dev/mem",w?O_RDWR|O_SYNC:O_RDONLY|O_SYNC); if(fd<0){perror("/dev/mem");return 2;}
 unsigned long pg=a&~0xfffUL, len=((a+n*4+0xfff)&~0xfffUL)-pg; volatile uint32_t *m=mmap(0,len,w?PROT_READ|PROT_WRITE:PROT_READ,MAP_SHARED,fd,pg); if(m==MAP_FAILED){perror("mmap");return 3;}
 if(w){ m[(a-pg)/4]=strtoul(v[3],0,0); printf("%08lx <- %08lx, now %08x\n",a,strtoul(v[3],0,0),m[(a-pg)/4]); return 0;}
 for(unsigned long i=0;i<n;i++) printf("%08lx: %08x\n",a+i*4,m[(a-pg)/4+i]); return 0; }
