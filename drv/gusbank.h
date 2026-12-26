/*
 * AUDIONT - patch bank file of the GUS wavetable synthesizer (GUSBANK.BIN)
 *
 * Made by tools/mkgusbank.py (from Gravis .PAT patches and a Timidity .cfg); the
 * driver reads it from %SystemRoot%\System32\drivers\audiont\fw (GUSBANK.BIN for a
 * GUS with 1 MB, GUSBANKS.BIN for less; the registry value GusBank names another
 * file).  A bank is replaced without rebuilding or restarting anything: copy the
 * file; the driver reads it again once every program has closed the MIDI device.
 *
 * Little endian.  Instruments 0 - 127 are the General MIDI programs, 128 - 255 the
 * notes of the drum channel (128 + note).  An instrument is read from the file and
 * loaded into GUS memory when it is first played.
 */
#ifndef AUDIONT_GUSBANK_H
#define AUDIONT_GUSBANK_H

#define GB_MAGIC     "AUDGUS01"
#define GB_INSTS     256

typedef struct _GB_HEADER {              /* 32 bytes, at offset 0 */
    char   Magic[8];
    ULONG  Instruments;                   /* entries in the directory (256) */
    ULONG  DirOffset;                     /* GB_DIR[Instruments] */
    ULONG  Flags;
    char   Name[12];
} GB_HEADER;

typedef struct _GB_DIR {
    ULONG  Offset;                        /* instrument record, 0 = not in the bank */
    ULONG  Size;                          /* bytes of the record */
} GB_DIR;

/* record: GB_INST, GB_SAMPLE[NumSamples], then the sample data (signed 8-bit) */
typedef struct _GB_INST {
    USHORT NumSamples;
    USHORT Flags;
    ULONG  DataSize;                      /* bytes of sample data after the sample headers */
} GB_INST;

#define GBS_LOOP     0x01                 /* loop LoopStart .. LoopEnd */
#define GBS_BIDI     0x02                 /* ping-pong loop */
#define GBS_FIXED    0x04                 /* no pitch tracking (drums): plays at RootNote */
#define GBS_ONESHOT  0x08                 /* note off is ignored: plays to its end (drums) */

typedef struct _GB_SAMPLE {              /* 32 bytes */
    ULONG  DataOffset;                    /* from the start of the record's data, 32 byte aligned */
    ULONG  Length;                        /* samples */
    ULONG  LoopStart, LoopEnd;            /* samples */
    USHORT Rate;                          /* Hz the sample was recorded at */
    UCHAR  RootNote;                      /* MIDI note it plays at Rate */
    CHAR   Fine;                          /* cents */
    UCHAR  LowNote, HighNote;             /* key range */
    UCHAR  Mode;                          /* GBS_xxx */
    UCHAR  Volume;                        /* attenuation, 0.375 dB units */
    CHAR   Pan;                           /* -64 .. 63; -128 = the channel's pan */
    UCHAR  Attack, Decay, Release;        /* times: ms = 2^(x / 16) */
    UCHAR  Sustain;                       /* sustain level below the peak, 0.375 dB units */
    UCHAR  Pad[3];
} GB_SAMPLE;

#endif
