cmake_minimum_required(VERSION 3.16)
project(ApiCompatGLProbe C)

# Deliberately no Guest Tools include path: the probe must build without any
# SheepStation testbench header (see README.md, portability contract).
add_application(ApiCompatGLProbe
    api_compat_gl_probe.c
    api_compat_gl_probe.r
    TYPE APPL
    CREATOR NSAG
)
target_link_libraries(ApiCompatGLProbe NameRegistryLib)
target_compile_options(ApiCompatGLProbe PRIVATE -Wall -Wextra -Werror)
