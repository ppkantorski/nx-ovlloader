#---------------------------------------------------------------------------------
# ovll: nx-ovlloader as a kaiHEN plugin (NSO) for Switch 2, built with libounce.
#
#   make            builds ovll.nso
#   make clean
#
# Install: copy ovll.nso to /kaihen/plugins/ on the SD card.
#
# Packaging/startup mirrors kaihen-ftpd-plugin: a plain NSO via elf2nso with
# no custom NPDM (ns2jb cannot use one for plugins), pluginRuntimeInitialize,
# empty __appInit/__appExit, and -lkaihen_plugin -lounce_core.
# NROs are mapped the same way ounce-hbloader maps them (ldrRoLoadNro from
# heap staging + hbloaderSwitch2Enter); see source/main.cpp.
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
# -Wno-missing-field-initializers: libnx/libounce's serviceDispatch* macros (and kaihen.h's
# wrappers around them) fill SfDispatchParams with designated initializers, which GCC flags
# in C++ under -Wextra for every member left zero (all of them correct). -Wextra stays on.
CXXFLAGS := $(CFLAGS) -std=gnu++20 -fno-rtti -fno-exceptions -Wno-missing-field-initializers
ASFLAGS  := -g $(ARCH)
LDFLAGS  := -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map
# libounce without mimalloc (see <kaihen/plugin.h>).
LIBS     := -lkaihen_plugin -lounce_core
LIBDIRS  := -L$(PORTLIBS_SWITCH2)/lib -L$(LIBNX)/lib

CFILES   := $(wildcard $(SOURCES)/*.c)
CPPFILES := $(wildcard $(SOURCES)/*.cpp)
SFILES   := $(wildcard $(SOURCES)/*.s) $(wildcard $(SOURCES)/*.S)
OFILES   := $(patsubst $(SOURCES)/%.c,$(BUILD)/%.o,$(CFILES)) \
            $(patsubst $(SOURCES)/%.cpp,$(BUILD)/%.o,$(CPPFILES)) \
            $(patsubst $(SOURCES)/%.s,$(BUILD)/%.o,$(filter %.s,$(SFILES))) \
            $(patsubst $(SOURCES)/%.S,$(BUILD)/%.o,$(filter %.S,$(SFILES)))

ifeq ($(strip $(CPPFILES)),)
export LD := $(CC)
else
export LD := $(CXX)
endif

.PHONY: all clean
all: $(TARGET).nso

$(BUILD):
	@mkdir -p $@

$(BUILD)/%.o: $(SOURCES)/%.c | $(BUILD)
	@echo $(notdir $<)
	@$(CC) -MMD -MP $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(SOURCES)/%.cpp | $(BUILD)
	@echo $(notdir $<)
	@$(CXX) -MMD -MP $(CXXFLAGS) -c $< -o $@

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
	@rm -rf $(BUILD) $(TARGET).nso

-include $(OFILES:.o=.d)
