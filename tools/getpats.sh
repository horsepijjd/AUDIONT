#!/bin/bash
# getpats.sh - makes the default GUS patch banks fw/gusbank.bin (GUS with 1 MB) and
# fw/gusbanks.bin (256 / 512 KB) from FreePats (GPL 2 or later, with an exception for
# music made with them; see fw/LIC-PATS.TXT).  Needs python3 with numpy.
#   FREEPATS=dir with freepats.cfg and Tone_000 / Drum_000 (default: Debian's freepats
#   package is downloaded and unpacked to a temporary directory)
set -e
cd "$(dirname "$0")/.."
T=
if [ -z "$FREEPATS" ]; then
  T=$(mktemp -d)
  (cd $T && apt-get download freepats >/dev/null && dpkg -x freepats_*.deb root)
  FREEPATS=$T/root/usr/share/midi/freepats
  CFG=$T/root/etc/timidity/freepats.cfg
else
  CFG=$FREEPATS/freepats.cfg
fi
python3 tools/mkgusbank.py "$CFG" fw/gusbank.bin --dir "$FREEPATS" --kb 40 --samples 6 --name FreePats
python3 tools/mkgusbank.py "$CFG" fw/gusbanks.bin --dir "$FREEPATS" --kb 12 --samples 3 --rate 16000 --name FreePats
[ -n "$T" ] && rm -rf $T
ls -la fw/gusbank*.bin
