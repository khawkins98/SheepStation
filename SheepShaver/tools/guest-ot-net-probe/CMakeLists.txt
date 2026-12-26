cmake_minimum_required(VERSION 3.16)
project(OtNetRecoveryProbe C)

# Built inside the pinned Retro68 container using retrocarbon.toolchain.cmake
# so CarbonLib provides the public Open Transport InContext API on Mac OS 9.2.2.
add_application(OtNetRecoveryProbe
    ot_net_recovery_probe.c
    ot_net_recovery.r
    TYPE APPL
    CREATOR NSTB)
target_compile_options(OtNetRecoveryProbe PRIVATE -Wall -Wextra -Werror)
