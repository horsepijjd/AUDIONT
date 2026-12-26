# Changelog

## v1.3

The default driver now drives the sound devices of 86Box that Windows NT 3.1 has no driver for: the PC speaker, LPT DACs, the Gravis UltraSound, MPU-401 ports and OPL FM chips. The AC'97 / HD Audio / Intel Smart Sound / USB Audio driver of 1.2 is built with `make MODERN=1` and released as its own package (AUDIONT-1.3-MODERN.zip, which also has the devices above, the DSP firmware and the Windows 2000 / XP drivers); the Windows 2000 / XP driver is unchanged.

- PC speaker: wave out by pulse-width modulation through PIT counter 2, 18 kHz (PitRate), with the FM synthesizer for MIDI.
- LPT DACs: Covox Speech Thing and compatibles, the stereo LPT DAC, the FTL Sound Adapter and the SoundJr (LptDac), the Disney Sound Source (detected).
- The PC speaker and the LPT DACs are clocked by PIT counter 0 at the sample rate: the driver hooks IRQ 0 and passes the HAL exactly its own clock ticks, so the system time keeps its rate; a clock rate change by timeBeginPeriod (NT 3.5 and later) is followed.
- Gravis UltraSound (GF1: classic, MAX, ACE and compatibles): 16-bit stereo wave out; the port is probed, the DMA channel found by a test transfer.
- GUS wavetable synthesizer for MIDI with a General MIDI patch bank (FreePats; one for 1 MB, one for 256 / 512 KB cards). Banks are files the driver reads when MIDI is opened, so a new one is used without a restart.
- AUDBANK.EXE makes the banks on Windows NT itself: GUS banks from SoundFont 2 (.SF2), DLS (.DLS) and Gravis .PAT patch sets (Timidity .CFG, ULTRASND.INI), resized for the GUS memory given with /size (default: the installed GUS's, which the driver now reports), and FM banks (the same bytes as tools/mkfmbank.py).
- Yamaha OPL2 / OPL3 FM chips (AdLib, Sound Blaster, ... at 388h: Opl, OplPort): a MIDI out device that plays General MIDI on the chip, 18 channels and 4-operator instruments on OPL3, with an FM bank (OplBank, default FW\OPLBANK.BIN made from DMXOPL3, MIT). FM bank records carry the OPL registers of instruments made from OPL patches (.SBI .IBK .OP2 .WOPL), which play unchanged; the others are converted.
- Software wavetable synthesizer (SynthType = 1): plays the instruments of a GUS patch bank (WaveBank, default FW\GUSBANK.BIN) on the cards without MIDI hardware, instead of the FM synthesizer; instruments are read into WaveMemoryKB of memory as programs and drum notes need them.
- MIDI out ports: the GUS MIDI connector and MPU-401 (UART mode, 330h: the standalone MPU-401, the Sound Blaster 16 / AWE's). Cards that play MIDI themselves get no FM synthesizer (Synth = 2 adds it).
- FM synthesizer: instrument banks (FW\FMBANK.BIN, registry FmBank) replace the built-in instruments program by program, read when MIDI is opened; instruments with 4 operators (the four OPL3 algorithms and double voices, FmFourOp). tools/mkfmbank.py makes banks from text (tools/fmbank.txt is the built-in set) and from OPL2 / OPL3 banks (.OP2, .WOPL, .IBK, .SBI).
- Settings window with every registry value of the driver except the debug ones (each with what it does and its default): Control Panel applet AUDIONT (audiont.cpl), the AUDIONT Mixer's Settings button, `audmix /settings`, Control Panel -> Drivers -> Setup. Bank files are chosen there or made (Create runs AUDBANK).
- Setup: options for the ISA and LPT cards (/lptdac=, /lptport=, /speaker=, /gus=, /gusport=, /gusdma=, /mpu=, /mpuport=, /synth=, /pitrate=); it installs AUDBANK.EXE. The Program Manager group and the Control Panel icon are optional extras: setup asks (`/icons`, `/group`, `/cpl` add them, `/stock` and `/s` leave them out), because everything is in the standard place: Control Panel -> Drivers -> AUDIONT sound driver -> Setup (the driver now has a description there, drivers.desc), whose settings window has Mixer and Uninstall buttons.
- audtest info and dump show every card, with the ISA port and DMA channel; the AUDIONT Mixer's Info shows them for the ISA and LPT cards (and the GUS memory); `audtest regget KEY NAME` prints a registry value.
- PC speaker / LPT DAC clock: the HAL's replayed clock interrupt (NT 3.1's HAL sends a clock tick it deferred again with INT 30h, after it unmasked IRQ 0) is recognised and goes to the HAL instead of being taken for a sample tick.

## v1.2

Changelog:

- Windows 2000 / XP: fixed every card running in polling mode ("polling mode" in the log, "Interrupts 0" in the Info window, GitHub issue #1): the interrupt Plug and Play assigned was never found in the START_DEVICE resources - the compiler took the one-element descriptor array for one element, so only the first resource (the memory BAR) was looked at. The interrupt is used now ("interrupt mode"), which also gives the sound programs their buffers back sooner.
- Fixed clicks / gaps when a program ran dry for a moment: the mixer then filled the rest of its 128-frame chunk with silence and the program's next buffer came after it. The mix now goes on right after the last sound (VLC, browsers, DirectSound / WASAPI layers with a few 10 ms buffers play clean).
- Fixed choppy sound in programs that keep only a little sound queued (VLC's DirectX and MMDevice outputs, browsers, DirectSound and WASAPI layers such as one-core-api on XP x64; GitHub issue #1): a buffer came back only once it had been heard, so such a program waited for it before it sent the next one and the mixer ran dry in between. A stream with nothing more queued now gets its mixed buffers back at once (EarlyComplete = 1; 0 = the old behaviour). Positions (waveOutGetPosition) still count only what has been heard.
- Fixed the wave volume being far too quiet for programs that set it (VLC's WaveOut output, one-core-api, browsers): waveOutSetVolume and the Wave slider are a linear amplitude, as Windows Vista and later and Wine use them; 1.1 squared them (half volume was a quarter). WaveVolumeCurve = 1 gives the old curve.
- The volumes set by the user are kept after a restart on every Windows: they are written to the registry as soon as they change, not only at shutdown (which a reset, a power cut or a shutdown that did not reach the driver lost).
- The Info window of the AUDIONT Mixer and audtest showed the version as "1.01"; they show "1.2" now, and the driver log starts with the version.
- Setup is a console program and prints every step as it happens (copying, registering, the Plug and Play installation that can take a minute) when started from cmd, instead of looking idle until the final message.
- Uninstalling on Windows 2000 / XP also removes the driver file and the audiont service key (with the saved volumes).
- audtest: `dsound F MS` plays a tone through DirectSound, `lowlat F MS BUFMS NBUF` through a few short buffers (what DirectSound / WASAPI layers do).

## v1.1

Changelog:

- AMD Ryzen (AM4 / AM5) HD Audio: a codec that does not answer at once is probed again for a few seconds with a controller reset in between, as Linux does (it was not found before, so there was no sound).
- Added more HD Audio controller IDs (AMD / ATI Radeon HDMI, VIA and Zhaoxin HDMI, Teradici) with their settings; every other class 04/03 controller is still used.
- Fixed no sound on AC'97 codecs whose mixer takes writes only a while after the reset (Cirrus Logic CS4299 in the IBM ThinkPad T23: PCM out stayed muted): the driver waits until a mixer write sticks, and when playback starts a muted PCM out is set again.
- Headphone / alternate line out and mono out are unmuted on every codec (they were left muted where the start-up probe missed them).
- Cirrus Logic CS4297A / CS4299 / CS4201 / CS4205 (IBM ThinkPad T2x, X2x, A2x and others): the AC mode register is set so the DACs go through the mixer (the BIOS may leave it otherwise and a codec reset does not clear it).
- AC'97: when playback starts the codec is checked; registers the BIOS (notebook volume buttons, power management) or a suspend reset are set again, a powered down codec and a stopped AC-link are brought up.
- Fixed sound repeating (a loop) or stuttering when the system is busy: the DMA ring after the mixed data is kept silent, so a late DPC gives a short gap instead of old sound again; the new LatencyMaxMs registry value lets the latency grow by itself after underruns.
- AC'97 (Intel, SiS, nVidia, AMD) and VIA: the DMA position is read until it is stable (at a buffer change the controller shows a stale value for a moment, which skipped or repeated part of the sound); a position that steps back is not taken for a lap of the ring, also when recording.
- Fixed the headphone and mono outputs being louder than the master output at low volume on codecs with a 6-bit master volume.
- Fixed no sound in VLC, web browsers (Supermium, MyPal and others) and other programs that open the sound card with WAVE_FORMAT_EXTENSIBLE or 32-bit float, also through DirectSound / one-core-api on XP x64 (GitHub issue #1): 32 / 64-bit float and WAVE_FORMAT_EXTENSIBLE (16 / 24 / 32-bit PCM or float, 1 to 8 channels, mixed down to stereo) are accepted for playback and recording; before only plain PCM was, so these programs found no device that would play.
- Windows 2000 / XP: fixed "No audio devices" after installing AUDIONT through Device Manager or Found New Hardware with the INF (no setup program ran, so the WinMM driver audiont.dll was not registered): the INF copies audiont.dll (on XP x64 also the 32-bit one to SysWOW64) and audiont.sys writes the Drivers32 entries itself when it starts (RegisterWinmm = 0 turns this off).
- Windows 2000 / XP Device Manager shows every card by its own name ("Realtek ALC3234 High Definition Audio (AUDIONT)", "Cirrus Logic CS4299 AC'97 Audio (AUDIONT)") instead of the INF's generic one (DeviceNames = 0 keeps the INF's).

## v1.0

Changelog:

- Initial Release!
