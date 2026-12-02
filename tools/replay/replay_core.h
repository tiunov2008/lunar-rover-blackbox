// =====================================================================
//  replay_core.h — пересчёт смены из сырой записи платы (lib/blackbox/rawlog.h).
//
//  Плата во время смены считает крен, тангаж, рывки и штрафы (светофор, пищалка, отчёт),
//  а во флеш пишет только сырые регистры MPU6050, газ пульта и интервалы между отсчётами.
//  Здесь та же обработка (Pipeline → BlackBox → Recorder) прогоняется заново на ноутбуке:
//  отсчёт за отсчётом, с тем же dt, что был на плате, поэтому результат тот же.
//  На выходе — полная выгрузка DUMP,BEGIN…DUMP,END (формат README «Выгрузка самописца»).
//
//  Используется в tools/replay/replay.cpp (программа для моста и serve.py) и в тестах.
// =====================================================================
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <algorithm>
#include <vector>
#include "config.h"
#include "blackbox.h"
#include "pipeline.h"
#include "rawlog.h"
#include "recorder.h"

struct StrOut : Out {
  std::string s;
  void str(const char* p) override { s += p; }
};

struct RawShift {
  RawHeader h{};
  std::vector<RawRec> recs;   // без метки конца
  bool ended = false;         // была метка конца смены
  uint32_t endT = 0;          // длительность смены, мс (по метке конца или по последнему отсчёту)
  uint32_t tailBytes = 0;     // лишних байт в конце (запись оборвалась посреди отсчёта)
};

// Разбор файла .raw. false — это не сырая запись (err — почему)
inline bool rawParse(const uint8_t* b, size_t n, RawShift& rs, std::string& err) {
  if (n < sizeof(RawHeader)) { err = "файл короче заголовка"; return false; }
  memcpy(&rs.h, b, sizeof(RawHeader));
  if (memcmp(rs.h.magic, LRR_MAGIC, 4) != 0) { err = "нет метки LRR1 — это не сырая запись смены"; return false; }
  if (rs.h.version != 1) { err = "неизвестная версия сырой записи " + std::to_string(rs.h.version); return false; }
  size_t p = sizeof(RawHeader);
  uint32_t t = 0;
  rs.recs.clear();
  rs.ended = false;
  for (; p + sizeof(RawRec) <= n; p += sizeof(RawRec)) {
    RawRec r;
    memcpy(&r, b + p, sizeof r);
    if (r.dms == LRR_END) {
      rs.ended = true;
      rs.endT = (uint32_t)(uint16_t)r.raw[0] | (uint32_t)(uint16_t)r.raw[1] << 16;
      p += sizeof(RawRec);
      break;
    }
    t += r.dms;
    rs.recs.push_back(r);
  }
  if (!rs.ended) rs.endT = t;
  rs.tailBytes = p < n ? (uint32_t)(n - p) : 0;
  return true;
}

// Пересчёт: те же шаги, что loop() в src/main.cpp. box и rec — уже после конца смены.
// Возвращает endT (мс)
inline uint32_t rawReplay(const RawShift& rs, BlackBox& box, Recorder& rec, Out& quiet) {
  static Pipeline pipe;    // Nav и окна фильтров — как на плате
  pipe.cal.gLocal = rs.h.gLocal;
  for (int i = 0; i < 9; i++) pipe.cal.R[i / 3][i % 3] = rs.h.R[i];
  for (int i = 0; i < 3; i++) pipe.cal.gyroBias[i] = rs.h.gyroBias[i];
  pipe.reset();
  box.begin(&quiet);
  box.reset();
  rec.reset();
  uint32_t t = 0;
  bool first = true;
  for (const RawRec& r : rs.recs) {
    t += r.dms;
    // как в loop(): первый отсчёт смены и пропуск > 0.1 с — шаг по расписанию, паузу не интегрируем
    float dt = first ? 1.0f / SAMPLE_HZ : r.dms / 1000.0f;
    if (dt > 0.1f) dt = 1.0f / SAMPLE_HZ;
    first = false;
    Sample s;
    s.t_ms = t;
    pipe.step(r.raw, dt, r.hint, s);
    box.update(s);
    rec.add(s);
  }
  uint32_t endT = rs.endT;
  box.endShift(endT);
  return endT;
}

// Строки журнала с заданными префиксами
inline std::vector<std::string> csvLines(const std::string& text, const char* const* tags, int nTags) {
  std::vector<std::string> out;
  size_t p = 0;
  while (p < text.size()) {
    size_t e = text.find('\n', p);
    if (e == std::string::npos) e = text.size();
    std::string line = text.substr(p, e - p);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    for (int i = 0; i < nTags; i++)
      if (line.compare(0, strlen(tags[i]), tags[i]) == 0) { out.push_back(line); break; }
    p = e + 1;
  }
  return out;
}

// Полная выгрузка из сырой записи. journal — журнал платы (что она насчитала и пропищала: CFG, TH, E, S),
// может быть пустым. Главный — пересчёт ноутбука: в нём полный журнал без ограничения (плата держит
// только запасные BB_MAX_EVENTS = 100 эпизодов). Журнал платы нужен для сверки; если он расходится
// с пересчётом, в warn — что именно. Исключение: пороги платы другие (прошивка с другим config.h) —
// тогда пересчёт посчитан не по тем порогам, и нарушения с баллом берутся с платы.
inline std::string rawToDump(const RawShift& rs, const std::string& journal, std::string& warn) {
  struct NullOut : Out { void str(const char*) override {} } quiet;
  static BlackBox box;
  static Recorder rec;
  uint32_t endT = rawReplay(rs, box, rec, quiet);
  StrOut d;
  rec.dump(d, box, endT);
  if (!rs.ended) warn += "в сырой записи нет метки конца смены (питание пропало?) — пересчитано до последнего отсчёта\n";
  if (rs.tailBytes) warn += "в конце записи " + std::to_string(rs.tailBytes) + " лишних байт — отброшены\n";
  if (journal.empty()) return d.s;

  static const char* const CFG[] = {"CFG,", "TH,"};
  static const char* const EVS[] = {"E,", "S,"};
  auto bCfg = csvLines(journal, CFG, 2), rCfg = csvLines(d.s, CFG, 2);
  auto bEv = csvLines(journal, EVS, 2), rEv = csvLines(d.s, EVS, 2);
  if (bCfg.empty() && bEv.empty()) return d.s;   // журнал не похож на журнал — оставляем пересчёт
  if (bCfg == rCfg) {
    // Сверка: каждая запись платы должна быть в пересчёте (у платы их может быть меньше — она хранит 100)
    std::vector<std::string> miss;
    for (auto& l : bEv)
      if (std::find(rEv.begin(), rEv.end(), l) == rEv.end()) miss.push_back(l);
    if (!miss.empty()) {
      warn += "журнал платы отличается от пересчёта (расхождение float ПК и ESP32 на самой границе порога) — "
              "в выгрузке пересчёт ноутбука\n";
      for (auto& l : miss) warn += "  плата:    " + l + "\n";
    }
    return d.s;
  }
  warn += "пороги на плате и в пересчёте разные: прошивка платы собрана с другим include/config.h — "
          "графики посчитаны по порогам ноутбука, нарушения и балл взяты с платы (её журнал до 100 записей)\n";
  // Собираем: заголовок и отсчёты — из пересчёта, CFG/TH/E/S — с платы (что было на самом деле)
  std::string out;
  size_t p = 0;
  bool cfgDone = false, evDone = false;
  while (p < d.s.size()) {
    size_t e = d.s.find('\n', p);
    if (e == std::string::npos) e = d.s.size();
    std::string line = d.s.substr(p, e + 1 - p);
    p = e + 1;
    bool isCfg = line.compare(0, 4, "CFG,") == 0 || line.compare(0, 3, "TH,") == 0;
    bool isEv = line.compare(0, 2, "E,") == 0 || line.compare(0, 2, "S,") == 0;
    if (isCfg) {
      if (!cfgDone) { for (auto& l : bCfg) out += l + "\r\n"; cfgDone = true; }
      continue;
    }
    if (isEv) continue;
    if (line.compare(0, 8, "DUMP,END") == 0) {
      for (auto& l : bEv) out += l + "\r\n";
      evDone = true;
    }
    out += line;
  }
  if (!evDone) for (auto& l : bEv) out += l + "\r\n";
  return out;
}
