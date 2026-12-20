//
// PSP sound: a ring buffer filled by the emulator and played by a thread on a
// 32 kHz hardware channel (the SNES output rate, so no resampling is needed).
//
// The ring buffer has one writer (the emulation thread) and one reader (the
// sound thread); the PSP has a single CPU core, so volatile indices are enough.
//

#include <string.h>
#include <pspkernel.h>
#include <pspaudio.h>
#include "pspsound.h"

#define RING_FRAMES		8192				// power of two, ~256ms
#define RING_MASK		(RING_FRAMES - 1)
#define CHUNK_FRAMES	512					// ~16ms per hardware output

static Uint32 _Ring[RING_FRAMES];			// packed stereo frames (left in the low half)
static volatile Uint32 _uWrite, _uRead;
static volatile Bool _bRunning, _bEnabled = TRUE;
static SceUID _ThreadId = -1;
static Bool _bHaveChannel;

static int _SoundThread(SceSize args, void *argp)
{
	static Uint32 _ALIGN(64) Chunk[2][CHUNK_FRAMES];
	Uint32 uLast = 0;
	int iBuffer = 0;

	while (_bRunning)
	{
		Uint32 *pOut = Chunk[iBuffer];
		Uint32 uAvail = _uWrite - _uRead;
		Uint32 i;

		if (!_bEnabled) uAvail = 0;
		if (uAvail > CHUNK_FRAMES) uAvail = CHUNK_FRAMES;

		for (i = 0; i < uAvail; i++) pOut[i] = _Ring[(_uRead + i) & RING_MASK];
		_uRead += uAvail;

		// underrun: hold the last sample (avoids a click) for the rest of the chunk
		if (uAvail > 0) uLast = pOut[uAvail - 1];
		if (!_bEnabled) uLast = 0;
		for (; i < CHUNK_FRAMES; i++) pOut[i] = uLast;

		sceKernelDcacheWritebackRange(pOut, sizeof(Chunk[0]));
		sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, pOut);
		iBuffer ^= 1;
	}
	return 0;
}

void PspSoundInit()
{
	_uWrite = _uRead = 0;
	_bHaveChannel = sceAudioSRCChReserve(CHUNK_FRAMES, PSPSOUND_RATE, 2) >= 0;
	if (!_bHaveChannel) return;

	_bRunning = TRUE;
	// higher priority than the emulation thread (lower number) so output never starves
	_ThreadId = sceKernelCreateThread("sound", _SoundThread, 0x12, 0x4000, PSP_THREAD_ATTR_USER, NULL);
	if (_ThreadId >= 0) sceKernelStartThread(_ThreadId, 0, NULL);
}

void PspSoundShutdown()
{
	if (_ThreadId >= 0)
	{
		_bRunning = FALSE;
		sceKernelWaitThreadEnd(_ThreadId, NULL);
		sceKernelDeleteThread(_ThreadId);
		_ThreadId = -1;
	}
	if (_bHaveChannel)
	{
		sceKernelDelayThread(50000);	// let the last chunk finish playing
		sceAudioSRCChRelease();
		_bHaveChannel = FALSE;
	}
}

Int32 PspSoundQueued()
{
	return (Int32)(_uWrite - _uRead);
}

void PspSoundFlush()
{
	_uWrite = _uRead;
}

void PspSoundSetEnabled(Bool bEnabled)
{
	_bEnabled = bEnabled;
}

static inline void _Push(Uint32 uFrame)
{
	// drop samples if the ring is full (emulation running ahead of playback)
	if (_uWrite - _uRead < RING_FRAMES)
	{
		_Ring[_uWrite & RING_MASK] = uFrame;
		_uWrite = _uWrite + 1;
	}
}

void CPspMixBuffer::GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
{
	*puSampleRate = PSPSOUND_RATE;
	*pnSampleBits = 16;
	*pnChannels   = 2;
}

void CPspMixBuffer::OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
{
	if (!_bEnabled) return;
	for (Int32 i = 0; i < nSamples; i++)
	{
		Uint32 uSample = (Uint16)pSamples[i];
		_Push(uSample | (uSample << 16));
	}
}

void CPspMixBuffer::OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
{
	if (!_bEnabled) return;
	for (Int32 i = 0; i < nSamples; i++)
	{
		_Push((Uint16)pLeft[i] | ((Uint32)(Uint16)pRight[i] << 16));
	}
}
