#---------------------------------------------------------------------------------
# Half Luck - native Wii build (devkitPPC + libogc)
#
# Three kinds of translation units, never mixed:
#   host  (source/*.c)  libogc headers only
#   shim  (ultra/*.c)   libultra headers + the GX-free libogc headers
#   game  (decomp src)  decomp headers only (-nostdinc), N64 semantics
#---------------------------------------------------------------------------------
.SUFFIXES:
ifeq ($(strip $(DEVKITPPC)),)
$(error "Set DEVKITPPC in your environment")
endif
include $(DEVKITPPC)/wii_rules

TARGET  := halfluck
# Windows Python (the devkitPro MSYS2 shell has none)
PYTHON  ?= python3
.DELETE_ON_ERROR:
BUILD   := build
DECOMP  := $(abspath ../decomp)
# decomp file list, link map and hook list (not published)
include ../upstream/decomp.mk

# Broadway (750CL): 32-byte lines, paired singles available to hand-written paths
OPT     := -O2 -fno-strict-aliasing
COMMON  := $(MACHDEP) $(OPT) -g

HOSTFLAGS := $(COMMON) -Wall -Wno-unused-parameter -Isource -Iultra -Igfx \
             -I$(LIBOGC_INC) $(foreach d,$(PORTLIBS),-I$(d)/include) \
             -idirafter $(DECOMP)/include -DTARGET_WII -DVERSION_US

# libultra names that collide with libogc/newlib symbols
GAMERENAME := -DguPerspective=n64_guPerspective -DguOrtho=n64_guOrtho -DguLookAt=n64_guLookAt \
             -DguFrustum=n64_guFrustum -Dstrtol=n64_strtol \
             -Dacos=n64_acos -Dacosf=n64_acosf -Dasin=n64_asin -Dasinf=n64_asinf -Datan2f=n64_atan2f -Disalpha=n64_isalpha -Disdigit=n64_isdigit -Disspace=n64_isspace -Dldiv=n64_ldiv -Dlldiv=n64_lldiv -Dmemcpy=n64_memcpy -Dsprintf=n64_sprintf -Dstrcat=n64_strcat -Dstrchr=n64_strchr -Dstrcmp=n64_strcmp -Dstrcpy=n64_strcpy -Dstrlen=n64_strlen -Dstrncmp=n64_strncmp -Dstrncpy=n64_strncpy -Dtoupper=n64_toupper
GAMEDEFS  := $(GAMERENAME) -DTARGET_N64 -DTARGET_WII -DVERSION_US -DLANG_US -DREFRESH_NTSC \
             -DLEFTOVERDEBUG -DLEFTOVERSPECTRUM -DBUGFIX_R0 -D_LANGUAGE_C
GAMEINC   := -I$(DECOMP) -I$(DECOMP)/include -I$(DECOMP)/include/ultra64 \
             -I$(DECOMP)/include/PR -I$(DECOMP)/src -I$(DECOMP)/src/game \
             -I$(DECOMP)/src/inflate -I$(DECOMP)/src/libultra -I$(DECOMP)/build/u
GAMEFLAGS := $(COMMON) -fno-isolate-erroneous-paths-dereference -fno-delete-null-pointer-checks -std=gnu89 -fpermissive -fplan9-extensions -w -nostdinc \
             $(GAMEINC) $(GAMEDEFS)

HOST_SRCS := $(wildcard source/*.c) $(wildcard ultra/*.c) $(wildcard gfx/*.c)
PORT_GAME := $(wildcard game/*.c) $(UPSTREAM_C)
PRE_SRCS  := $(wildcard game/pre/*.i)

HOST_OBJS := $(patsubst %.c,$(BUILD)/host/%.o,$(HOST_SRCS))
GAME_OBJS := $(patsubst %.c,$(BUILD)/game/%.o,$(GAME_SRCS))
PORT_OBJS := $(patsubst %.c,$(BUILD)/port/%.o,$(PORT_GAME))
PRE_OBJS  := $(patsubst %.i,$(BUILD)/pre/%.o,$(PRE_SRCS))
OBJS      := $(HOST_OBJS) $(GAME_OBJS) $(PORT_OBJS) $(PRE_OBJS)

LIBS      := -lfat -lwiiuse -lbte -logc -lm
LIBPATHS  := -L$(LIBOGC_LIB) $(foreach d,$(PORTLIBS),-L$(d)/lib)
LDSYMS    := $(BUILD)/n64syms.ld

.PHONY: all clean
all: $(TARGET).dol


$(TARGET).dol: $(TARGET).elf
	@echo output ... $@
	@elf2dol $< $@

$(TARGET).elf: $(OBJS) $(LDSYMS)
	@echo linking ... $@
	@$(CC) $(MACHDEP) -g -Wl,-Map,$(BUILD)/$(TARGET).map -Wl,--gc-sections \
	    $(OBJS) $(LDSYMS) $(LIBPATHS) $(LIBS) -o $@

# absolute addresses of N64 ROM/segment symbols (asset data stays in the ROM image)
# Without an N64 build of the decomp, take them from the stored list (the
# same output, made once from the map of the matching build).
ifneq ($(wildcard $(DECOMP_MAP)),)
$(LDSYMS): tools/gen_n64syms.py $(DECOMP_MAP) game/n64syms.keep
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/gen_n64syms.py $(DECOMP_MAP) game/n64syms.keep > $@
else
$(LDSYMS): ../upstream/n64syms.ld
	@mkdir -p $(dir $@)
	@cp $< $@
endif

$(BUILD)/host/%.o: %.c
	@mkdir -p $(dir $@)
	@echo $<
	@$(CC) $(HOSTFLAGS) -ffunction-sections -fdata-sections -MMD -c $< -o $@


$(BUILD)/generated/boss.c: $(DECOMP)/src/boss.c tools/hook_graphics_mode.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_graphics_mode.py $< $@

$(BUILD)/game/src/boss.o: $(BUILD)/generated/boss.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/image.c: $(DECOMP)/src/game/image.c tools/mark_texture_allocations.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/mark_texture_allocations.py $< $@

$(BUILD)/game/src/game/image.o: $(BUILD)/generated/image.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/title.c: $(DECOMP)/src/game/title.c tools/hook_gunbarrel.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_gunbarrel.py $< $@

$(BUILD)/game/src/game/title.o: $(BUILD)/generated/title.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/ramromreplay.c: $(DECOMP)/src/game/ramromreplay.c tools/hook_test_replay.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_test_replay.py $< $@

$(BUILD)/game/src/game/ramromreplay.o: $(BUILD)/generated/ramromreplay.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/audi.c: $(DECOMP)/src/audi.c tools/hook_sfx_dma.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_sfx_dma.py $< $@

$(BUILD)/game/src/audi.o: $(BUILD)/generated/audi.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/music.c: $(DECOMP)/src/music.c tools/hook_remaster_music.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_remaster_music.py $< $@

$(BUILD)/game/src/music.o: $(BUILD)/generated/music.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/front.c: $(DECOMP)/src/game/front.c tools/hook_mp_portraits.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_mp_portraits.py $< $@

$(BUILD)/game/src/game/front.o: $(BUILD)/generated/front.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/viewport.c: $(DECOMP)/src/game/viewport.c tools/hook_split_depth.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_split_depth.py $< $@

$(BUILD)/game/src/game/viewport.o: $(BUILD)/generated/viewport.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/bg.c: $(DECOMP)/src/game/bg.c tools/hook_dam_world.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_dam_world.py $< $@

$(BUILD)/game/src/game/bg.o: $(BUILD)/generated/bg.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/generated/propobj.c: $(DECOMP)/src/game/propobj.c tools/hook_dam_props.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_dam_props.py $< $@

$(BUILD)/game/src/game/propobj.o: $(BUILD)/generated/propobj.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

ACTOR_HOOK_GEN := $(addprefix $(BUILD)/generated/,$(addsuffix .c,$(ACTOR_HOOK_SRCS)))
ACTOR_HOOK_OBJS := $(addprefix $(BUILD)/game/src/game/,$(addsuffix .o,$(ACTOR_HOOK_SRCS)))

$(ACTOR_HOOK_GEN): $(BUILD)/generated/%.c: $(DECOMP)/src/game/%.c tools/hook_dam_actors.py
	@mkdir -p $(dir $@)
	@$(PYTHON) -I tools/hook_dam_actors.py $< $@

$(ACTOR_HOOK_OBJS): $(BUILD)/game/src/game/%.o: $(BUILD)/generated/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/game/%.o: $(DECOMP)/%.c
	@mkdir -p $(dir $@)
	@echo $(notdir $<)
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/port/%.o: %.c
	@mkdir -p $(dir $@)
	@echo $<
	@$(CC) $(GAMEFLAGS) -MMD -c $< -o $@

$(BUILD)/pre/%.o: %.i
	@mkdir -p $(dir $@)
	@echo $(notdir $<)
	@$(CC) $(COMMON) -std=gnu89 -fpermissive -fplan9-extensions -w -x c -c $< -o $@

clean:
	@rm -rf $(BUILD) $(TARGET).elf $(TARGET).dol dam-camera.dol

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)

# diagnostics: comparisons that are constant because GCC made an enum unsigned
typelimits:
	@for f in $(GAME_SRCS); do $(CC) $(filter-out -w,$(GAMEFLAGS)) -Wtype-limits -fsyntax-only $(DECOMP)/$$f 2>&1 | grep -A2 "Wtype-limits"; done; true

returntype:
	@for f in $(GAME_SRCS); do $(CC) $(filter-out -w,$(GAMEFLAGS)) -Wreturn-type -S -o /dev/null $(DECOMP)/$$f 2>&1 | grep "Wreturn-type"; done; true

fnptr:
	@for f in $(GAME_SRCS); do $(CC) $(filter-out -w,$(GAMEFLAGS)) -Wincompatible-pointer-types -fsyntax-only $(DECOMP)/$$f 2>&1 | grep -A3 "incompatible-pointer-types" | grep -B1 -E "note: expected .*\\(\\*\\)\\(" ; done; true
