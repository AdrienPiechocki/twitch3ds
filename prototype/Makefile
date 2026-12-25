# Prototype vidéo : « make docker » (nécessite FFMPEG=<dossier compilé par tools/build-ffmpeg.sh>).
include $(DEVKITARM)/3ds_rules
ARCH   := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
FFMPEG ?= /ff/out
CXXFLAGS := -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH) -D__3DS__ -std=gnu++17 -fno-rtti \
            -I$(FFMPEG)/include -I$(CTRULIB)/include
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,--wrap=__syscall_thread_create
LIBS   := -L$(FFMPEG)/lib -lavformat -lavcodec -lavutil -L$(CTRULIB)/lib -lcitro2d -lcitro3d -lctru -lm

all: video-test.3dsx
build/main.o: source/main.cpp source/media.hpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -c $< -o $@
video-test.elf: build/main.o
	$(CXX) $(LDFLAGS) $< $(LIBS) -o $@
video-test.smdh:
	smdhtool --create "Test video 160p" "Mesure de decodage" "Prototype" $(CTRULIB)/default_icon.png $@
video-test.3dsx: video-test.elf video-test.smdh romfs/clip160.ts
	3dsxtool $< $@ --smdh=video-test.smdh --romfs=romfs
clean:
	rm -rf build video-test.3dsx video-test.smdh video-test.elf
.PHONY: all clean
