Files AUDIONT loads at run time.  Install them to %SystemRoot%\system32\drivers\audiont\fw
(setup does so).

Gravis UltraSound wavetable instruments (the GUS; GUSBANK.BIN also for the software wavetable
synthesizer of every card, SynthType 1):
gusbank.bin  General MIDI bank for a GUS with 1 MB (FreePats, about 40 KB per instrument)
gusbanks.bin the same for a GUS with 256 / 512 KB (about 12 KB per instrument)
             licence: LIC-PATS.TXT (GPL 2 or later with an exception for music);
             made by tools/getpats.sh; AUDBANK GUS makes another one from a SoundFont,
             a DLS collection or .PAT patches (AUDIONT Settings: GUS patch bank, Create)

OPL2 / OPL3 FM chip instruments (the default driver):
oplbank.bin  General MIDI bank with drums, 2 and 4 operators: DMXOPL3 by Shannon Freeman
             licence: LIC-DMXOPL.TXT (MIT); made by tools/getopl.sh, another by AUDBANK FM

Intel audio DSP firmware (Intel Smart Sound Technology; the MODERN=1 driver only):
avs-skl.bin  Skylake, Kaby Lake, Amber Lake, Coffee Lake-S  (linux-firmware intel/avs/skl, 9.21.00.4899)
avs-apl.bin  Apollo Lake, Gemini Lake                       (intel/avs/apl, 9.22.01.4917)
avs-cnl.bin  Cannon Lake, Whiskey Lake, Comet Lake          (intel/avs/cnl, 10.23.00.8551)
             licence: LIC-AVS.TXT
sof-*.ri     Sound Open Firmware 2.2 (IPC3): icl jsl ehl (Intel signed); bdw (Broadwell),
             byt (Bay Trail), cht (Cherry Trail / Braswell)
i4-*.ri      Sound Open Firmware IPC4, Intel signed: tgl tglh adl (also rpl) adls (also rpl-s) adln (2.12),
             mtl (also arl) arls lnl ptl wcl nvl nvls (2.15)
             licence: LIC-SOF.TXT (BSD-3-Clause)
