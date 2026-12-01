#!/usr/bin/env python3
"""
Единый запуск демо на ноутбуке: страница разбора смен + мост от Wokwi.

    python start.py            (или двойной клик по start.bat в Windows, ./start.sh в Linux/macOS)

Что делает:
  1. ставит pyserial, если его нет (нужен мосту Wokwi);
  2. поднимает сервер страницы tools/serve.py на http://localhost:8000 (лог — в serve.log);
  3. открывает страницу в браузере;
  4. запускает мост tools/wokwi_dump.py: он ждёт симулятор (VS Code → F1 → Wokwi: Start Simulator),
     показывает вывод ящика и сам сохраняет каждую завершённую смену в shifts/ — страница подхватит её сама.
Команды ящику вводите здесь же: e, n, d + Enter. Выход — q или Ctrl+C (сервер остановится тоже).

Параметры:  python start.py --port 8080      другой порт страницы
            python start.py --com COM5       настоящая плата по USB вместо Wokwi (смены тоже пишутся в shifts/)
            python start.py --virtual        виртуальная плата: настоящая прошивка на этом компьютере,
                                             датчик — физическая модель, ровером рулите клавишами в её окне
            python start.py --no-wokwi       только страница (смены из shifts/ или с ESP32 по Wi-Fi)
"""
import argparse, glob, os, shutil, subprocess, sys, time, webbrowser

ROOT = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable
VB_DIR = os.path.join(ROOT, "tools", "virtual_board")
VB_EXE = os.path.join(VB_DIR, "vboard.exe" if os.name == "nt" else "vboard")


def virtual_board_exe():
    """Готовая виртуальная плата; если исходники прошивки новее (или её нет) — собрать g++."""
    srcs = [os.path.join(ROOT, "src", "main.cpp"), os.path.join(ROOT, "include", "config.h"),
            os.path.join(ROOT, "test", "rover_sim.h")] + glob.glob(os.path.join(VB_DIR, "*.cpp")) \
        + glob.glob(os.path.join(VB_DIR, "*.h")) + glob.glob(os.path.join(ROOT, "lib", "blackbox", "*.*"))
    fresh = os.path.isfile(VB_EXE) and os.path.getmtime(VB_EXE) >= max(os.path.getmtime(s) for s in srcs)
    gxx = shutil.which("g++") or shutil.which("clang++")
    if fresh or (os.path.isfile(VB_EXE) and not gxx):
        return VB_EXE
    if not gxx:
        sys.exit("Виртуальной платы нет, а собрать её нечем: нужен g++ (MinGW / llvm-mingw в Windows, build-essential в Linux).")
    print("Собираю виртуальную плату (настоящая прошивка src/main.cpp + lib/blackbox)…")
    cmd = [gxx, "-std=c++17", "-O2", "-ffp-contract=off", "-DARDUINO_ARCH_ESP32", "-DVBOARD", "-I" + VB_DIR, "-I" + os.path.join(ROOT, "include"),
           "-I" + os.path.join(ROOT, "lib", "blackbox"), os.path.join(VB_DIR, "vboard.cpp"),
           os.path.join(ROOT, "src", "main.cpp")] + glob.glob(os.path.join(ROOT, "lib", "blackbox", "*.cpp")) + ["-o", VB_EXE]
    cmd += ["-static", "-lws2_32", "-lwinmm"] if os.name == "nt" else ["-pthread"]
    if subprocess.run(cmd).returncode != 0:
        sys.exit("Виртуальная плата не собралась (ошибки выше).")
    return VB_EXE


def ensure_pyserial():
    try:
        import serial  # noqa: F401
    except ImportError:
        print("Ставлю pyserial…")
        subprocess.run([PY, "-m", "pip", "install", "--quiet", "pyserial"], check=False)


def main():
    ap = argparse.ArgumentParser(description="Демо: страница + мост Wokwi")
    ap.add_argument("--port", type=int, default=8000)
    ap.add_argument("--no-wokwi", action="store_true", help="не запускать мост Wokwi")
    ap.add_argument("--com", help="COM-порт настоящей платы (COM5, /dev/ttyUSB0) вместо Wokwi")
    ap.add_argument("--virtual", action="store_true", help="виртуальная плата: настоящая прошивка на этом компьютере")
    args = ap.parse_args()
    board = None
    if args.virtual:
        exe = virtual_board_exe()
        if os.name == "nt":   # своё окно: в нём клавиши управляют ровером
            board = subprocess.Popen([exe], cwd=ROOT, creationflags=subprocess.CREATE_NEW_CONSOLE)
        else:
            board = subprocess.Popen([exe], cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
            print(f"Виртуальная плата запущена без окна. Рулить: в другом терминале  python tools/virtual_board/drive_script.py full\n"
                  f"или остановите её и запустите вручную в отдельном терминале:  {exe}")
        time.sleep(1)
        if board.poll() is not None:
            sys.exit("Виртуальная плата не запустилась (порт 4000 занят? уже открыта в другом окне?)")

    env = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUTF8="1")
    os.makedirs(os.path.join(ROOT, "shifts"), exist_ok=True)
    log = open(os.path.join(ROOT, "serve.log"), "a", encoding="utf-8")
    server = subprocess.Popen([PY, os.path.join(ROOT, "tools", "serve.py"), str(args.port)],
                              cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
    url = f"http://localhost:{args.port}"
    time.sleep(1)
    if server.poll() is not None:
        sys.exit(f"Сервер страницы не запустился (порт {args.port} занят?). Подробности: serve.log")
    print(f"Страница: {url}")
    webbrowser.open(url)

    try:
        if args.no_wokwi:
            print("Режим без Wokwi. Остановить — Ctrl+C.")
            server.wait()
        else:
            ensure_pyserial()
            if board:
                env["WOKWI_SERIAL"] = "socket://localhost:4000"
                print("Виртуальная плата в отдельном окне: в нём клавишами рулите ровером (H — подсказка),\n"
                      "N — «Новая смена», E — «Завершить смену». Завершённая смена сама сохранится в shifts/.")
                print("Команды ящику можно вводить и здесь: e, n, d + Enter. Выход — q.")
            elif args.com:
                env["WOKWI_SERIAL"] = args.com
                print(f"Плата на {args.com}: вывод ящика здесь, каждая завершённая смена сохраняется в shifts/.")
                print("Команды: e, n, d, f (последняя смена из флеша) + Enter. Выход — q.")
            else:
                print("Мост Wokwi: запустите симулятор в VS Code (F1 → Wokwi: Start Simulator).")
            subprocess.run([PY, os.path.join(ROOT, "tools", "wokwi_dump.py")], cwd=ROOT, env=env)
    except KeyboardInterrupt:
        pass
    finally:
        server.terminate()
        if board:
            board.terminate()
        print("Остановлено.")


if __name__ == "__main__":
    main()
