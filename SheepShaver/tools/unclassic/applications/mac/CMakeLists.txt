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
# Produce one top-level Rez source so a pixel or menu edit also rebuilds the fork.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS store.r unclassic_art.py)
set(store_rez "${CMAKE_CURRENT_BINARY_DIR}/SoftwareCenter.r")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unclassic_art.py"
                "${store_rez}" RESULT_VARIABLE art_error)
if(art_error)
    message(FATAL_ERROR "Could not generate Software Center icons")
endif()
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/store.r" store_menus)
file(APPEND "${store_rez}" "${store_menus}")
add_application(SoftwareCenter store.c "${store_rez}" TYPE APPL CREATOR UcSc)
target_compile_options(SoftwareCenter PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(SoftwareCenter AppearanceLib)
