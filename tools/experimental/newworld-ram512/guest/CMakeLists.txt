cmake_minimum_required(VERSION 3.16)
project(NewSheepRAM512Probe C)
add_application(RAM512Probe ram_probe.c ram_probe.r TYPE APPL CREATOR NSHP)
target_compile_options(RAM512Probe PRIVATE -Wall -Wextra -Werror)
