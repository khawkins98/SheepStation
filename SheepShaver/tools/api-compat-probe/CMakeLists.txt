cmake_minimum_required(VERSION 3.16)
project(ApiCompatProbe C)

# Deliberately no Guest Tools include path: the probe must build without any
# SheepStation testbench header (see README.md, portability contract).
add_application(ApiCompatProbe
    api_compat_probe.c
    api_compat_probe.r
    TYPE APPL
    CREATOR NSAC
)
target_link_libraries(ApiCompatProbe NameRegistryLib)
target_compile_options(ApiCompatProbe PRIVATE -Wall -Wextra -Werror)
