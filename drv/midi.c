/*
 * AUDIONT - MIDI byte stream parser for the hardware synthesizers
 * (running status, system common / real time, system exclusive)
 */
#include "audiont.h"

ULONG MidiMsgLen(UCHAR st)
{
    switch (st & 0xF0) {
    case 0xC0: case 0xD0: return 1;
    case 0xF0:
        if (st == 0xF1 || st == 0xF3) return 1;
        if (st == 0xF2) return 2;
        return 0;
    default: return 2;
    }
}

void MidiParse(MIDIPARSE *p, const UCHAR *b, ULONG n, MIDI_MSG_FN msg, MIDI_SYSEX_FN sx, void *ctx)
{
    ULONG i;
    for (i = 0; i < n; i++) {
        UCHAR x = b[i];
        if (x >= 0xF8) {                               /* real time: no effect on running status */
            if (x == 0xFF) msg(ctx, 0xFF, 0, 0);
            continue;
        }
        if (p->InSysex) {
            if (x == 0xF7 || (x & 0x80)) {
                if (sx) sx(ctx, p->Sysex, p->SysexLen);
                p->InSysex = FALSE;
                if (x == 0xF7) continue;
            } else {
                if (p->SysexLen < sizeof(p->Sysex)) p->Sysex[p->SysexLen++] = x;
                continue;
            }
        }
        if (x & 0x80) {
            if (x == 0xF0) { p->InSysex = TRUE; p->SysexLen = 0; p->Status = 0; continue; }
            p->Status = x; p->Need = (UCHAR)MidiMsgLen(x); p->Have = 0;
            if (x >= 0xF0) {                           /* system common cancels running status */
                if (!p->Need) msg(ctx, x, 0, 0);
                else { p->Status = x; }
                if (!p->Need) p->Status = 0;
            }
            continue;
        }
        if (!p->Status) continue;
        p->Data[p->Have++] = x;
        if (p->Have >= p->Need) {
            msg(ctx, p->Status, p->Data[0], p->Need > 1 ? p->Data[1] : 0);
            p->Have = 0;
            if (p->Status >= 0xF0) p->Status = 0;
        }
    }
}
