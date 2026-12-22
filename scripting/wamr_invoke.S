// One file for every arch, so each slice of a universal build picks its shim.
// WAMR leaves the shim visible, which a shared library we are in would export.
#ifdef BH_PLATFORM_DARWIN
.private_extern _invokeNative
#else
.hidden invokeNative
#endif
#if defined(__aarch64__)
#include "invokeNative_aarch64_simd.s"
#elif defined(__arm__)
#include "invokeNative_arm.s"
#else
#include "invokeNative_em64_simd.s"
#endif
