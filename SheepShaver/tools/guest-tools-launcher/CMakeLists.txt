cmake_minimum_required(VERSION 3.16)
project(SheepStationGuestToolsLauncher C)

# Built only inside the pinned Retro68 image, by the guest-tools-launcher target
# in SheepShaver/mk/host-tools.mk. Products are PowerPC CFM applications; Mac OS 9.2.2 is PPC-only.
# Creator NSGT is SheepStation Guest Tools' own; nothing registers documents to it.
function(add_guest_tool target)
    # Retro68 Rez only tracks its top-level input. Inline each local icon
    # so an icon-only edit refreshes the application as well as the wizard
    # on incremental CMake builds. The Makefile's clean builds already do.
    set(sources "")
    foreach(source IN LISTS ARGN)
        if(source MATCHES "^[a-z_]+[.]r$")
            set(input "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
            file(READ "${input}" rez)
            if(rez MATCHES "#include \"(icons/[a-z_]+[.]r)\"")
                set(icon "${CMAKE_MATCH_1}")
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/${icon}")
                file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${icon}" artwork)
                string(REPLACE "#include \"${icon}\"" "${artwork}" rez "${rez}")
                set(source "${CMAKE_CURRENT_BINARY_DIR}/${source}")
                file(GENERATE OUTPUT "${source}" CONTENT "${rez}")
            endif()
        endif()
        list(APPEND sources "${source}")
    endforeach()
    add_application(${target} ${sources} TYPE APPL CREATOR NSGT)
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

# The launchers all use the same local resource ID. Give just their
# small Finder icons private IDs in the wizard, without copying artwork
# into the source tree or registering more Finder bundles.
# Programs built in SheepStation-Apps have no target here. Their icons come from the
# verified bundle (tools/core/guest_apps.py), so the wizard shows the artwork they ship.
if(NOT EXISTS "${NS_GUEST_APPS_DIR}/bundle.json")
    message(FATAL_ERROR "Set NS_GUEST_APPS_DIR to the directory printed by tools/core/guest_apps.py path")
endif()
set(wizard_icons "#include \"Processes.r\"\n")
set(wizard_map "")
macro(wizard_icon icon_id component tool)
    string(APPEND wizard_map "    {\"${component}\", ${icon_id}},\n")
    set(icon_file "${NS_GUEST_APPS_DIR}/icons/${tool}_icon.r")
    if(NOT EXISTS "${icon_file}")
        set(icon_file "${CMAKE_CURRENT_SOURCE_DIR}/icons/${tool}_icon.r")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${icon_file}")
    file(READ "${icon_file}" artwork)
    string(FIND "${artwork}" "resource 'ics#'" start)
    if(start LESS 0)
        message(FATAL_ERROR "Missing small icon in ${icon_file}")
    endif()
    string(SUBSTRING "${artwork}" ${start} -1 small)
    string(REPLACE "(-16455)" "(${icon_id})" small "${small}")
    string(APPEND wizard_icons "${small}\n")
endmacro()
wizard_icon(200 secure-web-certificate install_certificate)
wizard_icon(201 set-time-zone set_time_zone)
wizard_icon(202 network-check network_check)
wizard_icon(203 shared-folder-helper shared_folder_helper)
wizard_icon(204 desktop-setup desktop_setup)
wizard_icon(205 guest-system-report guest_system_report)
wizard_icon(206 system-preset system_preset)
wizard_icon(207 get-classic-software get_classic_software)
wizard_icon(208 sheepstation-settings sheepstation_settings)
wizard_icon(212 sheepstation-dock sheepstation_dock)
wizard_icon(214 guest-agent setup_agent)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/wizard_icons.inc" CONTENT "${wizard_map}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/wizard_icons.r" CONTENT "${wizard_icons}")

add_guest_tool(SetupGuestTools
    "${CMAKE_CURRENT_BINARY_DIR}/wizard_icons.r"
    setup_guest_tools.c
    setup_guest_tools.r)
target_include_directories(SetupGuestTools PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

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

add_guest_tool(SetupPointer
    setup_pointer.c
    setup_pointer.r)
target_link_libraries(SetupPointer InterfaceLib)

add_guest_tool(TestbenchReport
    testbench_report.c
    testbench_report.r)

add_guest_tool(SheepStationDock
    sheepstation_dock.c
    sheepstation_dock.r)

add_guest_tool(SetupAgent
    setup_agent.c
    setup_agent.r)

add_application(SheepStationAgent
    sheepstation_agent.c
    sheepstation_agent.r
    TYPE APPL
    CREATOR NSGA)
target_compile_options(SheepStationAgent PRIVATE -Wall -Wextra -Werror)
target_link_libraries(SheepStationAgent ObjectSupportLib InterfaceLib)
# Finder may return the open container itself. Keep this query out of shipped Guest Tools.
option(NS_FINDER_SELECTION_SPIKE "Enable experimental Finder selection query" OFF)
if(NS_FINDER_SELECTION_SPIKE)
    target_compile_definitions(SheepStationAgent PRIVATE NS_FINDER_SELECTION_SPIKE=1)
endif()
