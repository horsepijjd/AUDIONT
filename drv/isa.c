/*
 * AUDIONT - ISA helpers for the old cards
 *
 * The 8237 DMA controllers are programmed directly, as the DOS drivers of these
 * cards do (ZSNES-N's dos/sndcard.c is the model).  The HAL programs them only
 * for its own adapters (the floppy uses channel 2); every access here is done
 * with interrupts off and at DISPATCH_LEVEL or below, so on a single processor
 * the sequences cannot interleave with the HAL's (its own run at DISPATCH_LEVEL
 * too).  The shared flip-flop is reset before every 16-bit register access.
 */
#include "audiont.h"

static const UCHAR g_DmaPage[8] = { 0x87, 0x83, 0x81, 0x82, 0x8F, 0x8B, 0x89, 0x8A };

/* contiguous memory below 16 MB that does not cross a 64 KB (8-bit channels) or
   128 KB (16-bit channels) boundary */
BOOLEAN IsaAllocDma(DMA_BUFFER *b, ULONG size, BOOLEAN wide)
{
    PHYSICAL_ADDRESS hi;
    ULONG bound = wide ? 0x20000 : 0x10000, alloc, pa, start;
    PVOID va;
    memset(b, 0, sizeof(*b));
    size = (size + 4095) & ~4095UL;
    if (size > bound) return FALSE;
    hi.QuadPart = 0xFFFFFF;
    /* twice the size always holds a block that does not cross the boundary */
    for (alloc = size; alloc <= size * 2; alloc += size) {
        va = MmAllocateContiguousMemory(alloc, hi);
        if (!va) continue;
        pa = MmGetPhysicalAddress(va).u.LowPart;
        start = pa;
        if ((pa & ~(bound - 1)) != ((pa + size - 1) & ~(bound - 1))) {
            start = (pa + size - 1) & ~(bound - 1);
            if (start + size > pa + alloc) { MmFreeContiguousMemory(va); continue; }
        }
        b->Alloc = va;
        b->Va = (PUCHAR)va + (start - pa);
        b->Pa = start;
        b->Size = size;
        memset(b->Va, 0, size);
        return TRUE;
    }
    LOGE("isa: no %u bytes of DMA memory below 16 MB", size);
    return FALSE;
}

void IsaDmaStart(ULONG ch, ULONG pa, ULONG bytes, BOOLEAN autoInit, BOOLEAN toMemory)
{
    ULONG c = ch & 3, wide = ch >= 4, fl;
    USHORT mask = wide ? 0xD4 : 0x0A, mode = wide ? 0xD6 : 0x0B, flip = wide ? 0xD8 : 0x0C;
    USHORT addr = (USHORT)(wide ? 0xC0 + c * 4 : c * 2), count = (USHORT)(wide ? 0xC2 + c * 4 : c * 2 + 1);
    ULONG a = wide ? (pa >> 1) & 0xFFFF : pa & 0xFFFF;
    ULONG n = (wide ? bytes / 2 : bytes) - 1;
    fl = IntSave();
    outb(mask, (UCHAR)(4 | c));
    outb(flip, 0);
    /* single transfer; read (memory -> device, 0x08) or write (device -> memory, 0x04) */
    outb(mode, (UCHAR)((autoInit ? 0x50 : 0x40) | (toMemory ? 0x04 : 0x08) | c));
    outb(addr, (UCHAR)a);
    outb(addr, (UCHAR)(a >> 8));
    outb(g_DmaPage[ch & 7], (UCHAR)((pa >> 16) & (wide ? 0xFE : 0xFF)));
    outb(flip, 0);
    outb(count, (UCHAR)n);
    outb(count, (UCHAR)(n >> 8));
    outb(mask, (UCHAR)c);
    IntRestore(fl);
}

void IsaDmaStop(ULONG ch)
{
    outb(ch >= 4 ? 0xD4 : 0x0A, (UCHAR)(4 | (ch & 3)));
}

/* bytes left in the current cycle (the count register reads one less) */
ULONG IsaDmaLeft(ULONG ch)
{
    ULONG c = ch & 3, wide = ch >= 4, a = 0, b = 0, i, fl;
    USHORT flip = wide ? 0xD8 : 0x0C, count = (USHORT)(wide ? 0xC2 + c * 4 : c * 2 + 1);
    fl = IntSave();
    for (i = 0; i < 8; i++) {
        outb(flip, 0);
        a = inb(count); a |= (ULONG)inb(count) << 8;
        outb(flip, 0);
        b = inb(count); b |= (ULONG)inb(count) << 8;
        if (((a - b) & 0xFFFF) < 16) break;
    }
    IntRestore(fl);
    b = (b + 1) & 0xFFFF;
    return wide ? b * 2 : b;
}

/* LPT1..3 from the BIOS data area (40:08) */
USHORT IsaLptPort(ULONG n)
{
    USHORT *bda, v = 0;
    if (n < 1 || n > 3) return 0;
    bda = OsMapMmio(0x400, 0x20);
    if (!bda) return 0;
    v = bda[4 + n - 1];
    OsUnmapMmio(bda, 0x20);
    return v;
}

/* the ports AUDIONT's own cards use (two probes must not take the same hardware) */
static struct { USHORT Port, Len; } g_Claims[16];
static ULONG g_NClaims;

BOOLEAN IsaClaim(const char *who, USHORT port, USHORT len)
{
    ULONG i;
    for (i = 0; i < g_NClaims; i++)
        if (port < g_Claims[i].Port + g_Claims[i].Len && g_Claims[i].Port < port + len) {
            LOGI("isa: %s at %x: the ports are in use by another card", who, port);
            return FALSE;
        }
    if (g_NClaims < ARRAYSIZE(g_Claims)) {
        g_Claims[g_NClaims].Port = port; g_Claims[g_NClaims].Len = len; g_NClaims++;
    }
    return TRUE;
}
