CC      = i686-w64-mingw32-gcc
PY      = python3
# MODERN=1 builds in build/modern, so the two drivers do not share objects
OUT     = $(if $(filter 1,$(MODERN)),build/modern,build)
KCFLAGS = -O2 -march=i386 -mtune=pentium -ffreestanding -fno-builtin-printf \
          -fno-stack-protector -fno-asynchronous-unwind-tables -fno-exceptions \
          -mno-stack-arg-probe -mgeneral-regs-only -fno-pic -fno-common -fno-strict-aliasing \
          -Wall -Wno-unused-function -Iinc -Idrv $(MODDEFS) $(DEFS)
KLDFLAGS = -nostdlib -shared -Wl,--subsystem,native -Wl,-e,_DriverEntry@8 \
          -Wl,--image-base,0x10000 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
          -Wl,--exclude-all-symbols -Wl,--enable-reloc-section -s -Llib
# The default driver is for the old sound cards Windows NT 3.1 has no driver for: the
# PC speaker, LPT DACs, the Gravis UltraSound and MPU-401 MIDI ports.  MODERN=1 keeps
# the AC'97 / HD Audio / Intel Smart Sound / USB Audio back-ends in it as well.
MODERN  ?= 0
MODERN_SRC = $(wildcard drv/ac97*.c drv/hda.c drv/via.c drv/usbaud.c drv/acpi.c drv/sst*.c drv/lpe.c \
             drv/cod_*.c drv/sdw*.c drv/i2c.c drv/gpio.c drv/spi.c drv/sideamp.c)
ifeq ($(MODERN),1)
MODDEFS = -DAUDIONT_MODERN
UDEFS  ?= -DAUDIONT_MODERN
DRV_SRC = $(filter-out drv/pcireloc.c drv/wdm.c,$(wildcard drv/*.c))
else
MODDEFS =
DRV_SRC = $(filter-out drv/pcireloc.c drv/wdm.c $(MODERN_SRC),$(wildcard drv/*.c))
endif
DRV_OBJ = $(patsubst drv/%.c,$(OUT)/obj/%.o,$(DRV_SRC))

all: $(OUT)/audiont.sys

$(OUT)/obj/%.o: drv/%.c $(wildcard drv/*.h) drv/pcireloc.c inc/ntk.h
	@mkdir -p $(OUT)/obj
	$(CC) $(KCFLAGS) -c $< -o $@

$(OUT)/audiont.sys: $(DRV_OBJ) lib/libntoskrnl.a lib/libhal.a
	$(CC) $(KLDFLAGS) -o $@ $(DRV_OBJ) -lntoskrnl -lhal -lgcc
	$(PY) tools/pefix.py $@ driver

clean:
	rm -rf $(OUT)

UCFLAGS = -O2 -march=i386 -mtune=pentium -fno-stack-protector -fno-asynchronous-unwind-tables \
          -fno-builtin -Wall -Wno-unused-function -Iuser -Iinc $(UDEFS)
ULDFLAGS = -nostdlib -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
          -Wl,--image-base,0x400000 -Wl,--enable-reloc-section -s
ULIBS   = -luser32 -lkernel32 -ladvapi32 -lgdi32 -lwinmm -lcomdlg32 -lshell32 -lgcc

RC      = i686-w64-mingw32-windres

$(OUT)/uobj/%.res.o: tools/res/%.rc tools/res/%.ico
	@mkdir -p $(OUT)/uobj
	cd tools/res && $(RC) -O coff $*.rc -o ../../$@

$(OUT)/uobj/%.o: user/%.c user/ucrt.h
	@mkdir -p $(OUT)/uobj
	$(CC) $(UCFLAGS) -c $< -o $@

$(OUT)/nttest.exe: $(OUT)/uobj/nttest.o $(OUT)/uobj/ucrt.o
	$(CC) $(ULDFLAGS) -mconsole -Wl,-e,_WinMainCRTStartup@0 -o $@ $^ $(ULIBS)
	$(PY) tools/pefix.py $@ user

tools: $(OUT)/nttest.exe

$(OUT)/attest.exe: $(OUT)/uobj/attest.o $(OUT)/uobj/ucrt.o $(OUT)/uobj/audtest.res.o
	$(CC) $(ULDFLAGS) -mconsole -Wl,-e,_WinMainCRTStartup@0 -o $@ $^ $(ULIBS)
	$(PY) tools/pefix.py $@ user

tools: $(OUT)/attest.exe

$(OUT)/audiont.dll: $(OUT)/uobj/audrv.o $(OUT)/uobj/ucrt.o user/audrv.def
	$(CC) $(ULDFLAGS) -shared -Wl,-e,_DllMain@12 -Wl,--image-base,0x6F000000 -o $@ $(OUT)/uobj/audrv.o $(OUT)/uobj/ucrt.o user/audrv.def $(ULIBS)
	$(PY) tools/pefix.py $@ user

tools: $(OUT)/audiont.dll

$(OUT)/setup.exe: $(OUT)/uobj/setup.o $(OUT)/uobj/pnp5.o $(OUT)/uobj/ucrt.o $(OUT)/uobj/setup.res.o
	$(CC) $(ULDFLAGS) -mconsole -Wl,-e,_WinMainCRTStartup@0 -o $@ $^ $(ULIBS)
	$(PY) tools/pefix.py $@ user

$(OUT)/audmix.exe: $(OUT)/uobj/audmix.o $(OUT)/uobj/audset.o $(OUT)/uobj/ucrt.o $(OUT)/uobj/audmix.res.o
	$(CC) $(ULDFLAGS) -mwindows -Wl,-e,_WinMainCRTStartup@0 -o $@ $^ $(ULIBS)
	$(PY) tools/pefix.py $@ user

# the Control Panel applet: the settings of audset.c
$(OUT)/uobj/audcpl.res.o: tools/res/audcpl.rc tools/res/audmix.ico
	@mkdir -p $(OUT)/uobj
	cd tools/res && $(RC) -O coff audcpl.rc -o ../../$@

$(OUT)/audiont.cpl: $(OUT)/uobj/audcpl.o $(OUT)/uobj/audset.o $(OUT)/uobj/ucrt.o $(OUT)/uobj/audcpl.res.o user/audcpl.def
	$(CC) $(ULDFLAGS) -shared -Wl,-e,_DllMain@12 -Wl,--image-base,0x6E000000 -o $@ $(filter %.o,$^) user/audcpl.def $(ULIBS)
	$(PY) tools/pefix.py $@ user

$(OUT)/uobj/audmix.o $(OUT)/uobj/audset.o $(OUT)/uobj/audcpl.o: user/audset.h

tools: $(OUT)/setup.exe $(OUT)/audmix.exe $(OUT)/audiont.cpl

# the bank maker: GUS patch banks (SF2 / DLS / PAT) and FM banks on NT itself
$(OUT)/uobj/audbank.o: drv/gusbank.h drv/fmbank.h drv/gmpatch.h inc/audiontio.h

$(OUT)/audbank.exe: $(OUT)/uobj/audbank.o $(OUT)/uobj/ucrt.o
	$(CC) $(ULDFLAGS) -mconsole -Wl,-e,_WinMainCRTStartup@0 -o $@ $^ $(ULIBS)
	$(PY) tools/pefix.py $@ user

tools: $(OUT)/audbank.exe

$(OUT)/uobj/setup.res.o: tools/res/setup2.ico
