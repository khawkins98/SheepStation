/* Generated from tools/rpc_schema.json by tools/rpc_schema_gen.py -- DO NOT EDIT BY HAND. */
#ifndef NS_CONSOLE_FRAME_H
#define NS_CONSOLE_FRAME_H

#include <stdint.h>

// Version 1 is local Apple Silicon little-endian. The wire message is exactly
// this record and one read-only POSIX shared memory descriptor.
typedef struct {
	uint64_t version, session, generation, sequence, width, height, stride, size;
} ConsoleFrameHeader;

enum {
	CONSOLE_FRAME_VERSION = 1,
	CONSOLE_FRAME_MAX_DIMENSION = 4096,
	CONSOLE_FRAME_MAX_PIXELS = 8847360,
	CONSOLE_FRAME_MAX_BYTES = 268435456,
};

#ifdef __cplusplus
#include <vector>

// Host-owned, tightly packed BGRA8. No guest memory or SDL object crosses
// the producer boundary. An epoch changes on mode changes and video teardown.
struct ConsoleFrame {
	uint32_t width = 0;
	uint32_t height = 0;
	uint64_t generation = 0;
	uint64_t sequence = 0;
	std::vector<uint32_t> bgra;
};

bool take_console_frame(uint32_t session, ConsoleFrame &frame);
bool console_frame_enabled();
void expire_console_frame_channel();
#endif

#endif
