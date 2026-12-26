/*
 * AUDIONT - instrument bank file of the FM synthesizer (FMBANK.BIN)
 *
 * Replaces the built-in instruments (gmpatch.h) program by program: a program or
 * drum note the file does not have keeps the built-in sound.  The driver reads
 * %SystemRoot%\System32\drivers\audiont\fw\FMBANK.BIN (registry FmBank: another
 * file) when a program opens the MIDI device and no other program has it open, so
 * a new bank needs no restart.  tools/mkfmbank.py makes one from a text file
 * (tools/fmbank.txt is the built-in bank in that form), from OPL2 / OPL3 banks
 * (.SBI, .IBK, DMX .OP2, .WOPL) or from single instruments.
 *
 * Instruments have 2 or 4 operators.  4-operator algorithms (OPL3):
 *   FMA4_FMFM   1 -> 2 -> 3 -> 4
 *   FMA4_AMFM   1  +  2 -> 3 -> 4
 *   FMA4_FMAM   1 -> 2  +  3 -> 4
 *   FMA4_AMAM   1  +  2 -> 3  +  4
 *   FMA4_DOUBLE two 2-operator voices (1, 2 with Alg / Feedback; 3, 4 with Conn2 /
 *               Feedback2, detuned by Detune2 cents): DMX "double voice", pseudo 4-op
 * Registry FmFourOp = 0 plays only the first pair of every 4-operator instrument.
 *
 * File: little endian; FB_HEADER, then Count records of RecSize bytes (FB_REC, and with
 * RecSize 88 FB_OPL), record n = program n (0 - 127) or drum note n - 128 (the drum
 * channel).  The hardware OPL synthesizer (opl.c) reads the same files (registry
 * OplBank, default FW\OPLBANK.BIN).
 */
#ifndef AUDIONT_FMBANK_H
#define AUDIONT_FMBANK_H

#include "gmpatch.h"

#define FB_MAGIC   "AUDFM01"             /* 8 bytes with the terminating 0 */
#define FB_COUNT   256

enum { FMA4_NONE = 0, FMA4_FMFM, FMA4_AMFM, FMA4_FMAM, FMA4_AMAM, FMA4_DOUBLE };

typedef struct _FB_HEADER {              /* 32 bytes */
    char   Magic[8];
    ULONG  Count;                         /* records (256) */
    ULONG  RecSize;                       /* bytes per record (56 or more) */
    ULONG  Flags;
    char   Name[12];
} FB_HEADER;

/* an instrument: operators 1 and 2 are P.Mod / P.Car (with P.Alg 0 = FM, 1 = added,
   P.Feedback on operator 1); operators 3 and 4 are Op3 / Op4 */
typedef struct _PATCHX {
    PATCH  P;
    FMOP   Op3, Op4;
    UCHAR  Alg4;                          /* FMA4_xxx */
    UCHAR  Conn2;                         /* FMA4_DOUBLE: 0 = 3 modulates 4, 1 = added */
    UCHAR  Feedback2;                     /* FMA4_DOUBLE: feedback of operator 3 */
    CHAR   Detune2;                       /* FMA4_DOUBLE: cents of the second voice */
    UCHAR  FixedNote;                     /* drums: the note played (0 = the drum note) */
} PATCHX;

/* the record on disk: 4 x 10 operator bytes (FMOP order: Wave, Mult, Detune, Level,
   A, D, S, R, KeyScale, VelSens), then */
typedef struct _FB_REC {                 /* 56 bytes */
    UCHAR  Op[4][10];
    UCHAR  Present;                       /* 0 = keep the built-in instrument */
    UCHAR  Alg, Feedback, Vibrato, Tremolo, Layer;
    CHAR   Transpose;
    UCHAR  Noise, Flags;
    UCHAR  Alg4, Conn2, Feedback2;
    CHAR   Detune2;
    UCHAR  FixedNote;
    UCHAR  Pad[2];
} FB_REC;

/* records of 88 bytes (RecSize) go on with the instrument's OPL2 / OPL3 registers, for
   a hardware FM synthesizer (opl.c); a bank made from OPL patches (.SBI .IBK .OP2
   .WOPL) has them exactly, an instrument without them (OplMode 0) is converted from the
   operators above */
enum { FBO_NONE = 0, FBO_2OP, FBO_4OP, FBO_DOUBLE };
typedef struct _FB_OPL {                 /* 32 bytes, at offset 56 */
    UCHAR  OplMode;                       /* FBO_xxx: 2 operators, OPL3 4 operators (pair 1 ->
                                             pair 2), two 2-operator voices */
    UCHAR  OplReg[2][11];                 /* per pair: modulator 20 40 60 80 E0, carrier 20 40
                                             60 80 E0, C0 (feedback, connection) */
    CHAR   OplNote[2];                    /* semitones added to the note, per pair */
    CHAR   OplFine;                       /* FBO_DOUBLE: cents of the second voice */
    UCHAR  OplPerc;                       /* drums: the note played (0 = the drum note) */
    UCHAR  Pad[5];
} FB_OPL;
#define FB_RECSIZE 88

#endif
