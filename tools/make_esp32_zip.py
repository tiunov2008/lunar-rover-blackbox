#!/usr/bin/env python3
"""Собирает dist/lunar-rover-esp32.zip — только код прошивки ESP32 для PlatformIO
(без веба, Wokwi и тестов): platformio.ini, src/, include/, lib/, README.
Запуск: python tools/make_esp32_zip.py   (CI собирает и проверяет его сам)."""
import os, shutil, zipfile
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
NAME = "lunar-rover-esp32"
OUT = os.path.join(ROOT, "dist", NAME)
shutil.rmtree(OUT, ignore_errors=True)
os.makedirs(OUT)
for d in ("src", "include", "lib"):
    shutil.copytree(os.path.join(ROOT, d), os.path.join(OUT, d))
ini = open(os.path.join(ROOT, "platformio.ini"), encoding="utf-8").read()
ini = "\n".join(l for l in ini.splitlines() if not l.startswith("extra_scripts")) + "\n"
open(os.path.join(OUT, "platformio.ini"), "w", encoding="utf-8").write(ini)
shutil.copy(os.path.join(ROOT, "tools", "ESP32_README.md"), os.path.join(OUT, "README.md"))
zp = os.path.join(ROOT, "dist", NAME + ".zip")
with zipfile.ZipFile(zp, "w", zipfile.ZIP_DEFLATED) as z:
    for base, _, files in os.walk(OUT):
        for f in files:
            p = os.path.join(base, f)
            z.write(p, os.path.relpath(p, os.path.dirname(OUT)))
print(zp)
