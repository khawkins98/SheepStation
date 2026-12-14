#ifndef UC_RECEIVE
#define UC_RECEIVE
#include <stdint.h>
#include <string.h>
enum { FrameWidth=512, FrameHeight=384, Pixels=FrameWidth*FrameHeight };
typedef struct {
    uint16_t left,top,right,bottom;
} FrameDamage;
typedef struct {
    uint32_t next,remaining,seq;
    uint16_t firstRow,left[FrameHeight],right[FrameHeight];
    FrameDamage damage;
    unsigned char buf[8];
    unsigned used;
    uint32_t staging[Pixels];
} Receiver;

static uint32_t big32(const unsigned char *p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
// Runs are ordered and shorter than one scanline. A run crossing the
// right edge touches exactly two rows. A zero right edge marks a clean row.
static void markRun(Receiver *r, uint32_t start, uint32_t end)
{
    unsigned y = start / FrameWidth;
    if (y < r->firstRow) r->firstRow = y;
    if (!r->right[y]) r->left[y] = start % FrameWidth;
    unsigned right = end - y * FrameWidth;
    if (right > FrameWidth) {
        r->right[y++] = FrameWidth;
        r->left[y] = 0;
        right -= FrameWidth;
    }
    r->right[y] = right;
}

// Until the last run validates, QuickDraw must still see the previous
// complete image. Keep the staging image for sparse subsequent deltas.
static void publishFrame(Receiver *r, uint32_t *display, int first)
{
    FrameDamage *d = &r->damage;
    if (!r->seq) {
        memcpy(display,r->staging,sizeof r->staging);
        *d = (FrameDamage){0,0,FrameWidth,FrameHeight};
        return;
    }
    if (first) *d = (FrameDamage){FrameWidth,FrameHeight,0,0};
    for (unsigned y = r->firstRow; y * FrameWidth < r->next; ++y) {
        unsigned left = r->left[y], right = r->right[y];
        if (!right) continue;
        unsigned offset = y * FrameWidth + left;
        memcpy(display + offset, r->staging + offset, (right - left) * sizeof *display);
        if (left < d->left) d->left = left;
        if (right > d->right) d->right = right;
        if (y < d->top) d->top = y;
        if (y >= d->bottom) d->bottom = y + 1;
        r->right[y] = 0;
    }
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
            r->firstRow=FrameHeight;
        } else {
            uint32_t len=b>>24;
            if(!len || a>Pixels-len || a<r->next || (!r->seq && a!=r->next)) return -1;
            r->next=a+len;
            if (r->seq) markRun(r,a,r->next);
            while(a<r->next) r->staging[a++]=b&0xffffff;
            --r->remaining;
        }
        if(!r->remaining) {
            if (!r->seq && r->next!=Pixels) return -1;
            publishFrame(r,display,!changed);
            ++r->seq;
            changed=1;
        }
    }
    return changed;
}
#endif
