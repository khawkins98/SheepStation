cmake_minimum_required(VERSION 3.16)
project(MixedModeLiveProbe C)

# Standalone clean-room PowerPC Mac OS 9 application: no Guest Tools or
# testbench headers, no emulator opcodes, and no host-signature probes.
add_application(MixedModeLiveProbe
    mixedmode_live_probe.c
    mixedmode_live_probe.r
    TYPE APPL
    CREATOR NSMM
)
target_compile_options(MixedModeLiveProbe PRIVATE -Wall -Wextra -Werror)
