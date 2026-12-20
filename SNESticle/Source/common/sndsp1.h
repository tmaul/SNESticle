
#ifndef _SNDSP1_H
#define _SNDSP1_H

#if SNES_DSP1

#include "sndsp.h"

//
// DSP-1 math coprocessor (high level emulation)
//
// Command protocol: the CPU writes a command byte to the data register,
// then the command's 16-bit parameters (low byte first). Once all
// parameters have arrived the command executes and its 16-bit results
// can be read back from the data register (low byte first).
//

#define SNDSP1_MAXPARAMS  8
#define SNDSP1_MAXRESULTS 8

class SNDSP1 : public ISNDSP
{
public:
	enum StateE
	{
		STATE_COMMAND,		// waiting for a command byte
		STATE_PARAMS,		// receiving parameters
		STATE_RESULTS,		// results available to read
		STATE_END,			// raster ended with 8000h, further 8000h words are ignored
	};

	SNDSP1();

	void	Reset();
	void	WriteData(Uint32 uAddr, Uint8 uData);
	Uint8	ReadData(Uint32 uAddr);
	Uint8	ReadStatus(Uint32 uAddr);

private:
	void	Execute();
	void	StartCommand(Uint8 uData);

	// command implementations
	void	CmdMultiply(Bool bPlusOne);
	void	CmdInverse();
	void	CmdTriangle();
	void	CmdRadius();
	void	CmdRange(Bool bPlusOne);
	void	CmdDistance();
	void	CmdRotate();
	void	CmdPolar();
	void	CmdParameter();
	void	CmdRaster();
	void	CmdProject();
	void	CmdTarget();
	void	CmdAttitude(Int32 iMatrix);
	void	CmdObjective(Int32 iMatrix);
	void	CmdSubjective(Int32 iMatrix);
	void	CmdScalar(Int32 iMatrix);
	void	CmdGyrate();

	Uint8	m_eState;
	Uint8	m_uCmd;			// current command
	Uint8	m_uInPos;		// bytes of parameters received
	Uint8	m_uInBytes;		// bytes of parameters expected
	Uint16	m_uOutPos;		// bytes of results read
	Uint16	m_uOutBytes;	// bytes of results available
	Uint16	m_uLastRead;
	Uint8	m_uWriteHeld;	// a 00h byte written during raster output or after its end
	Uint8	m_bWriteHeld;

	Int16	m_In[SNDSP1_MAXPARAMS];
	Int16	m_Out[SNDSP1_MAXRESULTS];

	// attitude matrices A,B,C (Q15)
	Int16	m_Matrix[3][3][3];

	// projection state set by Parameter (02h) and used by Raster/Project/Target
	float	m_fEyeX, m_fEyeY, m_fEyeZ;		// eye position
	float	m_fCenterX, m_fCenterY;			// ground point at screen center
	float	m_fFwdX, m_fFwdY, m_fFwdZ;		// unit view direction (eye -> base point)
	float	m_fRightX, m_fRightY;			// unit screen horizontal axis (on ground plane)
	float	m_fUpX, m_fUpY, m_fUpZ;			// unit screen vertical axis
	float	m_fLes;							// eye to screen distance
	float	m_fCosZ;						// cosine of the zenith angle
	Int16	m_iRaster;						// current raster line for Raster (0Ah)
	Int16	m_iVof, m_iVva;
};

#endif

#endif
