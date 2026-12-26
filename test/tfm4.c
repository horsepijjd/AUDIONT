/* host test of the FM instrument bank (FMBANK.BIN) and the 4-operator voices:
     gcc -m32 -fshort-wchar -O2 -Idrv -Iinc -o tfm4 test/tfm4.c drv/synth.c test/stub.c
     ./tfm4 BANK.BIN OUT.RAW PROG...    (48 kHz stereo 16-bit; PROG < 0: drum note -PROG)
   prints the peak and the strongest frequency of each note (A4 = 440 Hz) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include "audiont.h"
static const char *g_bank;
ULONG OsRegGetDword(const WCHAR *n, ULONG d) { return d; }
BOOLEAN OsRegGetString(const WCHAR *n, char *out, ULONG size) { snprintf(out, size, "%s", g_bank); return TRUE; }
ULONG OsReadFilePart(const char *rel, ULONG off, PVOID buf, ULONG len, ULONG *total)
{
    FILE *f = fopen(rel, "rb"); ULONG got;
    if (!f) return 0;
    fseek(f, 0, SEEK_END); if (total) *total = ftell(f);
    fseek(f, off, SEEK_SET); got = fread(buf, 1, len, f); fclose(f);
    return got;
}
void OsLog(ULONG l, const char *f, ...) { }
int OsSprintf(char *b, int s, const char *f, ...) { va_list ap; va_start(ap, f); vsnprintf(b, s, f, ap); va_end(ap); return strlen(b); }
void OsWcsCopyA(WCHAR *d, const char *s, ULONG m) { }
void EngineKick(CARD *c) { c->Playing = 1; }
void EngineProcess(CARD *c) { }
void EngineLock(CARD *c) { }
void EngineUnlock(CARD *c) { }
LONG CtrlGain(CARD *c, ULONG line, int r) { return 32768; }
ULONG CardNameFor(CARD *c, ULONG k, char *b, ULONG s) { b[0] = 0; return 0; }
BOOLEAN UsbMidiOut(CARD *c, const UCHAR *p, ULONG n) { return FALSE; }
void UsbMidiReset(CARD *c) { }
ULONG g_DebugLevel = 0;
static CARD card;
static LONG mix[128 * 2];
static short note[48000 * 2];
static void run(FILE *f, ULONG frames, short *keep)
{
    while (frames) {
        ULONG n = frames > 128 ? 128 : frames, i;
        memset(mix, 0, sizeof(mix));
        SynthRender(&card, mix, n);
        for (i = 0; i < n * 2; i++) {
            LONG v = mix[i]; short s;
            if (v > 32767) v = 32767; if (v < -32768) v = -32768;
            s = (short)v; fwrite(&s, 2, 1, f);
            if (keep) *keep++ = s;
        }
        card.WrittenFrames += n; card.PlayedFrames = card.WrittenFrames;
        frames -= n;
    }
}
static void msg(UCHAR a, UCHAR b, UCHAR c) { UCHAR m[3] = { a, b, c }; SynthMidiBytes(&card, m, (a & 0xF0) == 0xC0 ? 2 : 3); }
static void analyze(const char *what)
{
    /* peak and zero-crossing frequency of the left channel, 0.1 - 0.5 s */
    int i, peak = 0, cross = 0; double prev = 0;
    for (i = 4800; i < 24000; i++) {
        int v = note[i * 2];
        if (abs(v) > peak) peak = abs(v);
        if (prev < 0 && v >= 0) cross++;
        prev = v;
    }
    printf("%-12s peak %5d  ~%.0f Hz (zero crossings)\n", what, peak, cross / 0.4);
}
int main(int argc, char **argv)
{
    FILE *f;
    int i;
    char what[32];
    g_bank = argv[1];
    f = fopen(argv[2], "wb");
    SynthCreate(&card);
    SynthLoadBank(&card);
    card.LatencyFrames = 0;
    for (i = 3; i < argc; i++) {
        int prog = atoi(argv[i]);
        if (prog >= 0) {
            msg(0xC0, prog, 0); msg(0x90, 69, 100); run(f, 24000, note); msg(0x80, 69, 0); run(f, 9600, NULL);
            sprintf(what, "prog %d", prog);
        } else {
            msg(0x99, -prog, 110); run(f, 24000, note);
            sprintf(what, "drum %d", -prog);
        }
        analyze(what);
    }
    fclose(f);
    return 0;
}
