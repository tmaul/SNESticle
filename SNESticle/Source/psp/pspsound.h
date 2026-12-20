//
// PSP sound: a ring buffer filled by the emulator and played by a thread on a
// 32 kHz hardware channel (the SNES output rate, so no resampling is needed).
//

#ifndef _PSPSOUND_H
#define _PSPSOUND_H

#include "types.h"
#include "mixbuffer.h"

#define PSPSOUND_RATE	32000

void	PspSoundInit();
void	PspSoundShutdown();

// stereo sample frames waiting to be played
Int32	PspSoundQueued();

// drops everything queued (e.g. after the menu, to avoid a burst of stale audio)
void	PspSoundFlush();

void	PspSoundSetEnabled(Bool bEnabled);

// mix buffer handed to the emulator; it writes straight into the ring buffer
class CPspMixBuffer : public CMixBuffer
{
public:
	Int32	m_nFrameSamples;

	CPspMixBuffer() : m_nFrameSamples(0) {}

	virtual void	GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels);
	virtual Int32	GetOutputSamples() {return m_nFrameSamples;}
	virtual void	OutputSamplesMono(Int16 *pSamples, Int32 nSamples);
	virtual void	OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples);
};

#endif
