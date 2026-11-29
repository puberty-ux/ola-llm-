/* Force-included into every llama.cpp/ggml source file and into the app.
 * Holds small fixes for things the PS4's libc headers lack. Grows as the build finds gaps. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <sys/types.h>

/* ggml uses alloca() on FreeBSD without <alloca.h>. */
#ifndef alloca
#define alloca __builtin_alloca
#endif

#ifdef __cplusplus
}
#endif
