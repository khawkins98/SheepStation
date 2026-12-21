cmake_minimum_required(VERSION 3.16)
project(ModeQualProbe C)

add_application(ModeQualProbe
    mode_qual_probe.c
    testbench_common.r
    TYPE APPL
    CREATOR NSTB
)
target_include_directories(ModeQualProbe PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    /guest-tools-launcher
)
target_compile_options(ModeQualProbe PRIVATE -Wall -Wextra -Werror)
target_link_libraries(ModeQualProbe NameRegistryLib)
