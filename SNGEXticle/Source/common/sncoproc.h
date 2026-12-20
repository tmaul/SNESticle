
#ifndef _SNCOPROC_H
#define _SNCOPROC_H

//
// Interface for cartridge coprocessors that run alongside the SNES CPU
// (Super FX, SA-1, ...). The system advances a coprocessor in master clock
// cycles and forwards accesses to the coprocessor's I/O window to it.
//

class SNCoproc
{
public:
	virtual ~SNCoproc() {}

	virtual void	Reset() = 0;

	// true if the 16-bit address (within banks 00-3F/80-BF) is a coprocessor I/O port
	virtual Bool	IsIO(Uint32 uAddr) = 0;
	virtual Uint8	ReadIO(Uint32 uAddr) = 0;
	virtual void	WriteIO(Uint32 uAddr, Uint8 uData) = 0;

	// run for the given number of master clock cycles
	virtual void	Run(Int32 nCycles) = 0;

	// state of the coprocessor's IRQ line to the SNES CPU
	virtual Bool	GetIRQ() = 0;
};

#endif
