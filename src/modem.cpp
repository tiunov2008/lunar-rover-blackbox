// =====================================================================
//  modem.cpp — Wi-Fi-часть чёрного ящика на ESP32 (DevKit V1)
//
//  1. Смена пишется во флеш (LittleFS) по ходу езды: сырые показания датчика
//     50 Гц (lib/blackbox/rawlog.h) — файл /s/smena_NNN.raw. Пишет отдельная задача
//     на ядре 0 из кольца в ОЗУ, поэтому запись во флеш не тормозит цикл датчика.
//     Когда смена закрыта (кнопка, команда e или опрокидывание), рядом ложится журнал
//     платы /s/smena_NNN.csv: CFG, TH, H, E, S без отсчётов (что плата насчитала сама).
//     Графики, маршрут и высоту ноутбук пересчитывает из .raw тем же кодом (tools/replay).
//     Хранятся последние MAX_SHIFTS смен, старые удаляются (и раньше, если флеш кончается).
//  2. ESP32 поднимает свою точку Wi-Fi (без интернета) и отдаёт смены тем же
//     API, что tools/serve.py на ноутбуке:
//        GET /shifts         [{"id","name","size","mtime"}], новые сверху
//        GET /shift?id=NAME  журнал платы (text/csv, без отсчётов)
//        GET /raw?id=NAME    сырая запись смены (application/octet-stream)
//     плюс /status (состояние) и /cmd?c=e|n (закрыть смену / начать новую).
//  3. Живой режим: GET /live?s=<сессия>&t=<t_ms>  — что нового с прошлого запроса,
//     строками той же выгрузки (страница опрашивает 4 раза в секунду):
//        L,<сессия>,<ended 0/1>,<балл>,<t_ms последнего отсчёта>
//        CFG, TH   — если сессия у страницы другая (новая смена или первый запрос)
//        D,...     — отсчёты 10 Гц с t > t_ms (в памяти последние LIVE_N, ~6 с)
//        E,...     — новые и ещё идущие нарушения (номер тот же, страница заменяет)
//        S,...     — когда смена закрыта
//     На всех ответах Access-Control-Allow-Origin: * — страница открыта на
//     ноутбуке (http://localhost:8000) и ходит к 192.168.4.1 кросс-доменно.
//  Сама веб-страница живёт на ноутбуке (web/), ESP32 отдаёт только данные.
//
//  Часов у ESP32 нет, поэтому смены называются по номеру, а mtime в списке —
//  это номер смены (растёт), а не время.
// =====================================================================
#ifdef ARDUINO_ARCH_ESP32

#include <Arduino.h>
#include <FS.h>
#include <LittleFS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <DNSServer.h>
#include "rc_proto.h"
// WebSocket для пульта с телефона — библиотека links2004/WebSockets (lib_deps). Где её нет
// (папка для wokwi.com), телефон ездит через запасной HTTP /drive.
#if __has_include(<WebSocketsServer.h>)
#include <WebSocketsServer.h>
#define PHONE_WS 1
#else
#define PHONE_WS 0
#endif
#include "blackbox.h"
#include "rawlog.h"
#include "phone_page.h"

// ---------- Настройки ----------
// WIFI_ENABLE 0 (в config.h или build_flags) — ящик без Wi-Fi: смены всё равно
// сохраняются во флеш, забирать их по USB (команда d или f — последняя из флеша).
#ifndef WIFI_ENABLE
#define WIFI_ENABLE 1
#endif
static const char* AP_SSID = "LunarRover";   // имя точки Wi-Fi
static const char* AP_PASS = "moon2026";     // пароль (WPA2: не короче 8 символов)
static const int MAX_SHIFTS = 10;            // сколько смен хранить во флеше

static const char* DIR = "/s";
static const char* TMP = "/dump.tmp";
static const char* SEQ = "/seq.txt";         // номер последней сохранённой смены

void boxCommand(char c);                     // из main.cpp: 'e' — закрыть смену, 'n' — новая
void driveWeb(int8_t thr, int8_t steer, uint8_t flags);   // из drive.cpp: команда с телефона, путь пульта
extern BlackBox box;

static WebServer web(80);
#if PHONE_WS
static WebSocketsServer ws(81);              // пульт с телефона: команды d,газ,руль,быстро и c,e|n
#endif

// ---------- Живой режим: кольцо последних отсчётов ----------
static const int LIVE_N = 64;                // 6,4 с при 10 Гц: хватит, даже если страница отстала
struct LiveRec { uint32_t t; float roll, pitch, acc, jerk, yaw, dist; int8_t dir; float x, y, z, v; };
static LiveRec live[LIVE_N];
static int liveHead = 0, liveCount = 0;
static uint32_t liveSess = 0, liveLastT = 0;
static const BlackBox* liveBox = nullptr;
static bool fsOk = false;
// Captive portal: любой адрес в сети ровера ведёт на 192.168.4.1, поэтому телефон сам открывает
// пульт при подключении к LunarRover (окно «Вход в сеть» на Android и iPhone, уведомление в Windows)
static DNSServer dns;
static String lastEvent = "смен ещё не было";

// ---------- Сырая запись смены: кольцо в ОЗУ → задача → файл ----------
static const size_t RAW_RING = 8192;          // 10 с при 800 байт/с: хватит, пока флеш стирает блок
static const size_t RAW_MIN_FREE = 64 * 1024; // меньше свободного — удаляем старые смены, потом перестаём писать
static uint8_t rawRing[RAW_RING];
static volatile size_t rawHead = 0, rawTail = 0;   // пишет loop() (head), читает задача (tail)
static volatile bool rawOpen = false;              // файл открыт, задача сливает кольцо
static volatile bool rawFlushReq = false;          // loop() ждёт, пока кольцо опустеет
static volatile uint32_t rawLost = 0;              // байт не влезло в кольцо (флеш не успел)
static volatile bool rawFull = false;              // флеш кончился — запись остановлена
static File rawFile;
static uint32_t rawNo = 0;                         // номер смены, которая пишется
static SemaphoreHandle_t rawMux = nullptr;         // файл: задача ↔ loop()

// ---------- Файлы ----------
static uint32_t readSeq() {
  File f = LittleFS.open(SEQ, "r");
  if (!f) return 0;
  uint32_t v = (uint32_t)f.readString().toInt();
  f.close();
  return v;
}

static void writeSeq(uint32_t v) {
  File f = LittleFS.open(SEQ, "w");
  if (f) { f.print(v); f.close(); }
}

// "smena_007.csv" → 7; чужое имя → 0 (заодно защита от путей вида ../)
static uint32_t shiftNo(const String& name) {
  if (!name.startsWith("smena_") || !name.endsWith(".csv")) return 0;
  String d = name.substring(6, name.length() - 4);
  if (d.isEmpty() || d.length() > 6) return 0;
  for (char c : d) if (c < '0' || c > '9') return 0;
  return (uint32_t)d.toInt();
}

static String shiftFile(uint32_t no) {
  char b[24];
  snprintf(b, sizeof b, "smena_%03lu.csv", (unsigned long)no);
  return String(b);
}

static String shiftPath(uint32_t no) { return String(DIR) + "/" + shiftFile(no); }
static String rawPath(uint32_t no) {
  char b[32];
  snprintf(b, sizeof b, "%s/smena_%03lu.raw", DIR, (unsigned long)no);
  return String(b);
}
static void removeShift(uint32_t no) { LittleFS.remove(shiftPath(no)); LittleFS.remove(rawPath(no)); }

// Номера сохранённых смен по возрастанию
static int listShifts(uint32_t* nos, int cap) {
  int n = 0;
  File dir = LittleFS.open(DIR);
  if (!dir) return 0;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    uint32_t no = shiftNo(String(f.name()));
    f.close();
    if (no && n < cap) nos[n++] = no;
  }
  dir.close();
  for (int i = 1; i < n; i++)                // вставками: файлов не больше десятка
    for (int j = i; j > 0 && nos[j - 1] > nos[j]; j--) { uint32_t t = nos[j]; nos[j] = nos[j - 1]; nos[j - 1] = t; }
  return n;
}

static void pruneShifts() {
  uint32_t nos[64];
  int n = listShifts(nos, 64);
  for (int i = 0; i + MAX_SHIFTS < n; i++) removeShift(nos[i]);
}


// ---------- Сырая запись ----------
static size_t rawUsed() { return (rawHead - rawTail + RAW_RING) % RAW_RING; }

// Задача на ядре 0: сливает кольцо в файл кусками (флеш пишет страницами, стирание блока ~40 мс)
static void rawTask(void*) {
  static uint8_t chunk[1024];
  for (;;) {
    size_t used = rawUsed();
    if (rawOpen && used && (used >= sizeof chunk / 2 || rawFlushReq)) {
      size_t n = used < sizeof chunk ? used : sizeof chunk;
      size_t t = rawTail;
      for (size_t i = 0; i < n; i++) chunk[i] = rawRing[(t + i) % RAW_RING];
      xSemaphoreTake(rawMux, portMAX_DELAY);
      size_t w = rawFile ? rawFile.write(chunk, n) : 0;
      xSemaphoreGive(rawMux);
      if (w != n) rawFull = true;              // места нет — дальше не пишем, журнал платы всё равно сохранится
      rawTail = (t + n) % RAW_RING;
      continue;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

static void rawPush(const void* p, size_t n) {
  if (!rawOpen || rawFull) return;
  if (RAW_RING - 1 - rawUsed() < n) { rawLost += n; return; }
  const uint8_t* b = (const uint8_t*)p;
  size_t h = rawHead;
  for (size_t i = 0; i < n; i++) rawRing[(h + i) % RAW_RING] = b[i];
  rawHead = (h + n) % RAW_RING;
}

// дождаться, пока задача сольёт кольцо, и закрыть файл
static void rawClose() {
  if (!rawOpen) return;
  rawFlushReq = true;
  uint32_t t0 = millis();
  while (rawUsed() && !rawFull && millis() - t0 < 3000) delay(5);
  xSemaphoreTake(rawMux, portMAX_DELAY);
  rawOpen = false;
  if (rawFile) rawFile.close();
  xSemaphoreGive(rawMux);
  rawFlushReq = false;
  rawHead = rawTail = 0;
}

// ---------- Вызывается из main.cpp: смена началась (после калибровки) ----------
void modemShiftStart(const RawHeader& h) {
  rawClose();                                  // прошлая незакрытая смена (кнопка «Новая» без «Завершить»)
  if (!fsOk) return;
  rawNo = readSeq() + 1;
  removeShift(rawNo);                          // хвост брошенной смены с тем же номером
  // место: старые смены уходят раньше MAX_SHIFTS, если флеш почти полон
  uint32_t nos[64];
  int n = listShifts(nos, 64);
  for (int i = 0; i < n && LittleFS.totalBytes() - LittleFS.usedBytes() < RAW_MIN_FREE * 4; i++) removeShift(nos[i]);
  rawFile = LittleFS.open(rawPath(rawNo), "w");
  if (!rawFile) { lastEvent = "не открыть файл сырой записи"; Serial.println("[wifi] " + lastEvent); return; }
  rawLost = 0; rawFull = false; rawHead = rawTail = 0;
  rawOpen = true;
  rawPush(&h, sizeof h);
}

// ---------- Вызывается из main.cpp на каждом отсчёте (50 Гц) ----------
void modemRaw(const RawRec& r) { rawPush(&r, sizeof r); }

// Out, который пишет текст в файл
struct FileOut : Out {
  File f;
  size_t bytes = 0;
  void str(const char* s) override {
    size_t n = strlen(s);
    bytes += f.write((const uint8_t*)s, n);
  }
};

// ---------- Вызывается из main.cpp, когда смена закрыта ----------
void modemShiftEnded(const BlackBox& box, uint32_t endT_ms) {
  if (!fsOk) { lastEvent = "флеш недоступен, смена не сохранена"; return; }
  uint32_t t0 = millis();
  bool hadRaw = rawOpen;
  if (hadRaw) {
    RawRec e{};
    e.dms = LRR_END;
    e.raw[0] = (int16_t)(endT_ms & 0xFFFF);
    e.raw[1] = (int16_t)(endT_ms >> 16);
    rawFull = false;                           // метку конца пишем, даже если отсчёты обрезаны
    rawPush(&e, sizeof e);
  }
  size_t rawBytes = 0;
  if (hadRaw) { xSemaphoreTake(rawMux, portMAX_DELAY); rawBytes = rawFile ? rawFile.size() : 0; xSemaphoreGive(rawMux); }
  rawClose();
  uint32_t no = hadRaw ? rawNo : readSeq() + 1;
  if (hadRaw) { File f = LittleFS.open(rawPath(no), "r"); rawBytes = f ? f.size() : 0; if (f) f.close(); }

  FileOut out;
  out.f = LittleFS.open(TMP, "w");
  if (!out.f) { lastEvent = "не открыть файл во флеше"; Serial.println("[wifi] " + lastEvent); return; }
  rawPrintMeta(out, box, endT_ms);
  out.f.close();
  if (!LittleFS.rename(TMP, shiftPath(no))) {
    LittleFS.remove(TMP);
    lastEvent = "не удалось сохранить смену (мало места?)";
    Serial.println("[wifi] " + lastEvent);
    return;
  }
  writeSeq(no);
  pruneShifts();
  lastEvent = "сохранена " + shiftFile(no) + " (сырая запись " + String(rawBytes / 1024) + " КБ)";
  if (rawLost) lastEvent += ", потеряно " + String(rawLost / sizeof(RawRec)) + " отсчётов";
  if (rawFull) lastEvent += ", флеш кончился — запись обрезана";
  Serial.printf("[wifi] %s во флеш за %lu мс\r\n", lastEvent.c_str(), (unsigned long)(millis() - t0));
}

// ---------- Вызывается из main.cpp на каждом отсчёте ----------
void modemSample(const BlackBox& box, const Sample& s) {
  if (!liveBox || s.t_ms < liveLastT || liveCount == 0) { liveSess++; liveCount = 0; liveHead = 0; }  // новая смена
  liveBox = &box;
  if (liveCount && s.t_ms - liveLastT < 100) return;   // датчик чаще, странице хватит 10 Гц
  liveLastT = s.t_ms;
  live[liveHead] = { s.t_ms, s.roll, s.pitch, s.acc, s.jerk, s.yaw, s.dist_mm, s.dir, s.x, s.y, s.z, s.v };
  liveHead = (liveHead + 1) % LIVE_N;
  if (liveCount < LIVE_N) liveCount++;
}

// Out, который копит текст в String (для строк CFG/TH/E/S)
struct StrOut : Out {
  String s;
  void str(const char* p) override { s += p; }
};

// ---------- Веб-API ----------
static void cors() {
  web.sendHeader("Access-Control-Allow-Origin", "*");
  web.sendHeader("Cache-Control", "no-store");
}

static void sendJson(int code, const String& j) {
  cors();
  web.send(code, "application/json; charset=utf-8", j);
}

static String jsonEsc(const String& s) {
  String o;
  for (char c : s) { if (c == '"' || c == '\\') o += '\\'; o += c; }
  return o;
}

static void handleShifts() {
  uint32_t nos[64];
  int n = listShifts(nos, 64);
  String j = "[";
  for (int i = n - 1; i >= 0; i--) {         // новые сверху
    String name = shiftFile(nos[i]);
    File f = LittleFS.open(shiftPath(nos[i]), "r");
    size_t size = f ? f.size() : 0;
    if (f) f.close();
    if (j.length() > 1) j += ',';
    j += "{\"id\":\"" + name + "\",\"name\":\"" + name + "\",\"size\":" + String(size) +
         ",\"mtime\":" + String(nos[i]) + "}";
  }
  sendJson(200, j + "]");
}

static void handleRaw() {
  uint32_t no = shiftNo(web.arg("id"));
  File f = no ? LittleFS.open(rawPath(no), "r") : File();
  if (!f) { sendJson(404, "{\"error\":\"нет сырой записи этой смены\"}"); return; }
  cors();
  web.streamFile(f, "application/octet-stream");
  f.close();
}

static void handleShift() {
  uint32_t no = shiftNo(web.arg("id"));
  File f = no ? LittleFS.open(shiftPath(no), "r") : File();
  if (!f) { sendJson(404, "{\"error\":\"нет такой смены\"}"); return; }
  cors();
  web.streamFile(f, "text/csv; charset=utf-8");
  f.close();
}

static void handleStatus() {
  uint32_t nos[64];
  int n = listShifts(nos, 64);
  sendJson(200, "{\"uptime_s\":" + String(millis() / 1000) +
                ",\"shifts\":" + String(n) +
                ",\"flash_used\":" + String(fsOk ? LittleFS.usedBytes() : 0) +
                ",\"flash_total\":" + String(fsOk ? LittleFS.totalBytes() : 0) +
                ",\"last\":\"" + jsonEsc(lastEvent) + "\"}");
}

// /cmd?c=e — закрыть смену, /cmd?c=n — новая смена (калибровка 1 с: ровер должен стоять)
static void handleCmd() {
  String c = web.arg("c");
  if (c != "e" && c != "n") { sendJson(400, "{\"error\":\"c=e или c=n\"}"); return; }
  sendJson(200, "{\"ok\":true}");            // ответ до команды: новая смена занимает ~1 с
  boxCommand(c[0]);
}

// /live?s=<сессия>&t=<t_ms>: см. п. 3 в шапке файла
static void handleLive() {
  StrOut o;
  if (!liveBox) { cors(); web.send(200, "text/plain; charset=utf-8", "L,0,0,0,0\r\n"); return; }
  const BlackBox& box = *liveBox;
  bool fresh = (uint32_t)web.arg("s").toInt() != liveSess;
  long since = fresh ? -1 : web.arg("t").toInt();
  o.s.reserve(fresh ? 4096 : 512);
  o.str("L,"); o.num((long)liveSess); o.str(","); o.num(box.ended()); o.str(",");
  o.num(box.score()); o.str(","); o.num((long)liveLastT); o.str("\r\n");
  if (fresh) box.printConfigCsv(o);
  int first = (liveHead - liveCount + LIVE_N) % LIVE_N;
  for (int k = 0; k < liveCount; k++) {
    const LiveRec& r = live[(first + k) % LIVE_N];
    if ((long)r.t <= since) continue;
    o.str("D,"); o.num((long)r.t);
    o.str(","); o.fix(r.roll, 1);  o.str(","); o.fix(r.pitch, 1);
    o.str(","); o.fix(r.acc, 2);   o.str(","); o.fix(r.jerk, 1);
    o.str(","); o.num(lroundf(r.yaw)); o.str(","); o.num(lroundf(r.dist));
    o.str(","); o.num(r.dir);
    o.str(","); o.num(lroundf(r.x * 1000)); o.str(","); o.num(lroundf(r.y * 1000));   // положение, мм
    o.str(","); o.num(lroundf(r.z * 1000)); o.str(","); o.num(lroundf(r.v * 1000));   // высота, мм; скорость, мм/с
    o.str("\r\n");
  }
  // нарушения: при первом запросе все, дальше начатые после since или ещё идущие (штраф растёт)
  for (int i = 0; i < box.eventCount(); i++) {
    const Event& e = box.event(i);
    if (fresh || (long)(e.t_ms + e.dur_ms) + 3000 > since) box.printEventCsv(o, i);
  }
  if (box.ended()) box.printSummaryCsv(o);
  cors();
  web.send(200, "text/plain; charset=utf-8", o.s);
}

// ---------- Пульт с телефона ----------
// Страница на «/» (web/phone/index.html, зашита в src/phone_page.h). Команды идут по WebSocket
// (порт 81) или запасным GET /drive?t=&s=&f=. Обе дороги ведут в driveWeb() — туда же, куда
// пакеты радиопульта ESP-NOW, поэтому ехать, останавливаться по тайм-ауту и писаться в чёрный
// ящик всё будет одинаково. Если работают и пульт, и телефон, побеждает последняя команда.
static String phoneStatus() {
  return "s," + String(box.score()) + "," + String((int)box.alert()) + "," + String(box.ended() ? 1 : 0);
}

static int clampPct(long v) { return v > 100 ? 100 : v < -100 ? -100 : (int)v; }

// "d,газ,руль,быстро" (−100…100) или "c,e" / "c,n"
static void phoneCommand(const char* p) {
  if (p[0] == 'd' && p[1] == ',') {
    char* e;
    long t = strtol(p + 2, &e, 10);
    long s = *e == ',' ? strtol(e + 1, &e, 10) : 0;
    long f = *e == ',' ? strtol(e + 1, &e, 10) : 0;
    driveWeb((int8_t)clampPct(t), (int8_t)clampPct(s), f ? RC_FAST : 0);
  } else if (p[0] == 'c' && p[1] == ',' && (p[2] == 'e' || p[2] == 'n')) {
    boxCommand(p[2]);
  }
}

#if PHONE_WS
static void onWs(uint8_t num, WStype_t type, uint8_t* payload, size_t len) {
  if (type == WStype_TEXT && len < 40) {
    char b[40];
    memcpy(b, payload, len);
    b[len] = 0;
    phoneCommand(b);
  } else if (type == WStype_CONNECTED) {
    String st = phoneStatus();
    ws.sendTXT(num, st);
  }
}
#endif

static void handlePhone() {
  web.sendHeader("Cache-Control", "no-store");
  web.send_P(200, "text/html; charset=utf-8", PHONE_PAGE);
}

// /drive?t=&s=&f= — то же, что WebSocket, для телефонов, где он не подключился; без t — только состояние
static void handleDrive() {
  if (web.hasArg("t")) {
    String c = "d," + web.arg("t") + "," + web.arg("s") + "," + web.arg("f");
    phoneCommand(c.c_str());
  }
  cors();
  web.send(200, "text/plain; charset=utf-8", phoneStatus());
}

// Список смен: короткая страница, чтобы с телефона проверить модем и скачать CSV
static void handleRoot() {
  uint32_t nos[64];
  int n = listShifts(nos, 64);
  String h = "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>"
             "<title>Лунный ровер</title>"
             "<style>body{font:16px system-ui;background:#18191b;color:#eee;margin:16px}"
             "a{color:#ff4a1f}li{margin:8px 0}</style>"
             "<h2>Чёрный ящик ровера</h2><p>" + lastEvent + "</p><p>Смены во флеше:</p><ul>";
  for (int i = n - 1; i >= 0; i--) {
    String name = shiftFile(nos[i]);
    h += "<li><a href='/shift?id=" + name + "' download='" + name + "'>" + name + "</a></li>";
  }
  if (!n) h += "<li>пока нет</li>";
  h += "</ul><p>Разбор смены — веб-страница на ноутбуке, источник «ESP32 по Wi-Fi».</p>";
  web.send(200, "text/html; charset=utf-8", h);
}

// Out поверх Print (Serial)
struct PrintOut : Out {
  Print& p;
  explicit PrintOut(Print& pr) : p(pr) {}
  void str(const char* s) override { p.print(s); }
};

// Последняя сохранённая смена — в USB: RAW,BEGIN,<имя>,<байт>, журнал платы (DUMP,BEGIN…DUMP,END),
// сырая запись строками R,<base64>, RAW,END. Мост tools/wokwi_dump.py собирает это в файл
// и пересчитывает смену (tools/replay). false — во флеше пусто.
bool modemDumpSaved(Print& p) {
  uint32_t nos[64];
  int n = fsOk ? listShifts(nos, 64) : 0;
  if (!n) return false;
  uint32_t no = nos[n - 1];
  File m = LittleFS.open(shiftPath(no), "r");
  if (!m) return false;
  File r = LittleFS.open(rawPath(no), "r");
  PrintOut o(p);
  o.str("RAW,BEGIN,"); o.str(shiftFile(no).c_str()); o.str(","); o.num(r ? (long)r.size() : 0L); o.str("\r\n");
  uint8_t b[96];
  while (size_t k = m.read(b, sizeof b)) p.write(b, k);
  m.close();
  if (r) {
    while (int k = r.read(b, sizeof b)) rawPrintB64(o, b, k);
    r.close();
  }
  o.str("RAW,END\r\n");
  return true;
}

// ---------- Вызывается из main.cpp ----------
void modemSetup() {
  fsOk = LittleFS.begin(true);               // true: отформатировать при первом запуске
  if (fsOk) {
    LittleFS.mkdir(DIR);
    LittleFS.remove(TMP);                    // хвост от выключения посреди записи
    rawMux = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(rawTask, "raw", 3072, nullptr, 1, nullptr, 0);
  } else {
    Serial.println("[wifi] LittleFS не запустилась — смены сохраняться не будут");
  }
#if WIFI_ENABLE

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS, RC_CHANNEL);   // канал жёстко: на нём же работает радиопульт (ESP-NOW)
  Serial.printf("[wifi] точка \"%s\" (пароль %s), адрес http://%s\r\n", AP_SSID, AP_PASS,
                WiFi.softAPIP().toString().c_str());

  web.on("/", handlePhone);                  // пульт для телефона
  web.on("/files", handleRoot);              // смены во флеше
  web.on("/drive", handleDrive);
  web.on("/shifts", handleShifts);
  web.on("/shift", handleShift);
  web.on("/raw", handleRaw);
  web.on("/status", handleStatus);
  web.on("/cmd", handleCmd);
  web.on("/live", handleLive);
  // Проверки «есть ли интернет» (Android /generate_204, iPhone /hotspot-detect.html, Windows /connecttest.txt …)
  // идут на чужие адреса, DNS отвечает им 192.168.4.1, а мы отправляем на пульт: система показывает его сама.
  // Запросы на сам 192.168.4.1 с неизвестным путём — обычная ошибка API
  web.onNotFound([] {
    String host = web.hostHeader();
    if (host.length() && host != WiFi.softAPIP().toString()) {
      web.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
      web.sendHeader("Cache-Control", "no-store");
      web.send(302, "text/plain", "");
      return;
    }
    sendJson(404, "{\"error\":\"нет такого адреса\"}");
  });
  web.begin();
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", WiFi.softAPIP());
#if PHONE_WS
  ws.begin();
  ws.onEvent(onWs);
#endif
#else
  Serial.println("[wifi] Wi-Fi выключен (WIFI_ENABLE 0): смены во флеше, забирать по USB");
#endif
}

void modemLoop() {
#if WIFI_ENABLE
  dns.processNextRequest();                  // captive portal: все имена → 192.168.4.1
  web.handleClient();                        // без клиентов — микросекунды
#if PHONE_WS
  ws.loop();
  static uint32_t nextSt = 0;                // состояние телефонам 4 раза в секунду
  if (ws.connectedClients() && (int32_t)(millis() - nextSt) >= 0) {
    nextSt = millis() + 250;
    String st = phoneStatus();
    ws.broadcastTXT(st);
  }
#endif
#endif
}

#endif  // ARDUINO_ARCH_ESP32
