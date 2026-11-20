// Booth traffic counter for ESP32-C3
//
// Starts on power-up. Every minute it records how many unique Bluetooth (BLE)
// devices it heard: all of them, and "near" ones (signal stronger than a
// threshold). Each minute is appended to flash (LittleFS), so a power cut
// loses at most the minute in progress.
//
// View it on a phone: join Wi-Fi "BoothCounter", open http://192.168.4.1
// Opening the page also gives the counter the real time (it has no clock).
//
// USB serial commands (115200): s=status  d=dump log  a=time anchors
//                               n=devices this minute  X=erase all data
//
// NOTE: this counts devices, not people. Phones change their Bluetooth ID,
// some are silent, some people carry 3 devices. Treat the numbers as a
// traffic index and calibrate it against a few hand counts.

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <sys/time.h>
#include <map>
#include <vector>

// ---------------- settings ----------------
static const char *AP_SSID = "BoothCounter";
static const char *AP_PASS = "craftshow"; // 8+ characters. Change before a show.
static const int DEFAULT_NEAR_RSSI = -70; // dBm. Higher (e.g. -60) = closer only.
static const uint32_t SCAN_SECONDS = 10;
static const int MAX_PER_MIN = 400;

static const char *LOG_FILE = "/log.csv";
static const char *ANCHOR_FILE = "/anchors.csv";

// ---------------- state ----------------
Preferences prefs;
WebServer server(80);
BLEScan *scan = nullptr;

uint32_t bootNo = 0;
volatile int nearRssi = DEFAULT_NEAR_RSSI;

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
uint64_t seenAddr[MAX_PER_MIN];
int8_t seenRssi[MAX_PER_MIN];
volatile int seenCount = 0;
volatile uint32_t overflowCount = 0;
volatile bool scanning = false;
uint32_t scanRetryAt = 0;

uint32_t minuteIdx = 0;          // completed minutes since boot
uint32_t nextMinuteMs = 60000;
bool timeKnown = false;

uint16_t ringNear[60] = {0}, ringAll[60] = {0};
uint32_t sessMinutes = 0, sessSumNear = 0, sessSumAll = 0;
uint16_t sessPeakNear = 0;
uint16_t lastAll = 0, lastNear = 0;

// ---------------- BLE ----------------
class ScanCB : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice d) override {
    BLEAddress a = d.getAddress();
    esp_bd_addr_t *na = a.getNative();
    uint64_t k = 0;
    for (int i = 0; i < 6; i++) k = (k << 8) | (*na)[i];
    int r = d.getRSSI();
    if (r < -127) r = -127;
    if (r > 0) r = 0;
    portENTER_CRITICAL(&mux);
    int n = seenCount;
    bool found = false;
    for (int i = 0; i < n; i++) {
      if (seenAddr[i] == k) {
        if (r > seenRssi[i]) seenRssi[i] = r;
        found = true;
        break;
      }
    }
    if (!found) {
      if (n < MAX_PER_MIN) {
        seenAddr[n] = k;
        seenRssi[n] = r;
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
  File f = LittleFS.open(ANCHOR_FILE, FILE_READ);
  if (!f) return m;
  while (f.available()) {
    String l = f.readStringUntil('\n');
    unsigned long b, up;
    long long ep;
    int tz;
    if (sscanf(l.c_str(), "%lu,%lu,%lld,%d", &b, &up, &ep, &tz) == 4) m[b] = {(uint32_t)up, (int64_t)ep, tz};
  }
  f.close();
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

void eraseAll() {
  LittleFS.remove(LOG_FILE);
  LittleFS.remove(ANCHOR_FILE);
  sessMinutes = sessSumNear = sessSumAll = 0;
  sessPeakNear = 0;
  memset(ringNear, 0, sizeof ringNear);
  memset(ringAll, 0, sizeof ringAll);
  // keep this boot's time anchor so new rows still get timestamps
  if (timeKnown) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    int tz = prefs.getInt("tz", 0);
    appendLine(ANCHOR_FILE, "", String(bootNo) + "," + String(millis() / 1000) + "," + String((long long)tv.tv_sec) + "," + String(tz) + "\n");
  }
  Serial.println("All data erased.");
}

// ---------------- minute bookkeeping ----------------
void closeMinute() {
  int all = 0, near = 0;
  int thr = nearRssi;
  portENTER_CRITICAL(&mux);
  all = seenCount;
  for (int i = 0; i < all; i++)
    if (seenRssi[i] >= thr) near++;
  seenCount = 0;
  portEXIT_CRITICAL(&mux);

  // restart the scan so devices still in range get counted again next minute
  scan->stop();
  scanning = false;

  minuteIdx++;
  lastAll = all;
  lastNear = near;
  ringAll[minuteIdx % 60] = all;
  ringNear[minuteIdx % 60] = near;
  sessMinutes++;
  sessSumAll += all;
  sessSumNear += near;
  if (near > sessPeakNear) sessPeakNear = near;

  appendLine(LOG_FILE, "boot,minute,devices_all,devices_near\n",
             String(bootNo) + "," + String(minuteIdx) + "," + String(all) + "," + String(near) + "\n");
  Serial.printf("boot %lu  min %lu  all %d  near %d (>= %d dBm)\n", (unsigned long)bootNo,
                (unsigned long)minuteIdx, all, near, thr);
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
button,input{font:inherit;padding:8px 12px;border-radius:8px;border:1px solid var(--line);background:var(--card);color:var(--fg)}
a.btn{display:inline-block;padding:8px 12px;border-radius:8px;background:var(--bar);color:#fff;text-decoration:none}
table{width:100%;border-collapse:collapse;font-size:14px}td,th{text-align:right;padding:4px;border-bottom:1px solid var(--line)}td:first-child,th:first-child{text-align:left}
.warn{color:var(--warn)}
</style></head><body><main>
<h1>Booth Counter</h1>
<div class="card"><div class="mut">Nearby devices, last minute</div><div class="big" id="near">–</div>
<div class="mut"><span id="all">–</span> devices heard in total · this minute so far: <span id="cur">–</span></div></div>
<div class="card row"><div><div class="mut">Avg nearby / min</div><div class="num" id="avg">–</div></div>
<div><div class="mut">Peak</div><div class="num" id="peak">–</div></div><div><div class="mut">Minutes logged</div><div class="num" id="mins">–</div></div></div>
<div class="card"><div class="mut">Nearby devices, last 60 minutes</div><div id="bars"></div></div>
<div class="card"><div class="mut">Shows / power-ups on file</div><div id="sess" class="mut">Loading…</div></div>
<div class="card"><div class="mut" style="margin-bottom:8px">"Nearby" means signal stronger than</div>
<input id="thr" type="number" min="-100" max="-30" style="width:90px"> dBm <button onclick="saveThr()">Save</button>
<div class="mut" style="margin-top:6px">-60 ≈ right at the table · -70 ≈ booth + aisle in front · -80 ≈ much of the room</div></div>
<div class="card"><a class="btn" href="/log.csv">Download CSV</a> <button onclick="wipe()" class="warn">Erase all data</button>
<div class="mut" id="fs" style="margin-top:8px"></div></div>
</main><script>
const $=id=>document.getElementById(id);
fetch('/api/time?e='+Math.floor(Date.now()/1000)+'&tz='+new Date().getTimezoneOffset());
async function tick(){try{const s=await (await fetch('/api/status')).json();
$('near').textContent=s.lastNear;$('all').textContent=s.lastAll;$('cur').textContent=s.cur;
$('avg').textContent=s.avgNear;$('peak').textContent=s.peakNear;$('mins').textContent=s.minutes;
if(document.activeElement!==$('thr'))$('thr').value=s.thr;
const mx=Math.max(1,...s.ring);$('bars').innerHTML=s.ring.map(v=>'<div style="height:'+(v/mx*100)+'%" title="'+v+'"></div>').join('');
$('fs').textContent='Storage used: '+Math.round(s.fsUsed/1024)+' KB of '+Math.round(s.fsTotal/1024)+' KB'+(s.overflow?' · overflow '+s.overflow:'');}catch(e){}}
async function sess(){try{const a=await (await fetch('/api/sessions')).json();
if(!a.length){$('sess').textContent='No data yet.';return}
$('sess').innerHTML='<table><tr><th>Started</th><th>Hours</th><th>Avg near</th><th>Peak</th><th>Min</th></tr>'+
a.map(x=>'<tr><td>'+(x.start||('#'+x.boot+' (no time)'))+'</td><td>'+(x.minutes/60).toFixed(1)+'</td><td>'+x.avgNear+'</td><td>'+x.peakNear+'</td><td>'+x.minNear+'</td></tr>').join('')+'</table>';}catch(e){}}
async function saveThr(){await fetch('/api/threshold?v='+$('thr').value);tick()}
async function wipe(){if(confirm('Erase ALL logged data? This cannot be undone.')){await fetch('/api/clear',{method:'POST'});tick();sess()}}
tick();sess();setInterval(tick,5000);setInterval(sess,60000);
</script></body></html>)HTML";

void handleStatus() {
  String j = "{";
  j += "\"boot\":" + String(bootNo);
  j += ",\"minutes\":" + String(sessMinutes);
  j += ",\"timeKnown\":" + String(timeKnown ? "true" : "false");
  j += ",\"cur\":" + String(seenCount);
  j += ",\"lastAll\":" + String(lastAll);
  j += ",\"lastNear\":" + String(lastNear);
  j += ",\"avgNear\":" + String(sessMinutes ? (float)sessSumNear / sessMinutes : 0.0f, 1);
  j += ",\"peakNear\":" + String(sessPeakNear);
  j += ",\"thr\":" + String(nearRssi);
  j += ",\"overflow\":" + String(overflowCount);
  j += ",\"fsUsed\":" + String(LittleFS.usedBytes());
  j += ",\"fsTotal\":" + String(LittleFS.totalBytes());
  j += ",\"ring\":[";
  uint32_t n = minuteIdx < 60 ? minuteIdx : 60;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t m = minuteIdx - n + 1 + i;
    if (i) j += ",";
    j += String(ringNear[m % 60]);
  }
  j += "]}";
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
    }
  }
  server.send(200, "text/plain", timeKnown ? "ok" : "no");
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

void handleCsv() {
  auto anchors = loadAnchors();
  File f = LittleFS.open(LOG_FILE, FILE_READ);
  server.sendHeader("Content-Disposition", "attachment; filename=booth-counts.csv");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  server.sendContent("boot,minute,local_time,devices_all,devices_near\n");
  if (f) {
    String buf;
    while (f.available()) {
      String l = f.readStringUntil('\n');
      unsigned long b, m;
      int a, nr;
      if (sscanf(l.c_str(), "%lu,%lu,%d,%d", &b, &m, &a, &nr) != 4) continue;
      auto it = anchors.find(b);
      String t = it != anchors.end() ? localTime(it->second, m) : String("");
      buf += String(b) + "," + String(m) + "," + t + "," + String(a) + "," + String(nr) + "\n";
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

void handleSessions() {
  struct Agg { uint32_t minutes = 0, sumNear = 0; uint16_t peak = 0, minN = 65535; };
  std::map<uint32_t, Agg> agg;
  File f = LittleFS.open(LOG_FILE, FILE_READ);
  if (f) {
    while (f.available()) {
      String l = f.readStringUntil('\n');
      unsigned long b, m;
      int a, nr;
      if (sscanf(l.c_str(), "%lu,%lu,%d,%d", &b, &m, &a, &nr) != 4) continue;
      Agg &g = agg[b];
      g.minutes++;
      g.sumNear += nr;
      if (nr > g.peak) g.peak = nr;
      if (nr < g.minN) g.minN = nr;
    }
    f.close();
  }
  auto anchors = loadAnchors();
  String j = "[";
  bool first = true;
  for (auto it = agg.rbegin(); it != agg.rend(); ++it) { // newest first
    const Agg &g = it->second;
    if (!first) j += ",";
    first = false;
    auto an = anchors.find(it->first);
    j += "{\"boot\":" + String(it->first) + ",\"minutes\":" + String(g.minutes);
    j += ",\"avgNear\":" + String(g.minutes ? (float)g.sumNear / g.minutes : 0.0f, 1);
    j += ",\"peakNear\":" + String(g.peak) + ",\"minNear\":" + String(g.minutes ? g.minN : 0);
    if (an != anchors.end()) j += ",\"start\":\"" + localTime(an->second, 0) + "\"";
    j += "}";
  }
  j += "]";
  server.send(200, "application/json", j);
}

// ---------------- serial ----------------
void printFile(const char *path) {
  File f = LittleFS.exists(path) ? LittleFS.open(path, FILE_READ) : File();
  if (!f) {
    Serial.printf("(no %s)\n", path);
    return;
  }
  while (f.available()) Serial.write(f.read());
  f.close();
  Serial.println("--- end ---");
}

void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 's') {
      Serial.printf("boot %lu, minutes %lu, this minute %d devices, last min all %u near %u, thr %d dBm, time %s, fs %u/%u bytes, overflow %lu\n",
                    (unsigned long)bootNo, (unsigned long)sessMinutes, seenCount, lastAll, lastNear, nearRssi,
                    timeKnown ? "set" : "unknown", (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes(),
                    (unsigned long)overflowCount);
    } else if (c == 'd') {
      printFile(LOG_FILE);
    } else if (c == 'a') {
      printFile(ANCHOR_FILE);
    } else if (c == 'n') {
      portENTER_CRITICAL(&mux);
      int n = seenCount;
      static uint64_t a[MAX_PER_MIN];
      static int8_t r[MAX_PER_MIN];
      memcpy(a, seenAddr, n * sizeof(uint64_t));
      memcpy(r, seenRssi, n);
      portEXIT_CRITICAL(&mux);
      Serial.printf("%d devices so far this minute:\n", n);
      for (int i = 0; i < n; i++) Serial.printf("  %012llx  %d dBm%s\n", (unsigned long long)a[i], r[i], r[i] >= nearRssi ? "  near" : "");
    } else if (c == 'X') {
      eraseAll();
    }
  }
}

// ---------------- main ----------------
void setup() {
  Serial.begin(115200);
  delay(1500);

  prefs.begin("counter", false);
  bootNo = prefs.getUInt("boot", 0) + 1;
  prefs.putUInt("boot", bootNo);
  nearRssi = prefs.getInt("thr", DEFAULT_NEAR_RSSI);

  if (!LittleFS.begin(true)) Serial.println("! LittleFS mount failed");

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);

  server.on("/", [] { server.send_P(200, "text/html", PAGE); });
  server.on("/api/status", handleStatus);
  server.on("/api/time", handleTime);
  server.on("/api/threshold", handleThreshold);
  server.on("/api/sessions", handleSessions);
  server.on("/log.csv", handleCsv);
  server.on("/api/clear", HTTP_POST, [] { eraseAll(); server.send(200, "text/plain", "ok"); });
  server.begin();

  BLEDevice::init("");
  scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new ScanCB(), false);
  scan->setActiveScan(false); // listen only
  scan->setInterval(160);     // 100 ms
  scan->setWindow(80);        // 50 ms, leaves radio time for Wi-Fi
  startScan();

  nextMinuteMs = millis() + 60000;
  Serial.printf("Booth counter started. Boot #%lu. Wi-Fi \"%s\" -> http://%s  near >= %d dBm\n",
                (unsigned long)bootNo, AP_SSID, WiFi.softAPIP().toString().c_str(), (int)nearRssi);
}

void loop() {
  server.handleClient();
  handleSerial();
  if (!scanning && (int32_t)(millis() - scanRetryAt) >= 0) startScan();
  if ((int32_t)(millis() - nextMinuteMs) >= 0) {
    nextMinuteMs += 60000;
    closeMinute();
  }
  delay(2);
}
