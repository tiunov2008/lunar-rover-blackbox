#!/usr/bin/env python3
"""Собирает папку wokwi-online/ для wokwi.com: все файлы плоско, main.cpp → sketch.ino.
Онлайн-Wokwi не понимает lib/ и include/, а флаг ENABLE_HWSERIAL2 там не задать — прошивка
сама работает без второго порта (ESP32 в онлайн-симуляции не нужен).
Запуск: python tools/make_online.py  (CI делает это сам при каждой сборке)."""
import json, os, shutil
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
out = os.path.join(root, "wokwi-online")
os.makedirs(out, exist_ok=True)
files = {"src/main.cpp": "sketch.ino", "include/config.h": "config.h",
         "lib/blackbox/blackbox.h": "blackbox.h", "lib/blackbox/blackbox.cpp": "blackbox.cpp",
         "lib/blackbox/recorder.h": "recorder.h", "lib/blackbox/recorder.cpp": "recorder.cpp",
         "lib/blackbox/fastmath.h": "fastmath.h", "diagram.json": "diagram.json"}
for src, dst in files.items():
    with open(os.path.join(root, src), encoding="utf-8") as f:
        text = f.read()
    if dst == "sketch.ino":
        text = ("// Сгенерировано tools/make_online.py из src/main.cpp — правьте исходник в репозитории.\n"
                + text)
    with open(os.path.join(out, dst), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
print("wokwi-online/:", ", ".join(files.values()))
