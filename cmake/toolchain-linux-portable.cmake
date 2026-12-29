# The Linux release build (tools/build_linux.sh): clang against the sysroot of Ubuntu
# 22.04 (glibc 2.35, GCC 12's libstdc++) that tools/fetch_linux_sysroot.sh unpacks, so the
# program runs on that and on every newer Linux, whatever the building system has.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(ST_TRIPLE x86_64-linux-gnu)

get_filename_component(ST_SYSROOT "${CMAKE_CURRENT_LIST_DIR}/../build/sysroot-jammy" ABSOLUTE)
if(NOT EXISTS "${ST_SYSROOT}/.complete")
  message(FATAL_ERROR "no sysroot in ${ST_SYSROOT}: run tools/fetch_linux_sysroot.sh")
endif()
set(CMAKE_SYSROOT ${ST_SYSROOT})

find_program(ST_CLANG NAMES clang clang-21 REQUIRED)
find_program(ST_CLANGXX NAMES clang++ clang++-21 REQUIRED)
set(CMAKE_C_COMPILER ${ST_CLANG})
set(CMAKE_CXX_COMPILER ${ST_CLANGXX})
set(CMAKE_C_COMPILER_TARGET ${ST_TRIPLE})
set(CMAKE_CXX_COMPILER_TARGET ${ST_TRIPLE})

get_filename_component(_st_clang_real ${ST_CLANG} REALPATH)
get_filename_component(_st_llvm_bin ${_st_clang_real} DIRECTORY)
find_program(CMAKE_AR NAMES llvm-ar ar HINTS ${_st_llvm_bin} REQUIRED)
find_program(CMAKE_RANLIB NAMES llvm-ranlib ranlib HINTS ${_st_llvm_bin} REQUIRED)
find_program(ST_LLD NAMES ld.lld HINTS ${_st_llvm_bin})
if(ST_LLD)
  set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
  set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
  set(CMAKE_MODULE_LINKER_FLAGS_INIT "-fuse-ld=lld")
endif()

# libraries, headers and pkg-config files only from the sysroot; programs (wayland-scanner)
# from the host
set(CMAKE_FIND_ROOT_PATH ${ST_SYSROOT})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(ENV{PKG_CONFIG_SYSROOT_DIR} ${ST_SYSROOT})
set(ENV{PKG_CONFIG_LIBDIR} "${ST_SYSROOT}/usr/lib/${ST_TRIPLE}/pkgconfig:${ST_SYSROOT}/usr/share/pkgconfig:${ST_SYSROOT}/usr/lib/pkgconfig")
