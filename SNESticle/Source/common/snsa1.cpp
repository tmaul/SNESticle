
//
// SA-1 coprocessor
//
// Written from the public hardware documentation (fullsnes, SNES dev manual).
//
// Timing model: the SA-1 cpu runs at half the master clock. It reuses the
// 65C816 core, which counts time in master-clock units of 6 per fast cycle,
// so every SNES master clock gives the SA-1 three core units, and a 10.74MHz
// memory access costs 6 units (BW-RAM, at half that rate, costs 12).
//
// Not emulated: SNES-side vector override (only used by Jumpin Derby),
// write protection of BW-RAM / I-RAM, bus contention between the two cpus,
// and character conversion type 1 (only its IRQ is raised).
//

#include <string.h>
#include "types.h"
extern "C" {
#include "sncpu.h"
}
#include "snsa1.h"

#define SA1_UNITS_PER_MASTER	3
#define SA1_UNITS_PER_DOT		(4 * SA1_UNITS_PER_MASTER)
#define SA1_SPEED_FAST			6
#define SA1_SPEED_BWRAM			12
#define SA1_IDLE_CHECK_UNITS	1024

// CFR / CIE / CIC bits
#define SA1_INT_NMI		0x10
#define SA1_INT_DMA		0x20
#define SA1_INT_TIMER	0x40
#define SA1_INT_SNES	0x80

// SFR / SIE / SIC bits
#define SNES_INT_CHARDMA	0x20
#define SNES_INT_SA1		0x80

SNSa1::SNSa1()
{
	m_pRom = NULL;
	m_uRomBytes = 0;
	m_pBwRam = NULL;
	m_uBwRamMask = 0;
	m_pSnesCpu = NULL;
	SNCPUNew(&m_Cpu);
	m_Cpu.pUserData = this;
	Reset();
}

void SNSa1::SetMemory(const Uint8 *pRom, Uint32 uRomBytes, Uint8 *pBwRam, Uint32 uBwRamBytes, SNCpuT *pSnesCpu)
{
	Uint32 uSize = 0x2000;

	m_pRom      = pRom;
	m_uRomBytes = uRomBytes;
	m_pBwRam    = pBwRam;
	m_pSnesCpu  = pSnesCpu;

	// BW-RAM mirrors on a power of two, at least one cpu page (the backing buffer is 256K)
	while (uSize < uBwRamBytes && uSize < 0x40000) uSize <<= 1;
	m_uBwRamMask = uSize - 1;

	MapSnes();
	MapSa1();
}

void SNSa1::Reset()
{
	memset(m_IRam, 0, sizeof(m_IRam));

	m_iBudget     = 0;
	m_bNmiPending = FALSE;

	m_uCCNT = 0x20;		// SA-1 held in reset
	m_uSIE = m_uSCNT = m_uCIE = 0;
	m_uSFR = m_uCFR = 0;
	m_uCRV = m_uCNV = m_uCIV = m_uSNV = m_uSIV = 0;

	m_uXB[0] = 0; m_uXB[1] = 1; m_uXB[2] = 2; m_uXB[3] = 3;
	m_uBMAPS = m_uBMAP = m_uSBWE = m_uCBWE = m_uSIWP = m_uCIWP = m_uBBF = 0;
	m_uBWPA = 0xFF;

	m_uTMC = 0;
	m_uHCNT = m_uVCNT = 0;
	m_uTimerPos = 0;
	m_iTimerFrac = 0;
	m_uHLatch = m_uVLatch = 0;

	m_uDCNT = m_uCDMA = 0;
	m_uSDA = m_uDDA = 0;
	m_uDTC = 0;
	memset(m_Brf, 0, sizeof(m_Brf));
	m_uBrfLine = 0;

	m_uMCNT = 0;
	m_uMA = m_uMB = 0;
	m_iMR = 0;
	m_uOF = 0;

	m_uVBD = 0;
	m_uVDA = 0;
	m_uVBit = 0;
	m_uVDP = 0;

	SNCPUResetCounters(&m_Cpu);
	SNCPUResetRegs(&m_Cpu);
	m_Cpu.uSignal = 0;

	if (m_pRom)
	{
		MapSnes();
		MapSa1();
	}
}

//
// memory mapping
//

Uint32 SNSa1::RomOffset(Uint32 uAddr) const
{
	Uint32 uBank = (uAddr >> 16) & 0xFF;
	Uint32 uOffset;

	if (uBank >= 0xC0)
	{
		// hirom c0-ff: four 1MB windows selected by CXB..FXB
		uOffset = ((Uint32)(m_uXB[(uBank >> 4) & 3] & 7) << 20) | ((uBank & 0x0F) << 16) | (uAddr & 0xFFFF);
	} else
	{
		// lorom 00-1f, 20-3f, 80-9f, a0-bf
		Uint32 uIndex = ((uBank >> 5) & 1) | ((uBank >> 6) & 2);
		Uint32 uBlock = (m_uXB[uIndex] & 0x80) ? (m_uXB[uIndex] & 7) : uIndex;
		uOffset = (uBlock << 20) | ((uBank & 0x1F) << 15) | (uAddr & 0x7FFF);
	}

	if (m_uRomBytes && uOffset >= m_uRomBytes) uOffset %= m_uRomBytes;
	return uOffset;
}

Uint8 *SNSa1::RomPtr(Uint32 uAddr) const
{
	return (Uint8 *)m_pRom + RomOffset(uAddr);
}

Uint8 *SNSa1::BwRamBlock(Uint32 uBlock) const
{
	return m_pBwRam + ((uBlock << 13) & m_uBwRamMask);
}

// banks of the SNES cpu that the SA-1 mapper controls
void SNSa1::MapSnes()
{
	SNCpuT *pCpu = m_pSnesCpu;
	Uint32 uBank, uPage;

	if (!pCpu || !m_pRom || !m_pBwRam) return;

	for (uBank = 0; uBank < 0x100; uBank++)
	{
		Uint32 uBase = uBank << 16;

		if ((uBank & 0x40) == 0)
		{
			// 00-3f / 80-bf
			SNCPUSetBank(pCpu, uBase | 0x6000, 0x2000, BwRamBlock(m_uBMAPS & 0x1F), TRUE);
			for (uPage = 0x8000; uPage < 0x10000; uPage += 0x2000)
			{
				SNCPUSetBank(pCpu, uBase | uPage, 0x2000, RomPtr(uBase | uPage), FALSE);
			}
		} else
		if (uBank >= 0x40 && uBank <= 0x4F)
		{
			for (uPage = 0; uPage < 0x10000; uPage += 0x2000)
			{
				SNCPUSetBank(pCpu, uBase | uPage, 0x2000, m_pBwRam + (((uBank & 0x0F) << 16 | uPage) & m_uBwRamMask), TRUE);
			}
		} else
		if (uBank >= 0xC0)
		{
			for (uPage = 0; uPage < 0x10000; uPage += 0x2000)
			{
				SNCPUSetBank(pCpu, uBase | uPage, 0x2000, RomPtr(uBase | uPage), FALSE);
			}
		}
	}
}

void SNSa1::MapSa1()
{
	SNCpuT *pCpu = &m_Cpu;
	Uint32 uBank, uPage;

	if (!m_pRom || !m_pBwRam) return;

	// everything not mapped below goes through the trap handlers
	SNCPUSetTrap(pCpu, 0, SNCPU_MEM_SIZE, Sa1Read, Sa1Write);
	SNCPUSetMemSpeed(pCpu, 0, SNCPU_MEM_SIZE, SA1_SPEED_FAST);

	for (uBank = 0; uBank < 0x100; uBank++)
	{
		Uint32 uBase = uBank << 16;

		if ((uBank & 0x40) == 0)
		{
			// I-RAM at 0000-07ff (the rest of the page is padding)
			SNCPUSetBank(pCpu, uBase | 0x0000, 0x2000, m_IRam, TRUE);

			// BW-RAM block, or the bitmap view of BW-RAM (trapped)
			if (!(m_uBMAP & 0x80))
			{
				SNCPUSetBank(pCpu, uBase | 0x6000, 0x2000, BwRamBlock(m_uBMAP & 0x1F), TRUE);
			}
			SNCPUSetMemSpeed(pCpu, uBase | 0x6000, 0x2000, SA1_SPEED_BWRAM);

			for (uPage = 0x8000; uPage < 0x10000; uPage += 0x2000)
			{
				SNCPUSetBank(pCpu, uBase | uPage, 0x2000, RomPtr(uBase | uPage), FALSE);
			}
		} else
		if (uBank >= 0x40 && uBank <= 0x4F)
		{
			for (uPage = 0; uPage < 0x10000; uPage += 0x2000)
			{
				SNCPUSetBank(pCpu, uBase | uPage, 0x2000, m_pBwRam + (((uBank & 0x0F) << 16 | uPage) & m_uBwRamMask), TRUE);
			}
			SNCPUSetMemSpeed(pCpu, uBase, 0x10000, SA1_SPEED_BWRAM);
		} else
		if (uBank >= 0x60 && uBank <= 0x6F)
		{
			SNCPUSetMemSpeed(pCpu, uBase, 0x10000, SA1_SPEED_BWRAM);
		} else
		if (uBank >= 0xC0)
		{
			for (uPage = 0; uPage < 0x10000; uPage += 0x2000)
			{
				SNCPUSetBank(pCpu, uBase | uPage, 0x2000, RomPtr(uBase | uPage), FALSE);
			}
		}
	}
}

//
// bitmap view of BW-RAM (60-6f, and 6000-7fff when BMAP.7 is set)
//

Uint8 SNSa1::ReadBitmap(Uint32 uOffset)
{
	if (m_uBBF & 0x80)
	{
		// 2 bits per pixel, leftmost pixel in the low bits
		Uint8 uByte = m_pBwRam[(uOffset >> 2) & m_uBwRamMask];
		return (uByte >> ((uOffset & 3) * 2)) & 3;
	} else
	{
		Uint8 uByte = m_pBwRam[(uOffset >> 1) & m_uBwRamMask];
		return (uByte >> ((uOffset & 1) * 4)) & 15;
	}
}

void SNSa1::WriteBitmap(Uint32 uOffset, Uint8 uData)
{
	if (m_uBBF & 0x80)
	{
		Uint8 *pByte = &m_pBwRam[(uOffset >> 2) & m_uBwRamMask];
		Uint32 uShift = (uOffset & 3) * 2;
		*pByte = (Uint8)((*pByte & ~(3 << uShift)) | ((uData & 3) << uShift));
	} else
	{
		Uint8 *pByte = &m_pBwRam[(uOffset >> 1) & m_uBwRamMask];
		Uint32 uShift = (uOffset & 1) * 4;
		*pByte = (Uint8)((*pByte & ~(15 << uShift)) | ((uData & 15) << uShift));
	}
}

//
// SA-1 cpu trap handlers
//

Uint8 SNCPU_TRAPFUNC SNSa1::Sa1Read(SNCpuT *pCpu, Uint32 uAddr)
{
	SNSa1 *pSa1 = (SNSa1 *)pCpu->pUserData;
	Uint32 uBank = (uAddr >> 16) & 0xFF;
	Uint32 uLo = uAddr & 0xFFFF;

	if ((uBank & 0x40) == 0)
	{
		if (uLo >= 0x3000 && uLo < 0x3800) return pSa1->m_IRam[uLo & 0x7FF];
		if (uLo >= 0x2200 && uLo < 0x2400) return pSa1->ReadReg(uLo, TRUE);
		if (uLo >= 0x6000 && uLo < 0x8000) return pSa1->ReadBitmap(((pSa1->m_uBMAP & 0x7F) << 13) | (uLo & 0x1FFF));
		return 0;
	}
	if (uBank >= 0x60 && uBank <= 0x6F)
	{
		return pSa1->ReadBitmap(uAddr & 0xFFFFF);
	}
	return 0;
}

void SNCPU_TRAPFUNC SNSa1::Sa1Write(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
	SNSa1 *pSa1 = (SNSa1 *)pCpu->pUserData;
	Uint32 uBank = (uAddr >> 16) & 0xFF;
	Uint32 uLo = uAddr & 0xFFFF;

	if ((uBank & 0x40) == 0)
	{
		if (uLo >= 0x3000 && uLo < 0x3800) {pSa1->m_IRam[uLo & 0x7FF] = uData; return;}
		if (uLo >= 0x2200 && uLo < 0x2400) {pSa1->WriteReg(uLo, uData); return;}
		if (uLo >= 0x6000 && uLo < 0x8000) {pSa1->WriteBitmap(((pSa1->m_uBMAP & 0x7F) << 13) | (uLo & 0x1FFF), uData); return;}
		return;
	}
	if (uBank >= 0x60 && uBank <= 0x6F)
	{
		pSa1->WriteBitmap(uAddr & 0xFFFFF, uData);
	}
}

//
// SNES-side I/O window
//

Bool SNSa1::IsIO(Uint32 uAddr)
{
	return (uAddr >= 0x2200 && uAddr < 0x2400) || (uAddr >= 0x3000 && uAddr < 0x3800);
}

Uint8 SNSa1::ReadIO(Uint32 uAddr)
{
	if (uAddr >= 0x3000) return m_IRam[uAddr & 0x7FF];
	return ReadReg(uAddr, FALSE);
}

void SNSa1::WriteIO(Uint32 uAddr, Uint8 uData)
{
	if (uAddr >= 0x3000) {m_IRam[uAddr & 0x7FF] = uData; return;}
	WriteReg(uAddr, uData);
}

Bool SNSa1::GetIRQ()
{
	return (m_uSFR & m_uSIE & (SNES_INT_SA1 | SNES_INT_CHARDMA)) != 0;
}

//
// registers
//

Uint8 SNSa1::ReadReg(Uint32 uAddr, Bool bSa1)
{
	if (!bSa1)
	{
		switch (uAddr)
		{
		case 0x2300: return m_uSFR;
		case 0x230E: return 0x23;		// version code (value not documented)
		}
		return 0;
	}

	switch (uAddr)
	{
	case 0x2301: return m_uCFR;
	case 0x2302:
		// reading the low byte latches the counters
		m_uHLatch = (Uint16)(m_uTimerPos % ((m_uTMC & 0x80) ? 512 : 341));
		m_uVLatch = (Uint16)(m_uTimerPos / ((m_uTMC & 0x80) ? 512 : 341));
		return (Uint8)m_uHLatch;
	case 0x2303: return (Uint8)(m_uHLatch >> 8);
	case 0x2304: return (Uint8)m_uVLatch;
	case 0x2305: return (Uint8)(m_uVLatch >> 8);
	case 0x2306: return (Uint8)(m_iMR >> 0);
	case 0x2307: return (Uint8)(m_iMR >> 8);
	case 0x2308: return (Uint8)(m_iMR >> 16);
	case 0x2309: return (Uint8)(m_iMR >> 24);
	case 0x230A: return (Uint8)(m_iMR >> 32);
	case 0x230B: return m_uOF;
	case 0x230C: return (Uint8)m_uVDP;
	case 0x230D:
		{
			Uint8 uData = (Uint8)(m_uVDP >> 8);
			if (m_uVBD & 0x80)
			{
				// auto-increment after the high byte has been read
				m_uVBit += ((m_uVBD - 1) & 15) + 1;
				UpdateVarLen();
			}
			return uData;
		}
	case 0x230E: return 0x23;
	}
	return 0;
}

void SNSa1::WriteReg(Uint32 uAddr, Uint8 uData)
{
	switch (uAddr)
	{
	//
	// SNES side control
	//
	case 0x2200:
		{
			Uint8 uOld = m_uCCNT;
			m_uCCNT = uData;
			m_uCFR = (Uint8)((m_uCFR & 0xF0) | (uData & 0x0F));

			if (uData & 0x80) m_uCFR |= SA1_INT_SNES;
			if (uData & 0x10)
			{
				m_uCFR |= SA1_INT_NMI;
				if (m_uCIE & SA1_INT_NMI) m_bNmiPending = TRUE;
			}
			// leaving reset starts the SA-1 at its reset vector
			if ((uOld & 0x20) && !(uData & 0x20))
			{
				ResetCpu();
			}
			UpdateSa1IRQ();
		}
		break;
	case 0x2201:
		m_uSIE = uData;
		break;
	case 0x2202:
		m_uSFR &= ~(uData & (SNES_INT_SA1 | SNES_INT_CHARDMA));
		break;
	case 0x2203: m_uCRV = (m_uCRV & 0xFF00) | uData; break;
	case 0x2204: m_uCRV = (m_uCRV & 0x00FF) | (uData << 8); break;
	case 0x2205: m_uCNV = (m_uCNV & 0xFF00) | uData; break;
	case 0x2206: m_uCNV = (m_uCNV & 0x00FF) | (uData << 8); break;
	case 0x2207: m_uCIV = (m_uCIV & 0xFF00) | uData; break;
	case 0x2208: m_uCIV = (m_uCIV & 0x00FF) | (uData << 8); break;

	//
	// SA-1 side control
	//
	case 0x2209:
		m_uSCNT = uData;
		m_uSFR = (Uint8)((m_uSFR & (SNES_INT_SA1 | SNES_INT_CHARDMA)) | (uData & 0x5F));
		if (uData & 0x80) m_uSFR |= SNES_INT_SA1;
		break;
	case 0x220A:
		{
			Uint8 uNew = uData & ~m_uCIE;
			m_uCIE = uData;
			// enabling the NMI with a request already latched delivers it
			if ((uNew & SA1_INT_NMI) && (m_uCFR & SA1_INT_NMI)) m_bNmiPending = TRUE;
			UpdateSa1IRQ();
		}
		break;
	case 0x220B:
		m_uCFR &= ~(uData & 0xF0);
		if (uData & SA1_INT_NMI) m_bNmiPending = FALSE;
		UpdateSa1IRQ();
		break;
	case 0x220C: m_uSNV = (m_uSNV & 0xFF00) | uData; break;
	case 0x220D: m_uSNV = (m_uSNV & 0x00FF) | (uData << 8); break;
	case 0x220E: m_uSIV = (m_uSIV & 0xFF00) | uData; break;
	case 0x220F: m_uSIV = (m_uSIV & 0x00FF) | (uData << 8); break;

	//
	// timer
	//
	case 0x2210: m_uTMC = uData; break;
	case 0x2211: m_uTimerPos = 0; m_iTimerFrac = 0; break;
	case 0x2212: m_uHCNT = (m_uHCNT & 0xFF00) | uData; break;
	case 0x2213: m_uHCNT = (m_uHCNT & 0x00FF) | ((uData & 1) << 8); break;
	case 0x2214: m_uVCNT = (m_uVCNT & 0xFF00) | uData; break;
	case 0x2215: m_uVCNT = (m_uVCNT & 0x00FF) | ((uData & 1) << 8); break;

	//
	// memory control
	//
	case 0x2220: case 0x2221: case 0x2222: case 0x2223:
		if (m_uXB[uAddr & 3] != uData)
		{
			m_uXB[uAddr & 3] = uData;
			MapSnes();
			MapSa1();
		}
		break;
	case 0x2224:
		if (m_uBMAPS != uData)
		{
			m_uBMAPS = uData;
			MapSnes();
		}
		break;
	case 0x2225:
		if (m_uBMAP != uData)
		{
			m_uBMAP = uData;
			MapSa1();
		}
		break;
	case 0x2226: m_uSBWE = uData; break;
	case 0x2227: m_uCBWE = uData; break;
	case 0x2228: m_uBWPA = uData; break;
	case 0x2229: m_uSIWP = uData; break;
	case 0x222A: m_uCIWP = uData; break;

	//
	// dma
	//
	case 0x2230:
		m_uDCNT = uData;
		if ((uData & 0x20) && !(uData & 0x10)) m_uBrfLine = 0;
		break;
	case 0x2231:
		m_uCDMA = uData;
		if (uData & 0x80)
		{
			// terminate character conversion 1
			m_uDCNT &= ~0x20;
		}
		break;
	case 0x2232: m_uSDA = (m_uSDA & 0xFFFF00) | uData; break;
	case 0x2233: m_uSDA = (m_uSDA & 0xFF00FF) | (uData << 8); break;
	case 0x2234: m_uSDA = (m_uSDA & 0x00FFFF) | (uData << 16); break;
	case 0x2235: m_uDDA = (m_uDDA & 0xFFFF00) | uData; break;
	case 0x2236:
		m_uDDA = (m_uDDA & 0xFF00FF) | (uData << 8);
		if (m_uDCNT & 0x20)
		{
			// character conversion 1: the first character is ready for the SNES DMA
			if (m_uDCNT & 0x10)
			{
				m_uSFR |= SNES_INT_CHARDMA;
			}
			m_uBrfLine = 0;
		} else
		if ((m_uDCNT & 0x80) && !(m_uDCNT & 0x04))
		{
			DoDMA();	// destination I-RAM
		}
		break;
	case 0x2237:
		m_uDDA = (m_uDDA & 0x00FFFF) | (uData << 16);
		if ((m_uDCNT & 0xA0) == 0x80 && (m_uDCNT & 0x04))
		{
			DoDMA();	// destination BW-RAM
		}
		break;
	case 0x2238: m_uDTC = (m_uDTC & 0xFF00) | uData; break;
	case 0x2239: m_uDTC = (m_uDTC & 0x00FF) | (uData << 8); break;
	case 0x223F: m_uBBF = uData; break;

	case 0x2240: case 0x2241: case 0x2242: case 0x2243:
	case 0x2244: case 0x2245: case 0x2246: case 0x2247:
	case 0x2248: case 0x2249: case 0x224A: case 0x224B:
	case 0x224C: case 0x224D: case 0x224E: case 0x224F:
		m_Brf[uAddr & 15] = uData;
		if ((uAddr & 7) == 7 && (m_uDCNT & 0xB0) == 0xA0)
		{
			CharConvRow((uAddr >> 3) & 1);
		}
		break;

	//
	// arithmetic
	//
	case 0x2250:
		m_uMCNT = uData;
		if (uData & 2)
		{
			m_iMR = 0;
			m_uOF = 0;
		}
		break;
	case 0x2251: m_uMA = (m_uMA & 0xFF00) | uData; break;
	case 0x2252: m_uMA = (m_uMA & 0x00FF) | (uData << 8); break;
	case 0x2253: m_uMB = (m_uMB & 0xFF00) | uData; break;
	case 0x2254:
		m_uMB = (m_uMB & 0x00FF) | (uData << 8);
		DoMath();
		break;

	//
	// variable-length bit processing
	//
	case 0x2258:
		m_uVBD = uData;
		if (!(uData & 0x80))
		{
			m_uVBit += ((uData - 1) & 15) + 1;
			UpdateVarLen();
		}
		break;
	case 0x2259: m_uVDA = (m_uVDA & 0xFFFF00) | uData; break;
	case 0x225A: m_uVDA = (m_uVDA & 0xFF00FF) | (uData << 8); break;
	case 0x225B:
		m_uVDA = (m_uVDA & 0x00FFFF) | (uData << 16);
		m_uVBit = 0;
		UpdateVarLen();
		break;
	}
}

//
// arithmetic unit
//

void SNSa1::DoMath()
{
	Int32 iA = (Int16)m_uMA;

	switch (m_uMCNT & 3)
	{
	case 0:	// signed multiply
		m_iMR = (Int64)(iA * (Int32)(Int16)m_uMB);
		break;
	case 1:	// signed dividend / unsigned divisor, remainder is always positive
		if (m_uMB == 0)
		{
			m_iMR = 0;
		} else
		{
			Int32 iB = m_uMB;
			Int32 iQ = iA / iB;
			Int32 iR = iA % iB;
			if (iR < 0) {iR += iB; iQ--;}
			m_iMR = (Int64)(((Uint32)(Uint16)iR << 16) | (Uint16)iQ);
		}
		break;
	default:	// multiply and accumulate into a 40-bit sum
		{
			Int64 iSum = m_iMR + (Int64)(iA * (Int32)(Int16)m_uMB);
			Int64 iWrapped = ((iSum & 0xFFFFFFFFFFLL) ^ 0x8000000000LL) - 0x8000000000LL;
			if (iWrapped != iSum) m_uOF = 0x80;
			m_iMR = iWrapped;
		}
		break;
	}
}

//
// variable-length bit reader
//

void SNSa1::UpdateVarLen()
{
	Uint32 uAddr = (m_uVDA + (m_uVBit >> 3)) & 0xFFFFFF;
	Uint32 uData;

	uData  = SNCPURead8(&m_Cpu, uAddr);
	uData |= SNCPURead8(&m_Cpu, (uAddr + 1) & 0xFFFFFF) << 8;
	uData |= SNCPURead8(&m_Cpu, (uAddr + 2) & 0xFFFFFF) << 16;
	m_uVDP = (Uint16)(uData >> (m_uVBit & 7));
}

//
// normal dma
//

void SNSa1::DoDMA()
{
	Uint32 uSrcDev = m_uDCNT & 3;
	Bool   bDstBw  = (m_uDCNT & 0x04) != 0;
	Uint32 uSrc = m_uSDA;
	Uint32 uDst = m_uDDA;
	Uint32 nBytes = m_uDTC;
	Uint32 i;

	// rom, BW-RAM and I-RAM are the only devices, and they may not be the same
	if (uSrcDev == 3 || (uSrcDev == 1 && bDstBw) || (uSrcDev == 2 && !bDstBw)) return;

	for (i = 0; i < nBytes; i++)
	{
		Uint8 uData;
		switch (uSrcDev)
		{
		case 0:  uData = m_pRom[RomOffset((uSrc + i) & 0xFFFFFF)]; break;
		case 1:  uData = m_pBwRam[(uSrc + i) & 0x3FFFF & m_uBwRamMask]; break;
		default: uData = m_IRam[(uSrc + i) & 0x7FF]; break;
		}
		if (bDstBw)
			m_pBwRam[(uDst + i) & 0x3FFFF & m_uBwRamMask] = uData;
		else
			m_IRam[(uDst + i) & 0x7FF] = uData;
	}

	m_uCFR |= SA1_INT_DMA;
	UpdateSa1IRQ();
}

//
// character conversion 2: one 8-pixel row from the bitmap register file
// becomes one row of a bitplane tile in the I-RAM buffer
//

void SNSa1::CharConvRow(Uint32 uHalf)
{
	static const Uint32 _uBpp[4] = {8, 4, 2, 2};
	Uint32 uBpp   = _uBpp[m_uCDMA & 3];
	Uint32 uTile  = (m_uBrfLine >> 3) & 1;
	Uint32 uRow   = m_uBrfLine & 7;
	Uint32 uBase  = (m_uDDA & 0x7FF) + uTile * uBpp * 8;
	const Uint8 *pPix = &m_Brf[uHalf * 8];
	Uint32 uPlane, x;

	for (uPlane = 0; uPlane < uBpp; uPlane++)
	{
		Uint32 uByte = 0;
		for (x = 0; x < 8; x++)
		{
			uByte |= ((pPix[x] >> uPlane) & 1) << (7 - x);
		}
		m_IRam[(uBase + (uPlane >> 1) * 16 + uRow * 2 + (uPlane & 1)) & 0x7FF] = (Uint8)uByte;
	}

	m_uBrfLine++;
}

//
// interrupts
//

void SNSa1::UpdateSa1IRQ()
{
	Bool bIRQ = (m_uCFR & m_uCIE & (SA1_INT_DMA | SA1_INT_TIMER | SA1_INT_SNES)) != 0;
	Bool bCurrent = (m_Cpu.uSignal & SNCPU_SIGNAL_IRQ) != 0;
	if (bIRQ != bCurrent)
	{
		SNCPUSignalIRQ(&m_Cpu, bIRQ);
	}
	if (m_bNmiPending)
	{
		SNCPUAbort(&m_Cpu);
	}
}

void SNSa1::Interrupt(Uint16 uVector)
{
	SNCpuT *pCpu = &m_Cpu;

	// leave a WAI instruction
	if (pCpu->uSignal & SNCPU_SIGNAL_WAI)
	{
		pCpu->Regs.rPC++;
		pCpu->uSignal &= ~SNCPU_SIGNAL_WAI;
	}

	if (pCpu->Regs.rE)
	{
		SNCPUPush8(pCpu, (Uint8)(pCpu->Regs.rPC >> 8));
		SNCPUPush8(pCpu, (Uint8)(pCpu->Regs.rPC >> 0));
		SNCPUPush8(pCpu, pCpu->Regs.rP & ~SNCPU_FLAG_B);
	} else
	{
		SNCPUPush8(pCpu, (Uint8)(pCpu->Regs.rPC >> 16));
		SNCPUPush8(pCpu, (Uint8)(pCpu->Regs.rPC >> 8));
		SNCPUPush8(pCpu, (Uint8)(pCpu->Regs.rPC >> 0));
		SNCPUPush8(pCpu, pCpu->Regs.rP);
	}

	// vectors come from the SA-1 registers, in bank 0
	pCpu->Regs.rPC = uVector;
	pCpu->Regs.rP &= ~SNCPU_FLAG_D;
	pCpu->Regs.rP |= SNCPU_FLAG_I;
	SNCPUConsumeCycles(pCpu, SA1_SPEED_FAST * 8);
}

void SNSa1::ResetCpu()
{
	SNCpuT *pCpu = &m_Cpu;

	SNCPUResetRegs(pCpu);
	pCpu->uSignal = 0;
	pCpu->Regs.rP  = SNCPU_FLAG_M | SNCPU_FLAG_X | SNCPU_FLAG_I;
	pCpu->Regs.rE  = 1;
	pCpu->Regs.rS.w = 0x01FF;
	pCpu->Regs.rPC = m_uCRV;
	m_bNmiPending = FALSE;
	UpdateSa1IRQ();
}

//
// timer
//

Int32 SNSa1::DotsToTimerEvent() const
{
	Bool   bLinear = (m_uTMC & 0x80) != 0;
	Uint32 uWidth  = bLinear ? 512 : 341;
	Uint32 uPeriod = uWidth * (bLinear ? 512 : 262);
	Uint32 uPos    = m_uTimerPos;
	Int32  iDots;

	switch (m_uTMC & 3)
	{
	case 1:		// every line at HCNT
		iDots = (Int32)((m_uHCNT + uWidth - (uPos % uWidth)) % uWidth);
		if (iDots == 0) iDots = uWidth;
		return iDots;
	case 2:		// once per frame at the start of line VCNT
		iDots = (Int32)(((m_uVCNT * uWidth) + uPeriod - uPos) % uPeriod);
		break;
	case 3:		// once per frame at HCNT, VCNT
		iDots = (Int32)(((m_uVCNT * uWidth + m_uHCNT) + uPeriod - uPos) % uPeriod);
		break;
	default:
		return -1;
	}
	if (iDots == 0) iDots = uPeriod;
	return iDots;
}

void SNSa1::AdvanceTimer(Int32 nUnits)
{
	Bool   bLinear = (m_uTMC & 0x80) != 0;
	Uint32 uPeriod = bLinear ? (512 * 512) : (341 * 262);
	Int32  nDots;

	m_iTimerFrac += nUnits;
	if (m_iTimerFrac < SA1_UNITS_PER_DOT) return;
	nDots = m_iTimerFrac / SA1_UNITS_PER_DOT;
	m_iTimerFrac -= nDots * SA1_UNITS_PER_DOT;

	if (m_uTMC & 3)
	{
		Int32 iEvent = DotsToTimerEvent();
		if (iEvent >= 0 && nDots >= iEvent)
		{
			m_uCFR |= SA1_INT_TIMER;
			UpdateSa1IRQ();
		}
	}

	m_uTimerPos = (m_uTimerPos + nDots) % uPeriod;
}

//
// execution
//

// The SA-1 often waits for the SNES with a two-instruction loop such as
// "LDA $00 / BEQ -4". While the SA-1 runs, the SNES is suspended, so memory it
// polls cannot change until the run ends; interrupts and timer events are
// handled at slice boundaries. Detecting the loop lets the slice be skipped.
Bool SNSa1::IsIdle()
{
	SNCpuT *pCpu = &m_Cpu;
	Uint32 uPC = pCpu->Regs.rPC;
	Uint8 *pBank = pCpu->Bank[uPC >> SNCPU_BANK_SHIFT].pMem;
	Uint32 uAddr, uLen, uBranch, uValue;
	Uint8 uOp;

	// the loop must sit in one directly mapped page
	if (!pBank || ((uPC + 4) >> SNCPU_BANK_SHIFT) != (uPC >> SNCPU_BANK_SHIFT)) return FALSE;

	uOp = pBank[uPC];
	if (uOp == 0xA5)
	{
		// LDA dp ; Bcc -4
		uAddr = (pCpu->Regs.rDP + pBank[uPC + 1]) & 0xFFFF;
		uLen = 2;
	} else
	if (uOp == 0xAD)
	{
		// LDA abs ; Bcc -5
		uAddr = pCpu->Regs.rDB | pBank[uPC + 1] | (pBank[uPC + 2] << 8);
		uLen = 3;
	} else
	{
		return FALSE;
	}

	uBranch = pBank[uPC + uLen];
	if ((uBranch != 0xF0 && uBranch != 0xD0) || pBank[uPC + uLen + 1] != (Uint8)(-(Int32)(uLen + 2))) return FALSE;

	// the polled location must be plain memory or I-RAM, read without side effects
	uValue = PeekIdle(uAddr);
	if (uValue > 0xFF) return FALSE;
	if (!(pCpu->Regs.rE || (pCpu->Regs.rP & SNCPU_FLAG_M)))
	{
		Uint32 uHi = PeekIdle((uAddr & 0xFF0000) | ((uAddr + 1) & 0xFFFF));
		if (uHi > 0xFF) return FALSE;
		uValue |= uHi << 8;
	}

	// is the branch taken (still waiting)?
	return (uBranch == 0xF0) ? (uValue == 0) : (uValue != 0);
}

Uint32 SNSa1::PeekIdle(Uint32 uAddr)
{
	Uint8 *pMem = m_Cpu.Bank[uAddr >> SNCPU_BANK_SHIFT].pMem;
	Uint32 uLo = uAddr & 0xFFFF;

	if (pMem) return pMem[uAddr];
	if (!(uAddr & 0x400000) && uLo >= 0x3000 && uLo < 0x3800) return m_IRam[uLo & 0x7FF];
	return 0x100;
}

void SNSa1::Run(Int32 nCycles)
{
	SNCpuT *pCpu = &m_Cpu;

	if (!m_pRom) return;

	m_iBudget += nCycles * SA1_UNITS_PER_MASTER;

	// the SA-1 keeps no time base in its cpu counters; keep them from overflowing
	SNCPUResetCounters(pCpu);

	// held in reset or waiting: only the timer runs
	if (m_uCCNT & 0x60)
	{
		AdvanceTimer(m_iBudget);
		m_iBudget = 0;
		return;
	}

	while (m_iBudget > 0)
	{
		Int32 nSlice = m_iBudget;
		Int32 nUsed;

		if (m_bNmiPending)
		{
			m_bNmiPending = FALSE;
			Interrupt(m_uCNV);
		} else
		if ((pCpu->uSignal & SNCPU_SIGNAL_IRQ) && !(pCpu->Regs.rP & SNCPU_FLAG_I))
		{
			Interrupt(m_uCIV);
		}

		// stop at the next timer event so its interrupt is taken on time
		if (m_uTMC & 3)
		{
			Int32 iDots = DotsToTimerEvent();
			if (iDots >= 0)
			{
				Int32 nToEvent = iDots * SA1_UNITS_PER_DOT - m_iTimerFrac;
				if (nToEvent < 1) nToEvent = 1;
				if (nToEvent < nSlice) nSlice = nToEvent;
			}
		}

		// time taken by an interrupt entry above
		nUsed = -pCpu->Cycles;
		pCpu->Cycles = 0;
		nSlice -= nUsed;

		if (nSlice > 0)
		{
			if (IsIdle())
			{
				// spinning on memory that only the SNES can change: skip the slice
				nUsed += nSlice;
			} else
			{
				// run in short chunks so that entering the idle loop is noticed
				if (nSlice > SA1_IDLE_CHECK_UNITS) nSlice = SA1_IDLE_CHECK_UNITS;
				SNCPUAddCycles(pCpu, nSlice);
				SNCPUExecute(pCpu);
				nUsed += nSlice - pCpu->Cycles;
				pCpu->Cycles = 0;
			}
		}
		if (nUsed < 1) nUsed = 1;

		m_iBudget -= nUsed;
		AdvanceTimer(nUsed);

		// the SNES may have put the SA-1 into reset or wait from inside an access
		if (m_uCCNT & 0x60)
		{
			m_iBudget = 0;
			break;
		}
	}
}
