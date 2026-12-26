# Test sur PC : « make -C tests » (hors ligne) ou « make -C tests live » (vrai Twitch).
CXX ?= g++
FLAGS := -std=gnu++17 -g -O1 -Wall -fsanitize=address,undefined -I../source/core $(shell pkg-config --cflags libavcodec libavformat libavutil libcurl jansson libpng)
LIBS := $(shell pkg-config --libs libavcodec libavformat libavutil libcurl jansson libpng) -lgif -lpthread
CA ?= ../romfs/cacert.pem
SRC := live.cpp $(wildcard ../source/core/*.cpp)

test: live
	@true
live: live_bin
	./live_bin $(if $(filter live,$(MAKECMDGOALS)),$(CA))
live_bin: $(SRC) $(wildcard ../source/core/*.hpp)
	$(CXX) $(FLAGS) $(SRC) -o $@ $(LIBS)
.PHONY: test live
