/*
 * AUDIONT - MIDI out ports: Roland MPU-401 (UART mode) and the MIDI connector of
 * the Gravis UltraSound (6850 UART at base + 100h)
 *
 * The instrument on the port (an MT-32, a Sound Canvas, 86Box's MIDI out device)
 * plays the music: these cards have no FM synthesizer.  The bytes go out at
 * PASSIVE_LEVEL from IOCTL_MIDI_PLAY; an event used as a mutex keeps the messages
 * of two programs apart.
 */
#include "audiont.h"

typedef struct _MPU {
    USHORT  Port;
    BOOLEAN Gus;                          /* 6850 of the GUS */
    BOOLEAN Ok;
    OSEVENT Mutex;
    ULONG   Bytes, Timeouts;
    UCHAR   Running;                      /* running status sent last */
} MPU;

/* MPU-401: status port +1; bit 6 = cannot take a byte, bit 7 = no byte to read */
static BOOLEAN MpuWaitOut(USHORT port, ULONG us)
{
    ULONG t;
    for (t = 0; t < us; t += 2) {
        if (!(inb((USHORT)(port + 1)) & 0x40)) return TRUE;
        if (!(inb((USHORT)(port + 1)) & 0x80)) (void)inb(port);   /* input is not used: drain */
        KeStallExecutionProcessor(2);
    }
    return FALSE;
}

static BOOLEAN MpuAck(USHORT port, ULONG us)
{
    ULONG t;
    for (t = 0; t < us; t += 5) {
        if (!(inb((USHORT)(port + 1)) & 0x80) && inb(port) == 0xFE) return TRUE;
        KeStallExecutionProcessor(5);
    }
    return FALSE;
}

static BOOLEAN MpuUart(USHORT port)
{
    ULONG i;
    if (inb((USHORT)(port + 1)) == 0xFF) return FALSE;            /* nothing there */
    for (i = 0; i < 2; i++) {
        /* reset (a port already in UART mode may not answer the first one) */
        if (!MpuWaitOut(port, 20000)) return FALSE;
        outb((USHORT)(port + 1), 0xFF);
        if (MpuAck(port, 50000)) break;
    }
    if (i == 2) return FALSE;
    if (!MpuWaitOut(port, 20000)) return FALSE;
    outb((USHORT)(port + 1), 0x3F);                                 /* UART mode */
    MpuAck(port, 50000);
    return TRUE;
}

BOOLEAN MpuProbe(USHORT port)
{
    return MpuUart(port);
}

static BOOLEAN GusUartOut(MPU *m, UCHAR b)
{
    ULONG t;
    /* status: bit 1 = transmit register empty (31250 baud: a byte takes 320 us) */
    for (t = 0; t < 2000; t += 2) {
        if (inb(m->Port) & 0x02) { outb((USHORT)(m->Port + 1), b); return TRUE; }
        KeStallExecutionProcessor(2);
    }
    return FALSE;
}

static void PortByte(MPU *m, UCHAR b)
{
    BOOLEAN ok;
    if (m->Gus) ok = GusUartOut(m, b);
    else {
        ok = MpuWaitOut(m->Port, 2000);
        if (ok) outb(m->Port, b);
    }
    if (ok) m->Bytes++;
    else m->Timeouts++;
}

static void MpuBytes(CARD *c, const UCHAR *p, ULONG n)
{
    MPU *m = c->Legacy;
    ULONG i;
    if (!m->Ok) return;
    OsEventWait(&m->Mutex, 0x7FFFFFFF);
    for (i = 0; i < n; i++) {
        PortByte(m, p[i]);
        if (p[i] >= 0x80 && p[i] < 0xF0) m->Running = p[i];
        else if (p[i] >= 0xF0 && p[i] < 0xF8) m->Running = 0;
    }
    OsEventSet(&m->Mutex);
}

static void MpuReset(CARD *c)
{
    MPU *m = c->Legacy;
    UCHAR ch;
    if (!m->Ok) return;
    OsEventWait(&m->Mutex, 0x7FFFFFFF);
    /* a message cut off by the program must not swallow the reset */
    for (ch = 0; ch < 16; ch++) {
        PortByte(m, (UCHAR)(0xB0 | ch)); PortByte(m, 123); PortByte(m, 0);    /* all notes off */
        PortByte(m, 121); PortByte(m, 0);                                    /* reset controllers */
        PortByte(m, 64); PortByte(m, 0);                                     /* sustain off */
    }
    m->Running = 0;
    OsEventSet(&m->Mutex);
}

static const MIDIOPS g_MpuMidi = { MpuBytes, MpuReset, NULL, MOD_MIDIPORT, 0 };

static NTSTATUS MpuInit(CARD *c)
{
    MPU *m = c->Legacy;
    if (!m) return STATUS_INSUFFICIENT_RESOURCES;
    OsEventInit(&m->Mutex);
    OsEventSet(&m->Mutex);
    if (m->Gus) {
        outb(m->Port, 0x03);              /* master reset */
        KeStallExecutionProcessor(100);
        outb(m->Port, 0x00);              /* transmit on, no interrupts */
        OsSprintf(c->Desc, sizeof(c->Desc), "Gravis UltraSound MIDI port");
        m->Ok = TRUE;
    } else {
        m->Ok = MpuUart(m->Port);
        OsSprintf(c->Desc, sizeof(c->Desc), "MPU-401");
    }
    if (!m->Ok) return STATUS_NO_SUCH_DEVICE;
    c->MidiOnly = TRUE;
    c->MidiHw = &g_MpuMidi;
    c->CanRecord = FALSE;
    c->Lines[LINE_WAVE].Present = FALSE;
    return STATUS_SUCCESS;
}

static void MpuShutdown(CARD *c)
{
    MPU *m = c->Legacy;
    if (m && m->Ok && !m->Gus) {
        outb((USHORT)(m->Port + 1), 0xFF);   /* back to intelligent mode for the next driver */
    }
}

static ULONG MpuDump(CARD *c, char *buf, ULONG size)
{
    MPU *m = c->Legacy;
    return (ULONG)OsSprintf(buf, (int)size, "%s at %x: %u bytes sent, %u timeouts\r\n",
                            m->Gus ? "GUS MIDI (6850 UART)" : "MPU-401 (UART mode)", m->Port, m->Bytes, m->Timeouts);
}

static BOOLEAN NoPlay(CARD *c) { (void)c; return FALSE; }
static void NoStop(CARD *c) { (void)c; }
static ULONG NoPos(CARD *c) { (void)c; return 0; }

const HWOPS g_MpuOps = {
    "mpu401", MpuInit, MpuShutdown, NoPlay, NoStop, NoPos, NULL,
    NoPlay, NoStop, NoPos, NULL, NULL, NULL, NULL, MpuDump, NULL
};
const HWOPS g_GusMidiOps = {
    "gusmidi", MpuInit, MpuShutdown, NoPlay, NoStop, NoPos, NULL,
    NoPlay, NoStop, NoPos, NULL, NULL, NULL, NULL, MpuDump, NULL
};

void *MpuAlloc(USHORT port, BOOLEAN gus)
{
    MPU *m = OsAlloc(sizeof(MPU));
    if (m) { m->Port = port; m->Gus = gus; }
    return m;
}
