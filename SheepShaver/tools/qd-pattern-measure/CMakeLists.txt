cmake_minimum_required(VERSION 3.16)
project(QdPatternMeasure C)

# Clean-room Retro68 QuickDraw patterned-fill measurement probe:
# uses only Multiverse.h + libc + NameRegistryLib (zero SheepStation testbench
# headers or traps), so the exact same PEF binary runs unmodified on Mac OS 9.2.2
# across ACCEL=off, ACCEL=on, and FALLBACK=hook.
add_application(QdPatternMeasure
    qd_pattern_measure.c
    qd_pattern_measure.r
    TYPE APPL
    CREATOR NSPM
)
target_link_libraries(QdPatternMeasure NameRegistryLib)
target_compile_options(QdPatternMeasure PRIVATE -Wall -Wextra -Werror)
