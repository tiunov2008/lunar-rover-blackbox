# 6. Сборка, CI, релизы и тесты

## Где собирается прошивка

Прошивки собирает GitHub Actions после каждого пуша в `main` (`.github/workflows/build.yml`).
Локально PlatformIO не обязателен: готовые файлы приходят в репозиторий отдельным коммитом
«Прошивка <sha> [skip ci]» и публикуются в **Releases**.

Пуши, где меняются только `web/`, `docs/`, `*.md`, `start.*`, `tools/serve.py`, `tools/wokwi_dump.py`,
`tools/replay_tool.py`, прошивку не пересобирают. Страница проверяется отдельно (`.github/workflows/web.yml`).

## Шаги `build.yml`

**Задача `test-logic`** (обычный Linux, g++):

1. `test/host_test.cpp` — тест штрафной логики, самописца и навигации (62 проверки).
2. `test/sim_shift.cpp` — демо-смена через сырую запись. Программа сама падает, если пересчёт из сырой
   записи (как на ноутбуке) не совпал байт в байт с расчётом «на ходу» (как на плате).
3. `tools/replay` — собирается, пересчитывает ту же сырую запись с журналом, результат сравнивается с демо.
4. Виртуальная плата собирается (`-DVBOARD`).

**Задача `firmware`** (PlatformIO, кэш платформы и объектных файлов):

1. `pio run -e esp32dev` — прошивка ровера.
2. `esp32-full.bin`: загрузчик + разделы + boot_app0 + программа одним файлом с адреса 0x0.
3. `remote/remote-full.bin` — прошивка пульта, так же одним файлом.
4. `tools/replay/replay.exe` — пересчёт смены для Windows (MinGW, статически).
5. `wokwi-online/` — плоская копия для wokwi.com и проверка, что она собирается.
6. `firmware/esp32.elf` без отладочной информации — для Wokwi в VS Code.
7. Коммит готовых файлов в `main`.
8. **Релиз** `fw-<номер прогона>-<sha>` на странице Releases: `rover_esp32-full.bin`, `pult_remote-full.bin`,
   `replay.exe`, `esp32.elf`. Самый свежий помечен «Latest».

Прогон с тёплым кэшем идёт около 3 минут, с холодным около 6.

## Как скачать прошивку

* Releases → Latest → `rover_esp32-full.bin` и `pult_remote-full.bin`.
* Или из репозитория: `git pull`, затем `firmware/esp32-full.bin` и `remote/remote-full.bin`.

Как прошить: [flash_esp32.md](flash_esp32.md).

## Локальная сборка (если есть PlatformIO)

```
pio run -e esp32dev                 # ровер
pio run -e esp32dev -t upload       # ровер, сразу прошить
pio run -d remote -t upload         # пульт
```

Ключ `-ffp-contract=off` в `platformio.ini` не убирайте: без него плата считает чуть иначе, чем ноутбук,
и пересчёт смены может разойтись с журналом платы.

## Тесты на ПК

```
L="lib/blackbox/blackbox.cpp lib/blackbox/recorder.cpp lib/blackbox/nav.cpp lib/blackbox/pipeline.cpp lib/blackbox/rawlog.cpp"

g++ -std=c++17 -O1 -ffp-contract=off -DREC_SAMPLES=1000 -Iinclude -Ilib/blackbox test/host_test.cpp $L -o bbtest && ./bbtest
g++ -std=c++17 -O1 -ffp-contract=off -DREC_SAMPLES=4000 -Iinclude -Ilib/blackbox test/sim_shift.cpp $L -o sim_shift
./sim_shift web/samples/shift_demo.csv          # демо-смена для страницы
./sim_shift web/samples/shift_lift.csv lift     # «подняли рукой» на столе
./sim_shift out.csv -v --raw smena.raw          # с выводом «оценка / истина» и сырой записью
```

Что проверяет `host_test`: спокойная езда без штрафов; предупреждение без штрафа; лёгкий крен со штрафом
за длительность и гистерезисом; короткое и усиливающееся торможение; рывок; критический крен; отчёт;
новая смена и опрокидывание; переполнение журнала; самописец, его кольцо и пики; навигацию на симуляторе
(маршрут с поворотом, подъёмом и ездой назад, с пультом и без) и подъём ровера рукой (быстрый и медленный).

## Как менять поведение

* **Пороги, штрафы, оценки, фильтры:** только `include/config.h`. Пушнуть, дождаться CI, прошить новый файл.
  Ноутбук должен быть на том же коммите (`git pull`), иначе `replay` предупредит о разных порогах.
* **Геометрия ровера:** `ROVER_TRACK_MM`, `ROVER_WHEELBASE_MM`, `ROVER_CG_HEIGHT_MM` в `config.h`.
* **Пины:** начало `src/main.cpp` (датчик, кнопки, светофор, зуммер), `src/drive.cpp` (моторы),
  `remote/src/main.cpp` (пульт). Поменяли пины — поправьте `diagram.json` и [02_zhelezo.md](02_zhelezo.md).
* **Wi-Fi:** имя, пароль, число хранимых смен — начало `src/modem.cpp`; выключить — `WIFI_ENABLE 0`.
* **Страница пульта для телефона:** правка в `web/phone/index.html`, затем `python tools/embed_phone.py`
  (обновит `src/phone_page.h`).
* Правила репозитория: коммиты прямо в `main`, перед пушем `git pull --rebase` (CI тоже пушит в `main`).
  Ветка `bluepill` хранит старую версию на STM32 Blue Pill.
