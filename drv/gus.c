/*
 * AUDIONT - Gravis UltraSound (GF1: classic, MAX, ACE, compatibles)
 *
 * Wave out: two looping 16-bit voices play an interleaved stereo ring in GUS
 * memory (the left voice starts at sample 0, the right one at sample 1, both step
 * two samples per output frame), as ZSNES-N's dos/sndisa.c and Mpxplay do.  The
 * timer DPC resamples the engine's 48 kHz to the GF1 rate (617400 / active voices)
 * and uploads the new frames by ISA DMA.  No GUS interrupt is used.
 *
 * MIDI: the other voices are a wavetable synthesizer.  The instruments come from
 * a patch bank file (gusbank.h; default GUSBANK.BIN, registry GusBank), read and
 * uploaded to GUS memory when an instrument is first played; when the memory is
 * full the cache is emptied.  Volume envelopes run on the GF1's volume ramps, the
 * stages are advanced by a 10 ms timer.  The bank is read again when the MIDI device
 * is opened after every handle was closed, so a new bank file needs no restart.
 *
 * Registry: GusPort, GusDma (legacy.c), GusVoices (active voices, 14 - 32,
 * default 24: 25.7 kHz output, 22 wavetable voices; 14 = 44.1 kHz and no MIDI),
 * GusBank (file name below System32\drivers\audiont, or a full NT path).
 *
 * The GF1's registers (voice select, register select, DRAM address) are shared:
 * every access is made with the engine lock held.
 */
#include "audiont.h"
#include "gusbank.h"
#include "gustab.h"

#define RING_GUS      8192                /* stereo frames in GUS memory (32 KB) */
#define STAGE_FRAMES  2048                /* frames per DMA upload (8 KB) */
#define PATCH_BASE    0x8000              /* patches above the ring */
#define LEAD_MS       40
#define GUARD         64
#define FIRST_SYN     2                   /* voices 0 / 1: wave out */
#define MAXV          32
#define VOL_MIN       0x04                /* ramp limits (8-bit volume) */
#define VOL_MAX       0xFB

enum { VS_FREE = 0, VS_ATTACK, VS_DECAY, VS_SUSTAIN, VS_RELEASE, VS_ONESHOT };

typedef struct _GINST {
    BOOLEAN   Loaded, Missing;
    ULONG     Base;                       /* GUS address of the sample data */
    ULONG     NumSamples;
    GB_SAMPLE *S;                         /* sample headers (pool) */
} GINST;

typedef struct _GVOICE {
    UCHAR   State, Chan, Note, Vel;
    BOOLEAN Held;                         /* note off came while the sustain pedal was down */
    ULONG   Age;
    GINST  *Inst;
    const GB_SAMPLE *S;
    UCHAR   Peak;                         /* 8-bit volume of the note */
} GVOICE;

typedef struct _GCHAN {
    UCHAR Program, Volume, Expr, Pan, Sustain, BendRange;
    SHORT Bend;
    UCHAR RpnLsb, RpnMsb;
} GCHAN;

typedef struct _GUS {
    CARD   *Card;
    USHORT  Port;
    ULONG   Dma;
    ULONG   Ram;                          /* bytes of GUS memory */
    ULONG   Voices;                       /* active voices */
    ULONG   Rate;                         /* output rate */
    DMA_BUFFER Stage;                     /* [0, 8K): wave out, [8K, 16K): patches */
    BOOLEAN DmaBusy;
    ULONG   DmaBytes;
    /* wave out */
    SWOUT   Sw;
    ULONG   Wp;                           /* next ring frame written */
    ULONG   LastPos;
    BOOLEAN Run;
    ULONG   Uploads, DmaTimeouts;
    /* synthesizer */
    MIDIPARSE Parse;
    GCHAN   Ch[16];
    GVOICE  V[MAXV];
    ULONG   Age;
    GINST   Inst[GB_INSTS];
    GB_DIR *Dir;
    ULONG   NInst;
    BOOLEAN BankRead, BankBad;
    char    BankName[128];
    ULONG   NextFree;                     /* GUS memory allocator */
    ULONG   Loads, Flushes, Notes;
    KTIMER  Timer;
    KDPC    Dpc;
    BOOLEAN TimerOn, Stopping;
    OSEVENT Mutex;                        /* MIDI of two programs */
} GUS;

/* ------------------------------------------------------------------ */
/* GF1 registers                                                       */
/* ------------------------------------------------------------------ */
static void Out8(GUS *g, UCHAR reg, UCHAR v)  { outb((USHORT)(g->Port + 0x103), reg); outb((USHORT)(g->Port + 0x105), v); }
static void Out16(GUS *g, UCHAR reg, USHORT v) { outb((USHORT)(g->Port + 0x103), reg); outw((USHORT)(g->Port + 0x104), v); }
static UCHAR In8(GUS *g, UCHAR reg)  { outb((USHORT)(g->Port + 0x103), reg); return inb((USHORT)(g->Port + 0x105)); }
static USHORT In16(GUS *g, UCHAR reg) { outb((USHORT)(g->Port + 0x103), reg); return inw((USHORT)(g->Port + 0x104)); }
static void Delay(GUS *g) { ULONG i; for (i = 0; i < 8; i++) (void)inb((USHORT)(g->Port + 0x107)); }
/* voice and ramp control are written twice on the GF1 (a known chip quirk) */
static void Out8d(GUS *g, UCHAR reg, UCHAR v) { Out8(g, reg, v); Delay(g); outb((USHORT)(g->Port + 0x105), v); }
static void Voice(GUS *g, ULONG v) { outb((USHORT)(g->Port + 0x102), (UCHAR)v); }

static UCHAR Peek(GUS *g, ULONG a)
{
    Out16(g, 0x43, (USHORT)a); Out8(g, 0x44, (UCHAR)(a >> 16));
    return inb((USHORT)(g->Port + 0x107));
}
static void Poke(GUS *g, ULONG a, UCHAR v)
{
    Out16(g, 0x43, (USHORT)a); Out8(g, 0x44, (UCHAR)(a >> 16));
    outb((USHORT)(g->Port + 0x107), v);
}

static void Reset(GUS *g)
{
    ULONG i;
    Out8(g, 0x4C, 0);
    for (i = 0; i < 10; i++) Delay(g);
    Out8(g, 0x4C, 1);
    for (i = 0; i < 10; i++) Delay(g);
}

/* addresses: bytes for 8-bit voices, 16-bit samples for 16-bit ones */
static void SetAddr(GUS *g, UCHAR reg, ULONG a)
{
    Out16(g, reg, (USHORT)((a >> 7) & 0x1FFF));
    Out16(g, (UCHAR)(reg + 1), (USHORT)((a << 9) & 0xFFFF));
}
static ULONG GetAddr(GUS *g)
{
    ULONG hi = In16(g, 0x8A), lo = In16(g, 0x8B);
    return (((hi << 16) | lo) & 0x1FFFFFFF) >> 9;
}

BOOLEAN GusProbe(USHORT port)
{
    GUS t;
    UCHAR a, b;
    BOOLEAN ok;
    memset(&t, 0, sizeof(t));
    t.Port = port;
    if (inb((USHORT)(port + 0x103)) == 0xFF && inb((USHORT)(port + 0x105)) == 0xFF &&
        inb((USHORT)(port + 0x107)) == 0xFF) {
        /* nothing decodes the ports; the DRAM test below would read 0xFF too */
    }
    Reset(&t);
    a = Peek(&t, 0); b = Peek(&t, 1);
    Poke(&t, 0, 0xAA); Poke(&t, 1, 0x55);
    ok = Peek(&t, 0) == 0xAA && Peek(&t, 1) == 0x55;
    Poke(&t, 0, a); Poke(&t, 1, b);
    return ok;
}

static ULONG RamSize(GUS *g)
{
    ULONG bank, size = 0x40000;
    UCHAR keep0 = Peek(g, 0);
    Poke(g, 0, 0x00);
    for (bank = 1; bank < 4; bank++) {
        ULONG a = bank * 0x40000;
        UCHAR keep = Peek(g, a);
        Poke(g, a, (UCHAR)(0x5A + bank));
        if (Peek(g, a) != (UCHAR)(0x5A + bank) || Peek(g, 0) != 0x00) break;
        Poke(g, a, keep);
        size = a + 0x40000;
    }
    Poke(g, 0, keep0);
    return size;
}

static void Init(GUS *g)
{
    static const UCHAR dmas[8] = { 0, 1, 0, 2, 0, 3, 4, 5 };
    UCHAR l2;
    ULONG i;
    Reset(g);
    Out8(g, 0x41, 0);
    Out8(g, 0x45, 0);
    Out8(g, 0x49, 0);
    Out8(g, 0x0E, (UCHAR)((g->Voices - 1) | 0xC0));
    (void)inb((USHORT)(g->Port + 6));
    (void)In8(g, 0x41); (void)In8(g, 0x49); (void)In8(g, 0x8F);
    for (i = 0; i < 32; i++) {
        Voice(g, i);
        Out16(g, 0x09, 0);
        Out8d(g, 0x00, 3);
        Out8d(g, 0x0D, 3);
        SetAddr(g, 0x0A, 0);
        Delay(g);
    }
    (void)inb((USHORT)(g->Port + 6));
    (void)In8(g, 0x41); (void)In8(g, 0x49); (void)In8(g, 0x8F);
    Out8(g, 0x4C, 0x03);                  /* running, DAC on, no GF1 interrupts */
    /* DMA latch (both channels the same), no IRQ */
    l2 = (UCHAR)(dmas[g->Dma & 7] | 0x40);
    outb((USHORT)(g->Port + 0x0F), 5);
    outb(g->Port, 0x0B);
    outb((USHORT)(g->Port + 0x0B), 0);
    outb((USHORT)(g->Port + 0x0F), 0);
    outb(g->Port, 0x0B);
    outb((USHORT)(g->Port + 0x0B), (UCHAR)(l2 | 0x80));
    outb(g->Port, 0x4B);
    outb((USHORT)(g->Port + 0x0B), 0x40);
    outb(g->Port, 0x0B);
    outb((USHORT)(g->Port + 0x0B), l2);
    outb(g->Port, 0x4B);
    outb((USHORT)(g->Port + 0x0B), 0x40);
    outb(g->Port, 0x08);                  /* line out on, latches enabled */
}

/* ------------------------------------------------------------------ */
/* DMA to GUS memory (engine lock held)                                */
/* ------------------------------------------------------------------ */
static BOOLEAN DmaDone(GUS *g)
{
    if (!g->DmaBusy) return TRUE;
    if (IsaDmaLeft(g->Dma) && IsaDmaLeft(g->Dma) <= g->DmaBytes) return FALSE;
    g->DmaBusy = FALSE;
    return TRUE;
}

static void DmaWait(GUS *g)
{
    ULONG n;
    for (n = 0; n < 20000 && !DmaDone(g); n++) KeStallExecutionProcessor(5);
    if (g->DmaBusy) { g->DmaTimeouts++; g->DmaBusy = FALSE; }
}

/* bytes at pa -> GUS address dest (32 byte aligned); wide = 16-bit sample data */
static void Upload(GUS *g, ULONG pa, ULONG dest, ULONG bytes, BOOLEAN wide)
{
    ULONG a = dest >> 4;
    if (g->Dma >= 4) a >>= 1;
    (void)In8(g, 0x41);
    Out8(g, 0x41, 0);
    IsaDmaStart(g->Dma, pa, bytes, FALSE, FALSE);
    Out16(g, 0x42, (USHORT)a);
    Out8(g, 0x41, (UCHAR)((g->Dma >= 4 ? 0x04 : 0) | (wide ? 0x40 : 0) | 0x01));
    g->DmaBusy = TRUE;
    g->DmaBytes = bytes;
}

/* finds the channel with a test transfer: the one that wrote the pattern */
static BOOLEAN FindDma(GUS *g)
{
    static const UCHAR chans[] = { 1, 3, 5, 6, 7 };
    ULONG set = OsRegGetDword(L"GusDma", 0xFF), i, k;
    UCHAR *p = g->Stage.Va;
    for (i = 0; i < ARRAYSIZE(chans); i++) {
        ULONG ch = set != 0xFF ? set : chans[i];
        BOOLEAN ok = TRUE;
        g->Dma = ch;
        Init(g);
        for (k = 0; k < 64; k++) { p[k] = (UCHAR)(0x31 + k * 7); Poke(g, PATCH_BASE + k, 0); }
        Upload(g, g->Stage.Pa, PATCH_BASE, 64, FALSE);
        DmaWait(g);
        for (k = 0; k < 64 && ok; k++) if (Peek(g, PATCH_BASE + k) != (UCHAR)(0x31 + k * 7)) ok = FALSE;
        IsaDmaStop(ch);
        Out8(g, 0x41, 0);
        if (ok) return TRUE;
        if (set != 0xFF) break;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* wave out                                                            */
/* ------------------------------------------------------------------ */
static ULONG Position(GUS *g)
{
    ULONG a, b, t;
    Voice(g, 0);
    a = GetAddr(g);
    for (t = 0, b = a; t < 8; t++) {
        b = GetAddr(g);
        if ((a > b ? a - b : b - a) < 0x40) break;
        a = b;
    }
    return (b >> 1) % RING_GUS;
}

static void PcmVoice(GUS *g, ULONG v, ULONG start, UCHAR pan)
{
    Voice(g, v);
    Out8d(g, 0x00, 3);
    SetAddr(g, 0x02, 0);
    SetAddr(g, 0x04, RING_GUS * 2);
    SetAddr(g, 0x0A, start);
    Out16(g, 0x01, 2048);                 /* two samples per frame */
    Out8(g, 0x0C, pan);
    Out16(g, 0x09, 0xF000);
    Out8d(g, 0x0D, 3);
}

static void Feed(CARD *c, GUS *g)
{
    ULONG pos, queued, free, n, i;
    SHORT *st = g->Stage.Va;
    LONG tmp[2 * 128];
    if (!DmaDone(g)) return;
    pos = Position(g);
    g->Sw.DevPlayed += (pos + RING_GUS - g->LastPos) % RING_GUS;
    g->LastPos = pos;
    /* a late DPC: the voices went past what was written, start again behind them */
    if (g->Sw.DevPlayed > g->Sw.DevWritten) {
        g->Sw.DevWritten = g->Sw.DevPlayed;
        g->Wp = pos;
    }
    queued = (ULONG)(g->Sw.DevWritten - g->Sw.DevPlayed);
    n = SwWant(&g->Sw, LEAD_MS);
    free = RING_GUS - GUARD - queued;
    if ((LONG)free < 0) free = 0;
    if (n > free) n = free;
    if (n > RING_GUS - g->Wp) n = RING_GUS - g->Wp;       /* one contiguous upload */
    if (n > STAGE_FRAMES) n = STAGE_FRAMES;
    if (!n) return;
    for (i = 0; i < n; ) {
        ULONG k = MIN(n - i, 128), j;
        SwPull(c, &g->Sw, tmp, k);
        for (j = 0; j < k; j++, i++) {
            LONG l = tmp[j * 2], r = tmp[j * 2 + 1];
            if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
            if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
            st[i * 2] = (SHORT)l; st[i * 2 + 1] = (SHORT)r;
        }
    }
    Upload(g, g->Stage.Pa, g->Wp * 4, n * 4, TRUE);
    g->Wp = (g->Wp + n) % RING_GUS;
    g->Uploads++;
}

static BOOLEAN GusStartPlay(CARD *c)
{
    GUS *g = c->Legacy;
    ULONG i;
    SwInit(&g->Sw, g->Rate, 2, TRUE);
    /* silence in the ring */
    memset(g->Stage.Va, 0, STAGE_FRAMES * 4);
    for (i = 0; i < RING_GUS; i += STAGE_FRAMES) {
        DmaWait(g);
        Upload(g, g->Stage.Pa, i * 4, STAGE_FRAMES * 4, TRUE);
    }
    DmaWait(g);
    g->Wp = 0; g->LastPos = 0;
    Feed(c, g);
    DmaWait(g);
    PcmVoice(g, 0, 0, 0);
    PcmVoice(g, 1, 1, 15);
    Voice(g, 0); Out8(g, 0x00, 0x0C);     /* 16-bit, looping, running */
    Voice(g, 1); Out8(g, 0x00, 0x0C);
    g->Run = TRUE;
    return TRUE;
}

static void GusStopPlay(CARD *c)
{
    GUS *g = c->Legacy;
    ULONG i;
    DmaWait(g);
    for (i = 0; i < 2; i++) {
        Voice(g, i);
        Out16(g, 0x09, 0);
        Out8d(g, 0x00, 3);
    }
    g->Run = FALSE;
    SwFree(&g->Sw);
}

static void GusPlayTick(CARD *c)
{
    GUS *g = c->Legacy;
    if (g->Run) Feed(c, g);
}

static ULONGLONG GusPlayCount(CARD *c)
{
    GUS *g = c->Legacy;
    if (g->Run) {
        ULONG pos = Position(g);
        g->Sw.DevPlayed += (pos + RING_GUS - g->LastPos) % RING_GUS;
        g->LastPos = pos;
    }
    return SwPlayCount(&g->Sw);
}

static ULONG GusPlayPos(CARD *c) { return (ULONG)(GusPlayCount(c) % RING_FRAMES); }

/* ------------------------------------------------------------------ */
/* patch bank                                                          */
/* ------------------------------------------------------------------ */
static void FreeBank(GUS *g)
{
    ULONG i;
    for (i = 0; i < GB_INSTS; i++) { OsFree(g->Inst[i].S); memset(&g->Inst[i], 0, sizeof(GINST)); }
    OsFree(g->Dir); g->Dir = NULL;
    g->NInst = 0;
    g->NextFree = PATCH_BASE;
    g->BankRead = FALSE;
}

/* PASSIVE_LEVEL, no lock */
static void ReadBank(GUS *g)
{
    GB_HEADER h;
    ULONG total = 0, n;
    if (g->BankRead) return;
    g->BankRead = TRUE;
    g->BankBad = TRUE;
    if (!OsRegGetString(L"GusBank", g->BankName, sizeof(g->BankName))) {
        /* the bank made for the card's memory (getpats.sh), else the other one */
        static const char *names[2] = { "fw\\GUSBANK.BIN", "fw\\GUSBANKS.BIN" };
        ULONG k = g->Ram >= 0x100000 ? 0 : 1;
        OsSprintf(g->BankName, sizeof(g->BankName), "%s", names[k]);
        if (OsReadFilePart(g->BankName, 0, &h, sizeof(h), &total) != sizeof(h))
            OsSprintf(g->BankName, sizeof(g->BankName), "%s", names[k ^ 1]);
    }
    if (OsReadFilePart(g->BankName, 0, &h, sizeof(h), &total) != sizeof(h) || memcmp(h.Magic, GB_MAGIC, 8)) {
        LOGE("gus: patch bank %s not found or not a bank (setup copies GUSBANK.BIN to system32\\drivers\\audiont\\fw)", g->BankName);
        return;
    }
    n = MIN(h.Instruments, GB_INSTS);
    g->Dir = OsAlloc(n * sizeof(GB_DIR));
    if (!g->Dir || OsReadFilePart(g->BankName, h.DirOffset, g->Dir, n * sizeof(GB_DIR), NULL) != n * sizeof(GB_DIR)) {
        OsFree(g->Dir); g->Dir = NULL;
        return;
    }
    g->NInst = n;
    g->BankBad = FALSE;
    LOGI("gus: patch bank %s (%u bytes, %u instruments)", g->BankName, total, n);
}

/* empties the patch cache: every wavetable voice stops (lock held) */
static void Flush(GUS *g)
{
    ULONG i;
    for (i = FIRST_SYN; i < g->Voices; i++) {
        Voice(g, i);
        Out8d(g, 0x00, 3);
        Out8d(g, 0x0D, 3);
        Out16(g, 0x09, 0);
        g->V[i].State = VS_FREE;
    }
    for (i = 0; i < GB_INSTS; i++) { OsFree(g->Inst[i].S); g->Inst[i].S = NULL; g->Inst[i].Loaded = FALSE; }
    g->NextFree = PATCH_BASE;
    g->Flushes++;
}

/* reads instrument i and uploads its samples (PASSIVE_LEVEL; takes the lock per chunk) */
static GINST *LoadInst(CARD *c, GUS *g, ULONG i)
{
    GINST *in = &g->Inst[i];
    GB_INST hd;
    UCHAR *rec = NULL;
    ULONG size, hdrs, data, base, off;
    if (in->Loaded) return in;
    if (in->Missing || g->BankBad || i >= g->NInst || !g->Dir[i].Offset) return NULL;
    size = g->Dir[i].Size;
    if (size < sizeof(GB_INST) || size > 4 * 1024 * 1024) { in->Missing = TRUE; return NULL; }
    rec = ExAllocatePool(PagedPool, size);
    if (!rec) return NULL;
    if (OsReadFilePart(g->BankName, g->Dir[i].Offset, rec, size, NULL) != size) goto bad;
    memcpy(&hd, rec, sizeof(hd));
    hdrs = sizeof(GB_INST) + hd.NumSamples * sizeof(GB_SAMPLE);
    if (!hd.NumSamples || hd.NumSamples > 64 || hdrs + hd.DataSize > size) goto bad;
    data = (hd.DataSize + 31) & ~31UL;
    if (PATCH_BASE + data > g->Ram) { LOGE("gus: instrument %u (%u bytes) does not fit in GUS memory", i, data); goto bad; }
    EngineLock(c);
    if (g->NextFree + data > g->Ram) Flush(g);
    base = g->NextFree;
    g->NextFree += data;
    EngineUnlock(c);
    for (off = 0; off < hd.DataSize; off += 8192) {
        ULONG k = MIN(hd.DataSize - off, 8192);
        UCHAR *st = (UCHAR *)g->Stage.Va + 8192;
        EngineLock(c);
        DmaWait(g);
        memcpy(st, rec + hdrs + off, k);
        Upload(g, g->Stage.Pa + 8192, base + off, (k + 1) & ~1UL, FALSE);
        DmaWait(g);
        EngineUnlock(c);
    }
    in->S = OsAlloc(hd.NumSamples * sizeof(GB_SAMPLE));
    if (!in->S) goto bad;
    memcpy(in->S, rec + sizeof(GB_INST), hd.NumSamples * sizeof(GB_SAMPLE));
    in->NumSamples = hd.NumSamples;
    in->Base = base;
    in->Loaded = TRUE;
    g->Loads++;
    ExFreePool(rec);
    LOGV("gus: instrument %u: %u samples, %u bytes at %x", i, hd.NumSamples, hd.DataSize, base);
    return in;
bad:
    in->Missing = TRUE;
    if (rec) ExFreePool(rec);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* wavetable voices (lock held)                                        */
/* ------------------------------------------------------------------ */
/* frequency control: GUS memory samples per output frame, 1/1024 */
static USHORT Fc(GUS *g, const GB_SAMPLE *s, LONG cents)
{
    LONG oct, semi;
    ULONG ratio;
    ULONGLONG fc;
    oct = cents >= 0 ? cents / 1200 : -((-cents + 1199) / 1200);
    cents -= oct * 1200;
    semi = cents / 100;
    ratio = (ULONG)(((ULONGLONG)g_Semi[semi] * g_Cent[cents % 100]) >> 16);
    fc = (ULONGLONG)s->Rate * 1024 * ratio / g->Rate;
    if (oct >= 0) fc <<= oct; else fc >>= -oct;
    fc >>= 16;
    if (fc < 1) fc = 1;
    if (fc > 0xFFFE) fc = 0xFFFE;
    return (USHORT)(fc & ~1UL);           /* bit 0 is not part of the value */
}

static LONG VoiceCents(GUS *g, GVOICE *v)
{
    GCHAN *ch = &g->Ch[v->Chan];
    LONG c;
    if (v->S->Mode & GBS_FIXED) return v->S->Fine;
    c = ((LONG)v->Note - v->S->RootNote) * 100 + v->S->Fine;
    c += (LONG)ch->Bend * ch->BendRange * 100 / 8192;
    return c;
}

/* volume ramp: from -> to (8-bit volumes) in about ms */
static void Ramp(GUS *g, UCHAR from, UCHAR to, ULONG ms)
{
    ULONG d = (from > to ? from - to : to - from) * 16, ticks, s, inc = 63;
    UCHAR lo = from < to ? from : to, hi = from < to ? to : from;
    Out8d(g, 0x0D, 3);                    /* stop the ramp */
    if (!d) return;
    /* every 8^s frames the 12-bit volume (16 steps per 8-bit step) moves by inc / 2
       (the GF1, as 86Box and QEMU model it).  s = 0 (an update every frame) unless
       the ramp is so slow that inc would lose its precision; faster than s = 0,
       inc = 63 is not possible */
    ticks = ms * g->Rate / 1000;
    if (!ticks) ticks = 1;
    for (s = 0; s < 4; s++) {
        inc = (2 * d * (1UL << (3 * s)) + ticks / 2) / ticks;
        if (inc >= 8 || s == 3) break;
    }
    if (inc > 63) inc = 63;
    if (inc < 1) inc = 1;
    Out8(g, 0x06, (UCHAR)((s << 6) | inc));
    Out8(g, 0x07, lo);
    Out8(g, 0x08, hi);
    Out16(g, 0x09, (USHORT)((ULONG)from << 8));
    Out8d(g, 0x0D, (UCHAR)(from > to ? 0x40 : 0x00));
}

static ULONG EnvMs(UCHAR x)
{
    ULONG ms = 1UL << (x >> 4);
    return ms + ((ms * (x & 15)) >> 4);
}

static UCHAR CurVol(GUS *g) { return (UCHAR)(In16(g, 0x89) >> 8); }

/* the synthesizer's level: Master and Synth lines, attenuation in 0.375 dB units */
static ULONG LineAtt(CARD *c)
{
    ULONG a = 0;
    if (c->Lines[LINE_MASTER].Mute || c->Lines[LINE_SYNTH].Mute) return 255;
    a += VolToDb100((USHORT)((c->Lines[LINE_MASTER].Left + c->Lines[LINE_MASTER].Right) / 2));
    a += VolToDb100((USHORT)((c->Lines[LINE_SYNTH].Left + c->Lines[LINE_SYNTH].Right) / 2));
    a = a * 2 / 75;                        /* 1/100 dB -> 0.375 dB */
    return a > 255 ? 255 : a;
}

static UCHAR NotePeak(CARD *c, GUS *g, GVOICE *v)
{
    GCHAN *ch = &g->Ch[v->Chan];
    ULONG att = g_Att[v->Vel] + g_Att[ch->Volume] + g_Att[ch->Expr] + v->S->Volume + LineAtt(c);
    if (att >= VOL_MAX - VOL_MIN) return VOL_MIN;
    return (UCHAR)(VOL_MAX - att);
}

static UCHAR PanOf(GUS *g, GVOICE *v)
{
    LONG p = v->S->Pan == -128 ? (LONG)g->Ch[v->Chan].Pan - 64 : v->S->Pan;
    p = (p + 64) * 15 / 127;
    return (UCHAR)(p < 0 ? 0 : p > 15 ? 15 : p);
}

static void StopVoice(GUS *g, ULONG i)
{
    Voice(g, i);
    Out8d(g, 0x0D, 3);
    Out8d(g, 0x00, 3);
    Out16(g, 0x09, (USHORT)(VOL_MIN << 8));
    g->V[i].State = VS_FREE;
}

static void Release(GUS *g, ULONG i)
{
    GVOICE *v = &g->V[i];
    UCHAR cur;
    if (v->State == VS_FREE || v->State == VS_RELEASE || v->State == VS_ONESHOT) return;
    Voice(g, i);
    cur = CurVol(g);
    v->State = VS_RELEASE;
    if (cur <= VOL_MIN + 1) { StopVoice(g, i); return; }
    Ramp(g, cur, VOL_MIN, EnvMs(v->S->Release));
}

static ULONG AllocVoice(GUS *g)
{
    ULONG i, best = 0, bestAge = 0xFFFFFFFF;
    for (i = FIRST_SYN; i < g->Voices; i++) if (g->V[i].State == VS_FREE) return i;
    /* the oldest releasing voice, else the oldest */
    for (i = FIRST_SYN; i < g->Voices; i++)
        if (g->V[i].State == VS_RELEASE && g->V[i].Age < bestAge) { best = i; bestAge = g->V[i].Age; }
    if (best) return best;
    for (i = FIRST_SYN; i < g->Voices; i++)
        if (g->V[i].Age < bestAge) { best = i; bestAge = g->V[i].Age; }
    return best;
}

static void StartVoice(CARD *c, GUS *g, ULONG i)
{
    GVOICE *v = &g->V[i];
    const GB_SAMPLE *s = v->S;
    ULONG base = v->Inst->Base + s->DataOffset;
    UCHAR ctrl = 0;
    Voice(g, i);
    Out8d(g, 0x00, 3);
    Out8d(g, 0x0D, 3);
    if (s->Mode & GBS_LOOP) {
        SetAddr(g, 0x02, base + s->LoopStart);
        SetAddr(g, 0x04, base + s->LoopEnd);
        ctrl = (UCHAR)(0x08 | ((s->Mode & GBS_BIDI) ? 0x10 : 0));
    } else {
        SetAddr(g, 0x02, base);
        SetAddr(g, 0x04, base + (s->Length ? s->Length - 1 : 0));
    }
    SetAddr(g, 0x0A, base);
    Out16(g, 0x01, Fc(g, s, VoiceCents(g, v)));
    Out8(g, 0x0C, PanOf(g, v));
    v->Peak = NotePeak(c, g, v);
    Ramp(g, VOL_MIN, v->Peak, EnvMs(s->Attack));
    Out8d(g, 0x00, ctrl);                 /* 8-bit, running */
    v->State = (s->Mode & GBS_ONESHOT) ? VS_ONESHOT : VS_ATTACK;
}

static void NoteOff(GUS *g, UCHAR ch, UCHAR note)
{
    ULONG i;
    for (i = FIRST_SYN; i < g->Voices; i++) {
        GVOICE *v = &g->V[i];
        if (v->State == VS_FREE || v->Chan != ch || v->Note != note || v->State == VS_RELEASE) continue;
        if (g->Ch[ch].Sustain) v->Held = TRUE;
        else Release(g, i);
    }
}

static void AllOff(GUS *g, UCHAR ch, BOOLEAN kill)
{
    ULONG i;
    for (i = FIRST_SYN; i < g->Voices; i++)
        if (g->V[i].State != VS_FREE && g->V[i].Chan == ch) {
            if (kill) StopVoice(g, i); else Release(g, i);
        }
}

static void Retune(GUS *g, UCHAR ch)
{
    ULONG i;
    for (i = FIRST_SYN; i < g->Voices; i++)
        if (g->V[i].State != VS_FREE && g->V[i].Chan == ch) {
            Voice(g, i);
            Out16(g, 0x01, Fc(g, g->V[i].S, VoiceCents(g, &g->V[i])));
        }
}

static void ResetChannels(GUS *g)
{
    ULONG i;
    for (i = 0; i < 16; i++) {
        GCHAN *ch = &g->Ch[i];
        ch->Program = 0; ch->Volume = 100; ch->Expr = 127; ch->Pan = 64; ch->Sustain = 0;
        ch->Bend = 0; ch->BendRange = 2; ch->RpnLsb = ch->RpnMsb = 0x7F;
    }
}

static VOID NTAPI SynthDpc(PKDPC dpc, PVOID ctx, PVOID a1, PVOID a2);

static void TimerOn(GUS *g)
{
    LARGE_INTEGER due;
    if (g->TimerOn || g->Stopping) return;
    g->TimerOn = TRUE;
    due.QuadPart = -100000;
    KeSetTimer(&g->Timer, due, &g->Dpc);
}

/* envelope stages: every 10 ms while a wavetable voice sounds */
static VOID NTAPI SynthDpc(PKDPC dpc, PVOID ctx, PVOID a1, PVOID a2)
{
    GUS *g = ctx;
    CARD *c = g->Card;
    ULONG i, active = 0;
    (void)dpc; (void)a1; (void)a2;
    EngineLock(c);
    g->TimerOn = FALSE;
    for (i = FIRST_SYN; i < g->Voices; i++) {
        GVOICE *v = &g->V[i];
        UCHAR vc, rc;
        if (v->State == VS_FREE) continue;
        Voice(g, i);
        vc = In8(g, 0x80);
        rc = In8(g, 0x8D);
        if (vc & 1) {                     /* the sample ended */
            if (g_DebugLevel >= 3) LOGT("gus: voice %u ended (ctrl %02x ramp %02x vol %04x)", i, vc, rc, In16(g, 0x89));
            StopVoice(g, i);
            continue;
        }
        switch (v->State) {
        case VS_ATTACK:
            if (rc & 1) {
                if (v->S->Sustain && v->Peak > VOL_MIN + v->S->Sustain) {
                    Ramp(g, v->Peak, (UCHAR)(v->Peak - v->S->Sustain), EnvMs(v->S->Decay));
                    v->State = VS_DECAY;
                } else v->State = VS_SUSTAIN;
            }
            break;
        case VS_DECAY:
            if (rc & 1) v->State = VS_SUSTAIN;
            break;
        case VS_RELEASE:
            if ((rc & 1) || CurVol(g) <= VOL_MIN + 1) { StopVoice(g, i); continue; }
            break;
        }
        if (v->State != VS_FREE) active++;
    }
    if (active) TimerOn(g);
    EngineUnlock(c);
}

static void NoteOn(CARD *c, GUS *g, UCHAR ch, UCHAR note, UCHAR vel)
{
    ULONG idx = ch == 9 ? 128 + note : g->Ch[ch].Program, i, k;
    GINST *in;
    const GB_SAMPLE *s = NULL;
    GVOICE *v;
    if (g->Voices <= FIRST_SYN) return;
    ReadBank(g);
    in = LoadInst(c, g, idx);
    if (!in && ch != 9 && idx) in = LoadInst(c, g, 0);     /* missing program: piano */
    if (!in) return;
    for (k = 0; k < in->NumSamples; k++)
        if (note >= in->S[k].LowNote && note <= in->S[k].HighNote) { s = &in->S[k]; break; }
    if (!s) s = &in->S[0];
    EngineLock(c);
    if (!in->Loaded) { EngineUnlock(c); return; }       /* flushed meanwhile */
    /* the same note again on the channel: the old one is released */
    for (i = FIRST_SYN; i < g->Voices; i++)
        if (g->V[i].State != VS_FREE && g->V[i].State != VS_RELEASE && g->V[i].Chan == ch && g->V[i].Note == note)
            Release(g, i);
    i = AllocVoice(g);
    v = &g->V[i];
    if (v->State != VS_FREE) StopVoice(g, i);
    v->Chan = ch; v->Note = note; v->Vel = vel; v->Held = FALSE;
    v->Inst = in; v->S = s; v->Age = ++g->Age;
    StartVoice(c, g, i);
    g->Notes++;
    if (g_DebugLevel >= 2 && g->Notes <= 40) {
        Voice(g, i);
        LOGV("gus: note %u ch %u -> voice %u: ctrl %02x ramp %02x vol %04x addr %x fc %04x (start %x end %x)",
             note, ch, i, In8(g, 0x80), In8(g, 0x8D), In16(g, 0x89), GetAddr(g), In16(g, 0x81),
             v->Inst->Base + s->DataOffset, v->Inst->Base + s->DataOffset + s->Length);
    }
    TimerOn(g);
    EngineUnlock(c);
}

static void Controller(CARD *c, GUS *g, UCHAR ch, UCHAR cc, UCHAR val)
{
    GCHAN *x = &g->Ch[ch];
    ULONG i;
    EngineLock(c);
    switch (cc) {
    case 7: x->Volume = val; break;
    case 11: x->Expr = val; break;
    case 10: x->Pan = val; break;
    case 64:
        x->Sustain = val >= 64;
        if (!x->Sustain)
            for (i = FIRST_SYN; i < g->Voices; i++)
                if (g->V[i].Held && g->V[i].Chan == ch) { g->V[i].Held = FALSE; Release(g, i); }
        break;
    case 100: x->RpnLsb = val; break;
    case 101: x->RpnMsb = val; break;
    case 6: if (!x->RpnLsb && !x->RpnMsb) x->BendRange = val > 24 ? 24 : val; break;
    case 120: AllOff(g, ch, TRUE); break;
    case 121: x->Expr = 127; x->Sustain = 0; x->Bend = 0; Retune(g, ch); break;
    case 123: case 124: case 125: case 126: case 127: AllOff(g, ch, FALSE); break;
    }
    if (cc == 7 || cc == 11 || cc == 10) {
        /* level / pan of the sounding notes */
        for (i = FIRST_SYN; i < g->Voices; i++) {
            GVOICE *v = &g->V[i];
            if (v->State == VS_FREE || v->Chan != ch) continue;
            Voice(g, i);
            if (cc == 10) { Out8(g, 0x0C, PanOf(g, v)); continue; }
            if (v->State == VS_SUSTAIN || v->State == VS_ONESHOT) {
                UCHAR p = NotePeak(c, g, v);
                UCHAR tgt = (UCHAR)(v->S->Sustain && p > VOL_MIN + v->S->Sustain ? p - v->S->Sustain : p);
                if (v->State == VS_ONESHOT) tgt = p;
                Ramp(g, CurVol(g), tgt, 20);
                v->Peak = p;
            }
        }
    }
    EngineUnlock(c);
}

static void Message(void *ctx, UCHAR st, UCHAR d1, UCHAR d2)
{
    CARD *c = ctx;
    GUS *g = c->Legacy;
    UCHAR ch = st & 15;
    switch (st & 0xF0) {
    case 0x80: EngineLock(c); NoteOff(g, ch, d1); EngineUnlock(c); break;
    case 0x90:
        if (d2) NoteOn(c, g, ch, d1, d2);
        else { EngineLock(c); NoteOff(g, ch, d1); EngineUnlock(c); }
        break;
    case 0xB0: Controller(c, g, ch, d1, d2); break;
    case 0xC0: g->Ch[ch].Program = d1; break;
    case 0xE0:
        EngineLock(c);
        g->Ch[ch].Bend = (SHORT)(((d2 << 7) | d1) - 8192);
        Retune(g, ch);
        EngineUnlock(c);
        break;
    case 0xF0:
        if (st == 0xFF) {                 /* system reset */
            ULONG i;
            EngineLock(c);
            for (i = 0; i < 16; i++) AllOff(g, (UCHAR)i, TRUE);
            ResetChannels(g);
            EngineUnlock(c);
        }
        break;
    }
}

static void Sysex(void *ctx, const UCHAR *m, ULONG n)
{
    /* GM / GS / XG reset */
    if ((n >= 4 && m[0] == 0x7E && m[2] == 0x09 && m[3] == 0x01) ||
        (n >= 8 && m[0] == 0x41 && m[2] == 0x42 && m[3] == 0x12 && m[4] == 0x40 && m[5] == 0x00 && m[6] == 0x7F) ||
        (n >= 6 && m[0] == 0x43 && m[2] == 0x4C && m[3] == 0 && m[4] == 0 && m[5] == 0x7E))
        Message(ctx, 0xFF, 0, 0);
}

static void GusMidiBytes(CARD *c, const UCHAR *p, ULONG n)
{
    GUS *g = c->Legacy;
    OsEventWait(&g->Mutex, 0x7FFFFFFF);
    MidiParse(&g->Parse, p, n, Message, Sysex, c);
    OsEventSet(&g->Mutex);
}

static void GusMidiReset(CARD *c)
{
    GUS *g = c->Legacy;
    ULONG i;
    EngineLock(c);
    for (i = 0; i < 16; i++) AllOff(g, (UCHAR)i, FALSE);
    ResetChannels(g);
    memset(&g->Parse, 0, sizeof(g->Parse));
    EngineUnlock(c);
}

/* every MIDI handle closed: the bank file is read again on the next note */
static void GusMidiClose(CARD *c)
{
    GUS *g = c->Legacy;
    OsEventWait(&g->Mutex, 0x7FFFFFFF);
    EngineLock(c);
    Flush(g);
    EngineUnlock(c);
    FreeBank(g);
    OsEventSet(&g->Mutex);
}

static MIDIOPS g_GusSynth = { GusMidiBytes, GusMidiReset, GusMidiClose, MOD_SYNTH, 0 };

/* ------------------------------------------------------------------ */
static NTSTATUS GusInit(CARD *c)
{
    GUS *g = c->Legacy;
    ULONG v;
    if (!g) return STATUS_INSUFFICIENT_RESOURCES;
    g->Card = c;
    g->Port = c->IoPort;
    v = OsRegGetDword(L"GusVoices", 24);
    if (v < 14) v = 14;
    if (v > 32) v = 32;
    g->Voices = v;
    g->Rate = 617400 / v;
    if (!IsaAllocDma(&g->Stage, 16384, FALSE)) return STATUS_INSUFFICIENT_RESOURCES;
    OsEventInit(&g->Mutex);
    OsEventSet(&g->Mutex);
    EngineLock(c);
    if (!FindDma(g)) {
        EngineUnlock(c);
        LOGE("gus: no DMA channel works (set GusDma)");
        return STATUS_NO_SUCH_DEVICE;
    }
    g->Ram = RamSize(g);
    Init(g);
    EngineUnlock(c);
    c->Dma = (UCHAR)g->Dma;
    c->MemoryKB = g->Ram / 1024;
    ResetChannels(g);
    g->NextFree = PATCH_BASE;
    KeInitializeTimer(&g->Timer);
    KeInitializeDpc(&g->Dpc, SynthDpc, g);
    OsSprintf(c->Desc, sizeof(c->Desc), "Gravis UltraSound");
    c->CanRecord = FALSE;
    c->LatencyFrames += LEAD_MS * (ENG_RATE / 1000);
    c->LatencyMaxFrames += LEAD_MS * (ENG_RATE / 1000);
    if (g->Voices > FIRST_SYN + 2 && OsRegGetDword(L"Synth", 1) != 2) {
        c->MidiHw = &g_GusSynth;
        g_GusSynth.Voices = (USHORT)(g->Voices - FIRST_SYN);
    } else c->WantSynth = TRUE;           /* GusVoices 14 or Synth = 2: the FM synthesizer */
    LOGI("gus: port %x, DMA %u, %u KB, %u voices (%u Hz)", g->Port, g->Dma, g->Ram / 1024, g->Voices, g->Rate);
    return STATUS_SUCCESS;
}

static void GusShutdown(CARD *c)
{
    GUS *g = c->Legacy;
    if (!g) return;
    g->Stopping = TRUE;
    KeCancelTimer(&g->Timer);
    KeRemoveQueueDpc(&g->Dpc);
    if (g->Stage.Va) {
        EngineLock(c);
        DmaWait(g);
        Reset(g);
        IsaDmaStop(g->Dma);
        EngineUnlock(c);
    }
    FreeBank(g);
    SwFree(&g->Sw);
    if (g->Stage.Alloc) MmFreeContiguousMemory(g->Stage.Alloc);
    g->Stage.Alloc = NULL;
}

static ULONG GusDump(CARD *c, char *buf, ULONG size)
{
    GUS *g = c->Legacy;
    ULONG i, used = 0;
    for (i = FIRST_SYN; i < g->Voices; i++) used += g->V[i].State != VS_FREE;
    return (ULONG)OsSprintf(buf, (int)size,
        "Gravis UltraSound at %x, DMA %u, %u KB, %u voices, %u Hz\r\n"
        "wave out: %u frames played, %u uploads, %u DMA timeouts, %u starved\r\n"
        "wavetable: bank %s%s, %u notes, %u voices sounding, %u loads, %u flushes, %u of %u KB used\r\n",
        g->Port, g->Dma, g->Ram / 1024, g->Voices, g->Rate,
        (ULONG)g->Sw.DevPlayed, g->Uploads, g->DmaTimeouts, g->Sw.Starved,
        g->BankName[0] ? g->BankName : "(not read yet)", g->BankBad && g->BankRead ? " (missing)" : "",
        g->Notes, used, g->Loads, g->Flushes, (g->NextFree - PATCH_BASE) / 1024, (g->Ram - PATCH_BASE) / 1024);
}

static BOOLEAN NoRec(CARD *c) { (void)c; return FALSE; }
static void NoStop(CARD *c) { (void)c; }
static ULONG NoPos(CARD *c) { (void)c; return 0; }

const HWOPS g_GusOps = {
    "gus", GusInit, GusShutdown, GusStartPlay, GusStopPlay, GusPlayPos, GusPlayTick,
    NoRec, NoStop, NoPos, NULL, NULL, NULL, NULL, GusDump, GusPlayCount
};

void *GusAlloc(void) { return OsAlloc(sizeof(GUS)); }
