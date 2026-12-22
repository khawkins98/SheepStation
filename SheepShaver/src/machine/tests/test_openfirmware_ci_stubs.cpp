/* Runtime-owned values needed by standalone tests that link openfirmware_ci.cpp. */
#include "sysdeps.h"
#include "main.h"
#include "video.h"

uint32 PVR = 0x000c0000;
int64 CPUClockSpeed = 400000000;
int64 BusClockSpeed = 100000000;
int64 TimebaseSpeed = 25000000;
uint32 screen_base = 0;
int cur_mode = 0;
struct VideoInfo VModes[64] = {};
const char *PrefsFindString(const char *, int) { return NULL; }
