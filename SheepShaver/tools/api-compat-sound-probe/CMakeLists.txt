cmake_minimum_required(VERSION 3.16)
project(ApiCompatSoundProbe C)

# Deliberately no Guest Tools include path: the probe must build without any
# SheepStation testbench header (see README.md, portability contract).
add_application(ApiCompatSoundProbe
    api_compat_sound_probe.c
    api_compat_sound_probe.r
    TYPE APPL
    CREATOR NSAS
)
target_link_libraries(ApiCompatSoundProbe NameRegistryLib SoundLib)
target_compile_options(ApiCompatSoundProbe PRIVATE -Wall -Wextra -Werror)
