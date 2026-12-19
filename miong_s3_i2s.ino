// Miong v0.3 — cat feeder otomatis (ESP32-S3)
// Kucing lewat sensor -> gate dibuka sampai berat mangkuk naik sebesar porsi (cfg.portionG)
// (closed-loop pakai load cell, jadi porsi tetap akurat walau mekanismenya kasar).
// Jadwal tetap jalan tanpa internet: semua keputusan di ESP32, waktu dari RTC.
//
// LCD 16x2 I2C: halaman bergantian tiap 3 detik
//   1 status & berat   2 jadwal berikutnya   3 kuota & cooldown   4 WiFi & suara
// Error aktif (macet, HX711, RTC, speaker) ikut bergantian dan backlight tidak mati.
// Pesan singkat 2,5 detik muncul saat kucing datang, makan mulai/selesai, atau memanggil.
// Backlight mati setelah 60 detik tanpa aktivitas, menyala lagi saat ada kejadian.
//
// Arduino IDE: Board "ESP32S3 Dev Module", USB CDC On Boot "Enabled".
// Library: HX711 (bogde), ESP32Servo, LiquidCrystal I2C, RTClib. Suara: ESP_I2S bawaan ESP32 core 3.x.
// Speaker: MAX98357A (I2S) + speaker 4-8 ohm. Nada panggil/senang/alarm dibuat kode, tanpa file.
// Perintah via Serial Monitor (pengganti app sampai Firebase dipasang):
//   f = feed manual   r = reset error   t = tare (mangkuk KOSONG!)   s = status
//
// Firebase (opsional): set USE_CLOUD 1, isi WIFI_*, FB_API_KEY, FB_DB_URL. Panduan: FIREBASE_SETUP.md.
// Pengaturan dari app (porsi, kuota, jadwal, ...) disimpan di flash, jadi tetap dipakai walau internet mati.

#include <Wire.h>
#include <WiFi.h>
#include <HX711.h>
#include <ESP32Servo.h>
#include <LiquidCrystal_I2C.h>
#include <RTClib.h>
#include <Preferences.h>
#include <ESP_I2S.h>  // bawaan ESP32 core 3.x

#define USE_CLOUD 0  // 1 = sinkron ke Firebase (status, riwayat, pengaturan, perintah dari app)
#if USE_CLOUD
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#endif

// ---------- Pin (ESP32-S3: hindari 0, 3, 19, 20, 26-37, 43-46) ----------
const int PIN_CAT = 7;     // sensor kucing (IR break-beam / FC-51)
const int PIN_HX_DT = 4;
const int PIN_HX_SCK = 5;
const int PIN_SERVO = 6;
const int PIN_LED = 15;
const int PIN_I2S_BCLK = 16;  // MAX98357A BCLK
const int PIN_I2S_LRC = 17;   // MAX98357A LRC (WS)
const int PIN_I2S_DIN = 18;   // MAX98357A DIN
const int PIN_SDA = 8, PIN_SCL = 9;  // LCD + RTC berbagi bus I2C

// FC-51 & break-beam: LOW saat terhalang -> true.
const bool CAT_ACTIVE_LOW = true;

#define USE_DS3231 1  // 1 = DS3231 (hardware asli), 0 = DS1307

// ---------- WiFi (hanya untuk status di LCD; Firebase belum dipasang) ----------
const char* WIFI_SSID = "";  // kosong = WiFi mati
const char* WIFI_PASS = "";

// ---------- Kalibrasi (WAJIB diukur ulang di hardware asli) ----------
// Ukur dengan loadcell_test.ino, salin hasilnya ke CAL.
const float CAL = 420.0;
const int GATE_CLOSED = 0, GATE_OPEN = 80;  // sudut servo, sesuaikan dengan flap

// ---------- Pengaturan yang bisa diubah dari app (nilai awal di bawah; disimpan di flash) ----------
struct Cfg {
  float portionG = 20;     // porsi per makan
  int cooldownMin = 120;   // jeda minimal antar makan dari sensor
  int maxPerDay = 6;
  int quietFrom = 22, quietTo = 6;  // jam tenang: panggil & senang dimatikan
  int volume = 40;         // 0..100 (% amplitudo). Naikkan pelan-pelan, jangan langsung 100
  int nSched = 2;
  int sched[4] = { 7 * 60, 18 * 60, 0, 0 };  // menit sejak 00:00
};
Cfg cfg;
#define PORTION_G cfg.portionG
#define COOLDOWN_S ((uint32_t)cfg.cooldownMin * 60)
#define MAX_PER_DAY cfg.maxPerDay
#define QUIET_FROM cfg.quietFrom
#define QUIET_TO cfg.quietTo
#define VOLUME cfg.volume

// Batas aman: nilai dari app/flash selalu dipaksa masuk rentang ini.
void clampCfg(Cfg& c) {
  c.portionG = constrain(c.portionG, 5.0f, 60.0f);
  c.cooldownMin = constrain(c.cooldownMin, 0, 1440);
  c.maxPerDay = constrain(c.maxPerDay, 1, 20);
  c.quietFrom = constrain(c.quietFrom, 0, 23);
  c.quietTo = constrain(c.quietTo, 0, 23);
  c.volume = constrain(c.volume, 0, 100);
  c.nSched = constrain(c.nSched, 0, 4);
  for (int i = 0; i < 4; i++) c.sched[i] = constrain(c.sched[i], 0, 1439);
}

// "07:00,18:00" -> c.sched / c.nSched (maks 4 jam, format salah berhenti di situ).
void parseSched(const char* s, Cfg& c) {
  c.nSched = 0;
  int h, m, n;
  while (c.nSched < 4 && sscanf(s, "%d:%d%n", &h, &m, &n) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60) {
    c.sched[c.nSched++] = h * 60 + m;
    s += n;
    if (*s == ',') s++;
    else break;
  }
}

// ---------- Aturan makan ----------
const float IN_FLIGHT_G = 4;             // kibble yang masih jatuh saat gate ditutup
const float EMPTY_BELOW = 5;             // mangkuk dianggap kosong di bawah ini
const uint32_t CAT_DEBOUNCE_MS = 300;
const uint32_t DISPENSE_TIMEOUT_MS = 6000;  // berat tak naik = macet / hopper kosong
const uint32_t SCALE_DEAD_MS = 2000;        // HX711 diam selama ini = error

// ---------- Suara (MAX98357A, nada dibuat kode) ----------
enum Track { T_CALL = 1, T_HAPPY = 2, T_ALARM = 3 };  // panggil, senang, alarm
const uint32_t SAMPLE_RATE = 16000;
const uint32_t CALL_REPEAT_MS = 60000;
const uint8_t CALL_MAX = 3;

// ---------- LCD ----------
const uint32_t PAGE_MS = 3000;            // ganti halaman
const uint32_t OVERLAY_MS = 2500;         // lama pesan singkat
const uint32_t BACKLIGHT_OFF_MS = 60000;  // mati kalau tidak ada aktivitas
const int PAGES = 4 + USE_CLOUD;

HX711 scale;
Servo gate;
LiquidCrystal_I2C lcd(0x27, 16, 2);  // alamat kadang 0x3F
#if USE_DS3231
RTC_DS3231 rtc;
#else
RTC_DS1307 rtc;
#endif
Preferences prefs;
I2SClass i2s;
QueueHandle_t soundQ;
bool soundOk = false, rtcOk = false;
uint8_t callsLeft = 0;
uint32_t nextCallMs = 0, lastScaleMs = 0;

enum State { IDLE, DISPENSING, JAMMED } state = IDLE;
float weight = 0, target = 0, startWeight = 0;
uint32_t dispenseStartMs = 0, catSinceMs = 0, lastFeedUnix = 0;
uint8_t feedsToday = 0, savedDay = 0;
int lastMinute = -1;
bool catHandled = false;
char feedWhy[10] = "";  // sumber makan yang sedang berjalan
uint32_t settleAtMs = 0;  // catat porsi aktual setelah kibble berhenti jatuh

bool backlightOn = true;
uint32_t lastActivityMs = 0, overlayUntilMs = 0;
char ov1[17], ov2[17];

// ---------- LCD: kejadian ----------
void wake() {
  lastActivityMs = millis();
  if (!backlightOn) {
    lcd.backlight();
    backlightOn = true;
  }
}

// Pesan singkat dua baris (maks 16 karakter per baris).
void flash(const char* a, const char* b) {
  snprintf(ov1, sizeof ov1, "%s", a);
  snprintf(ov2, sizeof ov2, "%s", b);
  overlayUntilMs = millis() + OVERLAY_MS;
  wake();
}

bool scaleOk() { return millis() - lastScaleMs < SCALE_DEAD_MS; }

// Isi e[i][0..1] dengan dua baris tiap error aktif, return jumlahnya.
int activeErrors(const char* e[][2]) {
  int n = 0;
  if (state == JAMMED) { e[n][0] = "MACET!"; e[n][1] = "cek hopper/gate"; n++; }
  if (!scaleOk()) { e[n][0] = "HX711 ERROR"; e[n][1] = "cek kabel DT/SCK"; n++; }
  if (!rtcOk) { e[n][0] = "RTC TIDAK ADA"; e[n][1] = "cek kabel I2C"; n++; }
  if (!soundOk) { e[n][0] = "SUARA ERROR"; e[n][1] = "cek MAX98357A"; n++; }
  return n;
}

// Jadwal terdekat setelah nowMin: slot (menit sejak 00:00) dan berapa menit lagi.
void nextSchedule(int nowMin, int& slot, int& inMin) {
  inMin = 1441;
  slot = cfg.nSched ? cfg.sched[0] : 0;
  for (int i = 0; i < cfg.nSched; i++) {
    int s = cfg.sched[i];
    int d = (s - nowMin + 1440) % 1440;
    if (d == 0) d = 1440;  // yang barusan jalan dihitung besok
    if (d < inMin) { inMin = d; slot = s; }
  }
}

// Sisa cooldown dalam menit, 0 = siap. Sama persis dengan aturan di blockReason().
int cooldownMin(uint32_t nowUnix) {
  if (!lastFeedUnix) return 0;
  uint32_t since = nowUnix - lastFeedUnix;
  return since >= COOLDOWN_S ? 0 : (COOLDOWN_S - since + 59) / 60;
}

#if USE_CLOUD
void cloudLcd(char* a, char* b);
#endif

void drawLcd(const DateTime& now, uint32_t ms) {
  const char* errs[4][2];
  int nErr = activeErrors(errs);
  if (nErr) wake();  // error: layar harus tetap terlihat
  else if (backlightOn && ms - lastActivityMs > BACKLIGHT_OFF_MS) {
    lcd.noBacklight();
    backlightOn = false;
  }

  char a[17], b[17];
  if ((int32_t)(overlayUntilMs - ms) > 0) {
    snprintf(a, sizeof a, "%s", ov1);
    snprintf(b, sizeof b, "%s", ov2);
  } else {
    int page = (ms / PAGE_MS) % (nErr + PAGES);
    if (page < nErr) {
      snprintf(a, sizeof a, "%s", errs[page][0]);
      snprintf(b, sizeof b, "%s", errs[page][1]);
    } else if (page - nErr == 0) {  // status
      snprintf(a, sizeof a, "Miong %02d:%02d %d/%d", now.hour(), now.minute(), feedsToday, MAX_PER_DAY);
      if (state == DISPENSING) snprintf(b, sizeof b, "Feeding %6.1fg", weight);
      else snprintf(b, sizeof b, "Mangkuk %6.1fg", weight);
    } else if (page - nErr == 1) {  // jadwal berikutnya
      int slot, inMin;
      nextSchedule(now.hour() * 60 + now.minute(), slot, inMin);
      snprintf(a, sizeof a, "Jadwal berikut");
      if (!cfg.nSched) snprintf(b, sizeof b, "belum diatur");
      else snprintf(b, sizeof b, "%02d:%02d dlm %dj%02dm", slot / 60, slot % 60, inMin / 60, inMin % 60);
    } else if (page - nErr == 2) {  // kuota & cooldown
      int cd = cooldownMin(now.unixtime());
      snprintf(a, sizeof a, "Sisa kuota: %d", MAX_PER_DAY - feedsToday);
      if (cd) snprintf(b, sizeof b, "Jeda: %d mnt", cd);
      else snprintf(b, sizeof b, "Jeda: siap");
#if USE_CLOUD
    } else if (page - nErr == 3) {  // cloud
      cloudLcd(a, b);
#endif
    } else {  // WiFi & suara
      if (!WIFI_SSID[0]) snprintf(a, sizeof a, "WiFi: mati");
      else if (WiFi.status() == WL_CONNECTED) snprintf(a, sizeof a, "WiFi: OK %ddBm", WiFi.RSSI());
      else snprintf(a, sizeof a, "WiFi: mencari..");
      int h = now.hour();
      if (!soundOk) snprintf(b, sizeof b, "Suara: ERROR");
      else if (h >= QUIET_FROM || h < QUIET_TO) snprintf(b, sizeof b, "Suara: tenang");
      else snprintf(b, sizeof b, "Suara: ok vol%d", VOLUME);
    }
  }
  lcd.setCursor(0, 0);
  lcd.printf("%-16s", a);
  lcd.setCursor(0, 1);
  lcd.printf("%-16s", b);
}

// ---------- Suara: dibangkitkan di task sendiri, loop() tidak pernah menunggu ----------
// Satu nada: sapuan frekuensi f0 -> f1 (Hz) selama ms. f0 = 0 berarti hening.
void beep(float f0, float f1, int ms) {
  const int CHUNK = 128;          // frame per tulis
  static int16_t buf[CHUNK * 2];  // stereo: kiri = kanan, supaya volume pasti penuh
  static float phase = 0;
  int total = SAMPLE_RATE * ms / 1000, fade = SAMPLE_RATE / 100;  // fade 10 ms: cegah bunyi "tek"
  float amp = 32767.0f * VOLUME / 100.0f;
  for (int i = 0; i < total;) {
    int n = min(CHUNK, total - i);
    for (int k = 0; k < n; k++, i++) {
      phase += 2 * PI * (f0 + (f1 - f0) * i / total) / SAMPLE_RATE;
      if (phase > 2 * PI) phase -= 2 * PI;
      float env = min(1.0f, min(i, total - i) / (float)fade);
      buf[2 * k] = buf[2 * k + 1] = f0 > 0 ? (int16_t)(sinf(phase) * amp * env) : 0;
    }
    i2s.write((uint8_t*)buf, n * 4);
  }
}

void soundTask(void*) {
  uint8_t t;
  for (;;) {
    if (xQueueReceive(soundQ, &t, portMAX_DELAY) != pdTRUE) continue;
    if (t == T_CALL) { beep(520, 950, 250); beep(950, 600, 350); }
    else if (t == T_HAPPY) { beep(880, 880, 120); beep(1320, 1320, 160); }
    else if (t == T_ALARM) { for (int i = 0; i < 3; i++) { beep(1000, 1000, 150); beep(0, 0, 100); } }
    beep(0, 0, 200);  // hening lebih panjang dari buffer DMA, supaya sisa nada tidak terulang
  }
}

// ---------- Logika ----------
void stamp() {
  DateTime n = rtc.now();
  Serial.printf("[%02d:%02d:%02d] ", n.hour(), n.minute(), n.second());
}

void play(Track t, const char* what) {
  int h = rtc.now().hour();
  bool quiet = t != T_ALARM && (h >= QUIET_FROM || h < QUIET_TO);  // alarm tetap bunyi
  stamp();
  Serial.printf("SUARA %s%s\n", what, quiet ? " (jam tenang, dilewati)" : "");
  if (t == T_CALL && !quiet) flash("Memanggil kucing", "miong~");
  if (soundOk && !quiet) {  // masuk antrean saja, tidak menunggu suara selesai
    uint8_t id = t;
    xQueueSend(soundQ, &id, 0);
  }
}

bool catRaw() {
  return digitalRead(PIN_CAT) == (CAT_ACTIVE_LOW ? LOW : HIGH);
}

// Kenapa tidak boleh makan sekarang? nullptr = boleh. Teks maks 16 karakter (tampil di LCD).
const char* blockReason(uint32_t nowUnix, bool ignoreCooldown, bool ignoreQuota) {
  if (!scaleOk()) return "load cell error";
  if (state == DISPENSING) return "lagi dispensing";
  if (state == JAMMED) return "macet, kirim r";
  if (weight >= EMPTY_BELOW) return "mangkuk berisi";
  if (!ignoreQuota && feedsToday >= MAX_PER_DAY) return "kuota habis";
  if (!ignoreCooldown && lastFeedUnix && nowUnix - lastFeedUnix < COOLDOWN_S) return "masih cooldown";
  return nullptr;
}

void saveCounters() {
  prefs.putUChar("feeds", feedsToday);
  prefs.putUChar("day", savedDay);
  prefs.putULong("last", lastFeedUnix);
}

bool tryFeed(const char* why, bool ignoreCooldown, bool ignoreQuota) {
  const char* r = blockReason(rtc.now().unixtime(), ignoreCooldown, ignoreQuota);
  stamp();
  if (r) {
    Serial.printf("skip %s: %s\n", why, r);
    flash("Tidak makan", r);
    return false;
  }
  strlcpy(feedWhy, why, sizeof feedWhy);
  startWeight = weight;
  target = weight + PORTION_G;
  gate.write(GATE_OPEN);
  state = DISPENSING;
  dispenseStartMs = millis();
  Serial.printf("FEED (%s), target %.1f g\n", why, target);
  char b[17];
  snprintf(b, sizeof b, "%s %.0fg", why, PORTION_G);
  flash("Feeding...", b);
  return true;
}

void feedAndCall(const char* why, bool ignoreCooldown, bool ignoreQuota) {
  if (!tryFeed(why, ignoreCooldown, ignoreQuota)) return;
  callsLeft = CALL_MAX - 1;
  nextCallMs = millis() + CALL_REPEAT_MS;
  play(T_CALL, "panggil");
}

void readWeight(uint32_t ms) {
  if (!scale.is_ready()) return;
  lastScaleMs = ms;
  weight = weight * 0.5 + scale.get_units(1) * 0.5;  // redam getaran kucing makan
}

// ---------- Cloud: Firebase Realtime Database lewat REST, di task sendiri ----------
// Alat tetap memutuskan sendiri (offline-first). Cloud hanya mengirim status/riwayat dan menerima
// pengaturan + perintah dari app. loop() tidak pernah menunggu jaringan. Aturan database: database.rules.json.
// Login anonim tanpa layar login; uid-nya dicetak di Serial saat boot.
// shortcut: TLS tanpa verifikasi sertifikat (setInsecure), pasang CA bundle kalau datanya jadi sensitif.
#if USE_CLOUD
const char* FB_API_KEY = "";  // Firebase console > Project settings > Web API Key
const char* FB_DB_URL = "";   // mis. https://xxxx-default-rtdb.asia-southeast1.firebasedatabase.app (tanpa / di akhir)

struct Ev { uint32_t unix; char src[10]; float target, actual; char res[10]; };
QueueHandle_t evQ = nullptr;
Cfg pendingCfg;
volatile bool pendingCfgReady = false;
volatile uint8_t cmdType = 0;  // 1 = feed, 2 = reset error
char cmdId[40], ackId[40], ackResult[24];
volatile bool ackReady = false;
volatile uint32_t lastSyncMs = 0;
volatile bool cloudOnline = false;
Preferences cp;  // refresh token disimpan supaya uid anonim tetap sama setelah reboot
String idToken;
uint32_t tokenExpMs = 0;
WiFiClientSecure sc;
HTTPClient hc;

void loadCfg() {
  Cfg c;
  if (prefs.getBytesLength("cfg") != sizeof c) return;
  prefs.getBytes("cfg", &c, sizeof c);
  clampCfg(c);
  cfg = c;
}

// Ambil nilai "key" dari JSON datar. shortcut: tanpa objek bersarang/escape, cukup untuk format yang dijaga rules.
bool jget(const String& j, const char* key, String& out) {
  String k = String("\"") + key + "\":";
  int i = j.indexOf(k);
  if (i < 0) return false;
  i += k.length();
  while (i < (int)j.length() && j[i] == ' ') i++;
  int e;
  if (j[i] == '"') {
    e = j.indexOf('"', i + 1);
    if (e < 0) return false;
    out = j.substring(i + 1, e);
  } else {
    e = i;
    while (e < (int)j.length() && j[e] != ',' && j[e] != '}') e++;
    out = j.substring(i, e);
  }
  return true;
}

void applyCfgJson(const String& o, Cfg& c) {
  String v;
  if (jget(o, "portionG", v)) c.portionG = v.toFloat();
  if (jget(o, "cooldownMin", v)) c.cooldownMin = v.toInt();
  if (jget(o, "maxPerDay", v)) c.maxPerDay = v.toInt();
  if (jget(o, "quietFrom", v)) c.quietFrom = v.toInt();
  if (jget(o, "quietTo", v)) c.quietTo = v.toInt();
  if (jget(o, "volume", v)) c.volume = v.toInt();
  if (jget(o, "schedule", v)) parseSched(v.c_str(), c);
  clampCfg(c);
}

String cfgJson(const Cfg& c) {
  char sch[32] = "";
  for (int i = 0; i < c.nSched; i++) {
    char t[8];
    snprintf(t, sizeof t, "%s%02d:%02d", i ? "," : "", c.sched[i] / 60, c.sched[i] % 60);
    strlcat(sch, t, sizeof sch);
  }
  char b[200];
  snprintf(b, sizeof b, "{\"portionG\":%.1f,\"cooldownMin\":%d,\"maxPerDay\":%d,\"quietFrom\":%d,\"quietTo\":%d,\"volume\":%d,\"schedule\":\"%s\"}",
           c.portionG, c.cooldownMin, c.maxPerDay, c.quietFrom, c.quietTo, c.volume, sch);
  return b;
}

String statusJson() {
  const char* st = state == IDLE ? "siap" : state == DISPENSING ? "dispensing" : "macet";
  unsigned long long last = rtcOk && lastFeedUnix > 1700000000UL ? (unsigned long long)lastFeedUnix * 1000ULL : 0;
  char b[330];
  snprintf(b, sizeof b,
           "{\"fw\":\"0.3\",\"state\":\"%s\",\"weightG\":%.1f,\"feedsToday\":%d,\"maxPerDay\":%d,\"lastFeedMs\":%llu,"
           "\"rssi\":%d,\"uptimeS\":%lu,\"scaleOk\":%s,\"rtcOk\":%s,\"soundOk\":%s,\"updatedAt\":{\".sv\":\"timestamp\"}}",
           st, weight, feedsToday, MAX_PER_DAY, last, WiFi.RSSI(), (unsigned long)(millis() / 1000),
           scaleOk() ? "true" : "false", rtcOk ? "true" : "false", soundOk ? "true" : "false");
  return b;
}

String evJson(const Ev& e) {
  char ts[48];
  if (e.unix > 1700000000UL) snprintf(ts, sizeof ts, "%llu", (unsigned long long)e.unix * 1000ULL);
  else snprintf(ts, sizeof ts, "{\".sv\":\"timestamp\"}");  // RTC tidak ada: pakai jam server
  char b[200];
  snprintf(b, sizeof b, "{\"tsMs\":%s,\"source\":\"%s\",\"targetG\":%.1f,\"actualG\":%.1f,\"result\":\"%s\"}", ts, e.src, e.target, e.actual, e.res);
  return b;
}

// Dipanggil dari loop(): antre satu kejadian makan untuk riwayat (tidak menunggu).
void evPush(const char* res) {
  if (!evQ) return;
  Ev e{};
  e.unix = rtcOk ? rtc.now().unixtime() : 0;
  strlcpy(e.src, feedWhy, sizeof e.src);
  e.target = target - startWeight;
  e.actual = weight - startWeight;
  strlcpy(e.res, res, sizeof e.res);
  xQueueSend(evQ, &e, 0);
}

int httpDo(const char* method, const String& url, const String& body, String& out, const char* ctype = "application/json") {
  if (!hc.begin(sc, url)) return -1;
  hc.setReuse(true);
  hc.setTimeout(8000);
  hc.addHeader("Content-Type", ctype);
  int code = hc.sendRequest(method, body);
  out = code > 0 ? hc.getString() : String();
  hc.end();
  return code;
}

bool setToken(const String& body, const char* idKey, const char* rtKey, const char* expKey, const char* uidKey) {
  String id, rt, ex, uid;
  if (!jget(body, idKey, id) || !jget(body, rtKey, rt) || !jget(body, expKey, ex)) return false;
  idToken = id;
  tokenExpMs = millis() + (uint32_t)ex.toInt() * 1000UL;
  cp.putString("rt", rt);
  if (jget(body, uidKey, uid)) { stamp(); Serial.printf("Cloud uid: %s\n", uid.c_str()); }
  return true;
}

bool authOk() {
  if (idToken.length() && (int32_t)(tokenExpMs - millis()) > 60000) return true;
  String out, rt = cp.getString("rt", "");
  int code;
  if (rt.length()) {
    code = httpDo("POST", String("https://securetoken.googleapis.com/v1/token?key=") + FB_API_KEY,
                  "grant_type=refresh_token&refresh_token=" + rt, out, "application/x-www-form-urlencoded");
    if (code == 200 && setToken(out, "id_token", "refresh_token", "expires_in", "user_id")) return true;
    if (code <= 0 || code >= 500) return false;  // jaringan bermasalah: jangan bikin uid baru
  }
  code = httpDo("POST", String("https://identitytoolkit.googleapis.com/v1/accounts:signUp?key=") + FB_API_KEY, "{\"returnSecureToken\":true}", out);
  if (code == 200 && setToken(out, "idToken", "refreshToken", "expiresIn", "localId")) return true;
  stamp();
  Serial.printf("Cloud login gagal: HTTP %d %s\n", code, out.substring(0, 100).c_str());  // 400 = API key salah / Anonymous belum diaktifkan
  return false;
}

String dbUrl(const char* path) { return String(FB_DB_URL) + path + ".json?auth=" + idToken; }

int dbDo(const char* method, const char* path, const String& body, String& out) {
  static int lastErr = 0;
  int code = httpDo(method, dbUrl(path), body, out);
  if (code == 401) idToken = "";  // token ditolak: minta lagi
  if (code != 200 && code != lastErr) {  // cetak sekali per jenis error: 401/403 = rules, 404 = FB_DB_URL salah
    stamp();
    Serial.printf("Cloud %s %s -> HTTP %d %s\n", method, path, code, out.substring(0, 80).c_str());
  }
  lastErr = code == 200 ? 0 : code;
  return code;
}

void cloudTask(void*) {
  uint32_t tCmd = 0, tCfg = 0, tStat = 0;
  bool cmdSeen = false, cfgSeen = false;
  String lastCmd, o;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(500));
    if (WiFi.status() != WL_CONNECTED || !authOk()) {
      cloudOnline = false;
      vTaskDelay(pdMS_TO_TICKS(5000));
      continue;
    }
    uint32_t ms = millis();
    bool ok = true;

    Ev e;
    while (xQueuePeek(evQ, &e, 0) == pdTRUE) {  // riwayat: hapus dari antrean hanya kalau terkirim
      if (dbDo("POST", "/miong/history", evJson(e), o) != 200) { ok = false; break; }
      xQueueReceive(evQ, &e, 0);
    }
    if (ackReady) {
      char b[100];
      snprintf(b, sizeof b, "{\"id\":\"%s\",\"result\":\"%s\"}", ackId, ackResult);
      if (dbDo("PUT", "/miong/ack", b, o) == 200) ackReady = false;
      else ok = false;
    }
    if (ms - tCmd >= 4000) {
      tCmd = ms;
      if (dbDo("GET", "/miong/command", "", o) == 200) {
        String id, type;
        if (jget(o, "id", id)) {
          // Perintah lama sebelum boot tidak dijalankan ulang: id pertama hanya dicatat.
          if (cmdSeen && id != lastCmd && jget(o, "type", type)) {
            strlcpy(cmdId, id.c_str(), sizeof cmdId);
            cmdType = type == "feed" ? 1 : type == "reset" ? 2 : 0;
          }
          lastCmd = id;
        }
        cmdSeen = true;
      } else ok = false;
    }
    if (ms - tCfg >= 20000 || !cfgSeen) {
      tCfg = ms;
      if (dbDo("GET", "/miong/config", "", o) == 200) {
        cfgSeen = true;
        if (o == "null") {
          dbDo("PUT", "/miong/config", cfgJson(cfg), o);  // database masih kosong: isi dengan nilai alat
        } else {
          Cfg c = cfg;
          applyCfgJson(o, c);
          if (memcmp(&c, &cfg, sizeof c) != 0) {
            pendingCfg = c;
            __sync_synchronize();
            pendingCfgReady = true;
          }
        }
      } else ok = false;
    }
    if (ms - tStat >= 10000) {
      tStat = ms;
      if (dbDo("PUT", "/miong/status", statusJson(), o) != 200) ok = false;
    }
    cloudOnline = ok;
    if (ok) lastSyncMs = millis();
    else vTaskDelay(pdMS_TO_TICKS(3000));
  }
}

// Dipanggil dari loop(): terapkan pengaturan dan perintah yang datang dari app.
void cloudLoop(const DateTime& now) {
  if (pendingCfgReady && state == IDLE) {  // jangan ubah porsi di tengah dispensing
    __sync_synchronize();
    cfg = pendingCfg;
    pendingCfgReady = false;
    prefs.putBytes("cfg", &cfg, sizeof cfg);
    stamp();
    Serial.println("pengaturan dari app diterapkan");
    flash("Pengaturan baru", "dari app");
  }
  uint8_t t = cmdType;
  if (!t) return;
  cmdType = 0;
  strlcpy(ackId, cmdId, sizeof ackId);
  stamp();
  if (t == 1) {  // feed dari jauh: abaikan cooldown, tetap patuh kuota harian
    const char* r = blockReason(now.unixtime(), true, false);
    strlcpy(ackResult, r ? r : "dimulai", sizeof ackResult);
    Serial.printf("perintah app: feed -> %s\n", ackResult);
    if (!r) feedAndCall("app", true, false);
  } else {
    bool jam = state == JAMMED;
    if (jam) state = IDLE;
    strlcpy(ackResult, jam ? "ok" : "tidak macet", sizeof ackResult);
    Serial.printf("perintah app: reset -> %s\n", ackResult);
  }
  ackReady = true;
}

void cloudLcd(char* a, char* b) {
  if (!FB_API_KEY[0]) { snprintf(a, 17, "Cloud: mati"); snprintf(b, 17, "isi FB_API_KEY"); return; }
  snprintf(a, 17, "%s", cloudOnline ? "Cloud: terhubung" : "Cloud: offline");
  if (lastSyncMs) snprintf(b, 17, "Sync %lus lalu", (unsigned long)((millis() - lastSyncMs) / 1000));
  else snprintf(b, 17, "belum sinkron");
}

void cloudStart() {
  if (!FB_API_KEY[0] || !FB_DB_URL[0] || !WIFI_SSID[0]) {
    Serial.println("Cloud mati: isi WIFI_SSID, FB_API_KEY, FB_DB_URL");
    return;
  }
  cp.begin("miongcloud");
  sc.setInsecure();
  evQ = xQueueCreate(8, sizeof(Ev));
  xTaskCreatePinnedToCore(cloudTask, "cloud", 10240, nullptr, 1, nullptr, 0);
}
#else
inline void evPush(const char*) {}
#endif

void setup() {
  Serial.begin(115200);
  pinMode(PIN_CAT, CAT_ACTIVE_LOW ? INPUT_PULLUP : INPUT);
  pinMode(PIN_LED, OUTPUT);
  ESP32PWM::allocateTimer(0);
  gate.setPeriodHertz(50);
  gate.attach(PIN_SERVO, 500, 2500);
  gate.write(GATE_CLOSED);

  Wire.begin(PIN_SDA, PIN_SCL);
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Miong v0.3");
  lcd.setCursor(0, 1);
  lcd.print("memulai...");
  lastActivityMs = millis();

  rtcOk = rtc.begin();
  if (!rtcOk) Serial.println("RTC tidak ketemu, cek kabel I2C");
#if USE_DS3231
  else if (rtc.lostPower()) rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
#else
  else if (!rtc.isrunning()) rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
#endif

  scale.begin(PIN_HX_DT, PIN_HX_SCK);
  scale.set_scale(CAL);
  lastScaleMs = millis();
  prefs.begin("miong");
#if USE_CLOUD
  loadCfg();
#endif
  // Offset disimpan supaya reboot saat mangkuk berisi tidak merusak timbangan.
  if (prefs.isKey("offset")) scale.set_offset(prefs.getLong("offset"));
  else if (scale.wait_ready_timeout(1000)) {  // boot pertama: mangkuk harus kosong
    scale.tare();
    prefs.putLong("offset", scale.get_offset());
  }

  // Counter disimpan: kucing tidak dapat kuota baru hanya karena listrik mati.
  feedsToday = prefs.getUChar("feeds", 0);
  savedDay = prefs.getUChar("day", 0);
  lastFeedUnix = prefs.getULong("last", 0);

  i2s.setPins(PIN_I2S_BCLK, PIN_I2S_LRC, PIN_I2S_DIN);
  soundOk = i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  if (soundOk) {
    soundQ = xQueueCreate(2, sizeof(uint8_t));
    xTaskCreatePinnedToCore(soundTask, "sound", 4096, nullptr, 1, nullptr, 0);
  } else Serial.println("I2S gagal dimulai, suara mati");

  if (WIFI_SSID[0]) {  // non-blocking: koneksi jalan di belakang, jadwal tidak menunggu
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }

#if USE_CLOUD
  cloudStart();
#endif
  stamp();
  Serial.println("Miong siap. Perintah: f r t s");
}

void loop() {
  uint32_t ms = millis();
  DateTime now = rtc.now();
  readWeight(ms);

  if (rtcOk && now.day() != savedDay) {  // ganti hari: reset kuota
    savedDay = now.day();
    feedsToday = 0;
    saveCounters();
  }

  // Sensor kucing: harus terhalang >= 300 ms supaya ekor/bayangan tidak memicu.
  static bool lastCat = false;
  if (catRaw() != lastCat) {  // diagnosis: lihat apakah polaritas sensor benar
    lastCat = catRaw();
    stamp();
    Serial.println(lastCat ? "IR: terhalang" : "IR: bebas");
  }
  if (catRaw()) {
    if (!catSinceMs) catSinceMs = ms ? ms : 1;
    if (!catHandled && ms - catSinceMs >= CAT_DEBOUNCE_MS) {
      catHandled = true;  // satu kali per kedatangan, bukan tiap loop
      stamp();
      Serial.println("kucing terdeteksi");
      wake();
      callsLeft = 0;  // kucing sudah datang, berhenti memanggil
      if (tryFeed("kucing", false, false)) play(T_HAPPY, "senang");
    }
  } else {
    catSinceMs = 0;
    catHandled = false;
  }

  // Jadwal: abaikan cooldown, tetap patuh kuota & mangkuk kosong.
  int nowMin = now.hour() * 60 + now.minute();
  if (rtcOk && nowMin != lastMinute) {
    lastMinute = nowMin;
    for (int i = 0; i < cfg.nSched; i++)
      if (cfg.sched[i] == nowMin) feedAndCall("jadwal", true, false);
  }

  if (state == DISPENSING) {
    if (weight >= target - IN_FLIGHT_G) {
      gate.write(GATE_CLOSED);
      state = IDLE;
      feedsToday++;
      lastFeedUnix = now.unixtime();
      saveCounters();
      stamp();
      Serial.printf("selesai, +%.1f g (%d/%d hari ini)\n", weight - startWeight, feedsToday, MAX_PER_DAY);
      char a[17], b[17];
      snprintf(a, sizeof a, "Selesai +%.1fg", weight - startWeight);
      snprintf(b, sizeof b, "%d/%d hari ini", feedsToday, MAX_PER_DAY);
      flash(a, b);
      settleAtMs = ms + 3000;
    } else if (ms - dispenseStartMs > DISPENSE_TIMEOUT_MS) {
      gate.write(GATE_CLOSED);
      state = JAMMED;
      stamp();
      Serial.println("ERROR: makanan tidak turun (macet / hopper kosong)");
      callsLeft = 0;
      evPush("macet");
      play(T_ALARM, "alarm");
    }
  }

  if (settleAtMs && (int32_t)(ms - settleAtMs) >= 0) {  // 3 detik setelah gate tutup: berat sudah stabil
    settleAtMs = 0;
    stamp();
    Serial.printf("porsi aktual %.1f g (target %.0f g)\n", weight - startWeight, PORTION_G);
    evPush("ok");
  }

#if USE_CLOUD
  cloudLoop(now);
#endif

  if (Serial.available()) {
    char c = Serial.read();
    wake();
    if (c == 'f') feedAndCall("manual", true, true);
    if (c == 'r' && state == JAMMED) {
      state = IDLE;
      stamp();
      Serial.println("error di-reset");
    }
    if (c == 't' && state == IDLE) {
      scale.tare();
      prefs.putLong("offset", scale.get_offset());
      stamp();
      Serial.println("tare disimpan");
    }
    if (c == 's') {
      stamp();
      const char* r = blockReason(now.unixtime(), false, false);
      Serial.printf("berat %.1f g, makan %d/%d, state %d, boleh makan: %s\n", weight, feedsToday, MAX_PER_DAY, state, r ? r : "ya");
    }
  }

  // Panggil ulang sampai kucing datang (atau CALL_MAX habis)
  if (callsLeft && (int32_t)(ms - nextCallMs) >= 0) {
    callsLeft--;
    nextCallMs += CALL_REPEAT_MS;
    play(T_CALL, "panggil ulang");
  }

  // LED: nyala = siap, kedip cepat = dispensing, kedip lambat = error
  bool led = state == IDLE ? true : state == DISPENSING ? (ms / 100) % 2 : (ms / 500) % 2;
  digitalWrite(PIN_LED, led);

  static uint32_t lcdMs = 0;
  if (ms - lcdMs > 500) {
    lcdMs = ms;
    drawLcd(now, ms);
  }

  // shortcut: belum ada Firebase. Tambahkan di sini: push event & baca perintah app
  // secara non-blocking; keputusan makan tetap di atas, jangan tunggu cloud.
}
