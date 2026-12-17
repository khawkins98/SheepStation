cmake_minimum_required(VERSION 3.16)
project(SheepStationGuestTestbench C)

function(add_testbench_app target)
    add_application(${target} ${ARGN} TYPE APPL CREATOR NSTB)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    set(_gt_inc "${CMAKE_CURRENT_SOURCE_DIR}/../guest-tools-launcher")
    if(EXISTS "/guest-tools-launcher/testbench_report.h")
        set(_gt_inc "/guest-tools-launcher")
    endif()
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${_gt_inc}")
endfunction()

add_testbench_app(CstMpAtomics
    cst_mp_atomics.c
    testbench_common.r)

add_testbench_app(GestaltProbe
    gestaltprobe.c
    testbench_common.r)

add_testbench_app(WebcamProbe
    webcam_probe.c
    testbench_common.r)
target_link_libraries(WebcamProbe QuickTimeLib)

add_testbench_app(SoundInProbe
    soundin_probe.c
    testbench_common.r)

add_testbench_app(RaveGlWitness
    rave_gl_witness.c
    testbench_common.r)
target_link_libraries(RaveGlWitness m)

add_testbench_app(IsaConformancePef
    isa_conformance_pef.c
    testbench_common.r)
