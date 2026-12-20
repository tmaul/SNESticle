/*
	console.c (portable)

	Debug console output to stdout/stderr.
*/

#include <stdio.h>
#include <stdarg.h>
#include "types.h"
#include "console.h"

static enum ConE _Con_eLevel = CON_ERROR;

void ConInit() {}
void ConShutdown() {}

void ConSetLevel(enum ConE eLevel)
{
	_Con_eLevel = eLevel;
}

void ConPuts(enum ConE eCon, const char *pString)
{
	if (eCon > _Con_eLevel) return;
	fputs(pString, (eCon == CON_STANDARD) ? stdout : stderr);
}

static void _ConVPrint(enum ConE eCon, const Char *pFormat, va_list Args)
{
	char Str[1024];
	if (eCon > _Con_eLevel) return;
	vsnprintf(Str, sizeof(Str), pFormat, Args);
	ConPuts(eCon, Str);
}

#define CON_PRINT_FUNC(_Name, _eCon) \
void _Name(const Char *pFormat, ...) \
{ \
	va_list Args; \
	va_start(Args, pFormat); \
	_ConVPrint(_eCon, pFormat, Args); \
	va_end(Args); \
}

CON_PRINT_FUNC(ConPrint, CON_STANDARD)
CON_PRINT_FUNC(ConPrintf, CON_STANDARD)
CON_PRINT_FUNC(ConWarning, CON_WARNING)
CON_PRINT_FUNC(ConError, CON_ERROR)
CON_PRINT_FUNC(ConDebug, CON_DEBUG)
