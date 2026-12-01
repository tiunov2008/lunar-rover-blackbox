#!/usr/bin/env python3
"""
Локальный сервер для веб-страницы разбора смены.

    python tools/serve.py            # http://localhost:8000
    python tools/serve.py 8080       # другой порт

Раздаёт папку web/ и отдаёт смены из shifts/ тем же API, что будет у ESP32:
    GET /shifts         список смен JSON: [{"id", "name", "size", "mtime"}], новые сверху
    GET /shift?id=NAME  текст выгрузки (CSV)
Страница сама опрашивает /shifts, и новые файлы от tools/wokwi_dump.py
появляются в списке слева без перезагрузки. Нужен только стандартный Python.
"""
import json
import os
import sys
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
WEB = os.path.join(ROOT, "web")
SHIFTS = os.path.join(ROOT, "shifts")


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=WEB, **kwargs)

    def end_headers(self):
        self.send_header("Access-Control-Allow-Origin", "*")  # как у ESP32: страница может жить на другом адресе
        super().end_headers()

    def send_json(self, code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        url = urlparse(self.path)
        if url.path == "/shifts":
            items = []
            if os.path.isdir(SHIFTS):
                for name in os.listdir(SHIFTS):
                    p = os.path.join(SHIFTS, name)
                    if name.lower().endswith((".csv", ".txt")) and os.path.isfile(p):
                        st = os.stat(p)
                        items.append({"id": name, "name": name, "size": st.st_size, "mtime": int(st.st_mtime)})
            items.sort(key=lambda x: x["mtime"], reverse=True)
            return self.send_json(200, items)
        if url.path == "/shift":
            name = (parse_qs(url.query).get("id") or [""])[0]
            p = os.path.join(SHIFTS, os.path.basename(name))
            if not name or not os.path.isfile(p):
                return self.send_json(404, {"error": "нет такой смены"})
            with open(p, "rb") as f:
                body = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "text/csv; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)
            return
        return super().do_GET()

    def log_message(self, fmt, *args):
        if "/shifts" not in self.path:  # опрос списка не засоряет вывод
            super().log_message(fmt, *args)


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8000
    os.makedirs(SHIFTS, exist_ok=True)
    srv = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    print(f"Страница: http://localhost:{port}   смены из {SHIFTS}")
    print("Остановить: Ctrl+C")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
