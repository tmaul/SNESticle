//
// PSP Media Engine audio: runs the SNES sound mixer (SNSpcDspMixFull) on the PSP's second CPU.
//
// The main CPU emulates in MODE_ACCURATEDETERMINISTIC, where the game only sees the envelope-only
// silent mixer, so the full mixer is a pure output stage. Each frame the main CPU hands the Media
// Engine the frame's DSP register writes (with their cycle times) and the SPC RAM pages that
// changed; the Media Engine replays them on its own copy of the DSP and mixes the frame while the
// main CPU emulates the next one. Its output is one frame behind and bit-identical to mixing on
// the main CPU.
//
// The Media Engine is started with mcidclan's libmecore (MIT licence). When it cannot be started,
// or is switched off, the same replay runs on the main CPU.
//

#ifndef _PSPME_H
#define _PSPME_H

#include "types.h"

class SnesSystem;
class CMixBuffer;
struct SnesStateT;

// Connects to the emulator; call once. bUseMe: try to start the Media Engine.
void	PspMeAudioInit(SnesSystem *pSnes, Bool bUseMe);
void	PspMeAudioShutdown();

// Switches between the Media Engine and the main CPU (starting the Media Engine if needed).
// Returns whether the Media Engine is now in use.
Bool	PspMeAudioSetUseMe(Bool bUseMe);
Bool	PspMeAudioUsingMe();

// After every ExecuteFrame (which must get a NULL mix buffer and MODE_ACCURATEDETERMINISTIC):
// outputs the previous frame's samples (Media Engine) or this frame's (main CPU) to pOut, and
// starts mixing nSamples for this frame.
void	PspMeAudioFrame(CMixBuffer *pOut, Int32 nSamples);

// Waits for the frame being mixed and outputs it (pOut may be NULL to drop it).
void	PspMeAudioFinish(CMixBuffer *pOut);

// After SnesSystem::Reset(): the mixer is reset too.
void	PspMeAudioReset();

// After SnesSystem::RestoreState(): the mixer takes the state's DSP registers and voices.
void	PspMeAudioRestore(const SnesStateT *pState);

// After SnesSystem::SaveState(): puts the mixer's voices into the state (the main CPU's own
// full mixer is idle in this mode, so its copy would be stale).
void	PspMeAudioPatchState(SnesStateT *pState);

//
// Color math on the Media Engine: while it mixes the sound, the Media Engine also does the color
// math of the lines that need it (SNPPUBlendMathLine), as the PPU hands them over during the frame.
//

union SNMaskT;

// On by default; when off (or when the Media Engine is not in use) the main CPU does it.
void	PspMeBlendSetEnabled(Bool bEnable);
Bool	PspMeBlendUsingMe();

// Hands over a line (see ISNPPUPaletteLineSink::MathLine); FALSE if the Media Engine cannot take it.
Bool	PspMeBlendLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pHalf,
			const SNMaskT *pColorMask, Uint32 uFixed32, Bool bAddSub, Uint32 uIntensity, Uint32 uPaletteSerial);

// Waits until every line handed over is in memory (before the GPU reads the frame, and before the
// next frame).
void	PspMeBlendFinish();

#endif
