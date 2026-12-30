cmake_minimum_required(VERSION 3.16)
project(WatchdogProbe C)

add_application(WatchdogProbe
    watchdog_probe.c
    watchdog_probe.r
    TYPE APPL
    CREATOR WDGP)

target_compile_options(WatchdogProbe PRIVATE -O2 -Wall -Wextra -Werror)
