// Диагностика навигации: печатает истину и оценку по времени (раз в 0.5 с).
//   g++ -std=c++17 -Iinclude -Ilib/blackbox test/nav_debug.cpp lib/blackbox/nav.cpp -o navdbg
//   ./navdbg [1 — с пультом] [1 — без шума]
#include <cstdio>
#include <cstdlib>
#include "nav.h"
#include "rover_sim.h"

int main(int argc, char** argv) {
  bool hint = argc > 1 && atoi(argv[1]);
  bool quiet = argc > 2 && atoi(argv[2]);
  std::vector<SimSeg> route = {
    {2.0f, 0, 1, 0, 0, 0, 10}, {1.5f, 0.4f, 0.5f, 0, 0, 0, 10}, {4.0f, 0.4f, 0.5f, 0, 0, 0, 10},
    {3.0f, 0.4f, 0.5f, 30, 0, 0, 10}, {3.0f, 0.4f, 0.5f, 0, 12, 0, 8}, {3.0f, 0.4f, 0.5f, 0, 0, 0, 8},
    {2.0f, 0.3f, 0.5f, 0, 0, 10, 8}, {1.5f, 0, 0.6f, 0, 0, 0, 10}, {2.0f, 0, 1, 0, 0, 0, 10},
    {3.0f, -0.25f, 0.5f, 0, 0, 0, 10}, {1.0f, 0, 0.6f, 0, 0, 0, 10}, {2.0f, 0, 1, 0, 0, 0, 10},
  };
  RoverSim sim(route, argc > 3 ? atoi(argv[3]) : 7, !quiet);
  SimCalib cal;
  Nav nav;
  nav.reset();
  SimOut o;
  int k = 0;
  printf("    t  v_true  v_est  p_true p_est r_true r_est still x_true x_est y_true y_est z_true z_est\n");
  while (sim.step(o)) {
    if (o.t <= 1.0) { cal.add(o); continue; }
    if (k == 0) cal.finish();
    float a[3], w[3];
    cal.apply(o, a, w);
    nav.update(a, w, (float)RoverSim::DT, cal.g0(), hint ? (int8_t)o.thr : NAV_HINT_NONE);
    if (++k % 25 == 0)
      printf("%5.1f %7.2f %6.2f %6.1f %5.1f %6.1f %5.1f %5d %6.2f %5.2f %6.2f %5.2f %6.2f %5.2f\n", o.t, o.v,
             nav.speed(), o.pitch, nav.pitch(), o.roll, nav.roll(), nav.still(), o.x, nav.x(), o.y, nav.y(), o.z,
             nav.z());
  }
  return 0;
}
