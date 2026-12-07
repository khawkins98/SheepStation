cmake_minimum_required(VERSION 3.16)
project(NewSheepFileMappingProbe C)

add_application(FileMappingProbe
    file_mapping_probe.c
    TYPE APPL
    CREATOR NSHP)

target_compile_options(FileMappingProbe PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(FileMappingProbe PRIVATE NEWSHEEP_RETRO68_MULTIVERSE=1)
