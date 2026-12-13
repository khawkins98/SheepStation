#ifndef UC_RECEIVE
#define UC_RECEIVE
#include <stdint.h>
#include <string.h>
enum { Pixels=512*384 };
typedef struct {
    uint32_t next,last,remaining,seq;
    unsigned char buf[8];
    unsigned used;
    uint32_t staging[Pixels];
} Receiver;

static uint32_t big32(const unsigned char *p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
enum { editorClosed = 2 };
static int feed(Receiver *r,uint32_t *display,const unsigned char *p,size_t n,int editor) {
    int changed=0;
    while(n--) {
        r->buf[r->used++]=*p++;
        if (r->used!=8) continue;
        r->used=0;
        uint32_t a=big32(r->buf),b=big32(r->buf+4);
        if (!r->remaining) {
            // Revision zero cannot carry pixels. Only a managed editor
            // can end cleanly, after at least one complete credited image.
            if (editor && !a && b==0x444f4e45 && r->seq && !changed && !n)
                return editorClosed;
            if (!a || a!=r->seq+1 || b>Pixels || (!b && !r->seq)) return -1;
            r->remaining=b;
            r->next=0;
        } else {
            uint32_t len=b>>24;
            if(!len || a>Pixels-len || a<r->next || (!r->seq && a!=r->next)) return -1;
            r->next=a+len;
            while(a<r->next) r->staging[a++]=b&0xffffff;
            --r->remaining;
        }
        // A single canonical staging image keeps all deltas even when
        // the event loop skips presentation of intermediate revisions.
        if(!r->remaining) {
            if (!r->seq && r->next!=Pixels) return -1;
            memcpy(display,r->staging,sizeof r->staging);
            ++r->seq;
            changed=1;
        }
    }
    return changed;
}
#endif
