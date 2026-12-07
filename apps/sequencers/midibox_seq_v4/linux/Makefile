# $Id$
#
# MIDIbox SEQ V4 - Linux emulation
#
# Builds the unmodified firmware core (../core) for the host, with the
# MIOS32 hardware layer replaced by the emulation in ./emu
#
# Usage:
#   make            build ./build/mbseq_emu
#   make check      build and run the headless smoke test
#   make clean
#   make install / uninstall              (~/.local, menu entry; PREFIX=... to change)
#   make check-gui                       (front panel test, no window shown)
#   make SANITIZE=address,undefined check   (build-address-undefined/)
#

# always the tree this Makefile belongs to: an exported MIOS32_PATH (usual
# for the firmware toolchain) may point to another checkout, which would mix
# the drivers/headers of two trees. All paths are absolute, so the build
# also works from another directory (make -f .../linux/Makefile, make -C)
EMU_DIR     := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
MIOS32_PATH := $(abspath $(EMU_DIR)/../../../..)
APP_PATH    := $(abspath $(EMU_DIR)/..)

comma   := ,
BUILD   := $(EMU_DIR)/build

# make V=1 shows the full compiler command lines
Q := $(if $(V),,@)
TARGET   = $(BUILD)/mbseq_emu

CC      ?= gcc
CXX     ?= g++

################################################################################
# Sources
################################################################################

# application core - same list as used by the firmware build
include $(APP_PATH)/core/sources.mk
APP_SOURCE := $(addprefix $(APP_PATH)/,$(SEQ_CORE_SOURCE))

# MIOS32 common drivers which run unmodified on top of the emulated SRIO/UART layer
MIOS32_SOURCE := \
	$(MIOS32_PATH)/mios32/common/mios32_din.c \
	$(MIOS32_PATH)/mios32/common/mios32_dout.c \
	$(MIOS32_PATH)/mios32/common/mios32_enc.c \
	$(MIOS32_PATH)/mios32/common/mios32_lcd.c \
	$(MIOS32_PATH)/mios32/common/mios32_midi.c \
	$(MIOS32_PATH)/mios32/common/mios32_osc.c \
	$(MIOS32_PATH)/mios32/common/mios32_uart_midi.c \
	$(MIOS32_PATH)/mios32/common/mios32_timestamp.c

# MIOS32 modules (same selection as ../Makefile, except hardware-only modules)
MODULE_SOURCE := \
	$(MIOS32_PATH)/modules/blm/blm.c \
	$(MIOS32_PATH)/modules/blm_scalar_master/blm_scalar_master.c \
	$(MIOS32_PATH)/modules/aout/aout.c \
	$(MIOS32_PATH)/modules/sequencer/seq_bpm.c \
	$(MIOS32_PATH)/modules/sequencer/seq_midi_out.c \
	$(MIOS32_PATH)/modules/notestack/notestack.c \
	$(MIOS32_PATH)/modules/midifile/mid_parser.c \
	$(MIOS32_PATH)/modules/file/file.c \
	$(MIOS32_PATH)/modules/random/jsw_rand.c \
	$(MIOS32_PATH)/modules/glcd_font/glcd_font_normal.c

# LCD model (plain C++, shared with the MacOS emulation)
LCD_SOURCE := \
	$(MIOS32_PATH)/modules/app_lcd/macos/app_lcd.cpp \
	$(MIOS32_PATH)/modules/app_lcd/macos/CLcd.cpp

# emulation layer
EMU_SOURCE     := $(wildcard $(EMU_DIR)/emu/*.c)
EMU_CXX_SOURCE := $(wildcard $(EMU_DIR)/emu/*.cpp)

C_SOURCE   := $(APP_SOURCE) $(MIOS32_SOURCE) $(MODULE_SOURCE) $(EMU_SOURCE)
CXX_SOURCE := $(LCD_SOURCE) $(EMU_CXX_SOURCE)

################################################################################
# Flags
################################################################################

INCLUDES := \
	-I$(EMU_DIR) \
	-I$(EMU_DIR)/emu \
	-I$(APP_PATH)/core \
	-I$(APP_PATH)/libgen/include \
	-I$(MIOS32_PATH)/include/mios32 \
	-I$(MIOS32_PATH)/modules/app_lcd/macos \
	-I$(MIOS32_PATH)/modules/blm \
	-I$(MIOS32_PATH)/modules/blm_scalar_master \
	-I$(MIOS32_PATH)/modules/aout \
	-I$(MIOS32_PATH)/modules/sequencer \
	-I$(MIOS32_PATH)/modules/notestack \
	-I$(MIOS32_PATH)/modules/midifile \
	-I$(MIOS32_PATH)/modules/fatfs/src \
	-I$(MIOS32_PATH)/modules/file \
	-I$(MIOS32_PATH)/modules/random \
	-I$(MIOS32_PATH)/modules/uip_task_standard \
	-I$(MIOS32_PATH)/modules/glcd_font

DEFINES := \
	-DMIOS32_FAMILY_EMULATION \
	-DMIOS32_FAMILY_STR=\"EMULATION\" \
	-DMIOS32_BOARD_LINUX \
	-DMIOS32_BOARD_STR=\"LINUX\"

# 64bit hosts: the firmware stores pointers in u32 at some places - make every
# such cast visible (see "risk 3" of the porting plan)
WARNINGS := -Wall -Wno-unused-variable -Wno-unused-but-set-variable
C_WARNINGS := -Wpointer-to-int-cast -Wint-to-pointer-cast -Wno-cpp

# the firmware is built with an older gcc where these were warnings; keep them
# visible but don't fail (e.g. seq_ui_edit.c passes an enum* as u8*)
WARNINGS += -Wno-error=incompatible-pointer-types

CPPFLAGS += $(INCLUDES) $(DEFINES) $(shell pkg-config --cflags sdl2) -include $(EMU_DIR)/emu/emu_prelude.h -D_GNU_SOURCE -MMD -MP
CFLAGS   ?= -g -O1
CFLAGS   += -std=gnu99 -fno-strict-aliasing -fcommon $(WARNINGS) $(C_WARNINGS)
CXXFLAGS ?= -g -O1
# -Wno-cpp: mios32_iic*.h warn that they aren't prepared for the emulation family
CXXFLAGS += -fno-strict-aliasing $(WARNINGS) -Wno-cpp -Wno-register
LDLIBS   += -lpthread -lm $(shell pkg-config --libs alsa sdl2)

# make SANITIZE=address,undefined   (or SANITIZE=thread) -> separate build directory
ifdef SANITIZE
BUILD    := $(EMU_DIR)/build-$(subst $(comma),-,$(SANITIZE))
CFLAGS   += -fsanitize=$(SANITIZE) -fno-omit-frame-pointer
CXXFLAGS += -fsanitize=$(SANITIZE) -fno-omit-frame-pointer
LDFLAGS  += -fsanitize=$(SANITIZE)
endif

################################################################################
# Rules
################################################################################

# object files are named after their path relative to MIOS32_PATH, so that
# files with the same name in different directories don't collide
obj = $(BUILD)/obj/$(patsubst $(MIOS32_PATH)/%,%,$(abspath $(1)))

C_OBJS   := $(foreach f,$(C_SOURCE),$(call obj,$(f:.c=.o)))
CXX_OBJS := $(foreach f,$(CXX_SOURCE),$(call obj,$(f:.cpp=.o)))
OBJS     := $(C_OBJS) $(CXX_OBJS)

.PHONY: all check check-gui clean install uninstall
all: $(TARGET)

$(TARGET): $(OBJS)
	@echo "  LD   $@"
	$(Q)$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/obj/%.o: $(MIOS32_PATH)/%.c
	@mkdir -p $(dir $@)
	@echo "  CC   $(patsubst $(MIOS32_PATH)/%,%,$<)"
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(BUILD)/obj/%.o: $(MIOS32_PATH)/%.cpp
	@mkdir -p $(dir $@)
	@echo "  CXX  $(patsubst $(MIOS32_PATH)/%,%,$<)"
	$(Q)$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c -o $@ $<

check: $(TARGET)
	$(TARGET) --selftest --no-sd
	rm -rf $(BUILD)/selftest-sd && mkdir -p $(BUILD)/selftest-sd
	$(TARGET) --selftest --sd $(BUILD)/selftest-sd
	$(TARGET) --selftest --sd $(BUILD)/selftest-sd
	$(TARGET) --selftest --sd $(BUILD)/selftest-sd --blm --tpd --bpm
	rm -rf $(BUILD)/stress-sd && cp -r $(BUILD)/selftest-sd $(BUILD)/stress-sd
	$(TARGET) --stress-test --no-config --sd $(BUILD)/stress-sd --no-midi --quiet --run-for 10
	rm -rf $(BUILD)/wilba-sd && cp -r $(BUILD)/selftest-sd $(BUILD)/wilba-sd
	cp $(APP_PATH)/hwcfg/wilba_tpd/MBSEQ_HW.V4 $(BUILD)/wilba-sd/
	$(TARGET) --selftest --no-config --sd $(BUILD)/wilba-sd --blm --tpd --bpm
	rm -rf $(BUILD)/midiphy-sd && cp -r $(BUILD)/selftest-sd $(BUILD)/midiphy-sd
	cp $(APP_PATH)/hwcfg/midiphy_lh/MBSEQ_HW.V4 $(BUILD)/midiphy-sd/
	$(TARGET) --selftest --no-config --sd $(BUILD)/midiphy-sd --blm --tpd --bpm

# front panel: synthetic mouse events in an invisible window, on a copy of
# the session created by "make check"
check-gui: check
	rm -rf $(BUILD)/panel-sd && cp -r $(BUILD)/selftest-sd $(BUILD)/panel-sd
	SDL_VIDEODRIVER=offscreen $(TARGET) --panel-test --sd $(BUILD)/panel-sd --no-midi --quiet --run-for 20 --blm --tpd --bpm \
	  --screenshot $(BUILD)/panel.bmp < /dev/null
	SDL_VIDEODRIVER=offscreen $(TARGET) --panel-test --no-config --sd $(BUILD)/wilba-sd --no-midi --quiet --run-for 20 --blm --tpd --bpm --cv \
	  --screenshot $(BUILD)/panel-wilba.bmp < /dev/null
	SDL_VIDEODRIVER=offscreen $(TARGET) --panel-test --no-config --sd $(BUILD)/midiphy-sd --no-midi --quiet --run-for 20 --blm --tpd --bpm \
	  --screenshot $(BUILD)/panel-midiphy.bmp < /dev/null

# installs into ~/.local by default (no root required):
#   bin/mbseq-emu, share/applications/mbseq-emu.desktop,
#   share/icons/hicolor/scalable/apps/mbseq-emu.svg
PREFIX ?= $(HOME)/.local
BINDIR := $(PREFIX)/bin
APPDIR := $(PREFIX)/share/applications
ICONDIR := $(PREFIX)/share/icons/hicolor/scalable/apps

install: $(TARGET)
	install -D -m 755 $(TARGET) $(DESTDIR)$(BINDIR)/mbseq-emu
	install -d $(DESTDIR)$(APPDIR)
	sed 's#@BINDIR@#$(BINDIR)#' $(EMU_DIR)/desktop/mbseq-emu.desktop.in > $(DESTDIR)$(APPDIR)/mbseq-emu.desktop
	install -D -m 644 $(EMU_DIR)/desktop/mbseq-emu.svg $(DESTDIR)$(ICONDIR)/mbseq-emu.svg
	-update-desktop-database $(DESTDIR)$(APPDIR) 2>/dev/null
	@echo "Installed. Default options for the menu entry: ~/.config/mbseq-emu/options (e.g. --blm --tpd --bpm)"

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/mbseq-emu $(DESTDIR)$(APPDIR)/mbseq-emu.desktop $(DESTDIR)$(ICONDIR)/mbseq-emu.svg
	-update-desktop-database $(DESTDIR)$(APPDIR) 2>/dev/null

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d)
