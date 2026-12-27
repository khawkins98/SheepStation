cmake_minimum_required(VERSION 3.16)
project(ApiCompatFileMgrProbe C)

# Deliberately no Guest Tools include path: the probe must build without any
# SheepStation testbench header (see README.md, portability contract).
add_application(ApiCompatFileMgrProbe
    api_compat_filemgr_probe.c
    api_compat_filemgr_probe.r
    TYPE APPL
    CREATOR NSAF
)
target_link_libraries(ApiCompatFileMgrProbe NameRegistryLib)
target_compile_options(ApiCompatFileMgrProbe PRIVATE -Wall -Wextra -Werror)
