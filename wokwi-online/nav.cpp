// =====================================================================
//  nav.cpp — инерциальная навигация ровера (описание в nav.h и config.h)
// =====================================================================
#include "nav.h"
#include <math.h>
#include <stdlib.h>

static const float G_MS2 = 9.80665f;          // «g датчика» в м/с² (MPU6050 меряет в земных g)
static const float D2R = 0.017453293f;
static const float R2D = 57.29578f;

static float wrap180(float a) {
  while (a > 180) a -= 360;
  while (a < -180) a += 360;
  return a;
}

void Nav::reset() {
  q_[0] = 1; q_[1] = q_[2] = q_[3] = 0;
  for (int i = 0; i < 3; i++) { bw_[i] = 0; p_[i] = 0; ckP_[i] = 0; }
  v_ = 0; vz_ = 0; aUpF_ = 0; vPre_ = 0; zFix_ = 0; liftOn_ = false; airborne_ = false; tipped_ = false; liftMs_ = liftQuietMs_ = 0; aFwd_ = 0; dist_ = 0; ckDist_ = 0;
  roll_ = pitch_ = yawW_ = yawU_ = 0;
  quietMs_ = 0; hintZeroMs_ = 0;
  refOk_ = false;
  lastHint_ = NAV_HINT_NONE; hintSameMs_ = 0;
  mw_[0] = mw_[1] = 0; mw_[2] = 1;
  still_ = true; stillImu_ = true;
  zupts_ = 0;
}

int8_t Nav::dir() const {
  return v_ > NAV_MOVE_MIN_MS ? 1 : v_ < -NAV_MOVE_MIN_MS ? -1 : 0;
}

float Nav::gyroBiasDps(int i) const { return bw_[i] * R2D; }

void Nav::update(const float a[3], const float w[3], float dt, float g0, int8_t hint) {
  if (!(dt > 0)) return;
  if (g0 < 0.05f) g0 = 1.0f;
  const uint32_t ms = (uint32_t)(dt * 1000.0f + 0.5f);
  float q0 = q_[0], q1 = q_[1], q2 = q_[2], q3 = q_[3];

  // --- 1. Угловая скорость, рад/с, без остаточного смещения ---
  float wr[3];
  for (int i = 0; i < 3; i++) wr[i] = w[i] * D2R - bw_[i];
  float wDeg = sqrtf(wr[0] * wr[0] + wr[1] * wr[1] + wr[2] * wr[2]) * R2D;

  // --- 2. Стоянка: нет вращения и тряски (|a| ≈ g) ---
  float an0 = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) / g0;
  // Плавное трогание (0.05 g) модуль |a| почти не меняет: √(1 + 0.05²) = 1.001. Его видно по тому,
  // что вектор a отошёл от опорного — медленного среднего (на стоянке это просто g)
  if (!refOk_) { for (int i = 0; i < 3; i++) aRef_[i] = a[i]; refOk_ = true; }
  // опорный вектор поворачиваем вместе с корпусом (v̇ = −ω × v): настоящий наклон с вращением
  // не считается троганием, отклоняет его только линейное ускорение
  {
    float rx = aRef_[0], ry = aRef_[1], rz = aRef_[2];
    aRef_[0] -= (wr[1] * rz - wr[2] * ry) * dt;
    aRef_[1] -= (wr[2] * rx - wr[0] * rz) * dt;
    aRef_[2] -= (wr[0] * ry - wr[1] * rx) * dt;
  }
  float dev2 = 0;
  for (int i = 0; i < 3; i++) {
    float d = (a[i] - aRef_[i]) / g0;
    dev2 += d * d;
    aRef_[i] += (a[i] - aRef_[i]) * dt / NAV_REF_TAU_S;
  }
  bool hintKnown = hint != NAV_HINT_NONE;
  bool driven = hintKnown && hint != 0;          // на пульте газ — ровер едет, даже если ехать «тихо»
  bool quiet = wDeg < NAV_STILL_GYRO_DPS && fabsf(an0 - 1.0f) < NAV_STILL_ACC_G &&
               dev2 < NAV_START_G * NAV_START_G && !driven;
  if (quiet) {
    if (quietMs_ == 0) {                         // начало «тихого» окна: запоминаем, где были
      for (int i = 0; i < 3; i++) ckP_[i] = p_[i];
      ckDist_ = dist_;
    }
    quietMs_ += ms;
  } else quietMs_ = 0;
  hintZeroMs_ = (hintKnown && hint == 0) ? hintZeroMs_ + ms : 0;
  // Газ держится постоянным — моторы вышли на установившуюся скорость, ускорения нет:
  // акселерометр показывает чистую g, и тангаж можно поправлять быстро, не трогая скорость
  if (hintKnown && hint != 0 && lastHint_ != NAV_HINT_NONE && abs(hint - lastHint_) <= NAV_CRUISE_THR_TOL) {
    hintSameMs_ += ms;
  } else {
    hintSameMs_ = 0;
    lastHint_ = hint;
  }
  bool cruise = hintSameMs_ >= NAV_CRUISE_MS;

  bool wasStill = still_, wasStillImu = stillImu_;
  stillImu_ = quietMs_ >= NAV_STILL_MS;
  still_ = stillImu_ || (hintKnown && hint == 0 && hintZeroMs_ >= NAV_HINT_STOP_MS);
  if (stillImu_ && !wasStillImu) {
    // ровер стоит уже NAV_STILL_MS: всё, что «проехали» за тихое окно, — дрейф интегратора
    for (int i = 0; i < 3; i++) p_[i] = ckP_[i];
    dist_ = ckDist_;
  }
  if (still_ && !wasStill) zupts_++;

  // --- 3. Ориентация: фильтр Махони ---
  // «Вверх» по текущей оценке, в осях ровера (третья строка матрицы поворота)
  float ux = 2 * (q1 * q3 - q0 * q2);
  float uy = 2 * (q0 * q1 + q2 * q3);
  float uz = q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3;
  // Измеренное «вверх»: из ускорения вычитаем центростремительную часть ω × (v·x) = (0, v·ωz, −v·ωy),
  // иначе в повороте фильтр принял бы её за крен
  float k = v_ / (g0 * G_MS2);
  float m[3] = {a[0] / g0, a[1] / g0 - k * wr[2], a[2] / g0 + k * wr[1]};
  float mn = 0;
  float wc[3] = {wr[0], wr[1], wr[2]};
  // Поворот на почти ровном грунте — вращение вокруг вертикали. Если оценка «вверх» u отличается
  // от оси Z ровера на долю градуса (смещение нуля акселерометра выглядит как наклон), гироскоп
  // крутит ровер вокруг Z, и за поворот на 90° фиктивный наклон носа перетекает в крен и обратно:
  // ложный тангаж 1° = ложное ускорение 0.17 м/с². Поэтому скорость курса прикладываем к оси u —
  // наклон от поворота не меняется. На склоне (u дальше NAV_TURN_LEVEL_DEG от Z) поправка плавно выключается.
  float tilt = 1.0f - uz;                         // ≈ угол²/2
  const float tiltMax = 1.0f - cosf(NAV_TURN_LEVEL_DEG * D2R);
  if (tilt < tiltMax) {
    float bl = 1.0f - tilt / tiltMax;
    // Смещение нуля акселерометра после калибровки — это перекос осей ~0.5–1°: ось Z ровера чуть не
    // вертикальна, и при повороте гироскоп показывает «паразитные» ωx, ωy ≈ ωz·sin(перекос) — тангаж
    // уплыл бы на градус за разворот. Мягкая мёртвая зона ±NAV_TURN_MISALIGN·|ωz| вокруг нуля их убирает,
    // а настоящий наклон на рельефе (единицы °/с) почти не трогает
    float dz = bl * NAV_TURN_MISALIGN * fabsf(wr[2]);
    for (int i = 0; i < 2; i++) {
      float s = fabsf(wc[i]) - dz;
      wc[i] = s > 0 ? copysignf(s, wc[i]) : 0.0f;
    }
    wc[0] += bl * wr[2] * ux;
    wc[1] += bl * wr[2] * uy;
    wc[2] += bl * wr[2] * (uz - 1.0f);
  }
  // Тряска от грунтозацепов (10–20 Гц) — плохой отвес: сглаживаем ускорение, но в мировых осях
  // (повернув текущей ориентацией), чтобы фильтр не запаздывал, когда корпус наклоняется
  float R[3][3] = {
    {1 - 2 * (q2 * q2 + q3 * q3), 2 * (q1 * q2 - q0 * q3), 2 * (q1 * q3 + q0 * q2)},
    {2 * (q1 * q2 + q0 * q3), 1 - 2 * (q1 * q1 + q3 * q3), 2 * (q2 * q3 - q0 * q1)},
    {2 * (q1 * q3 - q0 * q2), 2 * (q2 * q3 + q0 * q1), 1 - 2 * (q1 * q1 + q2 * q2)}};
  float alpha = stillImu_ ? 1.0f : dt / (NAV_TILT_LPF_S + dt);   // на стоянке тряски нет — без запаздывания
  for (int i = 0; i < 3; i++) mw_[i] += (R[i][0] * m[0] + R[i][1] * m[1] + R[i][2] * m[2] - mw_[i]) * alpha;
  float mwn = sqrtf(mw_[0] * mw_[0] + mw_[1] * mw_[1] + mw_[2] * mw_[2]);
  (void)mn;
  if (mwn > 0.3f) {
    // разгон меняет |a|: тогда акселерометр — плохой отвес, верим гироскопу
    float trust = 1.0f - fabsf(mwn - 1.0f) / TILT_GATE_G;
    if (trust < 0) trust = 0;
    // Крен поправляется всегда. Тангаж в движении держит только гироскоп: продольный разгон
    // акселерометр не отличает от наклона носа, и любая поправка работала бы как фильтр высоких
    // частот для скорости — скорость (а с ней путь) «утекала» бы. На стоянке и при постоянном
    // газе разгона нет — тогда тангаж поправляется по акселерометру.
    float kRoll = trust / TILT_FILTER_TAU_S;
    float kPitch = (still_ || cruise || airborne_) ? kRoll : 0.0f;   // в руке скорость 0 — тангаж можно править
    // Без пульта (Wokwi, ручной прогон) подсказки «газ ровный» нет — тангаж поправляем очень медленно:
    // дрейф гироскопа ограничен, а скорость теряет лишь малую долю за отрезок (ФВЧ с τ = NAV_PITCH_TAU_FREE_S)
    if (NAV_PITCH_TAU_FREE_S > 0 && !hintKnown && !still_) kPitch = trust / NAV_PITCH_TAU_FREE_S;
    if (stillImu_) { kRoll *= NAV_STILL_TILT_GAIN; kPitch *= NAV_STILL_TILT_GAIN; }
    // ошибка в мире = измеренное «вверх» × Z: поворот, который сводит их вместе; переводим в оси ровера
    float ewx = mw_[1] / mwn, ewy = -mw_[0] / mwn;
    float ex = R[0][0] * ewx + R[1][0] * ewy;
    float ey = R[0][1] * ewx + R[1][1] * ewy;
    float ez = R[0][2] * ewx + R[1][2] * ewy;
    wc[0] += kRoll * ex;
    wc[1] += kPitch * ey;
    wc[2] += kRoll * ez;
  }
  // q̇ = ½ q ⊗ (0, ω)
  float h = 0.5f * dt;
  q_[0] = q0 + (-q1 * wc[0] - q2 * wc[1] - q3 * wc[2]) * h;
  q_[1] = q1 + (q0 * wc[0] + q2 * wc[2] - q3 * wc[1]) * h;
  q_[2] = q2 + (q0 * wc[1] - q1 * wc[2] + q3 * wc[0]) * h;
  q_[3] = q3 + (q0 * wc[2] + q1 * wc[1] - q2 * wc[0]) * h;
  float qn = sqrtf(q_[0] * q_[0] + q_[1] * q_[1] + q_[2] * q_[2] + q_[3] * q_[3]);
  for (int i = 0; i < 4; i++) q_[i] /= qn;
  q0 = q_[0]; q1 = q_[1]; q2 = q_[2]; q3 = q_[3];

  // --- 4. Смещение гироскопа уточняется на стоянке: истинное вращение 0, всё, что видно, — смещение ---
  if (stillImu_) {
    float kb = dt / NAV_GYRO_BIAS_TAU_S;
    for (int i = 0; i < 3; i++) {
      bw_[i] += wr[i] * kb;
      float lim = NAV_GYRO_BIAS_MAX_DPS * D2R;
      if (bw_[i] > lim) bw_[i] = lim;
      if (bw_[i] < -lim) bw_[i] = -lim;
    }
  }

  // --- 5. Углы Эйлера (ZYX). Тангаж «+ нос вверх» — это поворот вокруг Y со знаком минус ---
  roll_ = atan2f(2 * (q0 * q1 + q2 * q3), 1 - 2 * (q1 * q1 + q2 * q2)) * R2D;
  float sp = 2 * (q0 * q2 - q3 * q1);
  if (sp > 1) sp = 1;
  if (sp < -1) sp = -1;
  pitch_ = -asinf(sp) * R2D;
  // Перевёрнут (крен или тангаж больше угла опрокидывания из геометрии ровера): на колёсах он не стоит,
  // значит не едет — ни пультом, ни рукой по столу. Скорость 0, положение и высота заморожены.
  // Иначе остаток ускорения (смещение нуля датчика другим боком к g) интегрировался бы в «езду»
  {
    static const float rollOver = atan2f(ROVER_TRACK_MM * 0.5f, ROVER_CG_HEIGHT_MM) * R2D;
    static const float pitchOver = atan2f(ROVER_WHEELBASE_MM * 0.5f, ROVER_CG_HEIGHT_MM) * R2D;
    tipped_ = fabsf(roll_) > rollOver || fabsf(pitch_) > pitchOver;
  }
  float yw = atan2f(2 * (q0 * q3 + q1 * q2), 1 - 2 * (q2 * q2 + q3 * q3)) * R2D;
  yawU_ += wrap180(yw - yawW_);
  yawW_ = yw;

  // --- 6. Продольное ускорение без гравитации: a_x − g·(вверх)_x ---
  ux = 2 * (q1 * q3 - q0 * q2);
  float linX = (a[0] - g0 * ux) * G_MS2;       // м/с²
  aFwd_ = linX / (g0 * G_MS2);                  // доли местного g — для штрафов

  // --- 7. Скорость (только вдоль носа) ---
  if (still_ || airborne_ || tipped_) v_ = 0;      // стоит, его держат в руке (колёса в воздухе) или он перевёрнут
  else if (cruise) {
    // газ ровный дольше NAV_CRUISE_MS — моторы держат скорость: не интегрируем остаток ускорения
    // (это ошибка тангажа, который сейчас как раз подстраивается по g) и не «подтекаем»
  } else {
    v_ += linX * dt;
    if (hintKnown && hint == 0) v_ -= v_ * (dt / 0.15f > 1 ? 1 : dt / 0.15f);   // газ сброшен: редуктор тормозит
    if (hintKnown && hint > 0 && v_ < 0) v_ = 0;                                 // едет туда, куда газ
    if (hintKnown && hint < 0 && v_ > 0) v_ = 0;
    v_ -= v_ * dt / NAV_SPEED_TAU_S;
    if (v_ > NAV_VMAX_MS) v_ = NAV_VMAX_MS;
    if (v_ < -NAV_VMAX_MS) v_ = -NAV_VMAX_MS;
  }

  // --- 8. Положение: скорость вдоль носа в мировых осях (первый столбец матрицы поворота) ---
  float fx = 1 - 2 * (q2 * q2 + q3 * q3);
  float fy = 2 * (q1 * q2 + q0 * q3);
  float fz = 2 * (q1 * q3 - q0 * q2);
  p_[0] += v_ * fx * dt;
  p_[1] += v_ * fy * dt;
  p_[2] += v_ * fz * dt;
  dist_ += fabsf(v_) * dt;

  // --- 9. Вертикаль сверх езды: ровер подняли (опустили) рукой ---
  // Вертикальная удельная сила в мире — проекция a на «вверх» (третья строка R, в осях ровера).
  // Минус g — вертикальное ускорение. Его часть linX·fz — это разгон вдоль носа по склону, она
  // уже учтена через v·fz выше; остаток — движение, которого колёсный ровер сам сделать не может
  float uy2 = 2 * (q0 * q1 + q2 * q3);
  float uz2 = q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3;
  float aUp = ((a[0] * ux + a[1] * uy2 + a[2] * uz2) - g0) * G_MS2 - linX * fz;
  const float gl = g0 * G_MS2;                        // местное g, м/с²
  const float aLim = 2.0f * gl;                       // удар при посадке не разгоняет интеграл
  // Пороги — в долях g, но не ниже земных: погрешность MPU6050 (смещение, масштаб, тряска) — в земных g,
  // и на Луне 0.03 g Луны = 0.005 g Земли утонули бы в ней: езда давала бы ложные «подъёмы»
  const float gt = gl > G_MS2 ? gl : G_MS2;
  if (aUp > aLim) aUp = aLim;
  if (aUp < -aLim) aUp = -aLim;
  // Сглаженное (≈0.08 с) — для решения «есть вертикальное движение»: тряска колёс 10–20 Гц и тремор руки гасятся
  aUpF_ += (aUp - aUpF_) * dt / (NAV_LIFT_LPF_S + dt);
  if (stillImu_ || driven) airborne_ = false;         // поставили (лежит неподвижно) или водитель дал газ
  bool moving = fabsf(v_) > NAV_MOVE_MIN_MS || driven;
  float startTh = (moving ? NAV_LIFT_START_DRIVE_G : NAV_LIFT_START_G) * gt;
  if (tipped_) {                                      // перевёрнут: подъёма рукой не считаем, высота стоит
    liftOn_ = false; airborne_ = false; vz_ = 0; vPre_ = 0;
  } else if (!liftOn_) {
    // Короткий интеграл с утечкой: скорость, набранная за последние ~0.25 с. Пока сглаженное
    // ускорение дорастает до порога, ровер уже поехал вверх — эту скорость и берём стартовой
    vPre_ += aUp * dt;
    vPre_ -= vPre_ * dt / NAV_LIFT_PRE_S;
    if (!stillImu_ && fabsf(aUpF_) > startTh) {
      liftOn_ = true; liftMs_ = 0; liftQuietMs_ = 0;
      vz_ = vPre_;
      // стоял и пошёл вверх — его подняли: колёса в воздухе, ехать он не может
      if (!moving && aUpF_ > 0) airborne_ = true;
    }
  } else vPre_ = 0;
  if (liftOn_) {
    vz_ += aUp * dt;                                  // внутри эпизода — честный интеграл, без мёртвой зоны и утечки
    if (vz_ > NAV_LIFT_VMAX_MS) vz_ = NAV_LIFT_VMAX_MS;
    if (vz_ < -NAV_LIFT_VMAX_MS) vz_ = -NAV_LIFT_VMAX_MS;
    liftMs_ += ms;
    liftQuietMs_ = fabsf(aUpF_) < NAV_LIFT_END_G * gt ? liftQuietMs_ + ms : 0;
    // Ускорения нет — это либо конец движения (в vz остался дрейф), либо ровер ведут вверх/вниз
    // с постоянной скоростью (опускают на стол за 2 с). Дрейф за эпизод мал, а настоящая скорость
    // заметна: при большой vz ждём дольше, иначе спокойное опускание списали бы как ошибку
    uint32_t quietEnd = fabsf(vz_) < NAV_LIFT_DRIFT_MS ? NAV_LIFT_END_MS : NAV_LIFT_END_LONG_MS;
    if (liftQuietMs_ >= quietEnd || stillImu_ || liftMs_ > NAV_LIFT_MAX_MS) {
      // Движение кончилось: ускорения нет давно — значит, и скорости нет. Что осталось в vz —
      // накопленная ошибка (остаток калибровки), она росла примерно линейно, значит высота ушла
      // на vz·T/2. Снимаем её плавно, без скачка на экране
      // (если эпизод закрыла стоянка, последние NAV_STILL_MS уже откатил ZUPT выше: снимаем только дрейф до них)
      float T = liftMs_ * 0.001f;
      float T1 = stillImu_ ? T - NAV_STILL_MS * 0.001f : T;
      if (liftMs_ <= NAV_LIFT_MAX_MS && T1 > 0) zFix_ -= vz_ * T1 * T1 / (2.0f * T);
      vz_ = 0; liftOn_ = false;
    }
  }
  p_[2] += vz_ * dt;
  if (zFix_ != 0) {
    float step = NAV_LIFT_FIX_MS * dt;
    float f = fabsf(zFix_) < step ? zFix_ : copysignf(step, zFix_);
    zFix_ -= f;
    p_[2] += f;
    if (quietMs_ > 0) ckP_[2] += f;                   // откат ZUPT не должен отменить поправку
  }
  // Высота не используется (решение 2 декабря): ровер всегда «на полу», z = 0. Канал подъёма рукой выше
  // остаётся — он нужен, чтобы в руке не накапливался путь (airborne_ → скорость 0)
  if (!NAV_ALTITUDE) { p_[2] = 0; ckP_[2] = 0; zFix_ = 0; }
}
