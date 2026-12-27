cmake_minimum_required(VERSION 3.16)
project(InputUxProbe C)

# Clean-room Retro68 Classic PowerPC probes for Issue #205 Section 3
# (live Mac OS 9.2.2 input UX contracts). Built inside the pinned Retro68
# container using retroppc.toolchain.cmake with standard Mac OS 9 Toolbox APIs
# only (zero SheepStation testbench headers or emulator traps).

add_application(InputUxProbe
    input_ux_probe.c
    input_ux_probe.r
    TYPE APPL
    CREATOR NSIU
)
target_compile_options(InputUxProbe PRIVATE -Wall -Wextra -Werror)

add_application(BgDialogProbe
    bg_dialog_probe.c
    bg_dialog_probe.r
    TYPE APPL
    CREATOR NSBD
)
target_compile_options(BgDialogProbe PRIVATE -Wall -Wextra -Werror)
