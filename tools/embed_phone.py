#!/usr/bin/env python3
"""web/phone/index.html (пульт для телефона) → src/phone_page.h, страница зашивается в прошивку ESP32.
Запускать после правки страницы:  python tools/embed_phone.py   (CI проверяет, что .h свежий)."""
import os, sys
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
SRC = os.path.join(ROOT, "web", "phone", "index.html")
DST = os.path.join(ROOT, "src", "phone_page.h")
html = open(SRC, encoding="utf-8").read()
if ")PAGE\"" in html:
    sys.exit("в странице встретился разделитель )PAGE\" — поменяйте его в embed_phone.py")
out = ("// Сгенерировано tools/embed_phone.py из web/phone/index.html — не править руками.\n"
       "#pragma once\n#include <pgmspace.h>\n"
       "static const char PHONE_PAGE[] PROGMEM = R\"PAGE(" + html + ")PAGE\";\n")
check = "--check" in sys.argv
old = open(DST, encoding="utf-8").read() if os.path.exists(DST) else ""
if check:
    sys.exit(0 if old == out else "src/phone_page.h устарел: запустите python tools/embed_phone.py")
with open(DST, "w", encoding="utf-8", newline="\n") as f:
    f.write(out)
print(f"{os.path.relpath(DST, ROOT)}: {len(html.encode('utf-8'))} байт страницы")
