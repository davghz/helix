// Mutation fuzzer for hxFilterMatch: mutate valid plist seeds, parse+evaluate under ASAN.
#include "HXFilter.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#define MAXBUF (1<<18)
#define MAXSEED 40
static unsigned char seed[MAXSEED][MAXBUF]; static size_t slen[MAXSEED]; static int ns;
static uint64_t rs=0xC0FFEE; static uint64_t rnd(void){rs^=rs<<13;rs^=rs>>7;rs^=rs<<17;return rs;}
int main(int argc,char**argv){
  long iters=250000; int ai=1;
  if(ai<argc&&argv[ai][0]=='-'){iters=atol(argv[ai]+1);ai++;}
  for(;ai<argc&&ns<MAXSEED;ai++){int fd=open(argv[ai],O_RDONLY);if(fd<0)continue;ssize_t n=read(fd,seed[ns],MAXBUF);close(fd);if(n>0){slen[ns]=(size_t)n;ns++;}}
  if(!ns){fprintf(stderr,"no seeds\n");return 2;}
  char tmpl[]="/tmp/hxff.XXXXXX"; int tfd=mkstemp(tmpl); if(tfd<0)return 2;
  static unsigned char buf[MAXBUF+256]; long inv=0,miss=0,match=0,err=0;
  const char*imgs[]={"SpringBoard","YouTube","Preferences","lsd"};
  const char*bids[]={"com.apple.springboard","com.google.ios.youtube",NULL,"com.apple.lsd"};
  for(long it=0; it<iters; it++){
    int s=(int)(rnd()%ns); size_t len=slen[s]; memcpy(buf,seed[s],len);
    int nm=1+(int)(rnd()%6);
    for(int m=0;m<nm;m++){int op=(int)(rnd()%6);switch(op){
      case 0: if(len)buf[rnd()%len]^=(1u<<(rnd()%8));break;
      case 1: if(len)buf[rnd()%len]=(unsigned char)rnd();break;
      case 2: if(len)buf[rnd()%len]=(rnd()&1)?0:0xFF;break;
      case 3: if(len>=4){size_t o=rnd()%(len-3);uint32_t v=(uint32_t)rnd();memcpy(buf+o,&v,4);}break;
      case 4: len=rnd()%(len+1);break;
      case 5: {size_t a=rnd()%256;if(len+a<=MAXBUF){for(size_t i=0;i<a;i++)buf[len+i]=(unsigned char)rnd();len+=a;}}break;
    }}
    ftruncate(tfd,0); lseek(tfd,0,SEEK_SET); size_t off=0; while(off<len){ssize_t w=write(tfd,buf+off,len-off);if(w<=0)break;off+=(size_t)w;}
    int k=(int)(rnd()%4); const char*reason=NULL; struct stat id;
    int r=hxFilterMatch(tmpl,imgs[k],bids[k],&reason,&id);
    if(r==1)match++;else if(r==0)miss++;else if(r==-1)inv++;else err++;
    if(it&&it%50000==0)fprintf(stderr,"  %ld: match=%ld miss=%ld invalid=%ld err=%ld\n",it,match,miss,inv,err);
  }
  close(tfd);unlink(tmpl);
  printf("DONE %ld iters: match=%ld miss=%ld invalid=%ld err=%ld (no ASAN abort = clean)\n",iters,match,miss,inv,err);
  return 0;
}
