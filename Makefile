# Build, upload and test commands for the eczas-mini firmware. The build uses arduino-cli.
# FQBN: the board name and board options for arduino-cli.
ARDUINO_CLI := arduino-cli
# The esp32 core of the build. 3.3.3 has ESP-IDF v5.5.1. Change it only with a new test of the time outputs.
CORE_VERSION := 3.3.3
CORE        := esp32:esp32@$(CORE_VERSION)
CORE_URL    := https://espressif.github.io/arduino-esp32/package_esp32_index.json
FQBN        := esp32:esp32:esp32s3:CDCOnBoot=cdc,USBMode=default,PSRAM=opi,FlashSize=16M,FlashMode=qio,PartitionScheme=app3M_fat9M_16MB,DebugLevel=none
PORT        ?= /dev/ttyACM0
# Build time in seconds since 1970. The firmware gets it as ECZAS_BUILD_EPOCH.
# Firmware version: the git tag of the commit without the "v" (v0.6.0 -> 0.6.0), else "dev".
# The build writes it into src/Version.h (not in git). The release workflow sets VERSION.
VERSION ?= $(or $(shell git describe --tags --exact-match --match 'v*' 2>/dev/null | sed 's/^v//'),dev)
BUILD_EPOCH := $(shell date +%s)

# PartitionScheme=app3M_fat9M_16MB has two 3 MB application partitions for the update over WiFi.

# USBMode=default is necessary. PPS (one pulse each second) on DCD uses TinyUSB CDC ACM notifications.
# The ESP32-S3 "Hardware CDC and JTAG" peripheral cannot send them.

# DEBUG=1 adds the serial test commands: keys that control the UI, and screenshots
# (tools/remote.py).
DEBUG ?= 0
DEFINES := -DECZAS_BUILD_EPOCH=$(BUILD_EPOCH)
# The ESP-IDF and TinyUSB headers give many "missing initializer" warnings (-Wextra) for their register structs.
DEFINES += -Wno-missing-field-initializers
ifeq ($(DEBUG),1)
DEFINES += -DECZAS_DEBUG
endif

# Firmware update over WiFi (src/Ota.h). The radio keeps the password: settings, Connectivity,
# "Update over WiFi". "make ota" reads it from OTA_PASSWORD or from the file .ota-password (not in git).
OTA_PASSWORD_FILE := .ota-password
OTA_HOST ?= eczas-mini.local
ESPOTA = $(lastword $(wildcard $(shell $(ARDUINO_CLI) config get directories.data)/packages/esp32/hardware/esp32/*/tools/espota.py))
BUILD_DIR := build/esp32.esp32.esp32s3
BIN := $(BUILD_DIR)/eczas-mini.ino.bin

OPTIONS := \
	--build-property "compiler.cpp.extra_flags=$(DEFINES)" \
	--warnings all

all: build

# Compile the firmware. The -e option also puts the binaries in build/.
build: version
	$(ARDUINO_CLI) compile -e --fqbn $(FQBN) $(OPTIONS) .
	@# boot_app0.bin (otadata that selects app0) is not in the export. A USB flash and the release need it.
	cp "$$($(ARDUINO_CLI) config get directories.data)/packages/esp32/hardware/esp32/$(CORE_VERSION)/tools/partitions/boot_app0.bin" $(BUILD_DIR)/

# Write src/Version.h. Change the file only when the version changes, to keep the build cache.
version:
	@printf '#pragma once\n#define ECZAS_VERSION "%s"\n' '$(VERSION)' > src/Version.h.tmp
	@cmp -s src/Version.h.tmp src/Version.h && rm src/Version.h.tmp || mv src/Version.h.tmp src/Version.h

# esptool cannot reset the running firmware. tools/flash.sh starts the bootloader first,
# then it writes the firmware.
upload: build
	tools/flash.sh $(PORT) $(FQBN)

# Build, then send the firmware over WiFi. The radio must be in WiFi mode and connected.
# OTA_HOST=<address> selects the radio. The default is its mDNS name.
ota: build
	@pw="$${OTA_PASSWORD:-$$(cat $(OTA_PASSWORD_FILE) 2>/dev/null)}"; \
	  test -n "$$pw" || { echo "Set OTA_PASSWORD or put the password in $(OTA_PASSWORD_FILE)"; exit 1; }; \
	  python3 $(ESPOTA) -i $(OTA_HOST) -p 3232 -a "$$pw" -f $(BIN) -r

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

# Install the esp32 core and the libraries. Run this one time.
deps:
	$(ARDUINO_CLI) core update-index --additional-urls $(CORE_URL)
	$(ARDUINO_CLI) core install $(CORE) --additional-urls $(CORE_URL)
	$(ARDUINO_CLI) lib install "PU2CLR SI4735@2.1.8" "TFT_eSPI@2.5.43"

clean:
	rm -rf build

.PHONY: all build version ota upload test strings fonts uitest verify deps clean
