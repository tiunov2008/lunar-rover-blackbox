#!/usr/bin/env python3
"""Собирает папку wokwi-online/ для wokwi.com: все файлы плоско, main.cpp → rover.cpp, sketch.ino пустой.
Онлайн-Wokwi не понимает lib/ и include/, поэтому все файлы кладутся в одну папку.
Запуск: python tools/make_online.py  (CI делает это сам при каждой сборке)."""
import json, os, shutil
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
out = os.path.join(root, "wokwi-online")
os.makedirs(out, exist_ok=True)
files = {"src/main.cpp": "rover.cpp", "include/config.h": "config.h",
         "lib/blackbox/blackbox.h": "blackbox.h", "lib/blackbox/blackbox.cpp": "blackbox.cpp",
         "lib/blackbox/pipeline.h": "pipeline.h", "lib/blackbox/pipeline.cpp": "pipeline.cpp",
         "lib/blackbox/rawlog.h": "rawlog.h", "lib/blackbox/rawlog.cpp": "rawlog.cpp",
         "lib/blackbox/nav.h": "nav.h", "lib/blackbox/nav.cpp": "nav.cpp",
         "lib/blackbox/fastmath.h": "fastmath.h", "include/rc_proto.h": "rc_proto.h",
         "diagram.json": "diagram.json"}
# остальные .cpp из src/ (например, modem.cpp с Wi-Fi) — тоже в проект
for name in sorted(os.listdir(os.path.join(root, "src"))):
    if name.endswith((".cpp", ".h")) and name != "main.cpp":
        files["src/" + name] = name
for src, dst in files.items():
    with open(os.path.join(root, src), encoding="utf-8") as f:
        text = f.read()
    if dst == "rover.cpp":
        text = ("// Сгенерировано tools/make_online.py из src/main.cpp — правьте исходник в репозитории.\n"
                + text)
    with open(os.path.join(out, dst), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
# Весь код в rover.cpp (у .cpp Arduino не генерирует прототипы, которые ломают struct Imu).
# sketch.ino обязателен для wokwi.com, но пустой: setup() и loop() живут в rover.cpp.
with open(os.path.join(out, "sketch.ino"), "w", encoding="utf-8", newline="\n") as f:
    f.write("// «Лунный автопилот» — чёрный ящик ровера.\n"
            "// Весь код в rover.cpp (копия src/main.cpp из репозитория), пороги — в config.h.\n")
print("wokwi-online/: sketch.ino,", ", ".join(files.values()))
