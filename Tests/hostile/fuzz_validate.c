// Mutation fuzzer for hxValidate: mutate valid/near-valid seeds, validate under ASAN/UBSan.
#include "HXValidate.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>

#define MAXBUF (1<<20)
#define MAXSEED 32
static unsigned char seed[MAXSEED][MAXBUF];
static size_t seedlen[MAXSEED];
static int nseed;

static uint64_t rngs=0x1234567;
static uint64_t rnd(void){ rngs^=rngs<<13; rngs^=rngs>>7; rngs^=rngs<<17; return rngs; }

int main(int argc, char **argv){
    long iters = 300000;
    int ai=1;
    if (ai<argc && argv[ai][0]=='-'){ iters=atol(argv[ai]+1); ai++; }
    for(; ai<argc && nseed<MAXSEED; ai++){
        int fd=open(argv[ai],O_RDONLY); if(fd<0)continue;
        ssize_t n=read(fd,seed[nseed],MAXBUF); close(fd);
        if(n>0){ seedlen[nseed]=(size_t)n; nseed++; }
    }
    if(!nseed){ fprintf(stderr,"no seeds\n"); return 2; }

    char tmpl[]="/tmp/hxfuzz.XXXXXX";
    int tfd=mkstemp(tmpl); if(tfd<0){perror("mkstemp");return 2;}

    static unsigned char buf[MAXBUF+4096];
    long accepts=0, rejects=0, errs=0;
    for(long it=0; it<iters; it++){
        int s = (int)(rnd()%nseed);
        size_t len = seedlen[s];
        memcpy(buf, seed[s], len);
        int nmut = 1 + (int)(rnd()%8);
        for(int m=0;m<nmut;m++){
            int op = (int)(rnd()%7);
            switch(op){
                case 0: if(len){ buf[rnd()%len]^=(1u<<(rnd()%8)); } break;          // bit flip
                case 1: if(len){ buf[rnd()%len]=(unsigned char)rnd(); } break;       // random byte
                case 2: if(len){ buf[rnd()%len]=(rnd()&1)?0:0xFF; } break;           // edge byte
                case 3: if(len>=4){ size_t o=rnd()%(len-3); uint32_t v=(uint32_t)rnd();
                         if(rnd()&1) v = (rnd()&1)?0:0xFFFFFFFF; memcpy(buf+o,&v,4);} break; // u32 smash
                case 4: { size_t nl=rnd()% (len+1); len=nl; } break;                 // truncate
                case 5: { size_t add=rnd()%4096; if(len+add<=MAXBUF){ for(size_t i=0;i<add;i++) buf[len+i]=(unsigned char)rnd(); len+=add; } } break; // grow
                case 6: if(len>=8){ size_t o=rnd()%(len-7); uint64_t v=(uint64_t)rnd()<<32|(uint32_t)rnd(); memcpy(buf+o,&v,8);} break; // u64 smash
            }
        }
        // write buf to temp file
        if(ftruncate(tfd,0)!=0){}
        lseek(tfd,0,SEEK_SET);
        size_t off=0; while(off<len){ ssize_t w=write(tfd,buf+off,len-off); if(w<=0)break; off+=(size_t)w; }
        // no fsync: same-process open+read below is page-cache coherent
        HXMachO info; const char *reason=NULL;
        int r = hxValidate(tmpl, &info, &reason);
        if(r==1) accepts++; else if(r==0) rejects++; else errs++;
        if(it && it%50000==0) fprintf(stderr,"  %ld iters: accept=%ld reject=%ld err=%ld\n", it, accepts, rejects, errs);
    }
    close(tfd); unlink(tmpl);
    printf("DONE %ld iters: accept=%ld reject=%ld err=%ld (no ASAN/UBSan abort = clean)\n", iters, accepts, rejects, errs);
    return 0;
}
