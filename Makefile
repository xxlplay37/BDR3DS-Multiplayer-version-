#---------------------------------------------------------------------------------
# BR3DS: native New 3DS port of Buckshot Roulette (bring your own game files).
#
# Build from devkitPro MSYS2 so DEVKITARM is set:
#   C:\devkitPro\msys2\usr\bin\bash.exe -lc "cd /c/Projects/3ds/BR && make assets && make && make cia"
#   make dev=1   -> build with the developer menu and test hooks (BR3DS_DEV)
#---------------------------------------------------------------------------------
.SUFFIXES:
MAKEFLAGS += -j$(shell nproc 2>/dev/null || echo 4)

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

dev		?=	1
# the online server the game offers from the start (server/README.md); local/relay.txt keeps yours out of the repo
relay	?=	$(shell cat $(or $(TOPDIR),.)/local/relay.txt 2>/dev/null | tr -cd 'A-Za-z0-9.:/_-')
TARGET		:=	br3ds
BUILD		:=	obj
SOURCES		:=	src src/engine src/gfx src/audio src/game src/net src/ui src/platform src/dev
DATA		:=	data
INCLUDES	:=	src
GRAPHICS	:=	gfx
ROMFS		:=	$(if $(wildcard $(CURDIR)/romfs/scenes/main.bsc),romfs,)

GAME_DIR	?=	Game Files
PYTHON		?=	tools/.venv/Scripts/python.exe
GODOT		?=	/c/Users/$(notdir $(HOME))/AppData/Local/Programs/godot/Godot_v4.1.4-stable_win64_console.exe

APP_TITLE		:=	Buckshot Roulette
APP_DESCRIPTION	:=	Buckshot Roulette
APP_AUTHOR		:=	br3ds

MAKEROM	?=	/c/Users/$(notdir $(HOME))/AppData/Local/Programs/makerom/makerom.exe
BANNERTOOL	?=	/c/Users/$(notdir $(HOME))/AppData/Local/Programs/bannertool/bannertool.exe
RSF		:=	meta/br3ds.rsf

ARCH	:=	-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS	:=	-g -Wall -O2 -mword-relocations -ffunction-sections -fdata-sections $(ARCH)
CFLAGS	+=	$(INCLUDE) -D__3DS__ $(if $(filter 1,$(dev)),-DBR3DS_DEV=1,) $(if $(strip $(relay)),-DBR3DS_RELAY='"$(strip $(relay))"',)
CXXFLAGS	:= $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++20 -Wno-psabi
ASFLAGS	:=	-g $(ARCH)
LDFLAGS	=	-specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map) -Wl,--gc-sections

LIBS	:= -lcitro2d -lcitro3d -lvorbisidec -logg -lctru -lm
LIBDIRS	:= $(CTRULIB) $(PORTLIBS)

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)
export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) $(foreach dir,$(DATA),$(CURDIR)/$(dir))
export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
PICAFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.v.pica)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

export LD	:=	$(CXX)
export OFILES_SOURCES 	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o)
export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES)) $(PICAFILES:.v.pica=.shbin.o)
export OFILES := $(OFILES_BIN) $(OFILES_SOURCES)
export HFILES	:=	$(PICAFILES:.v.pica=_shbin.h) $(addsuffix .h,$(subst .,_,$(BINFILES)))
export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)
export _3DSXDEPS	:=	$(OUTPUT).smdh
export APP_ICON		:=	$(if $(wildcard $(TOPDIR)/build/meta/icon.png),$(TOPDIR)/build/meta/icon.png,$(CTRULIB)/default_icon.png)
export _3DSXFLAGS	+=	--smdh=$(CURDIR)/$(TARGET).smdh
ifneq ($(ROMFS),)
	export _3DSXFLAGS += --romfs=$(CURDIR)/$(ROMFS)
endif

.PHONY: all clean cia prebuilt assets dump dump-update dump-table pack pack-table host test test-relay banner wireless

all: $(BUILD) $(DEPSDIR)
	@# newly packed assets: the .3dsx carries them but only depends on the .elf, so that counts as new too
	@if [ -n "$(ROMFS)" ] && [ -f $(TARGET).elf ] && [ -f $(TARGET).3dsx ] && [ -n "$$(find $(ROMFS) -type f -newer $(TARGET).3dsx -print -quit)" ]; then touch $(TARGET).elf; fi
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

cia: all
	@echo building $(TARGET).cia
	@"$(MAKEROM)" -f cia -o $(TARGET).cia -elf $(TARGET).elf -rsf $(RSF) \
		-icon $(TARGET).smdh $(if $(wildcard build/meta/banner.bnr),-banner build/meta/banner.bnr,) -exefslogo -target t \
		-DAPP_TITLE="BR3DS" -DAPP_PRODUCT_CODE=CTR-H-BRDS -DAPP_UNIQUE_ID=0xB7D53

# The program alone for the BR3DS Builder (builder/), which puts it together with the player's own game files.
# After every change in src/; without the developer tools, and with nobody's relay in it.
prebuilt:
	@mkdir -p $(BUILD)
	@$(MAKE) --no-print-directory dev=0 relay= all
	@$(DEVKITARM)/bin/arm-none-eabi-strip -o builder/bin/br3ds.elf $(TARGET).elf
	@echo builder/bin/br3ds.elf

# 1) copy the user's Godot project to build/gproj (never touch the original), 2) dump scenes headless,
# 3) pack to romfs/. See docs/formats.md.
dump:
	@bash tools/dump.sh "$(GAME_DIR)" "$(GODOT)"
# Optional, after dump: heaven, the credits and the statue of the game's v2.2.0 update. UPDATE_RAW is its unpacked
# package and UPDATE_DIR the same converted to a project; its models need a Godot 4.5 or newer.
UPDATE_RAW	?=	local/update/raw
UPDATE_DIR	?=	local/update/project
GODOT45		?=	/c/Users/$(notdir $(HOME))/Downloads/Godot_v4.5-stable_win64.exe/Godot_v4.5-stable_win64_console.exe
dump-update:
	@bash tools/dump_update.sh "$(UPDATE_RAW)" "$(UPDATE_DIR)" "$(GODOT45)"
# Optional, after dump-update: the multiplayer table (romfs/table)
dump-table:
	@bash tools/dump_table.sh "$(UPDATE_DIR)" "$(GODOT45)"
pack-table:
	@"$(PYTHON)" -I tools/pack_table.py build/dumpmp/scenes "$(UPDATE_DIR)" romfs
pack:
	@rm -rf romfs/scenes
	@"$(PYTHON)" -I tools/pack.py build/dump/scenes "$(GAME_DIR)" romfs main menu heaven shell "shell ejection_player" \
		item_adrenaline "item_beer can" "item_burner phone" item_cigarettes "item_expired medicine" \
		item_handcuffs item_handsaw item_inverter "item_magnifying glass"
assets: dump pack banner

# HOME Menu icon and banner from the user's own game (tools/make_banner.py, into the git-ignored build/meta): the
# desktop icon, and a 3D banner (the title logo behind, the shotgun hovering in front) converted to CGFX with pycgfx.
# pycgfx and a Python with gltflib are taken from the HM port beside this one unless given.
PYCGFX		?=	../HM/local/pycgfx/main.py
CGFX_PYTHON	?=	../HM/tools/.venv/Scripts/python.exe
banner:
	@"$(PYTHON)" -I tools/make_banner.py build/dump/scenes "$(GAME_DIR)" build/meta
	@if [ ! -x "$(BANNERTOOL)" ]; then echo "bannertool not found: CIA builds without a banner"; \
	elif [ "$(BANNER3D)" = "0" ]; then \
		"$(BANNERTOOL)" makebanner -i build/meta/banner.png -a build/meta/banner.wav -o build/meta/banner.bnr && \
		echo "banner: 2D (BANNER3D=0)"; \
	elif [ -f "$(PYCGFX)" ] && [ -f "$(CGFX_PYTHON)" ]; then \
		(cd $(dir $(PYCGFX)) && "$(abspath $(CGFX_PYTHON))" "$(CURDIR)/tools/banner_cgfx.py" "$(CURDIR)/build/meta/banner.gltf" \
			"$(CURDIR)/build/meta/banner.cgfx") && \
		"$(BANNERTOOL)" makebanner -ci build/meta/banner.cgfx -a build/meta/banner.wav -o build/meta/banner.bnr && \
		echo "banner: 3D (flat logo, racking shotgun; BANNER3D=0 for the 2D one)"; \
	else "$(BANNERTOOL)" makebanner -i build/meta/banner.png -a build/meta/banner.wav -o build/meta/banner.bnr; fi

# A small app that checks local play between consoles (tools/wireless), into build/wireless
wireless:
	@$(MAKE) --no-print-directory -C tools/wireless MAKEROM="$(MAKEROM)"

# Host (PC) tests for the game rules, built with MSVC (tools/host_build.cmd). Usage: make test [only=name]
test:
	@cmd.exe //c "tools\\host_build.cmd build\\host\\test_rules.exe tests\\host\\test_rules.cpp tests\\host\\test_table.cpp tests\\host\\test_net.cpp tests\\host\\test_anim.cpp src\\engine\\scene.cpp src\\game\\table_rules.cpp src\\game\\table_view.cpp src\\game\\table_flow.cpp src\\game\\table_show.cpp src\\game\\table_ends.cpp src\\game\\table_bots.cpp src\\game\\table_session.cpp src\\game\\lobby_room.cpp src\\net\\tcp.cpp src\\net\\tcp_link.cpp tests\\host\\test_session.cpp tests\\host\\test_flow.cpp src\\game\\lobby.cpp tests\\host\\test_lobby.cpp src\\net\\channel.cpp src\\net\\protocol.cpp src\\net\\host.cpp src\\net\\client.cpp src\\game\\rules.cpp src\\game\\dealer_ai.cpp" >/dev/null
	@./build/host/test_rules.exe $(only)

# The online relay (server/relay.py), over real connections on this PC
test-relay:
	@"$(PYTHON)" -I tests/server/test_relay.py
	@if command -v node >/dev/null; then node tests/server/hub_clock.mjs; fi

$(BUILD):
	@mkdir -p $@

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).3dsx $(TARGET).cia $(OUTPUT).smdh $(TARGET).elf

else

# another dev= or relay= than last time: compile again
$(shell echo '$(dev) $(strip $(relay))' > flags.new; if cmp -s flags.new flags; then rm flags.new; else mv flags.new flags; fi)

$(OUTPUT).3dsx	:	$(OUTPUT).elf $(_3DSXDEPS)
$(OFILES_SOURCES) : $(HFILES) flags
$(OUTPUT).elf	:	$(OFILES)

%.bin.o	%_bin.h :	%.bin
	@echo $(notdir $<)
	@$(bin2o)

.PRECIOUS	:	%.shbin
%.shbin.o %_shbin.h : %.shbin
	$(SILENTMSG) $(notdir $<)
	$(bin2o)

-include $(DEPSDIR)/*.d

endif
