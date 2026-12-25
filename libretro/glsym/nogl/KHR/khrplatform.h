/* The types GL/glcorearb.h and GL/glext.h want of KHR/khrplatform.h, which
 * the iOS and tvOS SDKs do not have: see ../GL/gl.h */
#ifndef __khrplatform_h_
#define __khrplatform_h_

#include <stddef.h>
#include <stdint.h>

typedef int8_t    khronos_int8_t;
typedef uint8_t   khronos_uint8_t;
typedef int16_t   khronos_int16_t;
typedef uint16_t  khronos_uint16_t;
typedef int32_t   khronos_int32_t;
typedef uint32_t  khronos_uint32_t;
typedef int64_t   khronos_int64_t;
typedef uint64_t  khronos_uint64_t;
typedef float     khronos_float_t;
typedef ptrdiff_t khronos_intptr_t;
typedef ptrdiff_t khronos_ssize_t;
typedef size_t    khronos_uintptr_t;
typedef size_t    khronos_usize_t;

#endif
