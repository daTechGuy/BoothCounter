// Runs the real firmware source on a PC with simulated devices and power cuts.
// Build and run: see "Tests" in README.md.
#include <sys/wait.h>
#include "../../src/main.cpp"

uint32_t fakeMillis = 0;
std::string flashDir;
FakeSerial Serial;
FakeFS LittleFS;
FakeWiFi WiFi;
FakeEsp ESP;

static const long long T0 = 1800000000; // show start, seconds
static int failures = 0;

#define CHECK_EQ(a, b) check(__LINE__, #a, (long long)(a), (long long)(b))
void check(int line, const char *what, long long got, long long want) {
  if (got == want) return;
  printf("  line %d: %s is %lld, expected %lld\n", line, what, got, want);
  failures++;
}

void hear(uint64_t addr, bool phone = false, int rssi = -50) {
  BLEAdvertisedDevice d;
  d.addr = addr;
  d.rssi = rssi;
  if (phone) d.mfr = std::string("\x4C\x00\x10\x01\x00", 5);
  scan->cb->onResult(d);
}
void minute() { fakeMillis = minuteStartMs + 60000; closeMinute(); }

// device 1 is near every 5 seconds from second `from` to second `to` (the minute closes as time passes)
void stay(int from, int to, int step = 5) {
  for (int t = from; t <= to; t += step) {
    while (t * 1000 >= (int)(minuteIdx + 1) * 60000) minute();
    fakeMillis = minuteStartMs + (t % 60) * 1000;
    hear(1, true);
  }
}
void phoneOpensPage(long long now) { server.request("/api/time", {{"e", std::to_string(now)}, {"tz", "0"}}); }
bool has(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

// One power-up in its own process: RAM is lost at the end, the flash folder stays.
void powerUp(std::function<void()> body) {
  fflush(stdout);
  pid_t p = fork();
  if (!p) {
    failures = 0;
    fakeMillis = 0;
    setup();
    body();
    fflush(stdout);
    _exit(failures ? 1 : 0);
  }
  int st;
  waitpid(p, &st, 0);
  if (st) failures++;
}

void test(const char *name, std::function<void()> body) {
  char dir[] = "/tmp/boothtestXXXXXX";
  flashDir = mkdtemp(dir);
  int before = failures;
  body();
  printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
  if (system(("rm -r " + flashDir).c_str())) abort();
}

// first power-up used by several tests: devices 1-10 (1-4 are phones), 3 minutes, named "Fair"
void firstHalf() {
  phoneOpensPage(T0);
  server.request("/api/name", {{"n", "Fair"}});
  for (int m = 0; m < 3; m++) {
    for (int i = 1; i <= 10; i++) hear(i, i <= 4);
    minute();
  }
}

int main() {
  test("each device counts once however long it stays", [] {
    powerUp([] {
      firstHalf();
      CHECK_EQ(sessNewNear, 10);
      CHECK_EQ(sessNewPhones, 4);
      hear(11);
      hear(12, true, -90); // too far away
      minute();
      CHECK_EQ(sessNewNear, 11);
      CHECK_EQ(sessNewPhones, 4);
      hear(12, true);      // comes closer
      hear(11, true);      // now identifies itself as a phone
      minute();
      CHECK_EQ(sessNewNear, 12);
      CHECK_EQ(sessNewPhones, 6);
    });
  });

  test("a stop is 30 seconds near, also across two minutes", [] {
    powerUp([] { stay(0, 25); minute(); CHECK_EQ(sessStopsAll, 0); });          // walked past
    powerUp([] { stay(10, 40); minute(); CHECK_EQ(sessStopsAll, 1); });
    powerUp([] { stay(45, 75); minute(); CHECK_EQ(sessStopsAll, 1); CHECK_EQ(sessStopsPhones, 1); });
    powerUp([] { stay(0, 170); minute(); CHECK_EQ(sessStopsAll, 1); });         // once per visit
    powerUp([] { stay(0, 40, 20); minute(); CHECK_EQ(sessStopsAll, 1); });      // short silences are fine
    powerUp([] { stay(0, 50, 25); minute(); CHECK_EQ(sessStopsAll, 0); });      // long ones are not
    powerUp([] { stay(0, 30); stay(300, 330); minute(); CHECK_EQ(sessStopsAll, 2); }); // came back
  });

  test("the stop time can be changed and is remembered", [] {
    powerUp([] {
      server.request("/api/stop", {{"v", "15"}});
      server.request("/api/stop", {{"v", "3"}}); // out of range: ignored
      CHECK_EQ(stopSec, 15);
    });
    powerUp([] { stay(0, 15); minute(); CHECK_EQ(sessStopsAll, 1); });
  });

  test("the Wi-Fi password can be changed, is kept, and can be reset over USB", [] {
    powerUp([] {
      CHECK_EQ(WiFi.pass == "craftshow", true);
      firstHalf();
      for (const char *bad : {"short", " startspace", "endspace ", "caf\xC3\xA9 latte", ""}) {
        server.request("/api/password", {{"p", bad}});
        CHECK_EQ(apPass == "craftshow", true);
      }
      CHECK_EQ(has(server.request("/api/password", {{"p", "my new & pass"}}), "ok"), true);
      loop();
      CHECK_EQ(WiFi.pass == "craftshow", true); // the page gets its answer first
      fakeMillis += 2000;
      loop();
      CHECK_EQ(WiFi.pass == "my new & pass", true);
    });
    powerUp([] {
      CHECK_EQ(WiFi.pass == "my new & pass", true);
      server.request("/api/clear");
      CHECK_EQ(apPass == "my new & pass", true);
      hear(1);
      minute();
      Serial.input = "P";
      loop();
      fakeMillis += 2000;
      loop();
      CHECK_EQ(WiFi.pass == "craftshow", true);
      CHECK_EQ(sessNewNear, 1);
    });
    powerUp([] { CHECK_EQ(WiFi.pass == "craftshow", true); });
  });

  test("shows can be compared, with sales, fee, note and busiest hour", [] {
    const long long nine = 1800003600; // 09:00 UTC
    powerUp([nine] {
      phoneOpensPage(nine);
      server.request("/api/name", {{"n", "Fair"}});
      stay(0, 40);          // one stop at 9
      for (int m = 0; m < 60; m++) minute();
      stay(61 * 60, 61 * 60 + 40);
      for (int i = 0; i <= 8; i++) { fakeMillis = minuteStartMs + i * 5000; hear(77); } // two at 10
      minute();
      server.request("/api/info", {{"b", "1"}, {"s", "42550"}, {"f", "6000"}, {"n", "Rainy, \"slow\" <b>50%</b>"}});
      std::string j = server.request("/api/sessions");
      CHECK_EQ(has(j, "\"busyAll\":10,"), true);
      CHECK_EQ(has(j, "\"sales\":42550,\"fee\":6000,\"note\":\"Rainy, slow b50%/b\"}"), true);
      CHECK_EQ(has(server.request("/api/info", {{"b", "9"}, {"s", "1"}}), "not saved"), true);
      CHECK_EQ(has(server.request("/api/info", {{"b", "1"}, {"s", "-500"}}), "not saved"), true);
    });
    powerUp([nine] { // power cut: still the same show, details kept
      phoneOpensPage(nine + 4200);
      minute();
      server.request("/api/mode", {{"v", "0"}});
      std::string csv = server.request("/shows.csv");
      CHECK_EQ(has(csv, ",all devices,"), true);
      CHECK_EQ(has(csv, ",10:00,425.50,60.00,365.50,141.83,\"Rainy, slow b50%/b\"\n"), true);
      server.request("/api/info", {{"b", "1"}, {"s", ""}, {"f", ""}, {"n", ""}}); // cleared again
      CHECK_EQ(has(server.request("/api/sessions"), "\"sales\":-1,\"fee\":-1,\"note\":\"\""), true);
      server.request("/api/clear");
      CHECK_EQ(fileExists(INFO_FILE), false);
    });
  });

  test("a power cut keeps the total and doesn't recount devices", [] {
    powerUp(firstHalf);
    powerUp([] {
      for (int i = 6; i <= 15; i++) hear(i); // 5 old, 5 new, before the phone reconnects
      minute();
      phoneOpensPage(T0 + 600);
      CHECK_EQ(resumed, true);
      CHECK_EQ(showName == "Fair", true);
      CHECK_EQ(sessNewNear, 15);
      CHECK_EQ(sessNewPhones, 4);
      CHECK_EQ(sessMinutes, 4);
      hear(1, true);
      hear(16);
      minute();
      CHECK_EQ(sessNewNear, 16);
    });
    powerUp([] { // second cut
      phoneOpensPage(T0 + 1200);
      hear(2, true);
      hear(16);
      hear(17);
      minute();
      CHECK_EQ(sessNewNear, 17);
      CHECK_EQ(sessNewPhones, 4);
      std::string s = server.request("/api/sessions");
      CHECK_EQ(has(s, "\"uniqueNear\":17"), true);
      CHECK_EQ(has(s, "\"name\":\"Fair\""), true);
      CHECK_EQ(has(s, "},{"), false); // one show, not three
    });
  });

  test("the next day is a new show", [] {
    powerUp(firstHalf);
    powerUp([] {
      phoneOpensPage(T0 + 20 * 3600);
      CHECK_EQ(resumed, false);
      CHECK_EQ(showName.length(), 0);
      hear(1, true);
      hear(50);
      minute();
      CHECK_EQ(sessNewNear, 2);
      CHECK_EQ(has(server.request("/api/sessions"), "},{"), true);
    });
  });

  test("'This is a different show' splits and keeps both", [] {
    powerUp(firstHalf);
    powerUp([] {
      phoneOpensPage(T0 + 600);
      hear(50);
      minute();
      CHECK_EQ(sessNewNear, 11);
      server.request("/api/newshow");
      CHECK_EQ(sessNewNear, 1);
      CHECK_EQ(showName.length(), 0);
      hear(50);
      hear(1, true);
      minute();
      CHECK_EQ(sessNewNear, 2);
      std::string s = server.request("/api/sessions");
      CHECK_EQ(has(s, "\"uniqueNear\":10"), true);
      CHECK_EQ(has(s, "\"uniqueNear\":2"), true);
    });
  });

  test("no phone opened the page: power-ups stay separate", [] {
    powerUp([] { hear(1); minute(); });
    powerUp([] {
      hear(1);
      minute();
      phoneOpensPage(T0);
      CHECK_EQ(resumed, false);
      CHECK_EQ(sessNewNear, 1);
    });
  });

  test("erase starts the count over", [] {
    powerUp([] {
      firstHalf();
      server.request("/api/clear");
      CHECK_EQ(sessNewNear, 0);
      hear(1, true);
      minute();
      CHECK_EQ(sessNewNear, 1);
    });
    powerUp([] {
      phoneOpensPage(T0 + 600);
      CHECK_EQ(sessNewNear, 1);
    });
  });

  test("counts logged by older firmware still load", [] {
    FILE *f = fopen((flashDir + "/log.csv").c_str(), "w");
    fputs("boot,minute,devices_all,devices_near\n1,1,9,5\n2,1,9,5,3,1,1,0\n", f);
    fclose(f);
    Preferences p;
    p.putUInt("boot", 2);
    powerUp([] {
      hear(1);
      minute();
      std::string csv = server.request("/log.csv");
      CHECK_EQ(has(csv, "1,1,,,9,5,0,0,0,0,,\n"), true);
      CHECK_EQ(has(csv, "2,1,,,9,5,3,1,1,0,,\n"), true);
      CHECK_EQ(has(csv, "3,1,,,1,1,0,0,0,0,1,0\n"), true);
      CHECK_EQ(has(server.request("/api/sessions"), "\"uniqueNear\":-1"), true);
    });
  });

  test("a full table stops counting instead of hanging", [] {
    powerUp([] {
      for (int k = 0; k < 20; k++) {
        for (int i = 0; i < 400; i++) hear(1000 + k * 400 + i);
        minute();
      }
      CHECK_EQ(sessNewNear, UNIQUE_MAX);
      CHECK_EQ(has(server.request("/api/status"), "\"uniqueFull\":true"), true);
    });
  });

  printf(failures ? "FAILED\n" : "all passed\n");
  return failures ? 1 : 0;
}
