#!/bin/bash
# getopl.sh - makes the default instrument bank of the hardware OPL2 / OPL3 FM synthesizer,
# fw/oplbank.bin, from DMXOPL3 by Shannon Freeman (sneakernets; MIT licence, fw/LIC-DMXOPL.TXT),
# a General MIDI bank with 2- and 4-operator instruments, as libADLMIDI carries it (.WOPL)
set -e
cd "$(dirname "$0")/.."
U=https://raw.githubusercontent.com/Wohlstand/libADLMIDI/master/fm_banks
T=$(mktemp -d)
curl -fsSL "$U/wopl_files/DMXOPL3-by-sneakernets-GS.wopl" -o $T/dmxopl3.wopl
curl -fsSL "$U/LICENSE-DMXOPL.txt" -o $T/LICENSE-DMXOPL.txt
python3 tools/mkfmbank.py fw/oplbank.bin $T/dmxopl3.wopl
python3 - "$T/LICENSE-DMXOPL.txt" > fw/LIC-DMXOPL.TXT <<'PY'
import sys
print('fw/oplbank.bin is made from DMXOPL3 (https://github.com/sneakernets/DMXOPL),')
print('as carried by libADLMIDI (fm_banks/wopl_files/DMXOPL3-by-sneakernets-GS.wopl):\n')
print(open(sys.argv[1]).read().rstrip())
PY
rm -rf $T
ls -la fw/oplbank.bin fw/LIC-DMXOPL.TXT
