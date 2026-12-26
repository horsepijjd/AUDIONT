/*
 * AUDIONT - the old cards: finds them and creates their cards
 *
 * ISA has no enumeration on Windows NT 3.1, so each card is probed at its usual
 * ports or taken from the registry (Services\audiont\Parameters, DWORD):
 *
 *   Gus        1 = probe for a Gravis UltraSound (default), 0 = no
 *   GusPort    base port (default: 220h, 240h, 260h, 210h, 230h, 250h probed)
 *   GusDma     DMA channel (default: found by a test transfer on 1, 3, 5, 6, 7)
 *   GusMidiPort 1 = also a MIDI out device for the GUS MIDI connector (default), 0 = no
 *   Mpu401     1 = probe for an MPU-401 (default), 0 = no
 *   MpuPort    port (default 330h; 300h, 310h ... are only probed when set)
 *   Opl        1 = probe for an OPL2 / OPL3 FM synthesizer chip (default), 0 = no,
 *              2 / 3 = probe, and take it for an OPL2 / OPL3
 *   OplPort    its port (default 388h, the AdLib ports)
 *   LptDac     0 = none, 1 = Covox, 2 = stereo LPT DAC, 3 = Disney Sound Source,
 *              4 = SoundJr, 5 = FTL; not set = find a Disney Sound Source / FTL adapter
 *   LptPort    parallel port (default: LPT1 of the BIOS, else 378h)
 *   PcSpeaker  1 = PC speaker wave device (default), 0 = no
 *   PitRate    PC speaker / LPT DAC sample rate (default 18000)
 *
 * The cards come in this order (WinMM numbers the devices so): GUS, its MIDI port,
 * LPT DAC, MPU-401, OPL FM synthesizer, PC speaker.
 */
#include "audiont.h"

void *PitCardAlloc(ULONG lptType);        /* pitcard.c */
void *GusAlloc(void);                     /* gus.c */
void *MpuAlloc(USHORT port, BOOLEAN gus); /* mpu401.c */
void *OplAlloc(USHORT port, BOOLEAN opl3); /* opl.c */

static void ScanGus(void)
{
    static const USHORT ports[] = { 0x220, 0x240, 0x260, 0x210, 0x230, 0x250 };
    ULONG port = OsRegGetDword(L"GusPort", 0), i;
    CARD *c;
    if (!OsRegGetDword(L"Gus", 1)) return;
    for (i = 0; i < ARRAYSIZE(ports); i++) {
        USHORT p = port ? (USHORT)port : ports[i];
        if (GusProbe(p) && IsaClaim("Gravis UltraSound", p, 16) && IsaClaim("Gravis UltraSound", (USHORT)(p + 0x100), 8)) {
            LOGI("gus: GF1 found at %x", p);
            c = CardCreateLegacy(HW_GUS, &g_GusOps, "Gravis UltraSound", GusAlloc(), p);
            if (c && OsRegGetDword(L"GusMidiPort", 1))
                CardCreateLegacy(HW_GUSMIDI, &g_GusMidiOps, "Gravis UltraSound", MpuAlloc((USHORT)(p + 0x100), TRUE),
                                 (USHORT)(p + 0x100));
            return;
        }
        if (port) break;
    }
    LOGV("gus: no GF1 found");
}

static void ScanMpu(void)
{
    ULONG port = OsRegGetDword(L"MpuPort", 0x330);
    if (!OsRegGetDword(L"Mpu401", 1)) return;
    if (MpuProbe((USHORT)port) && IsaClaim("MPU-401", (USHORT)port, 2)) {
        LOGI("mpu401: found at %x", port);
        CardCreateLegacy(HW_MPU401, &g_MpuOps, "MPU-401", MpuAlloc((USHORT)port, FALSE), (USHORT)port);
    } else LOGV("mpu401: none at %x", port);
}

static void ScanOpl(void)
{
    ULONG port = OsRegGetDword(L"OplPort", 0x388), mode = OsRegGetDword(L"Opl", 1);
    BOOLEAN opl3 = FALSE;
    if (!mode) return;
    if (OplProbe((USHORT)port, &opl3) && IsaClaim("OPL FM", (USHORT)port, 4)) {
        if (mode == 2) opl3 = FALSE;                    /* told what the chip is */
        if (mode == 3) opl3 = TRUE;
        LOGI("opl: %s found at %x", opl3 ? "OPL3" : "OPL2", port);
        CardCreateLegacy(HW_OPL, &g_OplOps, "OPL FM", OplAlloc((USHORT)port, opl3), (USHORT)port);
    } else LOGV("opl: none at %x", port);
}

static void ScanLpt(void)
{
    ULONG type = OsRegGetDword(L"LptDac", 99), port = OsRegGetDword(L"LptPort", 0), i;
    if (type == 0) return;
    if (type == 99) {
        /* not configured: a Disney Sound Source or an FTL adapter can be detected */
        for (i = 1; i <= 3; i++) {
            USHORT p = port ? (USHORT)port : IsaLptPort(i);
            ULONG kind;
            if (p && LptDacDetect(p, &kind)) { type = kind; port = p; break; }
            if (port) break;
        }
        if (type == 99) { LOGV("lptdac: none detected (LptDac = 1 for a Covox)"); return; }
    }
    if (!port) port = IsaLptPort(1);
    if (!port) port = 0x378;
    if (!IsaClaim("LPT DAC", (USHORT)port, 3)) return;
    LOGI("lptdac: type %u at %x", type, port);
    CardCreateLegacy(HW_LPTDAC, &g_LptDacOps, "LPT DAC", PitCardAlloc(type), (USHORT)port);
}

static void ScanSpeaker(void)
{
    if (!OsRegGetDword(L"PcSpeaker", 1)) return;
    CardCreateLegacy(HW_PCSPK, &g_PcSpkOps, "PC Speaker", PitCardAlloc(0), 0x61);
}

void LegacyScan(void)
{
    ScanGus();
    ScanLpt();
    ScanMpu();
    ScanOpl();
    ScanSpeaker();
}
