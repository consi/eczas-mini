ARDUINO_CLI := arduino-cli
FQBN        := esp32:esp32:esp32s3:CDCOnBoot=cdc,USBMode=default,PSRAM=opi,FlashSize=16M,FlashMode=qio,PartitionScheme=huge_app,DebugLevel=none
PORT        ?= /dev/ttyACM0
BUILD_EPOCH := $(shell date +%s)

# USBMode=default is required: PPS on DCD uses TinyUSB CDC ACM notifications,
# which the ESP32-S3 "Hardware CDC and JTAG" peripheral cannot send.

# DEBUG=1 adds the serial test helpers: UI remote control and screenshots
# (tools/remote.py).
DEBUG ?= 0
DEFINES := -DECZAS_BUILD_EPOCH=$(BUILD_EPOCH)
ifeq ($(DEBUG),1)
DEFINES += -DECZAS_DEBUG
endif

OPTIONS := \
	--build-property "compiler.cpp.extra_flags=$(DEFINES)" \
	--warnings all

all: build

build:
	$(ARDUINO_CLI) compile -e --fqbn $(FQBN) $(OPTIONS) .

# the running firmware cannot be reset by esptool: tools/flash.sh puts it into
# the bootloader first
upload: build
	tools/flash.sh $(PORT) $(FQBN)

# host-side decoder/demodulator tests (no hardware needed)
test:
	mkdir -p build
	g++ -O2 -Wall -o build/eczas_test tools/eczas_test.cpp src/Frame.cpp src/Demod.cpp src/Fft.cpp
	./build/eczas_test

# string tables (src/Strings.*) from lang/*.json; run after editing a translation
strings:
	python3 -B tools/mkstrings.py

# fonts (src/Fonts.h) from Liberation Sans; only needed when the character set changes
fonts:
	python3 -B tools/mkfonts.py

# render every screen in every language and rotation on the host and report
# text that overflows or overlaps; pictures in build/ui/
uitest: strings
	python3 -B tools/uitest.py

# on-air verification against tempus1/2.gum.gov.pl (needs the radio on USB)
verify:
	python3 -B tools/verify_time.py --port $(PORT)

# one-time dependency install (uses the already-installed esp32 core)
deps:
	$(ARDUINO_CLI) lib install "PU2CLR SI4735@2.1.8" "TFT_eSPI@2.5.43"

clean:
	rm -rf build

.PHONY: all build upload test strings fonts uitest verify deps clean
