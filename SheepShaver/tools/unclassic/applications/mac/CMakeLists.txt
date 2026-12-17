cmake_minimum_required(VERSION 3.16)
project(UnclassicMac C)
add_application(UnclassicApp calc.c managed.r TYPE APPL CREATOR UcAp)
target_compile_definitions(UnclassicApp PRIVATE UNCLASSIC_MANAGED=1)
target_compile_options(UnclassicApp PRIVATE -O2 -Wall -Wextra -Werror -Wunused-function -Wunused-variable)
target_link_libraries(UnclassicApp AppearanceLib)
# Retro68 tracks the top-level Rez file only. Keep the shared menu
# definitions current on incremental builds before recording the pins.
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/managed.r.rsrc.bin"
    APPEND DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/web.r")
add_application(SoftwareCenter store.c store.r TYPE APPL CREATOR UcSc)
target_compile_options(SoftwareCenter PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(SoftwareCenter AppearanceLib)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/store.r.rsrc.bin"
    APPEND DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/store_icon.r")
