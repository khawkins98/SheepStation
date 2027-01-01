cmake_minimum_required(VERSION 3.16)
project(InstallOS93 C)

# Reuse the Guest Tools artwork without adding a product to the signed Guest Tools disc.
set(launcher "${CMAKE_CURRENT_SOURCE_DIR}/../guest-tools-launcher")
set(icon "${launcher}/icons/setup_guest_tools_icon.r")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${icon}")
file(READ "${icon}" artwork)
configure_file(install.r.in install.r @ONLY)
add_application(InstallOS93 install.c desktop.c "${CMAKE_CURRENT_BINARY_DIR}/install.r" TYPE APPL CREATOR SS93)
target_include_directories(InstallOS93 PRIVATE "${launcher}")
target_compile_options(InstallOS93 PRIVATE -Wall -Wextra -Werror)
target_link_libraries(InstallOS93 AppearanceLib StartLib)
