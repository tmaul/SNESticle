/*
	types.h (portable)

	Standard data type definitions for builds that do not target one of the
	original platforms (Win32/PS2/DC). Uses <stdint.h>, so it works with GCC,
	Clang and MSVC on any 32- or 64-bit little-endian CPU.
*/

#ifndef _TYPES_H
#define _TYPES_H

#include <assert.h>
#include <stdint.h>
#include "gepdefs.h"

#ifndef ASSERT
#define ASSERT assert
#endif

#ifndef FALSE
#define FALSE 0
#endif

#ifndef TRUE
#define TRUE  (!FALSE)
#endif

typedef uint8_t			Uint8;
typedef int8_t			Int8;
typedef uint16_t		Uint16;
typedef int16_t			Int16;
// int rather than int32_t: some C libraries (newlib on the PSP and other MIPS
// targets) define int32_t as long, and the code base assumes Int32 == int
typedef unsigned int	Uint32;
typedef int				Int32;
typedef uint64_t		Uint64;
typedef int64_t			Int64;
typedef char			Char;
typedef unsigned char	Bool;
typedef float			Float32;
typedef double			Float64;

#if defined(_MSC_VER)
#define _ALIGN(__Align)	
#define _INLINE			__inline
#else
#define _ALIGN(__Align)	__attribute__((aligned(__Align)))
#define _INLINE			inline
#endif

#endif
