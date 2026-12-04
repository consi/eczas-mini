// Bluetooth LE (BLE): the time server and the clock setter of Ble.h.
// BleProtos.h has the rules and the bytes for each clock family.
// One task owns the Bluetooth stack. The other functions only set flags or copy the status.
#include "Ble.h"
#include "BleProtos.h"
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
// Reference Time Update Service: a client asks the server to get the time from its source.
const uint16_t kRefUpdate = 0x1806, kUpdateControl = 0x2A16, kUpdateState = 0x2A17;
// Next DST Change Service: the date of the next change of daylight saving time (DST).
const uint16_t kNextDst = 0x1807, kTimeWithDst = 0x2A11;
const uint16_t kEnvSensing = 0x181A; // Environmental Sensing: thermometers send their data under this UUID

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

BLECharacteristic *timeChar = nullptr, *infoChar = nullptr, *stateChar = nullptr, *dstChar = nullptr;

// Returns the number of days from 1970-01-01 to the given calendar date.
int64_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  int64_t era = (y >= 0 ? y : y - 399) / 400;
  int yoe = (int)(y - era * 400);
  int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// Fills `m` for the UTC second `t`: the local date and time and the offset of the time zone.
void momentAt(time_t t, bleproto::Moment &m) {
  struct tm tm;
  localtime_r(&t, &tm);
  m.utc = (int64_t)t;
  m.year = tm.tm_year + 1900;
  m.month = tm.tm_mon + 1;
  m.day = tm.tm_mday;
  m.hour = tm.tm_hour;
  m.minute = tm.tm_min;
  m.second = tm.tm_sec;
  m.weekday = tm.tm_wday ? tm.tm_wday : 7;
  m.frac256 = 0;
  // The offset of the time zone: the local time as seconds, minus UTC.
  int64_t local = daysFromCivil(m.year, m.month, m.day) * 86400LL + m.hour * 3600 + m.minute * 60 + m.second;
  m.offsetS = (int32_t)(local - m.utc);
  m.dstS = tm.tm_isdst > 0 ? 3600 : 0;
}

// Returns the UTC time now in microseconds since 1970, or -1 while the clock is not locked.
int64_t utcNowUs() {
  if (discipline::state() != discipline::State::Locked) return -1;
  uint64_t t0 = (uint64_t)esp_timer_get_time();
  return (int64_t)t0 + discipline::offsetAtUs(t0);
}

// Reads the clock: this moment as UTC and as local time.
// Returns false while the clock is not locked.
bool momentNow(bleproto::Moment &m) {
  int64_t us = utcNowUs();
  if (us < 0) return false;
  momentAt((time_t)(us / 1000000LL), m);
  m.frac256 = (int)((us % 1000000LL) * 256 / 1000000LL);
  return true;
}

// Finds the next change of daylight saving time in the 366 days after `m`.
// Sets `change` to the local date and time of the change, as the old local time shows it
// (example: 02:00:00 for a change at 01:00 UTC in a UTC+1 zone).
// Sets `dstAfterS` to the DST offset after the change. Returns false if the zone has no change.
bool nextDstChange(const bleproto::Moment &m, bleproto::Moment &change, int32_t &dstAfterS) {
  bleproto::Moment x;
  // Step in days until the DST offset is different. Then halve the interval down to 1 s.
  int64_t lo = m.utc, hi = 0;
  for (int d = 1; d <= 366 && !hi; d++) {
    momentAt((time_t)(m.utc + d * 86400LL), x);
    if (x.dstS != m.dstS) hi = x.utc; else lo = x.utc;
  }
  if (!hi) return false;
  while (hi - lo > 1) {
    int64_t mid = lo + (hi - lo) / 2;
    momentAt((time_t)mid, x);
    if (x.dstS != m.dstS) hi = mid; else lo = mid;
  }
  momentAt((time_t)hi, x);
  dstAfterS = x.dstS;
  // The moment of the change, written with the offset that is valid before the change.
  momentAt((time_t)lo, change);
  time_t local = (time_t)(hi + change.offsetS);
  struct tm g;
  gmtime_r(&local, &g); // gmtime_r only splits the seconds into date and time here
  change.year = g.tm_year + 1900; change.month = g.tm_mon + 1; change.day = g.tm_mday;
  change.hour = g.tm_hour; change.minute = g.tm_min; change.second = g.tm_sec;
  return true;
}

// Makes the Current Time value (10 bytes) and the Local Time Information value (2 bytes)
// for this moment. Returns false, and writes nothing, while the clock is not locked.
bool timeBytes(uint8_t now[10], uint8_t info[2]) {
  bleproto::Moment m;
  if (!momentNow(m)) return false;
  bleproto::payload(bleproto::Kind::Cts, m, now);
  bleproto::localInfo(m, info);
  return true;
}

// Puts the time of this moment into the two values of the time server.
// The values are all zero while the clock is not locked.
void refreshServer() {
  uint8_t now[10] = {0}, info[2] = {0};
  bool locked = timeBytes(now, info);
  if (timeChar) timeChar->setValue(now, sizeof(now));
  if (infoChar) infoChar->setValue(info, sizeof(info));
  uint8_t state[2];
  bleproto::updateState(locked, state);
  if (stateChar) stateChar->setValue(state, sizeof(state));
}

// Puts the next change of daylight saving time into the Next DST Change value.
// The search uses many time conversions, thus the task calls this only one time each minute.
void refreshDst() {
  uint8_t v[8];
  bleproto::Moment m, change = {};
  int32_t after = 0;
  bool known = momentNow(m) && nextDstChange(m, change, after);
  bleproto::timeWithDst(known, change, after, v);
  if (dstChar) dstChar->setValue(v, sizeof(v));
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

// Creates the time server: three services and the advertising.
//   Current Time (0x1805): Current Time permits read and notification, Local Time Information read.
//   Reference Time Update (0x1806): a client can ask for a time update and read the state.
//     The ats-mini accepts the request and does nothing: it listens to the time signal continuously.
//   Next DST Change (0x1807): the next change of daylight saving time, read only.
void serverUp() {
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(&clientsCb);
  BLEService *svc = server->createService(BLEUUID(kService));
  timeChar = svc->createCharacteristic(BLEUUID(kCurrentTime), BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  infoChar = svc->createCharacteristic(BLEUUID(kLocalTimeInfo), BLECharacteristic::PROPERTY_READ);
  timeChar->setCallbacks(&readNow);
  infoChar->setCallbacks(&readNow);
  BLEService *upd = server->createService(BLEUUID(kRefUpdate));
  upd->createCharacteristic(BLEUUID(kUpdateControl), BLECharacteristic::PROPERTY_WRITE_NR);
  stateChar = upd->createCharacteristic(BLEUUID(kUpdateState), BLECharacteristic::PROPERTY_READ);
  stateChar->setCallbacks(&readNow);
  BLEService *dst = server->createService(BLEUUID(kNextDst));
  dstChar = dst->createCharacteristic(BLEUUID(kTimeWithDst), BLECharacteristic::PROPERTY_READ);
  refreshServer();
  refreshDst();
  svc->start();
  upd->start();
  dst->start();
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(BLEUUID(kService));
  adv->addServiceUUID(BLEUUID(kRefUpdate));
  adv->addServiceUUID(BLEUUID(kNextDst));
  adv->setScanResponse(true);
  BLEDevice::startAdvertising();
}

// One clock that the scan found, and its family.
struct Found {
  BLEAdvertisedDevice dev;
  bleproto::Kind kind;
  char name[24];
};

// The last notification from a Casio watch. The Bluetooth stack calls casioNotify().
uint8_t casioBuf[24];
volatile int casioLen = 0;
void casioNotify(BLERemoteCharacteristic *, uint8_t *data, size_t len, bool) {
  if (casioLen || len > sizeof(casioBuf)) return; // the task did not read the last one yet
  memcpy(casioBuf, data, len);
  casioLen = (int)len;
}

// Does the Casio session before the time write: reads each settings register and writes it back.
// `data` is the data characteristic: the watch sends notifications there and accepts writes there.
// Returns false if the watch does not answer in 2 s or reports an error (first byte FF).
bool casioPrepare(BLERemoteService *svc, BLERemoteCharacteristic *data, const char *model) {
  BLERemoteCharacteristic *ask = svc->getCharacteristic(BLEUUID(String(bleproto::kCasioRequest)));
  if (!ask || !data->canNotify()) return false;
  casioLen = 0;
  data->registerForNotify(casioNotify);
  bleproto::CasioModel cm = bleproto::casioModel(model);
  bleproto::Moment m;
  uint8_t req[2];
  for (int i = 0; bleproto::casioStep(cm, i, req); i++) {
    casioLen = 0;
    if (!ask->writeValue(req, 2, false)) return false;
    // Wait for the register that has the two request bytes at its start.
    uint32_t t0 = millis();
    for (;;) {
      if (casioLen >= 2 && casioBuf[0] == req[0] && casioBuf[1] == req[1]) break;
      if (casioLen && casioBuf[0] == 0xFF) return false;
      if (casioLen) casioLen = 0; // a different notification: ignore it
      if (millis() - t0 > 2000 || !want || restart) return false;
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!momentNow(m)) return false;
    bleproto::casioAdjust(casioBuf, casioLen, m);
    if (!data->writeValue(casioBuf, (size_t)casioLen, true)) return false;
  }
  return true;
}

// Connects to one clock and writes the time in the format of its family.
// The connect timeout is 5000 ms.
// The function makes the bytes immediately before the write. Thus the connect time adds no delay.
// The transfer to the clock then takes one connection interval (some tens of milliseconds).
// Returns true if the write succeeded. Some families do not confirm the write.
bool setOne(BLEClient *client, Found &f) {
  if (!client->connect(f.dev.getAddress(), f.dev.getAddressType(), 5000)) return false;
  bool ok = false;
  bleproto::Target tg = bleproto::target(f.kind);
  BLERemoteService *svc = client->getService(BLEUUID(String(tg.service)));
  BLERemoteCharacteristic *ch = svc ? svc->getCharacteristic(BLEUUID(String(tg.characteristic))) : nullptr;
  // A Casio watch needs its settings session first. The name after "CASIO " is the model.
  if (ch && f.kind == bleproto::Kind::Casio && !casioPrepare(svc, ch, f.name + 6)) ch = nullptr;
  bleproto::Moment m;
  // Wait for the start of the next second, 1 s maximum. Most clocks accept only full seconds:
  // a write in the middle of a second sets the clock up to 1 s late.
  int64_t us = ch ? utcNowUs() : -1;
  if (us >= 0) vTaskDelay(pdMS_TO_TICKS((uint32_t)((1000000 - us % 1000000) / 1000) + 1));
  if (ch && momentNow(m)) {
    uint8_t bytes[bleproto::kMaxPayload];
    int len = bleproto::payload(f.kind, m, bytes);
    ok = ch->writeValue(bytes, (size_t)len, tg.withResponse);
    // Current Time Service: Local Time Information is optional. Write it only if the clock permits.
    if (ok && f.kind == bleproto::Kind::Cts) {
      BLERemoteCharacteristic *li = svc->getCharacteristic(BLEUUID(kLocalTimeInfo));
      uint8_t info[2];
      bleproto::localInfo(m, info);
      if (li && li->canWrite()) li->writeValue(info, sizeof(info), true);
    }
  }
  client->disconnect();
  return ok;
}

// Returns the family of a device from its advertising data.
bleproto::Kind kindOf(BLEAdvertisedDevice &d) {
  String name = d.haveName() ? d.getName() : String("");
  bleproto::Adv a = {name.c_str(), d.isAdvertisingService(BLEUUID(kService)), false};
  for (int i = 0; i < d.getServiceDataUUIDCount(); i++)
    if (d.getServiceDataUUID(i).equals(BLEUUID(kEnvSensing))) a.envData = true;
  return bleproto::recognize(a);
}

// Does one round of the clock setter: scans for clocks, sets each clock, saves the result.
void runRound(BLEClient *client) {
  // Scan for 6 s. Keep the devices of a known clock family, at most kMaxDevices.
  phase = Phase::Scanning;
  BLEScan *scan = BLEDevice::getScan();
  scan->setActiveScan(true); // an active scan also gets the device names
  scan->setInterval(100);
  scan->setWindow(80);
  BLEScanResults *res = scan->start(6, false);
  static Found list[kMaxDevices];
  int n = 0;
  for (int i = 0; res && i < res->getCount() && n < kMaxDevices; i++) {
    BLEAdvertisedDevice d = res->getDevice(i);
    bleproto::Kind k = kindOf(d);
    if (k == bleproto::Kind::None) continue;
    list[n].dev = d;
    list[n].kind = k;
    snprintf(list[n].name, sizeof(list[n].name), "%s", d.haveName() ? d.getName().c_str() : "");
    n++;
  }
  scan->clearResults();

  // Set each clock. Skip the clocks that remain if Bluetooth goes off or the settings change.
  Device out[kMaxDevices];
  int good = 0;
  phase = Phase::Setting;
  for (int i = 0; i < n; i++) {
    BLEAdvertisedDevice &d = list[i].dev;
    String name = d.haveName() && d.getName().length() ? d.getName() : d.getAddress().toString();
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
    timeChar = infoChar = stateChar = dstChar = nullptr;
    clients = 0;
    if (cfg.server) serverUp();
    BLEClient *client = cfg.setter ? BLEDevice::createClient() : nullptr;

    uint32_t nextRound = millis() + 15000; // the first round starts 15 s after the stack starts
    uint32_t lastNotify = 0, lastDst = millis();
    bool wasLocked = false;
    // Run each 250 ms until Bluetooth must go off or the settings change.
    while (want && !restart) {
      bool locked = discipline::state() == discipline::State::Locked;
      phase = locked ? Phase::Idle : Phase::NoTime;
      if (cfg.server) {
        if (advertise) { advertise = false; BLEDevice::startAdvertising(); }
        refreshServer();
        if (millis() - lastDst >= 60000) { lastDst = millis(); refreshDst(); }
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
    timeChar = infoChar = stateChar = dstChar = nullptr;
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
