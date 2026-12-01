// =====================================================================
//  rawlog.h — сырая запись смены: всё, что нужно, чтобы ноутбук пересчитал
//  смену тем же кодом (lib/blackbox/pipeline.cpp, blackbox.cpp, nav.cpp).
//
//  Плата не хранит производных данных (крен, штрафы, маршрут по времени): она пишет
//  во флеш только показания датчика и газ пульта, а сама держит лишь текущее состояние
//  (светофор, пищалка) и журнал нарушений с итогом — для отчёта без ноутбука.
//
//  Файл .raw (little-endian):
//    RawHeader (64 байта) — калибровка смены
//    RawRec (16 байт) × N — каждый отсчёт датчика (50 Гц): 800 байт/с, 1 МБ ≈ 21 мин
//    RawRec с dms = LRR_END — конец смены: endT в raw[0] (младшие 16 бит) и raw[1] (старшие)
//  Пересчёт: tools/replay (raw + журнал платы → полная выгрузка DUMP,BEGIN…DUMP,END).
// =====================================================================
#pragma once
#include <stdint.h>
#include <string.h>
#include "blackbox.h"

static const char LRR_MAGIC[4] = {'L', 'R', 'R', '1'};
static const uint16_t LRR_END = 0xFFFF;

struct RawHeader {
  char magic[4];
  uint16_t version;     // 1
  uint16_t hz;          // SAMPLE_HZ
  float gLocal;
  float R[9];
  float gyroBias[3];
  uint32_t reserved;
};
static_assert(sizeof(RawHeader) == 64, "заголовок сырой записи — 64 байта");

struct RawRec {
  int16_t raw[6];       // ax, ay, az, gx, gy, gz — регистры MPU6050
  uint16_t dms;         // мс от прошлого отсчёта (первый — от начала смены); LRR_END — конец
  int8_t hint;          // газ пульта, % (NAV_HINT_NONE — пульта нет)
  uint8_t flags;        // пока 0
};
static_assert(sizeof(RawRec) == 16, "сырой отсчёт — 16 байт");

// Журнал платы без отсчётов: CFG, TH, H, E, S — то, что плата посчитала сама (что пищало)
void rawPrintMeta(Out& o, const BlackBox& box, uint32_t endT_ms);
// Кусок файла в base64 строкой "R,...\r\n" (для выгрузки по USB), n ≤ 96
void rawPrintB64(Out& o, const uint8_t* b, int n);
// Обратно: base64 → байты; возвращает число байт или −1
int rawFromB64(const char* s, uint8_t* out, int cap);
