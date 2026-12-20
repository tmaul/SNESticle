
#ifndef _SNSA1_H
#define _SNSA1_H

#include "sncoproc.h"

//
// SA-1 coprocessor (second 65C816 at 10.74MHz plus memory mapper, timer,
// arithmetic unit, DMA and character conversion).
//
// Written from the public hardware documentation (fullsnes, SNES dev manual).
// The SA-1 CPU reuses the main 65C816 core with its own register and
// memory-map state.
//

#define SNSA1_IRAM_SIZE		0x800

class SNSa1 : public SNCoproc
{
public:
	SNSa1();

	// rom, BW-RAM and the SNES cpu whose memory map the SA-1 mapper controls
	void	SetMemory(const Uint8 *pRom, Uint32 uRomBytes, Uint8 *pBwRam, Uint32 uBwRamBytes, SNCpuT *pSnesCpu);

	virtual void	Reset();
	virtual Bool	IsIO(Uint32 uAddr);
	virtual Uint8	ReadIO(Uint32 uAddr);
	virtual void	WriteIO(Uint32 uAddr, Uint8 uData);
	virtual void	Run(Int32 nCycles);
	virtual Bool	GetIRQ();

	SNCpuT	*GetCpu() {return &m_Cpu;}

private:
	// memory mapping
	void	MapSnes();
	void	MapSa1();
	Uint32	RomOffset(Uint32 uAddr) const;
	Uint8	*RomPtr(Uint32 uAddr) const;
	Uint8	*BwRamBlock(Uint32 uBlock) const;

	// SA-1 cpu bus
	static Uint8 SNCPU_TRAPFUNC	Sa1Read(SNCpuT *pCpu, Uint32 uAddr);
	static void SNCPU_TRAPFUNC	Sa1Write(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
	Uint8	ReadBitmap(Uint32 uOffset);
	void	WriteBitmap(Uint32 uOffset, Uint8 uData);

	Uint8	ReadReg(Uint32 uAddr, Bool bSa1);
	void	WriteReg(Uint32 uAddr, Uint8 uData);

	// interrupts
	void	UpdateSa1IRQ();
	void	Interrupt(Uint16 uVector);
	void	ResetCpu();

	// idle loop detection
	Bool	IsIdle();
	Uint32	PeekIdle(Uint32 uAddr);

	// timer
	Int32	DotsToTimerEvent() const;
	void	AdvanceTimer(Int32 nUnits);

	// units
	void	DoMath();
	void	DoDMA();
	void	CharConvRow(Uint32 uRow);
	void	UpdateVarLen();

	SNCpuT			m_Cpu;
	SNCpuT			*m_pSnesCpu;

	const Uint8		*m_pRom;
	Uint32			m_uRomBytes;
	Uint8			*m_pBwRam;
	Uint32			m_uBwRamMask;

	// I-RAM: 2K, padded to one cpu page so it can be mapped directly at 0000-1FFF
	Uint8			m_IRam[0x2000];

	Int32			m_iBudget;		// SA-1 cpu time units still to run (3 per master clock)
	Bool			m_bNmiPending;

	// control
	Uint8	m_uCCNT, m_uSIE, m_uSCNT, m_uCIE;
	Uint8	m_uSFR, m_uCFR;
	Uint16	m_uCRV, m_uCNV, m_uCIV, m_uSNV, m_uSIV;

	// memory control
	Uint8	m_uXB[4];
	Uint8	m_uBMAPS, m_uBMAP, m_uSBWE, m_uCBWE, m_uBWPA, m_uSIWP, m_uCIWP, m_uBBF;

	// timer
	Uint8	m_uTMC;
	Uint16	m_uHCNT, m_uVCNT;
	Uint32	m_uTimerPos;		// current position in dots
	Int32	m_iTimerFrac;		// time units towards the next dot
	Uint16	m_uHLatch, m_uVLatch;

	// dma
	Uint8	m_uDCNT, m_uCDMA;
	Uint32	m_uSDA, m_uDDA;
	Uint16	m_uDTC;
	Uint8	m_Brf[16];
	Uint32	m_uBrfLine;

	// arithmetic
	Uint8	m_uMCNT;
	Uint16	m_uMA, m_uMB;
	Int64	m_iMR;
	Uint8	m_uOF;

	// variable-length bit reader
	Uint8	m_uVBD;
	Uint32	m_uVDA;
	Uint32	m_uVBit;
	Uint16	m_uVDP;
};

#endif
