#include "recorder.h"
#include <math.h>

int8_t Recorder::clamp8(float v) {
  long r = lroundf(v);
  if (r > 127) r = 127;
  if (r < -127) r = -127;
  return (int8_t)r;
}

void Recorder::add(const Sample& s) {
  const uint32_t period = 1000 / REC_HZ;
  if (started_ && s.t_ms - lastT_ < period) return;
  lastT_ = started_ ? lastT_ + period : s.t_ms;   // ровная сетка времени
  started_ = true;
  buf_[head_] = Rec{clamp8(s.roll), clamp8(s.pitch), clamp8(s.acc * 100), clamp8(s.jerk * 10)};
  head_ = (uint16_t)((head_ + 1) % REC_SAMPLES);
  count_++;
}

// Формат выгрузки описан в README («Выгрузка самописца»)
void Recorder::dump(Out& o, const BlackBox& box, uint32_t now_ms) const {
  uint32_t n = count_ < REC_SAMPLES ? count_ : REC_SAMPLES;
  const uint32_t period = 1000 / REC_HZ;
  uint32_t first = (count_ > n ? count_ - n : 0) * period;
  o.str("DUMP,BEGIN,1\r\n");
  box.printConfigCsv(o);
  o.str("H,");
  o.num(REC_HZ); o.str(",");
  o.num((long)n); o.str(",");
  o.num((long)first); o.str(",");
  o.num((long)now_ms); o.str(",");
  o.num(box.ended()); o.str("\r\n");
  if (n == 0) o.str("DUMP,EMPTY\r\n");
  uint32_t idx = count_ > n ? head_ : 0;   // самый старый отсчёт
  for (uint32_t i = 0; i < n; i++) {
    const Rec& r = buf_[(idx + i) % REC_SAMPLES];
    o.str("D,");
    o.num((long)(first + i * period)); o.str(",");
    o.num(r.roll);  o.str(",");
    o.num(r.pitch); o.str(",");
    o.fix(r.acc / 100.0f, 2); o.str(",");
    o.fix(r.jerk / 10.0f, 1); o.str("\r\n");
  }
  for (int i = 0; i < box.eventCount(); i++) box.printEventCsv(o, i);
  box.printSummaryCsv(o);
  o.str("DUMP,END\r\n");
}
