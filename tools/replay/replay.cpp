// =====================================================================
//  replay — пересчёт смены на ноутбуке из сырой записи платы.
//
//    replay smena_001.raw [журнал.csv] [-o выгрузка.csv]
//
//  smena_001.raw — сырая запись (lib/blackbox/rawlog.h): с ESP32 по Wi-Fi (/raw?id=) или по USB
//  (команда d, мост tools/wokwi_dump.py собирает её сам). журнал.csv — что насчитала плата
//  (/shift?id=, CFG/TH/E/S): нарушения и балл в выгрузке берутся из него, потому что пищала
//  именно плата. Без -o выгрузка печатается в stdout, предупреждения — в stderr.
//  Код пересчёта тот же, что на плате: lib/blackbox/pipeline.cpp, nav.cpp, blackbox.cpp.
//
//  Сборка (мост и serve.py собирают сами, если нет готового replay.exe):
//    g++ -std=c++17 -O2 -ffp-contract=off -Iinclude -Ilib/blackbox tools/replay/replay.cpp
//        lib/blackbox/blackbox.cpp lib/blackbox/nav.cpp lib/blackbox/pipeline.cpp
//          lib/blackbox/rawlog.cpp lib/blackbox/recorder.cpp -o tools/replay/replay   (Windows: + -static)
// =====================================================================
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "replay_core.h"

static bool readFile(const char* path, std::string& out) {
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  char b[65536];
  size_t k;
  while ((k = fread(b, 1, sizeof b, f)) > 0) out.append(b, k);
  fclose(f);
  return true;
}

int main(int argc, char** argv) {
  const char* rawPath = nullptr;
  const char* jPath = nullptr;
  const char* outPath = nullptr;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-o") && i + 1 < argc) outPath = argv[++i];
    else if (!rawPath) rawPath = argv[i];
    else if (!jPath) jPath = argv[i];
  }
  if (!rawPath) {
    fprintf(stderr, "Использование: replay smena.raw [журнал_платы.csv] [-o выгрузка.csv]\n");
    return 2;
  }
  std::string raw, journal, err, warn;
  if (!readFile(rawPath, raw)) { fprintf(stderr, "Не открыть %s\n", rawPath); return 1; }
  if (jPath && !readFile(jPath, journal)) { fprintf(stderr, "Не открыть %s\n", jPath); return 1; }
  RawShift rs;
  if (!rawParse((const uint8_t*)raw.data(), raw.size(), rs, err)) { fprintf(stderr, "%s: %s\n", rawPath, err.c_str()); return 1; }
  std::string dump = rawToDump(rs, journal, warn);
  if (outPath) {
    FILE* f = fopen(outPath, "wb");
    if (!f) { fprintf(stderr, "Не записать %s\n", outPath); return 1; }
    fwrite(dump.data(), 1, dump.size(), f);
    fclose(f);
  } else {
    fwrite(dump.data(), 1, dump.size(), stdout);
  }
  fprintf(stderr, "Пересчитано: %u отсчётов, %.1f с%s\n", (unsigned)rs.recs.size(), rs.endT / 1000.0,
          journal.empty() ? " (без журнала платы)" : "");
  if (!warn.empty()) fprintf(stderr, "ВНИМАНИЕ:\n%s", warn.c_str());
  return 0;
}
