/*
	profctr.h (portable)

	Profiling counters. The portable build has no hardware counters; the
	profiler (PROF_ENABLED) is normally compiled out.
*/

#ifndef _PROFCTR_H
#define _PROFCTR_H

#ifdef __cplusplus
extern "C" {
#endif

static _INLINE void ProfCtrInit() {}
static _INLINE void ProfCtrShutdown() {}
static _INLINE void ProfCtrReset() {}
static _INLINE Uint32 ProfCtrGetCycle() {return 0;}
static _INLINE Uint32 ProfCtrGetCounter0() {return 0;}
static _INLINE Uint32 ProfCtrGetCounter1() {return 0;}

#define PROFCTR_CYCLEMULTIPLY 1

#ifdef __cplusplus
}
#endif

#endif
