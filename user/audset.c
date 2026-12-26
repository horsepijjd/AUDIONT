/*
 * AUDIONT Settings - the driver's registry values (HKLM\SYSTEM\CurrentControlSet\Services\
 * audiont\Parameters) in a window, for every Windows NT version (no common controls, no
 * dialog resources: NT 3.1).  Used by audmix.exe (its Settings button, "audmix /settings",
 * the Drivers applet's Setup) and by the Control Panel applet audiont.cpl.  The debug
 * values (DebugLevel, DebugPorts, PitDebug, DebugStallMs) are left out.
 *
 * A value that is not set has the driver's default; "Default" removes it.  The banks
 * (GusBank, FmBank) are files; "Create" makes one with audbank.exe from a SoundFont, DLS,
 * patch set or OPL bank.  The driver reads most values when it starts (restart), the banks
 * and FmFourOp when a program next opens the MIDI device.
 */
#include "ucrt.h"
#include <commdlg.h>
#include "audset.h"

#define PARAM_KEY L"SYSTEM\\CurrentControlSet\\Services\\audiont\\Parameters"

enum { K_ENUM, K_NUM, K_HEX, K_FILE };
#define F_ISA     0x01                    /* ISA / LPT cards: the NT 3.x / 4.0 driver (not 2000 / XP) */
#define F_MODERN  0x02                    /* AC'97 / HD Audio / Smart Sound / USB: the modern build */
#define F_NT5     0x04                    /* Windows 2000 / XP only */
#define F_GUSBANK 0x08                    /* file: a GUS patch bank */
#define F_FMBANK  0x10                    /* file: an FM instrument bank */
#define F_LIVE    0x20                    /* read when MIDI is next opened, no restart */
#define F_WAVEBANK 0x40                   /* file: a GUS patch bank for the software wavetable */

typedef struct {
    const WCHAR *Name, *Label;
    BYTE  Group, Kind, Flags;
    DWORD Min, Max;
    const WCHAR *Def;                     /* what "not set" means */
    const WCHAR *Choices;                 /* K_ENUM: "1=On|0=Off" */
    const WCHAR *Help;
} SETTING;

/* one list of sound cards: the ISA / LPT devices and (modern build) the PCI / USB ones */
enum { G_CARDS, G_MIDI, G_PLAY, G_SYS, G_COUNT };
static const WCHAR *g_Group[G_COUNT] = {
    L"Sound cards", L"MIDI", L"Playback", L"System"
};
static const WCHAR *g_GroupHelp[G_COUNT] = {
    L"The sound devices AUDIONT drives and how it finds them: the PC speaker, LPT DACs (Covox, "
    L"Disney ...), the Gravis UltraSound and MPU-401 MIDI ports"
#ifdef AUDIONT_MODERN
    L", AC'97, HD Audio, Intel Smart Sound with its codecs and SoundWire, and USB Audio"
#endif
    L". The defaults find every card that can be found.",
    L"The MIDI synthesizers: the built-in FM synthesizer and the wavetable synthesizer of the Gravis UltraSound, "
    L"and their instrument banks.",
    L"How the driver plays sound: latency, buffers, volume curve, device names.",
    L"PCI memory, ACPI and the Windows 2000 / XP driver registration.",};

static const SETTING g_Set[] = {
    /* sound cards: ISA / LPT */
    { L"PcSpeaker", L"PC speaker", G_CARDS, K_ENUM, F_ISA, 0, 1, L"On", L"1=On|0=Off",
      L"The PC speaker as a sound device: 8-bit sound by pulse width through the PIT timer, as DOS games "
      L"play it. Needs a single processor." },
    { L"LptDac", L"LPT DAC", G_CARDS, K_ENUM, F_ISA, 0, 5, L"detect a Disney Sound Source or an FTL adapter",
      L"0=None|1=Covox Speech Thing (and compatibles)|2=Stereo LPT DAC|3=Disney Sound Source|4=SoundJr|5=FTL Sound Adapter",
      L"The DAC on the printer port. A Covox, stereo DAC or SoundJr cannot be detected: choose it here." },
    { L"LptPort", L"LPT DAC port", G_CARDS, K_HEX, F_ISA, 0x100, 0xFFF, L"LPT1 of the BIOS", 0,
      L"I/O port of the printer port with the DAC (hexadecimal: 378, 278, 3BC)." },
    { L"PitRate", L"PC speaker / LPT DAC rate", G_CARDS, K_NUM, F_ISA, 5000, 44100, L"18000", 0,
      L"Sample rate of the PC speaker and the LPT DACs in Hz (5000 - 44100). The Disney Sound Source "
      L"always plays at 7 kHz. Higher rates take more of a slow processor." },
    { L"Gus", L"Gravis UltraSound", G_CARDS, K_ENUM, F_ISA, 0, 1, L"look for it", L"1=Look for it|0=Off",
      L"Whether the driver looks for a Gravis UltraSound (GF1)." },
    { L"GusPort", L"GUS port", G_CARDS, K_HEX, F_ISA, 0x200, 0x2F0, L"probe 220, 240, 260, 210, 230, 250", 0,
      L"Base port of the GUS (hexadecimal)." },
    { L"GusDma", L"GUS DMA channel", G_CARDS, K_NUM, F_ISA, 0, 7, L"found by a test transfer on 1, 3, 5, 6, 7", 0,
      L"DMA channel of the GUS (the first one of its ULTRASND setting)." },
    { L"GusVoices", L"GUS voices", G_CARDS, K_NUM, F_ISA, 14, 32, L"24", 0,
      L"Active GF1 voices, 14 - 32. Two play wave out, the others MIDI. The GF1's output rate falls with "
      L"more voices: 24 gives 25.7 kHz and 22 wavetable voices; 14 gives 44.1 kHz and no wavetable "
      L"(the FM synthesizer plays MIDI then)." },
    { L"GusMidiPort", L"GUS MIDI port", G_CARDS, K_ENUM, F_ISA, 0, 1, L"Yes", L"1=Yes|0=No",
      L"A MIDI out device for the GUS's MIDI connector (external synthesizer)." },
    { L"GusBank", L"GUS patch bank", G_MIDI, K_FILE, F_ISA | F_GUSBANK | F_LIVE, 0, 0,
      L"fw\\GUSBANK.BIN (fw\\GUSBANKS.BIN on a GUS with less than 1 MB)", 0,
      L"Instruments of the GUS wavetable synthesizer. Create makes a bank from a SoundFont (.SF2), a "
      L"DLS collection (.DLS), or Gravis .PAT patches with a Timidity .CFG or an ULTRASND.INI list, "
      L"resized for the GUS memory given in KB (empty: the installed GUS). A name without a drive is "
      L"below system32\\drivers\\audiont." },
    { L"Mpu401", L"MPU-401", G_CARDS, K_ENUM, F_ISA, 0, 1, L"look for it", L"1=Look for it|0=Off",
      L"Whether the driver looks for an MPU-401 MIDI port (UART mode)." },
    { L"MpuPort", L"MPU-401 port", G_CARDS, K_HEX, F_ISA, 0x200, 0x3FF, L"330", 0,
      L"Port of the MPU-401 (hexadecimal: 330, 300, 310 ...)." },
    { L"Opl", L"OPL FM synthesizer", G_CARDS, K_ENUM, F_ISA, 0, 3, L"look for it", L"1=Look for it|2=Look for it, an OPL2|3=Look for it, an OPL3|0=Off",
      L"Whether the driver looks for a Yamaha OPL2 / OPL3 FM synthesizer chip (AdLib, Sound Blaster, Pro "
      L"Audio Spectrum and many other cards) and plays MIDI on it. Turn it off when Windows NT's own AdLib "
      L"or Sound Blaster FM driver is installed: only one driver may use the chip. Some emulators show an OPL2 as an OPL3: choose OPL2 then." },
    { L"OplPort", L"OPL FM port", G_CARDS, K_HEX, F_ISA, 0x200, 0x3FF, L"388", 0,
      L"Port of the OPL chip (hexadecimal: 388 for every AdLib compatible card)." },
    /* MIDI */
    { L"Synth", L"FM synthesizer", G_MIDI, K_ENUM, 0, 0, 2, L"on cards without MIDI hardware",
      L"0=Off|1=On cards without MIDI hardware|2=Also on the GUS (instead of its wavetable)",
      L"The built-in General MIDI FM synthesizer. Cards that play MIDI themselves (GUS wavetable, "
      L"MPU-401, GUS MIDI port) do not get it unless 2 is chosen." },
    { L"FmBank", L"FM instrument bank", G_MIDI, K_FILE, F_FMBANK | F_LIVE, 0, 0,
      L"fw\\FMBANK.BIN (the built-in instruments where it has none)", 0,
      L"Instruments of the FM synthesizer. Create makes a bank from an AUDIONT text bank (.TXT), DMX "
      L"GENMIDI (.OP2), .WOPL, Creative .IBK or another AUDIONT bank. A name without a drive is below "
      L"system32\\drivers\\audiont." },
    { L"OplBank", L"OPL FM instrument bank", G_MIDI, K_FILE, F_ISA | F_FMBANK | F_LIVE, 0, 0,
      L"fw\\OPLBANK.BIN (DMXOPL3, General MIDI with drums)", 0,
      L"Instruments of the OPL FM chip. Banks made from OPL patches (.SBI .IBK .OP2 .WOPL) play with their "
      L"own registers; other instruments are converted. Create makes one as for the FM instrument bank." },
    { L"SynthType", L"Software synthesizer", G_MIDI, K_ENUM, F_LIVE, 0, 1, L"FM",
      L"0=FM synthesizer|1=Wavetable (GUS patch bank)",
      L"What plays MIDI on the cards without MIDI hardware: the built-in FM synthesizer, or a wavetable "
      L"synthesizer playing the instruments of a GUS patch bank in software." },
    { L"WaveBank", L"Wavetable patch bank", G_MIDI, K_FILE, F_WAVEBANK | F_LIVE, 0, 0, L"fw\\GUSBANK.BIN", 0,
      L"The GUS patch bank the software wavetable synthesizer plays. Create makes one from a SoundFont, DLS "
      L"collection or .PAT patches; GUS KB sets the size of the instruments (empty: 4096, the samples need "
      L"no GUS memory here). A name without a drive is below system32\\drivers\\audiont." },
    { L"WaveMemoryKB", L"Wavetable memory", G_MIDI, K_NUM, F_LIVE, 256, 65536, L"4096", 0,
      L"KB of memory the software wavetable synthesizer keeps instruments in; the least recently used "
      L"go when it is full." },
    { L"FmFourOp", L"FM 4-operator voices", G_MIDI, K_ENUM, F_LIVE, 0, 1, L"On", L"1=On|0=2 operators only",
      L"Instruments of a bank with 4 operators (OPL3 4-op, double voices) play with all of them; "
      L"0 plays only the first pair (half the processor time)." },
    /* playback */
    { L"LatencyMs", L"Latency", G_PLAY, K_NUM, 0, 20, 150, L"60", 0,
      L"Milliseconds the driver mixes ahead of the card (20 - 150). Lower is more responsive, higher "
      L"is safer on slow machines." },
    { L"LatencyMaxMs", L"Latency after underruns", G_PLAY, K_NUM, 0, 0, 150, L"0 (fixed)", 0,
      L"After an underrun the latency grows by 20 ms up to this (20 - 150); for systems whose DPCs come late." },
    { L"EarlyComplete", L"Early buffer return", G_PLAY, K_ENUM, 0, 0, 1, L"On",
      L"1=On|0=Off: a buffer returns once heard",
      L"On: a stream with nothing more queued gets its mixed buffers back at once (programs with little "
      L"sound queued are not choppy)." },
    { L"WaveVolumeCurve", L"Wave volume curve", G_PLAY, K_ENUM, 0, 0, 1, L"Linear amplitude",
      L"0=Linear amplitude|1=Squared", L"How waveOutSetVolume and the Wave slider scale the sound." },
    { L"InterruptMode", L"Interrupts", G_PLAY, K_ENUM, F_MODERN, 0, 1, L"Interrupt and timer",
      L"1=Interrupt and timer|0=Timer only", L"Timer only: the PCI cards are served by polling (for a card "
      L"whose interrupt does not work)." },
    { L"StandardNames", L"Device names", G_PLAY, K_ENUM, 0, 0, 1,
      L"compatible (Windows NT 3.x / 4.0), the driver's own (2000 / XP)",
      L"1=Compatible with mmdrv.dll|0=The driver's own",
      L"The names of the kernel devices (\\Device\\WaveOut0 ...). SETUP /mmdrv sets 1." },
    /* sound cards: HD Audio / AC'97 */
    { L"GenericAc97", L"Unknown AC'97 controllers", G_CARDS, K_ENUM, F_MODERN, 0, 1, L"try them",
      L"1=Try them|0=Ignore them", L"Whether PCI class 04/01 devices the driver does not know are tried as AC'97." },
    { L"Ac97InvEapd", L"AC'97 amplifier (EAPD)", G_CARDS, K_ENUM, F_MODERN, 0, 2, L"automatic",
      L"0=Normal|1=Inverted (EAPD = 1 switches on)|2=Automatic", L"Some notebooks switch their external amplifier on with EAPD = 1." },
    { L"HdaCodec", L"HD Audio codec", G_CARDS, K_NUM, F_MODERN, 0, 14, L"every codec found", 0,
      L"Force the codec address (0 - 14)." },
    { L"HdaProbeMask", L"HD Audio probe mask", G_CARDS, K_HEX, F_MODERN, 0, 0x7FFF, L"the codecs in STATESTS", 0,
      L"Bit mask of the codec addresses to probe (hexadecimal), as Linux's probe_mask." },
    { L"HdaPosBuf", L"HD Audio position", G_CARDS, K_ENUM, F_MODERN, 0, 2, L"automatic",
      L"0=LPIB register|1=DMA position buffer|2=Automatic", L"How the driver reads the play position." },
    { L"HdaImmediate", L"HD Audio commands", G_CARDS, K_ENUM, F_MODERN, 0, 2, L"automatic",
      L"0=CORB / RIRB|1=Immediate commands|2=Automatic", L"How codec commands are sent." },
    { L"HdaGpioMask", L"HD Audio GPIO mask", G_CARDS, K_HEX, F_MODERN, 0, 0xFF, L"0 (none)", 0,
      L"Codec GPIOs to drive (hexadecimal), for notebook amplifiers." },
    { L"HdaGpioDir", L"HD Audio GPIO direction", G_CARDS, K_HEX, F_MODERN, 0, 0xFF, L"the mask", 0,
      L"GPIO direction bits (hexadecimal)." },
    { L"HdaGpioData", L"HD Audio GPIO data", G_CARDS, K_HEX, F_MODERN, 0, 0xFF, L"the mask", 0,
      L"GPIO data bits (hexadecimal)." },
    { L"UncachedDma", L"Uncached DMA memory", G_CARDS, K_ENUM, F_MODERN, 0, 2, L"automatic",
      L"0=Cached|1=Uncached|2=Automatic", L"Uncached DMA memory is for controllers that do not snoop the CPU caches." },
    /* sound cards: Smart Sound / SoundWire */
    { L"Sst", L"Smart Sound DSP", G_CARDS, K_ENUM, F_MODERN, 0, 2, L"use it when the NHLT lists endpoints",
      L"0=Never (HD Audio only)|1=Use it|2=Start it even without NHLT endpoints", L"The Intel audio DSP." },
    { L"SstCodecs", L"I2S codecs", G_CARDS, K_ENUM, F_MODERN, 0, 1, L"use them", L"1=Use them|0=Do not use them",
      L"The I2S codec and amplifier drivers of the DSP." },
    { L"SstCodecPort", L"Codec SSP port", G_CARDS, K_NUM, F_MODERN, 0, 8, L"from ACPI / NHLT", 0, L"Force the codec's SSP port (port + 1)." },
    { L"SstAmpPort", L"Amplifier SSP port", G_CARDS, K_NUM, F_MODERN, 0, 8, L"from ACPI / NHLT", 0, L"Force the amplifier's SSP port (port + 1)." },
    { L"SstPlayPort", L"Playback SSP port", G_CARDS, K_NUM, F_MODERN, 0, 8, L"from ACPI / NHLT", 0, L"Force the playback SSP port (port + 1)." },
    { L"SstCodecMic", L"Codec microphone", G_CARDS, K_NUM, F_MODERN, 0, 3, L"0 (headset microphone)", 0,
      L"Codec microphone input (codec driver specific)." },
    { L"SstDmicBits", L"DMIC format", G_CARDS, K_ENUM, F_MODERN, 0, 32, L"prefer 32 bit", L"16=16 bit|32=32 bit",
      L"The NHLT blob used for the digital microphones." },
    { L"SideAmps", L"HD Audio side amplifiers", G_CARDS, K_ENUM, F_MODERN, 0, 1, L"use them", L"1=Use them|0=Do not use them",
      L"CS35L41 / CS35L56 amplifiers next to an HD Audio codec." },
    { L"SideAmpBoost", L"CS35L41 boost", G_CARDS, K_ENUM, F_MODERN, 0, 4, L"from ACPI",
      L"1=Internal|2=External with VSPK switch|3=External|4=Safe", L"Force the boost type of every CS35L41." },
    { L"SideAmpBstInd", L"CS35L41 boost inductor", G_CARDS, K_NUM, F_MODERN, 0, 10000, L"from ACPI", 0, L"nH (internal boost)." },
    { L"SideAmpBstIpk", L"CS35L41 boost peak current", G_CARDS, K_NUM, F_MODERN, 0, 10000, L"from ACPI", 0, L"mA (internal boost)." },
    { L"SideAmpBstCap", L"CS35L41 boost capacitor", G_CARDS, K_NUM, F_MODERN, 0, 1000, L"from ACPI", 0, L"uF (internal boost)." },
    { L"Sdw", L"SoundWire", G_CARDS, K_ENUM, F_MODERN, 0, 1, L"use it", L"1=Use it|0=Do not use it", L"SoundWire links and codecs." },
    { L"SdwLinkMask", L"SoundWire links", G_CARDS, K_HEX, F_MODERN, 0, 0xF, L"those in ACPI", 0, L"Bit mask of the links to use (hexadecimal)." },
    { L"SdwDmic", L"SoundWire microphones", G_CARDS, K_ENUM, F_MODERN, 0, 1, L"Off", L"1=On|0=Off",
      L"Use the internal microphones of the SoundWire codec." },
    { L"SdwRt715Mux", L"RT715 recording input", G_CARDS, K_HEX, F_MODERN, 0, 0xFF, L"45 (DMIC3 / DMIC4)", 0,
      L"ADC input selection of the RT715 (hexadecimal)." },
    { L"Cs42l43Jack", L"CS42L43 headset", G_CARDS, K_ENUM, F_MODERN, 0, 2, L"CTIA", L"0=CTIA|1=OMTP|2=3-pole", L"Headset wiring." },
    { L"Cs42l43Mic", L"CS42L43 microphone", G_CARDS, K_ENUM, F_MODERN, 0, 2, L"headset", L"0=Headset|1=PDM 1|2=PDM 2", L"Recording input." },
    { L"Cs42l43Spk", L"CS42L43 speaker", G_CARDS, K_ENUM, F_MODERN, 0, 1, L"On", L"1=On|0=Off", L"The speaker output." },
    /* USB audio, system */
    { L"UsbAudio", L"USB audio", G_CARDS, K_ENUM, F_MODERN, 0, 1, L"use it", L"1=Use it|0=Do not use it",
      L"USB Audio 1.0 / 2.0 devices (through USBNT on NT 3.x / 4.0)." },
    { L"RelocateBars", L"PCI memory above 4 GB", G_SYS, K_ENUM, F_MODERN, 0, 3, L"every device, when the kernel cannot map it",
      L"0=Leave it|1=Move the sound controllers|2=Move every device below 4 GB when the kernel cannot map above|3=Always move",
      L"Moves PCI memory the kernel cannot reach (NT 3.x / 4.0, 32-bit 2000 / XP without PAE)." },
    { L"MaxPciBus", L"Last PCI bus", G_SYS, K_NUM, F_MODERN, 0, 255, L"255", 0, L"The highest PCI bus number scanned." },
    { L"AcpiRsdp", L"ACPI RSDP address", G_SYS, K_HEX, F_MODERN, 0, 0xFFFFFFFF, L"found in the BIOS area", 0,
      L"Physical address of the ACPI RSDP (hexadecimal), for UEFI machines whose RSDP is not in the BIOS area." },
    { L"RegisterWinmm", L"Register with WinMM", G_SYS, K_ENUM, F_NT5, 0, 1, L"Yes", L"1=Yes|0=No",
      L"Windows 2000 / XP: whether audiont.sys writes its Drivers32 entries." },
    { L"DeviceNames", L"Device Manager name", G_SYS, K_ENUM, F_NT5, 0, 1, L"the card's own", L"1=The card's own|0=The INF's",
      L"Windows 2000 / XP: the name Device Manager shows." },
};
#define NSET (sizeof(g_Set) / sizeof(g_Set[0]))

typedef struct { BOOL Set; DWORD Val; WCHAR Str[MAX_PATH]; } VAL;
static VAL g_Cur[NSET], g_Old[NSET];

#define ID_LIST   10
#define ID_TITLE  11
#define ID_HELP   12
#define ID_COMBO  13
#define ID_EDIT   14
#define ID_DEF    15
#define ID_BROWSE 16
#define ID_CREATE 17
#define ID_KBL    18
#define ID_KB     19
#define ID_STATUS 20
#define ID_NOTE   21
#define ID_VALL   22
#define ID_MIXER  23
#define ID_UNINST 24

static HWND g_W, g_List, g_Title, g_Help, g_Combo, g_Edit, g_Def, g_Browse, g_Create, g_KbL, g_Kb, g_Status, g_ValL;
static HINSTANCE g_Inst;
static HFONT g_Font;
static HBRUSH g_Face;
static int g_Sel = -1;                    /* setting shown, -1: none */
static BOOL g_Done, g_Saved, g_MixerButton;

static BOOL Nt5(void) { return (GetVersion() & 0xFF) >= 5; }

static BOOL Visible(const SETTING *s)
{
    if ((s->Flags & F_ISA) && Nt5()) return FALSE;
    if ((s->Flags & F_NT5) && !Nt5()) return FALSE;
#ifndef AUDIONT_MODERN
    if (s->Flags & F_MODERN) return FALSE;
#endif
    return TRUE;
}

/* choice k of an enum: value and label (in lab) */
static BOOL Choice(const SETTING *s, int k, DWORD *val, WCHAR *lab, int max)
{
    const WCHAR *p = s->Choices;
    int i;
    while (p && k--) { while (*p && *p != '|') p++; if (*p) p++; else p = 0; }
    if (!p || !*p) return FALSE;
    *val = 0;
    while (*p >= '0' && *p <= '9') *val = *val * 10 + (*p++ - '0');
    if (*p == '=') p++;
    for (i = 0; i < max - 1 && *p && *p != '|'; i++) lab[i] = *p++;
    lab[i] = 0;
    return TRUE;
}

static void ValueText(int i, WCHAR *t)
{
    const SETTING *s = &g_Set[i];
    const VAL *v = &g_Cur[i];
    WCHAR lab[96];
    DWORD x;
    int k;
    if (!v->Set) { wsprintfW(t, L"default"); return; }
    switch (s->Kind) {
    case K_ENUM:
        for (k = 0; Choice(s, k, &x, lab, 96); k++) if (x == v->Val) { lstrcpyW(t, lab); return; }
        wsprintfW(t, L"%u", (unsigned)v->Val);
        return;
    case K_NUM: wsprintfW(t, L"%u", (unsigned)v->Val); return;
    case K_HEX: wsprintfW(t, L"%Xh", (unsigned)v->Val); return;
    default: lstrcpyW(t, v->Str); return;
    }
}

/* ---- file names: NT paths in the registry, Win32 paths in the window */
static void AudiontDir(WCHAR *d)
{
    GetSystemDirectoryW(d, MAX_PATH);
    lstrcatW(d, L"\\drivers\\audiont\\");
}
static BOOL PrefixI(const WCHAR *s, const WCHAR *p) { while (*p) { if ((*s | 32) != (*p | 32)) return FALSE; s++; p++; } return TRUE; }

static void RegToShown(const WCHAR *r, WCHAR *t)
{
    WCHAR w[MAX_PATH];
    if (PrefixI(r, L"\\DosDevices\\")) lstrcpyW(t, r + 12);
    else if (PrefixI(r, L"\\??\\")) lstrcpyW(t, r + 4);
    else if (PrefixI(r, L"\\SystemRoot\\")) { GetWindowsDirectoryW(w, MAX_PATH); wsprintfW(t, L"%s\\%s", w, r + 12); }
    else lstrcpyW(t, r);
}
static void ShownToReg(const WCHAR *t, WCHAR *r)
{
    WCHAR d[MAX_PATH];
    AudiontDir(d);
    if (PrefixI(t, d)) lstrcpyW(r, t + lstrlenW(d));
    else if (t[0] && t[1] == ':') wsprintfW(r, L"\\DosDevices\\%s", t);
    else lstrcpyW(r, t);
}

static void Load(void)
{
    HKEY k;
    unsigned i;
    memset(g_Cur, 0, sizeof(g_Cur));
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, PARAM_KEY, 0, KEY_READ, &k)) {
        for (i = 0; i < NSET; i++) {
            DWORD type, len;
            WCHAR buf[MAX_PATH];
            if (g_Set[i].Kind == K_FILE) {
                len = sizeof(buf) - 2;
                if (!RegQueryValueExW(k, g_Set[i].Name, 0, &type, (BYTE *)buf, &len) && type == REG_SZ && len > 2) {
                    buf[len / 2] = 0;
                    RegToShown(buf, g_Cur[i].Str);
                    g_Cur[i].Set = TRUE;
                }
            } else {
                DWORD v;
                len = 4;
                if (!RegQueryValueExW(k, g_Set[i].Name, 0, &type, (BYTE *)&v, &len) && type == REG_DWORD && len == 4) {
                    g_Cur[i].Val = v;
                    g_Cur[i].Set = TRUE;
                }
            }
        }
        RegCloseKey(k);
    }
    memcpy(g_Old, g_Cur, sizeof(g_Cur));
}

static BOOL Changed(int i)
{
    const VAL *a = &g_Cur[i], *b = &g_Old[i];
    if (a->Set != b->Set) return TRUE;
    if (!a->Set) return FALSE;
    return g_Set[i].Kind == K_FILE ? lstrcmpiW(a->Str, b->Str) != 0 : a->Val != b->Val;
}

/* writes what changed; 0 = nothing, 1 = saved, 2 = a restart is needed, -1 = no access */
static int Save(void)
{
    HKEY k;
    DWORD disp;
    unsigned i;
    int r = 0;
    for (i = 0; i < NSET; i++) if (Changed(i)) break;
    if (i == NSET) return 0;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, PARAM_KEY, 0, 0, 0, KEY_ALL_ACCESS, 0, &k, &disp)) return -1;
    for (i = 0; i < NSET; i++) {
        if (!Changed(i)) continue;
        if (!g_Cur[i].Set) RegDeleteValueW(k, g_Set[i].Name);
        else if (g_Set[i].Kind == K_FILE) {
            WCHAR reg[MAX_PATH + 16];
            ShownToReg(g_Cur[i].Str, reg);
            RegSetValueExW(k, g_Set[i].Name, 0, REG_SZ, (const BYTE *)reg, (lstrlenW(reg) + 1) * 2);
        } else RegSetValueExW(k, g_Set[i].Name, 0, REG_DWORD, (const BYTE *)&g_Cur[i].Val, 4);
        r = r == 2 || !(g_Set[i].Flags & F_LIVE) ? 2 : 1;
    }
    RegCloseKey(k);
    memcpy(g_Old, g_Cur, sizeof(g_Cur));
    return r;
}

/* ---- the list */
static void ItemText(int i, WCHAR *t)
{
    WCHAR v[MAX_PATH];
    ValueText(i, v);
    wsprintfW(t, L"    %s: %s", g_Set[i].Label, v);
}

static void FillList(void)
{
    int g;
    unsigned i;
    WCHAR t[MAX_PATH + 64];
    SendMessageW(g_List, LB_RESETCONTENT, 0, 0);
    for (g = 0; g < G_COUNT; g++) {
        int head = -1;
        for (i = 0; i < NSET; i++) {
            LRESULT n;
            if (g_Set[i].Group != g || !Visible(&g_Set[i])) continue;
            if (head < 0) {
                wsprintfW(t, L"%s", g_Group[g]);
                head = (int)SendMessageW(g_List, LB_ADDSTRING, 0, (LPARAM)t);
                SendMessageW(g_List, LB_SETITEMDATA, head, (LPARAM)(1000 + g));
            }
            ItemText(i, t);
            n = SendMessageW(g_List, LB_ADDSTRING, 0, (LPARAM)t);
            SendMessageW(g_List, LB_SETITEMDATA, n, (LPARAM)i);
        }
    }
}

static int ListIndexOf(int set)
{
    int n = (int)SendMessageW(g_List, LB_GETCOUNT, 0, 0), k;
    for (k = 0; k < n; k++) if ((int)SendMessageW(g_List, LB_GETITEMDATA, k, 0) == set) return k;
    return -1;
}

static void UpdateItem(int i)
{
    WCHAR t[MAX_PATH + 64];
    int k = ListIndexOf(i), sel = (int)SendMessageW(g_List, LB_GETCURSEL, 0, 0);
    if (k < 0) return;
    ItemText(i, t);
    SendMessageW(g_List, LB_DELETESTRING, k, 0);
    SendMessageW(g_List, LB_INSERTSTRING, k, (LPARAM)t);
    SendMessageW(g_List, LB_SETITEMDATA, k, (LPARAM)i);
    if (sel == k) SendMessageW(g_List, LB_SETCURSEL, k, 0);
}

/* ---- the value controls */
static DWORD ParseNum(const WCHAR *t, BOOL hex, BOOL *ok)
{
    DWORD v = 0;
    int any = 0;
    while (*t == ' ') t++;
    if (hex && t[0] == '0' && (t[1] | 32) == 'x') t += 2;
    for (; *t; t++) {
        int d = *t >= '0' && *t <= '9' ? *t - '0' : hex && (*t | 32) >= 'a' && (*t | 32) <= 'f' ? (*t | 32) - 'a' + 10 : -1;
        if (d < 0) break;
        v = v * (hex ? 16 : 10) + d;
        any = 1;
    }
    if (hex && (*t | 32) == 'h') t++;
    while (*t == ' ') t++;
    *ok = any && !*t;
    return v;
}

/* the control's value -> g_Cur[g_Sel] */
static void Commit(void)
{
    const SETTING *s;
    VAL *v;
    WCHAR t[MAX_PATH];
    if (g_Sel < 0) return;
    s = &g_Set[g_Sel];
    v = &g_Cur[g_Sel];
    if (s->Kind == K_ENUM) {
        LRESULT k = SendMessageW(g_Combo, CB_GETCURSEL, 0, 0);
        DWORD x;
        WCHAR lab[96];
        if (k <= 0) v->Set = FALSE;
        else if (Choice(s, (int)k - 1, &x, lab, 96)) { v->Set = TRUE; v->Val = x; }
    } else {
        GetWindowTextW(g_Edit, t, MAX_PATH);
        if (s->Kind == K_FILE) {
            WCHAR *p = t;
            int n;
            while (*p == ' ') p++;
            n = lstrlenW(p);
            while (n && p[n - 1] == ' ') p[--n] = 0;
            v->Set = *p != 0;
            lstrcpyW(v->Str, p);
        } else {
            BOOL ok;
            DWORD x = ParseNum(t, s->Kind == K_HEX, &ok);
            if (!t[0]) v->Set = FALSE;
            else if (ok) {
                if (x < s->Min) x = s->Min;
                if (x > s->Max) x = s->Max;
                v->Set = TRUE; v->Val = x;
            }
        }
    }
    UpdateItem(g_Sel);
}

static void Show(int i)
{
    const SETTING *s;
    WCHAR t[1024], lab[96];
    DWORD x;
    int k, sel = 0;
    BOOL bank;
    g_Sel = i;
    SetWindowTextW(g_Status, L"");
    if (i >= 1000) {                                   /* a group */
        SetWindowTextW(g_Title, g_Group[i - 1000]);
        SetWindowTextW(g_Help, g_GroupHelp[i - 1000]);
        ShowWindow(g_ValL, SW_HIDE); ShowWindow(g_Combo, SW_HIDE); ShowWindow(g_Edit, SW_HIDE);
        ShowWindow(g_Def, SW_HIDE); ShowWindow(g_Browse, SW_HIDE); ShowWindow(g_Create, SW_HIDE);
        ShowWindow(g_KbL, SW_HIDE); ShowWindow(g_Kb, SW_HIDE);
        g_Sel = -1;
        return;
    }
    s = &g_Set[i];
    wsprintfW(t, L"%s (%s)", s->Label, s->Name);
    SetWindowTextW(g_Title, t);
    wsprintfW(t, L"%s\r\n\r\nDefault: %s.", s->Help, s->Def);
    SetWindowTextW(g_Help, t);
    ShowWindow(g_ValL, SW_SHOW);
    ShowWindow(g_Def, SW_SHOW);
    if (s->Kind == K_ENUM) {
        SendMessageW(g_Combo, CB_RESETCONTENT, 0, 0);
        wsprintfW(t, L"Default (%s)", s->Def);
        SendMessageW(g_Combo, CB_ADDSTRING, 0, (LPARAM)t);
        for (k = 0; Choice(s, k, &x, lab, 96); k++) {
            wsprintfW(t, L"%u: %s", (unsigned)x, lab);
            SendMessageW(g_Combo, CB_ADDSTRING, 0, (LPARAM)t);
            if (g_Cur[i].Set && g_Cur[i].Val == x) sel = k + 1;
        }
        SendMessageW(g_Combo, CB_SETCURSEL, sel, 0);
        ShowWindow(g_Edit, SW_HIDE);
        ShowWindow(g_Combo, SW_SHOW);
        SetWindowTextW(g_ValL, L"Value:");
    } else {
        if (!g_Cur[i].Set) t[0] = 0;
        else if (s->Kind == K_NUM) wsprintfW(t, L"%u", (unsigned)g_Cur[i].Val);
        else if (s->Kind == K_HEX) wsprintfW(t, L"%X", (unsigned)g_Cur[i].Val);
        else lstrcpyW(t, g_Cur[i].Str);
        SetWindowTextW(g_Edit, t);
        ShowWindow(g_Combo, SW_HIDE);
        ShowWindow(g_Edit, SW_SHOW);
        if (s->Kind == K_FILE) SetWindowTextW(g_ValL, L"File (empty: default):");
        else if (s->Kind == K_HEX) {
            wsprintfW(t, L"Value, hexadecimal %X - %X (empty: default):", (unsigned)s->Min, (unsigned)s->Max);
            SetWindowTextW(g_ValL, t);
        } else {
            wsprintfW(t, L"Value, %u - %u (empty: default):", (unsigned)s->Min, (unsigned)s->Max);
            SetWindowTextW(g_ValL, t);
        }
    }
    bank = (s->Flags & (F_GUSBANK | F_FMBANK | F_WAVEBANK)) != 0;
    ShowWindow(g_Browse, s->Kind == K_FILE ? SW_SHOW : SW_HIDE);
    ShowWindow(g_Create, bank ? SW_SHOW : SW_HIDE);
    ShowWindow(g_KbL, (s->Flags & (F_GUSBANK | F_WAVEBANK)) ? SW_SHOW : SW_HIDE);
    ShowWindow(g_Kb, (s->Flags & (F_GUSBANK | F_WAVEBANK)) ? SW_SHOW : SW_HIDE);
}

/* ---- files */
static BOOL AskFile(BOOL save, const WCHAR *filter, const WCHAR *title, const WCHAR *initDir, WCHAR *name)
{
    OPENFILENAMEW o;
    memset(&o, 0, sizeof(o));
    /* the size of NT 3.1 - 4.0 (the struct grew in 2000; older comdlg32 refuse other sizes) */
    o.lStructSize = OPENFILENAME_SIZE_VERSION_400W;
    o.hwndOwner = g_W;
    o.lpstrFilter = filter;
    o.nFilterIndex = 1;
    o.lpstrFile = name;
    o.nMaxFile = MAX_PATH;
    o.lpstrInitialDir = initDir;
    o.lpstrTitle = title;
    o.lpstrDefExt = save ? L"BIN" : 0;
    o.Flags = OFN_HIDEREADONLY | OFN_PATHMUSTEXIST | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o)) return TRUE;
    if (CommDlgExtendedError()) {
        WCHAR t[96];
        wsprintfW(t, L"The file dialog failed (error %x).", (unsigned)CommDlgExtendedError());
        MessageBoxW(g_W, t, L"AUDIONT Settings", MB_OK | MB_ICONSTOP);
    }
    return FALSE;
}

static void Browse(void)
{
    WCHAR name[MAX_PATH], dir[MAX_PATH];
    AudiontDir(dir);
    lstrcatW(dir, L"fw");
    name[0] = 0;
    if (!AskFile(FALSE, L"Banks (*.bin)\0*.bin\0All files (*.*)\0*.*\0", L"Instrument bank", dir, name)) return;
    SetWindowTextW(g_Edit, name);
    Commit();
}

/* runs audbank.exe (next to this program) with its output in a temporary file; the
   window stays painted meanwhile */
static BOOL RunBank(WCHAR *args, char *out, int outMax)
{
    WCHAR exe[MAX_PATH], cmd[3 * MAX_PATH + 64], tmp[MAX_PATH], tdir[MAX_PATH];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    SECURITY_ATTRIBUTES sa;
    HANDLE f;
    DWORD code = 1, got = 0, n;
    int k;
    MSG m;
    GetModuleFileNameW(g_Inst, exe, MAX_PATH);
    for (k = lstrlenW(exe); k > 0 && exe[k - 1] != '\\'; k--) ;
    exe[k] = 0;
    lstrcatW(exe, L"audbank.exe");
    if (GetFileAttributesW(exe) == 0xFFFFFFFF) { lstrcpyA(out, "audbank.exe is missing (it belongs next to this program)"); return FALSE; }
    wsprintfW(cmd, L"\"%s\" %s", exe, args);
    GetTempPathW(MAX_PATH, tdir);
    if (!GetTempFileNameW(tdir, L"AUD", 0, tmp)) { GetWindowsDirectoryW(tmp, MAX_PATH); lstrcatW(tmp, L"\\AUDBANK.TMP"); }
    sa.nLength = sizeof(sa); sa.lpSecurityDescriptor = 0; sa.bInheritHandle = TRUE;
    f = CreateFileW(tmp, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, 0, 0);
    if (f == INVALID_HANDLE_VALUE) { wsprintfA(out, "cannot create a temporary file"); return FALSE; }
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = f; si.hStdOutput = f; si.hStdError = f;
    if (!CreateProcessW(exe, cmd, 0, 0, TRUE, DETACHED_PROCESS, 0, 0, &si, &pi)) {
        wsprintfA(out, "cannot start audbank.exe (error %u)", (unsigned)GetLastError());
        CloseHandle(f); DeleteFileW(tmp);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    EnableWindow(g_W, FALSE);
    while (WaitForSingleObject(pi.hProcess, 100) == WAIT_TIMEOUT)
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    EnableWindow(g_W, TRUE);
    SetActiveWindow(g_W);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    /* the last lines of what it wrote (the progress dots are left out) */
    n = SetFilePointer(f, 0, 0, FILE_END);
    SetFilePointer(f, n > (DWORD)outMax - 1 ? n - (outMax - 1) : 0, 0, FILE_BEGIN);
    ReadFile(f, out, outMax - 1, &got, 0);
    out[got] = 0;
    CloseHandle(f);
    DeleteFileW(tmp);
    {
        /* without the lines of progress dots */
        char *r = out, *w = out;
        while (*r) {
            char *e = r;
            BOOL dots = TRUE;
            while (*e && *e != '\n') { if (*e != '.' && *e != '\r') dots = FALSE; e++; }
            if (*e) e++;
            if (!dots) while (r < e) *w++ = *r++;
            r = e;
        }
        *w = 0;
    }
    return code == 0;
}

static void Create(void)
{
    const SETTING *s = &g_Set[g_Sel];
    BOOL gus = (s->Flags & (F_GUSBANK | F_WAVEBANK)) != 0;
    WCHAR src[MAX_PATH], dst[MAX_PATH], dir[MAX_PATH], args[3 * MAX_PATH], kb[16];
    static char out[2048];
    WCHAR msg[2200];
    AudiontDir(dir);
    lstrcatW(dir, L"fw");
    src[0] = 0;
    if (!AskFile(FALSE, gus ? L"Instrument sets (*.sf2;*.dls;*.cfg;*.ini)\0*.sf2;*.dls;*.cfg;*.ini\0All files (*.*)\0*.*\0"
                            : L"FM banks (*.txt;*.op2;*.wopl;*.ibk;*.bin)\0*.txt;*.op2;*.wopl;*.ibk;*.bin\0All files (*.*)\0*.*\0",
                 gus ? L"Make a GUS bank from" : L"Make an FM bank from", 0, src)) return;
    lstrcpyW(dst, (s->Flags & F_WAVEBANK) ? L"WAVEUSER.BIN" : gus ? L"GUSUSER.BIN" : !lstrcmpW(s->Name, L"OplBank") ? L"OPLUSER.BIN" : L"FMUSER.BIN");
    if (!AskFile(TRUE, L"Banks (*.bin)\0*.bin\0", L"Save the bank as", dir, dst)) return;
    kb[0] = 0;
    if (gus) GetWindowTextW(g_Kb, kb, 16);
    if ((s->Flags & F_WAVEBANK) && !kb[0]) lstrcpyW(kb, L"4096");      /* no GUS memory to fit */
    if (gus && kb[0]) wsprintfW(args, L"gus \"%s\" \"%s\" /size=%s", dst, src, kb);
    else wsprintfW(args, gus ? L"gus \"%s\" \"%s\"" : L"fm \"%s\" \"%s\"", dst, src);
    SetWindowTextW(g_Status, L"Making the bank ...");
    UpdateWindow(g_Status);
    if (RunBank(args, out, sizeof(out))) {
        SetWindowTextW(g_Edit, dst);
        Commit();
        SetWindowTextW(g_Status, L"Bank made; OK uses it.");
        MultiByteToWideChar(CP_ACP, 0, out, -1, msg, 2200);
        MessageBoxW(g_W, msg, L"AUDIONT Bank maker", MB_OK | MB_ICONINFORMATION);
        SetFocus(GetDlgItem(g_W, IDOK));              /* Enter saves it */
    } else {
        SetWindowTextW(g_Status, L"The bank was not made.");
        MultiByteToWideChar(CP_ACP, 0, out, -1, msg, 2200);
        MessageBoxW(g_W, msg, L"AUDIONT Bank maker", MB_OK | MB_ICONSTOP);
        SetFocus(g_Create);
    }
}

static void Apply(BOOL close)
{
    int r;
    Commit();
    r = Save();
    if (r < 0) {
        MessageBoxW(g_W, L"The settings could not be saved: only an administrator can change them.",
                    L"AUDIONT Settings", MB_OK | MB_ICONSTOP);
        return;
    }
    if (r > 0) g_Saved = TRUE;
    if (r == 2)
        MessageBoxW(g_W, L"Restart Windows NT for the new settings to take effect.", L"AUDIONT Settings", MB_OK | MB_ICONINFORMATION);
    if (close) DestroyWindow(g_W);
}

/* runs a program of AUDIONT: next to this one, or (sys) in system32 */
static BOOL Launch(BOOL sys, const WCHAR *exe, const WCHAR *args)
{
    WCHAR path[MAX_PATH], cmd[2 * MAX_PATH];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    int k;
    if (sys) GetSystemDirectoryW(path, MAX_PATH);
    else {
        GetModuleFileNameW(g_Inst, path, MAX_PATH);
        for (k = lstrlenW(path); k > 0 && path[k - 1] != '\\'; k--) ;
        path[k ? k - 1 : 0] = 0;
    }
    lstrcatW(path, L"\\");
    lstrcatW(path, exe);
    wsprintfW(cmd, L"\"%s\"%s", path, args);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessW(path, cmd, 0, 0, FALSE, 0, 0, 0, &si, &pi)) {
        WCHAR t[MAX_PATH + 64];
        wsprintfW(t, L"Cannot start %s (error %u).", path, (unsigned)GetLastError());
        MessageBoxW(g_W, t, L"AUDIONT Settings", MB_OK | MB_ICONSTOP);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

/* ---- the window */
static HWND Ctl(const WCHAR *cls, const WCHAR *text, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_W, (HMENU)(UINT_PTR)id, g_Inst, 0);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_Font, 0);
    return c;
}

static LRESULT CALLBACK SetProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        g_W = h;
        g_List = Ctl(L"LISTBOX", 0, WS_BORDER | WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY, 8, 8, 250, 334, ID_LIST);
        g_Title = Ctl(L"STATIC", L"", SS_LEFT, 270, 8, 350, 18, ID_TITLE);
        g_Help = Ctl(L"STATIC", L"", SS_LEFT, 270, 30, 350, 150, ID_HELP);
        g_ValL = Ctl(L"STATIC", L"Value:", SS_LEFT, 270, 186, 350, 16, ID_VALL);
        g_Combo = Ctl(L"COMBOBOX", 0, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 270, 204, 350, 200, ID_COMBO);
        g_Edit = Ctl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 270, 204, 350, 22, ID_EDIT);
        g_Def = Ctl(L"BUTTON", L"&Default", BS_PUSHBUTTON | WS_TABSTOP, 270, 236, 72, 24, ID_DEF);
        g_Browse = Ctl(L"BUTTON", L"&Browse...", BS_PUSHBUTTON | WS_TABSTOP, 348, 236, 80, 24, ID_BROWSE);
        g_Create = Ctl(L"BUTTON", L"&Create...", BS_PUSHBUTTON | WS_TABSTOP, 434, 236, 80, 24, ID_CREATE);
        g_KbL = Ctl(L"STATIC", L"GUS KB:", SS_RIGHT, 518, 240, 50, 16, ID_KBL);
        g_Kb = Ctl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 572, 236, 48, 22, ID_KB);
        g_Status = Ctl(L"STATIC", L"", SS_LEFT, 270, 270, 350, 36, ID_STATUS);
        Ctl(L"STATIC", L"Most settings take effect when Windows NT is restarted; the banks and "
                       L"4-operator voices when a program next opens the MIDI device.",
            SS_LEFT, 270, 308, 350, 32, ID_NOTE);
        Ctl(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 384, 350, 74, 26, IDOK);
        Ctl(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 465, 350, 74, 26, IDCANCEL);
        Ctl(L"BUTTON", L"&Apply", BS_PUSHBUTTON | WS_TABSTOP, 546, 350, 74, 26, 2000);
        /* what the AUDIONT program group has, for an installation without it */
        if (g_MixerButton) Ctl(L"BUTTON", L"&Mixer...", BS_PUSHBUTTON | WS_TABSTOP, 8, 350, 80, 26, ID_MIXER);
        Ctl(L"BUTTON", L"&Uninstall...", BS_PUSHBUTTON | WS_TABSTOP, g_MixerButton ? 94 : 8, 350, 88, 26, ID_UNINST);
        Load();
        FillList();
        SendMessageW(g_List, LB_SETCURSEL, 0, 0);
        Show((int)SendMessageW(g_List, LB_GETITEMDATA, 0, 0));
        return 0;
    case WM_COMMAND: {
        UINT id = LOWORD(wp), code = HIWORD(wp);
        if (id == ID_LIST && code == LBN_SELCHANGE) {
            LRESULT k = SendMessageW(g_List, LB_GETCURSEL, 0, 0);
            int i;
            if (k == LB_ERR) return 0;
            i = (int)SendMessageW(g_List, LB_GETITEMDATA, k, 0);
            if (i == g_Sel) return 0;
            Commit();
            k = SendMessageW(g_List, LB_GETCURSEL, 0, 0);   /* the item may have been replaced */
            Show((int)SendMessageW(g_List, LB_GETITEMDATA, k, 0));
        } else if (id == ID_COMBO && code == CBN_SELCHANGE) Commit();
        else if (id == ID_EDIT && code == EN_KILLFOCUS) Commit();
        else if (id == ID_DEF && g_Sel >= 0) {
            g_Cur[g_Sel].Set = FALSE;
            UpdateItem(g_Sel);
            Show(g_Sel);
        } else if (id == ID_BROWSE && g_Sel >= 0) Browse();
        else if (id == ID_CREATE && g_Sel >= 0) Create();
        else if (id == ID_MIXER) Launch(FALSE, L"audmix.exe", L"");
        else if (id == ID_UNINST) {
            if (Launch(TRUE, L"audsetup.exe", L" /u")) DestroyWindow(h);
        }
        else if (id == IDOK) Apply(TRUE);
        else if (id == 2000) Apply(FALSE);
        else if (id == IDCANCEL) DestroyWindow(h);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        SetBkColor((HDC)wp, GetSysColor(COLOR_BTNFACE));
        SetTextColor((HDC)wp, GetSysColor(COLOR_BTNTEXT));
        return (LRESULT)g_Face;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        g_Done = TRUE;
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

BOOL SettingsRun(HWND owner, HINSTANCE inst, BOOL mixerButton)
{
    static BOOL reg;
    WNDCLASSW wc;
    RECT rc;
    MSG msg;
    HWND h;
    int x, y;
    g_Inst = inst;
    g_MixerButton = mixerButton;
    g_Done = g_Saved = FALSE;
    g_Sel = -1;
    g_Font = (HFONT)GetStockObject(ANSI_VAR_FONT);
    if (!g_Face) g_Face = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
    if (!reg) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = SetProc;
        wc.hInstance = inst;
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        if (!wc.hIcon) wc.hIcon = LoadIconW(0, (LPCWSTR)IDI_APPLICATION);
        wc.hCursor = LoadCursorW(0, (LPCWSTR)IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"AudiontSettings";
        RegisterClassW(&wc);
        reg = TRUE;
    }
    rc.left = 0; rc.top = 0; rc.right = 628; rc.bottom = 384;
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE);
    x = (GetSystemMetrics(SM_CXSCREEN) - (rc.right - rc.left)) / 2;
    y = (GetSystemMetrics(SM_CYSCREEN) - (rc.bottom - rc.top)) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    h = CreateWindowExW(0, L"AudiontSettings", L"AUDIONT Settings", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                        x, y, rc.right - rc.left, rc.bottom - rc.top, owner, 0, inst, 0);
    if (!h) return FALSE;
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(h, SW_SHOW);
    UpdateWindow(h);
    SetFocus(g_List);
    while (!g_Done) {
        if (GetMessageW(&msg, 0, 0, 0) <= 0) { PostQuitMessage((int)msg.wParam); break; }
        if (!IsDialogMessageW(h, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    if (owner) { EnableWindow(owner, TRUE); SetActiveWindow(owner); }
    return g_Saved;
}
