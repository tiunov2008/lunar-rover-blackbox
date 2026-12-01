# PlatformIO: после сборки копирует прошивку в firmware/ (esp32.elf + esp32.bin или bluepill.elf),
# откуда её берёт Wokwi (wokwi.toml). Ту же папку обновляет GitHub Actions.
Import("env")
import os, shutil

def copy_fw(source, target, env):
    out = os.path.join(env.subst("$PROJECT_DIR"), "firmware")
    os.makedirs(out, exist_ok=True)
    name = "esp32.elf" if env["PIOENV"].startswith("esp32") else "bluepill.elf"
    shutil.copy(str(target[0]), os.path.join(out, name))
    print("Прошивка скопирована в firmware/" + name)

def copy_bin(source, target, env):
    out = os.path.join(env.subst("$PROJECT_DIR"), "firmware")
    os.makedirs(out, exist_ok=True)
    shutil.copy(str(target[0]), os.path.join(out, "esp32.bin"))
    print("Прошивка скопирована в firmware/esp32.bin")

env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", copy_fw)
if env["PIOENV"].startswith("esp32"):   # Wokwi для ESP32 грузит .bin
    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", copy_bin)
