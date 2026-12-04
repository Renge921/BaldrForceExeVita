# PS Vita Clang + LLD cross-compilation toolchain (adapted from ref/mh3-wii)
# Uses clang-21 / lld-21 targeting armv7a-none-eabihf with VitaSDK sysroot.

if(NOT DEFINED VITASDK)
    if(DEFINED ENV{VITASDK})
        set(VITASDK "$ENV{VITASDK}")
    else()
        set(VITASDK "/usr/local/vitasdk")
    endif()
endif()
set(VITASDK "${VITASDK}" CACHE PATH "Path to the Vita SDK")

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR "armv7-a")
set(VITA True)

set(VITA_SYSROOT "${VITASDK}/arm-vita-eabi")

# Packaging tools used by vita.cmake
set(VITA_ELF_CREATE "${VITASDK}/bin/vita-elf-create" CACHE PATH "vita-elf-create")
set(VITA_ELF_EXPORT "${VITASDK}/bin/vita-elf-export" CACHE PATH "vita-elf-export")
set(VITA_LIBS_GEN   "${VITASDK}/bin/vita-libs-gen"   CACHE PATH "vita-libs-gen")
set(VITA_MAKE_FSELF "${VITASDK}/bin/vita-make-fself" CACHE PATH "vita-make-fself")
set(VITA_MKSFOEX    "${VITASDK}/bin/vita-mksfoex"    CACHE PATH "vita-mksfoex")
set(VITA_PACK_VPK   "${VITASDK}/bin/vita-pack-vpk"   CACHE PATH "vita-pack-vpk")

set(CMAKE_FIND_ROOT_PATH "${VITASDK}/bin" "${VITA_SYSROOT}")
set(CMAKE_SYSTEM_PREFIX_PATH ${CMAKE_FIND_ROOT_PATH})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(VITA_CLANG_SUFFIX "-21" CACHE STRING "Version suffix of clang/lld")

set(CMAKE_C_COMPILER   "clang${VITA_CLANG_SUFFIX}"      CACHE PATH "C compiler")
set(CMAKE_CXX_COMPILER "clang++${VITA_CLANG_SUFFIX}"    CACHE PATH "C++ compiler")
set(CMAKE_ASM_COMPILER "clang${VITA_CLANG_SUFFIX}"      CACHE PATH "assembler")
set(CMAKE_AR           "llvm-ar${VITA_CLANG_SUFFIX}"    CACHE PATH "archive")
set(CMAKE_RANLIB       "llvm-ranlib${VITA_CLANG_SUFFIX}" CACHE PATH "ranlib")

# libstdc++ and CRT objects come from VitaSDK's GCC toolchain
file(GLOB VITA_GCC_LIB_DIRS "${VITASDK}/lib/gcc/arm-vita-eabi/*")
list(GET VITA_GCC_LIB_DIRS 0 VITA_GCC_LIB_DIR)
file(GLOB VITA_CXX_INCLUDE_DIRS "${VITA_SYSROOT}/include/c++/*")
list(GET VITA_CXX_INCLUDE_DIRS 0 VITA_CXX_INCLUDE_DIR)

set(CMAKE_C_COMPILER_TARGET   "armv7a-none-eabihf")
set(CMAKE_CXX_COMPILER_TARGET "armv7a-none-eabihf")
set(CMAKE_ASM_COMPILER_TARGET "armv7a-none-eabihf")
set(CMAKE_SYSROOT "${VITA_SYSROOT}")
set(CMAKE_CXX_STANDARD_INCLUDE_DIRECTORIES
    "${VITA_CXX_INCLUDE_DIR}" "${VITA_CXX_INCLUDE_DIR}/arm-vita-eabi")

set(VITA_CLANG_FLAGS
    "-Wl,-q -D__vita__=1 -D__VITA__=1 -D__PSP2__=1 -mcpu=cortex-a9 -mfpu=neon -mthumb -femulated-tls -fno-pic -fno-pie")

set(CMAKE_C_FLAGS   "${VITA_CLANG_FLAGS}" CACHE STRING "c flags" FORCE)
set(CMAKE_CXX_FLAGS "${VITA_CLANG_FLAGS}" CACHE STRING "c++ flags" FORCE)
set(CMAKE_ASM_FLAGS "${VITA_CLANG_FLAGS}" CACHE STRING "asm flags" FORCE)
set(CMAKE_C_FLAGS_RELEASE   "-O3 -DNDEBUG" CACHE STRING "c Release flags")
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG" CACHE STRING "c++ Release flags")
set(CMAKE_C_FLAGS_DEBUG     "-O0 -g"       CACHE STRING "c Debug flags")
set(CMAKE_CXX_FLAGS_DEBUG   "-O0 -g"       CACHE STRING "c++ Debug flags")

set(CMAKE_EXE_LINKER_FLAGS
    "-Wl,-z,nocopyreloc -no-pie -fuse-ld=lld${VITA_CLANG_SUFFIX} \
-nostdlib -nostdlib++ -Wl,-z,norelro -Wl,-z,max-page-size=4096 -Wl,--no-eh-frame-hdr -Wl,--no-rosegment -Wl,--pic-veneer \
${VITA_SYSROOT}/lib/crt0.o -L${VITA_GCC_LIB_DIR} -L${VITA_SYSROOT}/lib \
${VITA_GCC_LIB_DIR}/crti.o ${VITA_GCC_LIB_DIR}/crtbegin.o ${VITA_GCC_LIB_DIR}/crtend.o ${VITA_GCC_LIB_DIR}/crtn.o \
-T ${CMAKE_CURRENT_LIST_DIR}/../../runtime/vita/ldscript.ld"
    CACHE STRING "executable linker flags")

set(VITA_SYSTEM_LIBRARIES
    "-Wl,--start-group -lstdc++ -Wl,--whole-archive -lpthread -Wl,--no-whole-archive -lc -lm -lgcc \
-lSceLibKernel_stub -lSceKernelThreadMgr_stub -lSceIofilemgr_stub -lSceProcessmgr_stub \
-lSceSysmem_stub -lSceRtc_stub -lSceKernelModulemgr_stub -lSceNet_stub -lSceNetCtl_stub \
-lSceSysmodule_stub -Wl,--end-group")

set(CMAKE_C_STANDARD_LIBRARIES   "${VITA_SYSTEM_LIBRARIES}" CACHE STRING "c link libraries")
set(CMAKE_CXX_STANDARD_LIBRARIES "${VITA_SYSTEM_LIBRARIES}" CACHE STRING "c++ link libraries")

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Vita packaging flags (unsafe + extended memory mode ATTRIBUTE2=12)
set(VITA_MAKE_FSELF_FLAGS "-a 0x2800000000000001" CACHE STRING "" FORCE)
set(VITA_MKSFOEX_FLAGS "-d ATTRIBUTE2=12" CACHE STRING "" FORCE)
