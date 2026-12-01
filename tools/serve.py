#!/usr/bin/env python3
"""
Локальный сервер для веб-страницы разбора смены.

    python tools/serve.py            # http://localhost:8000
    python tools/serve.py 8080       # другой порт
    python tools/serve.py --live shifts/smena.csv   # живой режим без платы: смена из файла
                                                     # «идёт» заново в реальном времени по /live
Без --live /live отдаёт живой поток из shifts/.live.csv, который пишет tools/wokwi_dump.py
(Wokwi или плата по USB): страница показывает идущую смену.

Раздаёт папку web/ и отдаёт смены из shifts/ тем же API, что будет у ESP32:
    GET /shifts         список смен JSON: [{"id", "name", "size", "mtime"}], новые сверху
    GET /shift?id=NAME  текст выгрузки (CSV)
    GET /live?s=&t=     живой режим (с ключом --live), формат как у ESP32, см. src/modem.cpp
    POST /replay        пересчёт смены с ESP32: JSON {"name", "journal", "raw" (base64)} → полная
                        выгрузка CSV (tools/replay, тот же код, что на плате). Копия — в shifts/
Страница сама опрашивает /shifts, и новые файлы от tools/wokwi_dump.py
появляются в списке слева без перезагрузки. Нужен только стандартный Python.
"""
import base64
import json
import os
import sys
import time
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
WEB = os.path.join(ROOT, "web")
SHIFTS = os.path.join(ROOT, "shifts")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from replay_tool import replay  # noqa: E402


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


def live_from_file(sess, since):
    """Живой поток от wokwi_dump.py: файл .live.csv с строками L/CFG/TH/D/E/S текущей смены."""
    p = os.path.join(SHIFTS, ".live.csv")
    if not os.path.isfile(p) or time.time() - os.path.getmtime(p) > 30:
        return None   # поток давно молчит: старый файл не выдаём за идущую смену
    lines = [l.strip() for l in open(p, encoding="utf-8") if l.strip()]
    heads = [l for l in lines if l.startswith("L,")]
    if not heads:
        return None
    head = heads[-1].split(",")
    d = [l for l in lines if l.startswith("D,")]
    if d:   # время последнего отсчёта, а не секундного заголовка
        head[4] = d[-1].split(",")[1]
    fresh = sess != head[1]
    since = -1 if fresh else since
    out = [",".join(head)]
    if fresh:
        out += [l for l in lines if l.startswith(("CFG,", "TH,"))]
    out += [l for l in d if int(l.split(",")[1]) > since]
    ev = {}
    for l in lines:
        if l.startswith("E,"):
            ev[l.split(",")[1]] = l          # последнее состояние каждого нарушения
    out += list(ev.values())
    out += [l for l in lines if l.startswith("S,")][-1:]
    return "\r\n".join(out) + "\r\n"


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
        if not any(k.lower() == b"cache-control" for k in self._hdr_names()):
            # страница обновляется вместе с программой: браузер не должен держать старые app.js/dump.js
            self.send_header("Cache-Control", "no-cache")
        super().end_headers()

    def _hdr_names(self):
        return [l.split(b":", 1)[0] for l in getattr(self, "_headers_buffer", []) if b":" in l]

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
                    if name.lower().endswith((".csv", ".txt")) and not name.startswith(".") and os.path.isfile(p):
                        st = os.stat(p)
                        items.append({"id": name, "name": name, "size": st.st_size, "mtime": int(st.st_mtime)})
            items.sort(key=lambda x: x["mtime"], reverse=True)
            return self.send_json(200, items)
        if url.path == "/live":
            q = parse_qs(url.query)
            sess, since = (q.get("s") or [""])[0], int((q.get("t") or ["-1"])[0] or -1)
            text = live_response(sess, since) if LIVE else live_from_file(sess, since)
            if text is None:
                return self.send_json(404, {"error": "живой поток не идёт: запустите tools/wokwi_dump.py или serve.py --live файл.csv"})
            body = text.encode("utf-8")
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

    def do_OPTIONS(self):   # CORS: страница с другого адреса шлёт JSON
        self.send_response(204)
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.end_headers()

    def do_POST(self):
        if urlparse(self.path).path != "/replay":
            return self.send_json(404, {"error": "нет такого адреса"})
        try:
            n = int(self.headers.get("Content-Length") or 0)
            req = json.loads(self.rfile.read(n).decode("utf-8"))
            raw = base64.b64decode(req.get("raw") or "")
            journal = req.get("journal") or ""
            name = os.path.basename(str(req.get("name") or "smena")).rsplit(".", 1)[0] or "smena"
        except Exception as e:
            return self.send_json(400, {"error": f"плохой запрос: {e}"})
        if not raw:
            return self.send_json(400, {"error": "нет сырой записи"})
        out, msg = replay(raw, journal, log=lambda m: print(m, flush=True))
        if msg:
            print(f"[replay {name}] {msg}", flush=True)
        if not out:
            return self.send_json(500, {"error": f"пересчёт не удался: {msg}"})
        # копия на ноутбуке: смена с ESP32 останется, даже когда плата её сотрёт
        try:
            rdir = os.path.join(SHIFTS, "raw")
            os.makedirs(rdir, exist_ok=True)
            with open(os.path.join(rdir, f"esp_{name}.raw"), "wb") as f:
                f.write(raw)
            with open(os.path.join(rdir, f"esp_{name}.journal.csv"), "w", encoding="utf-8", newline="") as f:
                f.write(journal)
            with open(os.path.join(SHIFTS, f"esp_{name}.csv"), "w", encoding="utf-8", newline="") as f:
                f.write(out)
        except OSError as e:
            print(f"[replay {name}] не сохранить копию: {e}", flush=True)
        body = out.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/csv; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("X-Replay-Warning", base64.b64encode(msg.encode("utf-8")).decode() if msg else "")
        self.send_header("Access-Control-Expose-Headers", "X-Replay-Warning")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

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
