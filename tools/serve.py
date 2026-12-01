#!/usr/bin/env python3
"""
Локальный сервер для веб-страницы разбора смены.

    python tools/serve.py            # http://localhost:8000
    python tools/serve.py 8080       # другой порт
    python tools/serve.py --live shifts/smena.csv   # живой режим без платы: смена из файла
                                                     # «идёт» заново в реальном времени по /live

Раздаёт папку web/ и отдаёт смены из shifts/ тем же API, что будет у ESP32:
    GET /shifts         список смен JSON: [{"id", "name", "size", "mtime"}], новые сверху
    GET /shift?id=NAME  текст выгрузки (CSV)
    GET /live?s=&t=     живой режим (с ключом --live), формат как у ESP32, см. src/modem.cpp
Страница сама опрашивает /shifts, и новые файлы от tools/wokwi_dump.py
появляются в списке слева без перезагрузки. Нужен только стандартный Python.
"""
import json
import os
import sys
import time
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
WEB = os.path.join(ROOT, "web")
SHIFTS = os.path.join(ROOT, "shifts")


LIVE = None  # (строки CFG/TH, отсчёты D, нарушения E, итог S) из файла для --live
LIVE_T0 = 0.0
LIVE_SESS = "1"


def load_live(path):
    lines = [l.strip() for l in open(path, encoding="utf-8") if l.strip()]
    cfg = [l for l in lines if l.startswith(("CFG,", "TH,"))]
    d = [l for l in lines if l.startswith("D,")]
    e = [l for l in lines if l.startswith("E,")]
    s = [l for l in lines if l.startswith("S,")]
    return cfg, d, e, s[-1] if s else None


def live_response(sess, since):
    """Что видит страница сейчас: смена из файла проигрывается с момента запуска сервера по кругу."""
    cfg, d, e, s = LIVE
    t_end = int(d[-1].split(",")[1]) if d else 0
    period = t_end + 5000  # после конца 5 с «закрытой» смены, потом заново
    loop_no, now = divmod(int((time.time() - LIVE_T0) * 1000), period)
    sess_id = f"{LIVE_SESS}.{loop_no}"
    fresh = sess != sess_id
    since = -1 if fresh else since
    ended = now >= t_end
    seen = [l for l in d if int(l.split(",")[1]) <= now]
    last_t = int(seen[-1].split(",")[1]) if seen else 0
    out = []
    score = 100
    for l in e:
        f = l.split(",")
        if int(f[2]) + int(f[7]) <= now:
            score = min(score, int(f[6]))
    out.append(f"L,{sess_id},{1 if ended else 0},{score},{last_t}")
    if fresh:
        out += cfg
    out += [l for l in seen[-64:] if int(l.split(",")[1]) > since]
    for l in e:
        f = l.split(",")
        if int(f[2]) + int(f[7]) <= now and (fresh or int(f[2]) + int(f[7]) + 3000 > since):
            out.append(l)
    if ended and s:
        out.append(s)
    return "\r\n".join(out) + "\r\n"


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
        if url.path == "/live":
            if not LIVE:
                return self.send_json(404, {"error": "живой режим: запустите с ключом --live файл.csv"})
            q = parse_qs(url.query)
            body = live_response((q.get("s") or [""])[0], int((q.get("t") or ["-1"])[0] or -1)).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)
            return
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
        if "/shifts" not in self.path and "/live" not in self.path:  # опросы не засоряют вывод
            super().log_message(fmt, *args)


def main():
    global LIVE, LIVE_T0
    args = sys.argv[1:]
    if "--live" in args:
        i = args.index("--live")
        LIVE = load_live(args[i + 1])
        LIVE_T0 = time.time()
        del args[i:i + 2]
        print(f"Живой режим: {sys.argv[sys.argv.index('--live') + 1]} проигрывается как идущая смена (/live)")
    port = int(args[0]) if args else 8000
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
