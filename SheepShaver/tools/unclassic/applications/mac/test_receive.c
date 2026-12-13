#include <assert.h>
#include "receive.h"

static Receiver receiver;
static uint32_t display[Pixels];

int main(void)
{
    const unsigned char marker[8] = {0,0,0,0,'D','O','N','E'};
    assert(feed(&receiver,display,marker,8,1) == -1);
    receiver.seq = 1;
    assert(feed(&receiver,display,marker,8,0) == -1);
    assert(feed(&receiver,display,marker,3,1) == 0);
    assert(feed(&receiver,display,marker+3,5,1) == editorClosed);
    assert(receiver.seq == 1);
    receiver.remaining = 1;
    assert(feed(&receiver,display,marker,8,1) != editorClosed);
    return 0;
}
