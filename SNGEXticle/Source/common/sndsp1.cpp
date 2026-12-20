
//
// DSP-1 math coprocessor, high level emulation.
//
// Written from the documented behaviour of the chip's command set. This is
// an original implementation (no code from other emulators) so it can be
// distributed under this project's MIT license.
//

#include <string.h>
#include <math.h>
#include "types.h"
#include "snes.h"

#if SNES_DSP1

#ifndef SNDSP1_TRACE
#define SNDSP1_TRACE 0
#endif

#if SNDSP1_TRACE
#include <stdio.h>
Uint32 SNDSP1_CmdCount[256];
#endif

#define DSP1_PI 3.14159265358979323846

//
// fixed point helpers
//

static inline Int16 _Sat16(Int32 v)
{
	if (v > 32767) return 32767;
	if (v < -32768) return -32768;
	return (Int16)v;
}

static inline Int16 _Sat16f(double v)
{
	if (v > 32767.0) return 32767;
	if (v < -32768.0) return -32768;
	return (Int16)floor(v + 0.5);
}

// angle: 0x10000 = full circle
static inline double _AngleToRad(Int32 iAngle)
{
	return (double)(Uint16)iAngle * (2.0 * DSP1_PI / 65536.0);
}

// sine/cosine as Q15 values (-32768..32767)
static inline Int32 _Sin15(Int32 iAngle)
{
	return _Sat16f(sin(_AngleToRad(iAngle)) * 32768.0);
}

static inline Int32 _Cos15(Int32 iAngle)
{
	return _Sat16f(cos(_AngleToRad(iAngle)) * 32768.0);
}

//
// command table
//

struct SNDSP1CmdInfoT
{
	Uint8	nParams;
	Uint16	nResults;
};

// indexed by command & 0x3F (the chip ignores the upper two bits)
static const SNDSP1CmdInfoT _SNDSP1_CmdInfo[64] =
{
	/* 00 multiply   */ {2,1}, /* 01 attitude A */ {4,0}, /* 02 parameter */ {7,4}, /* 03 subject A */ {3,3},
	/* 04 triangle   */ {2,2}, /* 05 attitude A */ {4,0}, /* 06 project   */ {3,3}, /* 07 mem test  */ {1,1},
	/* 08 radius     */ {3,2}, /* 09 object A   */ {3,3}, /* 0A raster    */ {1,4}, /* 0B scalar A  */ {3,1},
	/* 0C rotate     */ {3,2}, /* 0D object A   */ {3,3}, /* 0E target    */ {2,2}, /* 0F mem test  */ {1,1},
	/* 10 inverse    */ {2,2}, /* 11 attitude B */ {4,0}, /* 12 parameter */ {7,4}, /* 13 subject B */ {3,3},
	/* 14 gyrate     */ {6,3}, /* 15 attitude B */ {4,0}, /* 16 project   */ {3,3}, /* 17 mem dump  */ {1,1024},
	/* 18 range      */ {4,1}, /* 19 object B   */ {3,3}, /* 1A raster    */ {1,4}, /* 1B scalar B  */ {3,1},
	/* 1C polar      */ {6,3}, /* 1D object B   */ {3,3}, /* 1E target    */ {2,2}, /* 1F mem dump  */ {1,1024},
	/* 20 multiply+1 */ {2,1}, /* 21 attitude C */ {4,0}, /* 22 parameter */ {7,4}, /* 23 subject C */ {3,3},
	/* 24 triangle   */ {2,2}, /* 25 attitude C */ {4,0}, /* 26 project   */ {3,3}, /* 27 mem size  */ {1,1},
	/* 28 distance   */ {3,1}, /* 29 object C   */ {3,3}, /* 2A raster    */ {1,4}, /* 2B scalar C  */ {3,1},
	/* 2C rotate     */ {3,2}, /* 2D object C   */ {3,3}, /* 2E target    */ {2,2}, /* 2F mem size  */ {1,1},
	/* 30 inverse    */ {2,2}, /* 31 attitude A */ {4,0}, /* 32 parameter */ {7,4}, /* 33 subject A */ {3,3},
	/* 34 gyrate     */ {6,3}, /* 35 attitude A */ {4,0}, /* 36 project   */ {3,3}, /* 37 mem dump  */ {1,1024},
	/* 38 range+1    */ {4,1}, /* 39 object A   */ {3,3}, /* 3A raster    */ {1,4}, /* 3B scalar A  */ {3,1},
	/* 3C polar      */ {6,3}, /* 3D object A   */ {3,3}, /* 3E target    */ {2,2}, /* 3F mem dump  */ {1,1024},
};

SNDSP1::SNDSP1()
{
	Reset();
}

void SNDSP1::Reset()
{
	m_eState   = STATE_COMMAND;
	m_uCmd     = 0;
	m_uInPos   = 0;
	m_uInBytes = 0;
	m_uOutPos  = 0;
	m_uOutBytes= 0;
	m_uLastRead= 0x80;
	m_uWriteHeld = 0;
	m_bWriteHeld = 0;
	memset(m_In, 0, sizeof(m_In));
	memset(m_Out, 0, sizeof(m_Out));
	memset(m_Matrix, 0, sizeof(m_Matrix));

	m_fEyeX = m_fEyeY = m_fEyeZ = 0.0f;
	m_fCenterX = m_fCenterY = 0.0f;
	m_fFwdX = m_fFwdY = 0.0f; m_fFwdZ = -1.0f;
	m_fRightX = 1.0f; m_fRightY = 0.0f;
	m_fUpX = 0.0f; m_fUpY = 1.0f; m_fUpZ = 0.0f;
	m_fLes = 1.0f;
	m_fCosZ = 1.0f;
	m_iRaster = 0;
	m_iVof = m_iVva = 0;
}

Uint8 SNDSP1::ReadStatus(Uint32 uAddr)
{
	// RQM (bit 7) always set: HLE commands complete instantly
	return 0x80;
}

void SNDSP1::WriteData(Uint32 uAddr, Uint8 uData)
{
	if (m_eState == STATE_PARAMS)
	{
		// parameters are 16-bit, low byte first
		Uint32 uWord = m_uInPos >> 1;
		if (m_uInPos & 1)
			m_In[uWord] = (Int16)((m_In[uWord] & 0x00FF) | (uData << 8));
		else
			m_In[uWord] = (Int16)uData;

		m_uInPos++;
		if (m_uInPos >= m_uInBytes)
		{
			Execute();
		}
		return;
	}

	if (m_eState == STATE_RESULTS && (m_uCmd & 0x0F) == 0x0A)
	{
		// Raster streams results until the CPU writes the word 8000h in place
		// of a read. Games write it several times, so the chip then ignores
		// further 8000h words until a real command arrives.
		if (!m_bWriteHeld)
		{
			m_uWriteHeld = uData;
			m_bWriteHeld = 1;
			return;
		}
		m_bWriteHeld = 0;
		if (m_uWriteHeld == 0x00 && uData == 0x80)
		{
			m_eState = STATE_END;
			return;
		}
		// anything else: the held byte was a command
		StartCommand(m_uWriteHeld);
		WriteData(uAddr, uData);
		return;
	}

	if (m_eState == STATE_END)
	{
		if (!m_bWriteHeld && uData == 0x00)
		{
			// may be the low byte of another 8000h word
			m_uWriteHeld = uData;
			m_bWriteHeld = 1;
			return;
		}
		if (m_bWriteHeld)
		{
			m_bWriteHeld = 0;
			if (uData == 0x80)
				return;
			// it was command 00h after all
			m_eState = STATE_COMMAND;
			StartCommand(m_uWriteHeld);
			WriteData(uAddr, uData);
			return;
		}
		m_eState = STATE_COMMAND;
	}

	StartCommand(uData);
}

void SNDSP1::StartCommand(Uint8 uData)
{
	// a write while idle or while results are pending starts a new command
	const SNDSP1CmdInfoT *pInfo = &_SNDSP1_CmdInfo[uData & 0x3F];

	m_uCmd     = uData;
	m_uInPos   = 0;
	m_uOutPos  = 0;
	m_uOutBytes= 0;

	if (uData & 0x80)
	{
		// 80h-FFh: no operation, chip returns to command state
		m_eState = STATE_COMMAND;
		return;
	}

	m_uInBytes = (Uint8)(pInfo->nParams * 2);
	m_eState   = (m_uInBytes > 0) ? STATE_PARAMS : STATE_COMMAND;
}

Uint8 SNDSP1::ReadData(Uint32 uAddr)
{
	m_bWriteHeld = 0;

	if (m_eState != STATE_RESULTS)
	{
		return m_uLastRead;
	}

	Uint16 uWord;
	Uint32 uIndex = m_uOutPos >> 1;

	if ((m_uCmd & 0x07) == 0x07 && (m_uCmd & 0x10))
	{
		// memory dump (17h/1Fh/37h/3Fh): the data rom is not available, return zero
		uWord = 0;
	}
	else
	{
		uWord = (Uint16)m_Out[uIndex];
	}

	Uint8 uData = (m_uOutPos & 1) ? (Uint8)(uWord >> 8) : (Uint8)uWord;
	m_uOutPos++;
	m_uLastRead = uData;

	if (m_uOutPos >= m_uOutBytes)
	{
		if ((m_uCmd & 0x0F) == 0x0A)
		{
			// raster: automatically continues with the next raster line
			m_iRaster++;
			CmdRaster();
			m_uOutPos = 0;
		}
		else
		{
			m_eState = STATE_COMMAND;
		}
	}
	return uData;
}

void SNDSP1::Execute()
{
	const SNDSP1CmdInfoT *pInfo = &_SNDSP1_CmdInfo[m_uCmd & 0x3F];

#if SNDSP1_TRACE
	SNDSP1_CmdCount[m_uCmd]++;
#endif

	memset(m_Out, 0, sizeof(m_Out));

	switch (m_uCmd & 0x3F)
	{
	case 0x00: CmdMultiply(FALSE); break;
	case 0x20: CmdMultiply(TRUE); break;
	case 0x10: case 0x30: CmdInverse(); break;
	case 0x04: case 0x24: CmdTriangle(); break;
	case 0x08: CmdRadius(); break;
	case 0x18: CmdRange(FALSE); break;
	case 0x38: CmdRange(TRUE); break;
	case 0x28: CmdDistance(); break;
	case 0x0C: case 0x2C: CmdRotate(); break;
	case 0x1C: case 0x3C: CmdPolar(); break;
	case 0x02: case 0x12: case 0x22: case 0x32: CmdParameter(); break;
	case 0x0A: case 0x1A: case 0x2A: case 0x3A: m_iRaster = m_In[0]; CmdRaster(); break;
	case 0x06: case 0x16: case 0x26: case 0x36: CmdProject(); break;
	case 0x0E: case 0x1E: case 0x2E: case 0x3E: CmdTarget(); break;
	case 0x01: case 0x05: case 0x31: case 0x35: CmdAttitude(0); break;
	case 0x11: case 0x15: CmdAttitude(1); break;
	case 0x21: case 0x25: CmdAttitude(2); break;
	case 0x0D: case 0x09: case 0x39: case 0x3D: CmdObjective(0); break;
	case 0x1D: case 0x19: CmdObjective(1); break;
	case 0x2D: case 0x29: CmdObjective(2); break;
	case 0x03: case 0x33: CmdSubjective(0); break;
	case 0x13: CmdSubjective(1); break;
	case 0x23: CmdSubjective(2); break;
	case 0x0B: case 0x3B: CmdScalar(0); break;
	case 0x1B: CmdScalar(1); break;
	case 0x2B: CmdScalar(2); break;
	case 0x14: case 0x34: CmdGyrate(); break;
	case 0x07: case 0x0F: m_Out[0] = 0x0000; break;		// memory test: pass
	case 0x27: case 0x2F: m_Out[0] = 0x0100; break;		// memory size
	default: break;										// memory dump: handled on read
	}

	m_uOutPos   = 0;
	m_uOutBytes = (Uint16)(pInfo->nResults * 2);
	m_eState    = (m_uOutBytes > 0) ? STATE_RESULTS : STATE_COMMAND;
}

//
// arithmetic
//

void SNDSP1::CmdMultiply(Bool bPlusOne)
{
	// Q15 * Q15
	Int32 iResult = ((Int32)m_In[0] * (Int32)m_In[1]) >> 15;
	if (bPlusOne) iResult++;
	m_Out[0] = (Int16)iResult;
}

void SNDSP1::CmdInverse()
{
	// input: coefficient (Q15) and exponent, value = c * 2^e
	// output: coefficient and exponent of 1/value, coefficient normalized to 0.5..1.0 in magnitude
	Int32 iCoef = m_In[0];
	Int32 iExp  = m_In[1];

	if (iCoef == 0)
	{
		m_Out[0] = 0x7FFF;
		m_Out[1] = 0x002F;
		return;
	}

	double fValue = ldexp((double)iCoef / 32768.0, iExp);
	int    iOutExp;
	double fMant = frexp(1.0 / fValue, &iOutExp);	// fMant in [0.5,1)

	Int32 iOutCoef = (Int32)floor(fMant * 32768.0 + 0.5);
	if (iOutCoef > 32767)  { iOutCoef = 16384; iOutExp++; }
	if (iOutCoef < -32768) { iOutCoef = -16384; iOutExp++; }
	if (iOutCoef == -32768) { iOutCoef = -16384; iOutExp++; }

	m_Out[0] = (Int16)iOutCoef;
	m_Out[1] = (Int16)iOutExp;
}

void SNDSP1::CmdTriangle()
{
	// input: angle, radius. output: radius*sin, radius*cos
	Int32 iAngle  = m_In[0];
	Int32 iRadius = m_In[1];
	m_Out[0] = (Int16)((_Sin15(iAngle) * iRadius) >> 15);
	m_Out[1] = (Int16)((_Cos15(iAngle) * iRadius) >> 15);
}

void SNDSP1::CmdRadius()
{
	// squared vector length, doubled, as a 32-bit result (low word first)
	Int32 x = m_In[0], y = m_In[1], z = m_In[2];
	Uint32 uSize = (Uint32)((x * x + y * y + z * z) << 1);
	m_Out[0] = (Int16)(uSize & 0xFFFF);
	m_Out[1] = (Int16)(uSize >> 16);
}

void SNDSP1::CmdRange(Bool bPlusOne)
{
	// compare vector length against a radius: (x^2+y^2+z^2-r^2) in Q15
	Int32 x = m_In[0], y = m_In[1], z = m_In[2], r = m_In[3];
	Int32 iResult = ((x * x + y * y + z * z) - r * r) >> 15;
	if (bPlusOne) iResult++;
	m_Out[0] = (Int16)iResult;
}

void SNDSP1::CmdDistance()
{
	double x = m_In[0], y = m_In[1], z = m_In[2];
	m_Out[0] = _Sat16f(sqrt(x * x + y * y + z * z));
}

void SNDSP1::CmdRotate()
{
	// 2D rotation of (x,y) by angle
	Int32 iAngle = m_In[0];
	Int32 x = m_In[1], y = m_In[2];
	Int32 s = _Sin15(iAngle), c = _Cos15(iAngle);
	m_Out[0] = (Int16)(((y * s) >> 15) + ((x * c) >> 15));
	m_Out[1] = (Int16)(((y * c) >> 15) - ((x * s) >> 15));
}

void SNDSP1::CmdPolar()
{
	// 3D rotation of a vector: around z, then y, then x
	double az = _AngleToRad(m_In[0]);
	double ay = _AngleToRad(m_In[1]);
	double ax = _AngleToRad(m_In[2]);
	double x = m_In[3], y = m_In[4], z = m_In[5];
	double t;

	// rotate around z
	t = x * cos(az) + y * sin(az);
	y = y * cos(az) - x * sin(az);
	x = t;
	// rotate around y
	t = x * cos(ay) - z * sin(ay);
	z = z * cos(ay) + x * sin(ay);
	x = t;
	// rotate around x
	t = y * cos(ax) + z * sin(ax);
	z = z * cos(ax) - y * sin(ax);
	y = t;

	m_Out[0] = _Sat16f(x);
	m_Out[1] = _Sat16f(y);
	m_Out[2] = _Sat16f(z);
}

//
// projection
//
// Parameter (02h) defines a camera: base point F, eye at distance Lfe from F
// in the direction given by azimuth Aas (rotation in the ground plane) and
// zenith Azs (tilt from vertical), and a screen at distance Les from the eye.
//

void SNDSP1::CmdParameter()
{
	double fx  = m_In[0];
	double fy  = m_In[1];
	double fz  = m_In[2];
	double lfe = m_In[3];
	double les = m_In[4];
	double aas = _AngleToRad(m_In[5]);
	double azs = _AngleToRad(m_In[6]);

	double sa = sin(aas), ca = cos(aas);
	double sz = sin(azs), cz = cos(azs);

	// unit vector from eye towards base point
	double fwdx =  sz * sa;
	double fwdy = -sz * ca;
	double fwdz = -cz;

	// eye position
	double ex = fx - lfe * fwdx;
	double ey = fy - lfe * fwdy;
	double ez = fz - lfe * fwdz;

	// screen axes: right lies in the ground plane, up is perpendicular to view and right
	double rx = ca, ry = sa;
	double ux = cz * sa, uy = -cz * ca, uz = sz;

	m_fEyeX = (float)ex; m_fEyeY = (float)ey; m_fEyeZ = (float)ez;
	m_fFwdX = (float)fwdx; m_fFwdY = (float)fwdy; m_fFwdZ = (float)fwdz;
	m_fRightX = (float)rx; m_fRightY = (float)ry;
	m_fUpX = (float)ux; m_fUpY = (float)uy; m_fUpZ = (float)uz;
	m_fLes = (float)(les > 0 ? les : 1);
	m_fCosZ = (float)cz;

	// ground point at the screen center
	double cx = fx, cy = fy;
	if (fwdz < -1e-6)
	{
		double t = -ez / fwdz;
		cx = ex + t * fwdx;
		cy = ey + t * fwdy;
	}
	m_fCenterX = (float)cx;
	m_fCenterY = (float)cy;

	// raster line of the horizon, relative to the screen center (down is +):
	// the row whose ray is parallel to the ground
	m_iVva = _Sat16f(-les * cz / (sz > 1e-6 ? sz : 1e-6));

	// raster line where the ground point at the base is displayed, relative
	// to the screen center. The view line passes through the base point, so
	// for a base point on the ground this is the center line itself.
	m_iVof = 0;

	m_Out[0] = m_iVof;
	m_Out[1] = m_iVva;
	m_Out[2] = _Sat16f(cx);
	m_Out[3] = _Sat16f(cy);
}

void SNDSP1::CmdRaster()
{
	// Mode 7 matrix for raster line Vs, counted from the line where the base
	// point is displayed. The ray through that screen row meets the ground at
	// distance t along the ray (per unit of screen distance). Moving one pixel
	// across the screen moves t ground units along the screen's right vector.
	// The PPU places each row at (line - center) * D, so D must turn the line
	// offset into the ground offset of that row along the view direction. For
	// a ground plane this is t / cos(zenith).
	double v = m_iRaster;
	double les = m_fLes;

	// ray direction through screen row v (screen down is -up)
	double dz = les * m_fFwdZ - v * m_fUpZ;

	double sh = 0, sv = 0;
	if (dz < -1e-6)
	{
		sh = -m_fEyeZ / dz;
		sv = (m_fCosZ > 1e-3) ? sh / m_fCosZ : sh * 1000.0;
	}

	// right = (rx, ry); the view direction on the ground is (ry, -rx)
	double rx = m_fRightX, ry = m_fRightY;

	m_Out[0] = _Sat16f(sh * rx * 256.0);	// A: x step per pixel
	m_Out[1] = _Sat16f(-sv * ry * 256.0);	// B: x step per line
	m_Out[2] = _Sat16f(sh * ry * 256.0);	// C: y step per pixel
	m_Out[3] = _Sat16f(sv * rx * 256.0);	// D: y step per line
}

void SNDSP1::CmdProject()
{
	// project a world point to screen coordinates H,V and a size/scale S
	double x = m_In[0] - m_fEyeX;
	double y = m_In[1] - m_fEyeY;
	double z = m_In[2] - m_fEyeZ;

	double depth = x * m_fFwdX + y * m_fFwdY + z * m_fFwdZ;
	double h     = x * m_fRightX + y * m_fRightY;
	double up    = x * m_fUpX + y * m_fUpY + z * m_fUpZ;

	if (depth < 1e-6)
	{
		m_Out[0] = 0;
		m_Out[1] = 0;
		m_Out[2] = 0;
		return;
	}

	double k = m_fLes / depth;
	m_Out[0] = _Sat16f(h * k);
	m_Out[1] = _Sat16f(-up * k);
	m_Out[2] = _Sat16f(k * 256.0);
}

void SNDSP1::CmdTarget()
{
	// ground point (z=0) seen at screen position H,V
	double h = m_In[0];
	double v = m_In[1];
	double les = m_fLes;

	double dx = les * m_fFwdX + h * m_fRightX - v * m_fUpX;
	double dy = les * m_fFwdY + h * m_fRightY - v * m_fUpY;
	double dz = les * m_fFwdZ - v * m_fUpZ;

	if (dz > -1e-6)
	{
		m_Out[0] = 0;
		m_Out[1] = 0;
		return;
	}
	double t = -m_fEyeZ / dz;
	m_Out[0] = _Sat16f(m_fEyeX + t * dx);
	m_Out[1] = _Sat16f(m_fEyeY + t * dy);
}

//
// attitude matrices
//

void SNDSP1::CmdAttitude(Int32 iMatrix)
{
	// m: scale (Q15), then rotation angles around z, y, x
	double m  = m_In[0] / 32768.0;
	double az = _AngleToRad(m_In[1]);
	double ay = _AngleToRad(m_In[2]);
	double ax = _AngleToRad(m_In[3]);

	double sz = sin(az), cz = cos(az);
	double sy = sin(ay), cy = cos(ay);
	double sx = sin(ax), cx = cos(ax);

	double r[3][3] =
	{
		{ cy * cz,                 cy * sz,                 -sy     },
		{ sx * sy * cz - cx * sz,  sx * sy * sz + cx * cz,  sx * cy },
		{ cx * sy * cz + sx * sz,  cx * sy * sz - sx * cz,  cx * cy },
	};

	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++)
			m_Matrix[iMatrix][i][j] = _Sat16f(r[i][j] * m * 32768.0);
}

void SNDSP1::CmdObjective(Int32 iMatrix)
{
	// global (x,y,z) -> object (f,l,u)
	Int32 v[3] = { m_In[0], m_In[1], m_In[2] };
	for (int i = 0; i < 3; i++)
	{
		Int32 s = 0;
		for (int j = 0; j < 3; j++) s += (v[j] * m_Matrix[iMatrix][i][j]) >> 15;
		m_Out[i] = _Sat16(s);
	}
}

void SNDSP1::CmdSubjective(Int32 iMatrix)
{
	// object (f,l,u) -> global (x,y,z): transpose of the attitude matrix
	Int32 v[3] = { m_In[0], m_In[1], m_In[2] };
	for (int i = 0; i < 3; i++)
	{
		Int32 s = 0;
		for (int j = 0; j < 3; j++) s += (v[j] * m_Matrix[iMatrix][j][i]) >> 15;
		m_Out[i] = _Sat16(s);
	}
}

void SNDSP1::CmdScalar(Int32 iMatrix)
{
	// inner product with the first row of the attitude matrix
	Int32 s = 0;
	for (int j = 0; j < 3; j++) s += (m_In[j] * m_Matrix[iMatrix][0][j]) >> 15;
	m_Out[0] = _Sat16(s);
}

void SNDSP1::CmdGyrate()
{
	// rotate attitude angles (z,x,y) by the angular rates (u,f,l)
	double az = _AngleToRad(m_In[0]);
	double ax = _AngleToRad(m_In[1]);
	double u = m_In[3], f = m_In[4], l = m_In[5];

	double cx = cos(ax);
	if (fabs(cx) < 1e-6) cx = (cx < 0) ? -1e-6 : 1e-6;

	double dz = (u * cos(az) - f * sin(az)) / cx;	// placeholder rate mapping
	double dx = u * sin(az) + f * cos(az);
	double dy = l - dz * sin(ax);

	m_Out[0] = (Int16)(m_In[0] + _Sat16f(dz));
	m_Out[1] = (Int16)(m_In[1] + _Sat16f(dx));
	m_Out[2] = (Int16)(m_In[2] + _Sat16f(dy));
}

#endif
