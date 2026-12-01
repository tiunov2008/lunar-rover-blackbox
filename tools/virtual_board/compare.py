#!/usr/bin/env python3
"""
Сравнение выгрузки смены с истинным движением виртуальной платы (vboard --truth файл).

    python tools/virtual_board/compare.py shifts/shift_....csv truth.csv [шаг_мс]
Печатает по времени смены: истинные и посчитанные прошивкой высоту, путь, скорость, курс
и итог: максимальные ошибки. Нужен, чтобы ловить ошибки навигации на живом прогоне.
"""
import bisect, sys


def main():
    dump, truth = sys.argv[1], sys.argv[2]
    step = int(sys.argv[3]) if len(sys.argv) > 3 else 200
    d = []
    for l in open(dump, encoding="utf-8"):
        if l.startswith("D,"):
            p = l.strip().split(",")
            d.append((int(p[1]), float(p[6]), int(p[7]) / 1000, int(p[9]) / 1000, int(p[10]) / 1000, int(p[11]) / 1000, int(p[12]) / 1000))
    tr = []
    for l in list(open(truth, encoding="utf-8"))[1:]:
        p = l.strip().split(",")
        if len(p) < 10:
            continue
        tr.append((int(p[0]), *map(float, p[1:9]), int(p[9])))
    # время смены сбрасывается кнопкой «Новая смена»: берём строки после последнего сброса
    cut = max([i for i in range(1, len(tr)) if tr[i][0] < tr[i - 1][0]] or [0])
    tr = [r for r in tr[cut:] if r[0] >= 0]
    # истина — от точки, где началась смена
    tt = [r[0] for r in tr]
    i0 = 0
    x0, y0, z0, s0, yaw0 = tr[i0][1], tr[i0][2], tr[i0][3], tr[i0][8], tr[i0][5]
    print("   t,с   z ист  z прош   путь ист прош   v ист  прош   курс ист прош  в руке")
    ez = es = 0.0
    last = -10**9
    for t, yaw, dist, x, y, z, v in d:
        k = bisect.bisect_left(tt, t)
        if k >= len(tr):
            break
        r = tr[k]
        zt, st, vt, yt = r[3] - z0, r[8] - s0, r[4], r[5] - yaw0
        ez = max(ez, abs(z - zt)); es = max(es, abs(dist - st))
        if t - last >= step:
            last = t
            print(f"{t/1000:6.1f}  {zt:+.2f}  {z:+.2f}    {st:5.2f}  {dist:5.2f}   {vt:+.2f}  {v:+.2f}   {yt:+5.0f} {yaw:+5.0f}   {'да' if r[9] else ''}")
    print(f"\nМакс. ошибка высоты {ez:.3f} м, пути {es:.3f} м")


if __name__ == "__main__":
    main()
