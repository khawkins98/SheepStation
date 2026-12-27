cmake_minimum_required(VERSION 3.16)
project(ApiCompatEventMgrProbe C)

# Deliberately no Guest Tools include path: the probe must build without any
# SheepStation testbench header (see README.md, portability contract).
add_application(ApiCompatEventMgrProbe
    api_compat_eventmgr_probe.c
    api_compat_eventmgr_probe.r
    TYPE APPL
    CREATOR NSAE
)
target_link_libraries(ApiCompatEventMgrProbe NameRegistryLib)
target_compile_options(ApiCompatEventMgrProbe PRIVATE -Wall -Wextra -Werror)
