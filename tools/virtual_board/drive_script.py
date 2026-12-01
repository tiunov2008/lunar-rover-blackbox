#!/usr/bin/env python3
"""
Автопрогон виртуальной платы: «водитель» нажимает клавиши по сценарию через порт управления
платы (Serial-порт + 1, по умолчанию 4001): каждый байт — клавиша окна платы. Нужен, чтобы
проверить всю цепочку без человека: плата → мост wokwi_dump.py → serve.py → страница.

    python tools/virtual_board/drive_script.py        # плата на 4000, управление на 4001
"""
import socket, sys, time

args = [a for a in sys.argv[1:] if not a.isdigit()]
nums = [a for a in sys.argv[1:] if a.isdigit()]
PORT = (int(nums[0]) if nums else 4000) + 1
KIND = args[0] if args else "full"

# (пауза перед нажатием, с; клавиша). Сначала кнопка «Новая смена» — время смены идёт от неё.
LIFT = [
    (0, "N"),
    (3, "u"),                            # подняли на ~0.3 м
    (4, "u"),                            # ещё выше
    (4, "j"),                            # опустили
    (4, "w"), (0, "w"),                  # проехали
    (3, " "),
    (3, "u"), (4, "j"),
    (4, "E"),
]
FULL = [
    (0, "N"),
    (3, "w"), (0, "w"), (0, "w"),        # 0.3 м/с вперёд
    (4, "a"),                            # поворот налево 45°
    (3, "r"),                            # въезд в гору
    (4, "g"),                            # снова ровно
    (2, " "),                            # остановка
    (3, "u"), (0.5, "u"),                # подняли рукой ~0.6 м
    (4, "j"),                            # опустили
    (4, "z"),                            # резкий разгон — нарушение
    (2, "x"),                            # резкое торможение — нарушение
    (3, "t"),                            # крен 25°
    (3, "t"),
    (2, "E"),                            # кнопка «Завершить смену»
]
SCRIPT = LIFT if KIND == "lift" else FULL


def main():
    s = socket.create_connection(("127.0.0.1", PORT))
    print(f"Подключено к виртуальной плате :{PORT}. Сценарий {len(SCRIPT)} нажатий.")
    for pause, k in SCRIPT:
        time.sleep(pause)
        print(f"  клавиша {k!r}")
        s.sendall(k.lower().encode())
    time.sleep(1)
    s.close()


if __name__ == "__main__":
    main()
