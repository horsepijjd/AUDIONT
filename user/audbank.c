/*
 * AUDIONT Bank maker (audbank.exe) - makes the instrument banks of AUDIONT's synthesizers
 * on Windows NT itself (3.1 and later; a console program with no C runtime):
 *
 *   audbank gus OUT.BIN SOURCE [/size=KB] [/kb=N] [/samples=N] [/rate=HZ] [/dir=DIR] [/name=NAME]
 *       a patch bank of the GUS wavetable synthesizer (drv/gusbank.h) from
 *         *.sf2   a SoundFont 2 (bank 0 programs, bank 128 drum kit)
 *         *.dls   a DownLoadable Sounds collection (level 1 / 2)
 *         *.cfg   a Timidity configuration with Gravis .PAT patches (FreePats), or an
 *         *.ini   ULTRASND.INI style list ("0=acpiano" in [Melodic ...] / [Drum ...])
 *       /size  the GUS memory the bank is for, in KB (256, 512, 768, 1024, ...); not
 *              given: that of the installed GUS (asked from the driver), else 1024.
 *              The samples are resampled and cut to fit: an instrument takes about
 *              (size - 32) / 24 KB (a drum note half that), never more than a quarter
 *              of the card (looped samples then go down to 4 kHz), so a song's
 *              instruments fit in the card's memory at once.
 *       /kb /samples /rate  override what /size gives: KB per instrument, key-split
 *              samples kept per instrument, highest sample rate kept
 *   audbank fm OUT.BIN IN [IN ...] [/text]     an FM instrument bank (drv/fmbank.h); later
 *       inputs replace instruments of earlier ones: *.txt (AUDIONT text bank), *.bin
 *       (AUDIONT bank), *.op2 (DMX GENMIDI), *.wopl, *.ibk ("/drums" before it: drum
 *       notes 35 - 81), FILE.SBI@N (one instrument: program N, or 128 + drum note);
 *       /text writes a text bank instead
 *   audbank fm /builtin OUT.TXT                the built-in FM instruments as a text bank
 *   audbank info FILE.BIN                      what a bank holds
 *
 * The same conversions as tools/mkgusbank.py and tools/mkfmbank.py (the build's
 * scripts for the default banks).
 */
#include "ucrt.h"
#include "audiontio.h"
#include "../drv/gusbank.h"
#include "../drv/fmbank.h"

/* ------------------------------------------------------------------ */
/* basics                                                              */
/* ------------------------------------------------------------------ */
static HANDLE g_Heap;

static void Die(const char *fmt, ...)
{
    char buf[1024]; va_list ap; int n;
    va_start(ap, fmt);
    n = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    u_out(buf, n);
    u_out("\r\n", 2);
    ExitProcess(1);
}

static void *Mem(DWORD n)
{
    void *p = HeapAlloc(g_Heap, HEAP_ZERO_MEMORY, n ? n : 1);
    if (!p) Die("out of memory (%u bytes)", (unsigned)n);
    return p;
}
static void *MemRe(void *p, DWORD n)
{
    p = p ? HeapReAlloc(g_Heap, 0, p, n) : HeapAlloc(g_Heap, 0, n);
    if (!p) Die("out of memory (%u bytes)", (unsigned)n);
    return p;
}
static void MemFree(void *p) { if (p) HeapFree(g_Heap, 0, p); }

typedef struct { BYTE *p; DWORD n, cap; } BUF;
static void BufAdd(BUF *b, const void *d, DWORD n)
{
    if (b->n + n > b->cap) {
        DWORD c = b->cap ? b->cap : 4096;
        while (c < b->n + n) c *= 2;
        b->p = MemRe(b->p, c);
        b->cap = c;
    }
    if (d) memcpy(b->p + b->n, d, n); else memset(b->p + b->n, 0, n);
    b->n += n;
}
static void BufStr(BUF *b, const char *fmt, ...)
{
    char s[1024]; va_list ap; int n;
    va_start(ap, fmt);
    n = wvsprintfA(s, fmt, ap);
    va_end(ap);
    BufAdd(b, s, n);
}
static void BufFree(BUF *b) { MemFree(b->p); b->p = 0; b->n = b->cap = 0; }

/* a wide string for messages */
static const char *A(const WCHAR *w)
{
    static char buf[4][MAX_PATH * 2];
    static int k;
    char *s = buf[k++ & 3];
    if (!WideCharToMultiByte(CP_ACP, 0, w, -1, s, MAX_PATH * 2, 0, 0)) s[0] = 0;
    return s;
}

typedef struct { const BYTE *p; DWORD n; HANDLE f, m; } MAP;
static BOOL MapIn(MAP *m, const WCHAR *path)
{
    memset(m, 0, sizeof(*m));
    m->f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    if (m->f == INVALID_HANDLE_VALUE) return FALSE;
    m->n = GetFileSize(m->f, 0);
    if (m->n == 0 || m->n == 0xFFFFFFFF) { m->n = 0; m->p = (const BYTE *)""; return TRUE; }
    m->m = CreateFileMappingW(m->f, 0, PAGE_READONLY, 0, 0, 0);
    if (m->m) m->p = MapViewOfFile(m->m, FILE_MAP_READ, 0, 0, 0);
    if (!m->p) { if (m->m) CloseHandle(m->m); CloseHandle(m->f); return FALSE; }
    return TRUE;
}
static void MapOut(MAP *m)
{
    if (m->m) { UnmapViewOfFile((void *)m->p); CloseHandle(m->m); }
    if (m->f && m->f != INVALID_HANDLE_VALUE) CloseHandle(m->f);
    memset(m, 0, sizeof(*m));
}

static void WriteOut(const WCHAR *path, const void *d, DWORD n)
{
    DWORD w = 0;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (f == INVALID_HANDLE_VALUE) Die("cannot write %s (error %u)", A(path), (unsigned)GetLastError());
    if (!WriteFile(f, d, n, &w, 0) || w != n) { CloseHandle(f); Die("cannot write %s (error %u)", A(path), (unsigned)GetLastError()); }
    CloseHandle(f);
}

static DWORD U16(const BYTE *p) { return p[0] | (p[1] << 8); }
static DWORD U32(const BYTE *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((DWORD)p[3] << 24); }
static int S16(const BYTE *p) { return (short)U16(p); }
static int BE16(const BYTE *p) { return (short)((p[0] << 8) | p[1]); }

static BOOL ExtIs(const WCHAR *path, const WCHAR *ext)
{
    int n = u_wcslen(path), e = u_wcslen(ext);
    return n >= e && !u_wcsicmp(path + n - e, ext);
}
static const WCHAR *BaseName(const WCHAR *p)
{
    const WCHAR *b = p;
    for (; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') b = p + 1;
    return b;
}
/* the bank name: the file name without its extension, at most 11 characters */
static void NameFrom(const WCHAR *path, char *name)
{
    const WCHAR *b = BaseName(path);
    int i;
    for (i = 0; i < 11 && b[i] && b[i] != '.'; i++) name[i] = (char)(b[i] < 128 ? b[i] : '_');
    name[i] = 0;
}
/* /name=value, -name=value or --name=value */
static const WCHAR *Opt(const WCHAR *a, const WCHAR *name)
{
    int k;
    if (*a != '/' && *a != '-') return 0;
    a++;
    if (*a == '-') a++;
    for (k = 0; name[k]; k++) if ((a[k] | 32) != (name[k] | 32)) return 0;
    if (a[k] == '=') return a + k + 1;
    if (!a[k]) return a + k;
    return 0;
}
static int WNum(const WCHAR *s) { return u_watoi(s); }

/* ------------------------------------------------------------------ */
/* x87 math (no C runtime)                                             */
/* ------------------------------------------------------------------ */
static double xrint(double x) { double r; __asm__("frndint" : "=t"(r) : "0"(x)); return r; }   /* half to even */
static double xsqrt(double x) { double r; __asm__("fsqrt" : "=t"(r) : "0"(x)); return r; }
static double xsin(double x) { double r; __asm__("fsin" : "=t"(r) : "0"(x)); return r; }
static double xcos(double x) { double r; __asm__("fcos" : "=t"(r) : "0"(x)); return r; }
static double xlog2(double x) { double r; __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(1.0) : "st(1)"); return r; }
static double xexp2(double x)
{
    double n = xrint(x), f = x - n, r;
    __asm__("f2xm1" : "=t"(r) : "0"(f));
    r += 1.0;
    __asm__("fscale" : "=t"(r) : "0"(r), "u"(n));
    return r;
}
static double xlog10(double x) { return xlog2(x) * 0.30102999566398119521; }
static double xpow10(double y) { return xexp2(y * 3.32192809488736234787); }
static double xfloor(double x) { double r = xrint(x); return r > x ? r - 1 : r; }
static double xceil(double x) { double r = xrint(x); return r < x ? r + 1 : r; }
static double xabs(double x) { return x < 0 ? -x : x; }
static int iround(double x) { return (int)xrint(x); }                 /* as Python's round() */
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static double dmin(double a, double b) { return a < b ? a : b; }
static double dmax(double a, double b) { return a > b ? a : b; }
#define PI 3.14159265358979323846

/* ------------------------------------------------------------------ */
/* FM instrument banks                                                 */
/* ------------------------------------------------------------------ */
typedef struct {
    int op[4][10];                        /* w m dt lv a d s r ks vs */
    int alg, fb, vib, trem, layer, tr, noise, flags, alg4, conn2, fb2, det2, fixed;
    int oplmode, opln[2], oplfine, oplperc;  /* FB_OPL: the registers for a hardware OPL */
    BYTE oplr[2][11];
} FMI;

static FMI g_Fm[256];
static BYTE g_FmHave[256];
static char g_FmName[16];
static const char *g_Alg4Name[6] = { "none", "fmfm", "amfm", "fmam", "amam", "double" };
static const char *g_OpKey[10] = { "w", "m", "dt", "lv", "a", "d", "s", "r", "ks", "vs" };

static FMI *FmNew(int n)
{
    FMI *x = &g_Fm[n];
    int k;
    memset(x, 0, sizeof(*x));
    for (k = 0; k < 4; k++) { x->op[k][1] = 2; x->op[k][6] = 127; x->op[k][7] = 40; }
    g_FmHave[n] = 1;
    return x;
}

static int AtoI(const char *s, int *ok)
{
    int v = 0, neg = 0, any = 0;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); any = 1; }
    if (ok) *ok = any && !*s;
    return neg ? -v : v;
}
static int HexDigit(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
static int StrEq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static void StrCpyN(char *d, const char *s, int n) { while (n > 1 && *s) { *d++ = *s++; n--; } *d = 0; }

/* text lines: calls fn with the words of each line ('#' starts a comment) */
typedef void (*LINEFN)(char **w, int n, int line, void *ctx);
static void ForLines(const MAP *m, LINEFN fn, void *ctx)
{
    char line[1024], *w[40];
    DWORD i = 0;
    int ln = 0;
    while (i < m->n) {
        int k = 0, n = 0;
        char *p;
        while (i < m->n && m->p[i] != '\n') { if (k < 1023) line[k++] = (char)m->p[i]; i++; }
        i++;
        ln++;
        line[k] = 0;
        for (p = line; *p; p++) if (*p == '#') { *p = 0; break; }
        for (p = line; *p && n < 40;) {
            while (*p == ' ' || *p == '\t' || *p == '\r') p++;
            if (!*p) break;
            w[n++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r') p++;
            if (*p) *p++ = 0;
        }
        if (n) fn(w, n, ln, ctx);
    }
}

typedef struct { const WCHAR *path; FMI *cur; int nop; } TXTCTX;
static void TextLine(char **w, int n, int ln, void *ctx)
{
    TXTCTX *t = ctx;
    int i, k, ok;
    if (StrEq(w[0], "name")) {
        if (n > 1) { for (k = 0; k < 11 && w[1][k]; k++) g_FmName[k] = w[1][k]; g_FmName[k] = 0; }
        return;
    }
    if (StrEq(w[0], "prog") || StrEq(w[0], "drum")) {
        int num = n > 1 ? AtoI(w[1], &ok) : -1;
        if (n < 2 || !ok) Die("%s:%d: %s without a number", A(t->path), ln, w[0]);
        num += w[0][0] == 'd' ? 128 : 0;
        if (num < 0 || num > 255) Die("%s:%d: %s %s is out of range", A(t->path), ln, w[0], w[1]);
        t->cur = FmNew(num);
        t->nop = 0;
        for (i = 2; i < n; i++) {
            char *v = w[i];
            int val;
            while (*v && *v != '=') v++;
            if (!*v) Die("%s:%d: \"%s\" is no key=value", A(t->path), ln, w[i]);
            *v++ = 0;
            if (StrEq(w[i], "alg") || StrEq(w[i], "conn2")) {
                val = StrEq(v, "add") || StrEq(v, "1");
                if (w[i][0] == 'a') t->cur->alg = val; else t->cur->conn2 = val;
                continue;
            }
            if (StrEq(w[i], "alg4")) {
                for (k = 0; k < 6 && !StrEq(v, g_Alg4Name[k]); k++) ;
                val = k < 6 ? k : AtoI(v, &ok);
                if (k == 6 && (!ok || val < 0 || val > 5)) Die("%s:%d: alg4=%s?", A(t->path), ln, v);
                t->cur->alg4 = val;
                continue;
            }
            val = AtoI(v, &ok);
            if (!ok) Die("%s:%d: %s=%s is no number", A(t->path), ln, w[i], v);
            if (StrEq(w[i], "fb")) t->cur->fb = val;
            else if (StrEq(w[i], "vib")) t->cur->vib = val;
            else if (StrEq(w[i], "trem")) t->cur->trem = val;
            else if (StrEq(w[i], "layer")) t->cur->layer = val;
            else if (StrEq(w[i], "tr")) t->cur->tr = val;
            else if (StrEq(w[i], "noise")) t->cur->noise = val;
            else if (StrEq(w[i], "flags")) t->cur->flags = val;
            else if (StrEq(w[i], "fb2")) t->cur->fb2 = val;
            else if (StrEq(w[i], "det2")) t->cur->det2 = val;
            else if (StrEq(w[i], "fixed")) t->cur->fixed = val;
            else Die("%s:%d: unknown key %s", A(t->path), ln, w[i]);
        }
        return;
    }
    if (StrEq(w[0], "opl")) {
        FMI *x = t->cur;
        if (!x) Die("%s:%d: opl without an instrument", A(t->path), ln);
        x->oplmode = 1; x->opln[0] = x->opln[1] = x->oplfine = x->oplperc = 0;
        memset(x->oplr, 0, sizeof(x->oplr));
        for (i = 1; i < n; i++) {
            char *v = w[i];
            while (*v && *v != '=') v++;
            if (!*v) Die("%s:%d: \"%s\" is no key=value", A(t->path), ln, w[i]);
            *v++ = 0;
            if (StrEq(w[i], "r1") || StrEq(w[i], "r2")) {
                BYTE *r = x->oplr[w[i][1] - '1'];
                for (k = 0; k < 11; k++) {
                    int hi = HexDigit(v[2 * k]), lo = hi < 0 ? -1 : HexDigit(v[2 * k + 1]);
                    if (hi < 0 || lo < 0) Die("%s:%d: %s must be 22 hex digits", A(t->path), ln, w[i]);
                    r[k] = (BYTE)(hi * 16 + lo);
                }
                continue;
            }
            k = AtoI(v, &ok);
            if (!ok) Die("%s:%d: %s=%s is no number", A(t->path), ln, w[i], v);
            if (StrEq(w[i], "mode")) x->oplmode = k;
            else if (StrEq(w[i], "n1")) x->opln[0] = k;
            else if (StrEq(w[i], "n2")) x->opln[1] = k;
            else if (StrEq(w[i], "fine")) x->oplfine = k;
            else if (StrEq(w[i], "perc")) x->oplperc = k;
            else Die("%s:%d: unknown opl key %s", A(t->path), ln, w[i]);
        }
        return;
    }
    if (StrEq(w[0], "op")) {
        if (!t->cur || t->nop >= 4) Die("%s:%d: op without an instrument", A(t->path), ln);
        for (i = 1; i < n; i++) {
            char *v = w[i];
            while (*v && *v != '=') v++;
            if (!*v) Die("%s:%d: \"%s\" is no key=value", A(t->path), ln, w[i]);
            *v++ = 0;
            for (k = 0; k < 10 && !StrEq(w[i], g_OpKey[k]); k++) ;
            if (k == 10) Die("%s:%d: unknown operator key %s", A(t->path), ln, w[i]);
            t->cur->op[t->nop][k] = AtoI(v, &ok);
            if (!ok) Die("%s:%d: %s=%s is no number", A(t->path), ln, w[i], v);
        }
        t->nop++;
        return;
    }
    Die("%s:%d: what is \"%s\"?", A(t->path), ln, w[0]);
}

static void FmText(const WCHAR *path)
{
    MAP m;
    TXTCTX t;
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    t.path = path; t.cur = 0; t.nop = 0;
    ForLines(&m, TextLine, &t);
    MapOut(&m);
}

static void FmWriteText(const WCHAR *path)
{
    BUF b = { 0 };
    int n, k, i;
    BufStr(&b, "# AUDIONT FM instrument bank (audbank fm)\r\nname %s\r\n", g_FmName[0] ? g_FmName : "bank");
    for (n = 0; n < 256; n++) {
        FMI *x = &g_Fm[n];
        if (!g_FmHave[n]) continue;
        if (n < 128) BufStr(&b, "prog %d", n); else BufStr(&b, "drum %d", n - 128);
        BufStr(&b, " alg=%s fb=%d", x->alg ? "add" : "fm", x->fb);
        if (x->vib) BufStr(&b, " vib=%d", x->vib);
        if (x->trem) BufStr(&b, " trem=%d", x->trem);
        if (x->layer) BufStr(&b, " layer=%d", x->layer);
        if (x->tr) BufStr(&b, " tr=%d", x->tr);
        if (x->noise) BufStr(&b, " noise=%d", x->noise);
        if (x->flags) BufStr(&b, " flags=%d", x->flags);
        if (x->alg4) {
            BufStr(&b, " alg4=%s", g_Alg4Name[clampi(x->alg4, 0, 5)]);
            if (x->alg4 == FMA4_DOUBLE)
                BufStr(&b, " conn2=%s fb2=%d det2=%d", x->conn2 ? "add" : "fm", x->fb2, x->det2);
        }
        if (x->fixed) BufStr(&b, " fixed=%d", x->fixed);
        BufStr(&b, "\r\n");
        for (k = 0; k < (x->alg4 ? 4 : 2); k++) {
            BufStr(&b, "  op");
            for (i = 0; i < 10; i++) BufStr(&b, " %s=%d", g_OpKey[i], x->op[k][i]);
            BufStr(&b, "\r\n");
        }
        if (x->oplmode) {
            int p;
            BufStr(&b, "  opl mode=%d n1=%d n2=%d fine=%d perc=%d", x->oplmode, x->opln[0], x->opln[1], x->oplfine, x->oplperc);
            for (p = 0; p < (x->oplmode > 1 ? 2 : 1); p++) {
                BufStr(&b, " r%d=", p + 1);
                for (i = 0; i < 11; i++) BufStr(&b, "%02x", x->oplr[p][i]);
            }
            BufStr(&b, "\r\n");
        }
    }
    WriteOut(path, b.p, b.n);
    BufFree(&b);
}

static void FmBuiltin(void)
{
    int n;
    lstrcpyA(g_FmName, "builtin");
    for (n = 0; n < 128; n++) {
        const PATCH *p = &g_GmPatch[n];
        FMI *x = FmNew(n);
        const FMOP *o[2] = { &p->Mod, &p->Car };
        int k;
        for (k = 0; k < 2; k++) {
            x->op[k][0] = o[k]->Wave; x->op[k][1] = o[k]->Mult; x->op[k][2] = o[k]->Detune;
            x->op[k][3] = o[k]->Level; x->op[k][4] = o[k]->A; x->op[k][5] = o[k]->D;
            x->op[k][6] = o[k]->S; x->op[k][7] = o[k]->R; x->op[k][8] = o[k]->KeyScale;
            x->op[k][9] = o[k]->VelSens;
        }
        x->alg = p->Alg; x->fb = p->Feedback; x->vib = p->Vibrato; x->trem = p->Tremolo;
        x->layer = p->Layer; x->tr = p->Transpose; x->noise = p->Noise; x->flags = p->Flags;
    }
}

/* ---- OPL register sets -> AUDIONT operators (as tools/mkfmbank.py) */
static const int g_OplMult2[16] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };
static const int g_OplWave[8] = { 0, 1, 2, 3, 1, 2, 4, 4 };

static int RateCode(double ms)
{
    if (ms <= 1) return 0;
    return clampi(iround(9.5 * xlog2(ms)), 0, 127);
}
static int DecCode(int r) { return r == 0 ? 127 : RateCode(39280.0 / xexp2(r - 1) / 7); }

static void OplOp(const BYTE *r, BOOL carrier, int *op, int *am, int *vib)
{
    int c20 = r[0], c40 = r[1], c60 = r[2], c80 = r[3], ce0 = r[4];
    int egt = c20 >> 5 & 1, ksr = c20 >> 4 & 1, tl = c40 & 63, ar = c60 >> 4, dr = c60 & 15;
    int sl = c80 >> 4, rr = c80 & 15, s, d;
    *am = c20 >> 7 & 1;
    *vib = c20 >> 6 & 1;
    op[0] = g_OplWave[ce0 & 7];
    op[1] = g_OplMult2[c20 & 15];
    op[2] = 0;
    op[3] = iround(127 * xpow10(-0.75 * tl / 20));
    op[4] = ar >= 15 ? 0 : ar == 0 ? 127 : RateCode(2826.0 / xexp2(ar - 1) / 4);
    s = sl == 15 ? 0 : iround(127 * xpow10(-3.0 * sl / 20));
    d = DecCode(dr);
    if (!egt) {                          /* no sustain phase: the release rate goes on while the key is held */
        s = 0;
        d = sl ? (d < DecCode(rr) ? d : DecCode(rr)) : DecCode(rr);
    }
    op[5] = d;
    op[6] = s < 127 ? s : 127;
    op[7] = DecCode(rr);
    op[8] = ksr ? 4 : 1;
    op[9] = carrier ? 100 : 40;
}

/* regs: mod 20 40 60 80 e0, car 20 40 60 80 e0 */
static void OplPair(const BYTE *regs, int fbcnt, int *m, int *c, int *fb, int *cnt, int *am, int *vb)
{
    int am1, vb1, am2, vb2;
    OplOp(regs, FALSE, m, &am1, &vb1);
    OplOp(regs + 5, TRUE, c, &am2, &vb2);
    *cnt = fbcnt & 1;
    if (*cnt) m[9] = 100;                /* additive: the "modulator" is heard too */
    *fb = (fbcnt >> 1) & 7;
    *am = am1 | am2; *vb = vb1 | vb2;
}

enum { M4_NONE, M4_PSEUDO, M4_TRUE };
static void OplInst(int n, const BYTE *r1, int fb1, const BYTE *r2, int fb2, int mode4, int tr, int fixed, int det2, int tr2)
{
    FMI *x = FmNew(n);
    int fb, cnt, am, vb;
    /* the registers themselves, for a hardware OPL */
    x->oplmode = !r2 ? FBO_2OP : mode4 == M4_PSEUDO ? FBO_DOUBLE : FBO_4OP;
    memcpy(x->oplr[0], r1, 10); x->oplr[0][10] = (BYTE)fb1;
    if (r2) { memcpy(x->oplr[1], r2, 10); x->oplr[1][10] = (BYTE)fb2; }
    x->opln[0] = tr; x->opln[1] = r2 ? tr2 : 0;
    x->oplfine = r2 && mode4 == M4_PSEUDO ? det2 : 0;
    x->oplperc = fixed;
    OplPair(r1, fb1, x->op[0], x->op[1], &fb, &cnt, &am, &vb);
    x->fb = fb; x->alg = cnt;
    if (r2) {
        int fbb, cnt2, am2, vb2;
        OplPair(r2, fb2, x->op[2], x->op[3], &fbb, &cnt2, &am2, &vb2);
        am |= am2; vb |= vb2;
        if (mode4 == M4_PSEUDO) {
            x->alg4 = FMA4_DOUBLE; x->conn2 = cnt2; x->fb2 = fbb; x->det2 = det2;
        } else {
            /* true 4-op: the connection bits of the two pairs pick the algorithm */
            x->alg4 = !cnt && !cnt2 ? FMA4_FMFM : cnt && !cnt2 ? FMA4_AMFM : !cnt && cnt2 ? FMA4_FMAM : FMA4_AMAM;
            if (!cnt2 && !cnt) x->op[2][9] = 40;
        }
    }
    x->vib = vb ? 14 : 0; x->trem = am ? 24 : 0; x->tr = tr; x->fixed = fixed;
}

/* 16 SBI bytes -> the 10 register bytes (mod / car 20 40 60 80 e0) and fb/cnt */
static int SbiRegs(const BYTE *b, BYTE *r)
{
    r[0] = b[0]; r[1] = b[2]; r[2] = b[4]; r[3] = b[6]; r[4] = b[8];
    r[5] = b[1]; r[6] = b[3]; r[7] = b[5]; r[8] = b[7]; r[9] = b[9];
    return b[10];
}

static void FmSbi(const WCHAR *path, int n)
{
    MAP m; BYTE r[10]; int fb;
    if (n < 0 || n > 255) Die("%s: place %d is out of range (0 - 255)", A(path), n);
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    if (m.n < 52 || memcmp(m.p, "SBI\x1a", 4)) Die("%s: not an SBI file", A(path));
    fb = SbiRegs(m.p + 36, r);
    OplInst(n, r, fb, 0, 0, M4_NONE, 0, 0, 0, 0);
    MapOut(&m);
}

static void FmIbk(const WCHAR *path, BOOL drums)
{
    MAP m; BYTE r[10]; int i, k, fb, any;
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    if (m.n < 4 + 128 * 16 || memcmp(m.p, "IBK\x1a", 4)) Die("%s: not an IBK file", A(path));
    for (i = 0; i < 128; i++) {
        fb = SbiRegs(m.p + 4 + i * 16, r);
        for (any = k = 0; k < 10; k++) any |= r[k];
        if (!any) continue;
        if (drums) { if (i >= 35 && i <= 81) OplInst(128 + i, r, fb, 0, 0, M4_NONE, 0, 0, 0, 0); }
        else OplInst(i, r, fb, 0, 0, M4_NONE, 0, 0, 0, 0);
    }
    MapOut(&m);
}

static void FmOp2(const WCHAR *path)
{
    MAP m; int i;
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    if (m.n < 8 + 175 * 36 || memcmp(m.p, "#OPL_II#", 8)) Die("%s: not a DMX GENMIDI file", A(path));
    for (i = 0; i < 175; i++) {
        const BYTE *e = m.p + 8 + i * 36, *v1 = e + 4, *v2 = e + 20;
        int flags = U16(e), finetune = e[2], note = e[3];
        /* a voice: mod 20 60 80 e0 ksl tl ; fb ; car 20 60 80 e0 ksl tl ; pad ; offset */
        BYTE r1[10] = { v1[0], (BYTE)(v1[4] | v1[5]), v1[1], v1[2], v1[3], v1[7], (BYTE)(v1[11] | v1[12]), v1[8], v1[9], v1[10] };
        BYTE r2[10] = { v2[0], (BYTE)(v2[4] | v2[5]), v2[1], v2[2], v2[3], v2[7], (BYTE)(v2[11] | v2[12]), v2[8], v2[9], v2[10] };
        BOOL dbl = (flags & 4) != 0;
        int det = dbl ? iround((finetune - 128) * 100.0 / 64) : 0;
        int n = i < 128 ? i : 128 + 35 + i - 128;
        OplInst(n, r1, v1[6], dbl ? r2 : 0, v2[6], M4_PSEUDO, S16(v1 + 14), (flags & 1) ? note : 0, det, S16(v2 + 14));
    }
    MapOut(&m);
}

static BOOL WoplInst(const BYTE *e, int n)
{
    int noff1 = BE16(e + 32), noff2 = BE16(e + 34), det2 = (signed char)e[37], perc = e[38], flags = e[39];
    const BYTE *o[4];
    BYTE r1[10], r2[10];
    int k;
    if (flags & 4) return FALSE;                       /* blank */
    for (k = 0; k < 4; k++) o[k] = e + 42 + k * 5;    /* 20 40 60 80 e0, carrier first in each pair */
    for (k = 0; k < 5; k++) { r1[k] = o[1][k]; r1[5 + k] = o[0][k]; r2[k] = o[3][k]; r2[5 + k] = o[2][k]; }
    if (flags & 1) OplInst(n, r1, e[40], r2, e[41], (flags & 2) ? M4_PSEUDO : M4_TRUE, noff1, perc, det2, noff2);
    else OplInst(n, r1, e[40], 0, 0, M4_NONE, noff1, perc, 0, 0);
    return TRUE;
}

static void FmWopl(const WCHAR *path)
{
    MAP m; DWORD off, isize; int ver, nmel, nperc, i;
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    if (m.n < 19 || memcmp(m.p, "WOPL3-BANK\0", 11)) Die("%s: not a WOPL file", A(path));
    ver = U16(m.p + 11);
    nmel = (m.p[13] << 8) | m.p[14];
    nperc = (m.p[15] << 8) | m.p[16];
    off = 19;
    if (ver >= 2) off += 34 * nmel + 34 * nperc;      /* bank names */
    isize = ver < 3 ? 62 : 66;
    if (nmel)
        for (i = 0; i < 128; i++)
            if (off + (i + 1) * isize <= m.n) WoplInst(m.p + off + i * isize, i);
    off += 128 * nmel * isize;
    if (nperc)
        for (i = 27; i <= 87; i++)
            if (off + (i + 1) * isize <= m.n) WoplInst(m.p + off + i * isize, 128 + i);
    MapOut(&m);
}

static void FmBin(const WCHAR *path)
{
    MAP m; DWORD count, size, n; int k;
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    if (m.n < 32 || memcmp(m.p, FB_MAGIC, 8)) Die("%s: not an AUDIONT FM bank", A(path));
    count = U32(m.p + 8); size = U32(m.p + 12);
    if (m.p[20]) { for (k = 0; k < 11 && m.p[20 + k]; k++) g_FmName[k] = (char)m.p[20 + k]; g_FmName[k] = 0; }
    if (size < 56) Die("%s: records of %u bytes?", A(path), (unsigned)size);
    for (n = 0; n < count && n < 256; n++) {
        const BYTE *r = m.p + 32 + n * size;
        FMI *x;
        if (32 + n * size + 56 > m.n) break;
        if (!r[40]) continue;
        x = FmNew(n);
        for (k = 0; k < 40; k++) x->op[k / 10][k % 10] = r[k];
        for (k = 0; k < 4; k++) x->op[k][2] = (signed char)r[k * 10 + 2];
        x->alg = r[41]; x->fb = r[42]; x->vib = r[43]; x->trem = r[44]; x->layer = r[45];
        x->tr = (signed char)r[46]; x->noise = r[47]; x->flags = r[48]; x->alg4 = r[49];
        x->conn2 = r[50]; x->fb2 = r[51]; x->det2 = (signed char)r[52]; x->fixed = r[53];
        if (size >= FB_RECSIZE && 32 + n * size + FB_RECSIZE <= m.n && r[56]) {
            x->oplmode = r[56];
            memcpy(x->oplr[0], r + 57, 11); memcpy(x->oplr[1], r + 68, 11);
            x->opln[0] = (signed char)r[79]; x->opln[1] = (signed char)r[80];
            x->oplfine = (signed char)r[81]; x->oplperc = r[82];
        }
    }
    MapOut(&m);
}

static void FmWriteBin(const WCHAR *path)
{
    BUF b = { 0 };
    BYTE h[32], r[FB_RECSIZE];
    int n, k;
    memset(h, 0, sizeof(h));
    memcpy(h, FB_MAGIC, 8);
    h[8] = 0; h[9] = 1;                   /* 256 records */
    h[12] = FB_RECSIZE;                   /* of 88 bytes (FB_REC, FB_OPL) */
    for (k = 0; k < 11 && g_FmName[k]; k++) h[20 + k] = g_FmName[k];
    BufAdd(&b, h, 32);
    for (n = 0; n < 256; n++) {
        FMI *x = &g_Fm[n];
        memset(r, 0, sizeof(r));
        if (g_FmHave[n]) {
            for (k = 0; k < 40; k++) {
                int v = x->op[k / 10][k % 10];
                r[k] = (BYTE)(k % 10 == 2 ? (v & 0xFF) : clampi(v, 0, 255));
            }
            r[40] = 1;
            r[41] = (BYTE)clampi(x->alg, 0, 255); r[42] = (BYTE)clampi(x->fb, 0, 255);
            r[43] = (BYTE)clampi(x->vib, 0, 255); r[44] = (BYTE)clampi(x->trem, 0, 255);
            r[45] = (BYTE)clampi(x->layer, 0, 255); r[46] = (BYTE)clampi(x->tr, -128, 127);
            r[47] = (BYTE)clampi(x->noise, 0, 255); r[48] = (BYTE)clampi(x->flags, 0, 255);
            r[49] = (BYTE)clampi(x->alg4, 0, 255); r[50] = (BYTE)clampi(x->conn2, 0, 255);
            r[51] = (BYTE)clampi(x->fb2, 0, 255); r[52] = (BYTE)clampi(x->det2, -128, 127);
            r[53] = (BYTE)clampi(x->fixed, 0, 255);
            if (x->oplmode) {
                r[56] = (BYTE)x->oplmode;
                memcpy(r + 57, x->oplr[0], 11); memcpy(r + 68, x->oplr[1], 11);
                r[79] = (BYTE)clampi(x->opln[0], -128, 127); r[80] = (BYTE)clampi(x->opln[1], -128, 127);
                r[81] = (BYTE)clampi(x->oplfine, -128, 127); r[82] = (BYTE)(x->oplperc & 0x7F);
            }
        }
        BufAdd(&b, r, FB_RECSIZE);
    }
    WriteOut(path, b.p, b.n);
    BufFree(&b);
}

static int FmMain(int argc, WCHAR **argv)
{
    int i, n4 = 0, count = 0, outs = 0;
    BOOL text = FALSE, drums = FALSE;
    const WCHAR *out = 0;
    if (argc >= 2 && Opt(argv[0], L"builtin") && !*Opt(argv[0], L"builtin")) {
        FmBuiltin();
        FmWriteText(argv[1]);
        u_printf("wrote %s\r\n", A(argv[1]));
        return 0;
    }
    for (i = 0; i < argc; i++) {
        const WCHAR *a = argv[i], *at;
        if (Opt(a, L"text") && !*Opt(a, L"text")) { text = TRUE; continue; }
        if (Opt(a, L"drums") && !*Opt(a, L"drums")) { drums = TRUE; continue; }
        if (*a == '/' || (*a == '-' && a[1])) Die("unknown option %s", A(a));
        if (!out) { out = a; NameFrom(out, g_FmName); continue; }
        outs++;
        for (at = a + u_wcslen(a); at > a && *at != '@'; at--) ;
        if (*at == '@') {
            WCHAR f[MAX_PATH];
            int k = (int)(at - a);
            if (k >= MAX_PATH) k = MAX_PATH - 1;
            memcpy(f, a, k * 2); f[k] = 0;
            FmSbi(f, WNum(at + 1));
            continue;
        }
        if (ExtIs(a, L".txt")) FmText(a);
        else if (ExtIs(a, L".bin")) FmBin(a);
        else if (ExtIs(a, L".op2")) FmOp2(a);
        else if (ExtIs(a, L".wopl")) FmWopl(a);
        else if (ExtIs(a, L".ibk")) FmIbk(a, drums);
        else if (ExtIs(a, L".sbi")) Die("%s: give the place, e.g. %s@0", A(a), A(a));
        else Die("%s: unknown format (.txt .bin .op2 .wopl .ibk .sbi)", A(a));
        drums = FALSE;
    }
    if (!out || !outs) Die("audbank fm OUT.BIN IN [IN ...]  (audbank /? for help)");
    if (text) FmWriteText(out); else FmWriteBin(out);
    for (i = 0; i < 256; i++) if (g_FmHave[i]) { count++; if (g_Fm[i].alg4) n4++; }
    u_printf("%s: %d instruments (%d with 4 operators)\r\n", A(out), count, n4);
    return 0;
}

/* ------------------------------------------------------------------ */
/* GUS patch banks: the conversion all inputs share                    */
/* ------------------------------------------------------------------ */
typedef struct {
    float  *d;                            /* samples, -1 .. 1 */
    ULONG   len;
    ULONG   ls, le;                       /* loop: le is the sample the loop goes back from */
    BOOL    loop, bidi;
    double  rate;                         /* Hz */
    double  root;                         /* the (fractional) MIDI note that plays at rate */
    int     lo, hi;                       /* keys */
    double  center;                       /* where the sample sits on the keyboard (picking) */
    int     vol;                          /* added attenuation, 0.375 dB units */
    int     pan;                          /* -64 .. 63, -128 = the channel's */
    double  atk, dcy, rel;                /* ms */
    int     sus;                          /* sustain level below the peak, 0.375 dB units */
    BOOL    fixed;                        /* GBS_FIXED (patch drums) */
} SSRC;

typedef struct { ULONG kb, rate, samples, cap; } GOPT;   /* cap: bytes an instrument may take at most */

static BUF g_Rec[GB_INSTS];               /* instrument records */
static int g_Alias[GB_INSTS];             /* -1, or the instrument whose record this one uses */
static int g_Dots;

static void Dot(void) { u_out(".", 1); if (++g_Dots % 64 == 0) u_out("\r\n", 2); }

static int CodeMs(double ms)
{
    if (ms < 1) ms = 1;
    if (ms > 30000) ms = 30000;
    return clampi(iround(16 * xlog2(ms)), 0, 255);
}

/* windowed sinc low pass, then linear resampling (ratio < 1: down), as numpy in mkgusbank.py */
static float *Resample(const float *a, ULONG n, double ratio, ULONG *outn)
{
    double h[33], sum = 0, step, x;
    float *o;
    ULONG m, i;
    int t;
    if (ratio >= 0.999 || n < 2) {
        o = Mem((n + 1) * sizeof(float));
        memcpy(o, a, n * sizeof(float));
        *outn = n;
        return o;
    }
    for (t = -16; t <= 16; t++) {
        double u = t * ratio * 0.9 * PI;
        double s = t ? xsin(u) / u : 1.0;
        h[t + 16] = s * (0.5 - 0.5 * xcos(2 * PI * (t + 16) / 32));
        sum += h[t + 16];
    }
    for (t = 0; t < 33; t++) h[t] /= sum;
    step = 1.0 / ratio;
    m = (ULONG)xceil((n - 1) / step);
    o = Mem((m + 1) * sizeof(float));
    for (i = 0; i < m; i++) {
        ULONG j;
        double fr, f0 = 0, f1 = 0;
        int k;
        x = i * step;
        j = (ULONG)x;
        fr = x - j;
        for (k = 0; k < 33; k++) {
            LONG p = (LONG)j + k - 16;
            if (p >= 0 && (ULONG)p < n) f0 += a[p] * h[k];
            if (p + 1 >= 0 && (ULONG)(p + 1) < n) f1 += a[p + 1] * h[k];
        }
        o[i] = (float)(f0 * (1 - fr) + f1 * fr);
    }
    *outn = m;
    return o;
}

/* at most maxs of the key-split samples, spread over the keyboard; each one kept takes
   over the keys of the dropped ones next to it */
static int Pick(const SSRC *s, int n, int maxs, int *idx, int *lo, int *hi)
{
    static int ord[256];
    int i, j, m = 0, last = -1;
    if (maxs > 64) maxs = 64;
    if (n <= maxs) {
        for (i = 0; i < n; i++) { idx[i] = i; lo[i] = s[i].lo; hi[i] = s[i].hi; }
        return n;
    }
    for (i = 0; i < n; i++) ord[i] = i;
    for (i = 1; i < n; i++)
        for (j = i; j > 0 && s[ord[j - 1]].center > s[ord[j]].center; j--) { int t = ord[j]; ord[j] = ord[j - 1]; ord[j - 1] = t; }
    for (i = 0; i < maxs; i++) {
        int k = maxs > 1 ? iround((double)i * (n - 1) / (maxs - 1)) : n / 2;
        if (k != last) idx[m++] = ord[k];
        last = k;
    }
    for (i = 0; i < m; i++) {
        /* as mkgusbank.py: the boundary key may go to both (the lower one plays it) */
        double b0 = i == 0 ? 0 : (s[idx[i - 1]].center + s[idx[i]].center) / 2;
        double b1 = i == m - 1 ? 0 : (s[idx[i]].center + s[idx[i + 1]].center) / 2;
        lo[i] = i == 0 ? 0 : (int)xceil(b0 - 0.01);
        hi[i] = i == m - 1 ? 127 : (int)xfloor(b1 + 0.01);
        lo[i] = clampi(lo[i], 0, 127); hi[i] = clampi(hi[i], lo[i], 127);
    }
    return m;
}

/* -> the instrument record (GB_INST, GB_SAMPLE[], data); looped samples keep at least
   floorHz */
static void ConvertOnce(const SSRC *s, int n, BOOL drum, const GOPT *o, double floorHz, BUF *rec)
{
    static int idx[64], klo[64], khi[64];
    static ULONG alen[64];
    static BOOL lp[64];
    GB_INST hd;
    GB_SAMPLE hs[64];
    BUF blob = { 0 };
    ULONG budget = (drum ? o->kb / 2 : o->kb) * 1024, per;
    double need = 0, scale;
    int m, k;
    if (budget < 2048) budget = 2048;
    m = Pick(s, n, drum ? 1 : (int)o->samples, idx, klo, khi);
    for (k = 0; k < m; k++) {
        const SSRC *x = &s[idx[k]];
        lp[k] = x->loop && x->le > x->ls + 2 && x->le <= x->len;
        alen[k] = lp[k] ? (x->le + 1 < x->len ? x->le + 1 : x->len) : x->len;
        need += alen[k] * dmin(1.0, o->rate / dmax(x->rate, 1));
    }
    scale = dmin(1.0, budget / dmax(need, 1));
    per = budget / (m ? m : 1);
    memset(hs, 0, sizeof(hs));
    for (k = 0; k < m; k++) {
        const SSRC *x = &s[idx[k]];
        GB_SAMPLE *h = &hs[k];
        double ratio = dmin(1.0, o->rate / dmax(x->rate, 1)) * scale, peak = 0, rate;
        ULONG bn, qn, i;
        LONG ls, le;
        float *b;
        int att, rn, fine, vol;
        if (ratio < 1) ratio = dmax(ratio, floorHz / dmax(x->rate, 1));
        ratio = dmin(ratio, 1.0);
        b = Resample(x->d, alen[k], ratio, &bn);
        rate = dmax(1000, iround(x->rate * bn / dmax(alen[k], 1)));
        ls = iround((double)x->ls * bn / dmax(alen[k], 1));
        le = iround((double)x->le * bn / dmax(alen[k], 1));
        if (!lp[k] && bn > per) {                     /* cut with a fade */
            ULONG fade;
            bn = per;
            fade = bn < 256 ? bn : 256;
            for (i = 0; i < fade; i++) b[bn - fade + i] *= (float)(fade > 1 ? 1.0 - (double)i / (fade - 1) : 0);
        }
        if (lp[k]) {
            if (le > (LONG)bn - 1) le = (LONG)bn - 1;
            if (ls > le - 1) ls = le - 1;
            if (ls < 0) ls = 0;
            b[le] = b[ls];                            /* interpolation guard: loop start after the end */
            qn = le + 1;
        } else {
            b[bn] = 0;
            qn = bn + 1;
        }
        for (i = 0; i < qn; i++) if (xabs(b[i]) > peak) peak = xabs(b[i]);
        if (peak <= 0) peak = 1;
        att = peak < 1 ? clampi(iround(-20 * xlog10(peak) / 0.375), 0, 255) : 0;
        while (blob.n % 32) BufAdd(&blob, 0, 1);
        h->DataOffset = blob.n;
        for (i = 0; i < qn; i++) {
            signed char q = (signed char)clampi(iround(b[i] / peak * 127), -128, 127);
            BufAdd(&blob, &q, 1);
        }
        MemFree(b);
        h->Length = qn - 1;
        h->LoopStart = lp[k] ? ls : 0;
        h->LoopEnd = lp[k] ? le : 0;
        h->Rate = (USHORT)(rate > 65535 ? 65535 : rate);
        rn = (int)xfloor(x->root + 0.5);
        fine = clampi(iround((x->root - rn) * -100), -100, 100);
        h->RootNote = (UCHAR)clampi(rn, 0, 127);
        h->Fine = (CHAR)fine;
        h->LowNote = (UCHAR)clampi(klo[k], 0, 127);
        h->HighNote = (UCHAR)clampi(khi[k], 0, 127);
        h->Mode = (UCHAR)((lp[k] ? GBS_LOOP : 0) | (lp[k] && x->bidi ? GBS_BIDI : 0) |
                          (drum && x->fixed ? GBS_FIXED : 0) | (drum && !lp[k] ? GBS_ONESHOT : 0));
        vol = att + x->vol;
        h->Volume = (UCHAR)clampi(vol, 0, 255);
        h->Pan = (CHAR)x->pan;
        h->Attack = (UCHAR)CodeMs(x->atk);
        h->Decay = (UCHAR)CodeMs(x->dcy);
        h->Release = (UCHAR)CodeMs(x->rel);
        h->Sustain = (UCHAR)clampi(x->sus, 0, 255);
    }
    while (blob.n % 32) BufAdd(&blob, 0, 1);
    hd.NumSamples = (USHORT)m; hd.Flags = 0; hd.DataSize = blob.n;
    BufAdd(rec, &hd, sizeof(hd));
    BufAdd(rec, hs, m * sizeof(GB_SAMPLE));
    BufAdd(rec, blob.p, blob.n);
    BufFree(&blob);
}

/* an instrument larger than o->cap (looped samples are not cut, and keep 8 kHz) is made
   again at a lower rate, down to 4 kHz, so that it fits the card */
static void Convert(const SSRC *s, int n, BOOL drum, const GOPT *o, BUF *rec)
{
    ULONG cap = drum ? o->cap / 2 : o->cap, start = rec->n;
    double fl = 8000;
    for (;;) {
        ConvertOnce(s, n, drum, o, fl, rec);
        if (rec->n - start <= cap || fl <= 4000) return;
        fl = dmax(4000, fl * cap / (rec->n - start) * 0.95);
        rec->n = start;
    }
}

static void FreeSrc(SSRC *s, int n) { int i; for (i = 0; i < n; i++) { MemFree(s[i].d); s[i].d = 0; } }

/* missing programs: the nearest one of the same General MIDI family (one filled in
   before counts too), else piano */
static void FillMissing(void)
{
    int n, d;
    for (n = 0; n < 128; n++) {
        int fam = n / 8 * 8, best = -1;
        if (g_Rec[n].n || g_Alias[n] >= 0) continue;
        for (d = 1; d < 8 && best < 0; d++) {
            if (n - d >= fam && (g_Rec[n - d].n || g_Alias[n - d] >= 0)) best = n - d;
            else if (n + d < fam + 8 && (g_Rec[n + d].n || g_Alias[n + d] >= 0)) best = n + d;
        }
        if (best >= 0 && !g_Rec[best].n) best = g_Alias[best];
        if (best < 0 && g_Rec[0].n) best = 0;
        g_Alias[n] = best;
    }
}

static void WriteGusBank(const WCHAR *out, const char *name, ULONG sizeKB)
{
    BUF b = { 0 };
    GB_HEADER h;
    GB_DIR dir[GB_INSTS];
    ULONG pos = sizeof(GB_HEADER) + sizeof(dir), big = 0;
    int n, progs = 0, drums = 0, k;
    memset(&h, 0, sizeof(h));
    memset(dir, 0, sizeof(dir));
    memcpy(h.Magic, GB_MAGIC, 8);
    h.Instruments = GB_INSTS;
    h.DirOffset = sizeof(GB_HEADER);
    for (k = 0; k < 11 && name[k]; k++) h.Name[k] = name[k];
    for (n = 0; n < GB_INSTS; n++)
        if (g_Rec[n].n) { dir[n].Offset = pos; dir[n].Size = g_Rec[n].n; pos += g_Rec[n].n; if (g_Rec[n].n > big) big = g_Rec[n].n; }
    for (n = 0; n < GB_INSTS; n++)
        if (!g_Rec[n].n && g_Alias[n] >= 0) dir[n] = dir[g_Alias[n]];
    BufAdd(&b, &h, sizeof(h));
    BufAdd(&b, dir, sizeof(dir));
    for (n = 0; n < GB_INSTS; n++) if (g_Rec[n].n) BufAdd(&b, g_Rec[n].p, g_Rec[n].n);
    WriteOut(out, b.p, b.n);
    for (n = 0; n < GB_INSTS; n++) if (dir[n].Offset) { if (n < 128) progs++; else drums++; }
    if (g_Dots % 64) u_out("\r\n", 2);
    u_printf("%s: %u bytes, %d programs, %d drum notes; for a GUS with %u KB (largest instrument %u KB)\r\n",
             A(out), (unsigned)b.n, progs, drums, (unsigned)sizeKB, (unsigned)(big + 1023) / 1024);
    BufFree(&b);
}

/* ------------------------------------------------------------------ */
/* Gravis .PAT patches with a Timidity .cfg or an ULTRASND.INI         */
/* ------------------------------------------------------------------ */
typedef struct { char name[128]; double amp; int pan; BOOL set; } PENT;
typedef struct { PENT *cur, *progs, *drums; char dir[MAX_PATH]; BOOL ini; } CFGCTX;

static void CfgLine(char **w, int n, int ln, void *ctx)
{
    CFGCTX *c = ctx;
    int num, i, ok;
    char *name;
    (void)ln;
    if (w[0][0] == '[') {                              /* ULTRASND.INI sections */
        char sec[64];
        int k = 0;
        for (i = 0; i < n && k < 60; i++) { const char *p = w[i]; while (*p && k < 60) sec[k++] = (char)(*p++ | 32); }
        sec[k] = 0;
        c->cur = 0;
        for (i = 0; sec[i]; i++) {
            if (!memcmp(sec + i, "melodic", 7)) { c->cur = c->progs; break; }
            if (!memcmp(sec + i, "drum", 4)) { c->cur = c->drums; break; }
        }
        c->ini = TRUE;
        return;
    }
    if (StrEq(w[0], "dir")) { if (n > 1 && !c->dir[0]) StrCpyN(c->dir, w[1], MAX_PATH); return; }
    if (StrEq(w[0], "bank")) { c->cur = n > 1 && StrEq(w[1], "0") ? c->progs : 0; return; }
    if (StrEq(w[0], "drumset")) { c->cur = n > 1 && StrEq(w[1], "0") ? c->drums : 0; return; }
    /* "0=acpiano" */
    for (name = w[0]; *name && *name != '='; name++) ;
    if (*name == '=') {
        *name++ = 0;
        num = AtoI(w[0], &ok);
        if (!ok || !*name) return;
        if (!c->cur && !c->ini) c->cur = c->progs;
        if (!c->cur || num < 0 || num > 127) return;
        StrCpyN(c->cur[num].name, name, 120);
        c->cur[num].amp = 100; c->cur[num].pan = -999; c->cur[num].set = TRUE;
        return;
    }
    num = AtoI(w[0], &ok);
    if (!ok) return;
    if (!c->cur && !c->ini) c->cur = c->progs;         /* a plain "<n> name" list */
    if (!c->cur || n < 2 || num < 0 || num > 127) return;
    StrCpyN(c->cur[num].name, w[1], 120);
    c->cur[num].amp = 100; c->cur[num].pan = -999; c->cur[num].set = TRUE;
    for (i = 2; i < n; i++) {
        if (!memcmp(w[i], "amp=", 4)) c->cur[num].amp = AtoI(w[i] + 4, 0);
        else if (!memcmp(w[i], "pan=", 4)) {
            const char *v = w[i] + 4;
            c->cur[num].pan = StrEq(v, "center") ? 0 : StrEq(v, "left") ? -64 : StrEq(v, "right") ? 63 : AtoI(v, 0) - 64;
        }
    }
}

static double NoteOf(double mhz) { return mhz <= 0 ? 60 : 69 + 12 * xlog2(mhz / 1000.0 / 440.0); }

/* GUS envelope stage time: 8-bit offsets frm -> to at ramp rate byte */
static double RampMs(int rate, int frm, int to)
{
    int inc = rate & 63, s = rate >> 6, d = to > frm ? to - frm : frm - to;
    double frames;
    if (!inc) return 2000.0;
    frames = d * 16.0 * (s == 0 ? 1 : s == 1 ? 8 : s == 2 ? 64 : 512) / inc;
    return dmax(1.0, frames / 44.1);
}

static int ReadPat(const WCHAR *path, BOOL drum, double amp, int panOpt, SSRC *out, int max)
{
    MAP m;
    DWORD off;
    int ns, i, cnt = 0;
    if (!MapIn(&m, path)) return -1;
    if (m.n < 239 || memcmp(m.p, "GF1PATCH", 8)) { MapOut(&m); return -2; }
    ns = m.p[192 + 6];
    off = 239;
    for (i = 0; i < ns && cnt < max; i++) {
        const BYTE *h = m.p + off, *e, *o, *raw;
        DWORD size, ls, le, rate, lo, hi, root, k, n;
        int bal, modes;
        SSRC *s = &out[cnt];
        if (off + 96 > m.n) break;
        off += 96;
        size = U32(h + 8); ls = U32(h + 12); le = U32(h + 16);
        rate = U16(h + 20); lo = U32(h + 22); hi = U32(h + 26); root = U32(h + 30);
        bal = h[36]; e = h + 37; o = h + 43; modes = h[55];
        if (size > m.n - off) size = m.n - off;
        raw = m.p + off;
        off += size;
        memset(s, 0, sizeof(*s));
        if (modes & 1) {
            n = size / 2;
            s->d = Mem((n + 1) * sizeof(float));
            for (k = 0; k < n; k++)
                s->d[k] = (float)(((modes & 2) ? (int)U16(raw + 2 * k) - 32768 : S16(raw + 2 * k)) / 32768.0);
            ls /= 2; le /= 2;
        } else {
            n = size;
            s->d = Mem((n + 1) * sizeof(float));
            for (k = 0; k < n; k++)
                s->d[k] = (float)(((modes & 2) ? (int)raw[k] - 128 : (signed char)raw[k]) / 128.0);
        }
        if (modes & 16)                               /* backward */
            for (k = 0; k < n / 2; k++) { float t = s->d[k]; s->d[k] = s->d[n - 1 - k]; s->d[n - 1 - k] = t; }
        s->len = n; s->ls = ls; s->le = le;
        s->loop = (modes & 4) != 0; s->bidi = (modes & 8) != 0;
        s->rate = rate;
        s->root = NoteOf(root);
        s->center = s->root;
        s->lo = lo ? clampi((int)xceil(NoteOf(lo) - 0.01), 0, 127) : 0;
        s->hi = hi ? clampi((int)xfloor(NoteOf(hi) + 0.01), 0, 127) : 127;
        s->atk = RampMs(e[0], 0, o[0]);
        if (modes & 32) {
            /* sustain at offset 2 while the key is down, stages 3 - 5 after it */
            s->dcy = RampMs(e[1], o[0], o[1]) + RampMs(e[2], o[1], o[2]);
            s->rel = RampMs(e[3], o[2], o[3]) + RampMs(e[4], o[3], o[4]) + RampMs(e[5], o[4], o[5]);
            s->sus = o[0] > o[2] ? o[0] - o[2] : 0;
        } else {
            /* no sustain: the envelope runs through all stages while the key is down */
            for (k = 1; k < 6; k++) s->dcy += RampMs(e[k], o[k - 1], o[k]);
            s->rel = o[2] > o[5] ? RampMs(e[3], o[2], o[5]) : 60.0;
            s->sus = o[0] > o[5] ? o[0] - o[5] : 0;
        }
        s->vol = amp > 0 ? iround(-20 * xlog10(amp / 100.0) / 0.375) : 255;
        if (panOpt != -999) s->pan = panOpt;
        else s->pan = !drum || bal != 7 ? bal * 127 / 15 - 64 : -128;
        s->fixed = drum;
        cnt++;
    }
    MapOut(&m);
    return cnt;
}

static void PathFromCfg(const char *dir, const char *name, WCHAR *out)
{
    char p[MAX_PATH * 2];
    int i, n = 0;
    BOOL abs = name[0] == '/' || name[0] == '\\' || (name[0] && name[1] == ':');
    if (!abs && dir[0]) { StrCpyN(p, dir, MAX_PATH); n = u_strlen(p); if (n && p[n - 1] != '\\' && p[n - 1] != '/') p[n++] = '\\'; }
    StrCpyN(p + n, name, MAX_PATH);
    n = u_strlen(p);
    /* a name without an extension is a .pat */
    for (i = n - 1; i >= 0 && p[i] != '.' && p[i] != '/' && p[i] != '\\'; i--) ;
    if (i < 0 || p[i] != '.') lstrcpyA(p + n, ".pat");
    for (i = 0; p[i]; i++) if (p[i] == '/') p[i] = '\\';
    if (!MultiByteToWideChar(CP_ACP, 0, p, -1, out, MAX_PATH)) out[0] = 0;
}

static void GusFromCfg(const WCHAR *cfg, const WCHAR *dirOpt, const GOPT *o)
{
    static PENT progs[128], drums[128];
    static SSRC src[64];
    CFGCTX c;
    MAP m;
    WCHAR wdir[MAX_PATH], path[MAX_PATH];
    char dir[MAX_PATH * 2];
    int n;
    memset(&c, 0, sizeof(c));
    c.progs = progs; c.drums = drums;
    if (!MapIn(&m, cfg)) Die("cannot read %s", A(cfg));
    if (dirOpt) WideCharToMultiByte(CP_ACP, 0, dirOpt, -1, c.dir, MAX_PATH, 0, 0);
    ForLines(&m, CfgLine, &c);
    MapOut(&m);
    /* the directory: /dir, else the cfg's "dir", relative to the cfg's folder */
    MultiByteToWideChar(CP_ACP, 0, c.dir, -1, wdir, MAX_PATH);
    if (!(wdir[0] == '\\' || wdir[0] == '/' || (wdir[0] && wdir[1] == ':'))) {
        WCHAR t[MAX_PATH];
        const WCHAR *b = BaseName(cfg);
        int k = (int)(b - cfg);
        memcpy(t, cfg, k * 2); t[k] = 0;
        u_wcscat(t, wdir);
        u_wcscpy(wdir, t);
    }
    WideCharToMultiByte(CP_ACP, 0, wdir, -1, dir, sizeof(dir), 0, 0);
    for (n = 0; n < 256; n++) {
        PENT *e = n < 128 ? &progs[n] : &drums[n - 128];
        int k;
        if (!e->set) continue;
        PathFromCfg(dir, e->name, path);
        k = ReadPat(path, n >= 128, e->amp, e->pan, src, 64);
        if (k == -1) { u_printf("\r\nmissing %s\r\n", A(path)); continue; }
        if (k == -2) { u_printf("\r\nnot a GF1 patch: %s\r\n", A(path)); continue; }
        if (k > 0) Convert(src, k, n >= 128, o, &g_Rec[n]);
        FreeSrc(src, k);
        Dot();
    }
}

/* ------------------------------------------------------------------ */
/* SoundFont 2 and DLS: regions                                        */
/* ------------------------------------------------------------------ */
typedef struct {
    const BYTE *pcm; int bits, step;      /* 16: signed LE, 8: unsigned; bytes per frame */
    ULONG len;
    LONG ls, le; BOOL loop;
    double rate;
    int rootkey; double tune;             /* cents */
    int scale;                            /* cents per key */
    int klo, khi, vlo, vhi;
    double attdb;                         /* dB quieter */
    int pan10;                            /* -500 .. 500 (0.1 %) */
    BOOL stereo, right;
    double atk, dcy, susdb, rel;          /* ms, ms to the sustain level, dB below the peak, ms */
} RGN;

#define MAXRGN 512
static RGN g_Rgn[MAXRGN];
static int g_NRgn;

static double TcMs(double tc)
{
    if (tc < -12000) tc = -12000;
    if (tc > 8000) tc = 8000;
    return 1000 * xexp2(tc / 1200);
}

/* the regions for velocity 100 (all, if none has it) on key (-1: all keys), without
   the right half of a stereo pair whose left half (or a mono sample) plays too */
static int Choose(int key, int *sel)
{
    int i, j, m = 0, with100 = 0;
    for (i = 0; i < g_NRgn; i++) if (g_Rgn[i].vlo <= 100 && g_Rgn[i].vhi >= 100) with100++;
    for (i = 0; i < g_NRgn; i++) {
        const RGN *r = &g_Rgn[i];
        if (with100 && !(r->vlo <= 100 && r->vhi >= 100)) continue;
        if (key >= 0 && !(r->klo <= key && r->khi >= key)) continue;
        if (r->right) {
            for (j = 0; j < g_NRgn; j++) {
                const RGN *q = &g_Rgn[j];
                if (j == i || q->right || (with100 && !(q->vlo <= 100 && q->vhi >= 100))) continue;
                if (q->klo <= r->khi && q->khi >= r->klo) break;
            }
            if (j < g_NRgn) continue;
        }
        /* a layer on the same keys as one already taken */
        for (j = 0; j < m; j++) if (g_Rgn[sel[j]].klo == r->klo && g_Rgn[sel[j]].khi == r->khi) break;
        if (j < m) continue;
        sel[m++] = i;
        if (m == 256) break;
    }
    return m;
}

static void RgnToSrc(const RGN *r, int drumKey, SSRC *s)
{
    ULONG k;
    memset(s, 0, sizeof(*s));
    s->d = Mem((r->len + 1) * sizeof(float));
    for (k = 0; k < r->len; k++) {
        const BYTE *p = r->pcm + k * r->step;
        s->d[k] = (float)(r->bits == 16 ? S16(p) / 32768.0 : ((int)p[0] - 128) / 128.0);
    }
    s->len = r->len;
    s->loop = r->loop;
    s->ls = r->loop ? r->ls : 0; s->le = r->loop ? r->le : 0;
    s->rate = r->rate;
    if (drumKey < 0) {
        s->root = r->rootkey - r->tune / 100.0;
        s->lo = r->klo; s->hi = r->khi;
        s->center = (r->klo + r->khi) / 2.0;
    } else {
        /* the drum note plays the sample at the pitch the region gives that key */
        double c = (double)(drumKey - r->rootkey) * r->scale + r->tune;
        s->root = drumKey - c / 100.0;
        s->lo = 0; s->hi = 127; s->center = drumKey;
    }
    s->vol = iround(r->attdb / 0.375);
    s->pan = r->stereo || (r->pan10 > -50 && r->pan10 < 50) ? -128 : clampi(r->pan10 * 64 / 500, -64, 63);
    s->atk = r->atk; s->dcy = r->dcy; s->rel = r->rel;
    s->sus = clampi(iround(r->susdb / 0.375), 0, 255);
}

/* the instruments of the regions collected: program n (0 - 127) or the drum kit (128) */
static void RegionsToBank(int n, const GOPT *o)
{
    static int sel[256];
    static SSRC src[256];
    int m, i, key;
    if (!g_NRgn) return;
    if (n < 128) {
        m = Choose(-1, sel);
        for (i = 0; i < m; i++) RgnToSrc(&g_Rgn[sel[i]], -1, &src[i]);
        if (m) Convert(src, m, FALSE, o, &g_Rec[n]);
        FreeSrc(src, m);
        Dot();
        return;
    }
    for (key = 0; key < 128; key++) {
        if (!Choose(key, sel)) continue;
        RgnToSrc(&g_Rgn[sel[0]], key, &src[0]);
        Convert(src, 1, TRUE, o, &g_Rec[128 + key]);
        FreeSrc(src, 1);
        if (key % 4 == 0) Dot();
    }
}

/* RIFF: the sub-chunk id (for "LIST": with the list type) in p[0..n) */
static BOOL Chunk(const BYTE *p, DWORD n, const char *id, const char *type, const BYTE **out, DWORD *outn)
{
    DWORD off = 0;
    while (off + 8 <= n) {
        DWORD len = U32(p + off + 4), d = off + 8;
        if (len > n - d) len = n - d;
        if (!memcmp(p + off, id, 4) && (!type || (len >= 4 && !memcmp(p + d, type, 4)))) {
            *out = p + d + (type ? 4 : 0);
            *outn = len - (type ? 4 : 0);
            return TRUE;
        }
        off = d + len + (len & 1);
    }
    return FALSE;
}

/* ---- SoundFont 2 */
typedef struct { short v[64]; BYTE set[64]; } GENS;
typedef struct {
    const BYTE *phdr, *pbag, *pgen, *inst, *ibag, *igen, *shdr, *smpl;
    DWORD nphdr, npbag, npgen, ninst, nibag, nigen, nshdr, nsmpl;
} SF2;

static void Gens(const BYTE *gen, DWORD ngen, DWORD from, DWORD to, GENS *g)
{
    DWORD i;
    for (i = from; i < to && i < ngen; i++) {
        DWORD op = U16(gen + i * 4);
        if (op < 64) { g->v[op] = (short)U16(gen + i * 4 + 2); g->set[op] = 1; }
    }
}
static void GenMerge(GENS *d, const GENS *s)
{
    int i;
    for (i = 0; i < 64; i++) if (s->set[i]) { d->v[i] = s->v[i]; d->set[i] = 1; }
}
static int RangeLo(const GENS *g, int op) { return g->set[op] ? (g->v[op] & 0xFF) : 0; }
static int RangeHi(const GENS *g, int op) { return g->set[op] ? ((g->v[op] >> 8) & 0xFF) : 127; }

static void Sf2Regions(const SF2 *f, DWORD p)
{
    static const int add[] = { 17, 33, 34, 35, 36, 37, 38, 48, 51, 52, 56 };
    DWORD pb0, pb1, z;
    GENS pglob;
    g_NRgn = 0;
    if (p + 1 >= f->nphdr) return;
    pb0 = U16(f->phdr + p * 38 + 24); pb1 = U16(f->phdr + (p + 1) * 38 + 24);
    memset(&pglob, 0, sizeof(pglob));
    for (z = pb0; z < pb1 && z + 1 < f->npbag; z++) {
        GENS pz, t;
        DWORD in, ib0, ib1, y;
        GENS iglob;
        memset(&t, 0, sizeof(t));
        Gens(f->pgen, f->npgen, U16(f->pbag + z * 4), U16(f->pbag + (z + 1) * 4), &t);
        if (!t.set[41]) { if (z == pb0) pglob = t; continue; }
        pz = pglob; GenMerge(&pz, &t);
        in = (USHORT)pz.v[41];
        if (in + 1 >= f->ninst) continue;
        ib0 = U16(f->inst + in * 22 + 20); ib1 = U16(f->inst + (in + 1) * 22 + 20);
        memset(&iglob, 0, sizeof(iglob));
        for (y = ib0; y < ib1 && y + 1 < f->nibag; y++) {
            GENS iz, it;
            const BYTE *sh;
            DWORD sid, type, start, end, k;
            LONG sl, el;
            RGN *r;
            int klo, khi, vlo, vhi;
            memset(&it, 0, sizeof(it));
            Gens(f->igen, f->nigen, U16(f->ibag + y * 4), U16(f->ibag + (y + 1) * 4), &it);
            if (!it.set[53]) { if (y == ib0) iglob = it; continue; }
            memset(&iz, 0, sizeof(iz));
            iz.v[33] = iz.v[34] = iz.v[35] = iz.v[36] = iz.v[38] = -12000;
            iz.v[56] = 100; iz.v[58] = -1;
            GenMerge(&iz, &iglob); GenMerge(&iz, &it);
            klo = RangeLo(&iz, 43); khi = RangeHi(&iz, 43);
            if (RangeLo(&pz, 43) > klo) klo = RangeLo(&pz, 43);
            if (RangeHi(&pz, 43) < khi) khi = RangeHi(&pz, 43);
            vlo = RangeLo(&iz, 44); vhi = RangeHi(&iz, 44);
            if (RangeLo(&pz, 44) > vlo) vlo = RangeLo(&pz, 44);
            if (RangeHi(&pz, 44) < vhi) vhi = RangeHi(&pz, 44);
            if (klo > khi || vlo > vhi) continue;
            for (k = 0; k < sizeof(add) / sizeof(add[0]); k++)
                if (pz.set[add[k]]) iz.v[add[k]] = (short)(iz.v[add[k]] + pz.v[add[k]]);
            sid = (USHORT)iz.v[53];
            if (sid + 1 >= f->nshdr) continue;
            sh = f->shdr + sid * 46;
            type = U16(sh + 44);
            if (type & 0x8000) continue;                  /* ROM sample */
            start = U32(sh + 20) + iz.v[0] + iz.v[4] * 32768;
            end = U32(sh + 24) + iz.v[1] + iz.v[12] * 32768;
            sl = (LONG)(U32(sh + 28) + iz.v[2] + iz.v[45] * 32768);
            el = (LONG)(U32(sh + 32) + iz.v[3] + iz.v[50] * 32768);
            if (end > f->nsmpl) end = f->nsmpl;
            if (start >= end || end - start < 2 || !U32(sh + 36)) continue;
            if (g_NRgn >= MAXRGN) return;
            r = &g_Rgn[g_NRgn++];
            memset(r, 0, sizeof(*r));
            r->pcm = f->smpl + start * 2; r->bits = 16; r->step = 2;
            r->len = end - start;
            r->ls = sl - (LONG)start; r->le = el - (LONG)start;
            r->loop = (iz.v[54] & 1) && r->ls >= 0 && r->le > r->ls + 2 && (ULONG)r->le <= r->len;
            r->rate = U32(sh + 36);
            r->rootkey = iz.v[58] >= 0 && iz.v[58] <= 127 ? iz.v[58] : sh[40] <= 127 ? sh[40] : 60;
            r->tune = iz.v[51] * 100.0 + iz.v[52] + (signed char)sh[41];
            r->scale = iz.v[56];
            r->klo = klo; r->khi = khi; r->vlo = vlo; r->vhi = vhi;
            r->attdb = (iz.v[48] > 0 ? iz.v[48] : 0) * 0.04;      /* cB, with the EMU 0.4 factor */
            r->pan10 = iz.v[17];
            r->stereo = (type & 6) != 0; r->right = (type & 2) != 0;
            r->atk = TcMs(iz.v[34]);
            r->susdb = (iz.v[37] < 0 ? 0 : iz.v[37] > 1440 ? 1440 : iz.v[37]) / 10.0;
            r->dcy = TcMs(iz.v[35]) + TcMs(iz.v[36]) * dmin(r->susdb, 100) / 100;
            r->rel = TcMs(iz.v[38]);
        }
    }
}

static void GusFromSf2(const WCHAR *path, const GOPT *o)
{
    MAP m;
    SF2 f;
    const BYTE *body, *sdta, *pdta, *c;
    DWORD bn, sn, pn, cn, i;
    int prog, best[129];
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    if (m.n < 12 || memcmp(m.p, "RIFF", 4) || memcmp(m.p + 8, "sfbk", 4)) Die("%s: not a SoundFont 2 file", A(path));
    body = m.p + 12; bn = m.n - 12;
    memset(&f, 0, sizeof(f));
    if (!Chunk(body, bn, "LIST", "sdta", &sdta, &sn) || !Chunk(sdta, sn, "smpl", 0, &f.smpl, &f.nsmpl))
        Die("%s: no sample data", A(path));
    f.nsmpl /= 2;
    if (!Chunk(body, bn, "LIST", "pdta", &pdta, &pn)) Die("%s: no preset data", A(path));
#define SUB(id, p, n, sz) if (!Chunk(pdta, pn, id, 0, &c, &cn)) Die("%s: no %s chunk", A(path), id); p = c; n = cn / sz
    SUB("phdr", f.phdr, f.nphdr, 38); SUB("pbag", f.pbag, f.npbag, 4); SUB("pgen", f.pgen, f.npgen, 4);
    SUB("inst", f.inst, f.ninst, 22); SUB("ibag", f.ibag, f.nibag, 4); SUB("igen", f.igen, f.nigen, 4);
    SUB("shdr", f.shdr, f.nshdr, 46);
#undef SUB
    /* program n: bank 0, else the lowest bank below 128 that has it; drums: bank 128
       preset 0, else the first preset of bank 128 */
    for (prog = 0; prog < 129; prog++) best[prog] = -1;
    for (i = 0; i + 1 < f.nphdr; i++) {
        DWORD pr = U16(f.phdr + i * 38 + 20), bk = U16(f.phdr + i * 38 + 22);
        if (bk == 128) {
            if (best[128] < 0 || (pr == 0 && U16(f.phdr + best[128] * 38 + 20) != 0)) best[128] = i;
        } else if (bk < 128 && pr < 128) {
            if (best[pr] < 0 || bk < U16(f.phdr + best[pr] * 38 + 22)) best[pr] = i;
        }
    }
    for (prog = 0; prog < 129; prog++) {
        if (best[prog] < 0) continue;
        Sf2Regions(&f, best[prog]);
        RegionsToBank(prog, o);
    }
    MapOut(&m);
}

/* ---- DLS */
typedef struct { BOOL set[8]; double v[8]; } ART;   /* gain dB, pan, attack, decay, sustain, release, hold, pitch */
enum { A_GAIN, A_PAN, A_ATK, A_DCY, A_SUS, A_REL, A_HOLD, A_PITCH };

static void ArtChunk(const BYTE *p, DWORD n, ART *a)
{
    DWORD cb, cnt, i;
    if (n < 8) return;
    cb = U32(p); cnt = U32(p + 4);
    for (i = 0; i < cnt && cb + (i + 1) * 12 <= n; i++) {
        const BYTE *b = p + cb + i * 12;
        DWORD src = U16(b), ctl = U16(b + 2), dst = U16(b + 4);
        LONG sc = (LONG)U32(b + 8);
        double tc = sc == (LONG)0x80000000 ? -32768 : sc / 65536.0;
        int k = -1;
        if (src || ctl) continue;
        switch (dst) {
        case 0x0001: k = A_GAIN; break;
        case 0x0003: k = A_PITCH; break;
        case 0x0004: k = A_PAN; break;
        case 0x0206: k = A_ATK; break;
        case 0x0207: k = A_DCY; break;
        case 0x0209: k = A_REL; break;
        case 0x020A: k = A_SUS; break;
        case 0x020C: k = A_HOLD; break;
        }
        if (k < 0) continue;
        a->set[k] = TRUE;
        a->v[k] = k == A_GAIN ? sc / 655360.0 : tc;
    }
}
/* the articulation of a LIST: lart (art1) or lar2 (art2) */
static void ArtList(const BYTE *p, DWORD n, ART *a)
{
    const BYTE *l, *c; DWORD ln, cn;
    if (Chunk(p, n, "LIST", "lart", &l, &ln)) { if (Chunk(l, ln, "art1", 0, &c, &cn)) ArtChunk(c, cn, a); if (Chunk(l, ln, "art2", 0, &c, &cn)) ArtChunk(c, cn, a); }
    if (Chunk(p, n, "LIST", "lar2", &l, &ln)) { if (Chunk(l, ln, "art2", 0, &c, &cn)) ArtChunk(c, cn, a); if (Chunk(l, ln, "art1", 0, &c, &cn)) ArtChunk(c, cn, a); }
}

typedef struct { const BYTE *ptbl, *wvpl; DWORD nptbl, nwvpl; } DLS;

static void DlsRegion(const DLS *d, const BYTE *rg, DWORD rn, const ART *iart)
{
    const BYTE *h, *ws = 0, *wl, *wv, *fmt, *data, *wws;
    DWORD hn, wsn = 0, wln, wvn, fn, dn, wwsn, idx, off, cues;
    ART a = *iart;
    RGN *r;
    int bits, ch, step;
    if (!Chunk(rg, rn, "rgnh", 0, &h, &hn) || hn < 12 || !Chunk(rg, rn, "wlnk", 0, &wl, &wln) || wln < 12) return;
    Chunk(rg, rn, "wsmp", 0, &ws, &wsn);
    ArtList(rg, rn, &a);
    idx = U32(wl + 8);
    cues = d->nptbl >= 8 ? U32(d->ptbl + 4) : 0;
    if (idx >= cues || U32(d->ptbl) + (idx + 1) * 4 > d->nptbl) return;
    off = U32(d->ptbl + U32(d->ptbl) + idx * 4);
    if (off + 12 > d->nwvpl || memcmp(d->wvpl + off, "LIST", 4) || memcmp(d->wvpl + off + 8, "wave", 4)) return;
    wvn = U32(d->wvpl + off + 4);
    if (wvn < 4 || wvn - 4 > d->nwvpl - off - 12) wvn = d->nwvpl - off - 8;
    wv = d->wvpl + off + 12; wvn -= 4;
    if (!Chunk(wv, wvn, "fmt ", 0, &fmt, &fn) || fn < 16 || !Chunk(wv, wvn, "data", 0, &data, &dn)) return;
    if (U16(fmt) != 1) return;                         /* PCM only */
    ch = U16(fmt + 2); bits = U16(fmt + 14); step = U16(fmt + 12);
    if ((bits != 8 && bits != 16) || ch < 1 || step < ch * bits / 8 || !U32(fmt + 4)) return;
    if (!ws && Chunk(wv, wvn, "wsmp", 0, &wws, &wwsn)) { ws = wws; wsn = wwsn; }
    if (g_NRgn >= MAXRGN) return;
    r = &g_Rgn[g_NRgn];
    memset(r, 0, sizeof(*r));
    r->pcm = data; r->bits = bits; r->step = step;
    r->len = dn / step;
    if (r->len < 2) return;
    r->rate = U32(fmt + 4);
    r->klo = clampi(U16(h), 0, 127); r->khi = clampi(U16(h + 2), 0, 127);
    r->vlo = clampi(U16(h + 4), 0, 127); r->vhi = clampi(U16(h + 6), 0, 127);
    if (r->vlo == 0 && r->vhi == 0) r->vhi = 127;      /* DLS 1 files leave the velocity range 0 */
    if (r->klo > r->khi) return;
    r->rootkey = 60; r->scale = 100;
    if (ws && wsn >= 20) {
        DWORD cb = U32(ws);
        r->rootkey = clampi(U16(ws + 4), 0, 127);
        r->tune = S16(ws + 6);
        r->attdb = -(LONG)U32(ws + 8) / 655360.0;
        if (U32(ws + 16) && cb + 16 <= wsn) {
            const BYTE *lp = ws + cb;
            r->ls = (LONG)U32(lp + 8);
            r->le = r->ls + (LONG)U32(lp + 12);
            r->loop = r->ls >= 0 && r->le > r->ls + 2 && (ULONG)r->le <= r->len;
        }
    }
    if (a.set[A_PITCH]) r->tune += a.v[A_PITCH];
    if (a.set[A_GAIN]) r->attdb -= a.v[A_GAIN];
    r->pan10 = a.set[A_PAN] ? (int)a.v[A_PAN] : 0;
    r->right = U32(wl + 4) == 2;
    r->stereo = (U16(wl) & 2) != 0 || r->right;
    r->atk = a.set[A_ATK] ? TcMs(a.v[A_ATK]) : 1;
    {
        double sus = a.set[A_SUS] ? a.v[A_SUS] : 1000;       /* 0.1 % */
        double hold = a.set[A_HOLD] ? TcMs(a.v[A_HOLD]) : 0;
        double dfull = a.set[A_DCY] ? TcMs(a.v[A_DCY]) : 1;
        r->susdb = sus <= 0 ? 96 : sus >= 1000 ? 0 : -20 * xlog10(sus / 1000);
        r->dcy = hold + dfull * dmin(r->susdb, 96) / 96;
    }
    r->rel = a.set[A_REL] ? TcMs(a.v[A_REL]) : 1;
    g_NRgn++;
}

static void DlsInstrument(const DLS *d, const BYTE *in, DWORD n)
{
    const BYTE *lr, *c;
    DWORD ln, off = 0;
    ART a;
    memset(&a, 0, sizeof(a));
    g_NRgn = 0;
    ArtList(in, n, &a);
    if (!Chunk(in, n, "LIST", "lrgn", &lr, &ln)) return;
    while (off + 12 <= ln) {
        DWORD len = U32(lr + off + 4), dd = off + 8;
        if (len > ln - dd) len = ln - dd;
        c = lr + dd;
        if (!memcmp(lr + off, "LIST", 4) && len >= 4 && (!memcmp(c, "rgn ", 4) || !memcmp(c, "rgn2", 4)))
            DlsRegion(d, c + 4, len - 4, &a);
        off = dd + len + (len & 1);
    }
}

static void GusFromDls(const WCHAR *path, const GOPT *o)
{
    MAP m;
    DLS d;
    const BYTE *body, *lins, *ins[129];
    DWORD bn, ln, off, insn[129], bank[129];
    int prog;
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    if (m.n < 12 || memcmp(m.p, "RIFF", 4) || memcmp(m.p + 8, "DLS ", 4)) Die("%s: not a DLS file", A(path));
    body = m.p + 12; bn = m.n - 12;
    memset(&d, 0, sizeof(d));
    if (!Chunk(body, bn, "LIST", "lins", &lins, &ln)) Die("%s: no instruments", A(path));
    if (!Chunk(body, bn, "ptbl", 0, &d.ptbl, &d.nptbl)) Die("%s: no pool table", A(path));
    if (!Chunk(body, bn, "LIST", "wvpl", &d.wvpl, &d.nwvpl)) Die("%s: no wave pool", A(path));
    for (prog = 0; prog < 129; prog++) { ins[prog] = 0; bank[prog] = ~0UL; }
    /* program n: bank 0, else the lowest bank; drums: program 0, else the first kit */
    for (off = 0; off + 12 <= ln;) {
        DWORD len = U32(lins + off + 4), dd = off + 8;
        const BYTE *c = lins + dd, *h;
        DWORD hn;
        if (len > ln - dd) len = ln - dd;
        if (!memcmp(lins + off, "LIST", 4) && len >= 4 && !memcmp(c, "ins ", 4) &&
            Chunk(c + 4, len - 4, "insh", 0, &h, &hn) && hn >= 12) {
            DWORD b = U32(h + 4), p = U32(h + 8) & 127, bk = ((b >> 8) & 127) * 128 + (b & 127);
            if (b & 0x80000000UL) {
                if (!ins[128] || (p == 0 && bank[128] != 0)) { ins[128] = c + 4; insn[128] = len - 4; bank[128] = p; }
            } else if (!ins[p] || bk < bank[p]) { ins[p] = c + 4; insn[p] = len - 4; bank[p] = bk; }
        }
        off = dd + len + (len & 1);
    }
    for (prog = 0; prog < 129; prog++) {
        if (!ins[prog]) continue;
        DlsInstrument(&d, ins[prog], insn[prog]);
        RegionsToBank(prog, o);
    }
    MapOut(&m);
}

/* ------------------------------------------------------------------ */
/* the GUS of the running driver                                       */
/* ------------------------------------------------------------------ */
static ULONG DetectGusKB(void)
{
    UINT n;
    for (n = 0; n < 8; n++) {
        WCHAR name[32];
        AUDIONT_INFO in;
        DWORD got = 0;
        HANDLE h;
        wsprintfW(name, L"\\\\.\\AudioNT%u", n);
        h = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
        if (h == INVALID_HANDLE_VALUE) break;
        memset(&in, 0, sizeof(in));
        if (DeviceIoControl(h, IOCTL_AUDIONT_GET_INFO, 0, 0, &in, sizeof(in), &got, 0) &&
            got >= sizeof(in) && in.HwType == AT_HW_LEGACY + 2 && in.MemoryKB) {
            CloseHandle(h);
            return in.MemoryKB;
        }
        CloseHandle(h);
    }
    return 0;
}

static int GusMain(int argc, WCHAR **argv)
{
    const WCHAR *out = 0, *src = 0, *dir = 0, *v;
    char name[16];
    GOPT o;
    ULONG size = 0, kb = 0, rate = 0, samples = 0, usable;
    int i;
    name[0] = 0;
    for (i = 0; i < argc; i++) {
        const WCHAR *a = argv[i];
        if ((v = Opt(a, L"size")) && *v) size = WNum(v);
        else if ((v = Opt(a, L"kb")) && *v) kb = WNum(v);
        else if ((v = Opt(a, L"rate")) && *v) rate = WNum(v);
        else if ((v = Opt(a, L"samples")) && *v) samples = WNum(v);
        else if ((v = Opt(a, L"dir")) && *v) dir = v;
        else if ((v = Opt(a, L"name")) && *v) { int k; for (k = 0; k < 11 && v[k]; k++) name[k] = (char)v[k]; name[k] = 0; }
        else if (*a == '/' || (*a == '-' && a[1])) Die("unknown option %s", A(a));
        else if (!out) out = a;
        else if (!src) src = a;
        else Die("one source only: %s", A(a));
    }
    if (!out || !src) Die("audbank gus OUT.BIN SOURCE.SF2|.DLS|.CFG|.INI [/size=KB] ...  (audbank /? for help)");
    if (!size) {
        size = DetectGusKB();
        if (size) u_printf("GUS with %u KB found\r\n", (unsigned)size);
        else { size = 1024; u_printf("no GUS found: the bank is for a GUS with 1024 KB (/size= sets it)\r\n"); }
    }
    if (size < 64) size = 64;
    if (size > 16384) size = 16384;
    usable = size - 32;                                 /* the wave out ring takes 32 KB */
    o.kb = usable / 24;
    if (o.kb < 4) o.kb = 4;
    o.samples = o.kb >= 32 ? 6 : o.kb >= 16 ? 4 : 3;
    o.rate = o.kb >= 24 ? 22050 : 16000;
    if (kb) o.kb = kb < usable ? kb : usable;
    if (samples) o.samples = samples > 64 ? 64 : samples;
    if (rate) o.rate = rate < 4000 ? 4000 : rate > 48000 ? 48000 : rate;
    o.cap = usable * 1024 / 4;
    if (o.cap < o.kb * 1024) o.cap = o.kb * 1024;
    if (!name[0]) NameFrom(src, name);
    for (i = 0; i < GB_INSTS; i++) g_Alias[i] = -1;
    u_printf("%s: up to %u KB per instrument, %u samples, %u Hz\r\n", A(src), (unsigned)o.kb, (unsigned)o.samples, (unsigned)o.rate);
    if (ExtIs(src, L".sf2")) GusFromSf2(src, &o);
    else if (ExtIs(src, L".dls")) GusFromDls(src, &o);
    else if (ExtIs(src, L".cfg") || ExtIs(src, L".ini")) GusFromCfg(src, dir, &o);
    else Die("%s: unknown format (.sf2 .dls .cfg .ini)", A(src));
    FillMissing();
    for (i = 0; i < GB_INSTS && !g_Rec[i].n; i++) ;
    if (i == GB_INSTS) Die("\r\n%s: no instrument converted", A(src));
    WriteGusBank(out, name, size);
    return 0;
}

/* ------------------------------------------------------------------ */
static int InfoMain(const WCHAR *path)
{
    MAP m;
    if (!MapIn(&m, path)) Die("cannot read %s", A(path));
    if (m.n >= sizeof(GB_HEADER) && !memcmp(m.p, GB_MAGIC, 8)) {
        const GB_HEADER *h = (const GB_HEADER *)m.p;
        DWORD n = h->Instruments, i, progs = 0, drums = 0, big = 0, total = 0, smp = 0;
        char nm[13];
        memcpy(nm, h->Name, 12); nm[12] = 0;
        if (h->DirOffset + n * sizeof(GB_DIR) > m.n) Die("%s: bad directory", A(path));
        for (i = 0; i < n; i++) {
            const GB_DIR *d = (const GB_DIR *)(m.p + h->DirOffset) + i;
            if (!d->Offset) continue;
            if (i < 128) progs++; else drums++;
            if (d->Offset + sizeof(GB_INST) <= m.n) {
                const GB_INST *in = (const GB_INST *)(m.p + d->Offset);
                if (in->DataSize > big) big = in->DataSize;
                smp += in->NumSamples;
            }
        }
        for (i = 0; i < n; i++) {
            const GB_DIR *d = (const GB_DIR *)(m.p + h->DirOffset) + i;
            DWORD k;
            for (k = 0; k < i; k++) if (((const GB_DIR *)(m.p + h->DirOffset))[k].Offset == d->Offset) break;
            if (d->Offset && k == i) total += d->Size;
        }
        u_printf("%s: GUS patch bank \"%s\", %u bytes\r\n%u programs, %u drum notes, %u samples, %u KB of sample data,"
                 " largest instrument %u KB\r\n", A(path), nm, (unsigned)m.n, (unsigned)progs, (unsigned)drums,
                 (unsigned)smp, (unsigned)(total / 1024), (unsigned)((big + 1023) / 1024));
    } else if (m.n >= 32 && !memcmp(m.p, FB_MAGIC, 8)) {
        DWORD count = U32(m.p + 8), size = U32(m.p + 12), i, progs = 0, drums = 0, four = 0, opl = 0;
        char nm[13];
        memcpy(nm, m.p + 20, 12); nm[12] = 0;
        for (i = 0; i < count && size >= 56 && 32 + (i + 1) * size <= m.n; i++) {
            const BYTE *r = m.p + 32 + i * size;
            if (!r[40]) continue;
            if (i < 128) progs++; else drums++;
            if (r[49]) four++;
            if (size >= FB_RECSIZE && r[56]) opl++;
        }
        u_printf("%s: FM instrument bank \"%s\", %u programs, %u drum notes, %u with 4 operators, %u with OPL registers\r\n",
                 A(path), nm, (unsigned)progs, (unsigned)drums, (unsigned)four, (unsigned)opl);
    } else Die("%s: not an AUDIONT bank", A(path));
    MapOut(&m);
    return 0;
}

static void Usage(void)
{
    static const char s[] =
        "AUDIONT Bank maker: instrument banks of the GUS wavetable and FM synthesizers\r\n\r\n"
        "audbank gus OUT.BIN SOURCE [/size=KB] [/kb=N] [/samples=N] [/rate=HZ] [/dir=DIR] [/name=NAME]\r\n"
        "    SOURCE: a SoundFont (.SF2), a DLS collection (.DLS), or Gravis patches (.PAT)\r\n"
        "    with a Timidity .CFG or an ULTRASND.INI style list (.INI; /dir: where the .PAT are)\r\n"
        "    /size: the GUS memory the bank is for, KB (default: the installed GUS, else 1024);\r\n"
        "    the samples are made smaller to fit. /kb, /samples, /rate: KB per instrument,\r\n"
        "    key-split samples per instrument, highest sample rate (default: from /size)\r\n"
        "audbank fm OUT.BIN IN [IN ...] [/text]\r\n"
        "    IN: .TXT (text bank), .BIN, .OP2, .WOPL, .IBK (/drums before it: drum notes),\r\n"
        "    FILE.SBI@N (program N, 128 + note for a drum); later inputs replace earlier\r\n"
        "    instruments; /text writes a text bank\r\n"
        "audbank fm /builtin OUT.TXT    the built-in FM instruments as a text bank\r\n"
        "audbank info FILE.BIN          what a bank holds\r\n\r\n"
        "The driver reads %SystemRoot%\\System32\\drivers\\audiont\\fw\\GUSBANK.BIN (GUSBANKS.BIN for a GUS\r\n"
        "with less than 1 MB) and FMBANK.BIN, or the files of the registry values GusBank and FmBank\r\n"
        "(AUDIONT Mixer: Settings), when a program next opens the MIDI device.\r\n";
    u_out(s, sizeof(s) - 1);
}

int main(void)
{
    int argc;
    WCHAR **argv = u_argv(&argc);
    g_Heap = GetProcessHeap();
    if (argc < 2 || Opt(argv[1], L"?") || Opt(argv[1], L"h") || Opt(argv[1], L"help")) { Usage(); return argc < 2; }
    if (!u_wcsicmp(argv[1], L"gus")) return GusMain(argc - 2, argv + 2);
    if (!u_wcsicmp(argv[1], L"fm")) return FmMain(argc - 2, argv + 2);
    if (!u_wcsicmp(argv[1], L"info") && argc > 2) return InfoMain(argv[2]);
    Usage();
    return 1;
}

void __stdcall WinMainCRTStartup(void) { ExitProcess(main()); }
