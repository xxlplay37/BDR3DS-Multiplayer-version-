# The wireless test app (tools/wireless/main.cpp): `make wireless` from the project's root.
.SUFFIXES:
include $(DEVKITARM)/3ds_rules
ROOT	:=	../..
OUT		:=	$(ROOT)/build/wireless
APP_TITLE		:=	BR3DS wireless test
APP_DESCRIPTION	:=	Checks local play between consoles
APP_AUTHOR		:=	br3ds
APP_ICON		:=	$(CTRULIB)/default_icon.png
ARCH	:=	-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CXXFLAGS	:=	-g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH) -I$(ROOT)/src -I$(CTRULIB)/include -D__3DS__ \
				-fno-rtti -fno-exceptions -std=gnu++20 -Wno-psabi -MMD -MP
VPATH	:=	.:$(ROOT)/src/net:$(ROOT)/src/game
OBJS	:=	$(addprefix $(OUT)/,main.o uds.o sysrandom.o host.o client.o channel.o protocol.o table_view.o table_rules.o rules.o)

all: $(OUT)/br3ds-wireless.3dsx $(if $(MAKEROM),$(OUT)/br3ds-wireless.cia)
$(OBJS): | $(OUT)
$(OUT):
	@mkdir -p $@
$(OUT)/%.o: %.cpp
	@echo $(notdir $<)
	@$(CXX) $(CXXFLAGS) -c $< -o $@
$(OUT)/br3ds-wireless.elf: $(OBJS)
	@$(CXX) -specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections $(OBJS) -L$(CTRULIB)/lib -lctru -lm -o $@
$(OUT)/br3ds-wireless.smdh: $(APP_ICON)
	@smdhtool --create "$(APP_TITLE)" "$(APP_DESCRIPTION)" "$(APP_AUTHOR)" $(APP_ICON) $@
$(OUT)/br3ds-wireless.3dsx: $(OUT)/br3ds-wireless.elf $(OUT)/br3ds-wireless.smdh
	@3dsxtool $< $@ --smdh=$(OUT)/br3ds-wireless.smdh
	@echo built $(notdir $@)
# the game's own permissions, without its data
$(OUT)/br3ds-wireless.cia: $(OUT)/br3ds-wireless.elf $(OUT)/br3ds-wireless.smdh $(ROOT)/meta/br3ds.rsf
	@sed '/^RomFs:/,/^$$/d' $(ROOT)/meta/br3ds.rsf > $(OUT)/wireless.rsf
	@"$(MAKEROM)" -f cia -o $@ -elf $< -rsf $(OUT)/wireless.rsf -icon $(OUT)/br3ds-wireless.smdh -exefslogo -target t \
		-DAPP_TITLE="BR3DS wireless" -DAPP_PRODUCT_CODE=CTR-H-BRWT -DAPP_UNIQUE_ID=0xB7D54
	@echo built $(notdir $@)
-include $(OBJS:.o=.d)
