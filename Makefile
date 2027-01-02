#---------------------------------------------------------------------------------
# nx-ovlloader (ovll): the Ultrahand / Tesla overlay loader.
#
#   make / make nx      Switch 1: the Atmosphere sysmodule (ovll.nsp, from ovll.json) and
#                       nx-ovlreloader (external/nx-ovlreloader), laid out in out/
#   make ounce          Switch 2: the kaiHEN plugin (nx-ovlloader.nso, libounce) and Ultrahand
#                       Reload (external/nx-ovlreloader), laid out in out/
#   make dist           out/ zipped as nx-ovlloader.zip (make ounce dist: nx-ovlloader-ounce.zip)
#   make sdout          the same as make dist
#   make clean          both consoles (make nx clean / make ounce clean: just that one)
#
# Install: copy the contents of out/ to the SD card:
#   Switch 1: atmosphere/contents/420000000007E51A/exefs.nsp, toolbox.json, flags/boot2.flag
#             atmosphere/contents/420000000007E51B/exefs.nsp      (nx-ovlreloader)
#             switch/Ultrahand-Reload/Ultrahand-Reload.nro
#   Switch 2: kaihen/plugins/nx-ovlloader/nx-ovlloader.nso         (kaiHEN starts it at boot)
#             kaihen/plugins/nx-ovlloader/toolbox.json             (before the plugins at the default 50)
#             switch/Ultrahand-Reload/Ultrahand-Reload.nro         ((re)starts it from hbmenu)
#
# Sources: source/ (Switch 1, as upstream nx-hbloader's layout) and source/switch2/ (the kaiHEN
# plugin: a plain NSO via elf2nso with no NPDM, pluginRuntimeInitialize, -lkaihen_plugin
# -lounce_core; NROs mapped as ounce-hbloader maps them, see source/switch2/main.c).
# nx / ounce also pick the console for dist, sdout and clean. The two build in their own
# folders (build, build_switch2) but write the same file names, so build one console at a
# time. SWITCH2=0 / SWITCH2=1 still pick one as well.
#---------------------------------------------------------------------------------
.SUFFIXES:
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)

ifneq ($(filter nx,$(MAKECMDGOALS)),)
ifneq ($(filter ounce,$(MAKECMDGOALS)),)
$(error make nx or make ounce, not both: they build to the same file names)
endif
SWITCH2 := 0
else ifneq ($(filter ounce,$(MAKECMDGOALS)),)
SWITCH2 := 1
endif
SWITCH2 ?= 0
export SWITCH2
# Logging: off unless LOGGING=1 (or 2, more); see below. Passed on to Ultrahand Reload.
LOGGING ?= 0
export LOGGING
ifeq ($(SWITCH2),1)
include $(DEVKITPRO)/libounce/switch2_rules
else
include $(DEVKITPRO)/libnx/switch_rules
endif

# Switch 2: kaiHEN names the plugin by its file (kaihen/plugins/<name>/<name>.nso). Switch 1
# keeps ovll (ovll.json; the sysmodule goes by its title ID).
ifeq ($(SWITCH2),1)
TARGET		:=	nx-ovlloader
else
TARGET		:=	ovll
endif
APP_VERSION	:=	2.1.1

# toolbox.json carries the Switch 1 version: the build keeps it in step with APP_VERSION, and
# rewrites it only when they differ. The version must be letters, digits and . _ + -
ifeq ($(shell printf '%s' '$(APP_VERSION)' | grep -Ex '[0-9A-Za-z._+-]+'),)
$(error APP_VERSION must be set, using only letters, digits and . _ + -)
endif
ifneq ($(wildcard toolbox.json),)
TOOLBOX_VERSION_SYNC := $(shell grep -q '"version"[[:space:]]*:[[:space:]]*"$(subst .,\.,$(APP_VERSION))"' toolbox.json || \
    { sed 's/\("version"[[:space:]]*:[[:space:]]*"\)[^"]*"/\1$(APP_VERSION)"/' toolbox.json > toolbox.json.tmp && \
       mv toolbox.json.tmp toolbox.json && echo "toolbox.json version set to $(APP_VERSION)"; })
$(if $(TOOLBOX_VERSION_SYNC),$(info $(TOOLBOX_VERSION_SYNC)))
endif

# All cores unless -j was given (set once, at the top level, so the build folder's make shares
# its jobs)
ifeq ($(MAKELEVEL),0)
ifeq (,$(filter -j -j%,$(MAKEFLAGS)))
MAKEFLAGS += -j$(strip $(shell getconf _NPROCESSORS_ONLN 2>/dev/null || nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1))
endif
endif

# (The release files' names: Ultrahand's sdout.py downloads the latest ones by them)
DIST_ZIP	:=	nx-ovlloader$(if $(filter 1,$(SWITCH2)),-ounce).zip
# nx-ovlreloader (a submodule): its sysmodule and Ultrahand Reload on Switch 1, Ultrahand Reload
# on Switch 2
RELOADER_DIR	:=	external/nx-ovlreloader
RELOADER_CHECK	=	[ -f $(RELOADER_DIR)/source/switch2/main.c ] || \
	{ echo "$(RELOADER_DIR) is missing or older than 1.1.0: run git submodule update --init"; exit 1; }

ifeq ($(SWITCH2),1)
#---------------------------------------------------------------------------------
# Switch 2: the kaiHEN plugin
#---------------------------------------------------------------------------------
BUILD		:=	build_switch2
SOURCES		:=	source/switch2

# The tools by their full paths: macOS's make 3.81 looks them up in the shell's PATH, not in
# the one the rules set
ifeq ($(notdir $(CC)),$(CC))
CC		:=	$(DEVKITPRO)/devkitA64/bin/$(CC)
endif
ELF2NSO		:=	$(DEVKITPRO)/tools/bin/elf2nso

ARCH		:=	$(SWITCH2_CPU) -mtp=soft -fPIE
CFLAGS		:=	-g -Wall -Wextra -Wno-unused-parameter -O2 -ffunction-sections -fdata-sections \
			$(ARCH) $(CPPFLAGS) -I$(LIBNX)/include -DVERSION=\"v$(APP_VERSION)\" -DNDEBUG
# The version in the module header, without the "v" (as sys-tune and sys-haze write it)
CFLAGS		+=	-DMODULE_VERSION=\"$(APP_VERSION)\"
# Logging (off in a release build: nothing is written to the SD card).
#   LOGGING=1: the boot log (/kaihen/ovl-loader.log: start-up, failures, restarts) and the
#              cleanup report (/kaihen/ovl-cleanup.txt) for an overlay that left something behind
#   LOGGING=2: also every overlay switch (each line an SD write)
ifeq ($(LOGGING),1)
CFLAGS		+=	-DOVLL_LOGGING=1
else ifeq ($(LOGGING),2)
CFLAGS		+=	-DOVLL_LOGGING=1 -DOVLL_VERBOSE=1
endif
ASFLAGS		:=	-g $(ARCH)
LDFLAGS		:=	-specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map
# libounce without mimalloc (see <kaihen/plugin.h>)
LIBS		:=	-lkaihen_plugin -lounce_core
LIBDIRS		:=	-L$(PORTLIBS_SWITCH2)/lib -L$(LIBNX)/lib
# libkaihen from the kaiHEN tree beside this project once it is built, else the devkit's. A
# multi-core plugin needs the one of a kaiHEN with multi-core plugins (kaihen-pr84-multicore).
KAIHEN_LIB	?=	$(abspath $(CURDIR)/../kaihen-pr84-multicore/libkaihen)
ifneq ($(wildcard $(KAIHEN_LIB)/build/libkaihen_plugin.a),)
CFLAGS		:=	-I$(KAIHEN_LIB)/include $(CFLAGS)
LIBDIRS		:=	-L$(KAIHEN_LIB)/build $(LIBDIRS)
endif

CFILES		:=	$(wildcard $(SOURCES)/*.c)
SFILES		:=	$(wildcard $(SOURCES)/*.s) $(wildcard $(SOURCES)/*.S)
OFILES		:=	$(patsubst $(SOURCES)/%.c,$(BUILD)/%.o,$(CFILES)) \
			$(patsubst $(SOURCES)/%.s,$(BUILD)/%.o,$(filter %.s,$(SFILES))) \
			$(patsubst $(SOURCES)/%.S,$(BUILD)/%.o,$(filter %.S,$(SFILES)))

export LD	:=	$(CC)

.PHONY: all reloader

all: $(TARGET).nso reloader
	@rm -rf out/
	@mkdir -p out/kaihen/plugins/$(TARGET) out/switch/Ultrahand-Reload
	@cp $(TARGET).nso out/kaihen/plugins/$(TARGET)/$(TARGET).nso
	@cp $(SOURCES)/toolbox.json out/kaihen/plugins/$(TARGET)/toolbox.json
	@cp $(RELOADER_DIR)/out/switch/Ultrahand-Reload/Ultrahand-Reload.nro out/switch/Ultrahand-Reload/
	@echo "built ... out/ (Switch 2)"

reloader:
	@$(RELOADER_CHECK)
	@$(MAKE) --no-print-directory -C $(RELOADER_DIR) ounce

$(BUILD):
	@mkdir -p $@

$(BUILD)/%.o: $(SOURCES)/%.c | $(BUILD)
	@echo $(notdir $<)
	@$(CC) -MMD -MP $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(SOURCES)/%.s | $(BUILD)
	@echo $(notdir $<)
	@$(CC) -MMD -MP $(ASFLAGS) -c $< -o $@

$(BUILD)/%.o: $(SOURCES)/%.S | $(BUILD)
	@echo $(notdir $<)
	@$(CC) -MMD -MP $(ASFLAGS) -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OFILES)
	@echo linking $(notdir $@)
	@$(LD) $(LDFLAGS) $(OFILES) $(LIBDIRS) $(LIBS) -o $@

$(TARGET).nso: $(BUILD)/$(TARGET).elf
	@$(ELF2NSO) $< $@
	@echo built ... $(notdir $@)

-include $(OFILES:.o=.d)

else
#---------------------------------------------------------------------------------
# Switch 1: the Atmosphere sysmodule (upstream's build)
#---------------------------------------------------------------------------------
BUILD		:=	build
SOURCES		:=	source
DATA		:=	data
INCLUDES	:=	include

ARCH		:=	-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE

# Balanced performance compiler flags
CFLAGS		:=	-g -Wall -Os -ffunction-sections -fdata-sections \
			-fomit-frame-pointer -fno-stack-protector \
			-fno-strict-aliasing -falign-functions=16 \
			$(ARCH) $(DEFINES)

CFLAGS		+=	$(INCLUDE) -D__SWITCH__ -DVERSION=\"v$(APP_VERSION)\" -DNDEBUG

BUILD_LOADER_PLUS_DIRECTIVE := 0
CFLAGS		+=	-DBUILD_LOADER_PLUS_DIRECTIVE=$(BUILD_LOADER_PLUS_DIRECTIVE)

ASFLAGS		:=	-g $(ARCH)

# Enhanced linker flags for performance
LDFLAGS		=	-specs=$(DEVKITPRO)/libnx/switch.specs -g $(ARCH) \
			-Wl,-wrap,exit -Wl,-Map,$(notdir $*.map) \
			-Wl,--gc-sections -Wl,--strip-all \
			-flto -fuse-linker-plugin

LIBS		:=	-lnx

LIBDIRS		:=	$(PORTLIBS) $(LIBNX)

ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
			$(foreach dir,$(DATA),$(CURDIR)/$(dir))

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

ifeq ($(strip $(CPPFILES)),)
	export LD	:=	$(CC)
else
	export LD	:=	$(CXX)
endif

export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES))
export OFILES_SRC	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES		:=	$(OFILES_BIN) $(OFILES_SRC)
export HFILES_BIN	:=	$(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

ifeq ($(strip $(CONFIG_JSON)),)
	jsons := $(wildcard *.json)
	ifneq (,$(findstring $(TARGET).json,$(jsons)))
		export APP_JSON := $(TOPDIR)/$(TARGET).json
	else
		ifneq (,$(findstring config.json,$(jsons)))
			export APP_JSON := $(TOPDIR)/config.json
		endif
	endif
else
	export APP_JSON := $(TOPDIR)/$(CONFIG_JSON)
endif

OUT_TID		:=	out/atmosphere/contents/420000000007E51A

.PHONY: $(BUILD) all reloader

all: $(BUILD) reloader
	@rm -rf out/
	@mkdir -p $(OUT_TID)/flags
	@touch $(OUT_TID)/flags/boot2.flag
	@cp $(CURDIR)/toolbox.json $(OUT_TID)/toolbox.json
	@cp $(CURDIR)/$(TARGET).nsp $(OUT_TID)/exefs.nsp
	@cp -r $(RELOADER_DIR)/out/switch out/
	@cp -r $(RELOADER_DIR)/out/atmosphere/contents/420000000007E51B out/atmosphere/contents/
	@echo "built ... out/ (Switch 1)"

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

reloader:
	@$(RELOADER_CHECK)
	@$(MAKE) --no-print-directory -C $(RELOADER_DIR) nx

#---------------------------------------------------------------------------------
else
#---------------------------------------------------------------------------------
# (in build/: the sysmodule itself)
.PHONY:	all

DEPENDS	:=	$(OFILES:.o=.d)

all	:	$(OUTPUT).nsp

$(OUTPUT).nsp	:	$(OUTPUT).nso $(OUTPUT).npdm

$(OUTPUT).nso	:	$(OUTPUT).elf

$(OUTPUT).elf	:	$(OFILES)

$(OFILES_SRC)	: $(HFILES_BIN)

%.bin.o	%_bin.h :	%.bin
	@echo $(notdir $<)
	@$(bin2o)

-include $(DEPENDS)

#---------------------------------------------------------------------------------
endif
endif

#---------------------------------------------------------------------------------
# Both consoles (not in Switch 1's build folder, whose make builds the sysmodule only)
#---------------------------------------------------------------------------------
ifneq ($(notdir $(CURDIR)),build)
.PHONY: clean dist sdout nx ounce

# nx / ounce: build for that console; next to dist, sdout or clean they only pick the
# console (SWITCH2, set above), so make nx clean cleans without building first
nx ounce: $(if $(filter-out nx ounce,$(MAKECMDGOALS)),,all)
	@:

dist: all
	@echo making dist ...
	@rm -f $(DIST_ZIP)
	@cd out; zip -r -q -X ../$(DIST_ZIP) ./* -x "*.DS_Store" -x "__MACOSX" -x "._*"; cd ../
	@echo "built ... $(DIST_ZIP)"

sdout: dist

CLEAN_NX	:=	$(if $(or $(filter-out 1,$(SWITCH2)),$(if $(filter nx ounce,$(MAKECMDGOALS)),,both)),1)
CLEAN_OUNCE	:=	$(if $(or $(filter 1,$(SWITCH2)),$(if $(filter nx ounce,$(MAKECMDGOALS)),,both)),1)

clean:
	@echo clean ...
# (nx-ovlreloader's folders directly: its own make clean would need that console's devkit)
ifeq ($(CLEAN_NX),1)
	@rm -rf build $(TARGET).nsp $(TARGET).npdm $(TARGET).elf nx-ovlloader.zip
	@rm -rf $(RELOADER_DIR)/build $(RELOADER_DIR)/build_nro
endif
ifeq ($(CLEAN_OUNCE),1)
	@rm -rf build_switch2 nx-ovlloader-ounce.zip
	@rm -rf $(RELOADER_DIR)/build_switch2
endif
	@rm -rf $(RELOADER_DIR)/out
	@rm -rf out/ nx-ovlloader.nso
endif
