# CMake toolchain for building llama.cpp's static libraries with the OpenOrbis PS4 toolchain.
# Only static libraries are built here; the app is linked by brain/Makefile with ld.lld.

set(CMAKE_SYSTEM_NAME FreeBSD)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(OO "$ENV{OO_PS4_TOOLCHAIN}")
if(NOT OO)
    message(FATAL_ERROR "OO_PS4_TOOLCHAIN is not set")
endif()

set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_ASM_COMPILER clang)
set(PS4_TRIPLE x86_64-pc-freebsd12-elf)
set(CMAKE_C_COMPILER_TARGET ${PS4_TRIPLE})
set(CMAKE_CXX_COMPILER_TARGET ${PS4_TRIPLE})

# Nothing is linked during configure checks: there is no way to run PS4 binaries here.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Jaguar: SSE4.2, AVX, F16C. No AVX2, no FMA (same as PS4LM's working build).
# -nostdlibinc keeps clang's own intrinsic headers (immintrin.h) but drops the host's libc headers.
set(PS4_COMMON "-fPIC -funwind-tables -march=btver2 -mtune=btver2 -nostdlibinc -isystem ${OO}/include -D__PS4__=1 -D__ORBIS__=1 -D_BSD_SOURCE -D_DEFAULT_SOURCE -D_GNU_SOURCE -DMA_NO_DEVICE_IO -DMA_NO_RUNTIME_LINKING -isystem ${CMAKE_CURRENT_LIST_DIR}/../compat_include -include ${CMAKE_CURRENT_LIST_DIR}/../source/ps4_compat.h")
set(CMAKE_C_FLAGS_INIT   "${PS4_COMMON}")
set(CMAKE_CXX_FLAGS_INIT "-nostdinc++ -isystem ${OO}/include/c++/v1 ${PS4_COMMON} -fexceptions -fcxx-exceptions")

set(CMAKE_FIND_ROOT_PATH ${OO})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# Threads come from Sony's libkernel (pthread API); tell CMake not to probe for them.
set(CMAKE_THREAD_LIBS_INIT "")
set(CMAKE_HAVE_THREADS_LIBRARY 1)
set(CMAKE_USE_PTHREADS_INIT 1)
set(Threads_FOUND TRUE)
set(THREADS_PREFER_PTHREAD_FLAG OFF)
