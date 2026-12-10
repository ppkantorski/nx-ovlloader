#---------------------------------------------------------------------------------
# ovll: nx-ovlloader as a kaiHEN plugin (NSO) for Switch 2, built with libounce.
#
#   make            builds ovll.nso and Ultrahand Reload (reload/), and lays them out
#                   in out/ as they go on the SD card
#   make clean
#
# Install: copy the contents of out/ to the SD card:
#   out/kaihen/plugins/ovll.nso                          the loader (a kaiHEN plugin)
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

include $(DEVKITPRO)/libounce/switch2_rules

TARGET   := ovll
BUILD    := build
SOURCES  := source
APP_VERSION := 2.0.4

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

.PHONY: all clean reload dist
all: $(TARGET).nso reload dist

reload:
	@$(MAKE) --no-print-directory -C reload

dist: $(TARGET).nso reload
	@mkdir -p out/kaihen/plugins out/switch/Ultrahand-Reload
	@cp $(TARGET).nso out/kaihen/plugins/$(TARGET).nso
	@cp reload/Ultrahand-Reload.nro out/switch/Ultrahand-Reload/Ultrahand-Reload.nro
	@echo built ... out/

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
	@rm -rf $(BUILD) $(TARGET).nso out
	@$(MAKE) --no-print-directory -C reload clean

-include $(OFILES:.o=.d)
