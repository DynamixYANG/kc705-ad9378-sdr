/* Minimal stand-in for no-OS no_os_util.h: the Talise API only needs the 64-bit divides. */
#ifndef NO_OS_UTIL_H_
#define NO_OS_UTIL_H_
#include <stdint.h>
static inline uint64_t no_os_div_u64(uint64_t dividend, uint32_t divisor) { return dividend / divisor; }
static inline int64_t no_os_div_s64(int64_t dividend, int32_t divisor) { return dividend / divisor; }
#endif
