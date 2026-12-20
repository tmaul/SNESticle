//
// PSP Media Engine audio (see pspme.h).
//
// The Media Engine is started with libmecore by mcidclan
// (https://github.com/mcidclan/psp-media-engine-custom-core, MIT licence): its kernel helper
// module and its reset handler, which loads our code onto the Media Engine. Sony's Media Engine
// firmware is not used, so none of libmecore's firmware function tables are needed.
//
// Cache rules: the Media Engine's data cache is not coherent with the main CPU's.
//  - Data only the main CPU writes (the job, the write logs, the SPC RAM copy) is written back by
//    the main CPU before a job is handed over; the Media Engine invalidates its cache when it
//    starts a job.
//  - Data only the Media Engine writes (its DSP and mixer, the result) sits in whole cache lines of
//    its own; the Media Engine writes it back when it finishes a job, and the main CPU invalidates
//    the result before reading it.
//  - The handshake words are uncached.
//

#include <string.h>
#include <pspkernel.h>
#include "types.h"
#include "mixbuffer.h"
#include "snes.h"
#include "snstate.h"
#include "pspme.h"

#if PSP_HAVE_MECORE
#include <me-core-mapper/me-core.h>
#endif

#define ME_ALIGN			__attribute__((aligned(64)))
#define ME_MAXWRITES		8192		// DSP writes in one frame (the SPC can't make more than ~3000)
#define ME_MAXSAMPLES		1024		// samples in one frame (32000/50 plus the frontend's nudging)
#define ME_ALIVE			0x4D454F4B
#define ME_TIMEOUT_US		200000

enum
{
	MECMD_RESET   = 1,		// reset the DSP and mixer first
	MECMD_RESTORE = 2,		// then load the DSP registers and voices from the job's state
	MECMD_SAVE    = 4,		// afterwards, copy the voices into the result's state
};

// written by the main CPU, read by whoever runs the job
struct MeJobT
{
	Uint32					uCmd;
	Int32					nSamples;
	Int32					nWrites;
	const SNQueueElementT	*pWrites;
	SNStateSPCDSPT			State;
} ME_ALIGN;

// written by whoever runs the job
struct MeResultT
{
	Int32					nSamples;
	Int16					Left[ME_MAXSAMPLES];
	Int16					Right[ME_MAXSAMPLES];
	SNStateSPCDSPT			State;
} ME_ALIGN;

static MeJobT		_Job;
static MeResultT	_Result;
static SNQueueElementT	_Log[2][ME_MAXWRITES] ME_ALIGN;
static Uint8		_Aram[SNSPC_MEM_SIZE] ME_ALIGN;		// the mixer's copy of SPC RAM

// receives the mixer's output
class CMeOut : public CMixBuffer
{
public:
	Int32	m_nSamples;

	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
	{
		*puSampleRate = 32000;
		*pnSampleBits = 16;
		*pnChannels   = 2;
	}
	virtual Int32 GetOutputSamples() {return m_nSamples;}
	virtual void OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
	{
		OutputSamplesStereo(pSamples, pSamples, nSamples);
	}
	virtual void OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
	{
		if (_Result.nSamples + nSamples > ME_MAXSAMPLES) nSamples = ME_MAXSAMPLES - _Result.nSamples;
		memcpy(&_Result.Left[_Result.nSamples], pLeft, nSamples * sizeof(Int16));
		memcpy(&_Result.Right[_Result.nSamples], pRight, nSamples * sizeof(Int16));
		_Result.nSamples += nSamples;
	}
	virtual void Flush() {}
};

// the mixer's own DSP: it replays the main DSP's writes
struct MeMixerT
{
	SNSpcDsp		Dsp;
	SNSpcDspMixFull	Mixer;
	CMeOut			Out;
} ME_ALIGN;

static MeMixerT		_Me;

// handshake: [0] jobs submitted, [1] jobs done, [2] ME_ALIVE once the Media Engine runs
#if PSP_HAVE_MECORE
meLibSetSharedUncached32(16);
#else
static volatile Uint32 meLibSharedMemory[16];
#endif
#define _uSubmitted	(meLibSharedMemory[0])
#define _uDone		(meLibSharedMemory[1])
#define _uAlive		(meLibSharedMemory[2])

static SnesSystem	*_pSnes;
static Int32		_iLog;				// log the main DSP is writing into
static Uint32		_uPendingCmd;		// commands for the next job
static Bool			_bMeStarted;		// the Media Engine runs our loop
static Bool			_bUseMe;			// jobs go to the Media Engine
static Bool			_bPending;			// a job is on the Media Engine
static Bool			_bPrxLoaded;
static volatile Bool _bWoke;			// the PSP came back from sleep (the Media Engine lost its code)

//
// runs one job (on the Media Engine, or on the main CPU)
//

static void _RunJob()
{
	SNSpcDsp *pDsp = &_Me.Dsp;
	Int32 nWrites = _Job.nWrites;
	Bool bFrameEnd = FALSE;
	Int32 i;

	if (_Job.uCmd & MECMD_RESET)
	{
		pDsp->Reset();
		_Me.Mixer.Reset();
	}
	if (_Job.uCmd & MECMD_RESTORE)
	{
		pDsp->RestoreState(&_Job.State);
		_Me.Mixer.RestoreState(&_Job.State);
	}

	// the frame's writes; its final Sync() mark comes after the mix, as in SnesSystem::ExecuteFrame
	if (nWrites > 0 && _Job.pWrites[nWrites - 1].uAddr == SNSPCDSP_LOG_FLUSH)
	{
		bFrameEnd = TRUE;
		nWrites--;
	}
	for (i = 0; i < nWrites; i++)
	{
		const SNQueueElementT *pWrite = &_Job.pWrites[i];
		if (pWrite->uAddr == SNSPCDSP_LOG_FLUSH)
		{
			pDsp->Sync();
		} else
		{
			while (!pDsp->EnqueueWrite(pWrite->uCycle, pWrite->uAddr, pWrite->uData)) pDsp->Sync();
		}
	}

	_Result.nSamples = 0;
	if (_Job.nSamples > 0)
	{
		_Me.Out.m_nSamples = _Job.nSamples;
		_Me.Mixer.Mix(&_Me.Out);
	}
	if (bFrameEnd) pDsp->Sync();

	if (_Job.uCmd & MECMD_SAVE) _Me.Mixer.SaveState(&_Result.State);
}

#if PSP_HAVE_MECORE

//
// Media Engine side: no system calls and no C library state from here
//

static __attribute__((noinline)) void _MeLoop()
{
	Uint32 uLast = _uSubmitted;

	_uAlive = ME_ALIVE;
	while (1)
	{
		Uint32 uJob = _uSubmitted;
		if (uJob != uLast)
		{
			meLibDcacheWritebackInvalidateAll();
			_RunJob();
			meLibDcacheWritebackInvalidateAll();
			uLast = uJob;
			meLibSync();
			_uDone = uJob;
		}
		meLibDelayPipeline();
	}
}

void meLibOnProcess()
{
	// the code is the main program's, compiled to reach small globals through $gp
	asm volatile("la $gp, _gp" ::: "memory");
	_MeLoop();
}

//
// main CPU side
//

static int _MeEventHandler(int iEvent)
{
	// resume from sleep: the Media Engine was powered down
	if (iEvent == 0x00010005) _bWoke = TRUE;
	return 0;
}

static int _MeResetKernel()
{
	// copies libmecore's handler to the Media Engine's reset vector and resets it
	meLibReset();
	return 0;
}

static Bool _MeBoot()
{
	if (!_bPrxLoaded)
	{
		if (meLibLoadPrx() < 0) return FALSE;
		if (kinit((void *)_MeEventHandler) < 0) return FALSE;
		_bPrxLoaded = TRUE;
	}

	_uAlive = 0;
	_uDone = _uSubmitted;
	sceKernelDcacheWritebackInvalidateAll();
	if (kcall(_MeResetKernel, 0) < 0) return FALSE;

	for (int i = 0; i < 100 && _uAlive != ME_ALIVE; i++) sceKernelDelayThread(1000);
	return _uAlive == ME_ALIVE;
}

#else

static Bool _MeBoot()
{
	return FALSE;
}

#endif

static void _MarkAllPagesDirty()
{
	memset(_pSnes->GetSpc()->DirtyPages, 1, sizeof(_pSnes->GetSpc()->DirtyPages));
}

// the Media Engine stopped answering, or the main CPU takes over: the mixer objects now belong to
// the main CPU, which must not use stale cache lines of them
static void _TakeBackFromMe()
{
	sceKernelDcacheInvalidateRange(&_Me, sizeof(_Me));
	sceKernelDcacheInvalidateRange(&_Result, sizeof(_Result));
}

static Bool _WaitMe()
{
	if (!_bPending) return TRUE;

	Uint32 uStart = sceKernelGetSystemTimeLow();
	while (_uDone != _uSubmitted)
	{
		if (sceKernelGetSystemTimeLow() - uStart > ME_TIMEOUT_US)
		{
			// lost (it should take about a millisecond): mix on the main CPU from now on. The
			// voices restart silent; the registers come from the main DSP.
			_bPending = FALSE;
			_bUseMe = FALSE;
			_bMeStarted = FALSE;
			_TakeBackFromMe();
			_uPendingCmd |= MECMD_RESET | MECMD_RESTORE;
			_pSnes->GetSpcDsp()->SaveState(&_Job.State);
			memset(_Job.State.m_Channels, 0, sizeof(_Job.State.m_Channels));
			_MarkAllPagesDirty();
			_Result.nSamples = 0;
			return FALSE;
		}
	}
	_bPending = FALSE;
	sceKernelDcacheInvalidateRange(&_Result, sizeof(_Result));
	return TRUE;
}

static void _OutputResult(CMixBuffer *pOut)
{
	if (pOut && _Result.nSamples > 0) pOut->OutputSamplesStereo(_Result.Left, _Result.Right, _Result.nSamples);
	_Result.nSamples = 0;
}

// fills in and runs (or submits) a job; the previous one must be finished
static void _StartJob(Int32 nSamples, Uint32 uCmd, Bool bWithFrame)
{
	SNSpcT *pSpc = _pSnes->GetSpc();
	SNSpcDsp *pDsp = _pSnes->GetSpcDsp();

	// SPC RAM pages written since the last job; pages 0, 1 and 0xFF are always sent (the I/O
	// ports, the stack and the IPL ROM area change without going through the dirty flags)
	pSpc->DirtyPages[0x00] = pSpc->DirtyPages[0x01] = pSpc->DirtyPages[0xFF] = 1;
	for (Int32 iPage = 0; iPage < (SNSPC_MEM_SIZE >> 8); iPage++)
	{
		if (pSpc->DirtyPages[iPage])
		{
			pSpc->DirtyPages[iPage] = 0;
			memcpy(&_Aram[iPage << 8], &pSpc->Mem[iPage << 8], 256);
			if (_bUseMe) sceKernelDcacheWritebackRange(&_Aram[iPage << 8], 256);
		}
	}

	_Job.uCmd = uCmd | _uPendingCmd;
	_uPendingCmd = 0;
	_Job.nSamples = nSamples > ME_MAXSAMPLES ? ME_MAXSAMPLES : nSamples;
	_Job.nWrites = 0;
	_Job.pWrites = _Log[_iLog];
	if (bWithFrame)
	{
		if (pDsp->GetWriteLogOverflow())
		{
			// cannot replay this frame exactly: take the registers as they are now
			_Job.uCmd |= MECMD_RESTORE;
			pDsp->SaveState(&_Job.State);
			// keep the voices (the mixer is idle; drop any stale cached copy of it first)
			if (_bUseMe) sceKernelDcacheInvalidateRange(&_Me, sizeof(_Me));
			_Me.Mixer.SaveState(&_Job.State);
		} else
		{
			_Job.nWrites = pDsp->GetWriteLogCount();
		}
		// the next frame logs into the other buffer
		_iLog ^= 1;
		pDsp->SetWriteLog(_Log[_iLog], ME_MAXWRITES);
	}

	if (_bUseMe)
	{
		// the main CPU may have written the result while the Media Engine was idle
		sceKernelDcacheWritebackInvalidateRange(&_Result, sizeof(_Result));
		if (_Job.nWrites > 0) sceKernelDcacheWritebackRange(_Job.pWrites, (_Job.nWrites * sizeof(SNQueueElementT) + 63) & ~63);
		sceKernelDcacheWritebackRange(&_Job, sizeof(_Job));
		_bPending = TRUE;
		_uSubmitted = _uSubmitted + 1;
	} else
	{
		_RunJob();
	}
}

void PspMeAudioInit(SnesSystem *pSnes, Bool bUseMe)
{
	_pSnes = pSnes;
	_iLog = 0;
	_pSnes->GetSpcDsp()->SetWriteLog(_Log[0], ME_MAXWRITES);
	_Me.Dsp.SetMem(_Aram);
	_Me.Dsp.SetMixer(0, &_Me.Mixer);
	_Me.Dsp.SetMixer(1, NULL);
	_Me.Mixer.SetDsp(&_Me.Dsp);
	_uPendingCmd = MECMD_RESET;
	_MarkAllPagesDirty();
	PspMeAudioSetUseMe(bUseMe);
}

void PspMeAudioShutdown()
{
	_WaitMe();
	_pSnes->GetSpcDsp()->SetWriteLog(NULL, 0);
}

Bool PspMeAudioSetUseMe(Bool bUseMe)
{
	if (bUseMe == _bUseMe) return _bUseMe;

	_WaitMe();
	if (bUseMe)
	{
		// hand the mixer to the Media Engine: it must see the main CPU's latest copy
		sceKernelDcacheWritebackInvalidateAll();
		if (!_bMeStarted) _bMeStarted = _MeBoot();
		_bUseMe = _bMeStarted;
	} else
	{
		_TakeBackFromMe();
		_bUseMe = FALSE;
	}
	return _bUseMe;
}

Bool PspMeAudioUsingMe()
{
	return _bUseMe;
}

void PspMeAudioFrame(CMixBuffer *pOut, Int32 nSamples)
{
	if (_bWoke && _bUseMe)
	{
		// after sleep the Media Engine starts again with the voices silent
		_bWoke = FALSE;
		_bPending = FALSE;
		_bMeStarted = _MeBoot();
		_bUseMe = _bMeStarted;
		if (!_bUseMe) _TakeBackFromMe();
		_uPendingCmd |= MECMD_RESET | MECMD_RESTORE;
		_pSnes->GetSpcDsp()->SaveState(&_Job.State);
		memset(_Job.State.m_Channels, 0, sizeof(_Job.State.m_Channels));
		_MarkAllPagesDirty();
	}

	// the previous frame's samples (on the Media Engine they are ready one frame later)
	_WaitMe();
	_OutputResult(pOut);

	_StartJob(nSamples, 0, TRUE);
	if (!_bUseMe) _OutputResult(pOut);
}

void PspMeAudioFinish(CMixBuffer *pOut)
{
	_WaitMe();
	_OutputResult(pOut);
}

void PspMeAudioReset()
{
	PspMeAudioFinish(NULL);
	_uPendingCmd = MECMD_RESET;
	_pSnes->GetSpcDsp()->ClearWriteLog();
	_MarkAllPagesDirty();
}

void PspMeAudioRestore(const SnesStateT *pState)
{
	PspMeAudioFinish(NULL);
	_uPendingCmd = MECMD_RESTORE;
	_Job.State = pState->SPCDSP;
	_pSnes->GetSpcDsp()->ClearWriteLog();
	_MarkAllPagesDirty();
}

void PspMeAudioPatchState(SnesStateT *pState)
{
	// let the mixer finish the last frame, then ask it for its voices
	_WaitMe();
	Uint32 uCmd = _uPendingCmd;
	_uPendingCmd = 0;
	if (uCmd & MECMD_RESTORE)
	{
		// not mixed since a restore: the voices are the ones waiting to be loaded
		memcpy(pState->SPCDSP.m_Channels, _Job.State.m_Channels, sizeof(pState->SPCDSP.m_Channels));
		_uPendingCmd = uCmd;
		return;
	}
	SNStateSPCDSPT Keep = _Job.State;
	Int32 nKeepSamples = _Result.nSamples;
	Int16 KeepLeft[ME_MAXSAMPLES], KeepRight[ME_MAXSAMPLES];
	memcpy(KeepLeft, _Result.Left, nKeepSamples * sizeof(Int16));
	memcpy(KeepRight, _Result.Right, nKeepSamples * sizeof(Int16));

	_StartJob(0, uCmd | MECMD_SAVE, FALSE);
	_WaitMe();
	memcpy(pState->SPCDSP.m_Channels, _Result.State.m_Channels, sizeof(pState->SPCDSP.m_Channels));

	// put back the frame's samples that were waiting to be output
	_Job.State = Keep;
	_Result.nSamples = nKeepSamples;
	memcpy(_Result.Left, KeepLeft, nKeepSamples * sizeof(Int16));
	memcpy(_Result.Right, KeepRight, nKeepSamples * sizeof(Int16));
}
