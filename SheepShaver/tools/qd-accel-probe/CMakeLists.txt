cmake_minimum_required(VERSION 3.16)
project(QdAccelProbe C)

add_application(QdAccelProbe
    qd_accel_probe.c
    testbench_common.r
    TYPE APPL
    CREATOR NSTB
)
target_include_directories(QdAccelProbe PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    /guest-tools-launcher
)
target_link_libraries(QdAccelProbe NameRegistryLib)
target_compile_options(QdAccelProbe PRIVATE -Wall -Wextra -Werror)
