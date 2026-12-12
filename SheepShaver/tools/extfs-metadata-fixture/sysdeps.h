#pragma once

#include <cstdint>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netinet/in.h>

using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using int16 = int16_t;
using int32 = int32_t;

// extfs_defs.h needs the record constants, without the emulator CPU and thunks
// pulled in by macos_util.h. The backend's only guest access is byte I/O.
#define MACOS_UTIL_H
#define FOURCC(a, b, c, d) ((uint32(a) << 24) | (uint32(b) << 16) | (uint32(c) << 8) | uint32(d))
uint8 ReadMacInt8(uint32 addr);
void WriteMacInt8(uint32 addr, uint8 value);
uint32 TimeToMacTime(time_t t);
time_t MacTimeToTime(uint32 t);
