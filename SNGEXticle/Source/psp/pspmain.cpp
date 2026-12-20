//
// SNGEXticle for PSP
//
// Copy EBOOT.PBP to ms0:/PSP/GAME/SNGEXticle/ and put ROMs (.sfc/.smc/.swc/.fig)
// anywhere on the memory stick. Battery saves and save states are written to
// the SAVES folder next to EBOOT.PBP; settings to SETTINGS.TXT.
//
// Controls (SNES layout):  D-pad / analog = D-pad    Cross = B    Circle = A
//                          Square = Y   Triangle = X  L / R = L / R
//                          Start / Select = Start / Select
//                          L + R + Select = menu
//
// Benchmark mode: if BENCH.TXT exists next to EBOOT.PBP, each line
//     <rom path> <frames> [--hash] [--nodraw] [--input A-B:BUTTONS]...
// is run as fast as possible (no audio, no frame limit), and the results are
// printed and written to BENCH_RESULT.TXT. --hash prints a hash of every frame
// in the same form as the desktop snheadless runner, so the two can be compared.
// --cpumix, --cpupalette and --cpumath do that work on the main CPU instead of
// the Media Engine or the GPU.
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <string>
#include <vector>
#include <algorithm>
#include <pspkernel.h>
#include <pspctrl.h>
#include <psppower.h>
#include <psprtc.h>
#include "types.h"
#include "dataio.h"
#include "rendersurface.h"
#include "snes.h"
#include "snrom.h"
#include "snppucolor.h"
extern "C" {
#include "sncpu_c.h"
#include "snspc_c.h"
}
#include "pspvideo.h"
#include "pspsound.h"
#include "pspme.h"
#include "snstate.h"

PSP_MODULE_INFO("SNGEXticle", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU);
PSP_HEAP_THRESHOLD_SIZE_KB(1024);		// all free memory except 1 MB for the system
PSP_MAIN_THREAD_STACK_SIZE_KB(256);

#define SCREEN_LINES	224

// SNES joypad bits
#define PAD_B		0x8000
#define PAD_Y		0x4000
#define PAD_SELECT	0x2000
#define PAD_START	0x1000
#define PAD_UP		0x0800
#define PAD_DOWN	0x0400
#define PAD_LEFT	0x0200
#define PAD_RIGHT	0x0100
#define PAD_A		0x0080
#define PAD_X		0x0040
#define PAD_L		0x0020
#define PAD_R		0x0010

#define MENU_COMBO	(PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT)

// menu colours
#define COLOR_TEXT		PSPRGB(220, 220, 220)
#define COLOR_DIM		PSPRGB(120, 120, 130)
#define COLOR_HILITE	PSPRGB(255, 210,  80)
#define COLOR_TITLE		PSPRGB(120, 180, 255)
#define COLOR_PANEL		PSPRGB( 16,  20,  40)
#define COLOR_GOOD		PSPRGB(120, 230, 120)
#define COLOR_BAD		PSPRGB(255, 100, 100)

//
// settings
//

struct SettingsT
{
	int		iScale;			// PspScaleE
	int		bFilter;
	int		iFrameSkip;		// -1 = auto, 0..5 fixed
	int		iCpuMhz;		// 222, 266, 300 or 333
	int		bSound;
	int		bShowFps;
	int		bVsync;
	int		bAnalog;		// analog stick drives the d-pad
	int		iSlot;
	char	LastDir[256];
	int		bMeAudio;		// sound mixing and colour math on the Media Engine
	int		bGpuPalette;	// palette lookup of plain lines on the GPU
};

static SettingsT _Settings =
{
	PSPSCALE_FIT, 1, -1, 333, 1, 0, 0, 1, 0, "", 1, 1
};

static std::string _AppDir;			// folder of EBOOT.PBP, with a trailing slash
static volatile Bool _bExitRequested;

//
// helpers
//

static Uint8 *_LoadFile(const char *pFileName, Uint32 *pSize)
{
	FILE *pFile = fopen(pFileName, "rb");
	Uint8 *pData;
	long nBytes;
	if (!pFile) return NULL;
	fseek(pFile, 0, SEEK_END);
	nBytes = ftell(pFile);
	fseek(pFile, 0, SEEK_SET);
	pData = (Uint8 *)malloc(nBytes > 0 ? nBytes : 1);
	if (pData && fread(pData, 1, nBytes, pFile) != (size_t)nBytes)
	{
		free(pData);
		pData = NULL;
	}
	fclose(pFile);
	*pSize = (Uint32)nBytes;
	return pData;
}

static Bool _SaveFile(const std::string &FileName, const void *pData, Uint32 nBytes)
{
	FILE *pFile = fopen(FileName.c_str(), "wb");
	Bool bOk;
	if (!pFile) return FALSE;
	bOk = fwrite(pData, 1, nBytes, pFile) == nBytes;
	fclose(pFile);
	return bOk;
}

static Bool _FileExists(const std::string &FileName)
{
	SceIoStat Stat;
	return sceIoGetstat(FileName.c_str(), &Stat) >= 0;
}

static std::string _BaseName(const std::string &Path)
{
	size_t uSlash = Path.find_last_of("/:");
	std::string Name = (uSlash == std::string::npos) ? Path : Path.substr(uSlash + 1);
	size_t uDot = Name.find_last_of('.');
	if (uDot != std::string::npos) Name.erase(uDot);
	return Name;
}

static Uint64 _TimeUs()
{
	return sceKernelGetSystemTimeWide();
}

static void _SetCpuClock(int iMhz)
{
	if (iMhz < 222 || iMhz > 333) iMhz = 333;
	scePowerSetClockFrequency(iMhz, iMhz, iMhz / 2);
}

//
// settings file (key=value lines)
//

static void _LoadSettings()
{
	FILE *pFile = fopen((_AppDir + "SETTINGS.TXT").c_str(), "r");
	char Line[300];
	if (!pFile) return;
	while (fgets(Line, sizeof(Line), pFile))
	{
		char *pValue = strchr(Line, '=');
		char *pEnd;
		if (!pValue) continue;
		*pValue++ = 0;
		pEnd = pValue + strlen(pValue);
		while (pEnd > pValue && (pEnd[-1] == '\n' || pEnd[-1] == '\r')) *--pEnd = 0;

		if (!strcmp(Line, "scale"))          _Settings.iScale = atoi(pValue);
		else if (!strcmp(Line, "filter"))    _Settings.bFilter = atoi(pValue);
		else if (!strcmp(Line, "frameskip")) _Settings.iFrameSkip = atoi(pValue);
		else if (!strcmp(Line, "cpu"))       _Settings.iCpuMhz = atoi(pValue);
		else if (!strcmp(Line, "sound"))     _Settings.bSound = atoi(pValue);
		else if (!strcmp(Line, "showfps"))   _Settings.bShowFps = atoi(pValue);
		else if (!strcmp(Line, "vsync"))     _Settings.bVsync = atoi(pValue);
		else if (!strcmp(Line, "analog"))    _Settings.bAnalog = atoi(pValue);
		else if (!strcmp(Line, "slot"))      _Settings.iSlot = atoi(pValue);
		else if (!strcmp(Line, "meaudio"))   _Settings.bMeAudio = atoi(pValue);
		else if (!strcmp(Line, "gpupalette")) _Settings.bGpuPalette = atoi(pValue);
		else if (!strcmp(Line, "lastdir"))
		{
			strncpy(_Settings.LastDir, pValue, sizeof(_Settings.LastDir) - 1);
			_Settings.LastDir[sizeof(_Settings.LastDir) - 1] = 0;
		}
	}
	fclose(pFile);

	if (_Settings.iScale < 0 || _Settings.iScale >= PSPSCALE_NUM) _Settings.iScale = PSPSCALE_FIT;
	if (_Settings.iFrameSkip < -1 || _Settings.iFrameSkip > 5) _Settings.iFrameSkip = -1;
	if (_Settings.iSlot < 0 || _Settings.iSlot > 9) _Settings.iSlot = 0;
}

static void _SaveSettings()
{
	FILE *pFile = fopen((_AppDir + "SETTINGS.TXT").c_str(), "w");
	if (!pFile) return;
	fprintf(pFile, "scale=%d\nfilter=%d\nframeskip=%d\ncpu=%d\nsound=%d\nshowfps=%d\nvsync=%d\nanalog=%d\nslot=%d\nmeaudio=%d\ngpupalette=%d\nlastdir=%s\n",
		_Settings.iScale, _Settings.bFilter, _Settings.iFrameSkip, _Settings.iCpuMhz, _Settings.bSound,
		_Settings.bShowFps, _Settings.bVsync, _Settings.bAnalog, _Settings.iSlot, _Settings.bMeAudio, _Settings.bGpuPalette, _Settings.LastDir);
	fclose(pFile);
}

//
// exit callback (HOME button -> "Quit game")
//

static int _ExitCallback(int arg1, int arg2, void *common)
{
	_bExitRequested = TRUE;
	return 0;
}

static int _CallbackThread(SceSize args, void *argp)
{
	int iCallback = sceKernelCreateCallback("exit", _ExitCallback, NULL);
	sceKernelRegisterExitCallback(iCallback);
	sceKernelSleepThreadCB();
	return 0;
}

static void _SetupCallbacks()
{
	int iThread = sceKernelCreateThread("callbacks", _CallbackThread, 0x11, 0x1000, 0, NULL);
	if (iThread >= 0) sceKernelStartThread(iThread, 0, NULL);
}

//
// input
//

static Uint32 _uPrevButtons;

// returns buttons held now; *puPressed gets those newly pressed since the last call
static Uint32 _ReadButtons(Uint32 *puPressed, SceCtrlData *pData)
{
	SceCtrlData Data;
	Uint32 uButtons;
	sceCtrlPeekBufferPositive(&Data, 1);
	uButtons = Data.Buttons;
	if (puPressed) *puPressed = uButtons & ~_uPrevButtons;
	_uPrevButtons = uButtons;
	if (pData) *pData = Data;
	return uButtons;
}

// menu-style input with key repeat for the d-pad
static Uint32 _ReadMenuButtons()
{
	static Uint32 _uHeldFrames;
	Uint32 uPressed, uHeld;
	const Uint32 uRepeatMask = PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER;

	uHeld = _ReadButtons(&uPressed, NULL);
	if (uHeld & uRepeatMask)
	{
		_uHeldFrames++;
		if (_uHeldFrames > 20 && (_uHeldFrames & 3) == 0) uPressed |= uHeld & uRepeatMask;
	} else
	{
		_uHeldFrames = 0;
	}
	return uPressed;
}

static Uint16 _MapToSnes(Uint32 uButtons, const SceCtrlData &Data)
{
	Uint16 uPad = 0;
	if (uButtons & PSP_CTRL_UP)       uPad |= PAD_UP;
	if (uButtons & PSP_CTRL_DOWN)     uPad |= PAD_DOWN;
	if (uButtons & PSP_CTRL_LEFT)     uPad |= PAD_LEFT;
	if (uButtons & PSP_CTRL_RIGHT)    uPad |= PAD_RIGHT;
	if (uButtons & PSP_CTRL_CROSS)    uPad |= PAD_B;
	if (uButtons & PSP_CTRL_CIRCLE)   uPad |= PAD_A;
	if (uButtons & PSP_CTRL_SQUARE)   uPad |= PAD_Y;
	if (uButtons & PSP_CTRL_TRIANGLE) uPad |= PAD_X;
	if (uButtons & PSP_CTRL_LTRIGGER) uPad |= PAD_L;
	if (uButtons & PSP_CTRL_RTRIGGER) uPad |= PAD_R;
	if (uButtons & PSP_CTRL_START)    uPad |= PAD_START;
	if (uButtons & PSP_CTRL_SELECT)   uPad |= PAD_SELECT;

	if (_Settings.bAnalog)
	{
		if (Data.Lx <  64) uPad |= PAD_LEFT;
		if (Data.Lx > 192) uPad |= PAD_RIGHT;
		if (Data.Ly <  64) uPad |= PAD_UP;
		if (Data.Ly > 192) uPad |= PAD_DOWN;
	}

	// the SNES pad cannot press opposite directions; some games misbehave if it happens
	if ((uPad & (PAD_LEFT | PAD_RIGHT)) == (PAD_LEFT | PAD_RIGHT)) uPad &= ~(PAD_LEFT | PAD_RIGHT);
	if ((uPad & (PAD_UP | PAD_DOWN)) == (PAD_UP | PAD_DOWN)) uPad &= ~(PAD_UP | PAD_DOWN);
	return uPad;
}

//
// emulator state
//

static SnesRom _Rom;
static SnesSystem _Snes;
static CRenderSurface _Surface;
static CPspMixBuffer _MixBuffer;
static SNPPUColorCalibT _ColorCalib = {0.9f, 15.0f, 0.2f};

static Uint8 *_pRomData;
static std::string _RomPath, _SramPath;
static std::vector<Uint8> _SavedSram;
static Bool _bRomLoaded;
static Bool _bBenchMode;		// battery ram is neither loaded nor saved, so runs are repeatable

static void _InitCore()
{
	SNCPUSetExecuteFunc(SNCPUExecute_C);
	SNSPCSetExecuteFunc(SNSPCExecute_C);
	SNPPUColorCalibrate(&_ColorCalib);

	// render straight into the GPU texture (RGBA8 is the PSP's native 32-bit layout)
	_Surface.Set((Uint8 *)PspVideoGetTexture(), PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, PSPVIDEO_TEX_W * 4,
		PixelFormatGetByEnum(PIXELFORMAT_RGBA8));
}

static void _WriteSram(Bool bForce)
{
	Int32 nBytes = _bRomLoaded ? _Snes.GetSRAMBytes() : 0;
	if (nBytes <= 0 || _bBenchMode) return;
	if (bForce || memcmp(&_SavedSram[0], _Snes.GetSRAMData(), nBytes) != 0)
	{
		_SavedSram.assign(_Snes.GetSRAMData(), _Snes.GetSRAMData() + nBytes);
		_SaveFile(_SramPath, &_SavedSram[0], nBytes);
	}
}

static std::string _SaveDir()
{
	std::string Dir = _AppDir + "SAVES";
	sceIoMkdir(Dir.c_str(), 0777);
	return Dir + "/";
}

static Bool _LoadRom(const std::string &Path, std::string *pError)
{
	Uint32 nBytes = 0;
	Uint8 *pData;

	if (_bRomLoaded) _WriteSram(FALSE);

	pData = _LoadFile(Path.c_str(), &nBytes);
	if (!pData)
	{
		*pError = "Cannot read the file (out of memory?)";
		return FALSE;
	}

	CMemFileIO FileIO;
	FileIO.Open(pData, nBytes);
	if (_Rom.LoadRom(&FileIO) != Emu::Rom::LOADERROR_NONE)
	{
		free(pData);
		*pError = "Not a valid SNES ROM";
		// the previous rom object was replaced; the old game cannot continue
		_bRomLoaded = FALSE;
		return FALSE;
	}
	FileIO.Close();
	free(_pRomData);
	_pRomData = pData;

	_Snes.SetRom(&_Rom);
	_Snes.Reset();
	PspMeAudioReset();
	_RomPath = Path;
	_SramPath = _SaveDir() + _BaseName(Path) + ".srm";
	_bRomLoaded = TRUE;

	Int32 nSramBytes = _Snes.GetSRAMBytes();
	_SavedSram.clear();
	if (nSramBytes > 0)
	{
		Uint32 nFileBytes = 0;
		Uint8 *pSram = _bBenchMode ? NULL : _LoadFile(_SramPath.c_str(), &nFileBytes);
		if (pSram)
		{
			memcpy(_Snes.GetSRAMData(), pSram, (nFileBytes < (Uint32)nSramBytes) ? nFileBytes : nSramBytes);
			free(pSram);
		}
		_SavedSram.assign(_Snes.GetSRAMData(), _Snes.GetSRAMData() + nSramBytes);
	}
	return TRUE;
}

static std::string _StatePath(int iSlot)
{
	char Ext[8];
	snprintf(Ext, sizeof(Ext), ".st%d", iSlot);
	return _SaveDir() + _BaseName(_RomPath) + Ext;
}

static Bool _SaveState(int iSlot)
{
	std::vector<Uint8> State(_Snes.GetStateSize());
	_Snes.SaveState(&State[0], (Int32)State.size());
	PspMeAudioPatchState((SnesStateT *)&State[0]);
	return _SaveFile(_StatePath(iSlot), &State[0], (Uint32)State.size());
}

static Bool _LoadState(int iSlot)
{
	Uint32 nBytes = 0;
	Uint8 *pState = _LoadFile(_StatePath(iSlot).c_str(), &nBytes);
	Bool bOk = FALSE;
	if (pState && nBytes == (Uint32)_Snes.GetStateSize())
	{
		_Snes.RestoreState(pState, (Int32)nBytes);
		PspMeAudioRestore((SnesStateT *)pState);
		bOk = TRUE;
	}
	free(pState);
	return bOk;
}

//
// ui drawing helpers
//

static void _DrawPanel(const char *pTitle, const char *pHelp)
{
	PspVideoFillRect(40, 16, 400, 240, COLOR_PANEL);
	PspVideoFillRect(40, 16, 400, 1, COLOR_TITLE);
	PspVideoFillRect(40, 255, 400, 1, COLOR_TITLE);
	PspVideoText(52, 24, COLOR_TITLE, pTitle);
	if (pHelp) PspVideoText(52, 240, COLOR_DIM, pHelp);
}

static void _BeginUiFrame(Bool bGameBehind)
{
	if (bGameBehind && _bRomLoaded)
		PspVideoDrawFrame(SCREEN_LINES, (PspScaleE)_Settings.iScale, _Settings.bFilter, TRUE);
	else
		PspVideoClear(0xFF000000);
	PspVideoSync();
}

static void _EndUiFrame()
{
	PspVideoFlip(TRUE);
}

static void _MessageBox(const char *pText, Uint32 uColor)
{
	// shown until a button is pressed
	_ReadButtons(NULL, NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		_BeginUiFrame(TRUE);
		PspVideoFillRect(60, 110, 360, 52, COLOR_PANEL);
		PspVideoFillRect(60, 110, 360, 1, uColor);
		PspVideoFillRect(60, 161, 360, 1, uColor);
		PspVideoText(240 - PspVideoTextWidth(pText) / 2, 122, uColor, pText);
		PspVideoText(240 - PspVideoTextWidth("Press any button") / 2, 142, COLOR_DIM, "Press any button");
		_EndUiFrame();
		if (uPressed) break;
	}
}

//
// rom browser
//

struct DirEntryT
{
	std::string	Name;
	Bool		bDir;
};

static Bool _EntryLess(const DirEntryT &A, const DirEntryT &B)
{
	if (A.bDir != B.bDir) return A.bDir;
	return strcasecmp(A.Name.c_str(), B.Name.c_str()) < 0;
}

static Bool _IsRomFile(const char *pName)
{
	const char *pDot = strrchr(pName, '.');
	if (!pDot) return FALSE;
	return !strcasecmp(pDot, ".sfc") || !strcasecmp(pDot, ".smc") || !strcasecmp(pDot, ".swc") ||
	       !strcasecmp(pDot, ".fig") || !strcasecmp(pDot, ".bin");
}

static void _ReadDir(const std::string &Dir, std::vector<DirEntryT> *pEntries)
{
	SceUID Fd;
	SceIoDirent Entry;

	pEntries->clear();
	// ".." unless at the root of the device (e.g. "ms0:/")
	if (Dir.size() > 0 && Dir[Dir.size() - 2] != ':')
	{
		DirEntryT Up = {"..", TRUE};
		pEntries->push_back(Up);
	}

	Fd = sceIoDopen(Dir.c_str());
	if (Fd < 0) return;
	memset(&Entry, 0, sizeof(Entry));
	while (sceIoDread(Fd, &Entry) > 0)
	{
		DirEntryT E;
		if (Entry.d_name[0] == '.') continue;
		E.Name = Entry.d_name;
		E.bDir = FIO_S_ISDIR(Entry.d_stat.st_mode);
		if (E.bDir || _IsRomFile(Entry.d_name)) pEntries->push_back(E);
		memset(&Entry, 0, sizeof(Entry));
	}
	sceIoDclose(Fd);

	std::sort(pEntries->begin() + ((pEntries->size() && (*pEntries)[0].Name == "..") ? 1 : 0), pEntries->end(), _EntryLess);
}

static std::string _ParentDir(const std::string &Dir)
{
	// "ms0:/a/b/" -> "ms0:/a/"
	size_t uSlash = Dir.find_last_of('/', Dir.size() - 2);
	if (uSlash == std::string::npos) return Dir;
	return Dir.substr(0, uSlash + 1);
}

// returns the chosen rom path, or an empty string if cancelled (only possible when a game is loaded)
static std::string _BrowseForRom()
{
	std::string Dir = _Settings.LastDir[0] ? _Settings.LastDir : _AppDir;
	std::vector<DirEntryT> Entries;
	int iSel = 0, iTop = 0;
	const int nVisible = 22;

	if (Dir[Dir.size() - 1] != '/') Dir += '/';
	_ReadDir(Dir, &Entries);
	if (Entries.empty() || (Entries.size() == 1 && Entries[0].Name == ".."))
	{
		// last folder no longer has roms: start from the memory stick root
		Dir = "ms0:/";
		_ReadDir(Dir, &Entries);
	}

	_ReadButtons(NULL, NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		int nEntries = (int)Entries.size();

		if (uPressed & PSP_CTRL_UP)       iSel--;
		if (uPressed & PSP_CTRL_DOWN)     iSel++;
		if (uPressed & PSP_CTRL_LEFT)     iSel -= nVisible;
		if (uPressed & PSP_CTRL_RIGHT)    iSel += nVisible;
		if (uPressed & PSP_CTRL_LTRIGGER) iSel = 0;
		if (uPressed & PSP_CTRL_RTRIGGER) iSel = nEntries - 1;
		if (iSel >= nEntries) iSel = nEntries - 1;
		if (iSel < 0) iSel = 0;

		if ((uPressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) && nEntries > 0)
		{
			const DirEntryT &E = Entries[iSel];
			if (E.Name == "..")
			{
				Dir = _ParentDir(Dir);
				_ReadDir(Dir, &Entries);
				iSel = iTop = 0;
			} else
			if (E.bDir)
			{
				Dir += E.Name + "/";
				_ReadDir(Dir, &Entries);
				iSel = iTop = 0;
			} else
			{
				strncpy(_Settings.LastDir, Dir.c_str(), sizeof(_Settings.LastDir) - 1);
				_Settings.LastDir[sizeof(_Settings.LastDir) - 1] = 0;
				return Dir + E.Name;
			}
			continue;
		}
		if ((uPressed & PSP_CTRL_TRIANGLE) && Dir.size() > 0 && Dir[Dir.size() - 2] != ':')
		{
			Dir = _ParentDir(Dir);
			_ReadDir(Dir, &Entries);
			iSel = iTop = 0;
			continue;
		}
		if ((uPressed & PSP_CTRL_CIRCLE) && _bRomLoaded) return "";

		if (iSel < iTop) iTop = iSel;
		if (iSel >= iTop + nVisible) iTop = iSel - nVisible + 1;

		_BeginUiFrame(FALSE);
		PspVideoText(8, 4, COLOR_TITLE, "SNGEXticle - choose a ROM");
		PspVideoText(8, 16, COLOR_DIM, Dir.c_str());
		for (int i = 0; i < nVisible && iTop + i < nEntries; i++)
		{
			const DirEntryT &E = Entries[iTop + i];
			std::string Label = E.bDir ? "[" + E.Name + "]" : E.Name;
			if (Label.size() > 57) Label = Label.substr(0, 54) + "...";
			Uint32 uColor = (iTop + i == iSel) ? COLOR_HILITE : (E.bDir ? COLOR_TITLE : COLOR_TEXT);
			if (iTop + i == iSel) PspVideoText(8, 30 + i * 10, COLOR_HILITE, ">");
			PspVideoText(20, 30 + i * 10, uColor, Label.c_str());
		}
		if (nEntries == 0) PspVideoText(20, 30, COLOR_DIM, "(no ROMs or folders here)");
		PspVideoText(8, 262, COLOR_DIM, _bRomLoaded ? "X:open  TRIANGLE:up a folder  O:back to game" : "X:open  TRIANGLE:up a folder");
		_EndUiFrame();
	}
	return "";
}

//
// in-game menu
//

enum MenuItemE
{
	MENU_RESUME,
	MENU_SAVESTATE,
	MENU_LOADSTATE,
	MENU_SLOT,
	MENU_SCALE,
	MENU_FILTER,
	MENU_FRAMESKIP,
	MENU_CPU,
	MENU_SOUND,
	MENU_SHOWFPS,
	MENU_VSYNC,
	MENU_ANALOG,
	MENU_MEAUDIO,
	MENU_GPUPALETTE,
	MENU_RESET,
	MENU_LOADROM,
	MENU_EXIT,

	MENU_NUM
};

static const char *_ScaleNames[PSPSCALE_NUM] = {"1x (256x224)", "Fit (square pixels)", "4:3", "Full screen"};

// returns FALSE if the user chose to exit
static Bool _RunMenu()
{
	static int _iSel;
	char Line[96];
	const char *pStatus = NULL;
	Uint32 uStatusColor = COLOR_GOOD;

	// the menu does not need full speed
	scePowerSetClockFrequency(222, 222, 111);
	PspSoundSetEnabled(FALSE);
	_WriteSram(FALSE);

	_ReadButtons(NULL, NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		int iDelta = 0;

		if (uPressed & PSP_CTRL_UP)    _iSel = (_iSel + MENU_NUM - 1) % MENU_NUM;
		if (uPressed & PSP_CTRL_DOWN)  _iSel = (_iSel + 1) % MENU_NUM;
		if (uPressed & PSP_CTRL_LEFT)  iDelta = -1;
		if (uPressed & PSP_CTRL_RIGHT) iDelta = 1;
		if (uPressed & PSP_CTRL_CROSS) iDelta = 2;		// "activate" (or step forward for options)
		if (uPressed & (PSP_CTRL_CIRCLE | PSP_CTRL_SELECT)) break;

		if (iDelta)
		{
			int iStep = (iDelta < 0) ? -1 : 1;
			pStatus = NULL;
			switch (_iSel)
			{
			case MENU_RESUME:
				if (iDelta == 2) goto done;
				break;
			case MENU_SAVESTATE:
				if (iDelta == 2)
				{
					Bool bOk = _SaveState(_Settings.iSlot);
					pStatus = bOk ? "State saved" : "Could not save the state";
					uStatusColor = bOk ? COLOR_GOOD : COLOR_BAD;
				}
				break;
			case MENU_LOADSTATE:
				if (iDelta == 2)
				{
					if (_LoadState(_Settings.iSlot)) goto done;
					pStatus = "No state in this slot";
					uStatusColor = COLOR_BAD;
				}
				break;
			case MENU_SLOT:
				_Settings.iSlot = (_Settings.iSlot + 10 + iStep) % 10;
				break;
			case MENU_SCALE:
				_Settings.iScale = (_Settings.iScale + PSPSCALE_NUM + iStep) % PSPSCALE_NUM;
				break;
			case MENU_FILTER:
				_Settings.bFilter = !_Settings.bFilter;
				break;
			case MENU_FRAMESKIP:
				_Settings.iFrameSkip += iStep;
				if (_Settings.iFrameSkip > 5) _Settings.iFrameSkip = -1;
				if (_Settings.iFrameSkip < -1) _Settings.iFrameSkip = 5;
				break;
			case MENU_CPU:
				{
					static const int _Clocks[] = {222, 266, 300, 333};
					int i;
					for (i = 0; i < 4 && _Clocks[i] != _Settings.iCpuMhz; i++) {}
					i = (i >= 4) ? 3 : (i + 4 + iStep) % 4;
					_Settings.iCpuMhz = _Clocks[i];
				}
				break;
			case MENU_SOUND:
				_Settings.bSound = !_Settings.bSound;
				break;
			case MENU_SHOWFPS:
				_Settings.bShowFps = !_Settings.bShowFps;
				break;
			case MENU_VSYNC:
				_Settings.bVsync = !_Settings.bVsync;
				break;
			case MENU_ANALOG:
				_Settings.bAnalog = !_Settings.bAnalog;
				break;
			case MENU_MEAUDIO:
				_Settings.bMeAudio = !_Settings.bMeAudio;
				PspMeAudioSetUseMe(_Settings.bMeAudio);
				break;
			case MENU_GPUPALETTE:
				_Settings.bGpuPalette = !_Settings.bGpuPalette;
				PspVideoSetGpuPalette(_Settings.bGpuPalette);
				break;
			case MENU_RESET:
				if (iDelta == 2)
				{
					_Snes.SoftReset();
					goto done;
				}
				break;
			case MENU_LOADROM:
				if (iDelta == 2)
				{
					std::string Path = _BrowseForRom();
					if (!Path.empty())
					{
						std::string Error;
						if (_LoadRom(Path, &Error)) goto done;
						_MessageBox(Error.c_str(), COLOR_BAD);
						if (!_bRomLoaded)
						{
							// nothing to go back to: keep browsing until a rom loads
							while (!_bRomLoaded && !_bExitRequested)
							{
								Path = _BrowseForRom();
								if (!Path.empty() && !_LoadRom(Path, &Error)) _MessageBox(Error.c_str(), COLOR_BAD);
							}
							goto done;
						}
					}
					_ReadButtons(NULL, NULL);
				}
				break;
			case MENU_EXIT:
				if (iDelta == 2)
				{
					_bExitRequested = TRUE;
				}
				break;
			}
		}

		_BeginUiFrame(TRUE);
		_DrawPanel("SNGEXticle", "X:select  LEFT/RIGHT:change  O:back");
		{
			const char *pTitle = _Rom.GetRomTitle();
			snprintf(Line, sizeof(Line), "%.21s", pTitle ? pTitle : "");
			PspVideoText(428 - PspVideoTextWidth(Line), 24, COLOR_DIM, Line);
		}

		for (int i = 0; i < MENU_NUM; i++)
		{
			Int32 iY = 42 + i * 10 + (i >= MENU_SCALE ? 4 : 0) + (i >= MENU_RESET ? 4 : 0);
			Uint32 uColor = (i == _iSel) ? COLOR_HILITE : COLOR_TEXT;
			switch (i)
			{
			case MENU_RESUME:    snprintf(Line, sizeof(Line), "Resume game"); break;
			case MENU_SAVESTATE: snprintf(Line, sizeof(Line), "Save state"); break;
			case MENU_LOADSTATE: snprintf(Line, sizeof(Line), "Load state%s", _FileExists(_StatePath(_Settings.iSlot)) ? "" : "  (empty)"); break;
			case MENU_SLOT:      snprintf(Line, sizeof(Line), "State slot        %d", _Settings.iSlot); break;
			case MENU_SCALE:     snprintf(Line, sizeof(Line), "Screen size       %s", _ScaleNames[_Settings.iScale]); break;
			case MENU_FILTER:    snprintf(Line, sizeof(Line), "Smoothing         %s", _Settings.bFilter ? "on" : "off"); break;
			case MENU_FRAMESKIP:
				if (_Settings.iFrameSkip < 0) snprintf(Line, sizeof(Line), "Frame skip        auto");
				else snprintf(Line, sizeof(Line), "Frame skip        %d", _Settings.iFrameSkip);
				break;
			case MENU_CPU:       snprintf(Line, sizeof(Line), "CPU clock         %d MHz", _Settings.iCpuMhz); break;
			case MENU_SOUND:     snprintf(Line, sizeof(Line), "Sound             %s", _Settings.bSound ? "on" : "off"); break;
			case MENU_SHOWFPS:   snprintf(Line, sizeof(Line), "Show FPS          %s", _Settings.bShowFps ? "on" : "off"); break;
			case MENU_VSYNC:     snprintf(Line, sizeof(Line), "Wait for VSync    %s", _Settings.bVsync ? "on" : "off"); break;
			case MENU_ANALOG:    snprintf(Line, sizeof(Line), "Analog as D-pad   %s", _Settings.bAnalog ? "on" : "off"); break;
			case MENU_MEAUDIO:
				// the Media Engine mixes the sound and does the colour math
				snprintf(Line, sizeof(Line), "Media Engine      %s", PspMeAudioUsingMe() ? "on" :
					(_Settings.bMeAudio ? "off (unavailable)" : "off"));
				break;
			case MENU_GPUPALETTE: snprintf(Line, sizeof(Line), "Palette lookup    %s", _Settings.bGpuPalette ? "GPU" : "CPU"); break;
			case MENU_RESET:     snprintf(Line, sizeof(Line), "Reset game"); break;
			case MENU_LOADROM:   snprintf(Line, sizeof(Line), "Load another ROM"); break;
			case MENU_EXIT:      snprintf(Line, sizeof(Line), "Exit to the PSP menu"); break;
			}
			if (i == _iSel) PspVideoText(52, iY, COLOR_HILITE, ">");
			PspVideoText(64, iY, uColor, Line);
		}
		if (pStatus) PspVideoText(240 - PspVideoTextWidth(pStatus) / 2, 226, uStatusColor, pStatus);
		_EndUiFrame();
	}

done:
	_SaveSettings();
	_SetCpuClock(_Settings.iCpuMhz);
	PspSoundFlush();
	PspSoundSetEnabled(_Settings.bSound);
	_ReadButtons(NULL, NULL);
	return !_bExitRequested;
}

//
// game loop
//

static void _RunGame()
{
	const Bool bPal = (_Rom.m_eVideoType == SNROM_VIDEO_PAL);
	const Uint32 uFrameRate = bPal ? 50 : 60;
	// one frame in microseconds (NTSC SNES: 60.099 Hz, PAL: 50.007 Hz)
	const Uint32 uFrameUs = bPal ? 19997 : 16639;
	const Int32 iTargetQueue = PSPSOUND_RATE / 10;		// ~100ms of audio queued
	Uint64 uNextFrame = _TimeUs();
	Uint64 uFpsStart = uNextFrame;
	Uint32 uSampleFrac = 0;
	Int32 nSkipped = 0, nFpsFrames = 0, nFpsDrawn = 0;
	char FpsText[48] = "";
	Uint32 uFrame = 0;

	_SetCpuClock(_Settings.iCpuMhz);
	PspSoundFlush();
	PspSoundSetEnabled(_Settings.bSound);

	while (!_bExitRequested)
	{
		SceCtrlData Data;
		Uint32 uButtons = _ReadButtons(NULL, &Data);
		Emu::SysInputT Input;
		Bool bDraw;
		int i;

		if ((uButtons & MENU_COMBO) == MENU_COMBO)
		{
			if (!_RunMenu()) break;
			uNextFrame = uFpsStart = _TimeUs();
			nFpsFrames = nFpsDrawn = 0;
			continue;
		}

		Input.uPad[0] = _MapToSnes(uButtons, Data);
		for (i = 1; i < EMUSYS_DEVICE_NUM; i++) Input.uPad[i] = EMUSYS_DEVICE_DISCONNECTED;

		// decide whether to draw this frame
		Uint64 uNow = _TimeUs();
		if (_Settings.iFrameSkip < 0)
		{
			// auto: skip drawing while behind schedule, but draw at least every 6th frame
			bDraw = (uNow <= uNextFrame + uFrameUs) || nSkipped >= 5;
		} else
		{
			bDraw = nSkipped >= _Settings.iFrameSkip;
		}

		// audio samples for this frame, nudged to keep the queue near its target
		uSampleFrac += PSPSOUND_RATE;
		_MixBuffer.m_nFrameSamples = uSampleFrac / uFrameRate;
		uSampleFrac %= uFrameRate;
		if (_Settings.bSound)
		{
			Int32 iQueued = PspSoundQueued();
			if (iQueued < iTargetQueue / 2) _MixBuffer.m_nFrameSamples += 8;
			else if (iQueued > iTargetQueue * 2) _MixBuffer.m_nFrameSamples -= 8;
		}

		// the game sees the deterministic envelope-only mixer; the full mixer is an output stage
		if (bDraw) PspVideoBeginFrame();
		_Snes.ExecuteFrame(&Input, bDraw ? &_Surface : NULL, NULL, Emu::System::MODE_ACCURATEDETERMINISTIC);
		PspMeAudioFrame(&_MixBuffer, _MixBuffer.m_nFrameSamples);
		uFrame++;
		nFpsFrames++;

		if (bDraw)
		{
			nSkipped = 0;
			nFpsDrawn++;
			PspVideoDrawFrame(SCREEN_LINES, (PspScaleE)_Settings.iScale, _Settings.bFilter, FALSE);
			if (_Settings.bShowFps)
			{
				PspVideoSync();
				PspVideoText(4, 4, COLOR_HILITE, FpsText);
			}
			PspVideoFlip(_Settings.bVsync);
		} else
		{
			nSkipped++;
		}

		// fps counter, once a second
		uNow = _TimeUs();
		if (uNow - uFpsStart >= 1000000)
		{
			Uint32 uTenths = (Uint32)((Uint64)nFpsFrames * 10000000 / (uNow - uFpsStart));
			snprintf(FpsText, sizeof(FpsText), "%u.%u fps (%d drawn)", (unsigned)(uTenths / 10), (unsigned)(uTenths % 10), (int)nFpsDrawn);
			uFpsStart = uNow;
			nFpsFrames = nFpsDrawn = 0;
		}

		// pace to the console's frame rate
		uNextFrame += uFrameUs;
		if (uNow < uNextFrame)
		{
			Uint32 uWait = (Uint32)(uNextFrame - uNow);
			if (uWait > 1000) sceKernelDelayThread(uWait - 500);
		} else
		if (uNow - uNextFrame > uFrameUs * 8)
		{
			// far behind (too slow even with frame skip): don't try to catch up
			uNextFrame = uNow;
		}

		// battery ram is written when the game changes it (checked every few seconds)
		if ((uFrame & 255) == 0) _WriteSram(FALSE);
	}
}

//
// benchmark mode
//

static Uint16 _ParseButtons(const char *pStr)
{
	Uint16 uPad = 0;
	for (; *pStr && !isspace((unsigned char)*pStr); pStr++)
	{
		switch (*pStr)
		{
		case 'B': uPad |= PAD_B; break;
		case 'Y': uPad |= PAD_Y; break;
		case 's': uPad |= PAD_SELECT; break;
		case 'S': uPad |= PAD_START; break;
		case 'U': uPad |= PAD_UP; break;
		case 'D': uPad |= PAD_DOWN; break;
		case 'L': uPad |= PAD_LEFT; break;
		case 'R': uPad |= PAD_RIGHT; break;
		case 'A': uPad |= PAD_A; break;
		case 'X': uPad |= PAD_X; break;
		case 'l': uPad |= PAD_L; break;
		case 'r': uPad |= PAD_R; break;
		}
	}
	return uPad;
}

struct BenchInputT
{
	int		iFirst, iLast;
	Uint16	uPad;
};

// hashes the benchmark's audio the way snheadless does (FNV-1a over little-endian L,R samples)
class CBenchMixBuffer : public CMixBuffer
{
public:
	Uint64	m_uHash;

	CBenchMixBuffer() : m_uHash(1469598103934665603ULL) {}
	void Hash(Int16 iSample)
	{
		m_uHash = (m_uHash ^ (Uint8)iSample) * 1099511628211ULL;
		m_uHash = (m_uHash ^ (Uint8)(iSample >> 8)) * 1099511628211ULL;
	}
	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
	{
		*puSampleRate = PSPSOUND_RATE;
		*pnSampleBits = 16;
		*pnChannels = 2;
	}
	virtual Int32 GetOutputSamples() {return 0;}
	virtual void OutputSamplesMono(Int16 *pSamples, Int32 nSamples) {OutputSamplesStereo(pSamples, pSamples, nSamples);}
	virtual void OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
	{
		for (Int32 i = 0; i < nSamples; i++)
		{
			Hash(pLeft[i]);
			Hash(pRight[i]);
		}
	}
};

static void _BenchOut(FILE *pFile, const char *pText)
{
	printf("%s", pText);
	if (pFile) fputs(pText, pFile);
}

static void _RunBenchmark(const std::string &ListFile)
{
	FILE *pList = fopen(ListFile.c_str(), "r");
	FILE *pOut = fopen((_AppDir + "BENCH_RESULT.TXT").c_str(), "w");
	char Line[2048], Text[256];

	if (!pList) return;
	_bBenchMode = TRUE;
	_SetCpuClock(_Settings.iCpuMhz);
	PspSoundSetEnabled(FALSE);

	snprintf(Text, sizeof(Text), "cpu %d MHz\n", scePowerGetCpuClockFrequency());
	_BenchOut(pOut, Text);

	while (fgets(Line, sizeof(Line), pList) && !_bExitRequested)
	{
		std::vector<std::string> Args;
		std::vector<BenchInputT> Inputs;
		std::vector<int> Shots;
		std::string Error;
		Bool bHash = FALSE, bDraw = TRUE, bCpuMix = FALSE, bCpuPalette = FALSE, bCpuMath = FALSE;
		int nFrames = 600;
		char *p = Line;

		// split into words
		while (*p)
		{
			while (*p && isspace((unsigned char)*p)) p++;
			if (!*p) break;
			char *pStart = p;
			while (*p && !isspace((unsigned char)*p)) p++;
			Args.push_back(std::string(pStart, p - pStart));
		}
		if (Args.empty() || Args[0][0] == '#') continue;
		if (Args.size() > 1) nFrames = atoi(Args[1].c_str());
		for (size_t i = 2; i < Args.size(); i++)
		{
			if (Args[i] == "--hash") bHash = TRUE;
			else if (Args[i] == "--nodraw") bDraw = FALSE;
			else if (Args[i] == "--cpumix") bCpuMix = TRUE;
			else if (Args[i] == "--cpupalette") bCpuPalette = TRUE;
			else if (Args[i] == "--cpumath") bCpuMath = TRUE;
			else if (Args[i] == "--shot" && i + 1 < Args.size()) Shots.push_back(atoi(Args[++i].c_str()));
			else if (Args[i] == "--input" && i + 1 < Args.size())
			{
				const char *pSpec = Args[++i].c_str();
				const char *pColon = strchr(pSpec, ':');
				const char *pDash = strchr(pSpec, '-');
				BenchInputT Event;
				if (!pColon) continue;
				Event.iFirst = atoi(pSpec);
				Event.iLast = (pDash && pDash < pColon) ? atoi(pDash + 1) : Event.iFirst;
				Event.uPad = _ParseButtons(pColon + 1);
				Inputs.push_back(Event);
			}
		}

		std::string RomPath = Args[0];
		if (RomPath.find(':') == std::string::npos) RomPath = _AppDir + RomPath;
		if (!_LoadRom(RomPath, &Error))
		{
			snprintf(Text, sizeof(Text), "%s: %s\n", RomPath.c_str(), Error.c_str());
			_BenchOut(pOut, Text);
			continue;
		}
		snprintf(Text, sizeof(Text), "title: %.21s\n", _Rom.GetRomTitle() ? _Rom.GetRomTitle() : "?");
		_BenchOut(pOut, Text);

		Uint32 uFrameRate = (_Rom.m_eVideoType == SNROM_VIDEO_PAL) ? 50 : 60;
		Uint32 uSampleFrac = 0;
		CBenchMixBuffer BenchAudio;
		Bool bOnMe = PspMeAudioSetUseMe(_Settings.bMeAudio && !bCpuMix);
		PspVideoSetGpuPalette(_Settings.bGpuPalette && !bCpuPalette);
		PspMeBlendSetEnabled(!bCpuMath);
		snprintf(Text, sizeof(Text), "mixer: %s, palette: %s, color math: %s\n", bOnMe ? "media engine" : "main cpu",
			PspVideoGetGpuPalette() ? "gpu" : "cpu", PspMeBlendUsingMe() ? "media engine" : "main cpu");
		_BenchOut(pOut, Text);
		Uint64 uStart = _TimeUs();

		for (int iFrame = 0; iFrame < nFrames && !_bExitRequested; iFrame++)
		{
			Emu::SysInputT Input;
			Input.uPad[0] = 0;
			for (size_t e = 0; e < Inputs.size(); e++)
			{
				if (iFrame >= Inputs[e].iFirst && iFrame <= Inputs[e].iLast) Input.uPad[0] |= Inputs[e].uPad;
			}
			for (int e = 1; e < EMUSYS_DEVICE_NUM; e++) Input.uPad[e] = EMUSYS_DEVICE_DISCONNECTED;

			uSampleFrac += PSPSOUND_RATE;
			_MixBuffer.m_nFrameSamples = uSampleFrac / uFrameRate;
			uSampleFrac %= uFrameRate;

			if (bDraw) PspVideoBeginFrame();
			_Snes.ExecuteFrame(&Input, bDraw ? &_Surface : NULL, NULL, Emu::System::MODE_ACCURATEDETERMINISTIC);
			PspMeAudioFrame(&BenchAudio, _MixBuffer.m_nFrameSamples);

			// the finished frame as the GPU builds it (with GPU palette lookup, the emulator's own
			// surface lacks the 8-bit lines)
			const Uint8 *pFrame = NULL;
			Bool bShot = FALSE;
			for (size_t e = 0; e < Shots.size(); e++) if (Shots[e] == iFrame) bShot = TRUE;
			if (bDraw && (bHash || bShot)) pFrame = (const Uint8 *)PspVideoReadFrame(SCREEN_LINES);

			if (bDraw && bHash)
			{
				// same hash as snheadless, which renders B,G,R,A; this frame is R,G,B,A. The emulator
				// always outputs alpha 0, and the frame buffer's alpha byte is the GPU's stencil, so
				// 0 is hashed for it.
				Uint64 uHash = 1469598103934665603ULL;
				for (int y = 0; y < SCREEN_LINES; y++)
				{
					const Uint8 *pLine = pFrame + y * PSPVIDEO_TEX_W * 4;
					for (int x = 0; x < 256; x++, pLine += 4)
					{
						uHash = (uHash ^ pLine[2]) * 1099511628211ULL;
						uHash = (uHash ^ pLine[1]) * 1099511628211ULL;
						uHash = (uHash ^ pLine[0]) * 1099511628211ULL;
						uHash = (uHash ^ 0) * 1099511628211ULL;
					}
				}
				snprintf(Text, sizeof(Text), "frame %d %016llx\n", iFrame, (unsigned long long)uHash);
				_BenchOut(pOut, Text);
			}

			if (bDraw && bShot)
			{
				{
					// screenshot as a binary PPM next to EBOOT.PBP
					char Name[64];
					snprintf(Name, sizeof(Name), "SHOT_%05d.PPM", iFrame);
					FILE *pShot = fopen((_AppDir + Name).c_str(), "wb");
					if (pShot)
					{
						fprintf(pShot, "P6 256 %d 255\n", SCREEN_LINES);
						for (int y = 0; y < SCREEN_LINES; y++)
						{
							const Uint8 *pLine = pFrame + y * PSPVIDEO_TEX_W * 4;
							for (int x = 0; x < 256; x++) fwrite(pLine + x * 4, 1, 3, pShot);
						}
						fclose(pShot);
					}
				}
			}

			// show progress every 30 frames (excluded from the timing as far as possible)
			if (bDraw && (iFrame % 30) == 0)
			{
				PspVideoDrawFrame(SCREEN_LINES, PSPSCALE_FIT, FALSE, FALSE);
				PspVideoFlip(FALSE);
			}
		}

		PspMeAudioFinish(&BenchAudio);
		Uint64 uUs = _TimeUs() - uStart;
		Uint32 uHundredths = uUs ? (Uint32)((Uint64)nFrames * 100000000ULL / uUs) : 0;
		snprintf(Text, sizeof(Text), "%d frames in %u.%03us = %u.%02u fps\n", nFrames,
			(unsigned)(uUs / 1000000), (unsigned)((uUs / 1000) % 1000), (unsigned)(uHundredths / 100), (unsigned)(uHundredths % 100));
		_BenchOut(pOut, Text);
		if (bHash)
		{
			snprintf(Text, sizeof(Text), "audio %016llx\n", (unsigned long long)BenchAudio.m_uHash);
			_BenchOut(pOut, Text);
		}
		if (pOut) fflush(pOut);
	}

	fclose(pList);
	if (pOut) fclose(pOut);
}

//
// main
//

int main(int argc, char **argv)
{
	_SetupCallbacks();
	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

	// folder of EBOOT.PBP
	_AppDir = (argc > 0 && argv[0]) ? argv[0] : "ms0:/PSP/GAME/SNGEXticle/";
	_AppDir = _AppDir.substr(0, _AppDir.find_last_of('/') + 1);
	if (_AppDir.empty()) _AppDir = "ms0:/PSP/GAME/SNGEXticle/";

	_LoadSettings();
	PspVideoInit();
	_InitCore();
	PspMeAudioInit(&_Snes, _Settings.bMeAudio);
	PspVideoSetGpuPalette(_Settings.bGpuPalette);

	if (_FileExists(_AppDir + "BENCH.TXT"))
	{
		_RunBenchmark(_AppDir + "BENCH.TXT");
	} else
	{
		PspSoundInit();
		while (!_bRomLoaded && !_bExitRequested)
		{
			std::string Error, Path = _BrowseForRom();
			if (!Path.empty() && !_LoadRom(Path, &Error)) _MessageBox(Error.c_str(), COLOR_BAD);
		}
		_SaveSettings();
		if (_bRomLoaded) _RunGame();
		_WriteSram(FALSE);
		_SaveSettings();
		PspSoundShutdown();
	}

	PspMeAudioShutdown();
	PspVideoShutdown();
	sceKernelExitGame();
	return 0;
}
