// BoothCounter - booth traffic estimator for ESP32-C3
//
// Starts on power-up. Every minute it records how many unique Bluetooth (BLE)
// devices it heard, and appends one line to flash (LittleFS), so a power cut
// loses at most the minute in progress.
//
//  - "near"      signal stronger than a threshold (booth + aisle in front)
//  - "phones"    only devices that identify as phones / watches
//  - "stops"     near for 30+ seconds (adjustable): someone who stopped at the booth
//  - "unique"    different devices that came near during the whole show. The
//                total carries on after a power cut (see "the show" below)
//  - stationary  devices nearby for 20+ minutes (your card reader, a
//                neighbour's speaker) are excluded from every count
//
// View it on a phone: join Wi-Fi "BoothCounter"; the page should open by
// itself (otherwise go to http://192.168.4.1). Opening the page also gives the
// counter the real time (it has no clock), and lets you name the show.
//
// USB serial commands (115200): s=status  d=dump log  a=time anchors
//                               n=devices this minute  X=erase all data
//                               P=back to the starting Wi-Fi password
//
// NOTE: this counts devices, not people. Treat the numbers as a traffic index
// and calibrate them against a few hand counts.

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <map>
#include <vector>

// ---------------- settings ----------------
static const char *AP_SSID = "BoothCounter";
static const char *AP_PASS = "craftshow"; // starting password; change it on the page
static const int DEFAULT_NEAR_RSSI = -70; // dBm. Higher (e.g. -60) = closer only.
static const uint32_t SCAN_SECONDS = 5; // each device is reported once per scan
static const int MAX_PER_MIN = 400;       // unique devices tracked per minute
static const int MAX_TRACKED = 512;       // devices remembered across minutes
static const uint32_t STATIONARY_MIN = 20;  // nearby this long = part of the furniture
static const int DEFAULT_STOP_SEC = 30;     // near this long = a stop (also settable from the page)
static const uint32_t STOP_GAP_SEC = 20;    // unheard for up to this long still counts as staying
static const uint32_t SLOT_SEC = 5;         // nearness is timed in steps of this many seconds
static const uint32_t VISIT_GAP_MIN = 3;    // gone longer than this = a new visit
static const uint32_t FORGET_MIN = 30;      // not heard this long = forget it
static const int UNIQUE_SLOTS = 8192;       // memory for the whole-show unique count (4 bytes each)
static const int UNIQUE_MAX = 7000;         // most unique devices counted per show
static const int32_t RESUME_MAX_SEC = 4 * 3600; // off for less than this = still the same show

// Status LED. ESP32-C3 SuperMini: blue LED on GPIO 8, lit when LOW.
// ESP32-C3-DevKitM-1: RGB LED on GPIO 8 -> set LED_IS_RGB to true.
// No LED / don't want it: set LED_PIN to -1.
static const int LED_PIN = 8;
static const bool LED_ACTIVE_LOW = true;
static const bool LED_IS_RGB = false;
static const uint32_t HEARTBEAT_MS = 5000;

static const char *LOG_FILE = "/log.csv";
static const char *ANCHOR_FILE = "/anchors.csv";
static const char *NAMES_FILE = "/names.csv";
static const char *LINKS_FILE = "/links.csv"; // power-up, first power-up of the same show
static const char *INFO_FILE = "/info.csv";   // sales, booth fee and note per show
static const char *SEEN_FILE = "/seen.bin";   // scrambled IDs of devices already counted this show

// ---------------- state ----------------
Preferences prefs;
WebServer server(80);
DNSServer dns;
BLEScan *scan = nullptr;

uint32_t bootNo = 0;
volatile int nearRssi = DEFAULT_NEAR_RSSI;
int stopSec = DEFAULT_STOP_SEC;
bool phonesMode = true; // headline numbers count phones/watches only
bool fsOk = false;
String showName;
String apPass;
uint32_t apRestartAt = 0; // when to restart the Wi-Fi with a new password (0 = not needed)

// devices heard in the current minute (filled from the BLE task)
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
uint64_t seenAddr[MAX_PER_MIN];
int8_t seenRssi[MAX_PER_MIN];
bool seenPhone[MAX_PER_MIN];
uint16_t seenNearSlots[MAX_PER_MIN]; // bit n = near during the minute's n-th 5-second slot
volatile uint32_t minuteStartMs = 0;
volatile int seenCount = 0;
volatile uint32_t overflowCount = 0;
volatile bool scanning = false;
uint32_t scanRetryAt = 0;

// devices remembered across minutes
struct Track {
  uint64_t key;
  uint32_t visitStart;  // first minute of the current visit
  uint32_t lastSeen;    // last minute heard (0 = empty slot)
  uint32_t stayStart;   // 5-second slot when the current stay near the booth began
  uint32_t stayLast;    // latest slot heard as "near" (0 = never)
  bool stopCounted;
  bool stationary;
  bool phone;
};
Track tracks[MAX_TRACKED];

uint32_t minuteIdx = 0; // completed minutes since boot
uint32_t nextMinuteMs = 60000;
bool timeKnown = false;

struct Minute {
  uint16_t all = 0, near = 0, phones = 0, stopsAll = 0, stopsPhones = 0, stationary = 0;
  uint16_t newNear = 0, newPhones = 0; // near for the first time this show
};
Minute ring[60];
Minute last;
// totals for the whole show, including earlier power-ups of the same show
uint32_t sessMinutes = 0;
uint32_t sessNewNear = 0, sessNewPhones = 0;
uint32_t sessSumNear = 0, sessSumPhones = 0, sessStopsAll = 0, sessStopsPhones = 0;
uint16_t sessPeakNear = 0, sessPeakPhones = 0;

uint32_t showRoot = 0;   // first power-up of the current show
bool resumed = false;    // this power-up continues an earlier one
bool havePrev = false;   // there is an earlier power-up that might be the same show
uint32_t prevBoot = 0, prevMinute = 0;

// ---------------- LED ----------------
int ledBlinksLeft = 0;
bool ledLit = false;
uint32_t ledToggleAt = 0, ledNextBeat = 0;

void ledSet(bool on) {
  if (LED_PIN < 0) return;
  if (LED_IS_RGB) neopixelWrite(LED_PIN, 0, on ? 24 : 0, on ? 8 : 0);
  else digitalWrite(LED_PIN, (on != LED_ACTIVE_LOW) ? HIGH : LOW);
}

void ledBlink(int n) {
  if (ledBlinksLeft < n) ledBlinksLeft = n;
}

// 1 short blip every 5 s = running. 2 blips = a minute was saved.
// Fast blipping = storage problem.
void ledTick() {
  uint32_t now = millis();
  if ((int32_t)(now - ledNextBeat) >= 0) {
    ledNextBeat = now + (fsOk ? HEARTBEAT_MS : 500);
    ledBlink(1);
  }
  if (ledBlinksLeft > 0 && (int32_t)(now - ledToggleAt) >= 0) {
    if (!ledLit) {
      ledSet(true);
      ledLit = true;
      ledToggleAt = now + 40;
    } else {
      ledSet(false);
      ledLit = false;
      ledBlinksLeft--;
      ledToggleAt = now + 200;
    }
  }
}

// ---------------- BLE ----------------
// Does this advertisement look like a phone or watch someone is carrying?
bool looksPersonal(BLEAdvertisedDevice &d) {
  if (d.haveAppearance()) {
    uint16_t cat = d.getAppearance() >> 6; // 1 = phone, 3 = watch
    if (cat == 1 || cat == 3) return true;
  }
  if (d.haveManufacturerData()) {
    std::string m = d.getManufacturerData();
    if (m.size() >= 2) {
      uint16_t company = (uint8_t)m[0] | ((uint8_t)m[1] << 8);
      if (company == 0x004C) { // Apple: look through the message types
        size_t i = 2;
        while (i + 1 < m.size()) {
          uint8_t type = m[i], len = m[i + 1];
          if (type == 0x10) return true;  // "Nearby Info": iPhone, Apple Watch, iPad
          if (type == 0x02) return false; // iBeacon
          i += 2 + len;
        }
        return false; // AirPods, AirTags / Find My, Macs, Apple TV ...
      }
      if (company == 0x0075) return true; // Samsung Galaxy phones / watches
      if (company == 0x0087) return true; // Garmin watches
    }
  }
  if (d.haveServiceUUID()) {
    static const BLEUUID googleNearby((uint16_t)0xFEF3);
    for (int i = 0; i < d.getServiceUUIDCount(); i++)
      if (d.getServiceUUID(i).equals(googleNearby)) return true;
  }
  return false;
}

class ScanCB : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice d) override {
    BLEAddress a = d.getAddress();
    esp_bd_addr_t *na = a.getNative();
    uint64_t k = 0;
    for (int i = 0; i < 6; i++) k = (k << 8) | (*na)[i];
    int r = d.getRSSI();
    if (r < -127) r = -127;
    if (r > 0) r = 0;
    bool phone = looksPersonal(d);
    bool near = r >= nearRssi;
    portENTER_CRITICAL(&mux);
    uint32_t slot = (millis() - minuteStartMs) / 1000 / SLOT_SEC;
    uint16_t nearBit = near ? 1 << min(slot, 60 / SLOT_SEC - 1) : 0;
    int n = seenCount;
    bool found = false;
    for (int i = 0; i < n; i++) {
      if (seenAddr[i] == k) {
        if (r > seenRssi[i]) seenRssi[i] = r;
        seenPhone[i] = seenPhone[i] || phone;
        seenNearSlots[i] |= nearBit;
        found = true;
        break;
      }
    }
    if (!found) {
      if (n < MAX_PER_MIN) {
        seenAddr[n] = k;
        seenRssi[n] = r;
        seenPhone[n] = phone;
        seenNearSlots[n] = nearBit;
        seenCount = n + 1;
      } else {
        overflowCount++;
      }
    }
    portEXIT_CRITICAL(&mux);
  }
};

void onScanDone(BLEScanResults) { scanning = false; }

void startScan() {
  scan->clearResults();
  scanning = scan->start(SCAN_SECONDS, onScanDone, false);
  if (!scanning) scanRetryAt = millis() + 1000;
}

// ---------------- storage ----------------
// fileExists() logs an error for missing files; stat() is quiet
bool fileExists(const char *path) {
  struct stat st;
  return stat((String("/littlefs") + path).c_str(), &st) == 0;
}

void appendLine(const char *path, const char *header, const String &line) {
  File f = LittleFS.open(path, FILE_APPEND, true);
  if (!f) {
    Serial.printf("! could not open %s\n", path);
    return;
  }
  if (f.size() == 0) f.print(header);
  f.print(line);
  f.close(); // close every time so the data is committed to flash
}

struct Anchor {
  uint32_t upSec;
  int64_t epoch;
  int tzMin; // JS getTimezoneOffset(): minutes behind UTC
};

std::map<uint32_t, Anchor> loadAnchors() {
  std::map<uint32_t, Anchor> m;
  if (!fileExists(ANCHOR_FILE)) return m;
  File f = LittleFS.open(ANCHOR_FILE, FILE_READ);
  while (f && f.available()) {
    String l = f.readStringUntil('\n');
    unsigned long b, up;
    long long ep;
    int tz;
    if (sscanf(l.c_str(), "%lu,%lu,%lld,%d", &b, &up, &ep, &tz) == 4) m[b] = {(uint32_t)up, (int64_t)ep, tz};
  }
  if (f) f.close();
  return m;
}

std::map<uint32_t, String> loadNames() {
  std::map<uint32_t, String> m;
  if (!fileExists(NAMES_FILE)) return m;
  File f = LittleFS.open(NAMES_FILE, FILE_READ);
  while (f && f.available()) {
    String l = f.readStringUntil('\n');
    int c = l.indexOf(',');
    if (c > 0) m[(uint32_t)l.substring(0, c).toInt()] = l.substring(c + 1); // last one wins
  }
  if (f) f.close();
  return m;
}

// keep names and notes safe for CSV, JSON and HTML
String cleanText(const String &in, size_t maxLen, const char *symbols) {
  String out;
  for (size_t i = 0; i < in.length() && out.length() < maxLen; i++) {
    char c = in[i];
    if (c == '\n') c = ' ';
    if (isalnum((unsigned char)c) || strchr(symbols, c)) out += c;
  }
  out.trim();
  return out;
}

String cleanName(const String &in) { return cleanText(in, 40, " -_.'&#/()!"); }
String cleanNote(const String &in) { return cleanText(in, 160, " -_.'&#/()!,:;?%+$"); }

// what you typed in about a show. Money is in cents, -1 = not entered.
struct Info {
  long sales = -1, fee = -1;
  String note;
};

std::map<uint32_t, Info> loadInfo() { // by the show's first power-up
  std::map<uint32_t, Info> m;
  if (!fileExists(INFO_FILE)) return m;
  File f = LittleFS.open(INFO_FILE, FILE_READ);
  while (f && f.available()) {
    String l = f.readStringUntil('\n');
    unsigned long b;
    Info in;
    int at = 0;
    if (sscanf(l.c_str(), "%lu,%ld,%ld,%n", &b, &in.sales, &in.fee, &at) != 3 || !at) continue;
    in.note = l.substring(at);
    m[b] = in; // last one wins
  }
  if (f) f.close();
  return m;
}

String localTime(const Anchor &a, uint32_t minute) {
  time_t t = (time_t)(a.epoch - (int64_t)a.upSec + (int64_t)minute * 60 - (int64_t)a.tzMin * 60);
  struct tm tmv;
  gmtime_r(&t, &tmv);
  char buf[24];
  strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tmv);
  return String(buf);
}

struct Row {
  unsigned long boot = 0, minute = 0;
  int all = 0, near = 0, phones = 0, stopsAll = 0, stopsPhones = 0, stationary = 0;
  int newNear = -1, newPhones = -1; // -1 = logged by firmware without the unique count
};

// accepts the current 10-column rows and the older 8- and 4-column rows
bool parseRow(const String &l, Row &r) {
  int n = sscanf(l.c_str(), "%lu,%lu,%d,%d,%d,%d,%d,%d,%d,%d", &r.boot, &r.minute, &r.all, &r.near,
                 &r.phones, &r.stopsAll, &r.stopsPhones, &r.stationary, &r.newNear, &r.newPhones);
  return n >= 4;
}

void resetSession() {
  sessMinutes = sessSumNear = sessSumPhones = sessStopsAll = sessStopsPhones = 0;
  sessNewNear = sessNewPhones = 0;
  sessPeakNear = sessPeakPhones = 0;
}

// ---------------- unique devices this show ----------------
// A hash table in RAM, copied to flash every minute so a power cut doesn't make
// the same devices count twice. Only a scrambled 29-bit ID is kept, not the
// Bluetooth address. Each entry: ID in bits 3-31, flags in bits 0-2.
static const uint32_t UQ_NEAR = 1;  // counted as a device
static const uint32_t UQ_PHONE = 2; // counted as a phone / watch
static const uint32_t UQ_NOW = 4;   // heard during this power-up
uint32_t uniq[UNIQUE_SLOTS];        // 0 = empty
int uniqCount = 0;

// slot holding this ID, or the empty slot where it belongs
uint32_t &uniqSlot(uint32_t id) {
  uint32_t i = (id >> 3) % UNIQUE_SLOTS;
  while (uniq[i] && (uniq[i] & ~7u) != id) i = (i + 1) % UNIQUE_SLOTS; // never full: UNIQUE_MAX < UNIQUE_SLOTS
  return uniq[i];
}

// Adds flags to an entry. Returns the flags that were not set before.
uint32_t uniqAdd(uint32_t id, uint32_t flags) {
  uint32_t &e = uniqSlot(id);
  if (!e) {
    if (uniqCount >= UNIQUE_MAX) return 0;
    uniqCount++;
    e = id;
  }
  uint32_t added = flags & ~e;
  e |= flags;
  return added;
}

uint32_t uniqId(uint64_t addr) {
  addr ^= addr >> 33; // 64-bit mix (MurmurHash3 finalizer)
  addr *= 0xff51afd7ed558ccdULL;
  addr ^= addr >> 33;
  addr *= 0xc4ceb9fe1a85ec53ULL;
  addr ^= addr >> 33;
  uint32_t id = (uint32_t)addr & ~7u;
  return id ? id : 8;
}

void uniqClear() {
  memset(uniq, 0, sizeof uniq);
  uniqCount = 0;
}

void uniqLoad(uint32_t extraFlags) {
  if (!fileExists(SEEN_FILE)) return;
  File f = LittleFS.open(SEEN_FILE, FILE_READ);
  uint32_t e;
  while (f && f.read((uint8_t *)&e, sizeof e) == sizeof e)
    if (e & ~7u) uniqAdd(e & ~7u, (e & (UQ_NEAR | UQ_PHONE)) | extraFlags);
  if (f) f.close();
}

// forget devices that were only heard before this power-up
void uniqDropEarlier() {
  File f = LittleFS.open(SEEN_FILE, FILE_WRITE, true);
  if (!f) {
    Serial.printf("! could not open %s\n", SEEN_FILE);
    return;
  }
  for (uint32_t e : uniq)
    if (e & UQ_NOW) f.write((uint8_t *)&e, sizeof e);
  f.close();
  uniqClear();
  uniqLoad(UQ_NOW);
}

// ---------------- the show ----------------
// A show can span several power-ups. Without a clock the counter can't tell a
// power cut from a new show, so it decides when a phone first sends the time:
// off for under RESUME_MAX_SEC = same show, totals and name carry on.
std::map<uint32_t, uint32_t> loadLinks() {
  std::map<uint32_t, uint32_t> m;
  if (!fileExists(LINKS_FILE)) return m;
  File f = LittleFS.open(LINKS_FILE, FILE_READ);
  while (f && f.available()) {
    String l = f.readStringUntil('\n');
    unsigned long b, root;
    if (sscanf(l.c_str(), "%lu,%lu", &b, &root) == 2) m[b] = root; // last one wins
  }
  if (f) f.close();
  return m;
}

uint32_t rootOf(const std::map<uint32_t, uint32_t> &links, uint32_t boot) {
  auto it = links.find(boot);
  return it == links.end() ? boot : it->second;
}

bool lastLogRow(Row &out) {
  if (!fileExists(LOG_FILE)) return false;
  File f = LittleFS.open(LOG_FILE, FILE_READ);
  if (!f) return false;
  if (f.size() > 200) {
    f.seek(f.size() - 200);
    f.readStringUntil('\n'); // skip the partial line
  }
  bool ok = false;
  while (f.available()) {
    Row r;
    if (parseRow(f.readStringUntil('\n'), r)) {
      out = r;
      ok = true;
    }
  }
  f.close();
  return ok;
}

// rebuild the show totals from the log
void loadShowTotals() {
  resetSession();
  auto links = loadLinks();
  File f = fileExists(LOG_FILE) ? LittleFS.open(LOG_FILE, FILE_READ) : File();
  if (!f) return;
  while (f.available()) {
    Row r;
    if (!parseRow(f.readStringUntil('\n'), r) || rootOf(links, r.boot) != showRoot) continue;
    sessMinutes++;
    sessSumNear += r.near;
    sessSumPhones += r.phones;
    sessStopsAll += r.stopsAll;
    sessStopsPhones += r.stopsPhones;
    sessNewNear += max(r.newNear, 0);
    sessNewPhones += max(r.newPhones, 0);
    if (r.near > sessPeakNear) sessPeakNear = r.near;
    if (r.phones > sessPeakPhones) sessPeakPhones = r.phones;
  }
  f.close();
}

// called once at power-up
void findPreviousShow() {
  showRoot = bootNo;
  Row r;
  if (lastLogRow(r) && r.boot < bootNo && loadAnchors().count(r.boot)) {
    havePrev = true;
    prevBoot = r.boot;
    prevMinute = r.minute;
    uniqLoad(0);
  } else {
    LittleFS.remove(SEEN_FILE); // can't be continued, so start the unique count over
  }
}

// called when the time becomes known
void continueOrStartShow(long long epoch) {
  if (!havePrev) return;
  havePrev = false;
  Anchor a = loadAnchors()[prevBoot];
  long long prevEnd = a.epoch - a.upSec + (long long)prevMinute * 60;
  long long off = epoch - millis() / 1000 - prevEnd;
  if (off < -120 || off > RESUME_MAX_SEC) {
    uniqDropEarlier();
    return;
  }
  showRoot = rootOf(loadLinks(), prevBoot);
  resumed = true;
  appendLine(LINKS_FILE, "", String(bootNo) + "," + String(showRoot) + "\n");
  if (!showName.length()) {
    auto names = loadNames();
    auto nm = names.find(prevBoot);
    if (nm != names.end() && nm->second.length()) {
      showName = nm->second;
      appendLine(NAMES_FILE, "", String(bootNo) + "," + showName + "\n");
    }
  }
  loadShowTotals();
  Serial.printf("Continuing the show from power-up %lu\n", (unsigned long)showRoot);
}

// "this is a different show": split this power-up off from the earlier ones
void splitShow() {
  if (!resumed) return;
  resumed = false;
  showRoot = bootNo;
  showName = "";
  appendLine(LINKS_FILE, "", String(bootNo) + "," + String(bootNo) + "\n");
  appendLine(NAMES_FILE, "", String(bootNo) + ",\n");
  uniqDropEarlier();
  loadShowTotals();
}

void eraseAll() {
  LittleFS.remove(LOG_FILE);
  LittleFS.remove(ANCHOR_FILE);
  LittleFS.remove(NAMES_FILE);
  LittleFS.remove(LINKS_FILE);
  LittleFS.remove(INFO_FILE);
  LittleFS.remove(SEEN_FILE);
  uniqClear();
  havePrev = resumed = false;
  showRoot = bootNo;
  resetSession();
  for (auto &m : ring) m = Minute();
  // keep this power-up's time and name so new rows still get them
  if (timeKnown) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    appendLine(ANCHOR_FILE, "", String(bootNo) + "," + String(millis() / 1000) + "," +
                                    String((long long)tv.tv_sec) + "," + String(prefs.getInt("tz", 0)) + "\n");
  }
  if (showName.length()) appendLine(NAMES_FILE, "", String(bootNo) + "," + showName + "\n");
  Serial.println("All data erased.");
}

// ---------------- minute bookkeeping ----------------
Track *findTrack(uint64_t key) {
  Track *empty = nullptr, *oldest = nullptr;
  for (int i = 0; i < MAX_TRACKED; i++) {
    Track &t = tracks[i];
    if (t.lastSeen && minuteIdx - t.lastSeen > FORGET_MIN) t.lastSeen = 0; // forget
    if (t.lastSeen && t.key == key) return &t;
    if (!t.lastSeen && !empty) empty = &t;
    if (t.lastSeen && (!oldest || t.lastSeen < oldest->lastSeen)) oldest = &t;
  }
  Track *t = empty ? empty : oldest;
  *t = Track();
  t->key = key;
  t->visitStart = minuteIdx;
  return t;
}

// Follows how long a device stays near, slot by slot. True if this minute
// brought an unbroken stay of stopSec or longer.
bool updateStay(Track &t, uint16_t nearSlots) {
  bool stopped = false;
  for (uint32_t i = 0; i < 60 / SLOT_SEC; i++) {
    if (!(nearSlots & (1 << i))) continue;
    uint32_t slot = minuteIdx * (60 / SLOT_SEC) + i;
    if (!t.stayLast || (slot - t.stayLast) * SLOT_SEC > STOP_GAP_SEC) t.stayStart = slot;
    t.stayLast = slot;
    if ((slot - t.stayStart) * SLOT_SEC >= (uint32_t)stopSec) stopped = true;
  }
  return stopped;
}

void closeMinute() {
  static uint64_t addr[MAX_PER_MIN];
  static bool phone[MAX_PER_MIN];
  static uint16_t nearSlots[MAX_PER_MIN];
  portENTER_CRITICAL(&mux);
  int n = seenCount;
  memcpy(addr, seenAddr, n * sizeof(uint64_t));
  memcpy(phone, seenPhone, n * sizeof(bool));
  memcpy(nearSlots, seenNearSlots, n * sizeof(uint16_t));
  seenCount = 0;
  minuteStartMs = millis();
  portEXIT_CRITICAL(&mux);

  // restart the scan so devices still in range get reported again next minute
  scan->stop();
  scanning = false;

  minuteIdx++;
  Minute m;
  static uint32_t fresh[MAX_PER_MIN]; // unique-count entries to save to flash
  int freshCount = 0;
  for (int i = 0; i < n; i++) {
    Track *t = findTrack(addr[i]);
    bool isNew = t->lastSeen == 0;
    if (!isNew && minuteIdx - t->lastSeen > VISIT_GAP_MIN) { // came back: new visit
      t->visitStart = minuteIdx;
      t->stopCounted = false;
    }
    t->lastSeen = minuteIdx;
    t->phone = t->phone || phone[i];
    if (minuteIdx - t->visitStart + 1 >= STATIONARY_MIN) t->stationary = true;

    bool near = nearSlots[i] != 0;
    bool stopped = updateStay(*t, nearSlots[i]);

    if (t->stationary) {
      m.stationary++;
      continue;
    }
    m.all++;
    if (near) {
      m.near++;
      if (t->phone) m.phones++;
      uint32_t id = uniqId(addr[i]);
      uint32_t added = uniqAdd(id, UQ_NOW | UQ_NEAR | (t->phone ? UQ_PHONE : 0)) & (UQ_NEAR | UQ_PHONE);
      if (added & UQ_NEAR) m.newNear++;
      if (added & UQ_PHONE) m.newPhones++;
      if (added) fresh[freshCount++] = id | added;
    }
    if (stopped && !t->stopCounted) {
      t->stopCounted = true;
      m.stopsAll++;
      if (t->phone) m.stopsPhones++;
    }
  }

  last = m;
  ring[minuteIdx % 60] = m;
  sessMinutes++;
  sessSumNear += m.near;
  sessSumPhones += m.phones;
  sessStopsAll += m.stopsAll;
  sessStopsPhones += m.stopsPhones;
  sessNewNear += m.newNear;
  sessNewPhones += m.newPhones;
  if (m.near > sessPeakNear) sessPeakNear = m.near;
  if (m.phones > sessPeakPhones) sessPeakPhones = m.phones;

  appendLine(LOG_FILE, "boot,minute,devices_all,devices_near,phones_near,stops_all,stops_phones,stationary,new_near,new_phones\n",
             String(bootNo) + "," + String(minuteIdx) + "," + String(m.all) + "," + String(m.near) + "," +
                 String(m.phones) + "," + String(m.stopsAll) + "," + String(m.stopsPhones) + "," +
                 String(m.stationary) + "," + String(m.newNear) + "," + String(m.newPhones) + "\n");
  if (freshCount) {
    File f = LittleFS.open(SEEN_FILE, FILE_APPEND, true);
    if (f) {
      f.write((uint8_t *)fresh, freshCount * sizeof(uint32_t));
      f.close();
    } else {
      Serial.printf("! could not open %s\n", SEEN_FILE);
    }
  }
  ledBlink(2);
  Serial.printf("boot %lu min %lu | all %u near %u phones %u | stops %u (phones %u) | stationary %u | show unique %lu (phones %lu)\n",
                (unsigned long)bootNo, (unsigned long)minuteIdx, m.all, m.near, m.phones, m.stopsAll,
                m.stopsPhones, m.stationary, (unsigned long)sessNewNear, (unsigned long)sessNewPhones);
}

// ---------------- web ----------------
static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Booth Counter</title>
<style>
:root{--bg:#f6f5f2;--fg:#1d1d1b;--mut:#6b6a66;--card:#fff;--bar:#3b6fd8;--line:#e3e1dc;--warn:#b3261e}
@media (prefers-color-scheme:dark){:root{--bg:#161615;--fg:#eceae4;--mut:#9a988f;--card:#222120;--bar:#7aa2ff;--line:#33322f;--warn:#ff8a80}}
body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.4 system-ui,sans-serif}
main{max-width:520px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:4px 0 12px}.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:14px;margin-bottom:12px}
.big{font-size:56px;font-weight:700;line-height:1}.mut{color:var(--mut);font-size:14px}
.row{display:flex;gap:12px}.row>div{flex:1}.num{font-size:24px;font-weight:600}
#bars{display:flex;align-items:flex-end;gap:2px;height:80px;margin-top:8px}#bars div{flex:1;background:var(--bar);border-radius:2px 2px 0 0;min-height:1px}
button,input,select{font:inherit;padding:8px 12px;border-radius:8px;border:1px solid var(--line);background:var(--card);color:var(--fg)}
a.btn{display:inline-block;padding:8px 12px;border-radius:8px;background:var(--bar);color:#fff;text-decoration:none}
.show{border-top:1px solid var(--line);margin-top:12px;padding-top:12px}.show .row{margin:6px 0}.show .num{font-size:20px}
summary{cursor:pointer;color:var(--bar);padding:6px 0}label{display:block;margin:6px 0}label input{display:block;width:100%;box-sizing:border-box;margin-top:2px}
.warn{color:var(--warn)}.flex{display:flex;gap:8px}.flex input{flex:1;min-width:0}
</style></head><body><main>
<h1 id="title">Booth Counter</h1>
<div class="card"><div class="mut">Show name</div><div class="flex" style="margin-top:6px">
<input id="name" maxlength="40" placeholder="e.g. Holiday Fair 2026"><button onclick="saveName()">Save</button></div></div>
<div class="card" id="cont" hidden><div class="mut">Carrying on the totals from before the counter was switched off.</div>
<button style="margin-top:8px" onclick="newShow()">This is a different show</button></div>
<div class="card"><div class="mut" id="uniqLbl">Unique devices, this show</div><div class="big" id="uniq">–</div></div>
<div class="card"><div class="mut" id="headLbl">Nearby, last minute</div><div class="big" id="near">–</div>
<div class="mut"><span id="all">–</span> devices heard · <span id="stat">–</span> stationary ignored · this minute so far: <span id="cur">–</span></div></div>
<div class="card row"><div><div class="mut">Stopped at booth</div><div class="num" id="stops">–</div></div>
<div><div class="mut">Avg nearby / min</div><div class="num" id="avg">–</div></div>
<div><div class="mut">Peak</div><div class="num" id="peak">–</div></div></div>
<div class="card"><div class="mut">Nearby, last 60 minutes</div><div id="bars"></div><div class="mut" id="mins" style="margin-top:4px"></div></div>
<div class="card"><div class="mut">Compare your shows, best first by</div>
<select id="sort" style="margin-top:6px" onchange="draw()"><option value="stops">Stops per hour</option><option value="dev">Devices per hour</option><option value="net">Left after booth fee</option><option value="sps">Sales per stop</option><option value="new">Newest first</option></select>
<div id="sess" class="mut">Loading…</div>
<div style="margin-top:12px"><a class="btn" href="/shows.csv">Download show table</a></div></div>
<div class="card"><div class="mut" style="margin-bottom:6px">Count</div>
<select id="mode" onchange="saveMode()"><option value="1">Phones &amp; watches only</option><option value="0">All Bluetooth devices</option></select>
<div class="mut" style="margin:12px 0 6px">"Nearby" means signal stronger than</div>
<input id="thr" type="number" min="-100" max="-30" style="width:90px"> dBm <button onclick="saveThr()">Save</button>
<div class="mut" style="margin-top:6px">-60 ≈ right at the table · -70 ≈ booth + aisle in front · -80 ≈ much of the room</div>
<div class="mut" style="margin:12px 0 6px">"Stopped" means staying nearby for at least</div>
<input id="stop" type="number" min="10" max="600" step="5" style="width:90px"> seconds <button onclick="saveStop()">Save</button></div>
<div class="card"><div class="mut">Wi-Fi password</div><div class="flex" style="margin-top:6px">
<input id="pass" maxlength="63" placeholder="New password" autocomplete="off" autocapitalize="none" spellcheck="false"><button onclick="savePass()">Change</button></div>
<div class="mut" id="passMsg" style="margin-top:6px">8 to 63 characters. Every phone has to join again with the new one.</div></div>
<div class="card"><a class="btn" href="/log.csv">Download CSV</a> <button onclick="wipe()" class="warn">Erase all data</button>
<div class="mut" id="fs" style="margin-top:8px"></div></div>
</main><script>
const $=id=>document.getElementById(id);let mode=1,passOk='';
fetch('/api/time?e='+Math.floor(Date.now()/1000)+'&tz='+new Date().getTimezoneOffset());
async function tick(){try{const s=await (await fetch('/api/status')).json();mode=s.mode;const p=mode==1;
$('headLbl').textContent=(p?'Phones & watches':'Devices')+' nearby, last minute';
$('uniqLbl').textContent='Unique '+(p?'phones & watches':'devices')+' nearby, this show';
$('uniq').textContent=(p?s.uniquePhones:s.uniqueNear)+(s.uniqueFull?'+':'');$('cont').hidden=!s.resumed;
$('near').textContent=p?s.lastPhones:s.lastNear;$('all').textContent=s.lastAll;$('stat').textContent=s.lastStationary;$('cur').textContent=s.cur;
$('stops').textContent=p?s.stopsPhones:s.stopsAll;$('avg').textContent=p?s.avgPhones:s.avgNear;$('peak').textContent=p?s.peakPhones:s.peakNear;
$('mins').textContent=s.minutes+' minutes logged this show';
if(document.activeElement!==$('thr'))$('thr').value=s.thr;if(document.activeElement!==$('stop'))$('stop').value=s.stopSec;if(document.activeElement!==$('mode'))$('mode').value=s.mode;
if(document.activeElement!==$('name'))$('name').value=s.name;$('title').textContent=s.name||'Booth Counter';
const r=p?s.ringPhones:s.ringNear;const mx=Math.max(1,...r);$('bars').innerHTML=r.map(v=>'<div style="height:'+(v/mx*100)+'%" title="'+v+'"></div>').join('');
$('fs').textContent='Storage used: '+Math.round(s.fsUsed/1024)+' KB of '+Math.round(s.fsTotal/1024)+' KB'+(s.overflow?' · overflow '+s.overflow:'');}catch(e){}}
let shows=[];
async function sess(){if(document.querySelector('#sess details[open]'))return; // don't wipe what is being typed
try{shows=await (await fetch('/api/sessions')).json();draw()}catch(e){}}
const usd=c=>(c<0?'-':'')+'$'+(Math.abs(c)/100).toLocaleString('en-US',{minimumFractionDigits:c%100?2:0,maximumFractionDigits:2});
const hr=h=>h<0?'–':(h%12||12)+(h<12?' AM':' PM');
const txt=s=>s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/"/g,'&quot;');
const cell=(l,v)=>'<div><div class="mut">'+l+'</div><div class="num">'+v+'</div></div>';
const amt=c=>c<0?'':(c/100).toFixed(c%100?2:0);
function draw(){if(!shows.length){$('sess').textContent='No data yet.';return}
const p=mode==1,by=$('sort').value;
const a=shows.map(x=>{const h=x.minutes/60,u=p?x.uniquePhones:x.uniqueNear,st=p?x.stopsPhones:x.stopsAll;
const o={x,h,u,st,stops:st/h,dev:u<0?null:u/h,net:x.sales<0?null:x.sales-Math.max(x.fee,0),sps:x.sales<0||!st?null:x.sales/st,new:x.boot};
o.ranked=by!='new'&&x.minutes>=30&&o[by]!==null;return o});
a.sort((m,n)=>by=='new'?n.new-m.new:(n.ranked-m.ranked)||(m.ranked?n[by]-m[by]:n.new-m.new));
$('sess').innerHTML=a.map((o,i)=>{const x=o.x;return '<div class="show"><b style="color:var(--fg)">'+(o.ranked?(i+1)+'. ':'')+(txt(x.name)||'Unnamed show')+'</b><div>'+(x.start||'time not set')+' · '+(x.minutes<60?x.minutes+' min':o.h.toFixed(1)+' hours')+(x.minutes<30&&by!='new'?' · too short to rank':'')+'</div>'+
'<div class="row">'+cell('Stops / hour',o.stops.toFixed(1))+cell('Devices / hour',o.dev===null?'–':o.dev.toFixed(0))+cell('Busiest hour',hr(p?x.busyPhones:x.busyAll))+'</div>'+
(o.net===null?'':'<div class="row">'+cell('Sales',usd(x.sales))+cell('After fee',x.fee<0?'–':usd(o.net))+cell('Sales / stop',o.sps===null?'–':usd(Math.round(o.sps)))+'</div>')+
'<div>'+o.st+' stops'+(o.u<0?'':' · '+o.u+' devices')+' · average '+(p?x.avgPhones:x.avgNear)+' nearby, peak '+(p?x.peakPhones:x.peakNear)+'</div>'+
(x.note?'<div style="color:var(--fg);margin-top:4px">'+txt(x.note)+'</div>':'')+
'<details id="d'+x.boot+'"><summary>Sales, fee and note</summary><label>Total sales ($)<input inputmode="decimal" value="'+amt(x.sales)+'"></label><label>Booth fee ($)<input inputmode="decimal" value="'+amt(x.fee)+'"></label><label>Note<input maxlength="160" placeholder="Weather, booth spot, nearby event" value="'+txt(x.note)+'"></label><button onclick="saveInfo('+x.boot+')">Save</button> <span class="warn"></span></details></div>'}).join('')}
async function saveInfo(b){const d=$('d'+b),[s,f,n]=[...d.querySelectorAll('input')].map(i=>i.value);
const c=v=>{v=v.replace(/[$,\s]/g,'');if(!v)return '';return /^\d{1,6}(\.\d{0,2})?$/.test(v)?String(Math.round(v*100)):null};
const m=d.querySelector('.warn');if(c(s)===null||c(f)===null){m.textContent='Enter amounts like 425 or 425.50';return}
try{const r=await fetch('/api/info',{method:'POST',body:new URLSearchParams({b,s:c(s),f:c(f),n})});if(!r.ok)throw 0;d.open=false;await sess()}catch(e){m.textContent='Not saved. Check the Wi-Fi and try again.'}}
async function saveThr(){await fetch('/api/threshold?v='+$('thr').value);tick()}
async function saveStop(){await fetch('/api/stop?v='+$('stop').value);$('stop').blur();tick()}
async function saveMode(){await fetch('/api/mode?v='+$('mode').value);await tick();sess()}
async function saveName(){await fetch('/api/name?n='+encodeURIComponent($('name').value));$('name').blur();await tick();sess()}
async function savePass(){const p=$('pass').value;if(!/^[!-~]([ -~]{6,61}[!-~])$/.test(p)){$('passMsg').textContent='Use 8 to 63 plain letters, numbers or symbols, with no space at the start or end.';return}
if(p!==passOk){passOk=p;$('passMsg').textContent='New password: '+p+' - write it down, then tap Change again.';return} // no pop-up: join-Wi-Fi windows may block them
passOk='';
try{const r=await fetch('/api/password',{method:'POST',body:new URLSearchParams({p})});if(!r.ok)throw 0;$('pass').value='';
$('passMsg').textContent='Changed. Now join the BoothCounter Wi-Fi again with the new password. Your phone may need to forget the network first.'}catch(e){$('passMsg').textContent='Could not confirm the change. Join the Wi-Fi again and try both passwords.'}}
async function newShow(){if(confirm('Start a new show? The earlier data is kept as its own show.')){await fetch('/api/newshow',{method:'POST'});await tick();sess()}}
async function wipe(){if(confirm('Erase ALL logged data? This cannot be undone.')){await fetch('/api/clear',{method:'POST'});tick();sess()}}
tick().then(sess);setInterval(tick,5000);setInterval(sess,60000);
</script></body></html>)HTML";

String ringJson(bool phones) {
  String j = "[";
  uint32_t n = minuteIdx < 60 ? minuteIdx : 60;
  for (uint32_t i = 0; i < n; i++) {
    const Minute &m = ring[(minuteIdx - n + 1 + i) % 60];
    if (i) j += ",";
    j += String(phones ? m.phones : m.near);
  }
  return j + "]";
}

void handleStatus() {
  auto avg = [](uint32_t sum) { return String(sessMinutes ? (float)sum / sessMinutes : 0.0f, 1); };
  String j = "{";
  j += "\"boot\":" + String(bootNo);
  j += ",\"name\":\"" + showName + "\"";
  j += ",\"mode\":" + String(phonesMode ? 1 : 0);
  j += ",\"minutes\":" + String(sessMinutes);
  j += ",\"timeKnown\":" + String(timeKnown ? "true" : "false");
  j += ",\"cur\":" + String(seenCount);
  j += ",\"lastAll\":" + String(last.all);
  j += ",\"lastNear\":" + String(last.near);
  j += ",\"lastPhones\":" + String(last.phones);
  j += ",\"lastStationary\":" + String(last.stationary);
  j += ",\"stopsAll\":" + String(sessStopsAll);
  j += ",\"stopsPhones\":" + String(sessStopsPhones);
  j += ",\"uniqueNear\":" + String(sessNewNear);
  j += ",\"uniquePhones\":" + String(sessNewPhones);
  j += ",\"uniqueFull\":" + String(uniqCount >= UNIQUE_MAX ? "true" : "false");
  j += ",\"resumed\":" + String(resumed ? "true" : "false");
  j += ",\"avgNear\":" + avg(sessSumNear);
  j += ",\"avgPhones\":" + avg(sessSumPhones);
  j += ",\"peakNear\":" + String(sessPeakNear);
  j += ",\"peakPhones\":" + String(sessPeakPhones);
  j += ",\"thr\":" + String(nearRssi);
  j += ",\"stopSec\":" + String(stopSec);
  j += ",\"overflow\":" + String(overflowCount);
  j += ",\"fsUsed\":" + String(LittleFS.usedBytes());
  j += ",\"fsTotal\":" + String(LittleFS.totalBytes());
  j += ",\"ringNear\":" + ringJson(false);
  j += ",\"ringPhones\":" + ringJson(true);
  j += "}";
  server.send(200, "application/json", j);
}

void handleTime() {
  if (!timeKnown && server.hasArg("e")) {
    long long e = atoll(server.arg("e").c_str());
    int tz = server.hasArg("tz") ? server.arg("tz").toInt() : 0;
    if (e > 1700000000LL) {
      struct timeval tv = {(time_t)e, 0};
      settimeofday(&tv, nullptr);
      timeKnown = true;
      prefs.putInt("tz", tz);
      appendLine(ANCHOR_FILE, "", String(bootNo) + "," + String(millis() / 1000) + "," + String(e) + "," + String(tz) + "\n");
      Serial.printf("Time set from phone: %lld (tz offset %d min)\n", e, tz);
      continueOrStartShow(e);
    }
  }
  server.send(200, "text/plain", timeKnown ? "ok" : "no");
}

void handleName() {
  String n = cleanName(server.arg("n"));
  if (n != showName) {
    showName = n;
    appendLine(NAMES_FILE, "", String(bootNo) + "," + showName + "\n");
    Serial.printf("Show name: %s\n", showName.c_str());
  }
  server.send(200, "text/plain", showName);
}

void handleThreshold() {
  if (server.hasArg("v")) {
    int v = server.arg("v").toInt();
    if (v >= -100 && v <= -30) {
      nearRssi = v;
      prefs.putInt("thr", v);
    }
  }
  server.send(200, "text/plain", String(nearRssi));
}

void handleStop() {
  if (server.hasArg("v")) {
    int v = server.arg("v").toInt();
    if (v >= 10 && v <= 600) {
      stopSec = v;
      prefs.putInt("stop", v);
    }
  }
  server.send(200, "text/plain", String(stopSec));
}

bool validPass(const String &p) { // what WPA2 accepts, minus spaces at the ends
  if (p.length() < 8 || p.length() > 63) return false;
  for (size_t i = 0; i < p.length(); i++)
    if (p[i] < ' ' || p[i] > '~') return false;
  return p[0] != ' ' && p[p.length() - 1] != ' ';
}

void startWifi() {
  if (!WiFi.softAP(AP_SSID, apPass.c_str())) Serial.println("! Wi-Fi did not start");
}

void setPassword(const String &p) {
  if (prefs.putString("pass", p) != p.length()) { // not saved: keep the old one
    Serial.println("! could not save the Wi-Fi password");
    return;
  }
  apPass = p;
  apRestartAt = (millis() + 1500) | 1; // leave time for the page to get its answer
}

void handlePassword() {
  String p = server.arg("p");
  if (validPass(p)) setPassword(p);
  bool ok = apPass == p;
  server.send(ok ? 200 : 400, "text/plain", ok ? "ok" : "not changed");
}

void handleMode() {
  if (server.hasArg("v")) {
    phonesMode = server.arg("v").toInt() != 0;
    prefs.putBool("phones", phonesMode);
  }
  server.send(200, "text/plain", phonesMode ? "1" : "0");
}

void handleCsv() {
  auto anchors = loadAnchors();
  auto names = loadNames();
  server.sendHeader("Content-Disposition", "attachment; filename=booth-counts.csv");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  server.sendContent("boot,minute,local_time,show,devices_all,devices_near,phones_near,stops_all,stops_phones,stationary,new_near,new_phones\n");
  File f = fileExists(LOG_FILE) ? LittleFS.open(LOG_FILE, FILE_READ) : File();
  if (f) {
    String buf;
    while (f.available()) {
      Row r;
      if (!parseRow(f.readStringUntil('\n'), r)) continue;
      auto an = anchors.find(r.boot);
      auto nm = names.find(r.boot);
      buf += String(r.boot) + "," + String(r.minute) + "," + (an != anchors.end() ? localTime(an->second, r.minute) : String("")) +
             "," + (nm != names.end() ? nm->second : String("")) + "," + String(r.all) + "," + String(r.near) + "," +
             String(r.phones) + "," + String(r.stopsAll) + "," + String(r.stopsPhones) + "," + String(r.stationary) + "," +
             (r.newNear < 0 ? String(",") : String(r.newNear) + "," + String(r.newPhones)) + "\n";
      if (buf.length() > 1200) {
        server.sendContent(buf);
        buf = "";
      }
    }
    f.close();
    if (buf.length()) server.sendContent(buf);
  }
  server.sendContent("");
}

// one row per show, totals over all its power-ups
struct Show {
  uint32_t boot = 0, minutes = 0, sumNear = 0, sumPhones = 0, stopsAll = 0, stopsPhones = 0;
  int peakNear = 0, peakPhones = 0;
  int newNear = -1, newPhones = -1;                    // -1 = logged before the unique count existed
  uint16_t hourAll[24] = {}, hourPhones[24] = {};      // stops by hour of the day
  String name, start;
  Info info;

  // hour of the day with the most stops, -1 if there were none or the time isn't known
  int busiestHour(bool phones) const {
    const uint16_t *h = phones ? hourPhones : hourAll;
    int best = -1;
    for (int i = 0; i < 24; i++)
      if (h[i] && (best < 0 || h[i] > h[best])) best = i;
    return best;
  }
};

std::map<uint32_t, Show> loadShows() { // by the show's first power-up
  std::map<uint32_t, Show> shows;
  auto links = loadLinks();
  auto anchors = loadAnchors();
  File f = fileExists(LOG_FILE) ? LittleFS.open(LOG_FILE, FILE_READ) : File();
  if (f) {
    while (f.available()) {
      Row r;
      if (!parseRow(f.readStringUntil('\n'), r)) continue;
      uint32_t root = rootOf(links, r.boot);
      Show &g = shows[root];
      g.boot = root;
      g.minutes++;
      g.sumNear += r.near;
      g.sumPhones += r.phones;
      g.stopsAll += r.stopsAll;
      g.stopsPhones += r.stopsPhones;
      if (r.newNear >= 0) {
        g.newNear = max(g.newNear, 0) + r.newNear;
        g.newPhones = max(g.newPhones, 0) + r.newPhones;
      }
      g.peakNear = max(g.peakNear, r.near);
      g.peakPhones = max(g.peakPhones, r.phones);
      auto an = anchors.find(r.boot);
      if (r.stopsAll && an != anchors.end()) {
        const Anchor &a = an->second;
        int64_t local = a.epoch - (int64_t)a.upSec + (int64_t)r.minute * 60 - (int64_t)a.tzMin * 60;
        int hour = (local / 3600) % 24;
        g.hourAll[hour] += r.stopsAll;
        g.hourPhones[hour] += r.stopsPhones;
      }
    }
    f.close();
  }
  for (auto &n : loadNames()) { // a show goes by the latest name it was given
    auto it = shows.find(rootOf(links, n.first));
    if (it != shows.end() && n.second.length()) it->second.name = n.second;
  }
  for (auto &n : loadInfo()) {
    auto it = shows.find(n.first);
    if (it != shows.end()) it->second.info = n.second;
  }
  for (auto &it : shows) {
    auto an = anchors.find(it.first);
    if (an != anchors.end()) it.second.start = localTime(an->second, 0);
  }
  return shows;
}

void handleSessions() {
  auto shows = loadShows();
  auto avg = [](uint32_t s, uint32_t n) { return String(n ? (float)s / n : 0.0f, 1); };
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  String j = "[";
  for (auto it = shows.rbegin(); it != shows.rend(); ++it) { // newest first
    const Show &g = it->second;
    if (it != shows.rbegin()) j += ",";
    j += "{\"boot\":" + String(g.boot) + ",\"minutes\":" + String(g.minutes);
    j += ",\"name\":\"" + g.name + "\",\"start\":\"" + g.start + "\"";
    j += ",\"avgNear\":" + avg(g.sumNear, g.minutes) + ",\"avgPhones\":" + avg(g.sumPhones, g.minutes);
    j += ",\"peakNear\":" + String(g.peakNear) + ",\"peakPhones\":" + String(g.peakPhones);
    j += ",\"stopsAll\":" + String(g.stopsAll) + ",\"stopsPhones\":" + String(g.stopsPhones);
    j += ",\"uniqueNear\":" + String(g.newNear) + ",\"uniquePhones\":" + String(g.newPhones);
    j += ",\"busyAll\":" + String(g.busiestHour(false)) + ",\"busyPhones\":" + String(g.busiestHour(true));
    j += ",\"sales\":" + String(g.info.sales) + ",\"fee\":" + String(g.info.fee) + ",\"note\":\"" + g.info.note + "\"}";
    if (j.length() > 1200) {
      server.sendContent(j);
      j = "";
    }
  }
  j += "]";
  server.sendContent(j);
  server.sendContent("");
}

// sales, booth fee and note for one show. Empty money fields mean "not entered".
void handleInfo() {
  uint32_t b = server.arg("b").toInt();
  auto cents = [](const String &v) { return v.length() ? v.toInt() : -1L; };
  Info in;
  in.sales = cents(server.arg("s"));
  in.fee = cents(server.arg("f"));
  in.note = cleanNote(server.arg("n"));
  if (b < 1 || b > bootNo || in.sales < -1 || in.sales > 99999999 || in.fee < -1 || in.fee > 99999999) {
    server.send(400, "text/plain", "not saved");
    return;
  }
  appendLine(INFO_FILE, "", String(b) + "," + String(in.sales) + "," + String(in.fee) + "," + in.note + "\n");
  server.send(200, "text/plain", "ok");
}

String money(long cents) {
  char b[24];
  snprintf(b, sizeof b, "%s%ld.%02ld", cents < 0 ? "-" : "", labs(cents) / 100, labs(cents) % 100);
  return String(b);
}

// spreadsheet with one row per show, for the chosen count mode
void handleShowsCsv() {
  server.sendHeader("Content-Disposition", "attachment; filename=booth-shows.csv");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  server.sendContent("show,start,counting,hours,devices,stops,devices_per_hour,stops_per_hour,busiest_hour,"
                     "sales,booth_fee,after_fee,sales_per_stop,note\n");
  for (auto &it : loadShows()) {
    const Show &g = it.second;
    float hours = g.minutes / 60.0f;
    int devices = phonesMode ? g.newPhones : g.newNear;
    uint32_t stops = phonesMode ? g.stopsPhones : g.stopsAll;
    int busy = g.busiestHour(phonesMode);
    String l = g.name + "," + g.start + "," + (phonesMode ? "phones & watches" : "all devices") + "," + String(hours, 2);
    l += "," + (devices < 0 ? String("") : String(devices)) + "," + String(stops);
    l += "," + (devices < 0 ? String("") : String(devices / hours, 1)) + "," + String(stops / hours, 1);
    l += "," + (busy < 0 ? String("") : String(busy) + ":00");
    l += "," + (g.info.sales < 0 ? String("") : money(g.info.sales)) + "," + (g.info.fee < 0 ? String("") : money(g.info.fee));
    l += "," + (g.info.sales < 0 ? String("") : money(g.info.sales - max(g.info.fee, 0L)));
    l += "," + (g.info.sales < 0 || !stops ? String("") : money(g.info.sales / (long)stops));
    l += ",\"" + g.info.note + "\"\n"; // cleanNote() leaves no quotes in it
    server.sendContent(l);
  }
  server.sendContent("");
}

// any unknown address (including phones' "is there internet?" checks) goes to
// the counter page, so the page opens by itself when you join the Wi-Fi
void handleRedirect() {
  server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
  server.send(302, "text/plain", "");
}

// ---------------- serial ----------------
void printFile(const char *path) {
  if (!fileExists(path)) {
    Serial.printf("(no %s)\n", path);
    return;
  }
  File f = LittleFS.open(path, FILE_READ);
  while (f.available()) Serial.write(f.read());
  f.close();
  Serial.println("--- end ---");
}

void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 's') {
      int tracked = 0, stationary = 0;
      for (auto &t : tracks)
        if (t.lastSeen) {
          tracked++;
          if (t.stationary) stationary++;
        }
      Serial.printf("boot %lu \"%s\", minutes %lu, this minute %d devices, last min all %u near %u phones %u, "
                    "stops %lu (phones %lu), unique %lu (phones %lu), tracked %d (stationary %d), thr %d dBm, stop %d s, mode %s, time %s, fs %u/%u, overflow %lu, free memory %lu\n",
                    (unsigned long)bootNo, showName.c_str(), (unsigned long)sessMinutes, seenCount, last.all, last.near,
                    last.phones, (unsigned long)sessStopsAll, (unsigned long)sessStopsPhones,
                    (unsigned long)sessNewNear, (unsigned long)sessNewPhones, tracked, stationary,
                    nearRssi, stopSec, phonesMode ? "phones" : "all", timeKnown ? "set" : "unknown",
                    (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes(), (unsigned long)overflowCount,
                    (unsigned long)ESP.getFreeHeap());
    } else if (c == 'd') {
      printFile(LOG_FILE);
    } else if (c == 'a') {
      printFile(ANCHOR_FILE);
      printFile(NAMES_FILE);
      printFile(LINKS_FILE);
    } else if (c == 'n') {
      static uint64_t a[MAX_PER_MIN];
      static int8_t r[MAX_PER_MIN];
      static bool p[MAX_PER_MIN];
      portENTER_CRITICAL(&mux);
      int n = seenCount;
      memcpy(a, seenAddr, n * sizeof(uint64_t));
      memcpy(r, seenRssi, n);
      memcpy(p, seenPhone, n * sizeof(bool));
      portEXIT_CRITICAL(&mux);
      Serial.printf("%d devices so far this minute:\n", n);
      for (int i = 0; i < n; i++) {
        const char *st = "";
        for (auto &t : tracks)
          if (t.lastSeen && t.key == a[i] && t.stationary) st = "  stationary";
        Serial.printf("  %012llx  %4d dBm%s%s%s\n", (unsigned long long)a[i], r[i], r[i] >= nearRssi ? "  near" : "",
                      p[i] ? "  phone/watch" : "", st);
      }
    } else if (c == 'P') {
      setPassword(AP_PASS);
      Serial.printf("Wi-Fi password is back to: %s\n", AP_PASS);
    } else if (c == 'X') {
      eraseAll();
    }
  }
}

// ---------------- main ----------------
void setup() {
  Serial.begin(115200);
  if (LED_PIN >= 0 && !LED_IS_RGB) pinMode(LED_PIN, OUTPUT);
  ledSet(true);
  delay(1500);
  ledSet(false);

  prefs.begin("counter", false);
  bootNo = prefs.getUInt("boot", 0) + 1;
  prefs.putUInt("boot", bootNo);
  nearRssi = prefs.getInt("thr", DEFAULT_NEAR_RSSI);
  stopSec = prefs.getInt("stop", DEFAULT_STOP_SEC);
  phonesMode = prefs.getBool("phones", true);

  fsOk = LittleFS.begin(true);
  if (!fsOk) Serial.println("! LittleFS mount failed");
  findPreviousShow();

  WiFi.mode(WIFI_AP);
  apPass = prefs.getString("pass", AP_PASS);
  if (!validPass(apPass)) apPass = AP_PASS;
  startWifi();
  dns.start(53, "*", WiFi.softAPIP());

  server.on("/", [] { server.send_P(200, "text/html", PAGE); });
  server.on("/api/status", handleStatus);
  server.on("/api/time", handleTime);
  server.on("/api/name", handleName);
  server.on("/api/threshold", handleThreshold);
  server.on("/api/stop", handleStop);
  server.on("/api/mode", handleMode);
  server.on("/api/sessions", handleSessions);
  server.on("/shows.csv", handleShowsCsv);
  server.on("/api/info", HTTP_POST, handleInfo);
  server.on("/log.csv", handleCsv);
  server.on("/api/clear", HTTP_POST, [] { eraseAll(); server.send(200, "text/plain", "ok"); });
  server.on("/api/password", HTTP_POST, handlePassword);
  server.on("/api/newshow", HTTP_POST, [] { splitShow(); server.send(200, "text/plain", "ok"); });
  server.onNotFound(handleRedirect);
  server.begin();

  BLEDevice::init("");
  scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new ScanCB(), false);
  scan->setActiveScan(false); // listen only
  scan->setInterval(160);     // 100 ms
  scan->setWindow(80);        // 50 ms, leaves radio time for Wi-Fi
  startScan();

  minuteStartMs = millis();
  nextMinuteMs = minuteStartMs + 60000;
  Serial.printf("Booth counter started. Boot #%lu. Wi-Fi \"%s\" -> http://%s  near >= %d dBm, counting %s\n",
                (unsigned long)bootNo, AP_SSID, WiFi.softAPIP().toString().c_str(), (int)nearRssi,
                phonesMode ? "phones/watches" : "all devices");
}

void loop() {
  dns.processNextRequest();
  server.handleClient();
  handleSerial();
  ledTick();
  if (apRestartAt && (int32_t)(millis() - apRestartAt) >= 0) {
    apRestartAt = 0;
    WiFi.softAPdisconnect(false); // drop phones that joined with the old password
    startWifi();
  }
  if (!scanning && (int32_t)(millis() - scanRetryAt) >= 0) startScan();
  if ((int32_t)(millis() - nextMinuteMs) >= 0) {
    nextMinuteMs += 60000;
    closeMinute();
  }
  delay(2);
}
