/* Stand-in for FreeBSD's <pthread_np.h>, which the PS4's headers don't have.
 * ggml includes it on FreeBSD targets; nothing it needs from it is used on the PS4. */
#pragma once
#include <pthread.h>
