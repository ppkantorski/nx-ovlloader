#---------------------------------------------------------------------------------
# ovll: nx-ovlloader as a kaiHEN plugin (NSO) for Switch 2, built with libounce.
#
#   make / make ounce   builds ovll.nso and Ultrahand Reload (reload/), and lays them out
#                       in out/ as they go on the SD card (Switch 2 only: no make nx)
#   make dist           out/ zipped as ovll-ounce.zip
#   make sdout          the same as make dist
#   make clean
#
# Install: copy the contents of out/ to the SD card:
#   out/kaihen/plugins/ovll/ovll.nso                     the loader (a kaiHEN plugin)
#   out/switch/Ultrahand-Reload/Ultrahand-Reload.nro     (re)starts it from the homebrew menu
#
# Packaging/startup mirrors kaihen-ftpd-plugin: a plain NSO via elf2nso with
# no custom NPDM (ns2jb cannot use one for plugins), pluginRuntimeInitialize,
# empty __appInit/__appExit, and -lkaihen_plugin -lounce_core.
# NROs are mapped the same way ounce-hbloader maps them (ldrRoLoadNro from
# heap staging + hbloaderSwitch2Enter); see source/main.c.
#---------------------------------------------------------------------------------
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

ifneq ($(filter nx,$(MAKECMDGOALS)),)
$(error nx-ovlloader is Switch 2 only: make or make ounce)
endif

include $(DEVKITPRO)/libounce/switch2_rules

# All cores unless -j was given
ifeq ($(MAKELEVEL),0)
ifeq (,$(filter -j -j%,$(MAKEFLAGS)))
MAKEFLAGS += -j$(strip $(shell getconf _NPROCESSORS_ONLN 2>/dev/null || nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1))
endif
endif

TARGET   := ovll
BUILD    := build
SOURCES  := source
APP_VERSION := 2.0.4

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

ARCH     := $(SWITCH2_CPU) -mtp=soft -fPIE
CFLAGS   := -g -Wall -Wextra -Wno-unused-parameter -O2 -ffunction-sections -fdata-sections \
            $(ARCH) $(CPPFLAGS) -I$(LIBNX)/include -DVERSION=\"v$(APP_VERSION)\" -DNDEBUG
# Bring-up: log every overlay switch to /kaihen/ovl-loader.log (each line an SD write)
#CFLAGS  += -DOVLL_VERBOSE=1
ASFLAGS  := -g $(ARCH)
LDFLAGS  := -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map
# libounce without mimalloc (see <kaihen/plugin.h>).
LIBS     := -lkaihen_plugin -lounce_core
LIBDIRS  := -L$(PORTLIBS_SWITCH2)/lib -L$(LIBNX)/lib

CFILES   := $(wildcard $(SOURCES)/*.c)
SFILES   := $(wildcard $(SOURCES)/*.s) $(wildcard $(SOURCES)/*.S)
OFILES   := $(patsubst $(SOURCES)/%.c,$(BUILD)/%.o,$(CFILES)) \
            $(patsubst $(SOURCES)/%.s,$(BUILD)/%.o,$(filter %.s,$(SFILES))) \
            $(patsubst $(SOURCES)/%.S,$(BUILD)/%.o,$(filter %.S,$(SFILES)))

export LD := $(CC)

DIST_ZIP := $(TARGET)-ounce.zip

.PHONY: all clean reload dist sdout ounce
all: $(TARGET).nso reload
	@rm -rf out/
	@mkdir -p out/kaihen/plugins/$(TARGET) out/switch/Ultrahand-Reload
	@cp $(TARGET).nso out/kaihen/plugins/$(TARGET)/$(TARGET).nso
	@cp reload/Ultrahand-Reload.nro out/switch/Ultrahand-Reload/Ultrahand-Reload.nro
	@echo "built ... out/ (Switch 2)"

# ounce: the same as make; next to dist, sdout or clean it changes nothing
ounce: $(if $(filter-out ounce,$(MAKECMDGOALS)),,all)
	@:

reload:
	@$(MAKE) --no-print-directory -C reload

dist: all
	@echo making dist ...
	@rm -f $(DIST_ZIP)
	@cd out; zip -r -q -X ../$(DIST_ZIP) ./* -x "*.DS_Store" -x "__MACOSX" -x "._*"; cd ../
	@echo "built ... $(DIST_ZIP)"

sdout: dist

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
	@elf2nso $< $@
	@echo built ... $(notdir $@)

clean:
	@echo clean ...
	@rm -rf $(BUILD) $(TARGET).nso out $(DIST_ZIP)
	@$(MAKE) --no-print-directory -C reload clean

-include $(OFILES:.o=.d)
