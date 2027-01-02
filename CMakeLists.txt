cmake_minimum_required(VERSION 3.20)
project(BaldrForceExeRecomp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(VITA)
    set(BFE_DEFAULT_TESTS OFF)
else()
    set(BFE_DEFAULT_TESTS ON)
endif()

option(BFE_BUILD_TESTS "Build CPU and recompiler unit tests" ${BFE_DEFAULT_TESTS})
option(BFE_INCLUDE_GENERATED "Include statically recompiled C++ sources from generated/" ON)
option(BFE_VITA_THINLTO "Enable ThinLTO for PS Vita Clang/LLD builds" ON)

set(BFE_ENABLE_GL 0)
set(BFE_ENABLE_GXM 0)

if(VITA)
    set(BFE_ENABLE_GXM 1)
    include("${VITASDK}/share/vita.cmake" REQUIRED)
    message(STATUS "PS Vita target detected: enabling GxmRenderer + VitaInput + SceAudioOut")
else()
    find_package(ZLIB REQUIRED)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL2 QUIET sdl2)
        pkg_check_modules(OPENGL QUIET gl)
        if(SDL2_FOUND AND OPENGL_FOUND)
            set(BFE_ENABLE_GL 1)
            message(STATUS "SDL2 + OpenGL found: enabling Linux GlRenderer backend")
        endif()
    endif()
endif()

# --- Core Runtime Library ---
set(BFE_RUNTIME_SOURCES
    runtime/src/cpu_context.cpp
    runtime/src/memory.cpp
    runtime/src/disc_fs.cpp
    runtime/src/app_config.cpp
    runtime/src/weapon_chart.cpp
    runtime/src/force_crash_list.cpp
    runtime/src/adv_rewind.cpp
    runtime/src/adv_read_text.cpp
    runtime/src/recomp_runtime.cpp
    runtime/src/hle_syscalls.cpp
    runtime/src/hle_mc.cpp
    runtime/src/hle_battle_wide.cpp
    runtime/src/hle_ps2sdk.cpp
    runtime/input/sdl_input.cpp
    runtime/input/touch_controller.cpp
    runtime/audio/ahx_decoder.cpp
    runtime/audio/audio_mixer.cpp
    runtime/video/mpeg2_decoder.cpp
    runtime/video/pss_player.cpp
    runtime/gs/gs_state.cpp
    runtime/vu/vif1_vu1.cpp
    runtime/renderer/png_writer.cpp
    runtime/renderer/gotf_font.cpp
    runtime/renderer/overlay_ui.cpp
    runtime/renderer/sw_renderer.cpp
    runtime/renderer/gl_renderer.cpp
)

if(VITA)
    list(APPEND BFE_RUNTIME_SOURCES
        runtime/vita/vita_platform.cpp
        runtime/vita/vita_input.cpp
        runtime/vita/gxm_renderer.cpp
    )
endif()

add_library(bfe_runtime STATIC ${BFE_RUNTIME_SOURCES})

target_include_directories(bfe_runtime PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime/include
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime/renderer
)

target_compile_definitions(bfe_runtime PUBLIC
    BFE_ENABLE_GL=${BFE_ENABLE_GL}
    BFE_ENABLE_GXM=${BFE_ENABLE_GXM}
)

if(VITA)
    target_include_directories(bfe_runtime PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime/vita)
    target_link_libraries(bfe_runtime PUBLIC
        SceGxm_stub
        SceDisplay_stub
        SceCtrl_stub
        SceTouch_stub
        SceAudio_stub
        ScePower_stub
        SceRtc_stub
        SceAppMgr_stub
        SceCommonDialog_stub
        kubridge_stub
        z
    )
    if(BFE_VITA_THINLTO)
        target_compile_options(bfe_runtime PRIVATE -O3 -flto=thin -fno-exceptions -fno-rtti -fno-math-errno -fno-trapping-math)
    else()
        target_compile_options(bfe_runtime PRIVATE -O3 -fno-exceptions -fno-rtti -fno-math-errno -fno-trapping-math)
    endif()
else()
    target_link_libraries(bfe_runtime PUBLIC ZLIB::ZLIB)
    if(BFE_ENABLE_GL)
        target_include_directories(bfe_runtime PRIVATE ${SDL2_INCLUDE_DIRS} ${OPENGL_INCLUDE_DIRS})
        target_link_libraries(bfe_runtime PUBLIC ${SDL2_LIBRARIES} ${OPENGL_LIBRARIES})
    endif()
endif()

target_compile_options(bfe_runtime PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wno-unused-parameter>
)

# --- Statically Recompiled Game Code (generated/) ---
set(BFE_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated")
set(BFE_GENERATED_MANIFEST "${BFE_GENERATED_DIR}/sources.cmake")

if(BFE_INCLUDE_GENERATED AND EXISTS "${BFE_GENERATED_MANIFEST}")
    include("${BFE_GENERATED_MANIFEST}")
    add_library(bfe_generated STATIC ${BFE_GENERATED_SOURCES})
    target_link_libraries(bfe_generated PUBLIC bfe_runtime)
    target_include_directories(bfe_generated PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/runtime/include
        ${BFE_GENERATED_DIR}
    )
    if(VITA)
        if(BFE_VITA_THINLTO)
            target_compile_options(bfe_generated PRIVATE
                -O3 -flto=thin -fno-exceptions -fno-rtti -fno-math-errno -fno-trapping-math
                -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -Wno-parentheses
            )
        else()
            target_compile_options(bfe_generated PRIVATE
                -O3 -fno-exceptions -fno-rtti -fno-math-errno -fno-trapping-math
                -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -Wno-parentheses
            )
        endif()
    else()
        # Generated code is large; suppress benign label/variable warnings and keep builds fast
        target_compile_options(bfe_generated PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang>:-O1 -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -Wno-parentheses>
        )
    endif()
    message(STATUS "Including ${BFE_GENERATED_SOURCE_COUNT} generated translation units from ${BFE_GENERATED_DIR}")
else()
    message(WARNING "generated/sources.cmake not found; run scripts/translate.sh first. Building with empty stub table.")
    add_library(bfe_generated STATIC runtime/src/empty_func_table.cpp)
    target_link_libraries(bfe_generated PUBLIC bfe_runtime)
endif()

# --- Main Executable ---
add_executable(baldr_force_exe runtime/src/main.cpp)
target_link_libraries(baldr_force_exe PRIVATE bfe_runtime bfe_generated bfe_runtime)

if(VITA)
    if(BFE_VITA_THINLTO)
        target_compile_options(baldr_force_exe PRIVATE -O3 -flto=thin -fno-exceptions -fno-rtti -fno-math-errno -fno-trapping-math)
        target_link_options(baldr_force_exe PRIVATE
            -flto=thin
            "-Wl,--thinlto-cache-dir=${CMAKE_BINARY_DIR}/thinlto-cache"
        )
    else()
        target_compile_options(baldr_force_exe PRIVATE -O3 -fno-exceptions -fno-rtti -fno-math-errno -fno-trapping-math)
    endif()

    set(VITA_APP_NAME "BALDR FORCE EXE")
    set(VITA_TITLEID  "BFEV00001")
    set(VITA_VERSION  "01.00")

    vita_create_self(eboot.bin baldr_force_exe UNSAFE NOASLR)
    vita_create_vpk(baldrforce-vita.vpk ${VITA_TITLEID} eboot.bin
        VERSION ${VITA_VERSION}
        NAME "${VITA_APP_NAME}"
        FILE runtime/vita/sce_sys/icon0.png sce_sys/icon0.png
        FILE runtime/vita/sce_sys/livearea/contents/bg0.png sce_sys/livearea/contents/bg0.png
        FILE runtime/vita/sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
        FILE runtime/vita/sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
    )
endif()

# --- Unit Tests ---
if(BFE_BUILD_TESTS AND NOT VITA)
    enable_testing()
    set(CPU_TEST_SOURCES
        tests/cpu_tests.cpp
        runtime/src/empty_func_table.cpp
    )
    if(EXISTS "${BFE_GENERATED_DIR}/test_snippets.cpp")
        list(APPEND CPU_TEST_SOURCES "${BFE_GENERATED_DIR}/test_snippets.cpp")
        set(BFE_HAS_TEST_SNIPPETS 1)
    else()
        set(BFE_HAS_TEST_SNIPPETS 0)
    endif()

    add_executable(cpu_tests ${CPU_TEST_SOURCES})
    target_link_libraries(cpu_tests PRIVATE bfe_runtime)
    target_compile_definitions(cpu_tests PRIVATE BFE_HAS_TEST_SNIPPETS=${BFE_HAS_TEST_SNIPPETS})
    if(BFE_HAS_TEST_SNIPPETS)
        target_include_directories(cpu_tests PRIVATE ${BFE_GENERATED_DIR})
    endif()
    add_test(NAME cpu_tests COMMAND cpu_tests)
endif()
