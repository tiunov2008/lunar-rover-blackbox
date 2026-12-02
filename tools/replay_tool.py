"""
Пересчёт смены на ноутбуке из сырой записи платы (общая часть для wokwi_dump.py и serve.py).

Плата пишет во флеш только сырые показания датчика (lib/blackbox/rawlog.h) и свой журнал
нарушений. Графики, маршрут и высоту считает программа tools/replay тем же кодом, что на плате.

Какая программа берётся:
  * есть g++ — собирается tools/replay/replay_local(.exe) и пересобирается, когда меняется код
    (её нет в git, поэтому git pull ей не мешает);
  * нет g++ — готовая tools/replay/replay.exe (Windows), её собирает и кладёт в репозиторий CI.
"""
import glob, os, shutil, subprocess, tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
RP_DIR = os.path.join(ROOT, "tools", "replay")
EXE = ".exe" if os.name == "nt" else ""
LOCAL = os.path.join(RP_DIR, "replay_local" + EXE)
PREBUILT = os.path.join(RP_DIR, "replay.exe")
LIB = os.path.join(ROOT, "lib", "blackbox")
LIB_CPP = ["blackbox.cpp", "nav.cpp", "pipeline.cpp", "rawlog.cpp", "recorder.cpp"]


def _sources():
    return glob.glob(os.path.join(RP_DIR, "*.cpp")) + glob.glob(os.path.join(RP_DIR, "*.h")) \
        + glob.glob(os.path.join(LIB, "*.*")) + [os.path.join(ROOT, "include", "config.h")]


def replay_exe(log=print):
    """Путь к программе пересчёта или None (тогда смена откроется без графиков)."""
    gxx = shutil.which("g++") or shutil.which("clang++")
    if gxx:
        if os.path.isfile(LOCAL) and os.path.getmtime(LOCAL) >= max(os.path.getmtime(s) for s in _sources()):
            return LOCAL
        log("Собираю программу пересчёта смен tools/replay (тот же код, что на плате)…")
        cmd = [gxx, "-std=c++17", "-O2", "-ffp-contract=off", "-DBB_MAX_EVENTS=10000", "-I" + os.path.join(ROOT, "include"), "-I" + LIB,
               os.path.join(RP_DIR, "replay.cpp")] + [os.path.join(LIB, c) for c in LIB_CPP] + ["-o", LOCAL]
        if os.name == "nt":
            cmd.append("-static")
        if subprocess.run(cmd).returncode == 0:
            return LOCAL
        log("Программа пересчёта не собралась (ошибки выше).")
    if os.name == "nt" and os.path.isfile(PREBUILT):
        return PREBUILT
    if os.path.isfile(LOCAL):
        return LOCAL
    log("Нет программы пересчёта смен: нужен g++ (или готовая tools/replay/replay.exe из git pull).")
    return None


def replay(raw: bytes, journal: str = "", log=print):
    """Сырая запись + журнал платы → (полная выгрузка CSV или None, текст предупреждений)."""
    exe = replay_exe(log)
    if not exe:
        return None, "нет программы пересчёта"
    with tempfile.TemporaryDirectory() as d:
        rp, jp, op = os.path.join(d, "s.raw"), os.path.join(d, "j.csv"), os.path.join(d, "out.csv")
        with open(rp, "wb") as f:
            f.write(raw)
        args = [exe, rp]
        if journal:
            with open(jp, "w", encoding="utf-8", newline="") as f:
                f.write(journal)
            args.append(jp)
        r = subprocess.run(args + ["-o", op], capture_output=True)
        msg = r.stderr.decode("utf-8", "replace").strip()
        if r.returncode != 0 or not os.path.isfile(op):
            return None, msg or f"replay завершилась с кодом {r.returncode}"
        with open(op, encoding="utf-8", newline="") as f:
            return f.read(), msg
