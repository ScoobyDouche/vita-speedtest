VITASDK ?= $(HOME)/vitasdk
PREFIX   = $(VITASDK)/bin/arm-vita-eabi
TITLE    = Vita Speed Test
TITLE_ID = VSTEST001
APP_VER  = 00.01
VERSION  = 0.0.1 alpha
TARGET   = vita-speedtest

CFLAGS = -DAPP_VERSION='"$(VERSION)"' $(EXTRA) -Wall -Wextra -Wno-type-limits -O2 -I$(VITASDK)/arm-vita-eabi/include -I$(VITASDK)/arm-vita-eabi/include/freetype2
LIBS = -lvita2d -lfreetype -lpng -lz -lbz2 -lm \
       -lSceGxm_stub -lSceDisplay_stub -lSceCtrl_stub -lSceSysmodule_stub \
       -lSceNet_stub -lSceNetCtl_stub -lScePower_stub -lSceCommonDialog_stub \
       -lSceAppUtil_stub -lSceAppMgr_stub -lSceKernelDmacMgr_stub -lSceIofilemgr_stub

all: $(TARGET).vpk

SRC = $(wildcard src/*.c)

# -Wl,-q keeps relocations: without them the app crashes before main() (ASLR load offset)
$(TARGET).elf: $(SRC) src/common.h
	$(PREFIX)-gcc $(CFLAGS) -Wl,-q $(SRC) -o $@ $(LIBS)

$(TARGET).velf: $(TARGET).elf
	$(VITASDK)/bin/vita-elf-create $< $@

eboot.bin: $(TARGET).velf
	$(VITASDK)/bin/vita-make-fself -s -c $< $@

param.sfo:
	$(VITASDK)/bin/vita-mksfoex -s TITLE_ID=$(TITLE_ID) -s APP_VER=$(APP_VER) "$(TITLE)" $@

$(TARGET).vpk: eboot.bin param.sfo $(wildcard sce_sys/*.png sce_sys/livearea/contents/*) assets/DejaVuSansMono-Bold.ttf
	$(VITASDK)/bin/vita-pack-vpk -s param.sfo -b eboot.bin \
	  -a sce_sys/icon0.png=sce_sys/icon0.png -a sce_sys/pic0.png=sce_sys/pic0.png \
	  -a sce_sys/livearea/contents/bg.png=sce_sys/livearea/contents/bg.png \
	  -a sce_sys/livearea/contents/startup.png=sce_sys/livearea/contents/startup.png \
	  -a sce_sys/livearea/contents/template.xml=sce_sys/livearea/contents/template.xml \
	  -a assets/DejaVuSansMono-Bold.ttf=assets/DejaVuSansMono-Bold.ttf \
	  -a assets/DejaVu-LICENSE.txt=assets/DejaVu-LICENSE.txt $@

clean:
	rm -f $(TARGET).elf $(TARGET).velf eboot.bin param.sfo $(TARGET).vpk

.PHONY: all clean
