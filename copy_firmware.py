# PlatformIO: после сборки копирует прошивку в firmware/bluepill.elf,
# откуда её берёт Wokwi (wokwi.toml). Ту же папку обновляет GitHub Actions.
Import("env")
import os, shutil

def copy_fw(source, target, env):
    out = os.path.join(env.subst("$PROJECT_DIR"), "firmware")
    os.makedirs(out, exist_ok=True)
    shutil.copy(str(target[0]), os.path.join(out, "bluepill.elf"))
    print("Прошивка скопирована в firmware/bluepill.elf")

env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", copy_fw)
