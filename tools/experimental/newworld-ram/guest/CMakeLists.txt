cmake_minimum_required(VERSION 3.16)
project(NewSheepRAMProbe C)
set(RAM_PROBE_PREFERRED_MIB "" CACHE STRING "Explicit preferred guest app heap MiB")
set(RAM_PROBE_MINIMUM_MIB "" CACHE STRING "Explicit minimum guest app heap MiB")
if(NOT RAM_PROBE_PREFERRED_MIB MATCHES "^[1-9][0-9]*$" OR
   NOT RAM_PROBE_MINIMUM_MIB MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "Both RAM probe heap sizes must be explicitly supplied")
endif()
if(RAM_PROBE_PREFERRED_MIB LESS RAM_PROBE_MINIMUM_MIB OR
   RAM_PROBE_PREFERRED_MIB GREATER 1024)
    message(FATAL_ERROR "Invalid RAM probe heap bounds")
endif()
# A generated Rez wrapper carries explicit macros without assuming that C
# compiler flags are propagated into Retro68's separate resource commands.
# Reconfigure when the shared resource body changes; generated file then becomes
# the actual Rez input so a SIZE-source change cannot reuse a stale resource.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ram_probe.r")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/ram_probe.r" RAM_PROBE_RESOURCE_BODY)
configure_file(ram_probe_config.r.in ram_probe_config.r @ONLY)
add_application(RAMProbe ram_probe.c "${CMAKE_CURRENT_BINARY_DIR}/ram_probe_config.r" TYPE APPL CREATOR NSHP)
target_compile_options(RAMProbe PRIVATE -Wall -Wextra -Werror)
