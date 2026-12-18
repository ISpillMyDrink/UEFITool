/* Builds the vendored XZ decoder in single-threaded mode.
   The threaded decoder would need the 7-Zip thread pool on every platform. */

#define Z7_ST

#include "XzDec.c"
