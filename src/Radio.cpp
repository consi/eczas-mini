// SI4732 radio chip: power-up, SSB patch upload and tuning to the e-Czas signal. See Radio.h.
#include "Radio.h"
#include "Board.h"

#include <Arduino.h>
#include <Wire.h>
#include <SI4735.h>
#include "patch_full.h"

namespace radio {
namespace {

// PU2CLR SI4735 class with two changes. The SSB patch download is reliable: it waits for
// CTS (clear to send: the chip is ready) after each 8-byte frame. The SSB setup does not
// power up the chip again, because that erases the patch.
// Adapted from the ats-mini firmware's SI4735-fixed.h (MIT).
class Si4732 : public SI4735 {
public:
  // Sends the patch to the chip in frames of 8 bytes.
  void downloadPatch(const uint8_t *content, uint16_t size) {
    Wire.setClock(400000UL);
    for (uint16_t off = 0; off < size; off += 8) {
      Wire.beginTransmission(deviceAddress);
      for (uint16_t i = 0; i < 8; i++) Wire.write(pgm_read_byte_near(content + off + i));
      Wire.endTransmission();
      // Wait for CTS (bit 7 of the status byte), 100 ms maximum.
      uint32_t t0 = millis();
      do {
        delayMicroseconds(40);
        Wire.requestFrom(deviceAddress, (uint8_t)1);
      } while (!(Wire.read() & 0x80) && millis() - t0 < 100);
    }
    delayMicroseconds(250);
  }

  // Waits for CTS, `ms` milliseconds maximum. The library's waitToSend() has no time limit.
  // The I2C bus can be stuck: an ESP32 reset during a transfer leaves the SI4732
  // holding SDA low. Each address then seems to answer.
  bool waitCts(uint32_t ms) {
    uint32_t t0 = millis();
    do {
      Wire.requestFrom((uint8_t)deviceAddress, (uint8_t)1);
      if (Wire.available() && (Wire.read() & 0x80)) return true;
      delayMicroseconds(200);
    } while (millis() - t0 < ms);
    return false;
  }

  // Sends the POWER_UP command that prepares the chip for a patch.
  void patchPowerUp() {
    waitCts(500);
    Wire.beginTransmission(deviceAddress);
    Wire.write(POWER_UP);
    Wire.write(0b00110001); // PATCH=1 (a patch follows), XOSCEN=1 (crystal), FUNC=1 (AM/SSB)
    Wire.write(SI473X_ANALOG_AUDIO);
    Wire.endTransmission();
    delay(maxDelayAfterPouwerUp);
  }

  // Powers up the chip for a patch, sends the patch and sets the SSB configuration.
  void loadPatch(const uint8_t *content, uint16_t size, uint8_t audioBw) {
    queryLibraryId();
    patchPowerUp();
    delay(50);
    downloadPatch(content, size);
    // patchPowerUp() selects FUNC=1. Set currentTune to agree, or setSSBConfig() does nothing.
    currentTune = AM_TUNE_FREQ;
    currentFrequencyParams.arg.FREEZE = 0;
    currentFrequencyParams.arg.FAST = 1;
    currentFrequencyParams.arg.DUMMY1 = 0;
    currentFrequencyParams.arg.ANTCAPH = 0;
    currentFrequencyParams.arg.ANTCAPL = 1;
    lastMode = SSB_CURRENT_MODE;
    setSSBConfig(audioBw, 1, 0, 1, 0, 1);
    delay(25);
  }

  // Selects the sideband (USB or LSB) in the library state. It does not power up the chip.
  void setSsb(uint8_t usblsb) {
    currentTune = AM_TUNE_FREQ;
    currentFrequencyParams.arg.FREEZE = 0;
    currentFrequencyParams.arg.FAST = 1;
    currentFrequencyParams.arg.DUMMY1 = 0;
    currentFrequencyParams.arg.ANTCAPH = 0;
    currentFrequencyParams.arg.ANTCAPL = 1;
    setVolume(volume);
    currentSsbStatus = usblsb;
    lastMode = SSB_CURRENT_MODE;
  }

  // Sets the band limits and the sideband, then tunes to initialKhz. The step is 1 kHz.
  void setSsb(uint16_t fromKhz, uint16_t toKhz, uint16_t initialKhz, uint8_t usblsb) {
    currentMinimumFrequency = fromKhz;
    currentMaximumFrequency = toKhz;
    currentStep = 1;
    setSsb(usblsb);
    currentWorkFrequency = initialKhz;
    setFrequency(initialKhz);
  }

  // Reads the patch ID from the chip. 0 = the chip has no patch.
  uint16_t patchId() {
    getFirmware();
    return ((uint16_t)firmwareInfo.resp.PATCHH << 8) | firmwareInfo.resp.PATCHL;
  }
};

Si4732 rx;
uint8_t vol = ECZAS_VOLUME;
uint8_t addr = 0;  // I2C address of the chip, 0 = not found
SemaphoreHandle_t lock = nullptr; // only the task that holds it sends commands to the SI4732

// Returns true when a device answers (ACK) at I2C address `a`.
bool ack(uint8_t a) {
  Wire.beginTransmission(a);
  return Wire.endTransmission() == 0;
}

} // namespace

bool begin() {
  // Keep the speaker amplifier off: the speaker stays silent.
  // Keep the hardware mute circuit OFF (low). It shorts the SI4732 line output,
  // and that output also feeds the ADC.
  pinMode(PIN_AMP_EN, OUTPUT);
  digitalWrite(PIN_AMP_EN, LOW);
  pinMode(PIN_AUDIO_MUTE, OUTPUT);
  digitalWrite(PIN_AUDIO_MUTE, LOW);
  pinMode(PIN_POWER_ON, OUTPUT);
  digitalWrite(PIN_POWER_ON, HIGH); // SI4732 supply regulator on
  delay(100);

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(400000UL);

  // Reset the chip.
  pinMode(PIN_RESET, OUTPUT);
  digitalWrite(PIN_RESET, LOW);
  delay(10);
  digitalWrite(PIN_RESET, HIGH);
  delay(20);

  // Find the chip. The SEN pin of the chip sets the address: 0x11 (low) or 0x63 (high).
  // The ats-mini connects SEN high. Try 5 times.
  addr = 0;
  for (int attempt = 0; attempt < 5 && !addr; attempt++) {
    if (ack(SI473X_ADDR_SEN_HIGH)) addr = SI473X_ADDR_SEN_HIGH;
    else if (ack(SI473X_ADDR_SEN_LOW)) addr = SI473X_ADDR_SEN_LOW;
    else delay(50);
  }
  if (!addr) return false;
  rx.setDeviceI2CAddress(addr == SI473X_ADDR_SEN_HIGH ? 1 : 0);

  rx.setup(PIN_RESET, 0, /*AM function*/ 1, SI473X_ANALOG_AUDIO, XOSCEN_CRYSTAL, 0);
  delay(250);

  // Load the SSB patch and read the patch ID as a check. Try one more time on failure.
  for (int attempt = 0; attempt < 2; attempt++) {
    rx.loadPatch(ssb_patch_content, sizeof(ssb_patch_content), 3 /* 4 kHz audio BW */);
    if (rx.patchId() != 0) break;
    delay(20);
  }
  if (rx.patchId() == 0) return false;

  rx.setSsb(150, 30000, ECZAS_FREQ_KHZ, USB_MODE);
  // Use a wide audio passband. The demodulator has its own +/-50 Hz filter.
  // DSP_AFCDIS=1 sets AFC off. With AFC on, the tone drifts ~2 Hz and jumps ~3.5 Hz (measured).
  rx.setSSBDspAfc(1);
  rx.setSSBAvcDivider(0);
  rx.setSSBAudioBandwidth(3);
  rx.setSSBSidebandCutoffFilter(1);
  rx.setSSBAutomaticVolumeControl(1);
  rx.setSsbSoftMuteMaxAttenuation(0);
  rx.setAmSoftMuteMaxAttenuation(0);
  // Same values as the ats-mini firmware. AVC (automatic volume control) maximum gain is 84 dB:
  // with the chip default of ~16 dB, the line output is only a few ADC counts wide.
  // AGC (automatic gain control) is on. GPO1 is high: it enables the front end on these boards.
  rx.setAvcAmMaxGain(84);
  rx.setAutomaticGainControl(0, 0);
  rx.setGpioCtl(1, 0, 0);
  rx.setGpio(1, 0, 0);
  rx.setSSBBfo(0);
  rx.setVolume(vol);
  lock = xSemaphoreCreateMutex();
  return true;
}

// The UI task and the alarm sound task send commands. A command is several I2C transfers,
// thus only one task can send at a time.
void setVolume(uint8_t v) {
  vol = v > 63 ? 63 : v;
  if (lock) xSemaphoreTake(lock, portMAX_DELAY);
  rx.setVolume(vol);
  if (lock) xSemaphoreGive(lock);
}

uint8_t volume() { return vol; }
void setMute(bool on) {
  if (lock) xSemaphoreTake(lock, portMAX_DELAY);
  rx.setAudioMute(on);
  if (lock) xSemaphoreGive(lock);
}
uint16_t patchId() {
  if (lock) xSemaphoreTake(lock, portMAX_DELAY);
  uint16_t id = rx.patchId();
  if (lock) xSemaphoreGive(lock);
  return id;
}
uint8_t i2cAddress() { return addr; }

} // namespace radio
