cmake_minimum_required(VERSION 3.16)
project(SheepStationGuestToolsLauncher C)

# Built only inside the pinned Retro68 image, by the guest-tools-launcher target
# in SheepShaver/mk/host-tools.mk. Products are PowerPC CFM applications; Mac OS 9.2.2 is PPC-only.
# Creator NSGT is SheepStation Guest Tools' own; nothing registers documents to it.
function(add_guest_tool target)
    add_application(${target} ${ARGN} TYPE APPL CREATOR NSGT)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    # StandardAlert lives in AppearanceLib (Mac OS 8.5 and later; 9.2.2 has it).
    target_link_libraries(${target} AppearanceLib)
endfunction()

# Design and guest results: docs/dev/SHEEPSSL-BRIDGE-SPIKE.md, "The Install Certificate program".
add_guest_tool(InstallCertificate
    install_certificate.c
    install_certificate.r)

add_guest_tool(SetTimeZone
    set_time_zone.c
    set_time_zone.r)

add_guest_tool(NetworkCheck
    network_check.c
    network_check.r)

add_guest_tool(SharedFolderHelper
    shared_folder_helper.c
    shared_folder_helper.r)

add_guest_tool(GuestSystemReport
    guest_system_report.c
    guest_system_report.r)

# The launchers all use the same local resource ID. Give just their
# small Finder icons private IDs in the wizard, without copying artwork
# into the source tree or registering more Finder bundles.
set(wizard_icons "#include \"Processes.r\"\n")
set(icon_id 200)
foreach(tool install_certificate set_time_zone network_check shared_folder_helper
             desktop_setup guest_system_report system_preset get_classic_software
             sheepstation_settings)
    set(icon_file "${CMAKE_CURRENT_SOURCE_DIR}/icons/${tool}_icon.r")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${icon_file}")
    file(READ "${icon_file}" artwork)
    string(FIND "${artwork}" "resource 'ics#'" start)
    if(start LESS 0)
        message(FATAL_ERROR "Missing small icon in ${icon_file}")
    endif()
    string(SUBSTRING "${artwork}" ${start} -1 small)
    string(REPLACE "(-16455)" "(${icon_id})" small "${small}")
    string(APPEND wizard_icons "${small}\n")
    math(EXPR icon_id "${icon_id}+1")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/wizard_icons.r" CONTENT "${wizard_icons}")

add_guest_tool(SetupGuestTools
    "${CMAKE_CURRENT_BINARY_DIR}/wizard_icons.r"
    setup_guest_tools.c
    setup_guest_tools.r)

add_guest_tool(OpenStartPage
    open_start_page.c
    open_start_page.r)

add_guest_tool(GetClassicSoftware
    get_classic_software.c
    classic_software_copy.c
    get_classic_software.r)
target_link_libraries(GetClassicSoftware NavigationLib)

add_guest_tool(SystemPreset
    system_preset.c
    system_preset.r)

add_guest_tool(DesktopSetup
    desktop_setup.c
    desktop_setup.r)
target_link_libraries(DesktopSetup ObjectSupportLib)

add_guest_tool(SetupPrinter
    setup_printer.c
    setup_printer.r)
target_link_libraries(SetupPrinter ObjectSupportLib)

add_guest_tool(SheepStationSettings
    sheepstation_settings.c
    sheepstation_settings.r)

add_guest_tool(SetupHibernate
    setup_hibernate.c
    setup_hibernate.r)
target_link_libraries(SetupHibernate InterfaceLib)

add_guest_tool(SetupWebcam
    setup_webcam.c
    setup_webcam.r)
target_link_libraries(SetupWebcam InterfaceLib)

add_guest_tool(TestbenchReport
    testbench_report.c
    testbench_report.r)
