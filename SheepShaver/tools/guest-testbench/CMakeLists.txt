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

add_testbench_app(MixedModeContractProbe
    mixedmode_contract_probe.c
    testbench_common.r)

add_testbench_app(OpenGLIndexedProbe
    opengl_indexed_probe.c
    testbench_common.r)

# A local release input keeps the authentic library out of the source tree.
set(SHEEPRAZOR_OPENGL_MACBINARY "" CACHE FILEPATH "SheepRazor 0.2.2 OpenGL MacBinary")
if(SHEEPRAZOR_OPENGL_MACBINARY)
    file(SHA256 "${SHEEPRAZOR_OPENGL_MACBINARY}" macbinary_sha256)
    if(NOT macbinary_sha256 STREQUAL "b2feb15c5984ec4b29678de4f122bec3e92d0dde4841fd58fb0b1d8c35c925cf")
        message(FATAL_ERROR "Use the SheepRazor OpenGL MacBinary from the v0.2.2 release")
    endif()
    file(READ "${SHEEPRAZOR_OPENGL_MACBINARY}" fragment_length_hex OFFSET 83 LIMIT 4 HEX)
    math(EXPR fragment_length "0x${fragment_length_hex}")
    file(SIZE "${SHEEPRAZOR_OPENGL_MACBINARY}" macbinary_length)
    math(EXPR fragment_end "128 + ${fragment_length}")
    if(fragment_length LESS 40 OR fragment_end GREATER macbinary_length)
        message(FATAL_ERROR "The OpenGL MacBinary has an invalid data fork length")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SHEEPRAZOR_OPENGL_MACBINARY}")
    file(READ "${SHEEPRAZOR_OPENGL_MACBINARY}" fragment OFFSET 128 LIMIT "${fragment_length}" HEX)
    string(SUBSTRING "${fragment}" 0 24 fragment_magic)
    if(NOT fragment_magic STREQUAL "4a6f79217065666670777063")
        message(FATAL_ERROR "Expected a MacBinary containing a PowerPC PEF data fork")
    endif()
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," fragment_bytes "${fragment}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/opengl_abi_fragment.h"
        "static unsigned char kFragment[] __attribute__((aligned(16))) = {${fragment_bytes}};\n")
    add_testbench_app(OpenGLAbiProbe opengl_abi_probe.c testbench_common.r)
    target_include_directories(OpenGLAbiProbe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLTriangleProbe opengl_abi_probe.c testbench_common.r)
    target_compile_definitions(OpenGLTriangleProbe PRIVATE OPENGL_TRIANGLE_PROBE)
    target_include_directories(OpenGLTriangleProbe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLFrontProbe opengl_abi_probe.c testbench_common.r)
    target_compile_definitions(OpenGLFrontProbe PRIVATE OPENGL_TRIANGLE_PROBE OPENGL_FRONT_BUFFER_PROBE)
    target_include_directories(OpenGLFrontProbe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLDrawableProbe opengl_abi_probe.c testbench_common.r)
    target_compile_definitions(OpenGLDrawableProbe PRIVATE OPENGL_TRIANGLE_PROBE OPENGL_DIRECT_PROBE)
    target_include_directories(OpenGLDrawableProbe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLPairProbe opengl_abi_probe.c testbench_common.r)
    target_compile_definitions(OpenGLPairProbe PRIVATE OPENGL_TRIANGLE_PROBE OPENGL_DIRECT_PROBE OPENGL_PAIR_PROBE)
    target_include_directories(OpenGLPairProbe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLPairInterleavedProbe opengl_abi_probe.c testbench_common.r)
    target_compile_definitions(OpenGLPairInterleavedProbe PRIVATE
        OPENGL_TRIANGLE_PROBE OPENGL_DIRECT_PROBE OPENGL_PAIR_PROBE OPENGL_PAIR_INTERLEAVED_PROBE)
    target_include_directories(OpenGLPairInterleavedProbe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLGridProbe opengl_abi_probe.c testbench_common.r)
    target_compile_definitions(OpenGLGridProbe PRIVATE OPENGL_TRIANGLE_PROBE OPENGL_GRID_PROBE)
    target_include_directories(OpenGLGridProbe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLTexturedProbe opengl_abi_probe.c testbench_common.r)
    target_compile_definitions(OpenGLTexturedProbe PRIVATE
        OPENGL_TRIANGLE_PROBE OPENGL_DIRECT_PROBE OPENGL_TEXTURED_PROBE)
    target_include_directories(OpenGLTexturedProbe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

    # The fixture installs the actual library file, so keep its resource fork as well.
    file(READ "${SHEEPRAZOR_OPENGL_MACBINARY}" resource_length_hex OFFSET 87 LIMIT 4 HEX)
    math(EXPR resource_length "0x${resource_length_hex}")
    math(EXPR resource_offset "128 + ((${fragment_length} + 127) / 128) * 128")
    math(EXPR resource_end "${resource_offset} + ${resource_length}")
    if(resource_length LESS 16 OR resource_end GREATER macbinary_length)
        message(FATAL_ERROR "The OpenGL MacBinary has an invalid resource fork length")
    endif()
    file(READ "${SHEEPRAZOR_OPENGL_MACBINARY}" resource OFFSET "${resource_offset}" LIMIT "${resource_length}" HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," resource_bytes "${resource}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/opengl_fixture_resource.h"
        "static const unsigned char kResourceFork[] = {${resource_bytes}};\n")
    add_testbench_app(OpenGLSpikeFixture opengl_fixture.c testbench_common.r)
    target_link_libraries(OpenGLSpikeFixture AppearanceLib)
    target_include_directories(OpenGLSpikeFixture PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLSpikeStage opengl_fixture.c testbench_common.r)
    target_link_libraries(OpenGLSpikeStage AppearanceLib)
    target_compile_definitions(OpenGLSpikeStage PRIVATE OPENGL_FIXTURE_STAGE_ONLY)
    target_include_directories(OpenGLSpikeStage PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    add_testbench_app(OpenGLSpikeRestore opengl_fixture.c testbench_common.r)
    target_link_libraries(OpenGLSpikeRestore AppearanceLib)
    target_compile_definitions(OpenGLSpikeRestore PRIVATE OPENGL_FIXTURE_RESTORE)
    target_include_directories(OpenGLSpikeRestore PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

    foreach(action Install Restore)
        add_testbench_app(OpenGLSetup${action} opengl_fixture.c testbench_common.r)
        target_compile_definitions(OpenGLSetup${action} PRIVATE OPENGL_FIXTURE_SETUP_DISC)
        target_include_directories(OpenGLSetup${action} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        target_link_libraries(OpenGLSetup${action} AppearanceLib)
    endforeach()
    target_compile_definitions(OpenGLSetupRestore PRIVATE OPENGL_FIXTURE_RESTORE)
endif()

add_testbench_app(NqdDispatchProbe
    nqd_dispatch_probe.c
    testbench_common.r)

add_testbench_app(DisplayNodeProbe
    display_node_probe.c
    testbench_common.r)
target_link_libraries(DisplayNodeProbe NameRegistryLib)
