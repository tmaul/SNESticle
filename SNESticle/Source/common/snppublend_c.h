
#ifndef _SNPPUBLEND_C_H
#define _SNPPUBLEND_C_H


#include "snppublend.h"

// Receives the lines whose output is a plain lookup of the main screen's 8-bit pixels in a
// 256-entry palette (no color math, no color window, nothing halved), so that a GPU can do the
// lookup instead (the PSP frontend). uPaletteSerial changes whenever the palette may have
// changed. Returns TRUE if it takes the line: the blender then leaves that surface line alone.
class ISNPPUPaletteLineSink
{
public:
	virtual Bool PaletteLine(Int32 iSurfaceLine, const Uint8 *pIndex8, const Uint32 *pPalette32, Uint32 uPaletteSerial) = 0;
};

class SNPPUBlendC : public ISNPPUBlend
{
	static ISNPPUPaletteLineSink	*m_pLineSink;
	static Uint32					m_uPaletteSerial;

public:
	// NULL (the default) renders every line on the CPU
	static void SetPaletteLineSink(ISNPPUPaletteLineSink *pSink) {m_pLineSink = pSink;}

    virtual void Begin(class CRenderSurface *pTarget);
    virtual void Exec(SNPPUBlendInfoT *pInfo, Int32 iLine, Uint32 uFixedColor32, SNMaskT *pColorMask, Bool bAddSub, Uint32 uIntensity);
    virtual void Clear(SNPPUBlendInfoT *pInfo, Int32 iLine);
    virtual void End();
    virtual void UpdatePalette(SNPPUBlendInfoT *pInfo, Uint16 *pCGRam, Uint32 uIntensity);
    virtual void UpdatePaletteEntry(SNPPUBlendInfoT *pInfo, Uint32 uAddr, Uint32 uData, Uint32 uIntensity);
};



#endif
