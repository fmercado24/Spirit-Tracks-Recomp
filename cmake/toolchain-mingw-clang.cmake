# The Windows build, cross-compiled on Linux / WSL: clang targeting x86_64-w64-mingw32,
# with the headers, C runtime and libstdc++ of Debian / Ubuntu's MinGW-w64 packages
# (sudo apt install mingw-w64). Used by tools/build_windows.sh.
#
# clang picks the "win32" thread-model GCC of those packages; since GCC 13 it has
# std::thread / std::mutex / std::condition_variable on Windows' own primitives, and
# needs no winpthread DLL.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(MINGW_TRIPLE x86_64-w64-mingw32)

find_program(ST_CLANG NAMES clang clang-21 REQUIRED)
find_program(ST_CLANGXX NAMES clang++ clang++-21 REQUIRED)
set(CMAKE_C_COMPILER ${ST_CLANG})
set(CMAKE_CXX_COMPILER ${ST_CLANGXX})
set(CMAKE_C_COMPILER_TARGET ${MINGW_TRIPLE})
set(CMAKE_CXX_COMPILER_TARGET ${MINGW_TRIPLE})

# LLVM's archiver next to clang; binutils' resource compiler (it preprocesses with
# the MinGW gcc), else LLVM's
get_filename_component(_st_clang_real ${ST_CLANG} REALPATH)
get_filename_component(_st_llvm_bin ${_st_clang_real} DIRECTORY)
find_program(CMAKE_AR NAMES llvm-ar ${MINGW_TRIPLE}-ar HINTS ${_st_llvm_bin} REQUIRED)
find_program(CMAKE_RANLIB NAMES llvm-ranlib ${MINGW_TRIPLE}-ranlib HINTS ${_st_llvm_bin} REQUIRED)
find_program(CMAKE_RC_COMPILER NAMES ${MINGW_TRIPLE}-windres llvm-windres HINTS ${_st_llvm_bin} REQUIRED)

# lld links the ~100 MB executable much faster than binutils' ld; either works
find_program(ST_LLD NAMES ld.lld HINTS ${_st_llvm_bin})
if(ST_LLD)
  set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
  set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
  set(CMAKE_MODULE_LINKER_FLAGS_INIT "-fuse-ld=lld")
endif()

# libraries and headers only from the MinGW sysroot, programs from the host
set(CMAKE_FIND_ROOT_PATH /usr/${MINGW_TRIPLE})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
