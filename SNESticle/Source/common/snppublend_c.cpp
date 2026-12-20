
#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "prof.h"
#include "snmask.h"
#include "rendersurface.h"
#include "snppurender.h"
#include "snppublend_c.h"
#include "snppucolor.h"


extern SnesChrLookupT _SnesPPU_PlaneLookup[2];


// converts a color at full brightness: the master brightness is applied to finished lines
static Uint32 _ConvertColor16to32(SnesColor16T uColor16, PixelFormatT *pFormat, Uint32 uShift)
{
	Uint32 uColor32;
	Uint32 uR, uG, uB;
	Uint32 uA = 0;

	// lookup color
	uColor32 = SNPPUColorConvert15to32(uColor16);

	uR = ((uColor32 >>  0) & 0xFF);
	uG = ((uColor32 >>  8) & 0xFF);
	uB = ((uColor32 >>  16) & 0xFF);

	// convert snes16->generic32
	if (uShift==2)
	{
		uR>>=1;
		uG>>=1;
		uB>>=1;
	}
	uColor32 =  uR <<  (pFormat->uRedShift);
	uColor32|=  uG <<  (pFormat->uGreenShift);
	uColor32|=  uB <<  (pFormat->uBlueShift);
	uColor32|=  uA <<  (pFormat->uAlphaShift);
	return uColor32;
}





//
//
//

static void _Color8to32(Uint32 *pDest32, Uint8 *pSrc8, Uint32 *pPal32, Int32 nPixels, SNMaskT *pColorMask, SNMaskT *pHalfColorMask)
{
	// common case: every pixel enabled and none halved -> straight lookup in the full color palette
	if ((pColorMask->uMask64[0] & pColorMask->uMask64[1] & pColorMask->uMask64[2] & pColorMask->uMask64[3]) == ~(Uint64)0 &&
		(pHalfColorMask->uMask64[0] | pHalfColorMask->uMask64[1] | pHalfColorMask->uMask64[2] | pHalfColorMask->uMask64[3]) == 0)
	{
		const Uint32 * __restrict pFull = pPal32 + 0x200;
		Int32 i;
		for (i = 0; i + 4 <= nPixels; i += 4)
		{
			Uint32 c0 = pFull[pSrc8[i + 0]];
			Uint32 c1 = pFull[pSrc8[i + 1]];
			Uint32 c2 = pFull[pSrc8[i + 2]];
			Uint32 c3 = pFull[pSrc8[i + 3]];
			pDest32[i + 0] = c0;
			pDest32[i + 1] = c1;
			pDest32[i + 2] = c2;
			pDest32[i + 3] = c3;
		}
		for (; i < nPixels; i++)
		{
			pDest32[i] = pFull[pSrc8[i]];
		}
		return;
	}

	Uint8 *pColorMask8 = pColorMask->uMask8;
	Uint8 *pHalfColorMask8 = pHalfColorMask->uMask8;
//	SnesChrLookup64T *pLookup64 = (SnesChrLookup64T *)&_SnesPPU_PlaneLookup[1];

	while (nPixels > 0)
	{
		Uint32 uSrc0, uSrc1, uSrc2, uSrc3;
		Uint32 uPixel0, uPixel1, uPixel2, uPixel3;
		Uint8 uMask, uAddSub;

		uMask = pColorMask8[0];
		uAddSub = pHalfColorMask8[0];

		uSrc0  = pSrc8[0] | ((uMask&1)<<9) | ((uAddSub&1)<<8);
		uSrc1  = pSrc8[1] | ((uMask&2)<<8) | ((uAddSub&2)<<7);
		uSrc2  = pSrc8[2] | ((uMask&4)<<7) | ((uAddSub&4)<<6);
		uSrc3  = pSrc8[3] | ((uMask&8)<<6) | ((uAddSub&8)<<5);

		uPixel0 = pPal32[uSrc0];
		uPixel1 = pPal32[uSrc1];
		uPixel2 = pPal32[uSrc2];
		uPixel3 = pPal32[uSrc3];

		pDest32[0] = uPixel0;
		pDest32[1] = uPixel1;
		pDest32[2] = uPixel2;
		pDest32[3] = uPixel3;

		uSrc0  = pSrc8[4] | ((uMask&0x10)<<5)| ((uAddSub&0x10)<<4);
		uSrc1  = pSrc8[5] | ((uMask&0x20)<<4)| ((uAddSub&0x20)<<3);
		uSrc2  = pSrc8[6] | ((uMask&0x40)<<3)| ((uAddSub&0x40)<<2);
		uSrc3  = pSrc8[7] | ((uMask&0x80)<<2)| ((uAddSub&0x80)<<1);

		uPixel0 = pPal32[uSrc0];
		uPixel1 = pPal32[uSrc1];
		uPixel2 = pPal32[uSrc2];
		uPixel3 = pPal32[uSrc3];

		pDest32[4] = uPixel0;
		pDest32[5] = uPixel1;
		pDest32[6] = uPixel2;
		pDest32[7] = uPixel3;

		pSrc8+=8;
		pDest32+=8;
		nPixels-=8;
		pColorMask8++;
		pHalfColorMask8++;
	}
}


// Saturating per-channel add/subtract of 32-bit pixels, four 8-bit channels at a
// time in plain integer arithmetic (SWAR), so that it is fast on any cpu.
#define SWAR_H 0x80808080u
#define SWAR_L 0x7F7F7F7Fu

static _INLINE Uint32 _SwarAddSat(Uint32 a, Uint32 b)
{
	Uint32 s  = (a & SWAR_L) + (b & SWAR_L);			// add the low 7 bits of every channel
	Uint32 ov = ((a & b) | ((a | b) & s)) & SWAR_H;	// carry out of bit 7 of every channel
	Uint32 r  = s ^ ((a ^ b) & SWAR_H);				// wrapped sum
	return r | ((ov << 1) - (ov >> 7));				// saturate overflowed channels to 0xFF
}

static _INLINE Uint32 _SwarSubSat(Uint32 a, Uint32 b)
{
	Uint32 r  = ((a | SWAR_H) - (b & SWAR_L)) ^ ((a ^ ~b) & SWAR_H);	// wrapped difference
	Uint32 bo = ((~a & b) | (~(a ^ b) & r)) & SWAR_H;				// borrow out of bit 7
	return r & ~((bo << 1) - (bo >> 7));								// clamp underflowed channels to 0
}

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define SNPPUBLEND_SSE2 1
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define SNPPUBLEND_NEON 1
#endif

static void _ColorAdd(Uint32 * __restrict pDest, const Uint32 * __restrict pMain, const Uint32 * __restrict pSub, Uint32 nPixels)
{
	Uint32 i = 0;
#if defined(SNPPUBLEND_SSE2)
	for (; i + 4 <= nPixels; i += 4)
	{
		__m128i a = _mm_loadu_si128((const __m128i *)(pMain + i));
		__m128i b = _mm_loadu_si128((const __m128i *)(pSub + i));
		_mm_storeu_si128((__m128i *)(pDest + i), _mm_adds_epu8(a, b));
	}
#elif defined(SNPPUBLEND_NEON)
	for (; i + 4 <= nPixels; i += 4)
	{
		uint8x16_t a = vld1q_u8((const uint8_t *)(pMain + i));
		uint8x16_t b = vld1q_u8((const uint8_t *)(pSub + i));
		vst1q_u8((uint8_t *)(pDest + i), vqaddq_u8(a, b));
	}
#endif
	for (; i < nPixels; i++)
	{
		pDest[i] = _SwarAddSat(pMain[i], pSub[i]);
	}
}

static void _ColorSub(Uint32 * __restrict pDest, const Uint32 * __restrict pMain, const Uint32 * __restrict pSub, Uint32 nPixels)
{
	Uint32 i = 0;
#if defined(SNPPUBLEND_SSE2)
	for (; i + 4 <= nPixels; i += 4)
	{
		__m128i a = _mm_loadu_si128((const __m128i *)(pMain + i));
		__m128i b = _mm_loadu_si128((const __m128i *)(pSub + i));
		_mm_storeu_si128((__m128i *)(pDest + i), _mm_subs_epu8(a, b));
	}
#elif defined(SNPPUBLEND_NEON)
	for (; i + 4 <= nPixels; i += 4)
	{
		uint8x16_t a = vld1q_u8((const uint8_t *)(pMain + i));
		uint8x16_t b = vld1q_u8((const uint8_t *)(pSub + i));
		vst1q_u8((uint8_t *)(pDest + i), vqsubq_u8(a, b));
	}
#endif
	for (; i < nPixels; i++)
	{
		pDest[i] = _SwarSubSat(pMain[i], pSub[i]);
	}
}




static Bool _MaskIsZero(const SNMaskT *pMask)
{
	return (pMask->uMask64[0] | pMask->uMask64[1] | pMask->uMask64[2] | pMask->uMask64[3]) == 0;
}

// TRUE if every byte is zero
static Bool _BytesAreZero(const Uint8 *pData, Int32 nBytes)
{
	Uint32 uOr = 0;
	Int32 i = 0;
	for (; i + 4 <= nBytes; i += 4)
	{
		Uint32 uWord;
		memcpy(&uWord, pData + i, 4);	// a 4-byte load without breaking the aliasing rules
		uOr |= uWord;
	}
	for (; i < nBytes; i++) uOr |= pData[i];
	return uOr == 0;
}

void SNPPUApplyBrightness(Uint32 *pLine, Int32 nPixels, Uint32 uIntensity)
{
	Int32 i;

	if (uIntensity == 0)
	{
		memset(pLine, 0, nPixels * sizeof(Uint32));
		return;
	}
	for (i = 0; i < nPixels; i++)
	{
		pLine[i] = SNPPUBrightness32(pLine[i], uIntensity);
	}
}

static _INLINE Bool _MaskIsFull(const SNMaskT *pMask)
{
	return (pMask->uMask64[0] & pMask->uMask64[1] & pMask->uMask64[2] & pMask->uMask64[3]) == ~(Uint64)0;
}

// The pixels of a color math line, as _Color8to32 looks them up with the masks: the main pixel is
// black where the main screen is masked, the sub pixel is black where there is no color math and
// the fixed color where the sub screen is transparent (index 0), and both are halved where the
// half mask is set (a transparent sub pixel then takes the halved backdrop color, as before).
static _INLINE Uint32 _MathMainPixel(Uint32 uIndex, Uint32 bMain, Uint32 bHalf, const Uint32 *pFull, const Uint32 *pHalf)
{
	Uint32 uColor = bHalf ? pHalf[uIndex] : pFull[uIndex];
	return bMain ? uColor : 0;
}

static _INLINE Uint32 _MathSubPixel(Uint32 uIndex, Uint32 bMath, Uint32 bHalf, const Uint32 *pFull, const Uint32 *pHalf, Uint32 uFixed32)
{
	Uint32 uColor = bHalf ? pHalf[uIndex] : (uIndex ? pFull[uIndex] : uFixed32);
	return bMath ? uColor : 0;
}

#if defined(SNPPUBLEND_SSE2) || defined(SNPPUBLEND_NEON)

void SNPPUBlendMathLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pHalf,
	const SNMaskT *pColorMask, Uint32 uFixed32, Bool bAddSub)
{
	Uint32 Main32[256] _ALIGN(16);
	Uint32 Sub32[256] _ALIGN(16);
	Int32 i, j;

	// look the pixels up, then add or subtract them with vector instructions
	for (i = 0; i < 256; i += 8)
	{
		Uint32 uMain = pColorMask[0].uMask8[i >> 3];
		Uint32 uMath = pColorMask[1].uMask8[i >> 3];
		Uint32 uHalf = pColorMask[2].uMask8[i >> 3];
		for (j = 0; j < 8; j++)
		{
			Main32[i + j] = _MathMainPixel(pMain8[i + j], (uMain >> j) & 1, (uHalf >> j) & 1, pFull, pHalf);
			Sub32[i + j]  = _MathSubPixel(pSub8[i + j], (uMath >> j) & 1, (uHalf >> j) & 1, pFull, pHalf, uFixed32);
		}
	}
	if (bAddSub)
	{
		_ColorSub(pOut, Main32, Sub32, 256);
	} else
	{
		_ColorAdd(pOut, Main32, Sub32, 256);
	}
}

#else

// one pass, adding with plain integer arithmetic (SWAR); bSub is a constant once inlined
static _INLINE void _MathLineSwar(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pHalf,
	const SNMaskT *pColorMask, Uint32 uFixed32, Bool bSimple, Bool bSub)
{
	Int32 i, j;

	for (i = 0; i < 256; i += 8)
	{
		Uint32 uMain = pColorMask[0].uMask8[i >> 3];
		Uint32 uMath = pColorMask[1].uMask8[i >> 3];
		Uint32 uHalf = pColorMask[2].uMask8[i >> 3];
		for (j = 0; j < 8; j++)
		{
			Uint32 uMain32, uSub32;
			if (bSimple)
			{
				// every main pixel shown and none halved (nearly every line)
				Uint32 uSub8 = pSub8[i + j];
				uMain32 = pFull[pMain8[i + j]];
				uSub32  = uSub8 ? pFull[uSub8] : uFixed32;
				if (!((uMath >> j) & 1)) uSub32 = 0;
			} else
			{
				uMain32 = _MathMainPixel(pMain8[i + j], (uMain >> j) & 1, (uHalf >> j) & 1, pFull, pHalf);
				uSub32  = _MathSubPixel(pSub8[i + j], (uMath >> j) & 1, (uHalf >> j) & 1, pFull, pHalf, uFixed32);
			}
			pOut[i + j] = bSub ? _SwarSubSat(uMain32, uSub32) : _SwarAddSat(uMain32, uSub32);
		}
	}
}

void SNPPUBlendMathLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pHalf,
	const SNMaskT *pColorMask, Uint32 uFixed32, Bool bAddSub)
{
	Bool bSimple = _MaskIsFull(&pColorMask[0]) && _MaskIsZero(&pColorMask[2]);

	if (bSimple)
	{
		if (bAddSub) _MathLineSwar(pOut, pMain8, pSub8, pFull, pHalf, pColorMask, uFixed32, TRUE, TRUE);
		else         _MathLineSwar(pOut, pMain8, pSub8, pFull, pHalf, pColorMask, uFixed32, TRUE, FALSE);
	} else
	{
		if (bAddSub) _MathLineSwar(pOut, pMain8, pSub8, pFull, pHalf, pColorMask, uFixed32, FALSE, TRUE);
		else         _MathLineSwar(pOut, pMain8, pSub8, pFull, pHalf, pColorMask, uFixed32, FALSE, FALSE);
	}
}

#endif

static void _ClearLine32(Uint32 *pPixels, Int32 nPixels, Uint32 uColor, Uint32 uBGMask)
{
	while (nPixels > 0)
	{
		pPixels[0] = uColor;

		pPixels++;
		nPixels--;
	}

}


ISNPPUPaletteLineSink	*SNPPUBlendC::m_pLineSink;
Uint32					SNPPUBlendC::m_uPaletteSerial;

void SNPPUBlendC::Begin(CRenderSurface *pTarget)
{
    m_pTarget = pTarget;
}

void SNPPUBlendC::End()
{
    m_pTarget = NULL;
}


void SNPPUBlendC::UpdatePalette(SNPPUBlendInfoT *pInfo, Uint16 *pCGRam, Uint32 uIntensity)
{
	if (m_pTarget)
	{
		PROF_ENTER("UpdatePalette");
		Int32 iEntry;
		PixelFormatT *pPixelFormat;
        PaletteT *pPal = pInfo->Pal;

		// the palette is kept at full brightness: Exec applies the master brightness (uIntensity)
		// to each finished line, after color math, as the hardware does
		m_uPaletteSerial++;

		pPixelFormat = m_pTarget->GetFormat();
		for (iEntry=0; iEntry < 256; iEntry++)
		{
			// set palette entry
			pPal[0].Color32[iEntry] = 0;
			pPal[1].Color32[iEntry] = 0;
			pPal[2].Color32[iEntry] = _ConvertColor16to32(pCGRam[iEntry], pPixelFormat, 3);
			pPal[3].Color32[iEntry] = _ConvertColor16to32(pCGRam[iEntry], pPixelFormat, 2);
		}
		PROF_LEAVE("UpdatePalette");
	}
}

void SNPPUBlendC::UpdatePaletteEntry(SNPPUBlendInfoT *pInfo, Uint32 uAddr, Uint32 uData, Uint32 uIntensity)
{
	if (m_pTarget)
	{
		PROF_ENTER("UpdatePalette");
		PixelFormatT *pPixelFormat;
		PaletteT *pPal = pInfo->Pal;

		// full brightness, as in UpdatePalette
		m_uPaletteSerial++;

		pPixelFormat = m_pTarget->GetFormat();
		// set palette entry
		pPal[0].Color32[uAddr] = 0;
		pPal[1].Color32[uAddr] = 0;
		pPal[2].Color32[uAddr] = _ConvertColor16to32(uData, pPixelFormat, 3);
		pPal[3].Color32[uAddr] = _ConvertColor16to32(uData, pPixelFormat, 2);
		PROF_LEAVE("UpdatePalette");
	}
}



// returns a pointer to write a finished 32-bit line to: the surface itself when possible
static Uint32 *_GetOutputLine(CRenderSurface *pTarget, Int32 iLine, Uint32 *pScratch)
{
	if (pTarget->GetFormat()->uBitDepth == 32)
	{
		return (Uint32 *)pTarget->GetLinePtr(iLine - pTarget->GetLineOffset());	// NULL if off-surface
	}
	return pScratch;
}

void SNPPUBlendC::Exec(SNPPUBlendInfoT *pInfo, Int32 iLine, Uint32 uFixedColor16, SNMaskT *pColorMask, Bool bAddSub, Uint32 uIntensity)
{
	Uint32 *pOut = _GetOutputLine(m_pTarget, iLine, pInfo->uLine32);

	if (!pOut)
	{
		return;
	}

	// Is the sub screen empty (backdrop only) with no pixel halved? Then each sub pixel is the fixed
	// color where color math applies and black elsewhere, so it need not be looked up. Games often
	// leave color math on with an empty sub screen and a black fixed color: that is no color math.
	Bool bMath = !_MaskIsZero(&pColorMask[1]);
	Bool bSubFixed = bMath && _MaskIsZero(&pColorMask[2]) && _BytesAreZero(pInfo->uSub8, 256);

	if (!bMath || (bSubFixed && uFixedColor16 == 0))
	{
		if (m_pLineSink && _MaskIsZero(&pColorMask[2]) &&
			(pColorMask[0].uMask64[0] & pColorMask[0].uMask64[1] & pColorMask[0].uMask64[2] & pColorMask[0].uMask64[3]) == ~(Uint64)0 &&
			m_pLineSink->PaletteLine(iLine - m_pTarget->GetLineOffset(), pInfo->uMain8, pInfo->Pal[2].Color32, m_uPaletteSerial, uIntensity))
		{
			return;
		}

		// no color math on this line: the sub screen is entirely masked (black) or black, and no pixel
		// is halved, so the output is simply the main screen
		PROF_ENTER("Color8to32");
		_Color8to32(pOut, pInfo->uMain8, pInfo->Pal[0].Color32, 256, &pColorMask[0], &pColorMask[2]);
		PROF_LEAVE("Color8to32");
	}
	else
	{
		Uint32 uFixed32 = _ConvertColor16to32(uFixedColor16, m_pTarget->GetFormat(), 3);

		// another processor may do the color math (the PSP's Media Engine)
		if (m_pLineSink && pOut != pInfo->uLine32 &&
			m_pLineSink->MathLine(pOut, pInfo->uMain8, pInfo->uSub8, pInfo->Pal[2].Color32, pInfo->Pal[3].Color32,
				pColorMask, uFixed32, bAddSub, uIntensity, m_uPaletteSerial))
		{
			return;
		}

		if (bSubFixed)
		{
			// sub screen = fixed color where color math applies
			const Uint8 *pMask8 = pColorMask[1].uMask8;
			Int32 i;

			PROF_ENTER("Color8to32");
			_Color8to32(pInfo->uMain32, pInfo->uMain8, pInfo->Pal[0].Color32, 256, &pColorMask[0], &pColorMask[2]);
			PROF_LEAVE("Color8to32");
			for (i = 0; i < 256; i++)
			{
				pInfo->uSub32[i] = ((pMask8[i >> 3] >> (i & 7)) & 1) ? uFixed32 : 0;
			}
			if (bAddSub)
			{
				_ColorSub(pOut, pInfo->uMain32, pInfo->uSub32, 256);
			} else
			{
				_ColorAdd(pOut, pInfo->uMain32, pInfo->uSub32, 256);
			}
		}
		else
		{
			// if subscreen is transparent (no opaque bg or objs), then the output color is coldata register
			// if subscreen is masked by color window, then the output color is black
			// if add/sub is being performed on the pixel and 1/2mode is enabled, then 1/2 color result
			// the 1/2 is done even if the main or sub screen color window is masking it ?!
			// if mainscreen is transparent (no opaque bg or objs), then the output color is cgram[0]
			// if mainscreen is masked by color window, then the output color is black
			PROF_ENTER("ColorMath");
			SNPPUBlendMathLine(pOut, pInfo->uMain8, pInfo->uSub8, pInfo->Pal[2].Color32, pInfo->Pal[3].Color32,
				pColorMask, uFixed32, bAddSub);
			PROF_LEAVE("ColorMath");
		}
	}

	if (uIntensity < 15)
	{
		SNPPUApplyBrightness(pOut, 256, uIntensity);
	}

	if (pOut == pInfo->uLine32)
	{
		// surface is not 32-bit: let it convert the line
		PROF_ENTER("SubmitLine");
		m_pTarget->RenderLine32(iLine, pInfo->uLine32, 256);
		PROF_LEAVE("SubmitLine");
	}
}



void SNPPUBlendC::Clear(SNPPUBlendInfoT *pInfo, Int32 iLine)
{
	Uint32 *pOut = _GetOutputLine(m_pTarget, iLine, pInfo->uLine32);
	if (!pOut)
	{
		return;
	}

	_ClearLine32(pOut, 256, 0x0000000, 0);

	if (pOut == pInfo->uLine32)
	{
		// submit line to surface
		PROF_ENTER("SubmitLine");
		m_pTarget->RenderLine32(iLine, pInfo->uLine32, 256);
		PROF_LEAVE("SubmitLine");
	}
}

