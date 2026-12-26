# Twitch3DS : « make docker », ou « make FFMPEG=<dossier> » avec devkitARM.
FFMPEG ?= $(CURDIR)/ffmpeg
ifeq ($(MAKECMDGOALS),docker)
# Compile d'abord FFmpeg (une fois) dans ffmpeg/, puis l'application.
docker:
	docker run --rm -v "$(CURDIR)":/src -w /src devkitpro/devkitarm sh tools/docker-build.sh $(shell id -u):$(shell id -g)
.PHONY: docker
else

ifeq ($(strip $(DEVKITARM)),)
$(error "DEVKITARM n'est pas défini : installez devkitPro (3ds-dev) ou lancez « make docker »")
endif
TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

TARGET      := twitch3ds
BUILD       := build
SOURCES     := source/core source/3ds
ROMFS       := romfs
APP_TITLE   := Twitch3DS
APP_DESCRIPTION := Unofficial Twitch client
APP_AUTHOR  := Twitch3DS

ARCH    := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS  := -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH) $(INCLUDE) -D__3DS__
CXXFLAGS := $(CFLAGS) -fno-rtti -std=gnu++17
ASFLAGS := -g $(ARCH)
LDFLAGS  = -specs=3dsx.specs -g $(ARCH) -Wl,--wrap=__syscall_thread_create -Wl,-Map,$(notdir $*.map)
LIBS    := -lcitro2d -lcitro3d -lavformat -lavcodec -lavutil -ljansson -lgif -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lpng -lz -lctru -lm
LIBDIRS := $(FFMPEG) $(CTRULIB) $(PORTLIBS)
export FFMPEG

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT  := $(CURDIR)/$(TARGET)
export TOPDIR  := $(CURDIR)
export VPATH   := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)
CPPFILES       := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
export LD      := $(CXX)
export OFILES  := $(CPPFILES:.cpp=.o)
export INCLUDE := $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD) -I$(CURDIR)/source/core
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
export APP_ICON := $(TOPDIR)/meta/icon.png
export _3DSXDEPS := $(OUTPUT).smdh
export _3DSXFLAGS += --smdh=$(OUTPUT).smdh --romfs=$(CURDIR)/$(ROMFS)

.PHONY: all clean
all: $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
$(BUILD):
	@mkdir -p $@
clean:
	@rm -rf $(BUILD) $(TARGET).3dsx $(TARGET).smdh $(TARGET).elf $(TARGET).cia

else

$(OUTPUT).3dsx: $(OUTPUT).elf $(_3DSXDEPS)
$(OUTPUT).elf: $(OFILES)
-include $(DEPSDIR)/*.d

endif
endif
