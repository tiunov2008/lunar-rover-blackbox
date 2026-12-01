#include "recorder.h"
#include <math.h>
#include <stdlib.h>

int8_t Recorder::clamp8(float v) {
  long r = lroundf(v);
  if (r > 127) r = 127;
  if (r < -127) r = -127;
  return (int8_t)r;
}

int16_t Recorder::clamp16(float v) {
  long r = lroundf(v);
  if (r > 32000) r = 32000;
  if (r < -32000) r = -32000;
  return (int16_t)r;
}

void Recorder::keepPeak(int8_t& cur, int8_t v) { if (abs(v) > abs(cur)) cur = v; }
void Recorder::keepPeak(int16_t& cur, int16_t v) { if (abs(v) > abs(cur)) cur = v; }

bool Recorder::same(const Rec& a, const Rec& b) const {
  return abs(a.roll - b.roll) < REC_DB_DEG && abs(a.pitch - b.pitch) < REC_DB_DEG &&
         abs(a.acc - b.acc) < REC_DB_ACC_CG && abs(a.jerk - b.jerk) < REC_DB_JERK_DGPS &&
         abs(a.yaw - b.yaw) < REC_DB_YAW_DEG && a.dist_cm == b.dist_cm && a.dirc == b.dirc &&
         a.x_cm == b.x_cm && a.y_cm == b.y_cm && a.z_cm == b.z_cm && abs(a.v_mms - b.v_mms) < REC_DB_SPEED_MMS;
}

void Recorder::flush() {
  pend_.tick = (uint16_t)(lastT_ / (1000 / REC_HZ));
  has_ = false;
  // только изменения: тихое окно пропускаем, но не дольше пульса
  if (count_ > 0 && same(pend_, last_) &&
      (uint32_t)(pend_.tick - last_.tick) * (1000 / REC_HZ) < REC_KEEPALIVE_MS) return;
  last_ = pend_;
  buf_[head_] = pend_;
  head_ = (uint16_t)((head_ + 1) % REC_SAMPLES);
  count_++;
}

void Recorder::add(const Sample& s) {
  const uint32_t period = 1000 / REC_HZ;
  float cm = s.dist_mm / 10.0f;
  Rec r{0, clamp8(s.roll), clamp8(s.pitch), clamp16(s.acc * 100), clamp16(s.jerk * 10),
        clamp16(s.yaw), (uint16_t)(cm < 0 ? 0 : cm > 16383 ? 16383 : cm),
        (uint16_t)(s.dir > 0 ? 1 : s.dir < 0 ? 2 : 0),
        clamp16(s.x * 100), clamp16(s.y * 100), clamp16(s.z * 100), clamp16(s.v * 1000)};
  if (!has_) { pend_ = r; has_ = true; }
  else {                                         // копим пик по модулю за окно
    keepPeak(pend_.roll, r.roll);
    keepPeak(pend_.pitch, r.pitch);
    keepPeak(pend_.acc, r.acc);
    keepPeak(pend_.jerk, r.jerk);
    pend_.yaw = r.yaw;            // курс, путь, положение, скорость — последнее значение окна, а не пик
    pend_.dist_cm = r.dist_cm;
    pend_.dirc = r.dirc;
    pend_.x_cm = r.x_cm; pend_.y_cm = r.y_cm; pend_.z_cm = r.z_cm;
    pend_.v_mms = r.v_mms;
  }
  if (!started_) { started_ = true; lastT_ = s.t_ms; flush(); return; }
  if (s.t_ms - lastT_ >= period) { lastT_ += period; flush(); }   // ровная сетка времени
}

// Формат выгрузки описан в README («Выгрузка самописца»)
void Recorder::dump(Out& o, const BlackBox& box, uint32_t now_ms) const {
  uint32_t n = count_ < REC_SAMPLES ? count_ : REC_SAMPLES;
  const uint32_t period = 1000 / REC_HZ;
  uint32_t idx = count_ > n ? head_ : 0;   // самый старый отсчёт
  uint32_t first = n ? buf_[idx].tick * period : 0;
  o.str("DUMP,BEGIN,1\r\n");
  box.printConfigCsv(o);
  o.str("H,");
  o.num(REC_HZ); o.str(",");
  o.num((long)n); o.str(",");
  o.num((long)first); o.str(",");
  o.num((long)now_ms); o.str(",");
  o.num(box.ended()); o.str("\r\n");
  if (n == 0) o.str("DUMP,EMPTY\r\n");
  for (uint32_t i = 0; i < n; i++) {
    const Rec& r = buf_[(idx + i) % REC_SAMPLES];
    o.str("D,");
    o.num((long)r.tick * period); o.str(",");
    o.num(r.roll);  o.str(",");
    o.num(r.pitch); o.str(",");
    o.fix(r.acc / 100.0f, 2); o.str(",");
    o.fix(r.jerk / 10.0f, 1); o.str(",");
    o.num(r.yaw); o.str(",");
    o.num((long)r.dist_cm * 10); o.str(",");
    o.num(r.dirc == 1 ? 1 : r.dirc == 2 ? -1 : 0); o.str(",");
    o.num((long)r.x_cm * 10); o.str(",");
    o.num((long)r.y_cm * 10); o.str(",");
    o.num((long)r.z_cm * 10); o.str(",");
    o.num(r.v_mms); o.str("\r\n");
  }
  for (int i = 0; i < box.eventCount(); i++) box.printEventCsv(o, i);
  box.printSummaryCsv(o);
  o.str("DUMP,END\r\n");
}
