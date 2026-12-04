# Build, upload and test commands for the eczas-mini firmware. The build uses arduino-cli.
# FQBN: the board name and board options for arduino-cli.
ARDUINO_CLI := arduino-cli
FQBN        := esp32:esp32:esp32s3:CDCOnBoot=cdc,USBMode=default,PSRAM=opi,FlashSize=16M,FlashMode=qio,PartitionScheme=huge_app,DebugLevel=none
PORT        ?= /dev/ttyACM0
# Build time in seconds since 1970. The firmware gets it as ECZAS_BUILD_EPOCH.
BUILD_EPOCH := $(shell date +%s)

# USBMode=default is necessary. PPS (one pulse each second) on DCD uses TinyUSB CDC ACM notifications.
# The ESP32-S3 "Hardware CDC and JTAG" peripheral cannot send them.

# DEBUG=1 adds the serial test commands: keys that control the UI, and screenshots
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

# Compile the firmware. The -e option also puts the binaries in build/.
build:
	$(ARDUINO_CLI) compile -e --fqbn $(FQBN) $(OPTIONS) .

# esptool cannot reset the running firmware. tools/flash.sh starts the bootloader first,
# then it writes the firmware.
upload: build
	tools/flash.sh $(PORT) $(FQBN)

# Build and run the decoder and demodulator tests on the computer. No hardware is necessary.
test:
	mkdir -p build
	g++ -O2 -Wall -o build/eczas_test tools/eczas_test.cpp src/Frame.cpp src/Demod.cpp src/Fft.cpp
	./build/eczas_test

# Make the string tables (src/Strings.*) from lang/*.json. Run this after you edit a translation.
strings:
	python3 -B tools/mkstrings.py

# Make the fonts (src/Fonts.h) from Liberation Sans. Run this only when the character set changes.
fonts:
	python3 -B tools/mkfonts.py

# Draw each screen in each language and rotation on the computer. Report text that
# overflows or overlaps. The pictures go to build/ui/.
uitest: strings
	python3 -B tools/uitest.py

# Compare the received time with the NTP servers tempus1/2.gum.gov.pl. Connect the ats-mini to USB first.
verify:
	python3 -B tools/verify_time.py --port $(PORT)

# Install the libraries. Run this one time. The esp32 core must be installed already.
deps:
	$(ARDUINO_CLI) lib install "PU2CLR SI4735@2.1.8" "TFT_eSPI@2.5.43"

clean:
	rm -rf build

.PHONY: all build upload test strings fonts uitest verify deps clean
