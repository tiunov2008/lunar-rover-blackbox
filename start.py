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
            python start.py --no-wokwi       только страница (смены из shifts/ или с ESP32 по Wi-Fi)
"""
import argparse, os, subprocess, sys, time, webbrowser

ROOT = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable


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
    args = ap.parse_args()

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
            if args.com:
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
        print("Остановлено.")


if __name__ == "__main__":
    main()
