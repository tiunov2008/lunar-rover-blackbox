// =====================================================================
//  Виртуальная плата: настоящая прошивка ровера (src/main.cpp + lib/blackbox) на компьютере.
//
//  Что настоящее: весь код ящика — калибровка, навигация, штрафы, живой поток, выгрузка,
//  команды e/n/d/l/f/h — тот же, что прошивается в ESP32.
//  Что заменено: MPU6050 (его регистры по I2C отдаёт физика ровера test/rover_sim.h с шумом,
//  смещениями и дрожью настоящего датчика), Serial (TCP-порт, по умолчанию 4000, вместо USB),
//  кнопки, светодиоды и зуммер (клавиши и строка состояния в этом окне), пульт (клавиши).
//
//  Мост tools/wokwi_dump.py подключается к ней как к плате:  WOKWI_SERIAL=socket://localhost:4000
//  Проще всего всё сразу:  python start.py --virtual
//  Порт 4001 — управление: каждый байт как клавиша в окне платы (автопрогон drive_script.py).
//  --truth файл.csv — истинное движение по времени смены (сравнение: compare.py), --no-remote — без пульта,
//  --moon — сила тяжести Луны, --port N — другой порт Serial (управление N+1).
//
//  Сборка (start.py делает её сам, если нет vboard.exe):
//    g++ -std=c++17 -O2 -ffp-contract=off -DARDUINO_ARCH_ESP32 -DVBOARD -Itools/virtual_board -Iinclude -Ilib/blackbox \
//        tools/virtual_board/vboard.cpp src/main.cpp lib/blackbox/*.cpp -o tools/virtual_board/vboard \
//        (Windows: + -static -lws2_32 -lwinmm)
// =====================================================================
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <conio.h>
#include <mmsystem.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define closesock closesocket
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <termios.h>
#include <signal.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#define closesock close
#endif

#include "Arduino.h"
#include "Wire.h"
#include "config.h"
#include "nav.h"
#include "blackbox.h"
#include "rawlog.h"
#include "../../test/rover_sim.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>

void setup();
void loop();

// ---------------------------------------------------------------------
//  «Флеш» виртуальной платы: последняя смена в памяти (сырая запись + журнал), выгрузка по d
//  тем же блоком RAW,BEGIN…RAW,END, что у ESP32 (src/modem.cpp), — мост пересчитает её tools/replay
// ---------------------------------------------------------------------
static std::mutex rawMx;
static std::vector<uint8_t> rawCur, rawSaved;
static std::string journalSaved;
static uint32_t shiftNo = 0, savedNo = 0;
struct StrOutVB : Out {
  std::string s;
  void str(const char* p) override { s += p; }
};
void modemShiftStart(const RawHeader& h) {
  std::lock_guard<std::mutex> lk(rawMx);
  rawCur.assign((const uint8_t*)&h, (const uint8_t*)&h + sizeof h);
  shiftNo++;
}
void modemRaw(const RawRec& r) {
  std::lock_guard<std::mutex> lk(rawMx);
  if (!rawCur.empty()) rawCur.insert(rawCur.end(), (const uint8_t*)&r, (const uint8_t*)&r + sizeof r);
}
void modemShiftEnded(const BlackBox& box, uint32_t endT) {
  StrOutVB j;
  rawPrintMeta(j, box, endT);
  std::lock_guard<std::mutex> lk(rawMx);
  if (!rawCur.empty()) {
    RawRec e{};
    e.dms = RAW_END;
    e.raw[0] = (int16_t)(endT & 0xFFFF);
    e.raw[1] = (int16_t)(endT >> 16);
    rawCur.insert(rawCur.end(), (const uint8_t*)&e, (const uint8_t*)&e + sizeof e);
  }
  rawSaved.swap(rawCur);
  rawCur.clear();
  journalSaved = j.s;
  savedNo = shiftNo;
}
bool modemDumpSaved(Print& p) {
  std::lock_guard<std::mutex> lk(rawMx);
  if (journalSaved.empty()) return false;
  struct PO : Out {
    Print& p;
    explicit PO(Print& x) : p(x) {}
    void str(const char* s) override { p.print(s); }
  } o(p);
  char name[32];
  snprintf(name, sizeof name, "smena_%03u.csv", (unsigned)savedNo);
  o.str("RAW,BEGIN,"); o.str(name); o.str(","); o.num((long)rawSaved.size()); o.str("\r\n");
  o.str(journalSaved.c_str());
  for (size_t i = 0; i < rawSaved.size(); i += 96)
    rawPrintB64(o, rawSaved.data() + i, (int)std::min<size_t>(96, rawSaved.size() - i));
  o.str("RAW,END\r\n");
  return true;
}

// ---------------------------------------------------------------------
//  Время, пины, зуммер
// ---------------------------------------------------------------------
static const auto T0 = std::chrono::steady_clock::now();
static int64_t realMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - T0).count();
}
// Часы платы. Если Windows надолго не давал процессу работать (нагрузка, свёрнутое окно),
// пауза вычитается: у настоящего ESP32 таких пауз нет, а прошивка обрезает dt > 0.1 с
// и теряла бы кусок разгона. Физика идёт по этим же часам, так что расхождения нет.
static std::atomic<int64_t> stallMs{0};
static std::atomic<uint32_t> stalls{0};
static std::atomic<int64_t> lastMs{0};   // последнее выданное значение: часы не идут назад
uint32_t millis() {
  int64_t t = realMs() - stallMs.load(), prev = lastMs.load();
  while (t > prev && !lastMs.compare_exchange_weak(prev, t)) {}
  return (uint32_t)(t > prev ? t : prev);
}
static void absorbStall() {   // зовётся из главного цикла каждый проход
  static int64_t prev = -1;
  int64_t now = realMs();
  if (prev >= 0 && now - prev > 40) {
    // вычитаем паузу, но не дальше уже выданного millis(): время прошивки не должно идти назад
    int64_t cut = now - prev - 10, room = now - stallMs.load() - lastMs.load();
    if (cut > room) cut = room;
    if (cut > 0) { stallMs += cut; stalls++; }
  }
  prev = now;
}
void delay(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static std::atomic<int> pinOut[64];
static std::atomic<uint32_t> btnUntil[64];   // кнопка «нажата» до этого момента (millis)
static std::atomic<uint32_t> buzzerF{0};
void pinMode(uint32_t, int) {}
void digitalWrite(uint32_t pin, int v) { if (pin < 64) pinOut[pin] = v ? 1 : 0; }
int digitalRead(uint32_t pin) {   // кнопки к GND с подтяжкой: нажата — LOW
  return pin < 64 && (int32_t)(millis() - btnUntil[pin]) < 0 ? LOW : HIGH;
}
void tone(uint32_t, uint32_t f) { buzzerF = f; }
void noTone(uint32_t) { buzzerF = 0; }

// ---------------------------------------------------------------------
//  Физика ровера и ручное управление
// ---------------------------------------------------------------------
static std::mutex simMx;
static RoverSim sim({SimSeg{1e9f, 0, 0.6f, 0, 0, 0, 10}}, 7);
static SimOut last{};
static double simT = 0;
static bool noRemote = false;

struct Ctl {
  float v = 0, acc = 0.6f, yawRate = 0, pitch = 0, roll = 0, vz = 0;
  double yawUntil = 0, liftUntil = 0;
  bool lifted = false, lowering = false;
  double groundZ = 0;
} ctl;

static void controlTick() {   // под simMx
  if (ctl.yawUntil && simT >= ctl.yawUntil) { ctl.yawRate = 0; ctl.yawUntil = 0; }
  if (ctl.liftUntil && simT >= ctl.liftUntil) { ctl.vz = 0; ctl.liftUntil = 0; }
  if (ctl.lowering) {
    // тормозим подъём заранее: со скорости 0.3 м/с при 1 м/с² — 4.5 см
    double h = sim.z() - ctl.groundZ;
    double stop = sim.vspeed() * sim.vspeed() / 2.0;
    if (h <= stop + 0.003) { ctl.vz = 0; }
    if (ctl.vz == 0 && sim.vspeed() == 0) { ctl.lowering = false; ctl.lifted = false; }
  }
  SimSeg s{1e9f, ctl.v, ctl.lifted ? 1.0f : ctl.acc, ctl.yawRate, ctl.pitch, ctl.roll, 8, ctl.vz};
  sim.setTarget(s);
}

extern uint32_t shiftStart;      // src/main.cpp: начало текущей смены (millis)
static FILE* truthF = nullptr;   // --truth файл: истинное движение по времени смены, для сравнения с выгрузкой

static void simAdvance() {
  std::lock_guard<std::mutex> lk(simMx);
  double now = millis() / 1000.0;
  while (simT + RoverSim::DT <= now) {
    controlTick();
    sim.step(last);
    simT += RoverSim::DT;
    if (truthF)
      fprintf(truthF, "%ld,%.3f,%.3f,%.3f,%.3f,%.1f,%.1f,%.1f,%.3f,%d\n", (long)(simT * 1000) - (long)shiftStart,
              last.x, last.y, last.z, last.v, last.yaw, last.pitch, last.roll, last.dist, ctl.lifted ? 1 : 0);
  }
}

// Ходовая и пульт (в прошивке — src/drive.cpp)
void driveSetup() {}
void driveLoop() { simAdvance(); }
void driveStop() {
  std::lock_guard<std::mutex> lk(simMx);
  ctl.v = 0; ctl.yawRate = 0; ctl.yawUntil = 0; ctl.acc = 2.0f;
}
int8_t driveHint() {   // знак газа на пульте
  if (noRemote) return NAV_HINT_NONE;
  std::lock_guard<std::mutex> lk(simMx);
  return last.thr > 0 ? 1 : last.thr < 0 ? -1 : 0;
}

// ---------------------------------------------------------------------
//  I2C: MPU6050 по адресу 0x68 (±4 g = 8192 LSB/g, ±500 °/с = 65.5 LSB/°/с, как в mpuBegin)
// ---------------------------------------------------------------------
TwoWire Wire;
static uint8_t txAddr = 0, txBuf[8], txLen = 0, mpuReg = 0, rxBuf[32], rxLen = 0, rxPos = 0;
bool TwoWire::begin(int, int) { return true; }
void TwoWire::beginTransmission(uint8_t addr) { txAddr = addr; txLen = 0; }
size_t TwoWire::write(uint8_t v) { if (txLen < sizeof(txBuf)) txBuf[txLen++] = v; return 1; }
uint8_t TwoWire::endTransmission() {
  if (txAddr != 0x68) return 2;   // NACK: на шине никого
  if (txLen >= 1) mpuReg = txBuf[0];
  return 0;
}
static int16_t clamp16(double v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : lround(v)); }
uint8_t TwoWire::requestFrom(uint8_t addr, uint8_t n) {
  if (addr != 0x68 || n > sizeof(rxBuf)) return 0;
  simAdvance();
  int16_t r[7] = {0};
  {
    std::lock_guard<std::mutex> lk(simMx);
    for (int i = 0; i < 3; i++) { r[i] = clamp16(last.a[i] * 8192.0); r[4 + i] = clamp16(last.w[i] * 65.5); }
  }
  memset(rxBuf, 0, sizeof(rxBuf));
  if (mpuReg == 0x3B)
    for (int i = 0; i < 7; i++) { rxBuf[2 * i] = (uint8_t)(r[i] >> 8); rxBuf[2 * i + 1] = (uint8_t)(r[i] & 0xFF); }
  rxLen = n; rxPos = 0;
  return n;
}
int TwoWire::read() { return rxPos < rxLen ? rxBuf[rxPos++] : -1; }

// ---------------------------------------------------------------------
//  Serial = TCP-порт (один клиент — мост wokwi_dump.py)
// ---------------------------------------------------------------------
HardwareSerial Serial;
static std::mutex ioMx;
static std::deque<uint8_t> rxQ;
static std::atomic<sock_t> client{BAD_SOCK};
static std::atomic<bool> bridgeOn{false};

size_t HardwareSerial::write(const uint8_t* b, size_t n) {
  sock_t c = client;
  if (c == BAD_SOCK) return n;   // моста нет — как USB без открытого порта: вывод пропадает
  size_t off = 0;
  while (off < n) {
    int k = send(c, (const char*)b + off, (int)(n - off), 0);
    if (k <= 0) { bridgeOn = false; return n; }
    off += k;
  }
  return n;
}
int HardwareSerial::available() { std::lock_guard<std::mutex> lk(ioMx); return (int)rxQ.size(); }
int HardwareSerial::read() {
  std::lock_guard<std::mutex> lk(ioMx);
  if (rxQ.empty()) return -1;
  int c = rxQ.front(); rxQ.pop_front(); return c;
}

static void key(int c);
static int normKey(int c);

static sock_t listenOn(int port) {
  sock_t srv = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(srv, (sockaddr*)&a, sizeof(a)) != 0 || listen(srv, 2) != 0) {
    printf("\nОШИБКА: порт %d занят — виртуальная плата уже запущена в другом окне?\n", port);
    std::exit(1);
  }
  return srv;
}

// Serial платы: один клиент (мост). Новое подключение вытесняет старое — как переоткрыть COM-порт.
static void serialThread(sock_t srv) {
  for (;;) {
    sock_t c = accept(srv, nullptr, nullptr);
    if (c == BAD_SOCK) continue;
    int one = 1;
    setsockopt(c, IPPROTO_TCP, 1 /*TCP_NODELAY*/, (const char*)&one, sizeof(one));
    sock_t old = client.exchange(c);
    if (old != BAD_SOCK) closesock(old);
    bridgeOn = true;
    char buf[256];
    for (;;) {
      int k = recv(c, buf, sizeof(buf), 0);
      if (k <= 0) break;
      std::lock_guard<std::mutex> lk(ioMx);
      for (int i = 0; i < k; i++) rxQ.push_back((uint8_t)buf[i]);
    }
    sock_t cur = c;
    if (client.compare_exchange_strong(cur, BAD_SOCK)) bridgeOn = false;
    closesock(c);
  }
}

// Порт управления (Serial + 1): каждый байт — клавиша этого окна. Для автопрогонов (drive_script.py).
static void controlThread(sock_t srv) {
  for (;;) {
    sock_t c = accept(srv, nullptr, nullptr);
    if (c == BAD_SOCK) continue;
    std::thread([c] {
      char buf[64];
      for (;;) {
        int k = recv(c, buf, sizeof(buf), 0);
        if (k <= 0) break;
        for (int i = 0; i < k; i++) key(normKey((uint8_t)buf[i]));
      }
      closesock(c);
    }).detach();
  }
}
// ---------------------------------------------------------------------
//  Клавиатура
// ---------------------------------------------------------------------
static void help() {
  printf(
      "\n  Управление ровером (английская или русская раскладка, окно должно быть активно):\n"
      "    W / стрелка вверх    газ +0.1 м/с        S / стрелка вниз   газ −0.1 м/с (до заднего хода)\n"
      "    A / D, стрелки       поворот на 45°      Пробел             плавно остановиться\n"
      "    Z                    резкий разгон       X                  резкое торможение\n"
      "    R / F / G            въезд в гору / спуск / ровно          T  крен 25° вкл/выкл\n"
      "    U                    поднять рукой на ~0.3 м (ещё раз — выше)\n"
      "    J                    опустить на грунт\n"
      "  Кнопки на корпусе:   N — «Новая смена» (калибровка, ровер должен стоять)   E — «Завершить смену»\n"
      "    H — эта подсказка,  Q / Esc — выключить плату\n\n");
}

static void pressButton(uint32_t pin) { btnUntil[pin] = millis() + 150; }

static void key(int c) {
  std::lock_guard<std::mutex> lk(simMx);
  bool canDrive = !ctl.lifted;
  switch (c) {
    case 'w': if (canDrive) { ctl.v = std::min(0.8f, ctl.v + 0.1f); ctl.acc = 0.6f; } break;
    case 's': if (canDrive) { ctl.v = std::max(-0.4f, ctl.v - 0.1f); ctl.acc = 0.6f; } break;
    case 'a': if (canDrive) { ctl.yawRate = 45; ctl.yawUntil = simT + 1.0; } break;
    case 'd': if (canDrive) { ctl.yawRate = -45; ctl.yawUntil = simT + 1.0; } break;
    case ' ': ctl.v = 0; ctl.yawRate = 0; ctl.yawUntil = 0; ctl.acc = 0.6f; break;
    case 'z': if (canDrive) { ctl.v = 0.8f; ctl.acc = 4.0f; } break;
    case 'x': ctl.v = 0; ctl.acc = 4.0f; break;
    case 'r': ctl.pitch = 12; break;
    case 'f': ctl.pitch = -12; break;
    case 'g': ctl.pitch = 0; break;
    case 't': ctl.roll = ctl.roll == 0 ? 25.0f : 0.0f; break;
    case 'u':
      if (!ctl.lifted) { ctl.groundZ = sim.z(); ctl.lifted = true; }
      ctl.v = 0; ctl.yawRate = 0; ctl.lowering = false;
      ctl.vz = 0.3f; ctl.liftUntil = simT + 1.0;
      break;
    case 'j': if (ctl.lifted) { ctl.vz = -0.3f; ctl.liftUntil = 0; ctl.lowering = true; } break;
    case 'n': pressButton(33); break;   // PIN_BTN_NEW
    case 'e': pressButton(32); break;   // PIN_BTN_END
    case 'h': case '?': help(); break;
    case 'q': case 27:
      printf("\nПлата выключена.\n");
      std::exit(0);
  }
}

static int normKey(int c) {   // русская раскладка и заглавные → латинская строчная
  static const struct { wchar_t ru; char en; } map[] = {
      {L'ц', 'w'}, {L'ы', 's'}, {L'ф', 'a'}, {L'в', 'd'}, {L'я', 'z'}, {L'ч', 'x'}, {L'к', 'r'}, {L'а', 'f'},
      {L'п', 'g'}, {L'е', 't'}, {L'г', 'u'}, {L'о', 'j'}, {L'т', 'n'}, {L'у', 'e'}, {L'р', 'h'}, {L'й', 'q'}};
  if (c >= 'A' && c <= 'Z') return c - 'A' + 'a';
  wchar_t lc = (wchar_t)c;
  if (lc >= L'А' && lc <= L'Я') lc = lc - L'А' + L'а';
  for (auto& m : map) if (m.ru == lc) return m.en;
  return c;
}

static void keyboardThread() {
#ifdef _WIN32
  DWORD m;
  if (!GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &m)) return;   // без консоли — только управление по TCP
  for (;;) {
    wint_t c = _getwch();
    if (c == 0 || c == 0xE0) {   // стрелки
      wint_t k = _getwch();
      key(k == 72 ? 'w' : k == 80 ? 's' : k == 75 ? 'a' : k == 77 ? 'd' : 0);
      continue;
    }
    key(normKey((int)c));
  }
#else
  if (!isatty(0)) return;
  termios t{};
  tcgetattr(0, &t);
  termios raw = t;
  raw.c_lflag &= ~(ICANON | ECHO);
  tcsetattr(0, TCSANOW, &raw);
  std::string pend;
  for (;;) {
    unsigned char ch;
    if (::read(0, &ch, 1) != 1) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }
    if (ch == 27) {
      unsigned char s[2];
      if (::read(0, s, 2) == 2 && s[0] == '[') { key(s[1] == 'A' ? 'w' : s[1] == 'B' ? 's' : s[1] == 'D' ? 'a' : s[1] == 'C' ? 'd' : 0); continue; }
      tcsetattr(0, TCSANOW, &t);
      key(27);
    }
    if (ch < 0x80) { key(normKey(ch)); continue; }
    // UTF-8 кириллица: два байта
    unsigned char ch2;
    if (::read(0, &ch2, 1) == 1) key(normKey(((ch & 0x1F) << 6) | (ch2 & 0x3F)));
  }
#endif
}

static void status() {
  double v, yaw, pitch, roll, z, gz;
  bool lifted;
  {
    std::lock_guard<std::mutex> lk(simMx);
    v = sim.speed(); yaw = sim.yawDeg(); pitch = sim.pitchDeg(); roll = sim.rollDeg(); z = sim.z();
    lifted = ctl.lifted; gz = ctl.groundZ;
  }
  const char* g = pinOut[25] ? "\x1b[42m З \x1b[0m" : " · ";
  const char* y = pinOut[26] ? "\x1b[43m Ж \x1b[0m" : " · ";
  const char* r = pinOut[27] ? "\x1b[41m К \x1b[0m" : " · ";
  printf("\r%s%s%s %s | %s | скорость %+.2f м/с  курс %+4.0f°  тангаж %+3.0f°  крен %+3.0f°  высота %+.2f м%s%s   \x1b[K",
         g, y, r, buzzerF ? "♪" : " ", bridgeOn ? "мост ✓" : "моста нет", v, yaw, pitch, roll, z,
         lifted ? (z - gz > 0.01 ? "  В РУКЕ" : "  в руке") : "",
         stalls ? ("  (пауз ПК: " + std::to_string(stalls.load()) + ")").c_str() : "");
  fflush(stdout);
}

int main(int argc, char** argv) {
  int port = 4000;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "--port" && i + 1 < argc) port = atoi(argv[++i]);
    else if (a == "--no-remote") noRemote = true;
    else if (a == "--moon") sim.setGravity(1.62);
    else if (a == "--truth" && i + 1 < argc) {
      truthF = fopen(argv[++i], "w");
      if (truthF) fprintf(truthF, "t_shift_ms,x,y,z,v,yaw,pitch,roll,dist,lifted\n");
    }
  }
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode = 0;
  if (GetConsoleMode(h, &mode)) SetConsoleMode(h, mode | 0x0004 /*ENABLE_VIRTUAL_TERMINAL_PROCESSING*/);
  timeBeginPeriod(1);   // иначе Sleep(1) спит 15.6 мс и опрос датчика сбивается с 50 Гц
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
#else
  signal(SIGPIPE, SIG_IGN);
#endif
  for (auto& p : pinOut) p = 0;
  for (auto& b : btnUntil) b = 0;
  printf("=== Виртуальная плата ровера: настоящая прошивка src/main.cpp, MPU6050 — физическая модель ===\n");
  printf("Serial платы: TCP localhost:%d (мост: WOKWI_SERIAL=socket://localhost:%d python tools/wokwi_dump.py)\n", port, port);
  printf("Пульт: %s\n", noRemote ? "нет (навигация без подсказки газа)" : "есть (знак газа уходит в навигацию, как с радиопульта)");
  help();
  sock_t sSerial = listenOn(port), sCtl = listenOn(port + 1);
  std::thread(serialThread, sSerial).detach();
  std::thread(controlThread, sCtl).detach();
  {
    std::lock_guard<std::mutex> lk(simMx);
    sim.step(last);
    simT = RoverSim::DT;
  }
  std::thread(keyboardThread).detach();

  setup();   // калибровка 1 с и первая смена — как после включения питания
  uint32_t nextStatus = 0;
  for (;;) {
    absorbStall();
    simAdvance();
    loop();
    uint32_t now = millis();
    if ((int32_t)(now - nextStatus) >= 0) { status(); nextStatus = now + 200; }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}
