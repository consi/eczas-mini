#include "Radio.h"
#include "Board.h"

#include <Arduino.h>
#include <Wire.h>
#include <SI4735.h>
#include "patch_full.h"

namespace radio {
namespace {

// PU2CLR SI4735 with a reliable SSB patch download (CTS polled after every 8-byte
// frame) and without the base class' re-power-up in setSSB() (which would drop the
// patch). Adapted from the ats-mini firmware's SI4735-fixed.h (MIT).
class Si4732 : public SI4735 {
public:
  void downloadPatch(const uint8_t *content, uint16_t size) {
    Wire.setClock(400000UL);
    for (uint16_t off = 0; off < size; off += 8) {
      Wire.beginTransmission(deviceAddress);
      for (uint16_t i = 0; i < 8; i++) Wire.write(pgm_read_byte_near(content + off + i));
      Wire.endTransmission();
      // wait for CTS
      uint32_t t0 = millis();
      do {
        delayMicroseconds(40);
        Wire.requestFrom(deviceAddress, (uint8_t)1);
      } while (!(Wire.read() & 0x80) && millis() - t0 < 100);
    }
    delayMicroseconds(250);
  }

  // CTS poll with a timeout: the library's waitToSend() loops forever, which is
  // unacceptable on a bus that may be stuck (ESP32 reset mid-transaction leaves
  // the SI4732 holding SDA low, and every address then appears to ACK).
  bool waitCts(uint32_t ms) {
    uint32_t t0 = millis();
    do {
      Wire.requestFrom((uint8_t)deviceAddress, (uint8_t)1);
      if (Wire.available() && (Wire.read() & 0x80)) return true;
      delayMicroseconds(200);
    } while (millis() - t0 < ms);
    return false;
  }

  void patchPowerUp() {
    waitCts(500);
    Wire.beginTransmission(deviceAddress);
    Wire.write(POWER_UP);
    Wire.write(0b00110001); // XOSCEN=1 (crystal), FUNC=1 (AM/SSB), analog audio
    Wire.write(SI473X_ANALOG_AUDIO);
    Wire.endTransmission();
    delay(maxDelayAfterPouwerUp);
  }

  void loadPatch(const uint8_t *content, uint16_t size, uint8_t audioBw) {
    queryLibraryId();
    patchPowerUp();
    delay(50);
    downloadPatch(content, size);
    // patchPowerUp() switches to FUNC=1: update currentTune so setSSBConfig() runs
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

  void setSsb(uint16_t fromKhz, uint16_t toKhz, uint16_t initialKhz, uint8_t usblsb) {
    currentMinimumFrequency = fromKhz;
    currentMaximumFrequency = toKhz;
    currentStep = 1;
    setSsb(usblsb);
    currentWorkFrequency = initialKhz;
    setFrequency(initialKhz);
  }

  uint16_t patchId() {
    getFirmware();
    return ((uint16_t)firmwareInfo.resp.PATCHH << 8) | firmwareInfo.resp.PATCHL;
  }
};

Si4732 rx;
uint8_t vol = ECZAS_VOLUME;
uint8_t addr = 0;

bool ack(uint8_t a) {
  Wire.beginTransmission(a);
  return Wire.endTransmission() == 0;
}

} // namespace

bool begin() {
  // Speaker stays silent: amplifier off. The hardware mute circuit must stay
  // RELEASED (low) - it shunts the SI4732 line output, which is also our ADC tap
  // (the ats-mini firmware does the same while decoding FT8).
  pinMode(PIN_AMP_EN, OUTPUT);
  digitalWrite(PIN_AMP_EN, LOW);
  pinMode(PIN_AUDIO_MUTE, OUTPUT);
  digitalWrite(PIN_AUDIO_MUTE, LOW);
  pinMode(PIN_POWER_ON, OUTPUT);
  digitalWrite(PIN_POWER_ON, HIGH); // SI4732 LDO on
  delay(100);

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(400000UL);

  pinMode(PIN_RESET, OUTPUT);
  digitalWrite(PIN_RESET, LOW);
  delay(10);
  digitalWrite(PIN_RESET, HIGH);
  delay(20);

  // The address depends on how the board straps SEN: 0x11 (low) or 0x63 (high).
  // The ATS-Mini straps it high.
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

  // SSB patch, verify, retry once (as the ats-mini firmware's loadSSB)
  for (int attempt = 0; attempt < 2; attempt++) {
    rx.loadPatch(ssb_patch_content, sizeof(ssb_patch_content), 3 /* 4 kHz audio BW */);
    if (rx.patchId() != 0) break;
    delay(20);
  }
  if (rx.patchId() == 0) return false;

  rx.setSsb(150, 30000, ECZAS_FREQ_KHZ, USB_MODE);
  // wide audio passband; the demodulator has its own +/-50 Hz filter.
  // DSP_AFCDIS=1: with AFC on, the tone wanders ~2 Hz and jumps ~3.5 Hz (measured).
  rx.setSSBDspAfc(1);
  rx.setSSBAvcDivider(0);
  rx.setSSBAudioBandwidth(3);
  rx.setSSBSidebandCutoffFilter(1);
  rx.setSSBAutomaticVolumeControl(1);
  rx.setSsbSoftMuteMaxAttenuation(0);
  rx.setAmSoftMuteMaxAttenuation(0);
  // As the ats-mini firmware: AVC max gain 84 dB (the chip default of ~16 dB leaves the line
  // output a few ADC counts wide), AGC on, and GPO1 high (front-end enable on
  // these boards).
  rx.setAvcAmMaxGain(84);
  rx.setAutomaticGainControl(0, 0);
  rx.setGpioCtl(1, 0, 0);
  rx.setGpio(1, 0, 0);
  rx.setSSBBfo(0);
  rx.setVolume(vol);
  return true;
}

void setVolume(uint8_t v) {
  vol = v > 63 ? 63 : v;
  rx.setVolume(vol);
}

uint8_t volume() { return vol; }
void setMute(bool on) { rx.setAudioMute(on); }
uint16_t patchId() { return rx.patchId(); }
uint8_t i2cAddress() { return addr; }

} // namespace radio
