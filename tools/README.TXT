AUDIONT 1.3 - sound for Windows NT 3.1 - 4.0: PC speaker, LPT DACs, Gravis
              UltraSound, MPU-401; and AC'97, HD Audio, Smart Sound,
              USB Audio (NT 3.1 - XP)
==============================================================================
@PACKAGE@

AUDIONT comes in two packages:
   AUDIONT-1.3.zip         the cards below, Windows NT 3.1 - 4.0
   AUDIONT-1.3-MODERN.zip  the cards below and AC'97, HD Audio, Intel Smart
                           Sound and USB Audio (NT 3.1 - 4.0), with the
                           audio DSP firmware (FW) and the Windows 2000 / XP
                           drivers (2KXP; those have only the PCI / USB cards)

SOUND CARDS
-----------
 - PC speaker (pulse-width modulation, 18 kHz) and LPT DACs: Covox Speech
   Thing and compatibles, stereo LPT DAC, FTL, SoundJr, Disney Sound Source.
   A Covox cannot be detected: choose it in the settings (or SETUP
   /lptdac=covox, stereo, soundjr [/lptport=378]). The Disney Sound Source
   and the FTL adapter are found. Clocked by the PC's timer (IRQ 0): single
   processor, standard HAL.
 - Gravis UltraSound (classic, MAX, ACE): wave out, and for MIDI its wavetable
   synthesizer (FW\GUSBANK.BIN / GUSBANKS.BIN, FreePats) and its MIDI port.
 - MPU-401 at 330h (standalone, Sound Blaster 16 / AWE ...): MIDI out to the
   instrument connected to it.
 - Yamaha OPL2 / OPL3 FM chip at 388h (AdLib, every Sound Blaster, Pro Audio
   Spectrum ...): General MIDI on the chip with FW\OPLBANK.BIN (DMXOPL3) or any
   FM bank; OPL patches play with their own registers. Turn it off (setting
   "OPL FM synthesizer") when Windows NT's own AdLib driver is installed.
 - The software synthesizer plays MIDI on the PC speaker and the LPT DACs (and
   on the cards of the modern package): the FM synthesizer, whose instruments
   FW\FMBANK.BIN (2 or 4 operators) can replace, or a wavetable synthesizer
   that plays a GUS patch bank (FW\GUSBANK.BIN or another) in software
   (setting "Software synthesizer").

SETTINGS
--------
Control Panel -> Drivers -> AUDIONT sound driver -> Setup (Windows NT 4.0:
Multimedia -> Devices -> Properties -> Settings) shows every setting of the
driver with what it does; "Default" takes a setting back to the driver's
default. Its Mixer and Uninstall buttons open the AUDIONT Mixer and remove
AUDIONT. The mixer's Settings button opens it too, and so do the optional
extras (SETUP asks; /icons adds them, /stock leaves them out): an AUDIONT
group in Program Manager and an AUDIONT icon in Control Panel. Without the
extras Windows looks as it did, with everything usable. Most settings take effect when Windows NT is
restarted; the instrument banks when a program next opens the MIDI device.
The settings are in HKLM\SYSTEM\CurrentControlSet\Services\audiont\Parameters.
SETUP sets those of the cards above too:
     PcSpeaker /speaker=on|off     LptDac /lptdac=none|covox|stereo|disney|soundjr|ftl
     LptPort /lptport=378          Gus /gus=on|off  GusPort /gusport=  GusDma /gusdma=
     Mpu401 /mpu=on|off  MpuPort /mpuport=330      Synth /synth=0|1|2
     PitRate /pitrate=18000

INSTRUMENT BANKS
----------------
In the settings, "GUS patch bank" or "FM instrument bank" -> Create makes a
bank and uses it. AUDBANK.EXE does the same on the command line:

   AUDBANK GUS OUT.BIN SOURCE [/size=KB]
      SOURCE: a SoundFont (.SF2), a DLS collection (.DLS), or Gravis .PAT
      patches with a Timidity .CFG or an ULTRASND.INI style list (.INI).
      /size: the GUS memory the bank is made for (256, 512, 768, 1024 ...
      KB); without it, that of the installed GUS (1024 when none is found).
      The samples are resampled and cut so that the instruments of a song
      fit the card. /kb=, /samples=, /rate= set the KB per instrument, the
      samples per instrument and the highest sample rate themselves.
   AUDBANK FM OUT.BIN IN [IN ...] [/text]
      IN: TOOLS\FMBANK.TXT (the built-in instruments as text, to change),
      DMX GENMIDI .OP2, .WOPL (2 and 4 operators), .IBK, FILE.SBI@N, or an
      AUDIONT bank; later inputs replace instruments of earlier ones.
   AUDBANK INFO FILE.BIN    what a bank holds
INSTALLATION
------------
1. Copy this folder to the NT machine.
2. Run SETUP.EXE as Administrator. Everything is automatic: the files are
   copied, the kernel service and the multimedia driver entries are created,
   the MIDI Mapper is routed to the built-in synthesizer, the DSP firmware is
   copied; setup asks whether to add the optional AUDIONT group and Control
   Panel icon (No keeps Windows looking stock).
3. Answer "Yes" to "Restart now?". After the restart sound works.

Windows 2000 / XP: run SETUP.EXE as Administrator. The driver is installed
with Plug and Play on the sound controllers (instead of Windows' own driver)
and on USBNT's "USBNT USB Audio" device; no restart is needed. On XP x64 the
64 bit part is installed automatically by 2KXP\AMD64\SETUP.EXE (64 bit
AUDIONT.DLL for 64 bit programs). The driver is unsigned: XP asks "Continue
Anyway" once per device. SETUP /u gives the controllers back to Windows'
drivers.

Command line options:
   SETUP /u         uninstall
   SETUP /s         silent install (no messages, no restart)
   SETUP /s /r      silent install and restart
   SETUP /mmdrv     use Windows' mmdrv.dll instead of audiont.dll
   SETUP /nomapper  leave the MIDI Mapper setting alone
   SETUP /icons     add the AUDIONT program group and Control Panel icon
                    (/group, /cpl: one of them) without asking
   SETUP /stock     no extras, without asking (the default of /s)

Files
   AUDIONT.SYS   kernel driver  (%SystemRoot%\system32\drivers)
   AUDIONT.DLL   user mode multimedia driver (wave/midi/aux/mixer)
   AUDMIX.EXE    mixer (works on every version, NT 3.1 included)
   AUDIONT.CPL   Control Panel applet: the settings (optional extra)
   AUDBANK.EXE   bank maker (GUS: .SF2 .DLS .PAT; FM: .TXT .OP2 .WOPL .IBK .SBI)
   AUDTEST.EXE   diagnostics/test tool (console): audtest info, audtest seq, ...
   SETUP.EXE     install/uninstall (copied to system32 as AUDSETUP.EXE)
   FW\           GUS patch banks (FreePats); in the modern package also the
                 Intel audio DSP firmware; their licenses
   TOOLS\        FMBANK.TXT: the built-in FM instruments as a text bank
   2KXP\         (modern package) Windows 2000 / XP drivers, x64 programs

Features
 - AC'97: Intel ICH/ICH0..ICH7/440MX/ESB, nVidia nForce..MCP51, AMD 768/8111,
   SiS 7012, VIA 82C686 / 8233 / 8235 / 8237 and other ICH compatible
   controllers; every AC'97 codec (codec independent recording model).
 - HD Audio: every controller of PCI class 04/03 (Intel ICH6 -> PCH ->
   Skylake..Arrow/Lunar/Panther Lake, Intel controllers in DSP mode included;
   AMD/ATI, nVidia, VIA, SiS, ULi, Creative, C-Media, Zhaoxin, Hygon, ...).
   Chipset specific snoop/clock/position settings are applied the same way
   as the Linux driver does. Generic codec parser: the codec's widget graph
   is walked, every line-out / speaker / headphone output is enabled, the
   speaker is muted when headphones are plugged in.
 - Intel Smart Sound DSP (Skylake..Panther Lake, Bay Trail / Cherry Trail /
   Broadwell): digital microphones, I2S codecs and amplifiers, SoundWire
   codecs and amplifiers, HD Audio side amplifiers.
 - Software mixer: 8 applications can play at the same time (+ MIDI).
 - Every PCM format: 8/16/24/32-bit, mono/stereo, 1-200 kHz; 32/64-bit float
   and WAVE_FORMAT_EXTENSIBLE with up to 8 channels (mixed down to stereo)
   (polyphase sinc sample rate converter, no drift).
 - Recording: Microphone / Line In / CD / Aux / Stereo Mix selection.
 - Built-in General MIDI synthesizer: 32 voices, 128 instruments + drum kit.
 - Mixer: AUDMIX.EXE for NT 3.1; the standard mixer API for NT 3.5 and
   later (sndvol32 etc.).
 - Interrupt (IRQ) or timer mode, chosen automatically.
 - USB Audio 1.0 and 2.0 (when the USBNT USB driver is installed): old USB
   1.1 sound cards / headsets and new USB 2.0 (UAC2) interfaces and DACs;
   on UHCI, OHCI, EHCI and xHCI. Playback + recording, 8..32-bit / float,
   44.1..192 kHz (converted automatically), hardware volume and recording
   source, USB MIDI output, hot plug (the applications of a device that is
   pulled out do not hang; the same device gets the same device numbers
   when it comes back).
   Needs USBNT 1.1 or later: https://github.com/ages2001/USBNT

Troubleshooting
 - AUDMIX.EXE -> "Report" writes a codec dump and the driver log to
   %SystemRoot%\AUDIONT.TXT. Please attach this file to bug reports.
 - Registry settings:
   HKLM\SYSTEM\CurrentControlSet\Services\audiont\Parameters
     InterruptMode  DWORD 1 = interrupt + timer (default), 0 = timer only
     LatencyMs      DWORD 20..150, default 60
     LatencyMaxMs   DWORD 20..150: the latency grows up to this after underruns
                    (default 0 = fixed; for systems whose DPCs come late)
     Synth          DWORD 0 = MIDI synthesizer off
     HdaCodec       DWORD force an HDA codec address (0..14)
     HdaProbeMask   DWORD bit mask of the codec addresses to try (0 = STATESTS)
     HdaPosBuf      DWORD 0 = LPIB, 1 = DMA position buffer, 2 = automatic (default)
     HdaImmediate   DWORD 0 = CORB/RIRB, 1 = immediate commands, 2 = automatic (default)
     UncachedDma    DWORD 0 = cached, 1 = uncached DMA memory, 2 = automatic
                    (for controllers that do not snoop; default 2)
     Ac97InvEapd    DWORD 1 = external amplifier on with EAPD=1 (some notebooks), 2 = automatic
     HdaGpioMask / HdaGpioDir / HdaGpioData  notebook amplifier GPIO setting
     GenericAc97    DWORD 0 = do not try unknown 04/01 devices
     DebugLevel     DWORD 0..3, DebugPorts DWORD (1 = port E9, 2 = COM1)
     StandardNames  DWORD 1 = device names compatible with mmdrv.dll
     RegisterWinmm  DWORD Windows 2000/XP: 0 = audiont.sys does not write its
                    Drivers32 entries (default 1)
     DeviceNames    DWORD Windows 2000/XP: 0 = Device Manager keeps the INF's name,
                    1 = the card's own name, e.g. "Realtek ALC3234 High
                    Definition Audio (AUDIONT)" (default)
     UsbAudio       DWORD 0 = do not use USB audio devices (default 1)
     RelocateBars   DWORD PCI memory above 4 GB: 0 = leave it,
                    1 = sound controllers only, 2 = every device in the system
                    below 4 GB when the kernel does not map above 4 GB (NT 3.x/4.0,
                    32 bit 2000/XP without PAE; default), 3 = always
     Sst            DWORD Intel Smart Sound DSP: 0 = do not use (HDA only),
                    1 = when the NHLT lists microphones / I2S / SoundWire (default), 2 = always
     SstCodecs      DWORD 0 = do not use the I2S codec / amplifier drivers
     SideAmps       DWORD 0 = do not use the CS35L41 / CS35L56 amplifiers next to HDA
     Sdw            DWORD 0 = do not use SoundWire
     (more DSP settings: README.md, "Intel Smart Sound")
   DSP firmware: %SystemRoot%\System32\drivers\audiont\fw (SETUP copies it).


Version history
---------------
1.3   - PC speaker, LPT DACs, GUS, MPU-401 (above); the AC'97 / HD Audio / Smart Sound / USB
        driver is the separate MODERN package
      - FM synthesizer: instrument banks with 2 or 4 operators
      - settings window (Control Panel applet, mixer, Drivers -> Setup)
      - AUDBANK.EXE: GUS banks from SoundFonts, DLS and .PAT patches,
        sized for the card; FM banks from OPL banks
1.2   - Windows 2000 / XP: the card's interrupt is used (it was never found,
        every card ran in polling mode)
      - no gaps when a program runs dry for a moment
      - no more choppy sound in programs with little sound queued (VLC,
        browsers, DirectSound / WASAPI layers such as one-core-api):
        EarlyComplete gives a stream with nothing more queued its buffers
        back at once
      - the wave volume (waveOutSetVolume, Wave slider) is a linear
        amplitude (it was squared: far too quiet); WaveVolumeCurve = 1 = old
      - volumes are saved as soon as they change, so they survive a restart
      - Info window and audtest show the version as 1.2 (was "1.01")
      - SETUP prints every step in the console as it happens; the 2000 / XP
        uninstall also removes the driver file and the service key
1.1   - AMD Ryzen (AM4 / AM5) HD Audio: the codec probe is retried for a few
        seconds (codecs that answer late were not found); more HD Audio
        controller IDs (AMD / ATI Radeon HDMI, VIA, Zhaoxin, Teradici)
      - no sound on AC'97 codecs whose mixer comes up late (CS4299 in the
        IBM ThinkPad T23): the driver waits until a mixer write sticks
      - Cirrus Logic CS4297A / CS4299 / CS4201 / CS4205 (IBM ThinkPad T2x /
        X2x / A2x): AC mode register set, the DACs go through the mixer
      - AC'97: codec registers, power state and AC-link checked when playback
        starts and set again when the BIOS or a suspend reset them
      - no more repeating sound (loop) or stutter when the system is busy:
        silence after the mixed data; AC'97 / VIA DMA positions read until
        they are stable; LatencyMaxMs lets the latency grow after underruns
      - headphone / mono output no louder than the master at low volume
1.0   Initial release:
      - AC'97 (Intel ICH compatible, nVidia, AMD, SiS, VIA) and Intel HD Audio
        with a generic codec parser and controller specific settings for old
        and new systems
      - Intel Smart Sound DSP: digital microphones, I2S and SoundWire codecs
        and amplifiers, HD Audio side amplifiers
      - USB Audio 1.0 / 2.0 through USBNT: hot plug, every rate and format,
        hardware volume, recording source, USB MIDI output
      - 8-stream software mixer, sinc sample rate converter, General MIDI FM
        synthesizer, AUDMIX mixer, automatic installation
      - Windows 2000 / XP (x86, x64): Plug and Play driver, 32 and 64 bit
        audiont.dll, automatic installation; USB audio devices through
        USBNT 1.1
