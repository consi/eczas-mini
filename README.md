# eczas-mini

Firmware for the [ATS-Mini](https://allegro.pl/listing?string=ats-mini%20v4%20dsp%20fm%20am%20ssb) radio (ESP32-S3 and SI4732). The radio receives the
Polish e-Czas time signal on 225 kHz and becomes a clock and a time source.

Marek Wajdzik SP9UP, 2026.

<img src="docs/eczas-mini.jpg" width="420" alt="The radio with a BB Antenna loop. The clock is synchronized to the time signal. The USB cable supplies time to chronyd.">

The picture shows the radio with a BB Antenna loop. The clock is synchronized to the time signal. The USB cable supplies NMEA and PPS to `chronyd` on a computer.

## Functions

- The display shows the time, the date and the quality of the synchronization.
- The USB serial port sends NMEA 0183 sentences and a PPS pulse on the DCD line.
- The radio is an NTP server on the WiFi network.
- The clock has six alarms.
- You can set the time zone, the language and the colour scheme.
- You can turn the display in steps of 90 degrees.

## Hardware

- ATS-Mini radio with ESP32-S3-WROOM-1 N16R8 and SI4732-A10.
- A long-wave antenna for 225 kHz.
- The "1-pin mod". The firmware does not operate without it.

### 1-pin mod

The mod sends the audio output of the SI4732 to an analog input of the ESP32-S3.

1. Open the radio.
2. Solder one end of a thin insulated wire to the LOUT pin of the SI4732. This is the corner pin where the brown wire starts in the picture.
3. Solder the other end to the IO11 pad of the ESP32-S3 module. This is the pad where the brown wire ends in the picture.
4. Make sure that the wire does not touch other pins or pads.

![1-pin mod: the brown wire connects SI4732 LOUT to IO11 of the ESP32-S3 module](docs/1-pin-mod.jpg)

## Build and install

1. Install `arduino-cli` and the `esp32` core.
2. Run `make deps`. This installs the libraries.
3. Run `make build`.
4. Connect the radio to USB.
5. Run `make upload`. The default port is `/dev/ttyACM0`. Use `PORT=...` for a different port.

`make DEBUG=1 build` adds the remote control and the screenshot function for `tools/remote.py`.

## Operation

The knob is the only control.

| Action | Result |
|---|---|
| Turn | Move the highlight or change the value. |
| Press | Select or confirm. |
| Hold | Go back or cancel. |

Press the knob on the main screen to open the settings.

### First start

1. Put the antenna in a position with good reception.
2. Wait for the state `LOCKED`. The radio needs two correct time frames.
3. Set your Maidenhead locator in the settings. The radio calculates the signal delay from the distance to the transmitter.
4. Set the time zone.

### States

| State | Meaning |
|---|---|
| `SEARCHING` | The radio looks for the carrier. |
| `ACQUIRING` | The carrier is found. The radio waits for a time frame. |
| `PROVISIONAL` | One frame is received. The radio waits for a second frame. |
| `LOCKED` | The clock is synchronized. |
| `HOLDOVER` | The signal is lost. The clock continues with its crystal. |

The main screen also shows the estimated error of the clock and the signal quality of the last two minutes.

## Time outputs

### USB serial

- When the clock is synchronized, the radio sends `$GNRMC` and `$GNZDA` each second.
- The rising edge of DCD marks the start of the second.
- The sentences show status `A` when the estimated error is less than 100 ms. If not, they show `V`.
- The baud rate setting has no effect.

Host commands:

| Command | Function |
|---|---|
| `s` | Print a status line. The line starts with `#`. |
| `C<us>` | Set the device calibration in microseconds. |
| `T<us>` | Set the total delay. The radio changes the device calibration. |
| `L<locator>` | Set the Maidenhead locator, for example `LJN99MT`. |
| `D<ppm>` | Set the crystal error in ppm. |

End each command that has a value with a new line.

### NTP

Connect the radio to WiFi in the settings. Then use its IP address as an NTP server.
The server reports stratum 1 when the clock is synchronized. It reports "not synchronized" when the estimated error is more than 1 s.

## Calibration

The total delay is the device calibration plus the signal travel time.
The radio calculates the travel time from the locator. The transmitter is in Solec Kujawski (JO93DA).

The procedure below is a "poor man's calibration". It compares the radio with NTP servers through the network and USB, and the result is not accurate.
If you have a better time source, use it as the reference.

To measure the device calibration:

1. Wait for the state `LOCKED`.
2. Run `sudo make verify`. The tool compares the PPS with the GUM NTP servers.
3. Set the recommended value with `tools/verify_time.py --set-cal <us>` or in the settings.

## Languages

English, Polski, Deutsch, Čeština, Slovenčina, Українська, Lietuvių, Latviešu.

The texts are in `lang/*.json`. `lang/en.json` is the master file and contains a note for each text.

To change or add a text:

1. Edit the JSON files.
2. Run `make strings`. This checks the texts and writes `src/Strings.h` and `src/Strings.cpp`.
3. Run `make uitest`.

## Tests

| Command | Function |
|---|---|
| `make test` | Test the frame decoder and the demodulator on the computer. |
| `make uitest` | Draw each screen in each language and rotation on the computer. Report text that does not fit. The pictures are in `build/ui/`. |
| `sudo make verify` | Compare the time outputs of a connected radio with the GUM NTP servers. |

## Source files

| File | Function |
|---|---|
| `src/Capture.*` | Audio samples from the ADC, with time stamps. |
| `src/Demod.*` | Demodulator: tone search, bit decisions, frame search. |
| `src/Frame.*` | Frame decoder: Reed-Solomon, CRC, time. |
| `src/Eczas.*` | Reception control, delay settings, signal quality. |
| `src/Discipline.*` | Clock: offset and crystal error from the frames. |
| `src/SerialOut.*` | NMEA and PPS on USB. |
| `src/NtpServer.*` | NTP server. |
| `src/WifiMgr.*` | WiFi connection. |
| `src/Alarm.*` | Alarms and alarm sound. |
| `src/Ui.*` | Display and knob. |
| `src/Radio.*` | SI4732 control. |
| `tools/` | Tests, text and font generators, flash and remote-control scripts. |

`src/Strings.*` and `src/Fonts.h` are generated files. Do not edit them.
