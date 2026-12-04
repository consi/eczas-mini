// Bluetooth LE (BLE) Current Time Service: the time server and the clock setter of Ble.h.
// One task owns the Bluetooth stack. The other functions only set flags or copy the status.
#include "Ble.h"
#include "Discipline.h"
#include "Prefs.h"

#include <Arduino.h>
#include <BLEDevice.h>
#include <esp_timer.h>
#include <time.h>

namespace ble {
namespace {

// Bluetooth UUIDs: the Current Time Service and its two characteristics (data values).
const uint16_t kService = 0x1805, kCurrentTime = 0x2A2B, kLocalTimeInfo = 0x2A0F;

// Flags that other tasks set and the Bluetooth task reads.
Config cfg = {true, false, 60};
volatile bool want = false;     // Bluetooth must be on
volatile bool restart = false;  // the settings changed: start the stack again
volatile bool roundNow = false; // start a round of the clock setter now
volatile Phase phase = Phase::Off;

// The result of the last round. The mutex `mux` protects these values.
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
Device devs[kMaxDevices];
int devCount = 0;
uint8_t found = 0, setOk = 0;
volatile uint8_t clients = 0; // devices connected to the time server
uint32_t roundEndMs = 0;
bool roundDone = false;

BLECharacteristic *timeChar = nullptr, *infoChar = nullptr;

// Returns the number of days from 1970-01-01 to the given calendar date.
int64_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  int64_t era = (y >= 0 ? y : y - 399) / 400;
  int yoe = (int)(y - era * 400);
  int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// Makes the Current Time value (10 bytes) and the Local Time Information value (2 bytes)
// for this moment. Returns false, and writes nothing, while the clock is not locked.
bool timeBytes(uint8_t now[10], uint8_t info[2]) {
  if (discipline::state() != discipline::State::Locked) return false;
  // The time now, in microseconds since 1970 (UTC), then as local date and time.
  uint64_t t0 = (uint64_t)esp_timer_get_time();
  int64_t us = (int64_t)t0 + discipline::offsetAtUs(t0);
  time_t t = (time_t)(us / 1000000LL);
  struct tm tm;
  localtime_r(&t, &tm);
  int year = tm.tm_year + 1900;
  now[0] = (uint8_t)year; // the year uses 2 bytes, low byte first
  now[1] = (uint8_t)(year >> 8);
  now[2] = (uint8_t)(tm.tm_mon + 1);
  now[3] = (uint8_t)tm.tm_mday;
  now[4] = (uint8_t)tm.tm_hour;
  now[5] = (uint8_t)tm.tm_min;
  now[6] = (uint8_t)tm.tm_sec;
  now[7] = (uint8_t)(tm.tm_wday ? tm.tm_wday : 7); // 1 = Monday .. 7 = Sunday
  now[8] = (uint8_t)((us % 1000000LL) * 256 / 1000000LL); // part of the second, in units of 1/256 s
  now[9] = 0; // adjust reason: none
  // The offset of the time zone from UTC, in seconds. `dstS` is the daylight saving part.
  int64_t local = daysFromCivil(year, tm.tm_mon + 1, tm.tm_mday) * 86400LL + tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
  int offS = (int)(local - (int64_t)t);
  int dstS = tm.tm_isdst > 0 ? 3600 : 0;
  info[0] = (uint8_t)(int8_t)((offS - dstS) / 900); // standard time offset, in units of 15 minutes
  info[1] = (uint8_t)(dstS / 900);                  // 0 = standard time, 4 = +1 h
  return true;
}

// Puts the time of this moment into the two values of the time server.
// The values are all zero while the clock is not locked.
void refreshServer() {
  uint8_t now[10] = {0}, info[2] = {0};
  timeBytes(now, info);
  if (timeChar) timeChar->setValue(now, sizeof(now));
  if (infoChar) infoChar->setValue(info, sizeof(info));
}

// Updates the values at each read. Thus a client gets the time of the read moment.
class ReadNow : public BLECharacteristicCallbacks {
  void onRead(BLECharacteristic *) override { refreshServer(); }
};
// Advertising: the broadcast that lets other devices find the ats-mini.
// Advertising stops when a client connects. This flag tells the task to start it again.
volatile bool advertise = false;
// Counts the connected clients.
class Clients : public BLEServerCallbacks {
  void onConnect(BLEServer *) override { clients = clients + 1; advertise = true; }
  void onDisconnect(BLEServer *) override { if (clients) clients = clients - 1; advertise = true; }
};
ReadNow readNow;
Clients clientsCb;

// Creates the time server: the service, its two values, and the advertising.
// Current Time permits read and notification. Local Time Information permits read only.
void serverUp() {
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(&clientsCb);
  BLEService *svc = server->createService(BLEUUID(kService));
  timeChar = svc->createCharacteristic(BLEUUID(kCurrentTime), BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  infoChar = svc->createCharacteristic(BLEUUID(kLocalTimeInfo), BLECharacteristic::PROPERTY_READ);
  timeChar->setCallbacks(&readNow);
  infoChar->setCallbacks(&readNow);
  refreshServer();
  svc->start();
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(BLEUUID(kService));
  adv->setScanResponse(true);
  BLEDevice::startAdvertising();
}

// Connects to one clock and writes the time. The connect timeout is 5000 ms.
// The function makes the bytes immediately before the write. Thus the connect time adds no delay.
// Returns true if the clock accepted the Current Time value.
bool setOne(BLEClient *client, BLEAdvertisedDevice &dev) {
  if (!client->connect(dev.getAddress(), dev.getAddressType(), 5000)) return false;
  bool ok = false;
  BLERemoteService *svc = client->getService(BLEUUID(kService));
  BLERemoteCharacteristic *ch = svc ? svc->getCharacteristic(BLEUUID(kCurrentTime)) : nullptr;
  uint8_t now[10], info[2];
  if (ch && ch->canWrite() && timeBytes(now, info)) {
    ok = ch->writeValue(now, sizeof(now), true);
    // Local Time Information is optional. Write it only if the clock permits the write.
    BLERemoteCharacteristic *li = svc->getCharacteristic(BLEUUID(kLocalTimeInfo));
    if (ok && li && li->canWrite()) li->writeValue(info, sizeof(info), true);
  }
  client->disconnect();
  return ok;
}

// Does one round of the clock setter: scans for clocks, sets each clock, saves the result.
void runRound(BLEClient *client) {
  // Scan for 6 s. Keep the devices that offer the Current Time Service, at most kMaxDevices.
  phase = Phase::Scanning;
  BLEScan *scan = BLEDevice::getScan();
  scan->setActiveScan(true); // an active scan also gets the device names
  scan->setInterval(100);
  scan->setWindow(80);
  BLEScanResults *res = scan->start(6, false);
  static BLEAdvertisedDevice list[kMaxDevices];
  int n = 0;
  for (int i = 0; res && i < res->getCount() && n < kMaxDevices; i++) {
    BLEAdvertisedDevice d = res->getDevice(i);
    if (d.isAdvertisingService(BLEUUID(kService))) list[n++] = d;
  }
  scan->clearResults();

  // Set each clock. Skip the clocks that remain if Bluetooth goes off or the settings change.
  Device out[kMaxDevices];
  int good = 0;
  phase = Phase::Setting;
  for (int i = 0; i < n; i++) {
    String name = list[i].haveName() && list[i].getName().length() ? list[i].getName() : list[i].getAddress().toString();
    snprintf(out[i].name, sizeof(out[i].name), "%s", name.c_str());
    out[i].ok = want && !restart && setOne(client, list[i]);
    good += out[i].ok;
  }
  // Save the result for status() and devices().
  portENTER_CRITICAL(&mux);
  memcpy(devs, out, sizeof(devs));
  devCount = n;
  found = (uint8_t)n;
  setOk = (uint8_t)good;
  roundEndMs = millis();
  roundDone = true;
  portEXIT_CRITICAL(&mux);
}

// The Bluetooth task. Only this task calls the Bluetooth stack.
void task(void *) {
  for (;;) {
    // Wait until Bluetooth must be on. Then start the stack and the selected roles.
    if (!want) { phase = Phase::Off; vTaskDelay(pdMS_TO_TICKS(200)); continue; }
    phase = Phase::Starting;
    restart = false;
    BLEDevice::init("eczas-mini");
    timeChar = infoChar = nullptr;
    clients = 0;
    if (cfg.server) serverUp();
    BLEClient *client = cfg.setter ? BLEDevice::createClient() : nullptr;

    uint32_t nextRound = millis() + 15000; // the first round starts 15 s after the stack starts
    uint32_t lastNotify = 0;
    bool wasLocked = false;
    // Run each 250 ms until Bluetooth must go off or the settings change.
    while (want && !restart) {
      bool locked = discipline::state() == discipline::State::Locked;
      phase = locked ? Phase::Idle : Phase::NoTime;
      if (cfg.server) {
        if (advertise) { advertise = false; BLEDevice::startAdvertising(); }
        refreshServer();
        // Notify the clients when the clock becomes locked, and then each 15 minutes.
        if (locked && clients && (!wasLocked || millis() - lastNotify > 15UL * 60UL * 1000UL)) {
          lastNotify = millis();
          timeChar->notify();
        }
      }
      wasLocked = locked;
      // Do a round when its time comes or when setNow() asks for one. The clock must be locked.
      if (client && locked && (roundNow || (int32_t)(millis() - nextRound) >= 0)) {
        roundNow = false;
        runRound(client);
        nextRound = millis() + cfg.intervalMin * 60000UL;
      }
      roundNow = false; // a setNow() call that cannot run now is lost
      vTaskDelay(pdMS_TO_TICKS(250));
    }
    // Stop the stack. The outer loop starts it again if Bluetooth must stay on.
    phase = Phase::Starting;
    BLEDevice::deinit(false);
    timeChar = infoChar = nullptr;
    clients = 0;
  }
}

} // namespace

// Loads the settings and creates the Bluetooth task on core 0.
// The interval must be 15, 60, 360 or 1440 minutes. Any other value becomes 60.
void begin() {
  Preferences p;
  if (prefs::open(p)) {
    cfg.server = p.getBool("btsrv", true);
    cfg.setter = p.getBool("btset", false);
    int iv = p.getInt("btint", 60);
    cfg.intervalMin = (uint16_t)(iv == 15 || iv == 360 || iv == 1440 ? iv : 60);
    p.end();
  }
  xTaskCreatePinnedToCore(task, "ble", 8192, nullptr, 3, nullptr, 0);
}

void start() { want = true; }
void stop() { want = false; }
Config config() { return cfg; }

// Saves the settings. The task then stops the stack and starts it again with the new settings.
void setConfig(const Config &c) {
  cfg = c;
  Preferences p;
  if (prefs::open(p, false)) {
    p.putBool("btsrv", cfg.server);
    p.putBool("btset", cfg.setter);
    p.putInt("btint", cfg.intervalMin);
    p.end();
  }
  restart = true;
}

void setNow() { roundNow = true; }

Status status() {
  Status s;
  s.phase = phase;
  s.clients = clients;
  portENTER_CRITICAL(&mux);
  s.found = found;
  s.set = setOk;
  s.roundAgeS = roundDone ? (millis() - roundEndMs) / 1000 : UINT32_MAX;
  portEXIT_CRITICAL(&mux);
  return s;
}

int devices(Device out[kMaxDevices]) {
  portENTER_CRITICAL(&mux);
  memcpy(out, devs, sizeof(devs));
  int n = devCount;
  portEXIT_CRITICAL(&mux);
  return n;
}

} // namespace ble
