cmake_minimum_required(VERSION 3.16)
project(GermanKchrProbe C)

# Clean-room Retro68 Classic PowerPC probe for Issue #205 Section 3
# (live Mac OS 9.2.2 German QWERTZ KCHR layout vs. key-hold timing, closing
# #207's remaining live German KCHR gap). Built inside the pinned Retro68
# container using retroppc.toolchain.cmake with standard Mac OS 9 Toolbox APIs
# only (zero SheepStation testbench headers or emulator traps).

add_application(GermanKchrProbe
    german_kchr_probe.c
    german_kchr_probe.r
    TYPE APPL
    CREATOR NSGK
)
target_compile_options(GermanKchrProbe PRIVATE -Wall -Wextra -Werror)
