// =====================================================================
//  rover_sim.h — симулятор ровера для проверки навигации на ПК.
//  По сценарию (отрезки: целевая скорость, поворот, наклон) считает истинное
//  движение и то, что при этом покажет MPU6050: удельную силу (g) и угловую
//  скорость (°/с) в осях ровера, с шумом, смещением гироскопа, его дрейфом,
//  ошибкой масштаба акселерометра и вибрацией колёс на ходу.
//  Используется в test/host_test.cpp (точность) и test/sim_shift.cpp (демо-смена для веба).
// =====================================================================
#pragma once
#define _USE_MATH_DEFINES
#include <cmath>
#include <random>
#include <vector>

struct SimSeg {
  float dur;            // с
  float v;              // целевая скорость, м/с (назад — минус)
  float acc;            // с каким ускорением к ней идти, м/с²
  float yawRate;        // °/с, + влево
  float pitch, roll;    // целевой наклон корпуса (рельеф), °
  float tiltRate;       // °/с — как быстро меняется наклон
  float vz = 0;         // вертикальная скорость, м/с: ровер подняли рукой (+) или опускают (−); разгон — acc
};

struct SimOut {
  double t;             // с
  float a[3], w[3];     // показания датчика: g, °/с (оси ровера)
  double x, y, z;       // истинное положение, м
  double v, dist;       // истинная скорость и путь
  double yaw, pitch, roll;
  int thr;              // газ на пульте, % (−100…100)
};

class RoverSim {
 public:
  explicit RoverSim(std::vector<SimSeg> segs, unsigned seed = 1, bool noise = true)
      : segs_(std::move(segs)), rng_(seed), noise_(noise) {}
  static constexpr double DT = 0.02;   // 50 Гц, как SAMPLE_HZ
  // ручное управление (виртуальная плата tools/virtual_board): цель меняется на ходу, без сценария
  void setTarget(SimSeg s) { s.dur = 1e9f; segs_.assign(1, s); seg_ = 0; segT_ = 0; }
  double z() const { return x_[2]; }
  double pitchDeg() const { return pitch_; }
  double rollDeg() const { return roll_; }
  double yawDeg() const { return yaw_; }
  double speed() const { return v_; }
  double vspeed() const { return vz_; }
  // сила тяжести планеты, м/с² (датчик всё равно меряет в земных g). Тряска от колёс — пропорционально весу
  void setGravity(double g) { grav_ = g; }

  bool step(SimOut& o) {
    while (seg_ < segs_.size() && segT_ >= segs_[seg_].dur) { seg_++; segT_ = 0; }
    if (seg_ >= segs_.size()) return false;
    const SimSeg& s = segs_[seg_];
    segT_ += DT;
    double q0[4]; quat(q0);
    double vw0[3]; fwd(q0, v_, vw0);
    vw0[2] += vz_;
    // команды
    double dv = s.v - v_, lim = s.acc * DT;
    v_ += dv > lim ? lim : dv < -lim ? -lim : dv;
    double dvz = s.vz - vz_;
    vz_ += dvz > lim ? lim : dvz < -lim ? -lim : dvz;
    yaw_ += s.yawRate * DT;
    auto toward = [&](double& cur, double tgt) {
      double d = tgt - cur, l = s.tiltRate * DT;
      cur += d > l ? l : d < -l ? -l : d;
    };
    toward(pitch_, s.pitch);
    toward(roll_, s.roll);
    double q1[4]; quat(q1);
    double vw1[3]; fwd(q1, v_, vw1);
    vw1[2] += vz_;
    // ω в осях ровера: 2·vec(q0* ⊗ q1)/dt
    double c[4] = {q0[0], -q0[1], -q0[2], -q0[3]}, r[4];
    mulq(c, q1, r);
    if (r[0] < 0) for (double& k : r) k = -k;
    double w[3] = {2 * r[1] / DT, 2 * r[2] / DT, 2 * r[3] / DT};
    // удельная сила = R^T·(a + g·up)
    const double G = 9.80665;
    double aw[3] = {(vw1[0] - vw0[0]) / DT, (vw1[1] - vw0[1]) / DT, (vw1[2] - vw0[2]) / DT + grav_};
    double f[3]; rotT(q1, aw, f);
    for (int i = 0; i < 3; i++) { x_[i] += vw1[i] * DT; }
    dist_ += std::fabs(v_) * DT;
    t_ += DT;
    // датчик
    bool moving = std::fabs(v_) > 0.02;
    // в руке: пока поднимают/опускают и пока держат на весу (выше 10 см, колёса не крутятся)
    if (s.vz != 0) hand_ = true;
    else if (s.v != 0 || (vz_ == 0 && x_[2] < 0.1)) hand_ = false;
    bool inHand = hand_;
    gbias_[2] += 0.004 * DT;                // дрейф смещения курса от нагрева: +0.24 °/с за минуту
    for (int i = 0; i < 3; i++) {
      double fa = f[i] / G * scale_[i] + abias_[i];
      double wd = w[i] * 57.29578 + gbias_[i];
      if (noise_) {
        // шум датчика + тряска от грунтозацепов: колебания 11 и 17 Гц (не белый шум — интеграл тряски ограничен),
        // амплитуда растёт со скоростью; плюс случайные толчки от камешков
        double amp = (i == 2 ? 0.06 : 0.03) * std::min(1.0, std::fabs(v_) / 0.3) * grav_ / G;
        fa += nrm(0.004) + amp * (std::sin(2 * 3.14159265 * 11 * t_ + ph_[i]) + 0.5 * std::sin(2 * 3.14159265 * 17 * t_ + 2 * ph_[i]))
              + (moving ? nrm(0.008) : 0);
        // ровер в руке: тремор кисти ~9 Гц и покачивание
        if (inHand) fa += 0.008 * std::sin(2 * 3.14159265 * 9 * t_ + ph_[i]) + nrm(0.004);
        // настоящая тряска — колебания с нулевым средним, они не накапливаются; белый шум 0.3 °/с
        // на ходу пессимистичнее реального (у MPU6050 с ФНЧ 10 Гц собственный шум ≈ 0.05 °/с)
        wd += nrm(0.08) + (moving ? nrm(0.3) : 0) + (inHand ? nrm(0.6) : 0);
      }
      o.a[i] = (float)fa;
      o.w[i] = (float)wd;
    }
    o.t = t_;
    o.x = x_[0]; o.y = x_[1]; o.z = x_[2];
    o.v = v_; o.dist = dist_;
    o.yaw = yaw_; o.pitch = pitch_; o.roll = roll_;
    // газ на пульте, %: 100% ≈ 0.8 м/с. Водитель ведёт ручку вместе со скоростью (моторы TT отзываются
    // за доли секунды), отпускает её в ноль, когда тормозит
    if (s.v == 0) o.thr = 0;
    else {
      long th = std::max(1L, std::min(100L, std::lround(std::fabs(v_) / 0.8 * 100)));
      o.thr = (int)(s.v > 0 ? th : -th);
    }
    return true;
  }

 private:
  double nrm(double sd) { return std::normal_distribution<double>(0, sd)(rng_); }
  // ZYX: курс, тангаж (в «стандартном» знаке: + нос вниз), крен
  void quat(double q[4]) const {
    const double D = 3.14159265358979323846 / 180;
    double cy = std::cos(yaw_ * D / 2), sy = std::sin(yaw_ * D / 2);
    double th = -pitch_ * D;
    double cp = std::cos(th / 2), sp = std::sin(th / 2);
    double cr = std::cos(roll_ * D / 2), sr = std::sin(roll_ * D / 2);
    q[0] = cr * cp * cy + sr * sp * sy;
    q[1] = sr * cp * cy - cr * sp * sy;
    q[2] = cr * sp * cy + sr * cp * sy;
    q[3] = cr * cp * sy - sr * sp * cy;
  }
  static void mulq(const double a[4], const double b[4], double o[4]) {
    o[0] = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
    o[1] = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
    o[2] = a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1];
    o[3] = a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0];
  }
  static void rot(const double q[4], const double v[3], double o[3]) {   // ровер → мир
    double p[4] = {0, v[0], v[1], v[2]}, t[4], r[4], c[4] = {q[0], -q[1], -q[2], -q[3]};
    mulq(q, p, t); mulq(t, c, r);
    o[0] = r[1]; o[1] = r[2]; o[2] = r[3];
  }
  static void rotT(const double q[4], const double v[3], double o[3]) {  // мир → ровер
    double c[4] = {q[0], -q[1], -q[2], -q[3]};
    rot(c, v, o);
  }
  static void fwd(const double q[4], double v, double o[3]) {
    double x[3] = {v, 0, 0};
    rot(q, x, o);
  }

  std::vector<SimSeg> segs_;
  std::mt19937 rng_;
  bool noise_;
  size_t seg_ = 0;
  double segT_ = 0, t_ = 0;
  double vz_ = 0;
  bool hand_ = false;   // ровер в руке (подняли и ещё не поставили)
  double v_ = 0, yaw_ = 0, pitch_ = 0, roll_ = 0, dist_ = 0;
  double x_[3] = {0, 0, 0};
  double grav_ = 9.80665;
  double gbias_[3] = {0.7, -0.45, 0.55};       // смещение нуля гироскопа, °/с (типично для MPU6050)
  double abias_[3] = {0.012, -0.008, 0.01};    // смещение акселерометра, g
  double scale_[3] = {1.01, 0.995, 1.02};      // ошибка масштаба акселерометра
  double ph_[3] = {0.3, 1.7, 2.9};             // фазы тряски по осям
};

// Калибровка как в src/main.cpp: первая секунда (ровер стоит) — модуль g, смещение гироскопа и
// матрица поворота R (формула Родрига), которая переводит измеренное «вверх» в ось Z ровера.
// Смещение нуля акселерометра при этом становится небольшим перекосом осей — как на настоящей плате.
struct SimCalib {
  double sa[3] = {0, 0, 0}, sw[3] = {0, 0, 0};
  int n = 0;
  float R[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  void add(const SimOut& o) { for (int i = 0; i < 3; i++) { sa[i] += o.a[i]; sw[i] += o.w[i]; } n++; }
  float g0() const { return (float)std::sqrt(sa[0] * sa[0] + sa[1] * sa[1] + sa[2] * sa[2]) / n; }
  float bias(int i) const { return (float)(sw[i] / n); }
  void finish() {
    double len = std::sqrt(sa[0] * sa[0] + sa[1] * sa[1] + sa[2] * sa[2]);
    double u[3] = {sa[0] / len, sa[1] / len, sa[2] / len};
    double vx = u[1], vy = -u[0], c = u[2], k = 1.0 / (1.0 + c);
    R[0][0] = 1 - vy * vy * k; R[0][1] = vx * vy * k;     R[0][2] = vy;
    R[1][0] = vx * vy * k;     R[1][1] = 1 - vx * vx * k; R[1][2] = -vx;
    R[2][0] = -vy;             R[2][1] = vx;              R[2][2] = 1 - (vx * vx + vy * vy) * k;
  }
  // показания в осях ровера: a — как есть (g), w — без смещения калибровки (°/с)
  void apply(const SimOut& o, float a[3], float w[3]) const {
    float wb[3];
    for (int i = 0; i < 3; i++) wb[i] = o.w[i] - bias(i);
    for (int i = 0; i < 3; i++) {
      a[i] = R[i][0] * o.a[0] + R[i][1] * o.a[1] + R[i][2] * o.a[2];
      w[i] = R[i][0] * wb[0] + R[i][1] * wb[1] + R[i][2] * wb[2];
    }
  }
};
