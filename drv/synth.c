/*
 * AUDIONT - General MIDI synthesizer
 *
 * 32-voice, 2-operator FM synthesizer with a full GM instrument set and a
 * synthesized drum kit (pitched tone + filtered noise + metallic ring
 * modulation).  Integer arithmetic only.  Rendered at 48 kHz straight into
 * the software mixer, so MIDI and wave audio play at the same time.
 *
 * MIDI events are time-stamped on arrival and applied with a constant
 * latency (the mixer latency), giving sub-millisecond timing jitter.
 * Supports program/bank change, volume, expression, pan, modulation,
 * sustain, pitch bend with RPN bend range, all-notes/sound-off, reset
 * controllers, GM/GS/XG reset, GS drum part assignment, master volume.
 *
 * SynthType 1: a wavetable synthesizer instead, which plays the instruments of a GUS
 * patch bank (gusbank.h; WaveBank, default fw\GUSBANK.BIN) in software on any card.
 * An instrument is read into memory (at most WaveMemoryKB, default 4096; the least
 * recently used go) when a program change or note for it is sent: IOCTL_MIDI_PLAY looks
 * at the bytes at PASSIVE_LEVEL before they are queued (SynthPrefetch).
 */
#include "audiont.h"
#include "synthtab.h"
#include "fmbank.h"
#include "gusbank.h"

#ifdef __x86_64__
#define USER_LIMIT 0x7FFFFFF0000ULL
#else
#define USER_LIMIT 0x7FFF0000UL
#endif

#define NVOICES     32
#define NEVENTS     1024
#define ENV_ONE     (1UL << 30)
#define ENV_OFF     (1UL << 16)          /* about -84 dB */

enum { ST_ATTACK, ST_DECAY, ST_SUSTAIN, ST_RELEASE, ST_OFF };

typedef struct _VOICE {
    UCHAR  Active, Chan, Note, Vel, Drum, Released, Sustained, Layer;
    UCHAR  Pitch;                       /* note played when not Note (FM drum at a fixed note) */
    ULONG  Age;
    const PATCH *P;
    const DRUM  *D;
    ULONG  PhM, PhC, Ph2;
    ULONG  EnvM, EnvC;
    UCHAR  StM, StC;
    UCHAR  RateDM, RateDC;              /* key-scaled decay rates */
    LONG   PrevEnvM, PrevEnvC;          /* Q15 at previous block end */
    LONG   ModPrev;
    LONG   VelGainM, VelGainC;          /* Q15 */
    LONG   DetCents64;                  /* layer detune, 1/64 semitone */
    /* drum */
    ULONG  Inc, IncTarget;
    ULONG  EnvT, EnvN;
    LONG   PrevEnvT, PrevEnvN;
    ULONG  Noise;
    LONG   Lp, Lp2;
    /* 4 operators (X: a bank instrument with Alg4 != 0) */
    const PATCHX *X;
    ULONG  Ph4[4], Env4[4];
    UCHAR  St4[4], RateD4[4];
    LONG   PrevEnv4[4], VelG4[4];
    LONG   Fb4[2];                      /* last output of operators 1 and 3 (feedback) */
} VOICE;

typedef struct _CHANNEL {
    UCHAR Program, BankMsb, BankLsb, Volume, Expression, Pan, Mod, Sustain, Drum;
    UCHAR RpnMsb, RpnLsb, BendRange, BendCents;
    LONG  Bend;                         /* -8192..8191 */
    UCHAR Pressure;
} CHANNEL;

typedef struct _MEVENT { ULONG Frame; UCHAR St, D1, D2, Pad; } MEVENT;

/* wavetable mode: an instrument of the patch bank in memory */
typedef struct _WINST {
    UCHAR      *Rec;                     /* the record (GB_INST, GB_SAMPLE[], data), nonpaged */
    const GB_SAMPLE *S;
    const signed char *Data;
    ULONG       NS, Bytes, LastUse;
    BOOLEAN     Loaded, Missing;
} WINST;

enum { WS_ATTACK, WS_DECAY, WS_SUSTAIN, WS_RELEASE };
typedef struct _WVOICE {
    UCHAR   Active, Chan, Note, Vel, Released, Sustained, OneShot, Back;
    UCHAR   St;
    const GB_SAMPLE *S;
    const signed char *D;
    WINST  *I;
    ULONG   Pos, Frac;                  /* sample position, Frac in 1/65536 */
    LONG    Att, Rate, Target;          /* envelope: attenuation in 0.375 dB / 256, change per block */
    LONG    PrevAmp;                    /* Q15 amplitude at the end of the last block */
    ULONG   Age;
} WVOICE;

typedef struct _SYNTH {
    VOICE   V[NVOICES];
    CHANNEL Ch[16];
    MEVENT  Ev[NEVENTS];
    ULONG   EvHead, EvTail;
    ULONG   AgeCounter;
    ULONG   Lfo, LfoFast, LfoSlow;      /* LFO phases (2^32 per cycle) */
    LONG    Buf[SYN_BLOCK * 2];
    ULONG   BufPos;
    ULONG   BlockFrame;                 /* engine frame of the next block */
    /* parser */
    UCHAR   Status, Need, Have, Data[2];
    UCHAR   Sysex[64];
    ULONG   SysexLen;
    BOOLEAN InSysex;
    LONG    MasterVol;                  /* Q15 */
    /* instruments from FMBANK.BIN (fmbank.h); NULL = the built-in ones only */
    PATCHX *Bank;
    UCHAR   Has[FB_COUNT];
    BOOLEAN FourOp;                     /* FmFourOp: play 4-operator instruments as such */
    /* wavetable mode (SynthType 1) */
    BOOLEAN Wave;
    WVOICE  WV[NVOICES];
    WINST   WI[GB_INSTS];
    GB_DIR *WDir;
    ULONG   WNInst, WUsed, WCap, WAge, WLoads, WEvicts;
    char    WBank[128];
    /* the program of each channel as SynthPrefetch sees the bytes (PASSIVE_LEVEL) */
    UCHAR   PfStatus, PfHave, PfData[2], PfProg[16];
} SYNTH;

/* ------------------------------------------------------------------ */
static __inline__ ULONG Mul30(ULONG a, ULONG b) { return (ULONG)(((ULONGLONG)a * b) >> 30); }

static ULONG PitchInc(ULONG note, LONG off64)
{
    LONG total = (LONG)note * 64 + off64, rem;
    ULONGLONG inc;
    if (total < 0) total = 0;
    if (total > 127 * 64) total = 127 * 64;
    note = total / 64; rem = total % 64;              /* 1/64 semitone = 1/768 octave */
    inc = ((ULONGLONG)g_NoteInc[note] * g_Pow2[rem]) >> 16;
    if (inc > 0x7FFFFFFFULL) inc = 0x7FFFFFFFULL;
    return (ULONG)inc;
}

static __inline__ ULONG MultInc(ULONG inc, UCHAR mult)
{
    ULONGLONG v = ((ULONGLONG)inc * (mult ? mult : 1)) >> 1;
    return (ULONG)v;
}

static UCHAR KeyRate(UCHAR rate, UCHAR ks, UCHAR note)
{
    LONG r = rate - (LONG)ks * ((LONG)note - 60) / 6;
    if (r < 0) r = 0;
    if (r > 127) r = 127;
    return (UCHAR)r;
}

static void EnvStep(ULONG *env, UCHAR *st, const FMOP *op, UCHAR decayRate)
{
    ULONG target;
    switch (*st) {
    case ST_ATTACK:
        *env += g_AttackInc[op->A];
        if (*env >= ENV_ONE || op->A == 0) { *env = ENV_ONE; *st = ST_DECAY; }
        break;
    case ST_DECAY:
        target = (ULONG)op->S * (ENV_ONE / 127);
        if (op->S >= 127) { *env = ENV_ONE; *st = ST_SUSTAIN; break; }
        *env = target + Mul30(*env - target, g_DecayMul[decayRate]);
        if (*env - target < ENV_OFF) { *env = target; *st = ST_SUSTAIN; }
        break;
    case ST_SUSTAIN:
        break;
    case ST_RELEASE:
        *env = Mul30(*env, g_DecayMul[op->R]);
        if (*env < ENV_OFF) { *env = 0; *st = ST_OFF; }
        break;
    default:
        *env = 0;
    }
}

/* ------------------------------------------------------------------ */
/* voice management                                                    */
/* ------------------------------------------------------------------ */
static VOICE *AllocVoice(SYNTH *s, UCHAR chan, UCHAR note)
{
    ULONG i, best = 0, bestScore = 0;
    for (i = 0; i < NVOICES; i++) if (!s->V[i].Active) return &s->V[i];
    /* steal: prefer released voices, then the oldest */
    for (i = 0; i < NVOICES; i++) {
        VOICE *v = &s->V[i];
        ULONG score = (s->AgeCounter - v->Age) + (v->Released ? 0x40000000UL : 0) +
                      (v->Chan == chan && v->Note == note ? 0x80000000UL : 0);
        if (score >= bestScore) { bestScore = score; best = i; }
    }
    return &s->V[best];
}

static void ReleaseVoice(VOICE *v)
{
    ULONG k;
    v->Released = TRUE;
    v->StM = ST_RELEASE; v->StC = ST_RELEASE;
    for (k = 0; k < 4; k++) if (v->St4[k] != ST_OFF) v->St4[k] = ST_RELEASE;
}

static void WaveNoteOff(SYNTH *s, UCHAR ch, UCHAR note);
static void WaveSustainOff(SYNTH *s, UCHAR ch);
static void WaveAllOff(SYNTH *s, UCHAR ch, BOOLEAN kill);

static void NoteOff(SYNTH *s, UCHAR ch, UCHAR note)
{
    ULONG i;
    if (s->Wave) WaveNoteOff(s, ch, note);
    for (i = 0; i < NVOICES; i++) {
        VOICE *v = &s->V[i];
        if (!v->Active || v->Chan != ch || v->Note != note || v->Released || v->Drum) continue;
        if (s->Ch[ch].Sustain >= 64) { v->Sustained = TRUE; continue; }
        ReleaseVoice(v);
    }
}

static void ReleaseSustained(SYNTH *s, UCHAR ch)
{
    ULONG i;
    WaveSustainOff(s, ch);
    for (i = 0; i < NVOICES; i++) {
        VOICE *v = &s->V[i];
        if (v->Active && v->Chan == ch && v->Sustained && !v->Released) {
            v->Sustained = FALSE;
            ReleaseVoice(v);
        }
    }
}

static void AllNotesOff(SYNTH *s, UCHAR ch, BOOLEAN kill)
{
    ULONG i;
    WaveAllOff(s, ch, kill);
    for (i = 0; i < NVOICES; i++) {
        VOICE *v = &s->V[i];
        if (!v->Active || v->Chan != ch) continue;
        if (kill) v->Active = FALSE;
        else if (!v->Drum) { v->Sustained = FALSE; ReleaseVoice(v); }
    }
}

static void StartMelodic(SYNTH *s, VOICE *v, UCHAR ch, UCHAR note, UCHAR vel, const PATCH *p, LONG det)
{
    LONG vs;
    memset(v, 0, sizeof(*v));
    v->Active = TRUE; v->Chan = ch; v->Note = note; v->Vel = vel; v->P = p;
    v->Age = ++s->AgeCounter;
    v->DetCents64 = det;
    v->StM = ST_ATTACK; v->StC = ST_ATTACK;
    v->RateDM = KeyRate(p->Mod.D, p->Mod.KeyScale, note);
    v->RateDC = KeyRate(p->Car.D, p->Car.KeyScale, note);
    if (p->Mod.A == 0) { v->EnvM = ENV_ONE; v->StM = ST_DECAY; }
    if (p->Car.A == 0) { v->EnvC = ENV_ONE; v->StC = ST_DECAY; }
    v->PrevEnvM = v->EnvM >> 15; v->PrevEnvC = 0;
    vs = p->Mod.VelSens;
    v->VelGainM = 32767 - (vs * (32767 - g_VelCurve[vel])) / 127;
    vs = p->Car.VelSens;
    v->VelGainC = 32767 - (vs * (32767 - g_VelCurve[vel])) / 127;
    v->Noise = 0x12345678UL ^ (note * 2654435761UL);
}

/* the 4 operators of a bank instrument: 1, 2 = P.Mod / P.Car, 3, 4 = Op3 / Op4 */
static __inline__ LONG LfoSin(ULONG ph);
static __inline__ const FMOP *Op4(const PATCHX *x, ULONG k)
{
    return k == 0 ? &x->P.Mod : k == 1 ? &x->P.Car : k == 2 ? &x->Op3 : &x->Op4;
}

/* which operators are heard (the others modulate the next one) */
static ULONG Carriers4(const PATCHX *x)
{
    switch (x->Alg4) {
    case FMA4_FMFM: return 0x8;                                  /* 1 2 3 [4] */
    case FMA4_AMFM: return 0x9;                                  /* [1] 2 3 [4] */
    case FMA4_FMAM: return 0xA;                                  /* 1 [2] 3 [4] */
    case FMA4_AMAM: return 0xD;                                  /* [1] 2 [3] [4] */
    default:        return (x->P.Alg ? 0x3 : 0x2) | (x->Conn2 ? 0xC : 0x8);   /* double voice */
    }
}

static void StartFour(SYNTH *s, VOICE *v, UCHAR ch, UCHAR note, UCHAR vel, const PATCHX *x)
{
    ULONG k;
    memset(v, 0, sizeof(*v));
    v->Active = TRUE; v->Chan = ch; v->Note = note; v->Vel = vel; v->P = &x->P; v->X = x;
    v->Age = ++s->AgeCounter;
    for (k = 0; k < 4; k++) {
        const FMOP *op = Op4(x, k);
        LONG vs = op->VelSens;
        v->St4[k] = ST_ATTACK;
        v->RateD4[k] = KeyRate(op->D, op->KeyScale, note);
        if (op->A == 0) { v->Env4[k] = ENV_ONE; v->St4[k] = ST_DECAY; }
        v->PrevEnv4[k] = (Carriers4(x) >> k & 1) ? 0 : (LONG)(v->Env4[k] >> 15);
        v->VelG4[k] = 32767 - (vs * (32767 - g_VelCurve[vel])) / 127;
    }
    v->Noise = 0x12345678UL ^ (note * 2654435761UL);
}

/* 4 operators: OPL3's four algorithms and the double voice */
static void RenderFour(SYNTH *s, VOICE *v, LONG *buf)
{
    const PATCHX *x = v->X;
    const PATCH *p = &x->P;
    CHANNEL *c = &s->Ch[v->Chan];
    const short *w[4];
    LONG env0[4], denv[4], depth[4], lvl[4], off, gain, gl, gr, fb1, fb3, trem = 32767;
    ULONG inc[4], i, k, lfo, car = Carriers4(x), alive = 0;
    LONG note = (LONG)(x->FixedNote ? x->FixedNote : v->Note) + p->Transpose;

    lfo = (p->Flags & PF_FASTLFO) ? s->LfoFast : (p->Flags & PF_SLOWLFO) ? s->LfoSlow : s->Lfo;
    off = (c->Bend * ((LONG)c->BendRange * 64 + (LONG)c->BendCents * 64 / 100)) / 8192;
    off += (LfoSin(lfo) * (((LONG)p->Vibrato + c->Mod * 50 / 127) * 64 / 100)) >> 15;
    if (p->Tremolo) trem = 32767 - ((LONG)p->Tremolo * (32767 - LfoSin(lfo)) >> 8);
    if (note < 0) note = 0; else if (note > 127) note = 127;
    for (k = 0; k < 4; k++) {
        const FMOP *op = Op4(x, k);
        LONG det = op->Detune * 64 / 100;
        LONG e1;
        if (x->Alg4 == FMA4_DOUBLE && k >= 2) det += x->Detune2 * 64 / 100;
        w[k] = g_Wave[op->Wave & 7];
        inc[k] = MultInc(PitchInc((ULONG)note, off + det), op->Mult);
        env0[k] = v->PrevEnv4[k];
        EnvStep(&v->Env4[k], &v->St4[k], op, v->RateD4[k]);
        e1 = v->Env4[k] >> 15;
        v->PrevEnv4[k] = e1;
        denv[k] = (e1 - env0[k]) / SYN_BLOCK;
        depth[k] = (LONG)(((LONG)op->Level * 1314 * v->VelG4[k]) >> 15);      /* as a modulator */
        lvl[k] = (LONG)(((LONG)op->Level * 258 * v->VelG4[k]) >> 15);         /* as a carrier */
        if ((car >> k & 1) && v->St4[k] != ST_OFF && !(v->St4[k] == ST_SUSTAIN && v->Env4[k] == 0)) alive++;
    }
    gain = (LONG)(((ULONG)g_VolCurve[c->Volume] * g_VolCurve[c->Expression]) >> 15);
    gain = (gain * trem) >> 15;
    gain = (gain * s->MasterVol) >> 15;
    /* the carriers add up: keep the sum of 2 or 3 of them near one carrier's level */
    {
        ULONG n = (car & 1) + (car >> 1 & 1) + (car >> 2 & 1) + (car >> 3 & 1);
        if (n == 2) gain = gain * 23170 >> 15;
        else if (n >= 3) gain = gain * 18919 >> 15;
    }
    gl = (gain * g_PanTab[c->Pan][0]) >> 15;
    gr = (gain * g_PanTab[c->Pan][1]) >> 15;
    fb1 = (LONG)p->Feedback * 9000;
    fb3 = (LONG)x->Feedback2 * 9000;

    for (i = 0; i < SYN_BLOCK; i++) {
        LONG o1, o2, o3, o4, out;
        for (k = 0; k < 4; k++) env0[k] += denv[k];
        o1 = (w[0][(v->Ph4[0] + (ULONG)(v->Fb4[0] * fb1)) >> 22] * env0[0]) >> 15;
        v->Fb4[0] = o1;
        switch (x->Alg4) {
        case FMA4_FMFM:
            o2 = (w[1][(v->Ph4[1] + (ULONG)o1 * (ULONG)depth[0]) >> 22] * env0[1]) >> 15;
            o3 = (w[2][(v->Ph4[2] + (ULONG)o2 * (ULONG)depth[1]) >> 22] * env0[2]) >> 15;
            o4 = (w[3][(v->Ph4[3] + (ULONG)o3 * (ULONG)depth[2]) >> 22] * env0[3]) >> 15;
            out = (o4 * lvl[3]) >> 15;
            break;
        case FMA4_AMFM:
            o2 = (w[1][v->Ph4[1] >> 22] * env0[1]) >> 15;
            o3 = (w[2][(v->Ph4[2] + (ULONG)o2 * (ULONG)depth[1]) >> 22] * env0[2]) >> 15;
            o4 = (w[3][(v->Ph4[3] + (ULONG)o3 * (ULONG)depth[2]) >> 22] * env0[3]) >> 15;
            out = ((o1 * lvl[0]) >> 15) + ((o4 * lvl[3]) >> 15);
            break;
        case FMA4_FMAM:
            o2 = (w[1][(v->Ph4[1] + (ULONG)o1 * (ULONG)depth[0]) >> 22] * env0[1]) >> 15;
            o3 = (w[2][v->Ph4[2] >> 22] * env0[2]) >> 15;
            o4 = (w[3][(v->Ph4[3] + (ULONG)o3 * (ULONG)depth[2]) >> 22] * env0[3]) >> 15;
            out = ((o2 * lvl[1]) >> 15) + ((o4 * lvl[3]) >> 15);
            break;
        case FMA4_AMAM:
            o2 = (w[1][v->Ph4[1] >> 22] * env0[1]) >> 15;
            o3 = (w[2][(v->Ph4[2] + (ULONG)o2 * (ULONG)depth[1]) >> 22] * env0[2]) >> 15;
            o4 = (w[3][v->Ph4[3] >> 22] * env0[3]) >> 15;
            out = ((o1 * lvl[0]) >> 15) + ((o3 * lvl[2]) >> 15) + ((o4 * lvl[3]) >> 15);
            break;
        default:                          /* double voice: two 2-operator pairs */
            if (p->Alg) o2 = ((w[1][v->Ph4[1] >> 22] * env0[1]) >> 15) + ((o1 * lvl[0]) >> 15);
            else o2 = (w[1][(v->Ph4[1] + (ULONG)o1 * (ULONG)depth[0]) >> 22] * env0[1]) >> 15;
            o3 = (w[2][(v->Ph4[2] + (ULONG)(v->Fb4[1] * fb3)) >> 22] * env0[2]) >> 15;
            v->Fb4[1] = o3;
            if (x->Conn2) o4 = ((w[3][v->Ph4[3] >> 22] * env0[3]) >> 15) + ((o3 * lvl[2]) >> 15);
            else o4 = (w[3][(v->Ph4[3] + (ULONG)o3 * (ULONG)depth[2]) >> 22] * env0[3]) >> 15;
            out = ((o2 * lvl[1]) >> 15) + ((o4 * lvl[3]) >> 15);
            break;
        }
        if (out > 32767) out = 32767; else if (out < -32767) out = -32767;
        buf[i * 2]     += (out * gl) >> 16;
        buf[i * 2 + 1] += (out * gr) >> 16;
        for (k = 0; k < 4; k++) v->Ph4[k] += inc[k];
    }
    if (!alive) v->Active = FALSE;
}

static void StartDrum(SYNTH *s, VOICE *v, UCHAR ch, UCHAR note, UCHAR vel)
{
    const DRUM *d;
    ULONG i;
    if (note < DRUM_FIRST || note >= DRUM_FIRST + ARRAYSIZE(g_Drum)) return;
    d = &g_Drum[note - DRUM_FIRST];
    /* hi-hat choke */
    if (note == 42 || note == 44)
        for (i = 0; i < NVOICES; i++)
            if (s->V[i].Active && s->V[i].Drum && s->V[i].Note == 46) s->V[i].Active = FALSE;
    memset(v, 0, sizeof(*v));
    v->Active = TRUE; v->Drum = TRUE; v->Chan = ch; v->Note = note; v->Vel = vel; v->D = d;
    v->Age = ++s->AgeCounter;
    v->IncTarget = (ULONG)(((ULONGLONG)d->ToneHz << 32) / ENG_RATE);
    v->Inc = v->IncTarget;
    if (d->Sweep) {
        ULONG k = d->Sweep * 48;                           /* 1/16 octave -> 1/768 octave */
        ULONGLONG x = (ULONGLONG)v->IncTarget << (k / 768);
        x = (x * g_Pow2[k % 768]) >> 16;
        v->Inc = x > 0x7FFFFFFFULL ? 0x7FFFFFFFUL : (ULONG)x;
    }
    v->EnvT = d->ToneLvl ? ENV_ONE : 0;
    v->EnvN = d->NoiseLvl ? ENV_ONE : 0;
    v->PrevEnvT = v->EnvT >> 15; v->PrevEnvN = v->EnvN >> 15;
    v->VelGainC = g_VelCurve[vel];
    v->Noise = 0x9E3779B9UL ^ (note * 40503UL) ^ s->AgeCounter;
}

static void NoteOn(SYNTH *s, UCHAR ch, UCHAR note, UCHAR vel)
{
    CHANNEL *c = &s->Ch[ch];
    const PATCH *p;
    const PATCHX *x = NULL;
    VOICE *v;
    LONG n;
    if (!vel) { NoteOff(s, ch, note); return; }
    if (c->Drum) {
        /* a drum note the bank has: an FM instrument at its fixed note */
        if (s->Bank && s->Has[128 + (note & 127)]) {
            x = &s->Bank[128 + (note & 127)];
            v = AllocVoice(s, ch, note);
            if (x->Alg4 && s->FourOp) StartFour(s, v, ch, note, vel, x);
            else {
                StartMelodic(s, v, ch, note, vel, &x->P, 0);
                v->Pitch = x->FixedNote;
            }
            v->Drum = FALSE;              /* an FM voice: rendered as one, released by note off */
            return;
        }
        v = AllocVoice(s, ch, note); StartDrum(s, v, ch, note, vel); return;
    }
    if (s->Bank && s->Has[c->Program & 127]) { x = &s->Bank[c->Program & 127]; p = &x->P; }
    else p = &g_GmPatch[c->Program & 127];
    n = (LONG)note + p->Transpose;
    if (n < 0 || n > 127) return;
    /* retrigger of the same note on this channel releases the old voice */
    NoteOff(s, ch, note);
    if (x && x->Alg4 && s->FourOp) {
        v = AllocVoice(s, ch, note);
        StartFour(s, v, ch, note, vel, x);
        return;
    }
    v = AllocVoice(s, ch, note);
    StartMelodic(s, v, ch, note, vel, p, p->Layer ? -(LONG)p->Layer * 64 / 200 : 0);
    if (p->Layer) {
        v = AllocVoice(s, ch, note);
        StartMelodic(s, v, ch, note, vel, p, (LONG)p->Layer * 64 / 200);
        v->Layer = TRUE;
    }
}

static void ResetChannel(CHANNEL *c, ULONG idx)
{
    memset(c, 0, sizeof(*c));
    c->Volume = 100; c->Expression = 127; c->Pan = 64; c->BendRange = 2;
    c->RpnMsb = c->RpnLsb = 127;
    c->Drum = (idx == 9);
}

static void ResetControllers(CHANNEL *c)
{
    c->Expression = 127; c->Mod = 0; c->Sustain = 0; c->Bend = 0; c->Pressure = 0;
    c->RpnMsb = c->RpnLsb = 127;
}

static void FullReset(SYNTH *s)
{
    ULONG i;
    for (i = 0; i < NVOICES; i++) { s->V[i].Active = FALSE; s->WV[i].Active = FALSE; }
    for (i = 0; i < 16; i++) ResetChannel(&s->Ch[i], i);
    s->MasterVol = 32767;
}

static void Controller(SYNTH *s, UCHAR ch, UCHAR cc, UCHAR val)
{
    CHANNEL *c = &s->Ch[ch];
    switch (cc) {
    case 0:  c->BankMsb = val; break;
    case 32: c->BankLsb = val; break;
    case 1:  c->Mod = val; break;
    case 7:  c->Volume = val; break;
    case 10: c->Pan = val; break;
    case 11: c->Expression = val; break;
    case 64: c->Sustain = val; if (val < 64) ReleaseSustained(s, ch); break;
    case 100: c->RpnLsb = val; break;
    case 101: c->RpnMsb = val; break;
    case 98: case 99: c->RpnMsb = c->RpnLsb = 127; break;      /* NRPN: deselect RPN */
    case 6:
        if (c->RpnMsb == 0 && c->RpnLsb == 0) c->BendRange = val > 24 ? 24 : val;
        break;
    case 38:
        if (c->RpnMsb == 0 && c->RpnLsb == 0) c->BendCents = val;
        break;
    case 120: AllNotesOff(s, ch, TRUE); break;
    case 121: ResetControllers(c); break;
    case 123: case 124: case 125: case 126: case 127: AllNotesOff(s, ch, FALSE); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* wavetable voices (SynthType 1; lock held)                           */
/* ------------------------------------------------------------------ */
#define WATT_MAX   (255L << 8)                     /* silent */
static USHORT g_AttAmp[257];                        /* 0.375 dB steps -> Q15 amplitude */

static void AttAmpInit(void)
{
    ULONG i, a = 32767UL << 16;
    for (i = 0; i <= 256; i++) {
        g_AttAmp[i] = (USHORT)(a >> 16);
        a = (ULONG)(((ULONGLONG)a * 62767UL) >> 16);   /* 10^(-0.375 / 20) */
    }
    g_AttAmp[256] = 0;
}

static LONG AttToAmp(LONG att)
{
    LONG i, f;
    if (att <= 0) return 32767;
    if (att >= WATT_MAX) return 0;
    i = att >> 8; f = att & 255;
    return g_AttAmp[i] - (((LONG)(g_AttAmp[i] - g_AttAmp[i + 1]) * f) >> 8);
}

/* GUS envelope times: ms = 2^(x / 16) */
static ULONG WEnvMs(UCHAR x)
{
    ULONG ms = 1UL << (x >> 4);
    return ms + ((ms * (x & 15)) >> 4);
}

/* change per 32-frame block to go dist (Q8 attenuation units) in ms */
static LONG WRate(LONG dist, ULONG ms)
{
    ULONG blocks = ms * (ENG_RATE / 1000) / SYN_BLOCK;
    if (!blocks) blocks = 1;
    return (LONG)(dist / (LONG)blocks) + (dist > 0 ? 1 : dist < 0 ? -1 : 0);
}

static void WaveRelease(WVOICE *v)
{
    if (v->OneShot || v->St == WS_RELEASE) return;
    v->Released = TRUE;
    v->St = WS_RELEASE;
    v->Target = WATT_MAX;
    v->Rate = WRate(WATT_MAX - v->Att, WEnvMs(v->S->Release));
}

static void WaveNoteOff(SYNTH *s, UCHAR ch, UCHAR note)
{
    ULONG i;
    for (i = 0; i < NVOICES; i++) {
        WVOICE *v = &s->WV[i];
        if (!v->Active || v->Chan != ch || v->Note != note || v->Released) continue;
        if (s->Ch[ch].Sustain >= 64) { v->Sustained = TRUE; continue; }
        WaveRelease(v);
    }
}

static void WaveSustainOff(SYNTH *s, UCHAR ch)
{
    ULONG i;
    for (i = 0; i < NVOICES; i++) {
        WVOICE *v = &s->WV[i];
        if (v->Active && v->Chan == ch && v->Sustained) { v->Sustained = FALSE; WaveRelease(v); }
    }
}

static void WaveAllOff(SYNTH *s, UCHAR ch, BOOLEAN kill)
{
    ULONG i;
    for (i = 0; i < NVOICES; i++) {
        WVOICE *v = &s->WV[i];
        if (!v->Active || v->Chan != ch) continue;
        if (kill) v->Active = FALSE;
        else { v->Sustained = FALSE; WaveRelease(v); }
    }
}

static void WaveNoteOn(SYNTH *s, UCHAR ch, UCHAR note, UCHAR vel)
{
    CHANNEL *c = &s->Ch[ch];
    WINST *in = &s->WI[c->Drum ? 128 + (note & 127) : (c->Program & 127)];
    const GB_SAMPLE *smp = NULL;
    WVOICE *v = NULL;
    ULONG i, k, best = 0, bestScore = 0;
    if (!vel) { NoteOff(s, ch, note); return; }
    if (!in->Loaded) {
        if (c->Drum) return;
        in = &s->WI[0];                                 /* a program the bank has not: piano */
        if (!in->Loaded) return;
    }
    in->LastUse = ++s->WAge;
    for (k = 0; k < in->NS; k++)
        if (note >= in->S[k].LowNote && note <= in->S[k].HighNote) { smp = &in->S[k]; break; }
    if (!smp) smp = &in->S[0];
    WaveNoteOff(s, ch, note);                           /* the same note again: the old one goes */
    for (i = 0; i < NVOICES && !v; i++) if (!s->WV[i].Active) v = &s->WV[i];
    if (!v) {
        /* steal: released voices first, then the oldest */
        for (i = 0; i < NVOICES; i++) {
            ULONG score = (s->AgeCounter - s->WV[i].Age) + (s->WV[i].Released ? 0x40000000UL : 0);
            if (score >= bestScore) { bestScore = score; best = i; }
        }
        v = &s->WV[best];
    }
    memset(v, 0, sizeof(*v));
    v->Active = TRUE; v->Chan = ch; v->Note = note; v->Vel = vel;
    v->S = smp; v->I = in;
    v->D = in->Data + smp->DataOffset;
    v->Age = ++s->AgeCounter;
    v->OneShot = (smp->Mode & GBS_ONESHOT) != 0;
    v->St = WS_ATTACK;
    v->Att = WATT_MAX;
    v->Target = 0;
    v->Rate = WRate(-WATT_MAX, WEnvMs(smp->Attack));
    v->PrevAmp = 0;
}

/* playback step in 1/65536 sample per output frame */
static ULONG WaveStep(SYNTH *s, WVOICE *v)
{
    const GB_SAMPLE *smp = v->S;
    CHANNEL *c = &s->Ch[v->Chan];
    LONG cents, n64, oct;
    ULONGLONG st;
    if (smp->Mode & GBS_FIXED) cents = smp->Fine;
    else {
        cents = ((LONG)v->Note - smp->RootNote) * 100 + smp->Fine;
        cents += c->Bend * ((LONG)c->BendRange * 100 + c->BendCents) / 8192;
    }
    n64 = cents * 64 / 100;
    oct = n64 >= 0 ? n64 / 768 : -((-n64 + 767) / 768);
    n64 -= oct * 768;
    st = ((ULONGLONG)smp->Rate * g_Pow2[n64]) / ENG_RATE;            /* Q16 */
    if (oct >= 0) st <<= oct; else st >>= -oct;
    if (st > (64ULL << 16)) st = 64ULL << 16;
    return (ULONG)st;
}

static void WaveRender(SYNTH *s, WVOICE *v, LONG *buf)
{
    const GB_SAMPLE *smp = v->S;
    CHANNEL *c = &s->Ch[v->Chan];
    ULONG step = WaveStep(s, v), i, len = smp->Length;
    ULONG ls = smp->LoopStart, le = smp->LoopEnd;
    BOOLEAN loop = (smp->Mode & GBS_LOOP) && le > ls, bidi = loop && (smp->Mode & GBS_BIDI);
    LONG amp0 = v->PrevAmp, amp1, dAmp, gain, gl, gr;
    UCHAR pan;
    /* the envelope for this block */
    v->Att += v->Rate;
    if ((v->Rate < 0 && v->Att <= v->Target) || (v->Rate > 0 && v->Att >= v->Target) || !v->Rate) {
        v->Att = v->Target;
        switch (v->St) {
        case WS_ATTACK:
            if (smp->Sustain) {
                v->St = WS_DECAY;
                v->Target = (LONG)smp->Sustain << 8;
                v->Rate = WRate(v->Target, WEnvMs(smp->Decay));
            } else { v->St = WS_SUSTAIN; v->Rate = 0; }
            break;
        case WS_DECAY:
            v->St = WS_SUSTAIN; v->Rate = 0;
            break;
        case WS_RELEASE:
            v->Active = FALSE;
            break;
        }
    }
    amp1 = AttToAmp(v->Att + ((LONG)smp->Volume << 8));
    v->PrevAmp = amp1;
    dAmp = (amp1 - amp0) / SYN_BLOCK;
    gain = (LONG)(((ULONG)g_VolCurve[c->Volume] * g_VolCurve[c->Expression]) >> 15);
    gain = (gain * g_VelCurve[v->Vel]) >> 15;
    gain = (gain * s->MasterVol) >> 15;
    pan = smp->Pan == -128 ? c->Pan : (UCHAR)(smp->Pan + 64);
    gl = (gain * g_PanTab[pan & 127][0]) >> 15;
    gr = (gain * g_PanTab[pan & 127][1]) >> 15;
    for (i = 0; i < SYN_BLOCK; i++) {
        LONG a = v->D[v->Pos], b = v->D[v->Pos + 1 <= len ? v->Pos + 1 : v->Pos], o;
        amp0 += dAmp;
        o = (a << 8) + (((b - a) * (LONG)(v->Frac >> 8)));
        o = (o * amp0) >> 15;
        buf[i * 2]     += (o * gl) >> 16;
        buf[i * 2 + 1] += (o * gr) >> 16;
        if (!v->Back) {
            v->Frac += step;
            v->Pos += v->Frac >> 16;
        } else {
            ULONG back;
            v->Frac += step;
            back = v->Frac >> 16;
            v->Pos = back <= v->Pos ? v->Pos - back : 0;
        }
        v->Frac &= 0xFFFF;
        if (loop) {
            if (!v->Back && v->Pos >= le) {
                if (bidi) { v->Back = TRUE; v->Pos = le - 1 - (v->Pos - le) % (le - ls); }
                else v->Pos = ls + (v->Pos - le) % (le - ls);
            } else if (v->Back && v->Pos <= ls) { v->Back = FALSE; v->Pos = ls; }
        } else if (v->Pos >= len) { v->Active = FALSE; break; }
    }
    if (v->St == WS_RELEASE && v->Att >= WATT_MAX) v->Active = FALSE;
}
static void Dispatch(SYNTH *s, UCHAR st, UCHAR d1, UCHAR d2)
{
    UCHAR ch = st & 15;
    switch (st & 0xF0) {
    case 0x80: NoteOff(s, ch, d1); break;
    case 0x90: if (s->Wave) WaveNoteOn(s, ch, d1, d2); else NoteOn(s, ch, d1, d2); break;
    case 0xB0: Controller(s, ch, d1, d2); break;
    case 0xC0: s->Ch[ch].Program = d1; break;
    case 0xD0: s->Ch[ch].Pressure = d1; break;
    case 0xE0: s->Ch[ch].Bend = (LONG)((d2 << 7) | d1) - 8192; break;
    case 0xF0:
        if (st == 0xFF) FullReset(s);
        break;
    }
}

static void Sysex(SYNTH *s, const UCHAR *m, ULONG n)
{
    /* m excludes F0/F7 */
    if (n >= 4 && m[0] == 0x7E && m[2] == 0x09 && (m[3] == 0x01 || m[3] == 0x03)) {
        FullReset(s); LOGV("synth: GM system on"); return;
    }
    if (n >= 9 && m[0] == 0x41 && m[2] == 0x42 && m[3] == 0x12 && m[4] == 0x40 && m[5] == 0x00 && m[6] == 0x7F) {
        FullReset(s); LOGV("synth: GS reset"); return;
    }
    if (n >= 7 && m[0] == 0x43 && (m[1] & 0xF0) == 0x10 && m[2] == 0x4C && m[3] == 0 && m[4] == 0 && m[5] == 0x7E) {
        FullReset(s); LOGV("synth: XG system on"); return;
    }
    if (n >= 6 && m[0] == 0x7F && m[2] == 0x04 && m[3] == 0x01) {
        s->MasterVol = (LONG)(((m[5] << 7) | m[4]) * 32767UL / 16383);
        return;
    }
    if (n >= 8 && m[0] == 0x41 && m[2] == 0x42 && m[3] == 0x12 && m[4] == 0x40 &&
        (m[5] & 0xF0) == 0x10 && m[6] == 0x15) {
        static const UCHAR part2ch[16] = { 9, 0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15 };
        s->Ch[part2ch[m[5] & 15]].Drum = m[7] ? 1 : 0;
    }
}

/* ------------------------------------------------------------------ */
/* rendering                                                           */
/* ------------------------------------------------------------------ */
static __inline__ LONG LfoSin(ULONG ph) { return g_Wave[0][ph >> 22]; }

static void RenderMelodic(SYNTH *s, VOICE *v, LONG *buf)
{
    const PATCH *p = v->P;
    CHANNEL *c = &s->Ch[v->Chan];
    const short *wm = g_Wave[p->Mod.Wave & 7], *wc = g_Wave[p->Car.Wave & 7];
    LONG off, envM0, envM1, envC0, envC1, dM, dC, gain, gl, gr, modDepth, fbDepth, addLvl, noiseLvl;
    ULONG incM, incC, i, lfo;
    LONG trem = 32767;

    /* pitch (1/64 semitone units) */
    lfo = (p->Flags & PF_FASTLFO) ? s->LfoFast : (p->Flags & PF_SLOWLFO) ? s->LfoSlow : s->Lfo;
    off = (c->Bend * ((LONG)c->BendRange * 64 + (LONG)c->BendCents * 64 / 100)) / 8192;
    off += v->DetCents64;
    off += (LfoSin(lfo) * (((LONG)p->Vibrato + c->Mod * 50 / 127) * 64 / 100)) >> 15;
    if (p->Tremolo) trem = 32767 - ((LONG)p->Tremolo * (32767 - LfoSin(lfo)) >> 8);
    {
        LONG key = (LONG)(v->Pitch ? v->Pitch : v->Note) + p->Transpose;
        if (key < 0) key = 0; else if (key > 127) key = 127;
        incC = MultInc(PitchInc((ULONG)key, off + p->Car.Detune * 64 / 100), p->Car.Mult);
        incM = MultInc(PitchInc((ULONG)key, off + p->Mod.Detune * 64 / 100), p->Mod.Mult);
    }

    /* envelopes for this block */
    envM0 = v->PrevEnvM; envC0 = v->PrevEnvC;
    EnvStep(&v->EnvM, &v->StM, &p->Mod, v->RateDM);
    EnvStep(&v->EnvC, &v->StC, &p->Car, v->RateDC);
    envM1 = v->EnvM >> 15; envC1 = v->EnvC >> 15;
    v->PrevEnvM = envM1; v->PrevEnvC = envC1;
    dM = (envM1 - envM0) / SYN_BLOCK; dC = (envC1 - envC0) / SYN_BLOCK;

    /* gains */
    gain = (LONG)(((ULONG)g_VolCurve[c->Volume] * g_VolCurve[c->Expression]) >> 15);
    gain = (gain * v->VelGainC) >> 15;
    gain = (gain * ((LONG)p->Car.Level * 258)) >> 15;          /* level 127 ~ 1.0 */
    gain = (gain * trem) >> 15;
    gain = (gain * s->MasterVol) >> 15;
    gl = (gain * g_PanTab[c->Pan][0]) >> 15;
    gr = (gain * g_PanTab[c->Pan][1]) >> 15;
    modDepth = (LONG)(((LONG)p->Mod.Level * 1314 * v->VelGainM) >> 15);
    fbDepth = (LONG)p->Feedback * 9000;
    addLvl = (LONG)p->Mod.Level * 258;
    noiseLvl = (LONG)p->Noise * 200;

    for (i = 0; i < SYN_BLOCK; i++) {
        LONG m, o;
        ULONG ph;
        envM0 += dM; envC0 += dC;
        ph = v->PhM + (ULONG)(v->ModPrev * fbDepth);
        m = (wm[ph >> 22] * envM0) >> 15;
        v->ModPrev = m;
        if (p->Alg == 0) o = wc[(v->PhC + (ULONG)m * (ULONG)modDepth) >> 22];
        else o = wc[v->PhC >> 22] + ((m * addLvl) >> 15);
        if (noiseLvl) {
            LONG nz;
            v->Noise = v->Noise * 1664525UL + 1013904223UL;
            nz = (LONG)(v->Noise >> 16) - 32768;
            v->Lp += (nz - v->Lp) >> 2;
            o = ((o * (32767 - noiseLvl / 2)) >> 15) + ((v->Lp * noiseLvl) >> 15);
        }
        if (o > 32767) o = 32767; else if (o < -32767) o = -32767;
        o = (o * envC0) >> 15;
        buf[i * 2]     += (o * gl) >> 16;
        buf[i * 2 + 1] += (o * gr) >> 16;
        v->PhM += incM;
        v->PhC += incC;
    }
    if (v->StC == ST_OFF || (v->StC == ST_SUSTAIN && v->EnvC == 0)) v->Active = FALSE;
}

static void RenderDrum(SYNTH *s, VOICE *v, LONG *buf)
{
    const DRUM *d = v->D;
    CHANNEL *c = &s->Ch[v->Chan];
    LONG t0 = v->PrevEnvT, n0 = v->PrevEnvN, t1, n1, dt, dn, gain, gl, gr, tl, nl;
    ULONG i, inc2;
    v->EnvT = Mul30(v->EnvT, g_DecayMul[d->ToneDecay]);
    v->EnvN = Mul30(v->EnvN, g_DecayMul[d->NoiseDecay]);
    t1 = v->EnvT >> 15; n1 = v->EnvN >> 15;
    v->PrevEnvT = t1; v->PrevEnvN = n1;
    dt = (t1 - t0) / SYN_BLOCK; dn = (n1 - n0) / SYN_BLOCK;
    if (d->Sweep) v->Inc = v->IncTarget + Mul30(v->Inc - v->IncTarget, g_DecayMul[d->SweepRate]);
    inc2 = (ULONG)(((ULONGLONG)v->Inc * 47089) >> 15);          /* x1.437: metallic partner */
    gain = (LONG)(((ULONG)g_VolCurve[c->Volume] * g_VolCurve[c->Expression]) >> 15);
    gain = (gain * v->VelGainC) >> 15;
    gain = (gain * s->MasterVol) >> 15;
    gl = (gain * g_PanTab[d->Pan][0]) >> 15;
    gr = (gain * g_PanTab[d->Pan][1]) >> 15;
    tl = (LONG)d->ToneLvl * 258;
    nl = (LONG)d->NoiseLvl * 258;
    for (i = 0; i < SYN_BLOCK; i++) {
        LONG tone, nz, o;
        t0 += dt; n0 += dn;
        if (d->Metal) tone = (g_Wave[4][v->PhC >> 22] * g_Wave[4][v->Ph2 >> 22]) >> 15;
        else tone = g_Wave[0][v->PhC >> 22];
        v->PhC += v->Inc; v->Ph2 += inc2;
        v->Noise = v->Noise * 1664525UL + 1013904223UL;
        nz = (LONG)(v->Noise >> 16) - 32768;
        switch (d->Color) {
        case 0: v->Lp += (nz - v->Lp) >> 3; nz = v->Lp; break;
        case 1: v->Lp += (nz - v->Lp) >> 1; v->Lp2 += (v->Lp - v->Lp2) >> 4; nz = v->Lp - v->Lp2; break;
        default: v->Lp += (nz - v->Lp) >> 1; nz = nz - v->Lp; break;
        }
        o = (((tone * t0) >> 15) * tl >> 15) + (((nz * n0) >> 15) * nl >> 15);
        buf[i * 2]     += (o * gl) >> 16;
        buf[i * 2 + 1] += (o * gr) >> 16;
    }
    if (v->EnvT < ENV_OFF && v->EnvN < ENV_OFF) v->Active = FALSE;
}

static void RenderBlock(CARD *c, SYNTH *s)
{
    ULONG i;
    /* apply due events */
    while (s->EvTail != s->EvHead) {
        MEVENT *e = &s->Ev[s->EvTail % NEVENTS];
        if ((LONG)(e->Frame - s->BlockFrame) > 0) break;
        Dispatch(s, e->St, e->D1, e->D2);
        s->EvTail++;
    }
    memset(s->Buf, 0, sizeof(s->Buf));
    for (i = 0; i < NVOICES; i++) {
        VOICE *v = &s->V[i];
        if (!v->Active) continue;
        if (v->Drum) RenderDrum(s, v, s->Buf);
        else if (v->X && v->X->Alg4) RenderFour(s, v, s->Buf);
        else RenderMelodic(s, v, s->Buf);
    }
    if (s->Wave)
        for (i = 0; i < NVOICES; i++) if (s->WV[i].Active) WaveRender(s, &s->WV[i], s->Buf);
    s->Lfo += 15748214UL;          /* 5.5 Hz at 48 kHz / 32-frame blocks */
    s->LfoFast += 37222383UL;      /* 13 Hz */
    s->LfoSlow += 1145325UL;       /* 0.4 Hz */
    s->BlockFrame += SYN_BLOCK;
    s->BufPos = 0;
    (void)c;
}

void SynthRender(CARD *c, LONG *mix, ULONG frames)
{
    SYNTH *s = c->Synth;
    LONG gl = CtrlGain(c, LINE_SYNTH, 0), gr = CtrlGain(c, LINE_SYNTH, 1);
    ULONG i;
    if (!s || !SynthActive(c)) {
        if (s) s->BlockFrame = (ULONG)c->WrittenFrames + frames;
        return;
    }
    for (i = 0; i < frames; i++) {
        if (s->BufPos >= SYN_BLOCK) RenderBlock(c, s);
        mix[i * 2]     += (s->Buf[s->BufPos * 2] * gl) >> 15;
        mix[i * 2 + 1] += (s->Buf[s->BufPos * 2 + 1] * gr) >> 15;
        s->BufPos++;
    }
}

BOOLEAN SynthActive(CARD *c)
{
    SYNTH *s = c->Synth;
    ULONG i;
    if (!s) return FALSE;
    if (s->EvHead != s->EvTail) return TRUE;
    if (s->BufPos < SYN_BLOCK) {
        for (i = s->BufPos; i < SYN_BLOCK; i++)
            if (s->Buf[i * 2] || s->Buf[i * 2 + 1]) return TRUE;
    }
    for (i = 0; i < NVOICES; i++) if (s->V[i].Active || s->WV[i].Active) return TRUE;
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* MIDI byte stream parser (lock held)                                 */
/* ------------------------------------------------------------------ */
static void Queue(CARD *c, SYNTH *s, UCHAR st, UCHAR d1, UCHAR d2)
{
    MEVENT *e;
    ULONG when = (ULONG)(c->PlayedFrames + c->LatencyFrames);
    if ((LONG)(when - (ULONG)c->WrittenFrames) < 0) when = (ULONG)c->WrittenFrames;
    if (s->EvHead - s->EvTail >= NEVENTS) {          /* full: apply the oldest now */
        MEVENT *o = &s->Ev[s->EvTail % NEVENTS];
        Dispatch(s, o->St, o->D1, o->D2);
        s->EvTail++;
    }
    e = &s->Ev[s->EvHead % NEVENTS];
    e->Frame = when; e->St = st; e->D1 = d1; e->D2 = d2;
    s->EvHead++;
}

static UCHAR DataLen(UCHAR st)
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

void SynthMidiBytes(CARD *c, const UCHAR *p, ULONG n)
{
    SYNTH *s = c->Synth;
    ULONG i;
    if (!s) return;
    if (!c->Playing) EngineKick(c);
    else EngineProcess(c);
    for (i = 0; i < n; i++) {
        UCHAR b = p[i];
        if (b >= 0xF8) {                                   /* real time */
            if (b == 0xFF) Queue(c, s, 0xFF, 0, 0);
            continue;
        }
        if (s->InSysex) {
            if (b == 0xF7 || (b & 0x80)) {
                Sysex(s, s->Sysex, s->SysexLen);
                s->InSysex = FALSE;
                if (b == 0xF7) continue;
            } else {
                if (s->SysexLen < sizeof(s->Sysex)) s->Sysex[s->SysexLen++] = b;
                continue;
            }
        }
        if (b & 0x80) {
            if (b == 0xF0) { s->InSysex = TRUE; s->SysexLen = 0; s->Status = 0; continue; }
            s->Status = b; s->Need = DataLen(b); s->Have = 0;
            if (b >= 0xF0) s->Status = 0;                   /* system common cancels running status */
            continue;
        }
        if (!s->Status) continue;
        s->Data[s->Have++] = b;
        if (s->Have >= s->Need) {
            Queue(c, s, s->Status, s->Data[0], s->Need > 1 ? s->Data[1] : 0);
            s->Have = 0;
        }
    }
    EngineKick(c);
}

void SynthReset(CARD *c)
{
    SYNTH *s = c->Synth;
    ULONG i;
    if (!s) return;
    s->EvTail = s->EvHead;
    for (i = 0; i < 16; i++) { AllNotesOff(s, (UCHAR)i, FALSE); ResetControllers(&s->Ch[i]); }
    s->Status = 0; s->InSysex = FALSE;
}

/* ------------------------------------------------------------------ */
NTSTATUS SynthCreate(CARD *c)
{
    SYNTH *s;
    /* Synth: 0 = never, 1 = on cards without MIDI hardware of their own (default),
       2 = also instead of the MIDI hardware (the GUS wavetable; not on MIDI-only cards) */
    ULONG mode = OsRegGetDword(L"Synth", 1);
    if (!mode) return STATUS_SUCCESS;
    if (HW_IS_LEGACY(c->Type) && (c->MidiOnly || (!c->WantSynth && mode != 2))) return STATUS_SUCCESS;
    if (c->Synth) return STATUS_SUCCESS;
    s = OsAlloc(sizeof(SYNTH));
    if (!s) return STATUS_INSUFFICIENT_RESOURCES;
    if (!g_AttAmp[0]) AttAmpInit();
    FullReset(s);
    s->BufPos = SYN_BLOCK;
    c->Synth = s;
    LOGV("synth: %u voices, %u bytes", NVOICES, sizeof(SYNTH));
    return STATUS_SUCCESS;
}

void SynthDestroy(CARD *c)
{
    ULONG i;
    if (c->Synth) {
        for (i = 0; i < GB_INSTS; i++) OsFree(c->Synth->WI[i].Rec);
        OsFree(c->Synth->WDir);
        OsFree(c->Synth->Bank);
    }
    OsFree(c->Synth);
    c->Synth = NULL;
}

/* ------------------------------------------------------------------ */
/* wavetable instruments (PASSIVE_LEVEL)                               */
/* ------------------------------------------------------------------ */
static void WaveFreeAll(CARD *c, SYNTH *s)
{
    UCHAR *recs[GB_INSTS];
    ULONG i, n = 0;
    EngineLock(c);
    for (i = 0; i < NVOICES; i++) s->WV[i].Active = FALSE;
    for (i = 0; i < GB_INSTS; i++) {
        if (s->WI[i].Rec) recs[n++] = s->WI[i].Rec;
        memset(&s->WI[i], 0, sizeof(WINST));
    }
    s->WUsed = 0;
    EngineUnlock(c);
    for (i = 0; i < n; i++) OsFree(recs[i]);
    OsFree(s->WDir);
    s->WDir = NULL;
    s->WNInst = 0;
}

static void WaveOpenBank(CARD *c, SYNTH *s)
{
    GB_HEADER h;
    ULONG total = 0, n, kb;
    WaveFreeAll(c, s);
    if (!OsRegGetString(L"WaveBank", s->WBank, sizeof(s->WBank))) OsSprintf(s->WBank, sizeof(s->WBank), "fw\\GUSBANK.BIN");
    kb = OsRegGetDword(L"WaveMemoryKB", 4096);
    if (kb < 256) kb = 256;
    if (kb > 65536) kb = 65536;
    s->WCap = kb * 1024;
    if (OsReadFilePart(s->WBank, 0, &h, sizeof(h), &total) != sizeof(h) || memcmp(h.Magic, GB_MAGIC, 8)) {
        LOGE("synth: wavetable bank %s not found or not a bank", s->WBank);
        return;
    }
    n = MIN(h.Instruments, GB_INSTS);
    s->WDir = OsAlloc(n * sizeof(GB_DIR));
    if (!s->WDir || OsReadFilePart(s->WBank, h.DirOffset, s->WDir, n * sizeof(GB_DIR), NULL) != n * sizeof(GB_DIR)) {
        OsFree(s->WDir);
        s->WDir = NULL;
        return;
    }
    s->WNInst = n;
    LOGI("synth: wavetable bank %s (%u bytes, %u instruments, %u KB of memory)", s->WBank, total, n, kb);
}

/* room for size bytes: the least recently used instruments that no voice plays go */
static void WaveEvict(CARD *c, SYNTH *s, ULONG size)
{
    while (s->WUsed + size > s->WCap) {
        UCHAR *rec = NULL;
        ULONG i, k, best = GB_INSTS, bestAge = 0xFFFFFFFFUL;
        EngineLock(c);
        for (i = 0; i < GB_INSTS; i++) {
            WINST *in = &s->WI[i];
            if (!in->Loaded || in->LastUse >= bestAge) continue;
            for (k = 0; k < NVOICES && !(s->WV[k].Active && s->WV[k].I == in); k++) ;
            if (k < NVOICES) continue;
            best = i; bestAge = in->LastUse;
        }
        if (best < GB_INSTS) {
            WINST *in = &s->WI[best];
            rec = in->Rec;
            s->WUsed -= in->Bytes;
            in->Rec = NULL; in->S = NULL; in->Data = NULL; in->Loaded = FALSE;
            s->WEvicts++;
        }
        EngineUnlock(c);
        if (!rec) break;
        OsFree(rec);
    }
}

static void WaveLoad(CARD *c, SYNTH *s, ULONG idx)
{
    WINST *in = &s->WI[idx];
    GB_INST hd;
    UCHAR *rec;
    ULONG size, hdrs, k;
    if (in->Loaded) { in->LastUse = ++s->WAge; return; }
    if (in->Missing || !s->WDir || idx >= s->WNInst || !s->WDir[idx].Offset) { in->Missing = TRUE; return; }
    size = s->WDir[idx].Size;
    if (size < sizeof(GB_INST) || size > 4 * 1024 * 1024) { in->Missing = TRUE; return; }
    WaveEvict(c, s, size);
    rec = OsAlloc(size);
    if (!rec) return;
    if (OsReadFilePart(s->WBank, s->WDir[idx].Offset, rec, size, NULL) != size) goto bad;
    memcpy(&hd, rec, sizeof(hd));
    hdrs = sizeof(GB_INST) + hd.NumSamples * sizeof(GB_SAMPLE);
    if (!hd.NumSamples || hd.NumSamples > 64 || hdrs + hd.DataSize > size) goto bad;
    for (k = 0; k < hd.NumSamples; k++) {
        const GB_SAMPLE *x = (const GB_SAMPLE *)(rec + sizeof(GB_INST)) + k;
        if (x->DataOffset + x->Length + 1 > hd.DataSize || !x->Rate) goto bad;
        if ((x->Mode & GBS_LOOP) && (x->LoopEnd > x->Length || x->LoopStart >= x->LoopEnd)) goto bad;
    }
    EngineLock(c);
    in->Rec = rec;
    in->S = (const GB_SAMPLE *)(rec + sizeof(GB_INST));
    in->Data = (const signed char *)(rec + hdrs);
    in->NS = hd.NumSamples;
    in->Bytes = size;
    in->LastUse = ++s->WAge;
    in->Loaded = TRUE;
    s->WUsed += size;
    s->WLoads++;
    EngineUnlock(c);
    return;
bad:
    LOGE("synth: instrument %u of %s is damaged", idx, s->WBank);
    OsFree(rec);
    in->Missing = TRUE;
}

/* IOCTL_MIDI_PLAY, PASSIVE_LEVEL, before the bytes are queued: the instruments they
   are going to play are read now (the notes are played at DISPATCH_LEVEL) */
void SynthPrefetch(CARD *c, const UCHAR *p, ULONG n)
{
    SYNTH *s = c->Synth;
    ULONG i;
    if (!s || !s->Wave || !s->WDir) return;
    for (i = 0; i < n; i++) {
        UCHAR b = p[i], kind;
        if (b >= 0xF8) continue;
        if (b & 0x80) { s->PfStatus = b < 0xF0 ? b : 0; s->PfHave = 0; continue; }
        if (!s->PfStatus) continue;
        kind = s->PfStatus & 0xF0;
        s->PfData[s->PfHave++] = b;
        if (kind == 0xC0 || kind == 0xD0) {
            if (kind == 0xC0) { s->PfProg[s->PfStatus & 15] = b & 127; WaveLoad(c, s, b & 127); }
            s->PfHave = 0;
        } else if (s->PfHave >= 2) {
            UCHAR ch = s->PfStatus & 15;
            if (kind == 0x90 && s->PfData[1]) {
                if (s->Ch[ch].Drum) WaveLoad(c, s, 128 + (s->PfData[0] & 127));
                else {
                    WaveLoad(c, s, s->PfProg[ch]);
                    if (s->WI[s->PfProg[ch]].Missing) WaveLoad(c, s, 0);
                }
            }
            s->PfHave = 0;
        }
    }
}
/* reads FMBANK.BIN (fmbank.h) into the card's synthesizer: PASSIVE_LEVEL, when a program
   opens the MIDI device that no other program has open.  The notes still sounding stop. */
void SynthLoadBank(CARD *c)
{
    char name[128];
    FB_HEADER h;
    FB_REC *r = NULL;
    PATCHX *bank = NULL, *old;
    UCHAR has[FB_COUNT];
    ULONG n, i, got = 0, total = 0;
    SYNTH *s = c->Synth;
    BOOLEAN wave;
    if (!s) return;
    /* SynthType 1: the wavetable synthesizer with a GUS patch bank */
    wave = OsRegGetDword(L"SynthType", 0) == 1;
    if (wave) {
        WaveOpenBank(c, s);
        memset(s->PfProg, 0, sizeof(s->PfProg));
        s->PfStatus = 0;
        WaveLoad(c, s, 0);
    } else if (s->Wave || s->WDir) WaveFreeAll(c, s);
    memset(has, 0, sizeof(has));
    if (!OsRegGetString(L"FmBank", name, sizeof(name))) OsSprintf(name, sizeof(name), "fw\\FMBANK.BIN");
    if (OsReadFilePart(name, 0, &h, sizeof(h), &total) == sizeof(h) && !memcmp(h.Magic, FB_MAGIC, 8) &&
        h.RecSize >= sizeof(FB_REC) && h.RecSize <= 1024 && h.Count) {
        n = MIN(h.Count, FB_COUNT);
        r = OsAlloc(sizeof(FB_REC));
        bank = OsAlloc(FB_COUNT * sizeof(PATCHX));
        for (i = 0; r && bank && i < n; i++) {
            PATCHX *x = &bank[i];
            if (OsReadFilePart(name, sizeof(h) + i * h.RecSize, r, sizeof(FB_REC), NULL) != sizeof(FB_REC)) break;
            if (!r->Present) continue;
            memcpy(&x->P.Mod, r->Op[0], 10); memcpy(&x->P.Car, r->Op[1], 10);
            memcpy(&x->Op3, r->Op[2], 10);   memcpy(&x->Op4, r->Op[3], 10);
            x->P.Alg = r->Alg & 1; x->P.Feedback = r->Feedback & 7; x->P.Vibrato = r->Vibrato;
            x->P.Tremolo = r->Tremolo; x->P.Layer = r->Layer; x->P.Transpose = r->Transpose;
            x->P.Noise = r->Noise; x->P.Flags = r->Flags;
            x->Alg4 = r->Alg4 <= FMA4_DOUBLE ? r->Alg4 : FMA4_NONE;
            x->Conn2 = r->Conn2 & 1; x->Feedback2 = r->Feedback2 & 7; x->Detune2 = r->Detune2;
            x->FixedNote = r->FixedNote & 127;
            has[i] = 1;
            got++;
        }
        OsFree(r);
        if (!got) { OsFree(bank); bank = NULL; }
    }
    EngineLock(c);
    for (i = 0; i < NVOICES; i++) s->V[i].Active = FALSE;    /* none may point into the old bank */
    s->Wave = wave && s->WDir != NULL;
    old = s->Bank;
    s->Bank = bank;
    memcpy(s->Has, has, sizeof(has));
    s->FourOp = OsRegGetDword(L"FmFourOp", 1) ? TRUE : FALSE;
    EngineUnlock(c);
    OsFree(old);
    if (bank) LOGI("synth: instrument bank %s: %u instruments", name, got);
    else LOGV("synth: built-in instruments (no bank %s)", name);
}

NTSTATUS MidiOutIoctl(CARD *c, PIRP irp, PIO_STACK_LOCATION sp)
{
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    switch (IrpCode(sp)) {
    case IOCTL_MIDI_GET_CAPABILITIES: {
        MIDIOUTCAPSW caps; char name[40];
        memset(&caps, 0, sizeof(caps));
        caps.wMid = MM_MICROSOFT; caps.wPid = 3;
        caps.vDriverVersion = AUDIONT_VERSION;
        CardNameFor(c, DEV_MIDIOUT, name, sizeof(name));
        OsWcsCopyA(caps.szPname, name, MAXPNAMELEN);
        caps.wTechnology = MOD_SYNTH;
        if (!c->Synth && c->MidiHw && c->MidiHw->Technology != MOD_MIDIPORT) {
            /* a synthesizer on the card (GUS wavetable) */
            caps.wTechnology = c->MidiHw->Technology;
            caps.wVoices = c->MidiHw->Voices; caps.wNotes = c->MidiHw->Voices;
            caps.wChannelMask = 0xFFFF;
            caps.dwSupport = MIDICAPS_VOLUME | MIDICAPS_LRVOLUME;
            irp->IoStatus.Information = MIN(IrpOutLen(sp), sizeof(caps));
            memcpy(buf, &caps, irp->IoStatus.Information);
            return STATUS_SUCCESS;
        }
        if (!c->Synth) {
            /* USB MIDI port: an external instrument */
            caps.wTechnology = MOD_MIDIPORT;
            caps.wVoices = 0; caps.wNotes = 0;
            caps.dwSupport = 0;
            irp->IoStatus.Information = MIN(IrpOutLen(sp), sizeof(caps));
            memcpy(buf, &caps, irp->IoStatus.Information);
            return STATUS_SUCCESS;
        }
        caps.wVoices = NVOICES; caps.wNotes = NVOICES;
        caps.wChannelMask = 0xFFFF;
        caps.dwSupport = MIDICAPS_VOLUME | MIDICAPS_LRVOLUME | MIDICAPS_CACHE;
        irp->IoStatus.Information = MIN(IrpOutLen(sp), sizeof(caps));
        memcpy(buf, &caps, irp->IoStatus.Information);
        return STATUS_SUCCESS;
    }
    case IOCTL_MIDI_PLAY: {
        const UCHAR *src = sp->Parameters.DeviceIoControl.Type3InputBuffer;
        ULONG len = IrpInLen(sp), off = 0;
        UCHAR tmp[256];
        if (!src && len) return STATUS_INVALID_PARAMETER;
        if (irp->RequestorMode != 0 &&
            ((ULONG_PTR)src >= USER_LIMIT || (ULONG_PTR)src + len < (ULONG_PTR)src || (ULONG_PTR)src + len > USER_LIMIT))
            return STATUS_ACCESS_DENIED;
        while (off < len) {
            ULONG n = MIN(len - off, sizeof(tmp));
            memcpy(tmp, src + off, n);
            if (!c->Synth) {
                if (c->MidiHw) c->MidiHw->Bytes(c, tmp, n);
                else UsbMidiOut(c, tmp, n);
                off += n;
                continue;
            }
            SynthPrefetch(c, tmp, n);              /* wavetable: the instruments, at PASSIVE_LEVEL */
            EngineLock(c);
            SynthMidiBytes(c, tmp, n);
            EngineUnlock(c);
            off += n;
        }
        return STATUS_SUCCESS;
    }
    case IOCTL_MIDI_SET_STATE:
        if (IrpInLen(sp) < 4) return STATUS_INVALID_PARAMETER;
        if (*(PULONG)buf == MIDI_DD_RESET || *(PULONG)buf == MIDI_DD_STOP) {
            if (!c->Synth && c->MidiHw) c->MidiHw->Reset(c);
            else if (!c->Synth) UsbMidiReset(c);
            else { EngineLock(c); SynthReset(c); EngineUnlock(c); }
        }
        return STATUS_SUCCESS;
    case IOCTL_MIDI_SET_VOLUME:
        if (IrpInLen(sp) < sizeof(MIDI_DD_VOLUME)) return STATUS_INVALID_PARAMETER;
        c->Lines[LINE_SYNTH].Left = (USHORT)(((MIDI_DD_VOLUME *)buf)->Left >> 16);
        c->Lines[LINE_SYNTH].Right = (USHORT)(((MIDI_DD_VOLUME *)buf)->Right >> 16);
        c->ChangeCount++;
        return STATUS_SUCCESS;
    case IOCTL_MIDI_GET_VOLUME: {
        MIDI_DD_VOLUME v;
        if (IrpOutLen(sp) < sizeof(v)) return STATUS_BUFFER_TOO_SMALL;
        v.Left = (ULONG)c->Lines[LINE_SYNTH].Left << 16 | c->Lines[LINE_SYNTH].Left;
        v.Right = (ULONG)c->Lines[LINE_SYNTH].Right << 16 | c->Lines[LINE_SYNTH].Right;
        memcpy(buf, &v, sizeof(v));
        irp->IoStatus.Information = sizeof(v);
        return STATUS_SUCCESS;
    }
    case IOCTL_MIDI_CACHE_PATCHES:
    case IOCTL_MIDI_CACHE_DRUM_PATCHES:
        return STATUS_SUCCESS;
    default:
        return STATUS_NOT_SUPPORTED;
    }
}
