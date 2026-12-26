#!/bin/sh
# Build the release packages, one zip per driver:
#   dist/AUDIONT-<ver>.zip         PC speaker, LPT DACs, GUS, MPU-401 for
#                                  Windows NT 3.1 - 4.0, with the GUS patch banks
#   dist/AUDIONT-<ver>-MODERN.zip  the driver that also has AC'97 / HD Audio / Smart Sound /
#                                  USB Audio (make MODERN=1), the DSP firmware, and the
#                                  Windows 2000 / XP drivers (2KXP)
# and the source, dist/audiont-src-<ver>.zip
set -e
cd "$(dirname "$0")/.."
VER=1.3
[ -f fw/avs-skl.bin ] || sh tools/getfw.sh
[ -f fw/gusbank.bin ] || bash tools/getpats.sh
[ -f fw/oplbank.bin ] || bash tools/getopl.sh
rm -rf build dist
make all tools >/dev/null
make MODERN=1 all tools >/dev/null
bash tools/wdmbuild.sh >/dev/null

# pkg DIR BUILD PACKAGE-LINE: the files every package has
pkg() {
  D=dist/$1; B=$2
  mkdir -p $D/TOOLS $D/FW
  cp $B/setup.exe   $D/SETUP.EXE
  cp $B/audiont.sys $D/AUDIONT.SYS
  cp $B/audiont.dll $D/AUDIONT.DLL
  cp $B/audmix.exe  $D/AUDMIX.EXE
  cp $B/audiont.cpl $D/AUDIONT.CPL
  cp $B/attest.exe  $D/AUDTEST.EXE
  cp $B/audbank.exe $D/AUDBANK.EXE
  # the built-in FM instruments as a text bank (to edit; AUDBANK FM makes a bank of it)
  sed 's/\r*$/\r/' tools/fmbank.txt > $D/TOOLS/FMBANK.TXT
  sed "s|^@PACKAGE@\r*\$|$3|; s/\r*\$/\r/" tools/README.TXT > $D/README.TXT
  sed 's/\r*$/\r/' LICENSE > $D/LICENSE.TXT
  # the GUS patch banks (FreePats) with their licence
  cp fw/gusbank.bin $D/FW/GUSBANK.BIN
  cp fw/gusbanks.bin $D/FW/GUSBANKS.BIN
  cp fw/LIC-PATS.TXT $D/FW/LIC-PATS.TXT
  # the OPL FM chip's instruments (DMXOPL3, MIT)
  cp fw/oplbank.bin $D/FW/OPLBANK.BIN
  cp fw/LIC-DMXOPL.TXT $D/FW/LIC-DMXOPL.TXT
  sed 's/\r*$/\r/' fw/README.TXT > $D/FW/README.TXT
}

# ---- PC speaker, LPT DACs, GUS, MPU-401
pkg AUDIONT build "This is AUDIONT-$VER.zip: PC speaker, LPT DACs, Gravis UltraSound, MPU-401 (Windows NT 3.1 - 4.0)."

# ---- modern: + AC'97 / HD Audio / Smart Sound / USB, the DSP firmware, Windows 2000 / XP
M=dist/AUDIONT-MODERN
pkg AUDIONT-MODERN build/modern "This is AUDIONT-$VER-MODERN.zip: those and AC'97, HD Audio, Smart Sound, USB Audio (NT 3.1 - 4.0, 2000 / XP)."
for f in fw/*; do
  case "$(basename "$f")" in gusbank*.bin|LIC-PATS.TXT|oplbank.bin|LIC-DMXOPL.TXT|README.TXT) continue;; esac
  cp "$f" "$M/FW/$(basename "$f" | tr a-z A-Z)"
done
mkdir -p $M/2KXP/I386 $M/2KXP/AMD64
python3 - <<'PY'
import os
fw = sorted(f.upper() for f in os.listdir('fw'))
s = open('inf/audiont.inf').read()
s = s.replace(';FWDISK (tools/mkdist.sh lists the audio DSP firmware here)\n', ''.join('%s = 2\n' % f for f in fw))
s = s.replace(';FWLIST\n', ''.join('%s\n' % f for f in fw))
open('dist/AUDIONT-MODERN/2KXP/AUDIONT.INF', 'w', newline='\r\n').write(s)
PY
cp build/2kxp/i386/audiont.sys $M/2KXP/I386/AUDIONT.SYS
cp build/modern/audiont.dll $M/2KXP/I386/AUDIONT.DLL       # for an installation with the INF alone
cp build/modern/audiont.dll $M/2KXP/AMD64/AUDNT32.DLL      # (x64: the 32 bit one, to SysWOW64)
cp build/2kxp/amd64/audiont.sys $M/2KXP/AMD64/AUDIONT.SYS
cp build/2kxp/amd64/audiont.dll $M/2KXP/AMD64/AUDIONT.DLL
cp build/2kxp/amd64/audiont.cpl $M/2KXP/AMD64/AUDIONT.CPL
cp build/2kxp/amd64/setup.exe $M/2KXP/AMD64/SETUP.EXE
cp build/2kxp/amd64/audmix.exe $M/2KXP/AMD64/AUDMIX.EXE
cp build/2kxp/amd64/audtest.exe $M/2KXP/AMD64/AUDTEST.EXE
cp build/2kxp/amd64/audbank.exe $M/2KXP/AMD64/AUDBANK.EXE

# the firmware (about 14 MB) does not fit a floppy, so no disk images
(cd dist && zip -q -r AUDIONT-$VER.zip AUDIONT && zip -q -r AUDIONT-$VER-MODERN.zip AUDIONT-MODERN)
git archive --format=zip --prefix=audiont-src-$VER/ -o dist/audiont-src-$VER.zip HEAD
ls -laR dist/AUDIONT dist/AUDIONT-MODERN; ls -la dist
