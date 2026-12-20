//
// PSP video: GU setup, presenting the emulator frame, and CPU text drawing
// into the frame buffer for the menus.
//

#include <string.h>
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include "pspvideo.h"
#include "snmask.h"
#include "rendersurface.h"
#include "snppurender.h"
#include "snppublend_c.h"
#include "pspme.h"

// frame buffers in VRAM (relative addresses), 512 pixels per line, 32 bits per pixel
#define FRAME_STRIDE	512
#define FRAME_BYTES		(FRAME_STRIDE * PSPVIDEO_SCREEN_H * 4)

// the 8x8 font from the PSP SDK's debug library (256 characters, one byte per row)
extern "C" unsigned char msx[];

static unsigned int _ALIGN(16) _GuList[64 * 1024];
static Uint32 _ALIGN(64) _Texture[PSPVIDEO_TEX_W * PSPVIDEO_TEX_H];
static Uint32 _uDrawOffset;		// VRAM offset of the back buffer

// the finished frame, built by the GPU when some lines are 8-bit: after the two frame buffers
#define COMPOSE_OFFSET	(2 * FRAME_BYTES)
#define COMPOSE_STRIDE	PSPVIDEO_TEX_W

//
// GPU palette lookup
//

#define MAX_PALETTES	64			// palettes kept per frame; lines beyond that use the CPU

static Uint8 _ALIGN(64) _Texture8[PSPVIDEO_TEX_W * PSPVIDEO_TEX_H];		// 8-bit lines
static Uint32 _ALIGN(64) _Palettes[MAX_PALETTES][256];
static Uint8 _LinePalette[PSPVIDEO_TEX_H];		// 0: 32-bit line from the CPU, n: 8-bit line with palette n-1
static Int32 _nPalettes;
static Uint32 _uPaletteSerial;
static Uint32 _uPaletteIntensity;
static Bool _bAny8;					// some line of the frame is 8-bit

class CPaletteLineSink : public ISNPPUPaletteLineSink
{
public:
	virtual Bool PaletteLine(Int32 iLine, const Uint8 *pIndex8, const Uint32 *pPalette32, Uint32 uPaletteSerial, Uint32 uIntensity);

	// color math lines go to the Media Engine
	virtual Bool MathLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pHalf,
		const SNMaskT *pColorMask, Uint32 uFixed32, Bool bAddSub, Uint32 uIntensity, Uint32 uPaletteSerial)
	{
		return PspMeBlendLine(pOut, pMain8, pSub8, pFull, pHalf, pColorMask, uFixed32, bAddSub, uIntensity, uPaletteSerial);
	}
};

static CPaletteLineSink _PaletteLineSink;
static Bool _bGpuPalette;

Bool CPaletteLineSink::PaletteLine(Int32 iLine, const Uint8 *pIndex8, const Uint32 *pPalette32, Uint32 uPaletteSerial, Uint32 uIntensity)
{
	if (!_bGpuPalette || (Uint32)iLine >= PSPVIDEO_TEX_H) return FALSE;
	if (_nPalettes == 0 || uPaletteSerial != _uPaletteSerial || uIntensity != _uPaletteIntensity)
	{
		// the palette or the brightness changed since the last 8-bit line: keep a copy of the
		// palette at this brightness
		if (_nPalettes >= MAX_PALETTES) return FALSE;
		Uint32 *pCopy = _Palettes[_nPalettes];
		if (uIntensity >= 15)
		{
			memcpy(pCopy, pPalette32, 256 * sizeof(Uint32));
		} else
		{
			for (Int32 i = 0; i < 256; i++) pCopy[i] = SNPPUBrightness32(pPalette32[i], uIntensity);
		}
		_nPalettes++;
		_uPaletteSerial = uPaletteSerial;
		_uPaletteIntensity = uIntensity;
	}
	memcpy(&_Texture8[iLine * PSPVIDEO_TEX_W], pIndex8, 256);
	_LinePalette[iLine] = (Uint8)_nPalettes;
	_bAny8 = TRUE;
	return TRUE;
}

void PspVideoSetGpuPalette(Bool bEnable)
{
	_bGpuPalette = bEnable;
	SNPPUBlendC::SetPaletteLineSink(&_PaletteLineSink);
}

Bool PspVideoGetGpuPalette()
{
	return _bGpuPalette;
}

void PspVideoBeginFrame()
{
	PspMeBlendFinish();
	if (_bAny8) memset(_LinePalette, 0, sizeof(_LinePalette));
	_nPalettes = 0;
	_bAny8 = FALSE;
}

struct TexVertexT
{
	Uint16	u, v;
	Int16	x, y, z;
};

struct ColorVertexT
{
	Uint32	color;
	Int16	x, y, z;
};

static Uint32 *_GetDrawBuffer()
{
	// uncached view of VRAM so CPU writes go straight to memory
	return (Uint32 *)(0x44000000 + _uDrawOffset);
}

void PspVideoInit()
{
	memset(_Texture, 0, sizeof(_Texture));
	sceKernelDcacheWritebackAll();

	sceGuInit();
	sceGuStart(GU_DIRECT, _GuList);
	sceGuDrawBuffer(GU_PSM_8888, (void *)0, FRAME_STRIDE);
	sceGuDispBuffer(PSPVIDEO_SCREEN_W, PSPVIDEO_SCREEN_H, (void *)FRAME_BYTES, FRAME_STRIDE);
	sceGuOffset(2048 - PSPVIDEO_SCREEN_W / 2, 2048 - PSPVIDEO_SCREEN_H / 2);
	sceGuViewport(2048, 2048, PSPVIDEO_SCREEN_W, PSPVIDEO_SCREEN_H);
	sceGuScissor(0, 0, PSPVIDEO_SCREEN_W, PSPVIDEO_SCREEN_H);
	sceGuEnable(GU_SCISSOR_TEST);
	sceGuDisable(GU_DEPTH_TEST);
	sceGuDisable(GU_BLEND);
	sceGuDisable(GU_ALPHA_TEST);
	sceGuShadeModel(GU_FLAT);
	sceGuClearColor(0xFF000000);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
	sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
	sceDisplayWaitVblankStart();
	sceGuDisplay(GU_TRUE);

	_uDrawOffset = 0;
}

void PspVideoShutdown()
{
	sceGuTerm();
}

Uint32 *PspVideoGetTexture()
{
	return _Texture;
}

static void _GetRect(PspScaleE eScale, Int32 iLines, Int32 *piX, Int32 *piY, Int32 *piW, Int32 *piH)
{
	Int32 iW, iH;
	switch (eScale)
	{
	case PSPSCALE_1X:		iW = 256; iH = iLines; break;
	case PSPSCALE_FIT:		iW = (256 * PSPVIDEO_SCREEN_H + iLines / 2) / iLines; iH = PSPVIDEO_SCREEN_H; break;
	case PSPSCALE_ASPECT:	iW = PSPVIDEO_SCREEN_H * 4 / 3; iH = PSPVIDEO_SCREEN_H; break;
	default:				iW = PSPVIDEO_SCREEN_W; iH = PSPVIDEO_SCREEN_H; break;
	}
	*piX = (PSPVIDEO_SCREEN_W - iW) / 2;
	*piY = (PSPVIDEO_SCREEN_H - iH) / 2;
	*piW = iW;
	*piH = iH;
}

// draws texture lines [iFirst, iEnd) 1:1 into the current draw buffer, in 64 texel wide strips
static void _DrawLines1to1(Int32 iFirst, Int32 iEnd)
{
	for (Int32 iSlice = 0; iSlice < 256; iSlice += 64)
	{
		TexVertexT *pV = (TexVertexT *)sceGuGetMemory(2 * sizeof(TexVertexT));
		pV[0].u = iSlice;
		pV[0].v = iFirst;
		pV[0].x = iSlice;
		pV[0].y = iFirst;
		pV[0].z = 0;
		pV[1].u = iSlice + 64;
		pV[1].v = iEnd;
		pV[1].x = iSlice + 64;
		pV[1].y = iEnd;
		pV[1].z = 0;
		sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, pV);
	}
}

// adds to the open display list: builds the frame in VRAM from the CPU's 32-bit lines and the
// 8-bit lines, which the GPU looks up in their palettes (exact copies: nearest sampling, 1:1,
// no blending)
static void _Compose(Int32 iLines)
{
	Int32 iLine, iEnd;

	sceGuDrawBufferList(GU_PSM_8888, (void *)COMPOSE_OFFSET, COMPOSE_STRIDE);
	sceGuScissor(0, 0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H);
	sceGuEnable(GU_TEXTURE_2D);
	sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
	sceGuTexFilter(GU_NEAREST, GU_NEAREST);
	sceGuTexWrap(GU_CLAMP, GU_CLAMP);

	// 32-bit lines
	sceGuTexMode(GU_PSM_8888, 0, 0, 0);
	sceGuTexImage(0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, PSPVIDEO_TEX_W, _Texture);
	sceGuTexFlush();
	for (iLine = 0; iLine < iLines; iLine = iEnd)
	{
		for (iEnd = iLine + 1; iEnd < iLines && (_LinePalette[iEnd] == 0) == (_LinePalette[iLine] == 0); iEnd++) {}
		if (_LinePalette[iLine] == 0) _DrawLines1to1(iLine, iEnd);
	}

	// 8-bit lines, in runs that share a palette
	sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
	sceGuTexMode(GU_PSM_T8, 0, 0, 0);
	sceGuTexImage(0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, PSPVIDEO_TEX_W, _Texture8);
	for (iLine = 0; iLine < iLines; iLine = iEnd)
	{
		Uint8 uPalette = _LinePalette[iLine];
		for (iEnd = iLine + 1; iEnd < iLines && _LinePalette[iEnd] == uPalette; iEnd++) {}
		if (uPalette != 0)
		{
			sceGuClutLoad(256 / 8, _Palettes[uPalette - 1]);
			sceGuTexFlush();
			_DrawLines1to1(iLine, iEnd);
		}
	}

	sceGuScissor(0, 0, PSPVIDEO_SCREEN_W, PSPVIDEO_SCREEN_H);
}

// the emulator wrote the textures and palettes through the data cache
static void _WritebackFrame(Int32 iLines)
{
	sceKernelDcacheWritebackRange(_Texture, PSPVIDEO_TEX_W * iLines * 4);
	if (_bAny8)
	{
		sceKernelDcacheWritebackRange(_Texture8, PSPVIDEO_TEX_W * iLines);
		sceKernelDcacheWritebackRange(_Palettes, _nPalettes * sizeof(_Palettes[0]));
	}
}

const Uint32 *PspVideoReadFrame(Int32 iLines)
{
	PspMeBlendFinish();
	_WritebackFrame(iLines);
	sceGuStart(GU_DIRECT, _GuList);
	_Compose(iLines);
	sceGuDisable(GU_TEXTURE_2D);
	sceGuFinish();
	sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
	return (const Uint32 *)(0x44000000 + COMPOSE_OFFSET);
}

void PspVideoDrawFrame(Int32 iLines, PspScaleE eScale, Bool bFilter, Bool bDim)
{
	Int32 iX, iY, iW, iH, iSlice;

	PspMeBlendFinish();
	_WritebackFrame(iLines);
	_GetRect(eScale, iLines, &iX, &iY, &iW, &iH);

	sceGuStart(GU_DIRECT, _GuList);
	if (_bAny8) _Compose(iLines);

	sceGuDrawBufferList(GU_PSM_8888, (void *)_uDrawOffset, FRAME_STRIDE);
	sceGuClearColor(0xFF000000);
	sceGuClear(GU_COLOR_BUFFER_BIT);

	sceGuEnable(GU_TEXTURE_2D);
	sceGuTexMode(GU_PSM_8888, 0, 0, 0);
	if (_bAny8)
	{
		sceGuTexImage(0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, COMPOSE_STRIDE, (Uint8 *)sceGeEdramGetAddr() + COMPOSE_OFFSET);
	} else
	{
		sceGuTexImage(0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, PSPVIDEO_TEX_W, _Texture);
	}
	if (bDim)
	{
		sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
		sceGuColor(0xFF505050);
	} else
	{
		sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
		sceGuColor(0xFFFFFFFF);
	}
	sceGuTexFilter(bFilter ? GU_LINEAR : GU_NEAREST, bFilter ? GU_LINEAR : GU_NEAREST);
	sceGuTexWrap(GU_CLAMP, GU_CLAMP);
	sceGuTexFlush();

	// draw in 64 texel wide strips: much faster for the texture cache than one quad
	for (iSlice = 0; iSlice < 256; iSlice += 64)
	{
		TexVertexT *pV = (TexVertexT *)sceGuGetMemory(2 * sizeof(TexVertexT));
		pV[0].u = iSlice;
		pV[0].v = 0;
		pV[0].x = iX + (iSlice * iW) / 256;
		pV[0].y = iY;
		pV[0].z = 0;
		pV[1].u = iSlice + 64;
		pV[1].v = iLines;
		pV[1].x = iX + ((iSlice + 64) * iW) / 256;
		pV[1].y = iY + iH;
		pV[1].z = 0;
		sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, pV);
	}

	sceGuDisable(GU_TEXTURE_2D);
	sceGuFinish();
}

void PspVideoClear(Uint32 uColor)
{
	sceGuStart(GU_DIRECT, _GuList);
	sceGuDrawBufferList(GU_PSM_8888, (void *)_uDrawOffset, FRAME_STRIDE);
	sceGuClearColor(uColor);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
}

void PspVideoSync()
{
	sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
}

void PspVideoFlip(Bool bVsync)
{
	sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
	if (bVsync) sceDisplayWaitVblankStart();
	_uDrawOffset = (Uint32)sceGuSwapBuffers();
}

void PspVideoFillRect(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uColor)
{
	Uint32 *pBuffer = _GetDrawBuffer();
	Int32 x, y;

	if (iX < 0) {iW += iX; iX = 0;}
	if (iY < 0) {iH += iY; iY = 0;}
	if (iX + iW > PSPVIDEO_SCREEN_W) iW = PSPVIDEO_SCREEN_W - iX;
	if (iY + iH > PSPVIDEO_SCREEN_H) iH = PSPVIDEO_SCREEN_H - iY;

	for (y = 0; y < iH; y++)
	{
		Uint32 *pLine = pBuffer + (iY + y) * FRAME_STRIDE + iX;
		for (x = 0; x < iW; x++) pLine[x] = uColor;
	}
}

Int32 PspVideoTextWidth(const char *pText)
{
	return (Int32)strlen(pText) * 8;
}

void PspVideoText(Int32 iX, Int32 iY, Uint32 uColor, const char *pText)
{
	Uint32 *pBuffer = _GetDrawBuffer();
	Uint32 uShadow = 0xFF000000;

	for (; *pText; pText++, iX += 8)
	{
		const Uint8 *pGlyph = &msx[(Uint8)*pText * 8];
		Int32 x, y;

		if (iX < 0 || iX + 9 > PSPVIDEO_SCREEN_W || iY < 0 || iY + 9 > PSPVIDEO_SCREEN_H) continue;

		// drop shadow first (for readability over the game picture), then the glyph
		for (y = 0; y < 8; y++)
		{
			Uint32 *pLine = pBuffer + (iY + y + 1) * FRAME_STRIDE + iX + 1;
			for (x = 0; x < 8; x++) if (pGlyph[y] & (0x80 >> x)) pLine[x] = uShadow;
		}
		for (y = 0; y < 8; y++)
		{
			Uint32 *pLine = pBuffer + (iY + y) * FRAME_STRIDE + iX;
			for (x = 0; x < 8; x++) if (pGlyph[y] & (0x80 >> x)) pLine[x] = uColor;
		}
	}
}
