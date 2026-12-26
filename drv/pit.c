/*
 * AUDIONT - PIT sample clock for the PC speaker and the LPT DACs
 *
 * These devices have no clock or DMA of their own: every sample is written by
 * the CPU at the sample rate.  As in the DOS drivers (ZSNES-N's dos/sndpit.asm),
 * PIT counter 0 is reprogrammed to the sample rate and its interrupt (IRQ 0) plays
 * one sample per tick.  IRQ 0 is the HAL's clock, so the IDT entry is hooked:
 *
 *   - a tick plays the next sample of every client, then adds the tick's length to
 *     an accumulator; once that reaches the HAL's own interval (its rollover count,
 *     from KeTimeIncrement) the interrupt goes to the HAL's handler, as a normal
 *     clock interrupt.  System time and timers keep their exact rate.  The other
 *     ticks end with an EOI to the 8259 and never reach the kernel.
 *   - the ticks for the HAL go on to its handler with the hardware frame as it came
 *     (an earlier version entered the HAL with a frame of its own to see what it did
 *     afterwards; the HAL's exit path then found the stub's state where the kernel's
 *     belongs, KeBugCheck(-1)).  Every 16th tick the stub reads counter 0: a count
 *     above ours means the HAL set its own interval again (NT 3.5 and later change the
 *     clock rate for timeBeginPeriod / NtSetTimerResolution); the sample rate is set
 *     again and the HAL's new interval taken from KeTimeIncrement.
 *   - a HAL with lazy IRQL (NT 3.1's is one) that receives the clock at CLOCK2_LEVEL
 *     or above masks the 8259 without an EOI and sends the interrupt again when the
 *     IRQL drops, with an INT 30h after it restored the mask: an entry whose return
 *     address follows CD 30, or that comes while IRQ 0 is masked, is no hardware tick
 *     and goes to the HAL as it is.
 *
 * Only on a single processor with the standard (8259) HAL: IRQ 0 must be vector
 * 0x30.  KeQueryPerformanceCounter, which the HAL computes from counter 0, is only
 * accurate to one clock tick while a client plays.
 *
 * The ticks run in the stub's context at any IRQL: no kernel call, only port I/O
 * and nonpaged memory.  The stub code stays in memory: the driver cannot be
 * unloaded once it was used (the HAL's IDT entry may still point to it, or an IRQ 0
 * may be on its way through it, when the driver would go).
 */
#include "audiont.h"

#ifndef AUDIONT_WDM

#define PIT_HZ        1193182UL
#define MAX_CLIENTS   4

static PIT_CLIENT *g_Cl[MAX_CLIENTS];
static ULONG   g_NCl;
ULONG          g_PitOrig;                 /* the HAL's IRQ 0 handler (the stub jumps to it) */
static ULONG   g_PitVector;
static BOOLEAN g_PitHooked;
static volatile ULONG g_PitDiv;           /* our counter 0 reload */
static volatile ULONG g_PitRoll;          /* the HAL's reload (its interval in PIT counts) */
static volatile ULONG g_PitAcc;
static volatile ULONG g_Ticks, g_Chains, g_Replays, g_Reprograms;
static PULONG  g_pTimeIncrement;          /* ntoskrnl's KeTimeIncrement (100 ns units) */
static int     g_Usable = -1;
static LARGE_INTEGER g_SysT0, g_SysT1;    /* system time when hooked / unhooked */
static ULONG   g_Ticks0, g_Ticks1;
static ULONG   g_PitDebug;                /* PitDebug (tests): 1 = every tick to the HAL, 2 = HAL's rate kept,
                                             4 = Disney FIFO timed, not read */

void AudiontNoUnload(void);               /* main.c */

/* ------------------------------------------------------------------ */
/* interrupt time                                                      */
/* ------------------------------------------------------------------ */
static __inline__ void PitWriteCounter0(ULONG n)
{
    outb(0x43, 0x34);                     /* counter 0, low then high byte, mode 2 */
    outb(0x40, (UCHAR)n);
    outb(0x40, (UCHAR)(n >> 8));
}

static __inline__ ULONG RollFromIncrement(void)
{
    ULONG inc = g_pTimeIncrement ? *g_pTimeIncrement : 100144;
    ULONG r;
    if (inc < 1000 || inc > 550000) return g_PitRoll;            /* 0.1 ms .. 55 ms */
    r = (ULONG)(((ULONGLONG)inc * PIT_HZ + 5000000) / 10000000);
    return r;
}

static __inline__ void PlayOne(PIT_CLIENT *cl)
{
    ULONG rd = cl->Rd;
    UCHAR a, b;
    if (cl->Kind == PIT_LPT_DISNEY) {
        /* the Sound Source plays its 16 byte FIFO at 7 kHz; status bit 6 = full
           (PitDebug bit 2, tests: a byte is taken every 2.6 ticks without looking) */
        BOOLEAN full = (g_PitDebug & 4) ? (g_Ticks * 7000 / 18078 == (g_Ticks - 1) * 7000 / 18078)
                                         : (inb((USHORT)(cl->Port + 1)) & 0x40) != 0;
        if (rd != cl->Wr && !full) {
            outb(cl->Port, cl->Ring[rd & (PIT_RING - 1)][0]);
            cl->Rd = rd + 1;
        }
        return;
    }
    if (rd != cl->Wr) {
        a = cl->Ring[rd & (PIT_RING - 1)][0];
        b = cl->Ring[rd & (PIT_RING - 1)][1];
        cl->Last[0] = a; cl->Last[1] = b;
        cl->Rd = rd + 1;
    } else {
        a = cl->Last[0]; b = cl->Last[1];
        cl->Holds++;
    }
    switch (cl->Kind) {
    case PIT_SPEAKER:
        outb(0x42, a);                    /* counter 2, mode 0: one pulse of a counts */
        break;
    case PIT_LPT_MONO:
        outb(cl->Port, a);
        break;
    case PIT_LPT_STEREO:
        /* control bit 0 (strobe) selects the channel: 0 left, 1 right */
        outb((USHORT)(cl->Port + 2), (UCHAR)(cl->Ctrl & ~1));
        outb(cl->Port, a);
        outb((USHORT)(cl->Port + 2), (UCHAR)(cl->Ctrl | 1));
        outb(cl->Port, b);
        break;
    }
}

/* returns 1 when the interrupt goes on to the HAL's handler */
ULONG __attribute__((cdecl, used)) PitIsr(ULONG *frame)
{
    ULONG i;
    /* not a hardware tick but the HAL sending a tick again that it deferred: a HAL
       with lazy IRQL (NT 3.1's too) that gets the clock at CLOCK2_LEVEL or above masks
       the 8259 and sends no EOI; when the IRQL drops it restores the mask and replays
       the interrupt with an INT 30h of its own (the return address follows CD 30), or,
       other HALs, while IRQ 0 is still masked */
    if (!(frame[2] & 0x20000) && !(frame[1] & 3) && (frame[0] & 0xFFF) >= 2 &&
        *(const USHORT *)(frame[0] - 2) == 0x30CD) { g_Replays++; g_Chains++; return 1; }
    if (inb(0x21) & 1) { g_Replays++; g_Chains++; return 1; }
    g_Ticks++;
    for (i = 0; i < g_NCl; i++)
        if (g_Cl[i]->Active) PlayOne(g_Cl[i]);
    if (g_PitDebug & 1) { g_Chains++; return 1; }
    /* the HAL reprograms counter 0 when the clock rate changes (timeBeginPeriod on NT
       3.5 and later): then the count is above ours; take the new interval and set the
       sample rate again */
    if (!(g_Ticks & 15) && !(g_PitDebug & 2)) {
        ULONG cnt, roll;
        outb(0x43, 0x00);
        cnt = inb(0x40); cnt |= (ULONG)inb(0x40) << 8;
        if (cnt > g_PitDiv + 2) {
            roll = RollFromIncrement();
            if (roll) g_PitRoll = roll;
            PitWriteCounter0(g_PitDiv);
            g_Reprograms++;
        }
    }
    g_PitAcc += g_PitDiv;
    if (g_PitAcc >= g_PitRoll) {
        g_PitAcc -= g_PitRoll;
        g_Chains++;
        return 1;
    }
    outb(0x20, 0x60);                     /* specific EOI, IRQ 0 */
    return 0;
}

/* the IDT entry: saves the scratch registers, loads the flat data segment (an
   interrupt from V86 mode leaves DS / ES null) and calls PitIsr; a tick for the HAL
   goes on to its handler with the hardware frame as it came */
__asm__(
    ".text\n"
    ".globl _PitStub\n"
    "_PitStub:\n"
    "    pushl %eax\n"
    "    pushl %ecx\n"
    "    pushl %edx\n"
    "    pushl %ds\n"
    "    pushl %es\n"
    "    movl $0x23, %eax\n"
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    cld\n"
    "    leal 20(%esp), %eax\n"
    "    pushl %eax\n"
    "    call _PitIsr\n"
    "    addl $4, %esp\n"
    "    testl %eax, %eax\n"
    "    popl %es\n"
    "    popl %ds\n"
    "    popl %edx\n"
    "    popl %ecx\n"
    "    popl %eax\n"
    "    jnz 1f\n"
    "    iretl\n"
    "1:  jmp *_g_PitOrig\n");
extern void PitStub(void);

/* ------------------------------------------------------------------ */
/* IDT                                                                 */
/* ------------------------------------------------------------------ */
typedef struct __attribute__((packed)) { USHORT Limit; ULONG Base; } IDTR;

static PUCHAR IdtEntry(ULONG vec)
{
    IDTR r;
    __asm__ __volatile__("sidt %0" : "=m"(r));
    if (vec * 8 + 7 > r.Limit) return NULL;
    return (PUCHAR)r.Base + vec * 8;
}

static ULONG IdtGet(PUCHAR e)
{
    return (ULONG)e[0] | ((ULONG)e[1] << 8) | ((ULONG)e[6] << 16) | ((ULONG)e[7] << 24);
}

/* interrupts off: writes the handler offset (CR0.WP cleared for the write) */
static void IdtSet(PUCHAR e, ULONG h)
{
    ULONG cr0;
    __asm__ __volatile__("movl %%cr0, %0" : "=r"(cr0));
    if (cr0 & 0x10000) __asm__ __volatile__("movl %0, %%cr0" :: "r"(cr0 & ~0x10000UL) : "memory");
    *(volatile USHORT *)(e + 0) = (USHORT)h;
    *(volatile USHORT *)(e + 6) = (USHORT)(h >> 16);
    if (cr0 & 0x10000) __asm__ __volatile__("movl %0, %%cr0" :: "r"(cr0) : "memory");
}

/* ------------------------------------------------------------------ */
/* control (DISPATCH_LEVEL or below)                                   */
/* ------------------------------------------------------------------ */
BOOLEAN PitUsable(void)
{
    KIRQL irql; KAFFINITY aff;
    CCHAR *nproc;
    PUCHAR e;
    if (g_Usable >= 0) return g_Usable != 0;
    g_Usable = 0;
    nproc = (CCHAR *)OsResolve(0, "KeNumberProcessors");
    g_pTimeIncrement = (PULONG)OsResolve(0, "KeTimeIncrement");
    if (nproc && *nproc > 1) {
        LOGI("pit: %u processors: the PC speaker and LPT DACs need a single processor", *nproc);
        return FALSE;
    }
    g_PitVector = HalGetInterruptVector(Isa, 0, 0, 0, &irql, &aff);
    if (!g_PitVector) {
        /* NT 3.1 does not give out IRQ 0 (the clock): the 8259 vectors are consecutive,
           so it is the keyboard's (IRQ 1) less one */
        ULONG v1 = HalGetInterruptVector(Isa, 0, 1, 1, &irql, &aff);
        if (v1) g_PitVector = v1 - 1;
    }
    if (g_PitVector != 0x30) {
        LOGI("pit: IRQ 0 is vector %x (not the standard HAL): no PIT sample clock", g_PitVector);
        return FALSE;
    }
    e = IdtEntry(g_PitVector);
    if (!e || (e[5] & 0x9F) != 0x8E) {
        LOGI("pit: IDT entry %x is no interrupt gate", g_PitVector);
        return FALSE;
    }
    g_PitRoll = RollFromIncrement();
    if (!g_PitRoll) g_PitRoll = 11949;
#ifndef PIT_DEBUG_DEFAULT
#define PIT_DEBUG_DEFAULT 0
#endif
    g_PitDebug = OsRegGetDword(L"PitDebug", PIT_DEBUG_DEFAULT);
    LOGI("pit: sample clock available (HAL interval %u counts, KeTimeIncrement %u)", g_PitRoll,
         g_pTimeIncrement ? *g_pTimeIncrement : 0);
    g_Usable = 1;
    return TRUE;
}

ULONG PitDivisor(void)
{
    ULONG rate = OsRegGetDword(L"PitRate", 18000), d;
    if (rate < 5000) rate = 5000;
    if (rate > 44100) rate = 44100;
    d = (PIT_HZ + rate / 2) / rate;
    if (d < 27) d = 27;
    if (d > 238) d = 238;
    return d;
}

ULONG PitRate(void)
{
    static ULONG div;
    if (!div) div = PitDivisor();
    return PIT_HZ / div;
}

static void Hook(void)
{
    PUCHAR e = IdtEntry(g_PitVector);
    ULONG fl, roll;
    if (g_PitHooked || !e) return;
    if (!g_PitDiv) g_PitDiv = PitDivisor();
    fl = IntSave();
    roll = RollFromIncrement();
    if (roll) g_PitRoll = roll;
    g_PitOrig = IdtGet(e);
    g_PitAcc = 0;
    g_PitHooked = TRUE;
    IdtSet(e, (ULONG)PitStub);
    if (!(g_PitDebug & 2)) PitWriteCounter0(g_PitDiv);
    g_Ticks0 = g_Ticks;
    IntRestore(fl);
    KeQuerySystemTime(&g_SysT0);
    g_SysT1.QuadPart = 0;
    AudiontNoUnload();
    LOGV("pit: clock %u Hz (divisor %u), HAL interval %u", PIT_HZ / g_PitDiv, g_PitDiv, g_PitRoll);
}

static void Unhook(void)
{
    PUCHAR e = IdtEntry(g_PitVector);
    ULONG fl;
    if (!g_PitHooked || !e) return;
    fl = IntSave();
    PitWriteCounter0(g_PitRoll);
    IdtSet(e, g_PitOrig);
    g_PitHooked = FALSE;
    g_Ticks1 = g_Ticks;
    IntRestore(fl);
    KeQuerySystemTime(&g_SysT1);
    LOGV("pit: clock back to the HAL (%u ticks, %u to the HAL, %u replays, %u reprogrammed)",
         g_Ticks, g_Chains, g_Replays, g_Reprograms);
}

BOOLEAN PitAttach(PIT_CLIENT *cl)
{
    ULONG fl, i;
    if (!PitUsable()) return FALSE;
    fl = IntSave();
    for (i = 0; i < g_NCl && g_Cl[i] != cl; i++) ;
    if (i == g_NCl) {
        if (g_NCl >= MAX_CLIENTS) { IntRestore(fl); return FALSE; }
        g_Cl[g_NCl++] = cl;
    }
    cl->Active = TRUE;
    IntRestore(fl);
    Hook();
    return TRUE;
}

void PitDetach(PIT_CLIENT *cl)
{
    ULONG fl, i, active = 0;
    fl = IntSave();
    cl->Active = FALSE;
    for (i = 0; i < g_NCl; i++)
        if (g_Cl[i] == cl) { g_Cl[i] = g_Cl[--g_NCl]; break; }
    for (i = 0; i < g_NCl; i++) active += g_Cl[i]->Active;
    IntRestore(fl);
    if (!active) Unhook();
}

/* from the timer DPC: the HAL may have reprogrammed counter 0 without the stub
   seeing it (a chained tick that returned late) */
void PitCheck(void)
{
    ULONG fl, cnt, roll;
    static ULONG calls;
    if (!g_PitHooked) return;
    if (g_DebugLevel >= 3 && ++calls % 10 == 1)
        LOGT("pit: ticks %u, to the HAL %u, replays %u, reprogrammed %u, acc %u roll %u",
             g_Ticks, g_Chains, g_Replays, g_Reprograms, g_PitAcc, g_PitRoll);
    fl = IntSave();
    roll = RollFromIncrement();
    if (roll) g_PitRoll = roll;
    outb(0x43, 0x00);
    cnt = inb(0x40); cnt |= (ULONG)inb(0x40) << 8;
    if (cnt > g_PitDiv + 2 && !(g_PitDebug & 2)) { PitWriteCounter0(g_PitDiv); g_Reprograms++; }
    IntRestore(fl);
}

ULONG PitDump(char *buf, ULONG size)
{
    /* the last time the clock ran: system time against the PIT ticks (they agree when
       the HAL got its interrupts at the right rate) */
    LARGE_INTEGER now;
    ULONG ticks = (g_PitHooked ? g_Ticks : g_Ticks1) - g_Ticks0, sysMs = 0, pitMs;
    if (g_PitHooked) KeQuerySystemTime(&now); else now = g_SysT1;
    if (g_SysT0.QuadPart && now.QuadPart > g_SysT0.QuadPart) sysMs = (ULONG)((now.QuadPart - g_SysT0.QuadPart) / 10000);
    pitMs = (ULONG)((ULONGLONG)ticks * (g_PitDiv ? g_PitDiv : 1) * 1000 / PIT_HZ);
    return (ULONG)OsSprintf(buf, (int)size,
        "PIT clock: %s, %u Hz (divisor %u), HAL interval %u counts\r\n"
        "ticks %u, to the HAL %u, replays %u, reprogrammed %u\r\n"
        "last run: %u ms system time, %u ms of PIT ticks\r\n",
        g_PitHooked ? "running" : "stopped", PIT_HZ / (g_PitDiv ? g_PitDiv : PitDivisor()),
        g_PitDiv, g_PitRoll, g_Ticks, g_Chains, g_Replays, g_Reprograms, sysMs, pitMs);
}

#else  /* AUDIONT_WDM: no PIT clock */
BOOLEAN PitUsable(void) { return FALSE; }
ULONG   PitRate(void) { return 18000; }
ULONG   PitDivisor(void) { return 66; }
BOOLEAN PitAttach(PIT_CLIENT *cl) { (void)cl; return FALSE; }
void    PitDetach(PIT_CLIENT *cl) { (void)cl; }
void    PitCheck(void) { }
ULONG   PitDump(char *buf, ULONG size) { return (ULONG)OsSprintf(buf, (int)size, "no PIT clock\r\n"); }
#endif
