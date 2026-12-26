/*
 * AUDIONT - stand-ins for the AC'97 / HD Audio / Smart Sound / USB back-ends in the
 * default build (make MODERN=1 builds them in; see the Makefile)
 */
#include "audiont.h"

#ifndef AUDIONT_MODERN
BOOLEAN UsbAudInit(void) { return FALSE; }
void    UsbAudShutdown(void) { }
void    UsbAudFreeCard(CARD *c) { (void)c; }
BOOLEAN UsbMidiOut(CARD *c, const UCHAR *p, ULONG n) { (void)c; (void)p; (void)n; return FALSE; }
void    UsbMidiReset(CARD *c) { (void)c; }
BOOLEAN UsbConnected(CARD *c) { (void)c; return TRUE; }
#endif
