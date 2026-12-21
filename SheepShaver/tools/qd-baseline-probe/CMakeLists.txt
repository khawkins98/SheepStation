cmake_minimum_required(VERSION 3.16)
project(QdBaselineProbe C)

add_application(QdBaselineProbe
    qd_baseline_probe.c
    testbench_common.r
    TYPE APPL
    CREATOR NSTB
)
target_include_directories(QdBaselineProbe PRIVATE /guest-tools-launcher)
target_compile_options(QdBaselineProbe PRIVATE -Wall -Wextra -Werror)
