# Прошивка ESP32 без PlatformIO

Файл: `esp32-full.bin`, единый образ: загрузчик, таблица разделов и программа.
Он пишется **с адреса 0x0** одним куском. Плата: ESP32 DevKit v1 (4 МБ флеша).
Раздел для смен (LittleFS) сам форматируется при первом запуске, отдельный файл для него не нужен.

Свежий файл после каждой сборки CI лежит в репозитории (`firmware/esp32-full.bin`) и на странице **Releases** (Latest → `rover_esp32-full.bin`, там же `pult_remote-full.bin` для пульта: прошивается так же, с 0x0).

## Способ 1. Через браузер (Chrome или Edge, ничего не ставим)

1. Подключите ESP32 по USB. Если порт не появился, поставьте драйвер:
   CP2102 (Silicon Labs) или CH340, в зависимости от чипа рядом с USB-разъёмом.
2. Откройте https://espressif.github.io/esptool-js/
3. Baudrate: `460800` (если будут ошибки, поставьте `115200`). Нажмите **Connect** и выберите порт платы.
   Если подключиться не удаётся, зажмите на плате кнопку **BOOT**, нажмите Connect и отпустите BOOT, когда пойдёт соединение.
4. В таблице Flash Address введите `0x0` и выберите файл `esp32-full.bin`.
5. Нажмите **Program** и дождитесь 100%.
6. Нажмите на плате **EN** (RESET) или переподключите USB.

Проверка: в той же странице откройте Console на 115200 бод.
Должно появиться «ЛУННЫЙ АВТОПИЛОТ — бортовой чёрный ящик», а в списке сетей Wi-Fi должна быть сеть `LunarRover` (пароль `moon2026`).

## Способ 2. Одной командой (esptool)

Нужен Python. Команды для Windows (вместо `COM5` подставьте порт платы из Диспетчера устройств):

```
pip install esptool
python -m esptool --chip esp32 --port COM5 --baud 460800 write_flash 0x0 esp32-full.bin
```

Если Python нет, скачайте готовый `esptool.exe` со страницы релизов https://github.com/espressif/esptool/releases (архив для windows-amd64) и запустите из папки с файлом:

```
esptool.exe --chip esp32 --port COM5 --baud 460800 write_flash 0x0 esp32-full.bin
```

В новых версиях esptool команда пишется через дефис, `write-flash`. Старое написание тоже работает.
Если команда пишет `Failed to connect` или `Wrong boot mode detected (0x13)`, плата не ушла в режим прошивки сама
(так бывает на платах с CH340). Переведите её вручную: зажмите **BOOT**, нажмите и отпустите **EN**, отпустите BOOT и сразу запустите

```
python -m esptool --chip esp32 --port COM5 --baud 115200 --before no_reset write_flash 0x0 esp32-full.bin
```

Если и так не выходит, держите BOOT, пока не появится `Writing at 0x…`. После прошивки нажмите EN.
Порт платы: `python -m serial.tools.list_ports -v` (CH340 — «USB-SERIAL CH340», CP2102 — «Silicon Labs CP210x»).

Стереть флеш целиком, вместе с сохранёнными сменами: `python -m esptool --chip esp32 --port COM5 erase_flash`.
