/*
 * AUDIONT - Yamaha OPL2 / OPL3 FM synthesizer chips (AdLib, Sound Blaster, Pro Audio
 * Spectrum and most other ISA cards: the AdLib ports 388h - 38Bh)
 *
 * A MIDI out device the chip plays: General MIDI on its 9 (OPL2) or 18 (OPL3) channels,
 * with the instruments of an FM bank (fmbank.h).  The bank's OPL registers are written
 * as they are (a bank made from .SBI .IBK .OP2 .WOPL patches); an instrument without
 * them is converted from AUDIONT's operators (the built-in instruments too).  OPL3 plays
 * 4-operator instruments on its 4-operator channel pairs (FmFourOp), "double voice"
 * instruments on two channels.
 *
 * Registry: Opl (1 = look for a chip, default; 0 = no; 2 / 3 = an OPL2 / OPL3 there), OplPort (default 388h),
 * OplBank (default fw\OPLBANK.BIN: DMXOPL3, General MIDI with drums).  The bank is read
 * again once every program has closed the MIDI device.
 *
 * Called at PASSIVE_LEVEL from IOCTL_MIDI_PLAY; an event used as a mutex keeps the
 * messages of two programs apart.  Windows NT's own AdLib driver uses the same chip:
 * only one of them should be installed (Opl = 0).
 */
#include "audiont.h"
#include "fmbank.h"
#include "synthtab.h"

#define OPL_CH 18

typedef struct _OPLPATCH {
    UCHAR Mode;                           /* FBO_2OP / FBO_4OP / FBO_DOUBLE */
    UCHAR R[2][11];                       /* mod 20 40 60 80 E0, car 20 40 60 80 E0, C0 */
    CHAR  Note[2];                        /* semitones per pair */
    CHAR  Fine;                           /* cents of the second voice (FBO_DOUBLE) */
    UCHAR Perc;                           /* drums: the note played (0 = the drum note) */
} OPLPATCH;

typedef struct _OPLV {
    UCHAR Busy;                           /* key on */
    UCHAR Chan, Note, Vel, Sustained;
    UCHAR Four;                           /* the first channel of a 4-operator pair */
    UCHAR Second;                         /* the second channel of a 4-operator pair */
    UCHAR B0;                             /* block / F-number high bits written (no key on) */
    UCHAR Car;                            /* carrier operators: bit 0 = mod, 1 = car of this
                                             channel; 2, 3 = of the pair's second channel */
    UCHAR Tl[4];                          /* the patch's 40h registers (mod, car, mod 2, car 2) */
    LONG  Cents;                          /* the pitch: note * 100 + offsets, without the bend */
    ULONG Age;
} OPLV;

typedef struct _OCHAN {
    UCHAR Program, Volume, Expr, Pan, Sustain, BendRange, RpnMsb, RpnLsb;
    LONG  Bend;
} OCHAN;

typedef struct _OPL {
    USHORT   Port;
    BOOLEAN  Opl3, Ok, BankRead, FourOp;
    ULONG    NCh;
    OPLV     V[OPL_CH];
    OCHAN    Ch[16];
    OPLPATCH Bank[FB_COUNT];
    UCHAR    Has[FB_COUNT];
    UCHAR    Conn4;                       /* register 104h: 4-operator pairs */
    ULONG    Age, Notes, Writes, FromFile;
    char     BankName[128];
    OSEVENT  Mutex;
    MIDIPARSE Parse;
    CARD    *Card;
} OPL;

static const UCHAR g_OpOff[9] = { 0, 1, 2, 8, 9, 10, 16, 17, 18 };
static const UCHAR g_Prim4[6] = { 0, 1, 2, 9, 10, 11 };          /* 4-op pairs: n and n + 3 */
/* attenuation of MIDI velocity / volume / expression, 0.75 dB (TL) units: 40 log (x / 127) */
static const UCHAR g_Att40[128] = {
    63, 63, 63, 63, 63, 63, 63, 63, 63, 61, 59, 57, 55, 53, 51, 49, 48, 47, 45, 44, 43, 42, 41, 40,
    39, 38, 37, 36, 35, 34, 33, 33, 32, 31, 31, 30, 29, 29, 28, 27, 27, 26, 26, 25, 25, 24, 24, 23,
    23, 22, 22, 21, 21, 20, 20, 19, 19, 19, 18, 18, 17, 17, 17, 16, 16, 16, 15, 15, 14, 14, 14, 13,
    13, 13, 13, 12, 12, 12, 11, 11, 11, 10, 10, 10, 10, 9, 9, 9, 8, 8, 8, 8, 7, 7, 7, 7, 6, 6, 6, 6,
    6, 5, 5, 5, 5, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 0, 0, 0
};

/* ------------------------------------------------------------------ */
/* the chip                                                            */
/* ------------------------------------------------------------------ */
static void Wp(USHORT port, BOOLEAN opl3, USHORT reg, UCHAR v)
{
    USHORT p = (USHORT)(port + ((reg & 0x100) ? 2 : 0));
    outb(p, (UCHAR)reg);
    KeStallExecutionProcessor(opl3 ? 1 : 4);           /* OPL2: 3.3 us after the address */
    outb((USHORT)(p + 1), v);
    KeStallExecutionProcessor(opl3 ? 1 : 23);          /* and 23 us after the data */
}

static void W(OPL *o, USHORT reg, UCHAR v) { Wp(o->Port, o->Opl3, reg, v); o->Writes++; }

/* timer 1 test (as the AdLib documentation gives it); an OPL3 (YMF262) reads 0 in status
   bits 1 and 2, an OPL2 (YM3812) 1.  Some emulated OPL2 (QEMU's AdLib) read 0 too: Opl = 2
   says what the chip is. */
BOOLEAN OplProbe(USHORT port, BOOLEAN *opl3)
{
    UCHAR s1, s2;
    if (inb(port) == 0xFF) return FALSE;
    Wp(port, FALSE, 0x04, 0x60);
    Wp(port, FALSE, 0x04, 0x80);
    s1 = inb(port);
    Wp(port, FALSE, 0x02, 0xFF);
    Wp(port, FALSE, 0x04, 0x21);
    KeStallExecutionProcessor(200);
    s2 = inb(port);
    Wp(port, FALSE, 0x04, 0x60);
    Wp(port, FALSE, 0x04, 0x80);
    if ((s1 & 0xE0) != 0 || (s2 & 0xE0) != 0xC0) return FALSE;
    *opl3 = (s2 & 0x06) == 0;
    return TRUE;
}
static USHORT ChReg(ULONG ch) { return (USHORT)((ch >= 9 ? 0x100 : 0) + ch % 9); }
static USHORT OpReg(ULONG ch, ULONG car) { return (USHORT)((ch >= 9 ? 0x100 : 0) + g_OpOff[ch % 9] + (car ? 3 : 0)); }

static void ChipInit(OPL *o)
{
    ULONG i;
    if (o->Opl3) { W(o, 0x105, 0x01); W(o, 0x104, 0x00); }
    W(o, 0x01, 0x20);                                  /* waveform select on (OPL2) */
    W(o, 0x08, 0x00);
    W(o, 0xBD, 0x00);                                  /* melodic mode */
    for (i = 0; i < o->NCh; i++) {
        W(o, (USHORT)(0xB0 + ChReg(i)), 0);
        W(o, (USHORT)(0x40 + OpReg(i, 0)), 0x3F);
        W(o, (USHORT)(0x40 + OpReg(i, 1)), 0x3F);
        W(o, (USHORT)(0x80 + OpReg(i, 0)), 0xFF);
        W(o, (USHORT)(0x80 + OpReg(i, 1)), 0xFF);
        memset(&o->V[i], 0, sizeof(o->V[i]));
    }
    o->Conn4 = 0;
}

/* ------------------------------------------------------------------ */
/* AUDIONT operators -> OPL registers                                  */
/* ------------------------------------------------------------------ */
/* AUDIONT time code -> ms: 1 ms * 2^(x / 9.5) */
static ULONG CodeMs(UCHAR x)
{
    ULONG k = (ULONG)x * 1536 / 19;                    /* 1/768 octaves */
    return (g_Pow2[k % 768] << (k / 768)) >> 16;
}

/* the OPL rate (1 - 15) whose time (k ms at rate 1, halving per step) is nearest */
static UCHAR RateFor(ULONG ms, ULONG k)
{
    UCHAR r;
    for (r = 15; r > 1; r--) if ((k >> (r - 1)) * 3 >= ms * 2) break;   /* not faster than about ms */
    return r;
}

/* amplitude x of 127 -> attenuation in dB-steps of 'step' 1/100 dB (TL: 75, SL: 300) */
static UCHAR AttFor(ULONG x, ULONG step, UCHAR max)
{
    ULONG a;
    UCHAR t;
    if (!x) return max;
    if (x >= 127) return 0;
    /* -20 log10(x / 127) in 1/100 dB, from the bit length of 127 / x (6.02 dB per bit) */
    a = 0;
    {
        ULONG v = 127UL << 16, d = x;
        ULONG q = v / d, e = 0;
        while (q >= (2UL << 16)) { q >>= 1; e++; }
        /* q in [1, 2): log2 by the table */
        for (t = 0; t < 255 && t < 768 && g_Pow2[t * 3] < q; t++) ;
        a = e * 602 + (ULONG)t * 3 * 602 / 768;
    }
    a = (a + step / 2) / step;
    return (UCHAR)(a > max ? max : a);
}

static UCHAR MultFor(UCHAR m2)
{
    static const UCHAR t[16] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };
    UCHAR i, best = 1;
    ULONG bd = 255;
    for (i = 0; i < 16; i++) {
        ULONG d = t[i] > m2 ? t[i] - m2 : m2 - t[i];
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

static void OpRegs(BOOLEAN opl3, const FMOP *op, BOOLEAN am, BOOLEAN vib, UCHAR *r)
{
    static const UCHAR w3[8] = { 0, 1, 2, 3, 6, 2, 0, 0 }, w2[8] = { 0, 1, 2, 3, 3, 2, 0, 0 };
    UCHAR ar = op->A == 0 ? 15 : RateFor(CodeMs(op->A), 706);
    UCHAR dr = op->S >= 127 ? 0 : RateFor(CodeMs(op->D), 5611);
    UCHAR rr = RateFor(CodeMs(op->R), 5611);
    r[0] = (UCHAR)((am ? 0x80 : 0) | (vib ? 0x40 : 0) | 0x20 | (op->KeyScale >= 4 ? 0x10 : 0) | MultFor(op->Mult));
    r[1] = AttFor(op->Level, 75, 63);
    r[2] = (UCHAR)((ar << 4) | dr);
    r[3] = (UCHAR)((AttFor(op->S, 300, 15) << 4) | rr);
    r[4] = (opl3 ? w3 : w2)[op->Wave & 7];
}

static void FromPatch(BOOLEAN opl3, const PATCH *p, OPLPATCH *x)
{
    memset(x, 0, sizeof(*x));
    x->Mode = FBO_2OP;
    OpRegs(opl3, &p->Mod, p->Tremolo != 0, p->Vibrato != 0, x->R[0]);
    OpRegs(opl3, &p->Car, p->Tremolo != 0, p->Vibrato != 0, x->R[0] + 5);
    x->R[0][10] = (UCHAR)(((p->Feedback & 7) << 1) | (p->Alg ? 1 : 0));
    x->Note[0] = p->Transpose;
}

/* ------------------------------------------------------------------ */
/* the bank (PASSIVE_LEVEL)                                            */
/* ------------------------------------------------------------------ */
static void LoadBank(OPL *o)
{
    FB_HEADER h;
    UCHAR *recs = NULL;
    ULONG i, n, total = 0, size;
    for (i = 0; i < 128; i++) { FromPatch(o->Opl3, &g_GmPatch[i], &o->Bank[i]); o->Has[i] = 1; }
    for (i = 128; i < FB_COUNT; i++) o->Has[i] = 0;
    o->FourOp = OsRegGetDword(L"FmFourOp", 1) ? TRUE : FALSE;
    o->BankRead = TRUE;
    o->FromFile = 0;
    if (!OsRegGetString(L"OplBank", o->BankName, sizeof(o->BankName)))
        OsSprintf(o->BankName, sizeof(o->BankName), "fw\\OPLBANK.BIN");
    if (OsReadFilePart(o->BankName, 0, &h, sizeof(h), &total) != sizeof(h) || memcmp(h.Magic, FB_MAGIC, 8) ||
        h.RecSize < sizeof(FB_REC) || h.RecSize > 1024 || !h.Count) {
        LOGI("opl: no bank %s: the built-in instruments (no drums)", o->BankName);
        return;
    }
    n = MIN(h.Count, FB_COUNT);
    size = n * h.RecSize;
    recs = ExAllocatePool(PagedPool, size);
    if (!recs) return;
    if (OsReadFilePart(o->BankName, sizeof(h), recs, size, NULL) != size) { ExFreePool(recs); return; }
    for (i = 0; i < n; i++) {
        const FB_REC *r = (const FB_REC *)(recs + i * h.RecSize);
        const FB_OPL *q = (const FB_OPL *)(recs + i * h.RecSize + sizeof(FB_REC));
        OPLPATCH *x = &o->Bank[i];
        if (!r->Present) continue;
        if (h.RecSize >= FB_RECSIZE && q->OplMode >= FBO_2OP && q->OplMode <= FBO_DOUBLE) {
            x->Mode = q->OplMode;
            memcpy(x->R, q->OplReg, sizeof(x->R));
            x->Note[0] = q->OplNote[0]; x->Note[1] = q->OplNote[1];
            x->Fine = q->OplFine;
            x->Perc = q->OplPerc & 127;
        } else {
            PATCH p;
            memcpy(&p.Mod, r->Op[0], 10); memcpy(&p.Car, r->Op[1], 10);
            p.Alg = r->Alg & 1; p.Feedback = r->Feedback & 7; p.Vibrato = r->Vibrato; p.Tremolo = r->Tremolo;
            p.Layer = 0; p.Transpose = r->Transpose; p.Noise = 0; p.Flags = 0;
            FromPatch(o->Opl3, &p, x);
            x->Perc = r->FixedNote & 127;
        }
        o->Has[i] = 1;
        o->FromFile++;
    }
    ExFreePool(recs);
    LOGI("opl: bank %s: %u instruments", o->BankName, o->FromFile);
}

/* ------------------------------------------------------------------ */
/* voices                                                              */
/* ------------------------------------------------------------------ */
static ULONG ChanAtt(OPL *o, const OCHAN *c, UCHAR vel)
{
    CARD *cd = o->Card;
    ULONG a = (ULONG)g_Att40[vel] + g_Att40[c->Volume] + g_Att40[c->Expr];
    /* the mixer's Master and MIDI lines (midiOutSetVolume) */
    if (cd->Lines[LINE_MASTER].Mute || cd->Lines[LINE_SYNTH].Mute) return 63;
    a += (VolToDb100((USHORT)(((ULONG)cd->Lines[LINE_MASTER].Left + cd->Lines[LINE_MASTER].Right) / 2)) +
          VolToDb100((USHORT)(((ULONG)cd->Lines[LINE_SYNTH].Left + cd->Lines[LINE_SYNTH].Right) / 2))) / 75;
    return a;
}

static UCHAR WithAtt(UCHAR r40, ULONG att)
{
    ULONG t = (r40 & 0x3F) + att;
    return (UCHAR)((r40 & 0xC0) | (t > 63 ? 63 : t));
}

static void SetLevels(OPL *o, ULONG ch)
{
    OPLV *v = &o->V[ch];
    ULONG att = ChanAtt(o, &o->Ch[v->Chan], v->Vel), k;
    for (k = 0; k < 4; k++) {
        ULONG c = k < 2 ? ch : ch + 3;
        if (k >= 2 && !v->Four) break;
        W(o, (USHORT)(0x40 + OpReg(c, k & 1)), (v->Car & (1 << k)) ? WithAtt(v->Tl[k], att) : v->Tl[k]);
    }
}

static UCHAR PanBits(OPL *o, UCHAR pan)
{
    if (!o->Opl3) return 0;
    return (UCHAR)(pan < 32 ? 0x10 : pan > 96 ? 0x20 : 0x30);
}

/* F-number and block of v->Cents plus the channel's bend */
static void SetPitch(OPL *o, ULONG ch, BOOLEAN keyOn)
{
    OPLV *v = &o->V[ch];
    OCHAN *c = &o->Ch[v->Chan];
    LONG cents = v->Cents + c->Bend * (LONG)c->BendRange * 100 / 8192, n64, block;
    ULONG fnum;
    if (cents < 0) cents = 0;
    if (cents > 12700) cents = 12700;
    n64 = cents * 64 / 100;
    fnum = (ULONG)(((ULONGLONG)22601843UL * g_Pow2[n64 % 768]) >> 32);   /* note 0 at block -1 */
    block = n64 / 768 - 1;
    if (block < 0) { fnum >>= -block; block = 0; }
    while (block > 7) { fnum <<= 1; block--; }
    if (fnum > 1023) fnum = 1023;
    v->B0 = (UCHAR)((block << 2) | (fnum >> 8));
    W(o, (USHORT)(0xA0 + ChReg(ch)), (UCHAR)fnum);
    W(o, (USHORT)(0xB0 + ChReg(ch)), (UCHAR)(v->B0 | (keyOn ? 0x20 : 0)));
}

static void KeyOff(OPL *o, ULONG ch)
{
    OPLV *v = &o->V[ch];
    if (!v->Busy) return;
    v->Busy = FALSE;
    v->Sustained = FALSE;
    W(o, (USHORT)(0xB0 + ChReg(ch)), v->B0);
}

/* a 4-operator pair back to two 2-operator channels */
static void PairOff(OPL *o, ULONG p)
{
    ULONG a = g_Prim4[p];
    KeyOff(o, a); KeyOff(o, a + 3);
    o->V[a].Four = FALSE; o->V[a + 3].Second = FALSE;
    if (o->Conn4 & (1 << p)) { o->Conn4 &= (UCHAR)~(1 << p); W(o, 0x104, o->Conn4); }
}

static LONG PairOf(ULONG ch)
{
    ULONG p;
    for (p = 0; p < 6; p++) if (g_Prim4[p] == ch || g_Prim4[p] + 3 == ch) return (LONG)p;
    return -1;
}

static ULONG Alloc2(OPL *o)
{
    ULONG i, best = 0, bestScore = 0;
    LONG p;
    for (i = 0; i < o->NCh; i++) {
        OPLV *v = &o->V[i];
        ULONG score = o->Age - v->Age + (v->Busy ? 0 : 0x80000000UL);
        if (v->Second || (v->Four && v->Busy)) continue;
        if (score >= bestScore) { bestScore = score; best = i; }
    }
    p = PairOf(best);
    if (o->V[best].Four && p >= 0) PairOff(o, (ULONG)p);
    KeyOff(o, best);
    return best;
}

static ULONG Alloc4(OPL *o)
{
    ULONG p, best = 0, bestScore = 0;
    for (p = 0; p < 6; p++) {
        OPLV *a = &o->V[g_Prim4[p]], *b = &o->V[g_Prim4[p] + 3];
        ULONG sa = o->Age - a->Age + (a->Busy ? 0 : 0x40000000UL);
        ULONG sb = o->Age - b->Age + (b->Busy ? 0 : 0x40000000UL);
        ULONG score = (sa < sb ? sa : sb) + (!a->Busy && !b->Busy ? 0x80000000UL : 0);
        if (score >= bestScore) { bestScore = score; best = p; }
    }
    KeyOff(o, g_Prim4[best]); KeyOff(o, g_Prim4[best] + 3);
    o->V[g_Prim4[best] + 3].Four = FALSE;
    if (!(o->Conn4 & (1 << best))) { o->Conn4 |= (UCHAR)(1 << best); W(o, 0x104, o->Conn4); }
    o->V[g_Prim4[best]].Four = TRUE;
    o->V[g_Prim4[best] + 3].Second = TRUE;
    return g_Prim4[best];
}

/* the operators of one pair into channel ch; carriers: bit 0 = mod, bit 1 = car */
static void PairRegs(OPL *o, ULONG ch, const UCHAR *r, UCHAR pan)
{
    ULONG k;
    for (k = 0; k < 2; k++) {
        const UCHAR *x = r + k * 5;
        USHORT op = OpReg(ch, k);
        W(o, (USHORT)(0x20 + op), x[0]);
        W(o, (USHORT)(0x40 + op), 0x3F);               /* levels follow (SetLevels) */
        W(o, (USHORT)(0x60 + op), x[2]);
        W(o, (USHORT)(0x80 + op), x[3]);
        W(o, (USHORT)(0xE0 + op), (UCHAR)(o->Opl3 ? x[4] & 7 : x[4] & 3));
    }
    W(o, (USHORT)(0xC0 + ChReg(ch)), (UCHAR)((r[10] & 0x0F) | PanBits(o, pan)));
}

static void Start(OPL *o, ULONG ch, UCHAR chan, UCHAR note, UCHAR vel, LONG cents)
{
    OPLV *v = &o->V[ch];
    v->Busy = TRUE; v->Chan = chan; v->Note = note; v->Vel = vel; v->Sustained = FALSE;
    v->Age = ++o->Age;
    v->Cents = cents;
    SetLevels(o, ch);
    SetPitch(o, ch, TRUE);
}

static void NoteOff(OPL *o, UCHAR chan, UCHAR note)
{
    ULONG i;
    for (i = 0; i < o->NCh; i++) {
        OPLV *v = &o->V[i];
        if (!v->Busy || v->Second || v->Chan != chan || v->Note != note) continue;
        if (o->Ch[chan].Sustain >= 64) { v->Sustained = TRUE; continue; }
        KeyOff(o, i);
    }
}

static void NoteOn(OPL *o, UCHAR chan, UCHAR note, UCHAR vel)
{
    OCHAN *c = &o->Ch[chan];
    const OPLPATCH *p;
    ULONG idx = chan == 9 ? 128 + note : c->Program, ch;
    UCHAR play = note, pan = c->Pan;
    if (!vel) { NoteOff(o, chan, note); return; }
    if (!o->Has[idx]) {
        if (chan == 9) return;
        idx = 0;
    }
    p = &o->Bank[idx];
    if (chan == 9 && p->Perc) play = p->Perc;
    NoteOff(o, chan, note);                            /* the same note again: the old one goes */
    if (p->Mode == FBO_4OP && o->Opl3 && o->FourOp) {
        ch = Alloc4(o);
        PairRegs(o, ch, p->R[0], pan);
        PairRegs(o, ch + 3, p->R[1], pan);
        o->V[ch].Tl[0] = p->R[0][1]; o->V[ch].Tl[1] = p->R[0][6];
        o->V[ch].Tl[2] = p->R[1][1]; o->V[ch].Tl[3] = p->R[1][6];
        /* carriers by the connection bits of the two pairs */
        switch ((p->R[0][10] & 1) | ((p->R[1][10] & 1) << 1)) {
        case 0:  o->V[ch].Car = 0x8; break;            /* 1 -> 2 -> 3 -> 4 */
        case 1:  o->V[ch].Car = 0x9; break;            /* 1 + 2 -> 3 -> 4 */
        case 2:  o->V[ch].Car = 0xA; break;            /* 1 -> 2 + 3 -> 4 */
        default: o->V[ch].Car = 0xD; break;            /* 1 + 2 -> 3 + 4 */
        }
        o->V[ch + 3].Chan = chan; o->V[ch + 3].Age = o->Age + 1;
        Start(o, ch, chan, note, vel, ((LONG)play + p->Note[0]) * 100);
        o->Notes++;
        return;
    }
    ch = Alloc2(o);
    PairRegs(o, ch, p->R[0], pan);
    o->V[ch].Tl[0] = p->R[0][1]; o->V[ch].Tl[1] = p->R[0][6];
    o->V[ch].Car = (UCHAR)((p->R[0][10] & 1) ? 0x3 : 0x2);
    Start(o, ch, chan, note, vel, ((LONG)play + p->Note[0]) * 100);
    if (p->Mode == FBO_DOUBLE) {
        ch = Alloc2(o);
        PairRegs(o, ch, p->R[1], pan);
        o->V[ch].Tl[0] = p->R[1][1]; o->V[ch].Tl[1] = p->R[1][6];
        o->V[ch].Car = (UCHAR)((p->R[1][10] & 1) ? 0x3 : 0x2);
        Start(o, ch, chan, note, vel, ((LONG)play + p->Note[1]) * 100 + p->Fine);
    }
    o->Notes++;
}

static void ForChannel(OPL *o, UCHAR chan, ULONG what)
{
    ULONG i;
    for (i = 0; i < o->NCh; i++) {
        OPLV *v = &o->V[i];
        if (!v->Busy || v->Second || v->Chan != chan) continue;
        switch (what) {
        case 0: SetLevels(o, i); break;
        case 1: SetPitch(o, i, TRUE); break;
        case 3: if (v->Sustained) KeyOff(o, i); break;
        default: KeyOff(o, i); break;
        }
    }
}

static void ResetChannels(OPL *o)
{
    ULONG i;
    for (i = 0; i < 16; i++) {
        OCHAN *c = &o->Ch[i];
        memset(c, 0, sizeof(*c));
        c->Volume = 100; c->Expr = 127; c->Pan = 64; c->BendRange = 2;
        c->RpnMsb = c->RpnLsb = 127;
    }
}

static void AllOff(OPL *o)
{
    ULONG i;
    for (i = 0; i < o->NCh; i++) KeyOff(o, i);
}

static void Message(void *ctx, UCHAR st, UCHAR d1, UCHAR d2)
{
    OPL *o = ctx;
    UCHAR chan = st & 15;
    OCHAN *c = &o->Ch[chan];
    switch (st & 0xF0) {
    case 0x80: NoteOff(o, chan, d1); break;
    case 0x90: NoteOn(o, chan, d1, d2); break;
    case 0xC0: c->Program = d1; break;
    case 0xE0: c->Bend = (LONG)((d2 << 7) | d1) - 8192; ForChannel(o, chan, 1); break;
    case 0xB0:
        switch (d1) {
        case 7:  c->Volume = d2; ForChannel(o, chan, 0); break;
        case 11: c->Expr = d2; ForChannel(o, chan, 0); break;
        case 10: c->Pan = d2; break;                    /* OPL3: for the notes that follow */
        case 64: c->Sustain = d2; if (d2 < 64) ForChannel(o, chan, 3); break;
        case 100: c->RpnLsb = d2; break;
        case 101: c->RpnMsb = d2; break;
        case 6: if (!c->RpnMsb && !c->RpnLsb) c->BendRange = d2 > 24 ? 24 : d2; break;
        case 120: case 123: case 124: case 125: case 126: case 127: ForChannel(o, chan, 4); break;
        case 121: c->Expr = 127; c->Sustain = 0; c->Bend = 0; ForChannel(o, chan, 1); break;
        }
        break;
    case 0xF0:
        if (st == 0xFF) { AllOff(o); ResetChannels(o); }
        break;
    }
}

static void Sysex(void *ctx, const UCHAR *m, ULONG n)
{
    OPL *o = ctx;
    /* GM on, GS reset, XG on */
    if ((n >= 4 && m[0] == 0x7E && m[2] == 0x09 && (m[3] == 0x01 || m[3] == 0x03)) ||
        (n >= 9 && m[0] == 0x41 && m[2] == 0x42 && m[3] == 0x12 && m[4] == 0x40 && m[5] == 0x00 && m[6] == 0x7F) ||
        (n >= 7 && m[0] == 0x43 && (m[1] & 0xF0) == 0x10 && m[2] == 0x4C && m[3] == 0 && m[4] == 0 && m[5] == 0x7E)) {
        AllOff(o);
        ResetChannels(o);
    }
}

/* ------------------------------------------------------------------ */
/* MIDI out (PASSIVE_LEVEL)                                            */
/* ------------------------------------------------------------------ */
static void OplBytes(CARD *c, const UCHAR *p, ULONG n)
{
    OPL *o = c->Legacy;
    if (!o->Ok) return;
    OsEventWait(&o->Mutex, 0x7FFFFFFF);
    if (!o->BankRead) LoadBank(o);
    MidiParse(&o->Parse, p, n, Message, Sysex, o);
    OsEventSet(&o->Mutex);
}

static void OplReset(CARD *c)
{
    OPL *o = c->Legacy;
    if (!o->Ok) return;
    OsEventWait(&o->Mutex, 0x7FFFFFFF);
    AllOff(o);
    ResetChannels(o);
    memset(&o->Parse, 0, sizeof(o->Parse));
    OsEventSet(&o->Mutex);
}

/* the last handle went: the bank is read again next time */
static void OplClose(CARD *c)
{
    OPL *o = c->Legacy;
    OsEventWait(&o->Mutex, 0x7FFFFFFF);
    o->BankRead = FALSE;
    OsEventSet(&o->Mutex);
}

static MIDIOPS g_OplMidi = { OplBytes, OplReset, OplClose, MOD_FMSYNTH, 18 };

static NTSTATUS OplInit(CARD *c)
{
    OPL *o = c->Legacy;
    if (!o) return STATUS_INSUFFICIENT_RESOURCES;
    OsEventInit(&o->Mutex);
    OsEventSet(&o->Mutex);
    o->Card = c;
    o->NCh = o->Opl3 ? 18 : 9;
    g_OplMidi.Voices = (USHORT)o->NCh;
    ChipInit(o);
    ResetChannels(o);
    o->Ok = TRUE;
    OsSprintf(c->Desc, sizeof(c->Desc), o->Opl3 ? "Yamaha OPL3 FM" : "Yamaha OPL2 FM");
    c->MidiOnly = TRUE;
    c->MidiHw = &g_OplMidi;
    c->CanRecord = FALSE;
    c->Lines[LINE_WAVE].Present = FALSE;
    return STATUS_SUCCESS;
}

static void OplShutdown(CARD *c)
{
    OPL *o = c->Legacy;
    if (o && o->Ok) AllOff(o);
}

static ULONG OplDump(CARD *c, char *buf, ULONG size)
{
    OPL *o = c->Legacy;
    return (ULONG)OsSprintf(buf, (int)size, "%s at %x: %u channels, %u notes, %u register writes, "
                            "bank %s (%u instruments from it)\r\n", o->Opl3 ? "OPL3" : "OPL2", o->Port,
                            o->NCh, o->Notes, o->Writes, o->BankName[0] ? o->BankName : "(not read yet)", o->FromFile);
}

static BOOLEAN NoPlay(CARD *c) { (void)c; return FALSE; }
static void NoStop(CARD *c) { (void)c; }
static ULONG NoPos(CARD *c) { (void)c; return 0; }

const HWOPS g_OplOps = {
    "opl", OplInit, OplShutdown, NoPlay, NoStop, NoPos, NULL,
    NoPlay, NoStop, NoPos, NULL, NULL, NULL, NULL, OplDump, NULL
};

void *OplAlloc(USHORT port, BOOLEAN opl3)
{
    OPL *o = OsAlloc(sizeof(OPL));
    if (o) { o->Port = port; o->Opl3 = opl3; }
    return o;
}
