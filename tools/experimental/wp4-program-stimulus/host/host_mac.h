#ifndef WP4_STIMULUS_HOST_MAC_H
#define WP4_STIMULUS_HOST_MAC_H
#include <stdint.h>
typedef int16_t OSErr;
typedef struct { short vRefNum; long parID; unsigned char name[64]; } FSSpec;
typedef struct { uint32_t high, low; } ProcessSerialNumber;
typedef struct { long processInfoLength; FSSpec *processAppSpec; } ProcessInfoRec;
enum { noErr = 0, fnfErr = -43, fsRdPerm = 1, fsWrPerm = 2, smSystemScript = 0 };
OSErr GetCurrentProcess(ProcessSerialNumber *);
OSErr GetProcessInformation(const ProcessSerialNumber *, ProcessInfoRec *);
OSErr FSMakeFSSpec(short, long, const unsigned char *, FSSpec *);
OSErr FSpCreate(const FSSpec *, uint32_t, uint32_t, short);
OSErr FSpOpenDF(const FSSpec *, short, short *);
OSErr GetEOF(short, long *);
OSErr FSRead(short, long *, void *);
OSErr FSWrite(short, long *, const void *);
OSErr FSClose(short);
OSErr FlushVol(const unsigned char *, short);
struct WP4Identity;
int wp4_host_identity(int, uint32_t (*)(uint32_t, uint32_t), struct WP4Identity *);
#endif
