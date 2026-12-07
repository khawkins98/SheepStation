#ifndef NS_TIMED_RAM_DUMP_H
#define NS_TIMED_RAM_DUMP_H
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>
#include <math.h>
/* Serialized CPU-owner diagnostic, not a coherent guest-memory snapshot. No
 * exit handler reads this state or guest RAM. A failed/unsupported attempt is
 * terminal: retrying could overwrite the only partial-file evidence. */
struct NsTimedRamDump {
    bool configured=false, pending=false;
    unsigned seen=0;
    double threshold=0;
    const char *path=NULL;
    void arm(const char *seconds,const char *destination) {
        if(configured)return;
        configured=true;
        if(!seconds)return;
        char *end=NULL;errno=0;threshold=strtod(seconds,&end);
        if(errno || end==seconds || *end || !isfinite(threshold) || threshold<=0) {
            fprintf(stderr,"[TIMED-RAM] REFUSED reason=invalid-positive-seconds value=%s\n",seconds);return;
        }
        path=destination ? destination : "/tmp/ns_memdump.bin";
        pending=true;
        fprintf(stderr,"[TIMED-RAM] ARMED threshold=%.9g path=%s lanes=legacy-jit,legacy-interpreter canonical=UNSUPPORTED cadence=4096-block-check-and-5s-period no-shutdown-guarantee=1\n",threshold,path);
    }
    void check(unsigned lane,double elapsed,const void *ram,uint32_t size) {
        if(!pending)return;
        const char *name=lane==0 ? "legacy-jit" : lane==1 ? "legacy-interpreter" : "canonical";
        if(lane>=2) {
            pending=false;
            fprintf(stderr,"[TIMED-RAM] UNMEASURED lane=%s reason=unsupported-lane threshold=%.9g no-file-attempt=1\n",name,threshold);return;
        }
        if(!(seen&(1u<<lane))) {
            seen|=1u<<lane;
            fprintf(stderr,"[TIMED-RAM] CHECK lane=%s threshold=%.9g elapsed=%.9g\n",name,threshold,elapsed);
        }
        if(!isfinite(elapsed) || elapsed<0) {
            pending=false;fprintf(stderr,"[TIMED-RAM] UNMEASURED lane=%s reason=invalid-clock\n",name);return;
        }
        if(elapsed<threshold)return;
        pending=false;
        const uint32_t requested=size<0x1000000u ? size : 0x1000000u;
        fprintf(stderr,"[TIMED-RAM] DUE lane=%s elapsed=%.9g threshold=%.9g requested=%u path=%s\n",name,elapsed,threshold,requested,path);
        if(!ram || !requested) {
            fprintf(stderr,"[TIMED-RAM] REFUSED lane=%s reason=unavailable-ram requested=%u no-file-attempt=1\n",name,requested);return;
        }
        errno=0;FILE *file=fopen(path,"wb");const int open_errno=errno;
        if(!file) {
            fprintf(stderr,"[TIMED-RAM] FAILED lane=%s stage=open errno=%d written=0 requested=%u path=%s\n",name,open_errno,requested,path);return;
        }
        errno=0;const size_t written=fwrite(ram,1,requested,file);const int write_errno=errno;
        const int stream_error=ferror(file);
        errno=0;const int closed=fclose(file);const int close_errno=errno;
        if(written!=requested || stream_error || closed) {
            fprintf(stderr,"[TIMED-RAM] FAILED lane=%s stage=write-or-close written=%zu requested=%u stream_error=%d write_errno=%d close_rc=%d close_errno=%d path=%s partial-file-may-exist=1\n",name,written,requested,stream_error,write_errno,closed,close_errno,path);return;
        }
        fprintf(stderr,"[TIMED-RAM] COMPLETE lane=%s elapsed=%.9g written=%zu requested=%u path=%s source=RAMBaseHost coherent-snapshot=0 durability=stdio-close-only\n",name,elapsed,written,requested,path);
    }
};
#endif
