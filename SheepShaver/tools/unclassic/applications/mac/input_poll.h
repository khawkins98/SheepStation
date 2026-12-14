#ifndef UC_INPUT_POLL
#define UC_INPUT_POLL

#include <stdint.h>
#include <string.h>

// A short cooperative polling window after real foreground input. Keep
// both limits: guest ticks can stall, and the cost of each pass varies.
enum { inputPollTicks = 3, inputPollPasses = 128 };
typedef struct {
    uint32_t started;
    unsigned remaining;
} InputPoll;

static void startInputPoll(InputPoll *poll, const char *request, uint32_t now)
{
    // Do not extend an existing burst for auto-repeat, acknowledgements
    // or startup traffic. One normal wait follows an exhausted budget.
    if (poll->remaining || (strncmp(request, "UW KEY ", 7) &&
                            strncmp(request, "UW CLICK ", 9))) return;
    poll->started = now;
    poll->remaining = inputPollPasses + 1;
}

static int pollForInput(InputPoll *poll, uint32_t now)
{
    if ((uint32_t)(now - poll->started) >= inputPollTicks) poll->remaining = 0;
    return poll->remaining && --poll->remaining;
}

#endif
