// =====================================================================
//  blackbox.cpp — штрафная логика и отчёт смены
// =====================================================================
#include "blackbox.h"
#include <math.h>
#include "fastmath.h"

// ---------------------------------------------------------------------
//  Вывод чисел без printf: компактно и одинаково на плате и в тесте на ПК
// ---------------------------------------------------------------------
void Out::num(long v) {
  char buf[12];
  int i = 11;
  bool neg = v < 0;
  unsigned long u = neg ? (unsigned long)(-v) : (unsigned long)v;
  buf[i] = 0;
  do { buf[--i] = char('0' + u % 10); u /= 10; } while (u);
  if (neg) buf[--i] = '-';
  str(buf + i);
}

void Out::fix(float v, int decimals) {
  long scale = 1;
  for (int i = 0; i < decimals; i++) scale *= 10;
  long r = lroundf(fabsf(v) * scale);
  if (v < 0 && r != 0) str("-");
  num(r / scale);
  if (decimals > 0) {
    str(".");
    long frac = r % scale;
    for (long d = scale / 10; d >= 1; d /= 10) {   // ведущие нули дробной части
      char c[2] = {char('0' + (frac / d) % 10), 0};
      str(c);
    }
  }
}

void Out::time(uint32_t ms) {
  uint32_t s = ms / 1000;
  uint32_t m = s / 60;
  s %= 60;
  if (m < 10) str("0");
  num((long)m);
  str(":");
  if (s < 10) str("0");
  num((long)s);
}

// ширина считается в символах; русская буква в UTF-8 занимает 2 байта
void Out::pad(const char* s, int width) {
  str(s);
  int n = 0;
  for (const char* p = s; *p; p++)
    if ((*p & 0xC0) != 0x80) n++;
  for (; n < width; n++) str(" ");
}

// ---------------------------------------------------------------------
static const float DEG = 57.29578f;

float BlackBox::rollOverDeg()  { return fm_atan2(ROVER_TRACK_MM * 0.5f, ROVER_CG_HEIGHT_MM) * DEG; }
float BlackBox::pitchOverDeg() { return fm_atan2(ROVER_WHEELBASE_MM * 0.5f, ROVER_CG_HEIGHT_MM) * DEG; }

const char* BlackBox::channelName(uint8_t ch) {
  switch (ch) {
    case CH_ROLL:  return "Опасный крен";
    case CH_PITCH: return "Опасный тангаж";
    case CH_ACCEL: return "Резкий разгон";
    case CH_BRAKE: return "Резкое торможение";
    case CH_JERK:  return "Рывок педалью";
  }
  return "?";
}

static const char* unitOf(uint8_t ch) {
  if (ch == CH_ROLL || ch == CH_PITCH) return "°";
  if (ch == CH_JERK) return " g/с";
  return " g";
}
static int decimalsOf(uint8_t ch) { return (ch == CH_ACCEL || ch == CH_BRAKE) ? 2 : 1; }

// Значение канала, которое сравнивается с порогами (всегда ≥ 0)
float BlackBox::value(uint8_t ch, const Sample& s) const {
  switch (ch) {
    case CH_ROLL:  return fabsf(s.roll);
    case CH_PITCH: return fabsf(s.pitch);
    case CH_ACCEL: return s.acc > 0 ? s.acc : 0;
    case CH_BRAKE: return s.acc < 0 ? -s.acc : 0;
    case CH_JERK:  return fabsf(s.jerk);
  }
  return 0;
}

// th[LV_WARN], th[LV_LIGHT], th[LV_CRIT] — пороги из config.h
void BlackBox::thresholds(uint8_t ch, float th[4]) const {
  th[0] = 0;
  switch (ch) {
    case CH_ROLL:  th[1] = ROLL_WARN_DEG;  th[2] = ROLL_LIGHT_DEG;  th[3] = ROLL_CRIT_DEG;  break;
    case CH_PITCH: th[1] = PITCH_WARN_DEG; th[2] = PITCH_LIGHT_DEG; th[3] = PITCH_CRIT_DEG; break;
    case CH_ACCEL: th[1] = ACC_WARN_G;     th[2] = ACC_LIGHT_G;     th[3] = ACC_CRIT_G;     break;
    case CH_BRAKE: th[1] = BRAKE_WARN_G;   th[2] = BRAKE_LIGHT_G;   th[3] = BRAKE_CRIT_G;   break;
    case CH_JERK:  th[1] = JERK_WARN_GPS;  th[2] = JERK_LIGHT_GPS;  th[3] = JERK_CRIT_GPS;  break;
  }
}

// Базовый штраф за эпизод по тяжести
static int basePenalty(uint8_t ch, uint8_t sev) {
  bool crit = sev == LV_CRIT;
  switch (ch) {
    case CH_ROLL:
    case CH_PITCH: return crit ? PEN_TILT_CRIT : PEN_TILT_LIGHT;
    case CH_ACCEL:
    case CH_BRAKE: return crit ? PEN_ACC_CRIT : PEN_ACC_LIGHT;
    case CH_JERK:  return crit ? PEN_JERK_CRIT : PEN_JERK_LIGHT;
  }
  return 0;
}

// ---------------------------------------------------------------------
void BlackBox::begin(Out* out) { out_ = out; reset(); }

void BlackBox::reset() {
  score_ = START_SCORE;
  ended_ = false;
  overturned_ = false;
  nEvents_ = 0;
  lost_ = 0;
  lastT_ = 0;
  for (int i = 0; i < CH_COUNT; i++) {
    st_[i] = ChState{0, -1, 0, 0, 0, 0, 0, 0, 0, 0};
    tot_[i] = ChTotal{0, 0, 0, 0, 0};
  }
}

Level BlackBox::alert() const {
  if (overturned_) return LV_CRIT;
  uint8_t m = 0;
  for (int i = 0; i < CH_COUNT; i++)
    if (st_[i].level > m) m = st_[i].level;
  return (Level)m;
}

void BlackBox::penalize(uint8_t ch, int pts, uint32_t t, const char* why) {
  if (pts <= 0) return;
  score_ -= pts;
  if (score_ < 0) score_ = 0;
  st_[ch].pen += pts;
  if (st_[ch].ev >= 0) events_[st_[ch].ev].scoreAfter = (int16_t)score_;
  if (!out_) return;
  out_->str("[");  out_->time(t);  out_->str("] ");
  out_->str(channelName(ch));
  out_->str(" — ");
  out_->str(why);
  out_->str(", ");
  out_->fix(st_[ch].peak, decimalsOf(ch));
  out_->str(unitOf(ch));
  out_->str(": −");
  out_->num(pts);
  out_->str(" → балл ");
  out_->num(score_);
  out_->str("\r\n");
}

static int8_t c8(float v) {
  long r = lroundf(v * 100);
  return (int8_t)(r > 127 ? 127 : r < -127 ? -127 : r);
}

void BlackBox::openEpisode(uint8_t ch, uint8_t sev, float v, uint32_t t) {
  ChState& c = st_[ch];
  c.zoneStart = t;
  c.lastTick = t;
  c.peak = v;
  c.pen = 0;
  c.sev = sev;
  if (nEvents_ < MAX_EVENTS) {
    c.ev = (int16_t)nEvents_;
    events_[nEvents_++] = Event{t, 0, v, ch, sev, 0, (int16_t)score_, c8(c.vx), c8(c.vy), c8(c.vz)};
  } else {
    c.ev = -1;
    lost_++;
  }
  penalize(ch, basePenalty(ch, sev), t, sev == LV_CRIT ? "КРИТИЧЕСКОЕ" : "лёгкое");
}

void BlackBox::closeEpisode(uint8_t ch, uint32_t t) {
  ChState& c = st_[ch];
  uint32_t dur = t - c.zoneStart;
  if (c.ev >= 0) {
    Event& e = events_[c.ev];
    e.dur_ms = dur;
    e.peak = c.peak;
    e.sev = c.sev;
    e.penalty = c.pen;
  }
  ChTotal& T = tot_[ch];
  if (c.sev == LV_CRIT) T.crit++; else T.light++;
  T.dur_ms += dur;
  T.penalty += c.pen;
  if (c.peak > T.peak) T.peak = c.peak;
  c.ev = -1;
}

void BlackBox::update(const Sample& s) {
  if (ended_) return;
  lastT_ = s.t_ms;

  // Опрокидывание: угол больше геометрического предела — сразу «Отстранён»
  if (!overturned_ &&
      (fabsf(s.roll) > rollOverDeg() || fabsf(s.pitch) > pitchOverDeg())) {
    overturned_ = true;
    score_ = 0;
    if (out_) {
      out_->str("[");  out_->time(s.t_ms);
      out_->str("] !!! ОПРОКИДЫВАНИЕ: крен ");
      out_->fix(s.roll, 1);
      out_->str("°, тангаж ");
      out_->fix(s.pitch, 1);
      out_->str("°. Балл обнулён, оператор отстранён\r\n");
    }
  }

  for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
    float th[4];
    thresholds(ch, th);
    float v = value(ch, s);

    // Уровень по порогам
    uint8_t raw = LV_OK;
    for (uint8_t L = LV_WARN; L <= LV_CRIT; L++)
      if (v >= th[L]) raw = L;

    // Гистерезис: вниз уровень опускается, только когда значение
    // упало ниже EPISODE_EXIT_FRACTION от порога текущего уровня
    ChState& c = st_[ch];
    uint8_t prev = c.level;
    uint8_t cur = prev;
    if (raw > cur) cur = raw;
    while (cur > raw && v < th[cur] * EPISODE_EXIT_FRACTION) cur--;
    c.level = cur;

    if (cur >= LV_LIGHT) {
      if (prev < LV_LIGHT || v > c.peak) { c.vx = s.ax; c.vy = s.ay; c.vz = s.az; }
      if (prev < LV_LIGHT) {
        openEpisode(ch, cur, v, s.t_ms);
      } else {
        if (v > c.peak) c.peak = v;
        if (cur == LV_CRIT && c.sev == LV_LIGHT) {     // эпизод стал критическим
          c.sev = LV_CRIT;
          penalize(ch, basePenalty(ch, LV_CRIT) - basePenalty(ch, LV_LIGHT), s.t_ms,
                   "стало КРИТИЧЕСКИМ");
        }
      }
      // Штраф за длительность (только наклоны): каждая полная секунда в зоне
      if (ch == CH_ROLL || ch == CH_PITCH) {
        while (s.t_ms - c.lastTick >= 1000) {
          c.lastTick += 1000;
          int pts = (cur == LV_CRIT) ? PEN_TILT_CRIT_PER_S : PEN_TILT_LIGHT_PER_S;
          penalize(ch, pts, s.t_ms, "держится ещё 1 с");
        }
      }
      if (c.ev >= 0) {   // журнал всегда актуален
        Event& e = events_[c.ev];
        e.peak = c.peak; e.sev = c.sev; e.penalty = c.pen;
        e.dur_ms = s.t_ms - c.zoneStart;
        e.vx = c8(c.vx); e.vy = c8(c.vy); e.vz = c8(c.vz);
      }
    } else if (prev >= LV_LIGHT) {
      closeEpisode(ch, s.t_ms);
    }
  }
}

const char* BlackBox::gradeText() const {
  if (overturned_ || score_ < GRADE_OK_MIN) return "ОТСТРАНЁН ОТ УПРАВЛЕНИЯ";
  if (score_ >= GRADE_EXCELLENT_MIN) return "ОТЛИЧНО";
  return "УДОВЛЕТВОРИТЕЛЬНО";
}
const char* BlackBox::gradeAscii() const {
  if (overturned_ || score_ < GRADE_OK_MIN) return "OTSTRANEN";
  if (score_ >= GRADE_EXCELLENT_MIN) return "OTLICHNO";
  return "UDOVL.";
}

// ---------------------------------------------------------------------
void BlackBox::printConfig() {
  if (!out_) return;
  Out& o = *out_;
  o.str("Пороги (config.h), предупр./лёгкое/крит.:\r\n");
  for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
    float th[4];
    thresholds(ch, th);
    o.str("  ");
    o.pad(channelName(ch), 19);
    for (int L = 1; L <= 3; L++) {
      o.fix(th[L], decimalsOf(ch));
      o.str(L < 3 ? "/" : unitOf(ch));
    }
    o.str("\r\n");
  }
  o.str("  Опрокидывание: крен ");
  o.fix(rollOverDeg(), 1);
  o.str("°, тангаж ");
  o.fix(pitchOverDeg(), 1);
  o.str("°\r\n");
}

void BlackBox::endShift(uint32_t t) {
  if (ended_) return;
  // закрываем незавершённые эпизоды
  for (uint8_t ch = 0; ch < CH_COUNT; ch++)
    if (st_[ch].level >= LV_LIGHT) closeEpisode(ch, t);
  for (uint8_t ch = 0; ch < CH_COUNT; ch++) st_[ch].level = LV_OK;
  ended_ = true;
  if (!out_) return;
  Out& o = *out_;

  o.str("\r\n================ ИТОГ СМЕНЫ ================\r\n");
  o.str("Длительность смены: "); o.time(t); o.str("\r\n");
  o.str("Итоговый балл:      "); o.num(score_); o.str(" / "); o.num(START_SCORE); o.str("\r\n");
  o.str("Оценка:             "); o.str(gradeText()); o.str("\r\n");
  if (overturned_) o.str("Причина: ОПРОКИДЫВАНИЕ РОВЕРА\r\n");

  o.str("\r\n--- Сводка замечаний ---\r\n");
  int total = 0;
  for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
    const ChTotal& T = tot_[ch];
    int n = T.light + T.crit;
    total += n;
    if (!n) continue;
    o.pad(channelName(ch), 19);
    o.str(" ×"); o.num(n);
    o.str(" (лёгких "); o.num(T.light); o.str(", критич. "); o.num(T.crit); o.str(")");
    o.str(", в зоне "); o.fix(T.dur_ms / 1000.0f, 1); o.str(" с");
    o.str(", худшее "); o.fix(T.peak, decimalsOf(ch)); o.str(unitOf(ch));
    if (ch == CH_ACCEL || ch == CH_BRAKE) {
      o.str(" ("); o.fix(T.peak * PLANET_G_MS2, 2); o.str(" м/с² — "); o.str(PLANET_NAME); o.str(")");
    }
    o.str(", штраф −"); o.num(T.penalty); o.str("\r\n");
  }
  if (!total) o.str("Замечаний нет. Чистая смена!\r\n");

  if (nEvents_) {
    o.str("\r\n--- Журнал (время от начала смены) ---\r\n");
    o.str(" №  время  нарушение          тяжесть  пик        длит.   штраф\r\n");
    for (int i = 0; i < nEvents_; i++) {
      const Event& e = events_[i];
      if (i + 1 < 10) o.str(" ");
      o.num(i + 1); o.str("  ");
      o.time(e.t_ms); o.str("  ");
      o.pad(channelName(e.ch), 19);
      o.pad(e.sev == LV_CRIT ? "КРИТ." : "лёгк.", 9);
      // пик с единицами, выровненный по ширине колонки
      struct Buf : Out {
        char b[24]; int n = 0;
        void str(const char* s) override { while (*s && n < 23) b[n++] = *s++; b[n] = 0; }
      } pk;
      pk.b[0] = 0;
      pk.fix(e.peak, decimalsOf(e.ch)); pk.str(unitOf(e.ch));
      o.pad(pk.b, 11);
      o.fix(e.dur_ms / 1000.0f, 1); o.str(" с   −"); o.num(e.penalty);
      o.str("\r\n");
    }
    if (lost_) { o.str("... и ещё "); o.num(lost_); o.str(" эпизодов (журнал полон, в сводке учтены)\r\n"); }
  }
  o.str("============================================\r\n");
  o.str("Новая смена: кнопка «Новая смена» или команда n\r\n");
}

// ---------------------------------------------------------------------
//  Машиночитаемые строки для веб-интерфейса (формат — в README)
// ---------------------------------------------------------------------
int BlackBox::channelCount(uint8_t ch) const {
  return tot_[ch].light + tot_[ch].crit + (st_[ch].level >= LV_LIGHT ? 1 : 0);
}

void BlackBox::printConfigCsv(Out& o) const {
  o.str("CFG,"); o.num(START_SCORE); o.str(",");
  o.str(PLANET_NAME); o.str(","); o.fix(PLANET_G_MS2, 2); o.str(",");
  o.fix(rollOverDeg(), 1); o.str(","); o.fix(pitchOverDeg(), 1); o.str(",");
  o.num(GRADE_EXCELLENT_MIN); o.str(","); o.num(GRADE_OK_MIN); o.str("\r\n");
  for (uint8_t ch = 0; ch < CH_COUNT; ch++) {
    float th[4];
    thresholds(ch, th);
    o.str("TH,"); o.num(ch);
    for (int L = 1; L <= 3; L++) { o.str(","); o.fix(th[L], 2); }
    o.str("\r\n");
  }
}

void BlackBox::printEventCsv(Out& o, int i) const {
  const Event& e = events_[i];
  o.str("E,"); o.num(i + 1);
  o.str(","); o.num((long)e.t_ms);
  o.str(","); o.num(e.ch);
  o.str(","); o.num(e.sev);
  o.str(","); o.num(e.penalty);
  o.str(","); o.num(e.scoreAfter);
  o.str(","); o.num((long)e.dur_ms);
  o.str(","); o.fix(e.peak, 2);
  o.str(","); o.fix(e.vx / 100.0f, 2);
  o.str(","); o.fix(e.vy / 100.0f, 2);
  o.str(","); o.fix(e.vz / 100.0f, 2);
  o.str("\r\n");
}

void BlackBox::printSummaryCsv(Out& o) const {
  o.str("S,"); o.num(score_); o.str(","); o.str(gradeAscii());
  for (uint8_t ch = 0; ch < CH_COUNT; ch++) { o.str(","); o.num(channelCount(ch)); }
  o.str(","); o.num(overturned_); o.str("\r\n");
}
