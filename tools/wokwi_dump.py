#!/usr/bin/env python3
"""
Мост Wokwi → файлы смен для веб-интерфейса.

Wokwi в VS Code отдаёт Serial платы по сети (rfc2217ServerPort в wokwi.toml).
Скрипт подключается к нему, печатает всё, что пишет ящик, и как только смена
закрыта (строка S,...), сам отправляет 'd' и сохраняет выгрузку DUMP,BEGIN…DUMP,END
в папку shifts/ (файл shift_ГГГГММДД_ЧЧММСС.csv). Этот файл открывается в веб-странице.

Запуск (сначала запустите симулятор):
    pip install pyserial
    python tools/wokwi_dump.py
Живой режим: скрипт сам включает поток платы (команда l) и пишет его в shifts/.live.csv,
а tools/serve.py отдаёт его странице по /live: смену видно, пока она идёт.
Клавиши в окне скрипта: e + Enter — завершить смену, n — новая, d — выгрузить,
f — последняя смена из флеша ESP32, q — выход.

Настоящая плата по USB вместо Wokwi:  WOKWI_SERIAL=COM5 python tools/wokwi_dump.py
(или python start.py --com COM5)
"""
import os, sys, threading, time
from datetime import datetime

try:
    import serial
except ImportError:
    sys.exit("Нужен pyserial:  pip install pyserial")

URL = os.environ.get("WOKWI_SERIAL", "rfc2217://localhost:4000")
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "shifts")
LIVE_FILE = os.path.join(OUT, ".live.csv")   # живой поток текущей смены для serve.py /live
LIVE_TAGS = ("L,", "CFG,", "TH,", "D,", "E,", "S,")


REAL = "://" not in URL   # COM5, /dev/ttyUSB0 — настоящая плата по USB, а не Wokwi


def connect():
    while True:
        try:
            if REAL:
                # DTR/RTS не трогаем: на ESP32 они дёргают EN/BOOT, и плата перезагрузилась бы при подключении
                p = serial.Serial()
                p.port, p.baudrate, p.timeout = URL, 115200, 0.2
                p.dtr = False
                p.rts = False
                p.open()
                return p
            return serial.serial_for_url(URL, baudrate=115200, timeout=0.2)
        except Exception as e:
            if REAL:
                print(f"Жду плату на {URL} ({e}). Подключите ESP32 по USB и закройте другие программы с этим портом…")
            else:
                print(f"Жду симулятор на {URL} ({e.__class__.__name__}). Запустите Wokwi: Start Simulator…")
            time.sleep(2)


def main():
    os.makedirs(OUT, exist_ok=True)
    port = connect()
    print(f"Подключено к {URL}. Файлы смен: {os.path.abspath(OUT)}")
    stop = False

    def keys():
        nonlocal stop
        for line in sys.stdin:
            c = line.strip()[:1].lower()
            if c == "q":
                stop = True
                return
            if c and c in "endfhl82465":
                port.write(c.encode())

    threading.Thread(target=keys, daemon=True).start()

    buf, dump = b"", None
    live_sess, live_seen, live_asks, live_ask_t = None, False, 0, 0.0
    live_f = None
    while not stop:
        # живой поток: включаем командой l, пока плата не пришлёт L (повтор раз в 3 с, не больше 3 раз:
        # l переключает, и лишняя команда выключила бы уже идущий поток)
        if not live_seen and live_asks < 3 and time.time() - live_ask_t > 3:
            port.write(b"l")
            live_asks += 1
            live_ask_t = time.time()
        try:
            buf += port.read(4096)
        except Exception:
            print("Связь с симулятором потеряна, переподключаюсь…")
            port = connect()
            live_seen, live_asks, live_ask_t = False, 0, 0.0
            continue
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            line = raw.decode("utf-8", "replace").rstrip("\r")
            if dump is not None:
                dump.append(line)
                if line == "DUMP,END":
                    name = datetime.now().strftime("shift_%Y%m%d_%H%M%S.csv")
                    with open(os.path.join(OUT, name), "w", encoding="utf-8", newline="\r\n") as f:
                        f.write("\n".join(dump) + "\n")
                    print(f"\n>>> Смена сохранена: shifts/{name} ({len(dump)} строк)\n")
                    dump = None
                continue
            if line.startswith("DUMP,BEGIN"):
                dump = [line]
                continue
            if line.startswith(LIVE_TAGS):
                if line.startswith("L,"):
                    live_seen = True
                    sess = line.split(",")[1]
                    if sess != live_sess or live_f is None:   # новая смена — файл заново
                        live_sess = sess
                        if live_f:
                            live_f.close()
                        live_f = open(LIVE_FILE, "w", encoding="utf-8")
                if live_f:
                    live_f.write(line + "\n")
                    live_f.flush()
            if not line.startswith(("D,", "L,")):   # живой поток (команда l) в консоль не сыплем
                print(line)
            if line.startswith("S,"):          # смена закрыта — забираем запись
                time.sleep(0.2)
                port.write(b"d")


if __name__ == "__main__":
    main()
