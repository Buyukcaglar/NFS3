cmake_minimum_required(VERSION 3.20)
project(nfs3port C)
# The PC build is the arithmetic reference: a multiply and an add are never fused into one operation
# (the guest's x87 code has no such operation), whatever the host processor offers.
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -ffp-contract=off")
endif()

set(CMAKE_C_STANDARD 11)

# Lifted game code. Generated locally by tools/lifter from the user's own nfs3.exe.
set(NFS3_GEN_DIR "${CMAKE_SOURCE_DIR}/_work/gen" CACHE PATH "Directory with lifted C sources")
file(GLOB NFS3_GEN_SOURCES CONFIGURE_DEPENDS "${NFS3_GEN_DIR}/nfs3_*.c")
if(NOT NFS3_GEN_SOURCES)
    message(FATAL_ERROR "No lifted sources in ${NFS3_GEN_DIR}. Run tools/lifter/lift.py first.")
endif()

add_library(x86core STATIC src/x86/x86.c)
target_include_directories(x86core PUBLIC src/x86)

add_library(nfs3_lifted STATIC ${NFS3_GEN_SOURCES})
target_link_libraries(nfs3_lifted PUBLIC x86core)

# function entry hook: crash trace and guest thread scheduling point (required)
target_compile_options(nfs3_lifted PRIVATE -include ${CMAKE_SOURCE_DIR}/src/x86/x86_trace.h)
# deterministic mode (NFS3_DET=1): call sites tick a virtual clock (x86.h); PC only
target_compile_definitions(nfs3_lifted PRIVATE X86_DET_TICKS)
# check build (-DNFS3_CHECK_PRESERVE=ON): traps when a lifted function returns with a register changed
# that tools/lifter/preserve.py proved it gives back unchanged
option(NFS3_CHECK_PRESERVE "check the lifter's preserved-register proofs at run time" OFF)
if(NFS3_CHECK_PRESERVE)
    target_compile_definitions(nfs3_lifted PRIVATE X86_CHECK_PRESERVE)
endif()

# mbedTLS for the online lobby: tools/fetch_deps.py puts it in _work/ext (configured by src/online/tls_config.h)
set(MBEDTLS_DIR "${CMAKE_SOURCE_DIR}/_work/ext/mbedtls-3.6.8" CACHE PATH "mbedTLS source tree")
file(GLOB MBEDTLS_SOURCES CONFIGURE_DEPENDS "${MBEDTLS_DIR}/library/*.c")
if(NOT MBEDTLS_SOURCES)
    message(FATAL_ERROR "No mbedTLS in ${MBEDTLS_DIR}. Run tools/fetch_deps.py first.")
endif()
add_library(tls_lib STATIC ${MBEDTLS_SOURCES})
target_include_directories(tls_lib PUBLIC ${MBEDTLS_DIR}/include src/online)
target_compile_definitions(tls_lib PUBLIC MBEDTLS_USER_CONFIG_FILE="tls_config.h")
if(WIN32)
    target_link_libraries(tls_lib PUBLIC ws2_32 bcrypt)
endif()

add_library(nfs3_runtime STATIC
    src/runtime/core.c src/runtime/galloc.c src/runtime/sched.c src/runtime/win_kernel.c src/runtime/win_misc.c src/runtime/win_sock.c src/platform/net_bsd.c
    src/online/online.c src/online/tls.c
    src/runtime/win_user.c src/runtime/win_module.c
    src/runtime/dinput.c src/runtime/native.c src/thrash/thrash.c src/thrash/gfxcap.c src/sound/eacsnd.c)
# PC only: the ordered driver-command capture (gfx.h, gfxcap.c) and the natives' differential log
# (native.c, NFS3_NATLOG=1) for tools/det_check.py
target_compile_definitions(nfs3_runtime PRIVATE GFX_CAPTURE NFS3_PC_CHECKS)
target_include_directories(nfs3_runtime PUBLIC src/runtime src/thrash src/platform src/online)
target_link_libraries(nfs3_runtime PUBLIC x86core tls_lib)

# Build id (tools/buildid.py): commit, dirty state, compiler/flag and generated-code hashes, compiled in
# and logged at start; build_manifest.json beside the program has the full record. Regenerated on every
# build, rewritten only when something changed.
find_program(NFS3_PYTHON NAMES python python3 REQUIRED)
set(NFS3_BUILD_ID_C "${CMAKE_BINARY_DIR}/build_id.c")
string(TOUPPER "${CMAKE_BUILD_TYPE}" NFS3_BT)
add_custom_target(nfs3_build_id ALL
    COMMAND ${NFS3_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/buildid.py --c-file ${NFS3_BUILD_ID_C} --platform pc
            --compiler ${CMAKE_C_COMPILER} --flags "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${NFS3_BT}}"
            --manifest ${CMAKE_BINARY_DIR}/build_manifest.json
    BYPRODUCTS ${NFS3_BUILD_ID_C}
    COMMENT "build id"
    VERBATIM)
set_source_files_properties(${NFS3_BUILD_ID_C} PROPERTIES GENERATED TRUE)

# PC reference build
add_executable(nfs3 ${NFS3_BUILD_ID_C} src/platform/pc/main_pc.c src/platform/pc/plat_pc.c src/platform/pc/gfx_gl.c src/platform/pc/input_sdl.c src/platform/pc/audio_sdl.c
    src/platform/keyq.c
    src/runtime/autopilot.c)
target_link_libraries(nfs3 PRIVATE nfs3_runtime nfs3_lifted nfs3_runtime SDL2 epoxy m pthread ws2_32 bcrypt)
add_dependencies(nfs3 nfs3_build_id)
# exe and window icon: the owner's artwork from tools/make_art.py, when made (resource 1, see main_pc.c)
set(NFS3_ICON "${CMAKE_SOURCE_DIR}/_work/art/nfs3.ico")
# release builds (tools/release.py): a windowed program without a console; the log goes to USER/nfs3.log
option(NFS3_GUI "Windows: build without a console window" OFF)
if(WIN32 AND NFS3_GUI)
    target_link_options(nfs3 PRIVATE -mwindows)
endif()
if(WIN32 AND EXISTS "${NFS3_ICON}")
    enable_language(RC)
    file(WRITE "${CMAKE_BINARY_DIR}/nfs3_icon.rc" "1 ICON \"${NFS3_ICON}\"\n")
    target_sources(nfs3 PRIVATE "${CMAKE_BINARY_DIR}/nfs3_icon.rc")
endif()
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    # the lifted code is machine-made: silence style warnings, keep real ones
    target_compile_options(nfs3_lifted PRIVATE -fno-strict-aliasing -fwrapv
        -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -Wno-parentheses-equality)
    target_compile_options(x86core PRIVATE -Wall -Wextra -fno-strict-aliasing)
    target_compile_options(nfs3_runtime PRIVATE -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing)
endif()

# host tests (ctest in the build folder): the x87 rounding helpers, fast paths against the reference
# paths and the C library (tools/tests/x87_round_test.c)
enable_testing()
add_executable(x87_round_test tools/tests/x87_round_test.c)
target_link_libraries(x87_round_test PRIVATE x86core m)
add_test(NAME x87_round COMMAND x87_round_test)
