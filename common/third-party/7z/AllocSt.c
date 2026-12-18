/* Builds the vendored allocator with the POSIX declarations it needs.
   Strict C modes hide posix_memalign() unless this feature macro is set. */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "Alloc.c"
