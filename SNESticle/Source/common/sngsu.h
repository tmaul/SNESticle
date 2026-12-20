
#ifndef _SNGSU_H
#define _SNGSU_H

#include "sncoproc.h"

//
// Super FX (GSU) coprocessor
//

#define SNGSU_CACHE_SIZE	512
#define SNGSU_CACHE_LINES	(SNGSU_CACHE_SIZE / 16)

class SNGsu : public SNCoproc
{
public:
	SNGsu();

	// rom and game pak ram as seen by the GSU
	void	SetMemory(const Uint8 *pRom, Uint32 uRomBytes, Uint8 *pRam, Uint32 uRamBytes);

	virtual void	Reset();
	virtual Bool	IsIO(Uint32 uAddr);
	virtual Uint8	ReadIO(Uint32 uAddr);
	virtual void	WriteIO(Uint32 uAddr, Uint8 uData);
	virtual void	Run(Int32 nCycles);
	virtual Bool	GetIRQ() {return m_bIRQ && !(m_uCFGR & 0x80);}

	Bool	IsRunning() const {return m_bGo;}

private:
	// memory
	Uint8	ReadBus(Uint32 uBank, Uint32 uAddr);
	Uint8	ReadRom(Uint32 uBank, Uint32 uAddr);
	Uint8	ReadRam(Uint32 uAddr);
	void	WriteRam(Uint32 uAddr, Uint8 uData);
	Uint16	ReadRamWord(Uint32 uAddr);
	void	WriteRamWord(Uint32 uAddr, Uint16 uData);

	// instruction fetch: a code cache hit is inlined, everything else goes to FetchByteSlow
	Uint8	FetchByte()
	{
		Uint16 uAddr = m_R[15];
		Uint32 uIndex = uAddr & (SNGSU_CACHE_SIZE - 1);
		if ((Uint16)(uAddr - m_uCBR) < SNGSU_CACHE_SIZE && (m_uCacheValid & (1u << (uIndex >> 4))))
		{
			m_R[15] = (Uint16)(uAddr + 1);
			m_nCycles += 1;
			return m_Cache[uIndex];
		}
		return FetchByteSlow();
	}
	Uint8	FetchByteSlow();
	void	FetchPipe();
	void	Start();
	void	Stop();
	void	FlushCache(Uint16 uBase);

	// execution
	void	Step();
	void	SetReg(Uint32 iReg, Uint16 uValue);
	void	SetSZ(Uint16 uValue);
	void	EndOp();

	// bitmap
	Uint32	PixelRowAddr(Uint32 x, Uint32 y, Uint32 *pBpp);
	void	Plot();
	Uint8	ReadPixel();
	void	SetColor(Uint8 uData);

	// registers
	Uint16	m_R[16];
	Uint16	m_uJumpTarget;
	Bool	m_bJump;

	// flags
	Bool	m_bZ, m_bCY, m_bS, m_bOV;
	Bool	m_bGo;
	Bool	m_bAlt1, m_bAlt2, m_bB;
	Bool	m_bIRQ;
	Uint8	m_uSreg, m_uDreg;

	Uint8	m_uPipe;			// prefetched opcode byte
	Uint8	m_uLatch;			// low byte latch for snes writes to R0-R15

	Uint8	m_uPBR, m_uROMBR, m_uRAMBR;
	Uint16	m_uCBR;
	Uint8	m_uSCBR, m_uSCMR, m_uCFGR, m_uCLSR, m_uBRAMR;
	Uint8	m_uCOLR, m_uPOR;
	Uint16	m_uRamAddr;			// last ram address used by a load (for SBK)

	Uint8	m_Cache[SNGSU_CACHE_SIZE];
	Uint32	m_uCacheValid;		// one bit per 16-byte line

	Int32	m_iBudget;			// master cycles available
	Int32	m_nCycles;			// gsu cycles used by the current instruction

	const Uint8	*m_pRom;
	Uint32		m_uRomBytes;
	Uint8		*m_pRam;
	Uint32		m_uRamMask;
};

#endif
