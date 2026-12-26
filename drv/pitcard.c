/*
 * AUDIONT - PC speaker and LPT DACs (Covox Speech Thing, stereo LPT DAC, Disney
 * Sound Source, FTL Sound Adapter, SiliconSoft SoundJr)
 *
 * The samples are played by the PIT sample clock (pit.c).  The timer DPC turns the
 * engine's 48 kHz stereo into device samples (swout.c) and queues them for it.
 *
 *  - PC speaker: pulse-width modulation through PIT counter 2 in mode 0 (one pulse
 *    per tick, its length is the sample), as ZSNES-N's DOS driver does.  The tick
 *    rate is the carrier: 18 kHz by default (PitRate), 64 levels.
 *  - Covox and compatibles: the byte on the data port of the parallel port.
 *  - stereo LPT DAC: the strobe line selects the channel (86Box's "Stereo LPT DAC").
 *  - Disney Sound Source: a 16 byte FIFO that plays at 7 kHz; a byte is written
 *    while status bit 6 (full) is clear.
 */
#include "audiont.h"

#define LEAD_MS   40                      /* device ring filled this far ahead */

typedef struct _PITCARD {
    PIT_CLIENT Cl;                        /* first: the ISR sees only this */
    SWOUT   Sw;
    ULONG   Kind;                         /* PIT_xxx */
    ULONG   LptType;                      /* LPTDAC_xxx */
    ULONG   Div;                          /* PIT counts per tick (speaker pulse range) */
    ULONG   LastRd;
    ULONG   Stuck, StuckRd;               /* Disney: timer ticks without progress */
    ULONG   Started;
} PITCARD;

/* LPT DAC types (registry LptDac) */
enum { LPTDAC_NONE = 0, LPTDAC_COVOX, LPTDAC_STEREO, LPTDAC_DISNEY, LPTDAC_SOUNDJR, LPTDAC_FTL };

static const char *LptName(ULONG t)
{
    switch (t) {
    case LPTDAC_STEREO:  return "Stereo LPT DAC";
    case LPTDAC_DISNEY:  return "Disney Sound Source";
    case LPTDAC_SOUNDJR: return "SoundJr LPT DAC";
    case LPTDAC_FTL:     return "FTL Sound Adapter";
    default:             return "Covox LPT DAC";
    }
}

/* the Disney Sound Source (FIFO full flag) or the FTL adapter (pin 17 looped to 12) */
BOOLEAN LptDacDetect(USHORT port, ULONG *kind)
{
    ULONG i;
    UCHAR st;
    if (inb((USHORT)(port + 1)) == 0xFF && inb(port) == 0xFF) return FALSE;   /* no port */
    /* FTL: control bit 3 (select in, inverted) shows on status bit 5 (paper out) */
    outb((USHORT)(port + 2), 0x04);
    OsStallUs(10);
    st = inb((USHORT)(port + 1));
    outb((USHORT)(port + 2), 0x0C);
    OsStallUs(10);
    if ((st & 0x20) && !(inb((USHORT)(port + 1)) & 0x20)) {
        outb((USHORT)(port + 2), 0x04);
        *kind = LPTDAC_FTL;
        return TRUE;
    }
    outb((USHORT)(port + 2), 0x04);
    /* Disney: status bit 6 is clear until 16 bytes are queued, then set */
    if (inb((USHORT)(port + 1)) & 0x40) return FALSE;
    for (i = 0; i < 32 && !(inb((USHORT)(port + 1)) & 0x40); i++) outb(port, 0x80);
    if (i >= 8 && i < 32) {
        OsStallUs(5000);                  /* 7 kHz: drains 35 bytes in 5 ms */
        if (!(inb((USHORT)(port + 1)) & 0x40)) { *kind = LPTDAC_DISNEY; return TRUE; }
    }
    return FALSE;
}

static NTSTATUS PitInit(CARD *c)
{
    PITCARD *p = c->Legacy;
    if (!PitUsable()) return STATUS_NOT_SUPPORTED;
    p->Div = PitDivisor();
    if (c->Type == HW_PCSPK) {
        p->Kind = PIT_SPEAKER;
        OsSprintf(c->Desc, sizeof(c->Desc), "PC Speaker");
    } else {
        p->Kind = p->LptType == LPTDAC_STEREO ? PIT_LPT_STEREO : p->LptType == LPTDAC_DISNEY ? PIT_LPT_DISNEY : PIT_LPT_MONO;
        p->Cl.Port = c->IoPort;
        /* SoundJr: control bits 1-3 are the volume (7 = full); others: normal printer state */
        p->Cl.Ctrl = p->LptType == LPTDAC_SOUNDJR ? 0x0E : 0x04;
        OsSprintf(c->Desc, sizeof(c->Desc), "%s", LptName(p->LptType));
    }
    p->Cl.Kind = p->Kind;
    c->CanRecord = FALSE;
    c->WantSynth = TRUE;
    /* the device ring holds LEAD_MS: the engine renders that much further ahead */
    c->LatencyFrames += LEAD_MS * (ENG_RATE / 1000);
    c->LatencyMaxFrames += LEAD_MS * (ENG_RATE / 1000);
    c->Lines[LINE_PCSPK].Present = FALSE;
    return STATUS_SUCCESS;
}

static void PitShutdown(CARD *c)
{
    PITCARD *p = c->Legacy;
    if (!p) return;
    SwFree(&p->Sw);
}

static __inline__ UCHAR ToByte(PITCARD *p, LONG v)
{
    if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
    if (p->Kind == PIT_SPEAKER)
        return (UCHAR)(1 + ((ULONG)(v + 32768) * (p->Div - 2)) / 65536);
    return (UCHAR)((v >> 8) + 128);
}

/* moves the frames the device has played forward and refills its ring */
static void Feed(CARD *c, PITCARD *p)
{
    PIT_CLIENT *cl = &p->Cl;
    ULONG rd = cl->Rd, n, free, i;
    LONG tmp[128 * 2];
    p->Sw.DevPlayed += rd - p->LastRd;
    p->LastRd = rd;
    n = SwWant(&p->Sw, LEAD_MS);
    free = PIT_RING - 1 - (cl->Wr - rd);
    if (n > free) n = free;
    while (n) {
        ULONG k = MIN(n, 128), wr = cl->Wr;
        SwPull(c, &p->Sw, tmp, k);
        for (i = 0; i < k; i++, wr++) {
            LONG l = tmp[i * 2], r = tmp[i * 2 + 1];
            UCHAR *d = cl->Ring[wr & (PIT_RING - 1)];
            if (p->Kind == PIT_LPT_STEREO) { d[0] = ToByte(p, l); d[1] = ToByte(p, r); }
            else d[0] = d[1] = ToByte(p, (l + r) >> 1);
        }
        __asm__ __volatile__("" ::: "memory");
        cl->Wr = wr;                      /* published after the bytes */
        n -= k;
    }
}

static void SpeakerOn(PITCARD *p)
{
    ULONG fl = IntSave();
    outb(0x43, 0x90);                     /* counter 2, low byte only, mode 0 */
    outb(0x42, (UCHAR)(p->Div / 2));
    outb(0x61, (UCHAR)(inb(0x61) | 3));   /* gate on, speaker data on */
    IntRestore(fl);
}

static BOOLEAN PitStartPlay(CARD *c)
{
    PITCARD *p = c->Legacy;
    PIT_CLIENT *cl = &p->Cl;
    ULONG rate = p->Kind == PIT_LPT_DISNEY ? 7000 : PitRate();
    SwInit(&p->Sw, rate, p->Kind == PIT_LPT_STEREO ? 2 : 1, FALSE);
    cl->Rd = cl->Wr = 0;
    p->LastRd = 0;
    p->Stuck = p->StuckRd = 0;
    cl->Holds = 0;
    cl->Last[0] = cl->Last[1] = p->Kind == PIT_SPEAKER ? (UCHAR)(p->Div / 2) : 0x80;
    Feed(c, p);
    if (p->Kind == PIT_SPEAKER) SpeakerOn(p);
    else {
        outb((USHORT)(cl->Port + 2), cl->Ctrl);
        outb(cl->Port, 0x80);
    }
    if (!PitAttach(cl)) {
        LOGE("card%u: the PIT sample clock is not available", c->Index);
        return FALSE;
    }
    p->Started++;
    return TRUE;
}

static void PitStopPlay(CARD *c)
{
    PITCARD *p = c->Legacy;
    PitDetach(&p->Cl);
    if (p->Kind == PIT_SPEAKER) {
        ULONG fl = IntSave();
        outb(0x61, (UCHAR)(inb(0x61) & ~3));
        IntRestore(fl);
    } else if (p->Kind != PIT_LPT_DISNEY) {
        outb(p->Cl.Port, 0x80);
    }
    LOGV("card%u: stopped, %u ticks without data", c->Index, p->Cl.Holds);
}

static void PitPlayTick(CARD *c)
{
    PITCARD *p = c->Legacy;
    PitCheck();
    if (p->Kind == PIT_LPT_DISNEY) {
        /* the Sound Source pulses ACK (the printer port's interrupt) each time its FIFO
           takes a byte again: the port's interrupt stays off (control bit 4), the parallel
           port driver may have turned it on */
        if (inb((USHORT)(p->Cl.Port + 2)) & 0x10) outb((USHORT)(p->Cl.Port + 2), p->Cl.Ctrl);
        /* a Sound Source that takes nothing (not there, switched off): after 300 ms the
           queued bytes count as played, or the programs would wait for them forever */
        if (p->Cl.Rd == p->StuckRd && p->Cl.Rd != p->Cl.Wr) {
            if (++p->Stuck >= 30) {
                ULONG fl = IntSave();
                p->Cl.Rd = p->Cl.Wr;
                IntRestore(fl);
                if (p->Stuck == 30) LOGE("card%u: the Disney Sound Source takes no data", c->Index);
            }
        } else p->Stuck = 0;
        p->StuckRd = p->Cl.Rd;
    }
    if (p->Kind == PIT_SPEAKER) {
        /* a beep (HalMakeBeep, the console's Beep) reprograms counter 2 or turns the
           speaker off: back to one-shot mode */
        ULONG fl = IntSave();
        UCHAR st;
        outb(0x43, 0xE8);                 /* read-back: status of counter 2 */
        st = inb(0x42);
        if ((st & 0x0E) != 0 || (inb(0x61) & 3) != 3) {
            outb(0x43, 0x90);
            outb(0x61, (UCHAR)(inb(0x61) | 3));
        }
        IntRestore(fl);
    }
    Feed(c, p);
}

static ULONGLONG PitPlayCount(CARD *c)
{
    PITCARD *p = c->Legacy;
    PIT_CLIENT *cl = &p->Cl;
    ULONG rd = cl->Rd;
    p->Sw.DevPlayed += rd - p->LastRd;
    p->LastRd = rd;
    return SwPlayCount(&p->Sw);
}

static ULONG PitPlayPos(CARD *c) { return (ULONG)(PitPlayCount(c) % RING_FRAMES); }
static BOOLEAN NoRec(CARD *c) { (void)c; return FALSE; }
static void NoStop(CARD *c) { (void)c; }
static ULONG NoPos(CARD *c) { (void)c; return 0; }

static ULONG PitCardDump(CARD *c, char *buf, ULONG size)
{
    PITCARD *p = c->Legacy;
    ULONG n = (ULONG)OsSprintf(buf, (int)size,
        "%s, %s%x\r\nrate %u Hz, %u frames played, %u queued, %u ticks without data, %u starved\r\n",
        c->Desc, p->Kind == PIT_SPEAKER ? "port " : "LPT port ", p->Kind == PIT_SPEAKER ? 0x61 : c->IoPort,
        p->Sw.Rate, (ULONG)p->Sw.DevPlayed, (ULONG)(p->Sw.DevWritten - p->Sw.DevPlayed), p->Cl.Holds, p->Sw.Starved);
    return n + PitDump(buf + n, size - n);
}

const HWOPS g_PcSpkOps = {
    "pcspk", PitInit, PitShutdown, PitStartPlay, PitStopPlay, PitPlayPos, PitPlayTick,
    NoRec, NoStop, NoPos, NULL, NULL, NULL, NULL, PitCardDump, PitPlayCount
};
const HWOPS g_LptDacOps = {
    "lptdac", PitInit, PitShutdown, PitStartPlay, PitStopPlay, PitPlayPos, PitPlayTick,
    NoRec, NoStop, NoPos, NULL, NULL, NULL, NULL, PitCardDump, PitPlayCount
};

/* legacy.c: the state of a PIT card */
void *PitCardAlloc(ULONG lptType)
{
    PITCARD *p = OsAlloc(sizeof(PITCARD));
    if (p) p->LptType = lptType;
    return p;
}
