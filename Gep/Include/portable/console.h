/*
	console.h (portable)

	Debug console output. The portable implementation writes to stdout/stderr.
*/

#ifndef _console_h
#define _console_h

#ifdef __cplusplus
extern "C" {
#endif

enum ConE
{
	CON_STANDARD,
	CON_WARNING,
	CON_ERROR,
	CON_DEBUG,

	CON_NUM
};

void ConInit();
void ConShutdown();
void ConPuts(enum ConE eCon, const char *pString);
void ConPrint(const Char *pFormat, ...);
void ConPrintf(const Char *pFormat, ...);
void ConWarning(const Char *pFormat, ...);
void ConError(const Char *pFormat, ...);
void ConDebug(const Char *pFormat, ...);

// messages up to this level are printed (CON_ERROR by default)
void ConSetLevel(enum ConE eLevel);

#ifdef __cplusplus
}
#endif

#endif
