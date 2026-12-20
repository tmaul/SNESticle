
//
// Super FX (GSU) coprocessor
//
// Original implementation written from public descriptions of the chip's
// registers and instruction set.
//
// Pipeline model: before an instruction executes, the opcode byte has
// already been fetched and R15 holds the address of the next byte. Operand
// bytes are fetched from R15. After the instruction, the next opcode byte is
// fetched from R15 even when the instruction jumped; the jump target only
// takes effect after that fetch. This gives the one-byte delay slot that
// follows every GSU jump and branch.
//

#include <string.h>
#include "types.h"
#include "sngsu.h"

// GSU cycles to fetch one byte from rom/ram (10.7MHz / 21.4MHz clock)
#define SNGSU_MEMCYCLES_SLOW	3
#define SNGSU_MEMCYCLES_FAST	5

SNGsu::SNGsu()
{
	m_pRom = NULL;
	m_uRomBytes = 0;
	m_pRam = NULL;
	m_uRamMask = 0;
	Reset();
}

void SNGsu::SetMemory(const Uint8 *pRom, Uint32 uRomBytes, Uint8 *pRam, Uint32 uRamBytes)
{
	m_pRom      = pRom;
	m_uRomBytes = uRomBytes;
	m_pRam      = pRam;

	// ram size is a power of two (mirrored)
	Uint32 uSize = 1;
	while (uSize < uRamBytes) uSize <<= 1;
	m_uRamMask = uSize - 1;
}

void SNGsu::Reset()
{
	memset(m_R, 0, sizeof(m_R));
	m_uJumpTarget = 0;
	m_bJump = FALSE;
	m_bZ = m_bCY = m_bS = m_bOV = FALSE;
	m_bGo = FALSE;
	m_bAlt1 = m_bAlt2 = m_bB = FALSE;
	m_bIRQ = FALSE;
	m_uSreg = m_uDreg = 0;
	m_uPipe = 0x01;
	m_uLatch = 0;
	m_uPBR = m_uROMBR = m_uRAMBR = 0;
	m_uCBR = 0;
	m_uSCBR = m_uSCMR = m_uCFGR = m_uCLSR = m_uBRAMR = 0;
	m_uCOLR = m_uPOR = 0;
	m_uRamAddr = 0;
	memset(m_Cache, 0, sizeof(m_Cache));
	m_uCacheValid = 0;
	m_iBudget = 0;
	m_nCycles = 0;
}

//
// memory
//

Uint8 SNGsu::ReadRom(Uint32 uBank, Uint32 uAddr)
{
	Uint32 uOffset;

	if (m_uRomBytes == 0) return 0;

	if (uBank < 0x40)
	{
		// lorom: 32k per bank (the lower half mirrors the upper half)
		uOffset = ((uBank & 0x3F) << 15) | (uAddr & 0x7FFF);
	} else
	{
		// hirom: linear 64k banks
		uOffset = ((uBank & 0x1F) << 16) | (uAddr & 0xFFFF);
	}

	if (uOffset >= m_uRomBytes) uOffset %= m_uRomBytes;
	return m_pRom[uOffset];
}

Uint8 SNGsu::ReadBus(Uint32 uBank, Uint32 uAddr)
{
	uBank &= 0x7F;
	if (uBank < 0x60)
	{
		return ReadRom(uBank, uAddr);
	}
	if (uBank >= 0x70)
	{
		return ReadRam(((uBank & 1) << 16) | (uAddr & 0xFFFF));
	}
	return 0;
}

Uint8 SNGsu::ReadRam(Uint32 uAddr)
{
	return m_pRam ? m_pRam[uAddr & m_uRamMask] : 0;
}

void SNGsu::WriteRam(Uint32 uAddr, Uint8 uData)
{
	if (m_pRam) m_pRam[uAddr & m_uRamMask] = uData;
}

// words at odd addresses access the even address with the bytes swapped
Uint16 SNGsu::ReadRamWord(Uint32 uAddr)
{
	return (Uint16)(ReadRam(uAddr) | (ReadRam(uAddr ^ 1) << 8));
}

void SNGsu::WriteRamWord(Uint32 uAddr, Uint16 uData)
{
	WriteRam(uAddr, (Uint8)uData);
	WriteRam(uAddr ^ 1, (Uint8)(uData >> 8));
}

//
// instruction fetch (through the code cache)
//

void SNGsu::FlushCache(Uint16 uBase)
{
	m_uCBR = uBase & 0xFFF0;
	m_uCacheValid = 0;
}

Uint8 SNGsu::FetchByteSlow()
{
	Uint16 uAddr = m_R[15];
	Uint8 uData;
	Uint32 uOffset = (Uint16)(uAddr - m_uCBR);

	m_R[15] = (Uint16)(uAddr + 1);

	if (uOffset < SNGSU_CACHE_SIZE)
	{
		Uint32 uIndex = uAddr & (SNGSU_CACHE_SIZE - 1);
		Uint32 uLine  = uIndex >> 4;

		if (m_uCacheValid & (1u << uLine))
		{
			m_nCycles += 1;
			return m_Cache[uIndex];
		}

		// load the whole line
		Uint16 uLineAddr = (Uint16)(uAddr & 0xFFF0);
		Uint32 uLineIndex = uIndex & ~15u;
		for (Uint32 i = 0; i < 16; i++)
		{
			m_Cache[uLineIndex + i] = ReadBus(m_uPBR, (Uint16)(uLineAddr + i));
		}
		m_uCacheValid |= 1u << uLine;
		uData = m_Cache[uIndex];
	} else
	{
		uData = ReadBus(m_uPBR, uAddr);
	}

	m_nCycles += (m_uCLSR & 1) ? SNGSU_MEMCYCLES_FAST : SNGSU_MEMCYCLES_SLOW;
	return uData;
}

void SNGsu::FetchPipe()
{
	m_uPipe = FetchByte();
}

void SNGsu::Start()
{
	m_bGo = TRUE;
	m_bAlt1 = m_bAlt2 = m_bB = FALSE;
	m_uSreg = m_uDreg = 0;
	m_bJump = FALSE;
	FetchPipe();
}

void SNGsu::Stop()
{
	m_bGo = FALSE;
	m_bIRQ = TRUE;
}

//
// registers and flags
//

void SNGsu::SetReg(Uint32 iReg, Uint16 uValue)
{
	if (iReg == 15)
	{
		m_uJumpTarget = uValue;
		m_bJump = TRUE;
	} else
	{
		m_R[iReg] = uValue;
	}
}

void SNGsu::SetSZ(Uint16 uValue)
{
	m_bS = (uValue & 0x8000) != 0;
	m_bZ = (uValue == 0);
}

void SNGsu::EndOp()
{
	m_bAlt1 = m_bAlt2 = m_bB = FALSE;
	m_uSreg = m_uDreg = 0;
}

//
// bitmap
//

// returns the ram address of the plane 0/1 byte pair for the row containing pixel x,y
Uint32 SNGsu::PixelRowAddr(Uint32 x, Uint32 y, Uint32 *pBpp)
{
	Uint32 uBpp, uTile;
	Uint32 uHeight;

	switch (m_uSCMR & 3)
	{
	case 0:  uBpp = 2; break;
	case 3:  uBpp = 8; break;
	default: uBpp = 4; break;
	}
	*pBpp = uBpp;

	uHeight = ((m_uSCMR >> 2) & 1) | ((m_uSCMR >> 4) & 2);
	if (m_uPOR & 0x10) uHeight = 3;

	switch (uHeight)
	{
	case 0:  uTile = (x >> 3) * 0x10 + (y >> 3); break;
	case 1:  uTile = (x >> 3) * 0x14 + (y >> 3); break;
	case 2:  uTile = (x >> 3) * 0x18 + (y >> 3); break;
	default: uTile = ((y >> 7) << 9) + ((x >> 7) << 8) + (((y >> 3) & 0xF) << 4) + ((x >> 3) & 0xF); break;
	}

	return m_uSCBR * 0x400 + uTile * (uBpp * 8) + (y & 7) * 2;
}

void SNGsu::Plot()
{
	Uint32 x = m_R[1] & 0xFF;
	Uint32 y = m_R[2] & 0xFF;
	Uint32 uBpp;
	Uint32 uColor = m_uCOLR;
	Uint32 uTest;

	m_R[1]++;
	m_nCycles += 1;

	Uint32 uAddr = PixelRowAddr(x, y, &uBpp);

	if (uBpp != 8)
	{
		// dither: odd pixels use the high nibble
		if ((m_uPOR & 0x02) && ((x ^ y) & 1)) uColor >>= 4;
		uColor &= (uBpp == 2) ? 0x03 : 0x0F;
		uTest = uColor;
	} else
	{
		uTest = (m_uPOR & 0x08) ? (uColor & 0x0F) : uColor;
	}

	// transparent: color 0 is not plotted
	if (!(m_uPOR & 0x01) && uTest == 0)
	{
		return;
	}

	Uint32 uBit = 0x80 >> (x & 7);
	for (Uint32 uPlane = 0; uPlane < uBpp; uPlane++)
	{
		Uint32 uByteAddr = uAddr + (uPlane >> 1) * 0x10 + (uPlane & 1);
		Uint8 uByte = ReadRam(uByteAddr);
		if (uColor & (1u << uPlane))
			uByte |= uBit;
		else
			uByte &= ~uBit;
		WriteRam(uByteAddr, uByte);
	}
}

Uint8 SNGsu::ReadPixel()
{
	Uint32 x = m_R[1] & 0xFF;
	Uint32 y = m_R[2] & 0xFF;
	Uint32 uBpp;
	Uint32 uAddr = PixelRowAddr(x, y, &uBpp);
	Uint32 uBit = 0x80 >> (x & 7);
	Uint32 uColor = 0;

	for (Uint32 uPlane = 0; uPlane < uBpp; uPlane++)
	{
		if (ReadRam(uAddr + (uPlane >> 1) * 0x10 + (uPlane & 1)) & uBit)
			uColor |= 1u << uPlane;
	}
	m_nCycles += 20;
	return (Uint8)uColor;
}

void SNGsu::SetColor(Uint8 uData)
{
	if (m_uPOR & 0x04)
	{
		// high nibble: replace the low nibble with the high nibble
		uData = (Uint8)((uData & 0xF0) | (uData >> 4));
	}
	if (m_uPOR & 0x08)
	{
		// freeze high: only the low nibble changes
		m_uCOLR = (Uint8)((m_uCOLR & 0xF0) | (uData & 0x0F));
	} else
	{
		m_uCOLR = uData;
	}
}

//
// execution
//

void SNGsu::Run(Int32 nCycles)
{
	if (!m_bGo)
	{
		m_iBudget = 0;
		return;
	}

	m_iBudget += nCycles;

	Int32 iClockShift = (m_uCLSR & 1) ? 0 : 1;	// master clocks per gsu cycle: 2 at 10.7MHz

	// the budget is kept in a local so it can stay in a register (Step never touches it)
	Int32 iBudget = m_iBudget;
	while (m_bGo && iBudget > 0)
	{
		m_nCycles = 0;
		Step();
		iBudget -= (m_nCycles ? m_nCycles : 1) << iClockShift;
	}

	m_iBudget = m_bGo ? iBudget : 0;
}

// Step is only called from the Run loop; inlining it there saves a call and the
// save/restore of its many registers on every GSU instruction
#if defined(__GNUC__)
__attribute__((always_inline)) inline
#elif defined(_MSC_VER)
__forceinline
#endif
void SNGsu::Step()
{
	Uint8 uOp = m_uPipe;
	Uint32 n  = uOp & 0x0F;
	Uint32 s  = m_uSreg;
	Uint32 d  = m_uDreg;
	Uint16 Rs = m_R[s];
	Uint32 uAlt = m_bAlt1 | (m_bAlt2 << 1);	// the flags are always 0 or 1
	Uint8 uNewPBR = m_uPBR;
	Bool bNewPBR = FALSE;
	Bool bPrefix = FALSE;		// prefix and branch opcodes keep the prefix state

	m_bJump = FALSE;

	switch (uOp >> 4)
	{
	case 0x0:
		switch (n)
		{
		case 0x0: // STOP
			Stop();
			break;
		case 0x1: // NOP
			break;
		case 0x2: // CACHE
			if (m_uCBR != (m_R[15] & 0xFFF0))
				FlushCache(m_R[15]);
			break;
		case 0x3: // LSR
			{
				Uint16 r = (Uint16)(Rs >> 1);
				m_bCY = (Rs & 1) != 0;
				SetReg(d, r);
				SetSZ(r);
			}
			break;
		case 0x4: // ROL
			{
				Uint16 r = (Uint16)((Rs << 1) | (m_bCY ? 1 : 0));
				m_bCY = (Rs & 0x8000) != 0;
				SetReg(d, r);
				SetSZ(r);
			}
			break;
		default: // branches
			{
				Int8 iOffset = (Int8)FetchByte();
				Bool bTake;
				switch (n)
				{
				case 0x5: bTake = TRUE; break;
				case 0x6: bTake = (m_bS == m_bOV); break;	// BGE
				case 0x7: bTake = (m_bS != m_bOV); break;	// BLT
				case 0x8: bTake = !m_bZ; break;
				case 0x9: bTake =  m_bZ; break;
				case 0xA: bTake = !m_bS; break;
				case 0xB: bTake =  m_bS; break;
				case 0xC: bTake = !m_bCY; break;
				case 0xD: bTake =  m_bCY; break;
				case 0xE: bTake = !m_bOV; break;
				default:  bTake =  m_bOV; break;
				}
				if (bTake) SetReg(15, (Uint16)(m_R[15] + iOffset));
				bPrefix = TRUE;
			}
			break;
		}
		break;

	case 0x1:
		if (m_bB)
		{
			// MOVE Rn, Rs
			SetReg(n, Rs);
		} else
		{
			// TO Rn
			m_uDreg = (Uint8)n;
			bPrefix = TRUE;
		}
		break;

	case 0x2: // WITH Rn
		m_uSreg = m_uDreg = (Uint8)n;
		m_bB = TRUE;
		bPrefix = TRUE;
		break;

	case 0x3:
		if (n < 12)
		{
			Uint32 uAddr = (m_uRAMBR << 16) | m_R[n];
			if (uAlt & 1)
			{
				WriteRam(uAddr, (Uint8)Rs);		// STB
				m_nCycles += 1;
			} else
			{
				WriteRamWord(uAddr, Rs);		// STW
				m_nCycles += 2;
			}
		} else
		if (n == 12)
		{
			// LOOP
			Uint16 r = (Uint16)(m_R[12] - 1);
			m_R[12] = r;
			SetSZ(r);
			if (!m_bZ) SetReg(15, m_R[13]);
		} else
		{
			// ALT1 / ALT2 / ALT3
			m_bAlt1 = (n == 0xD || n == 0xF);
			m_bAlt2 = (n == 0xE || n == 0xF);
			bPrefix = TRUE;
		}
		break;

	case 0x4:
		if (n < 12)
		{
			Uint32 uAddr = (m_uRAMBR << 16) | m_R[n];
			m_uRamAddr = m_R[n];
			if (uAlt & 1)
			{
				SetReg(d, ReadRam(uAddr));		// LDB
				m_nCycles += 3;
			} else
			{
				SetReg(d, ReadRamWord(uAddr));	// LDW
				m_nCycles += 4;
			}
		} else
		switch (n)
		{
		case 0xC:
			if (uAlt & 1)
			{
				// RPIX
				Uint16 r = ReadPixel();
				SetReg(d, r);
				SetSZ(r);
			} else
			{
				Plot();
			}
			break;
		case 0xD: // SWAP
			{
				Uint16 r = (Uint16)((Rs >> 8) | (Rs << 8));
				SetReg(d, r);
				SetSZ(r);
			}
			break;
		case 0xE:
			if (uAlt & 1)
				m_uPOR = Rs & 0x1F;				// CMODE
			else
				SetColor((Uint8)Rs);			// COLOR
			break;
		default: // NOT
			{
				Uint16 r = (Uint16)~Rs;
				SetReg(d, r);
				SetSZ(r);
			}
			break;
		}
		break;

	case 0x5: // ADD / ADC
		{
			Uint32 uOp2 = (uAlt & 2) ? n : m_R[n];
			Uint32 r = Rs + uOp2 + ((uAlt & 1) && m_bCY ? 1 : 0);
			m_bOV = ((~(Rs ^ uOp2) & (uOp2 ^ r)) & 0x8000) != 0;
			m_bCY = r > 0xFFFF;
			SetReg(d, (Uint16)r);
			SetSZ((Uint16)r);
		}
		break;

	case 0x6: // SUB / SBC / CMP
		{
			Uint32 uOp2 = (uAlt == 2) ? n : m_R[n];
			Int32 r = (Int32)Rs - (Int32)uOp2 - ((uAlt == 1) && !m_bCY ? 1 : 0);
			m_bOV = (((Rs ^ uOp2) & (Rs ^ (Uint32)r)) & 0x8000) != 0;
			m_bCY = r >= 0;
			SetSZ((Uint16)r);
			if (uAlt != 3) SetReg(d, (Uint16)r);
		}
		break;

	case 0x7:
		if (n == 0)
		{
			// MERGE
			Uint16 r = (Uint16)((m_R[7] & 0xFF00) | (m_R[8] >> 8));
			SetReg(d, r);
			m_bS  = (r & 0x8080) != 0;
			m_bOV = (r & 0xC0C0) != 0;
			m_bCY = (r & 0xE0E0) != 0;
			m_bZ  = (r & 0xF0F0) != 0;
		} else
		{
			// AND / BIC
			Uint16 uOp2 = (Uint16)((uAlt & 2) ? n : m_R[n]);
			Uint16 r = (uAlt & 1) ? (Uint16)(Rs & ~uOp2) : (Uint16)(Rs & uOp2);
			SetReg(d, r);
			SetSZ(r);
		}
		break;

	case 0x8: // MULT / UMULT
		{
			Uint16 uOp2 = (Uint16)((uAlt & 2) ? n : m_R[n]);
			Uint16 r;
			if (uAlt & 1)
				r = (Uint16)((Uint8)Rs * (Uint8)uOp2);
			else
				r = (Uint16)((Int8)Rs * (Int8)uOp2);
			SetReg(d, r);
			SetSZ(r);
			m_nCycles += (m_uCFGR & 0x20) ? 0 : 1;
		}
		break;

	case 0x9:
		switch (n)
		{
		case 0x0: // SBK
			WriteRamWord((m_uRAMBR << 16) | m_uRamAddr, Rs);
			m_nCycles += 2;
			break;
		case 0x1: case 0x2: case 0x3: case 0x4: // LINK #n
			m_R[11] = (Uint16)(m_R[15] + n);
			break;
		case 0x5: // SEX
			{
				Uint16 r = (Uint16)(Int16)(Int8)Rs;
				SetReg(d, r);
				SetSZ(r);
			}
			break;
		case 0x6: // ASR / DIV2
			{
				Uint16 r;
				m_bCY = (Rs & 1) != 0;
				if ((uAlt & 1) && Rs == 0xFFFF)
					r = 0;
				else
					r = (Uint16)((Int16)Rs >> 1);
				SetReg(d, r);
				SetSZ(r);
			}
			break;
		case 0x7: // ROR
			{
				Uint16 r = (Uint16)((Rs >> 1) | (m_bCY ? 0x8000 : 0));
				m_bCY = (Rs & 1) != 0;
				SetReg(d, r);
				SetSZ(r);
			}
			break;
		case 0x8: case 0x9: case 0xA: case 0xB: case 0xC: case 0xD:
			if (uAlt & 1)
			{
				// LJMP: bank from Rn, address from Rs
				uNewPBR = (Uint8)(m_R[n] & 0x7F);
				bNewPBR = TRUE;
				SetReg(15, Rs);
			} else
			{
				SetReg(15, m_R[n]);			// JMP
			}
			break;
		case 0xE: // LOB
			{
				Uint16 r = (Uint16)(Rs & 0xFF);
				SetReg(d, r);
				m_bS = (r & 0x80) != 0;
				m_bZ = (r == 0);
			}
			break;
		default: // FMULT / LMULT
			{
				Int32 iProduct = (Int32)(Int16)Rs * (Int32)(Int16)m_R[6];
				Uint16 uHi = (Uint16)((Uint32)iProduct >> 16);
				if (uAlt & 1) m_R[4] = (Uint16)iProduct;
				SetReg(d, uHi);
				m_bCY = (((Uint32)iProduct >> 15) & 1) != 0;
				SetSZ(uHi);
				m_nCycles += (m_uCFGR & 0x20) ? 3 : 7;
			}
			break;
		}
		break;

	case 0xA:
		if (uAlt & 1)
		{
			// LMS Rn, (kk*2)
			Uint16 uAddr = (Uint16)(FetchByte() << 1);
			m_uRamAddr = uAddr;
			SetReg(n, ReadRamWord((m_uRAMBR << 16) | uAddr));
			m_nCycles += 4;
		} else
		if (uAlt & 2)
		{
			// SMS (kk*2), Rn
			Uint16 uAddr = (Uint16)(FetchByte() << 1);
			WriteRamWord((m_uRAMBR << 16) | uAddr, m_R[n]);
			m_nCycles += 2;
		} else
		{
			// IBT Rn, #pp
			SetReg(n, (Uint16)(Int16)(Int8)FetchByte());
		}
		break;

	case 0xB:
		if (m_bB)
		{
			// MOVES Rd, Rn
			Uint16 r = m_R[n];
			SetReg(d, r);
			m_bOV = (r & 0x80) != 0;
			SetSZ(r);
		} else
		{
			// FROM Rn
			m_uSreg = (Uint8)n;
			bPrefix = TRUE;
		}
		break;

	case 0xC:
		if (n == 0)
		{
			// HIB
			Uint16 r = (Uint16)(Rs >> 8);
			SetReg(d, r);
			m_bS = (r & 0x80) != 0;
			m_bZ = (r == 0);
		} else
		{
			// OR / XOR
			Uint16 uOp2 = (Uint16)((uAlt & 2) ? n : m_R[n]);
			Uint16 r = (uAlt & 1) ? (Uint16)(Rs ^ uOp2) : (Uint16)(Rs | uOp2);
			SetReg(d, r);
			SetSZ(r);
		}
		break;

	case 0xD:
		if (n < 15)
		{
			// INC Rn
			Uint16 r = (Uint16)(m_R[n] + 1);
			SetReg(n, r);
			SetSZ(r);
		} else
		{
			switch (uAlt)
			{
			case 2: m_uRAMBR = Rs & 0x01; break;			// RAMB
			case 3: m_uROMBR = (Uint8)Rs; break;			// ROMB
			default:										// GETC
				SetColor(ReadBus(m_uROMBR, m_R[14]));
				m_nCycles += 1;
				break;
			}
		}
		break;

	case 0xE:
		if (n < 15)
		{
			// DEC Rn
			Uint16 r = (Uint16)(m_R[n] - 1);
			SetReg(n, r);
			SetSZ(r);
		} else
		{
			Uint8 uByte = ReadBus(m_uROMBR, m_R[14]);
			m_nCycles += 1;
			switch (uAlt)
			{
			case 0: SetReg(d, uByte); break;										// GETB
			case 1: SetReg(d, (Uint16)((Rs & 0x00FF) | (uByte << 8))); break;		// GETBH
			case 2: SetReg(d, (Uint16)((Rs & 0xFF00) | uByte)); break;				// GETBL
			default: SetReg(d, (Uint16)(Int16)(Int8)uByte); break;					// GETBS
			}
		}
		break;

	default: // 0xF
		{
			Uint16 uLo = FetchByte();
			Uint16 uWord = (Uint16)(uLo | (FetchByte() << 8));
			if (uAlt & 1)
			{
				// LM Rn, (hilo)
				m_uRamAddr = uWord;
				SetReg(n, ReadRamWord((m_uRAMBR << 16) | uWord));
				m_nCycles += 4;
			} else
			if (uAlt & 2)
			{
				// SM (hilo), Rn
				WriteRamWord((m_uRAMBR << 16) | uWord, m_R[n]);
				m_nCycles += 2;
			} else
			{
				// IWT Rn, #hilo
				SetReg(n, uWord);
			}
		}
		break;
	}

	if (!bPrefix)
	{
		EndOp();
	}

	// fetch the next opcode byte; a jump takes effect after this fetch
	if (m_bGo)
	{
		FetchPipe();
	} else
	{
		// STOP still prefetches the following byte
		m_uPipe = ReadBus(m_uPBR, m_R[15]);
		m_R[15]++;
	}

	if (bNewPBR)
	{
		m_uPBR = uNewPBR;
		FlushCache(m_uJumpTarget);
	}
	if (m_bJump)
	{
		m_R[15] = m_uJumpTarget;
		m_bJump = FALSE;
	}
}

//
// snes interface
//

Bool SNGsu::IsIO(Uint32 uAddr)
{
	uAddr &= 0xFFFF;
	return uAddr >= 0x3000 && uAddr < 0x3500;
}

Uint8 SNGsu::ReadIO(Uint32 uAddr)
{
	uAddr &= 0xFFFF;

	if (uAddr >= 0x3100 && uAddr < 0x3300)
	{
		return m_Cache[uAddr - 0x3100];
	}

	Uint32 uReg = uAddr & 0x3F;
	if (uReg < 0x20)
	{
		Uint16 r = m_R[uReg >> 1];
		return (uReg & 1) ? (Uint8)(r >> 8) : (Uint8)r;
	}

	switch (uReg)
	{
	case 0x30:	// SFR low
		return (Uint8)((m_bZ ? 0x02 : 0) | (m_bCY ? 0x04 : 0) | (m_bS ? 0x08 : 0) |
		               (m_bOV ? 0x10 : 0) | (m_bGo ? 0x20 : 0));
	case 0x31:	// SFR high: reading clears the irq flag
		{
			Uint8 uData = (Uint8)((m_bAlt1 ? 0x01 : 0) | (m_bAlt2 ? 0x02 : 0) |
			                      (m_bB ? 0x10 : 0) | (m_bIRQ ? 0x80 : 0));
			m_bIRQ = FALSE;
			return uData;
		}
	case 0x34: return m_uPBR;
	case 0x36: return m_uROMBR;
	case 0x3B: return (m_uRomBytes > 0x100000) ? 4 : 1;	// VCR
	case 0x3C: return m_uRAMBR;
	case 0x3E: return (Uint8)m_uCBR;
	case 0x3F: return (Uint8)(m_uCBR >> 8);
	default:
		return 0;
	}
}

void SNGsu::WriteIO(Uint32 uAddr, Uint8 uData)
{
	uAddr &= 0xFFFF;

	if (uAddr >= 0x3100 && uAddr < 0x3300)
	{
		Uint32 uIndex = uAddr - 0x3100;
		m_Cache[uIndex] = uData;
		// writing the last byte of a line marks it as loaded
		if ((uIndex & 15) == 15) m_uCacheValid |= 1u << (uIndex >> 4);
		return;
	}

	Uint32 uReg = uAddr & 0x3F;
	if (uReg < 0x20)
	{
		if (!(uReg & 1))
		{
			m_uLatch = uData;
		} else
		{
			m_R[uReg >> 1] = (Uint16)(m_uLatch | (uData << 8));
			if (uReg == 0x1F)
			{
				// writing r15 msb starts the gsu
				Start();
			}
		}
		return;
	}

	switch (uReg)
	{
	case 0x30:	// SFR low
		{
			Bool bGo = (uData & 0x20) != 0;
			m_bZ  = (uData & 0x02) != 0;
			m_bCY = (uData & 0x04) != 0;
			m_bS  = (uData & 0x08) != 0;
			m_bOV = (uData & 0x10) != 0;
			if (!bGo)
			{
				m_bGo = FALSE;
				FlushCache(0);
			} else
			if (!m_bGo)
			{
				Start();
			}
		}
		break;
	case 0x31:	// SFR high
		m_bAlt1 = (uData & 0x01) != 0;
		m_bAlt2 = (uData & 0x02) != 0;
		m_bB    = (uData & 0x10) != 0;
		break;
	case 0x33: m_uBRAMR = uData; break;
	case 0x34: m_uPBR = uData & 0x7F; FlushCache(m_uCBR); break;
	case 0x37: m_uCFGR = uData; break;
	case 0x38: m_uSCBR = uData; break;
	case 0x39: m_uCLSR = uData; break;
	case 0x3A: m_uSCMR = uData; break;
	default: break;
	}
}
