// Управление лазерным модулем KY-008 с ESP32 DevKit V1 (30 pin)
//
// Подключение KY-008:  S -> D13 (GPIO13),  "-" -> GND,  средний вывод не нужен.
// Лазер светит, когда на D13 высокий уровень (3,3 В).
//
// Управление (любой способ):
//   1) Serial 115200 (Монитор порта / PuTTY):
//        1 - включить, 0 - выключить, t - переключить,
//        b - мигать (b200 = период 200 мс), s - состояние, ? - справка
//   2) Кнопка BOOT на плате: короткое нажатие переключает лазер.
//   3) Wi-Fi: сеть "Laser-ESP32", пароль 12345678, страница http://192.168.4.1
// Синий светодиод на плате (GPIO2) повторяет состояние лазера.

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>

static const int LASER_PIN = 13;   // D13
static const int LED_PIN   = 2;    // встроенный синий светодиод
static const int BOOT_PIN  = 0;    // кнопка BOOT

static const char *AP_SSID = "Laser-ESP32";
static const char *AP_PASS = "12345678";

enum Mode { OFF, ON, BLINK };
static Mode mode = OFF;
static uint32_t blinkPeriod = 500;  // мс, полный период
static bool out = false;

WebServer server(80);

static void apply(bool v) {
  out = v;
  digitalWrite(LASER_PIN, v ? HIGH : LOW);
  digitalWrite(LED_PIN, v ? HIGH : LOW);
}

static const char *modeName() {
  return mode == ON ? "ON" : mode == BLINK ? "BLINK" : "OFF";
}

static void setMode(Mode m) {
  mode = m;
  if (m == ON) apply(true);
  if (m == OFF) apply(false);
  Serial.printf("Лазер: %s", modeName());
  if (m == BLINK) Serial.printf(" (период %u мс)", (unsigned)blinkPeriod);
  Serial.println();
}

static void help() {
  Serial.println(F("Команды: 1 вкл, 0 выкл, t переключить, b мигать (b200 = 200 мс), s состояние"));
  Serial.printf("Wi-Fi: %s / %s -> http://%s\n", AP_SSID, AP_PASS,
                WiFi.softAPIP().toString().c_str());
}

static void command(String c) {
  c.trim();
  if (!c.length()) return;
  char k = c[0];
  if (k == '1') setMode(ON);
  else if (k == '0') setMode(OFF);
  else if (k == 't' || k == 'T') setMode(mode == OFF ? ON : OFF);
  else if (k == 'b' || k == 'B') {
    long p = c.substring(1).toInt();
    if (p >= 20 && p <= 10000) blinkPeriod = p;
    setMode(BLINK);
  } else if (k == 's' || k == 'S') setMode(mode);
  else help();
}

static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html lang="ru"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Лазер</title>
<style>body{font-family:sans-serif;background:#111;color:#eee;text-align:center;margin:0;padding:24px}
button{font-size:22px;width:80%;max-width:320px;padding:18px;margin:8px;border:0;border-radius:12px;color:#fff}
#on{background:#c62828}#off{background:#444}#bl{background:#ef6c00}
#st{font-size:26px;margin:16px}</style></head><body>
<h2>Лазер ESP32</h2><div id="st">...</div>
<button id="on" onclick="go('1')">Включить</button><br>
<button id="off" onclick="go('0')">Выключить</button><br>
<button id="bl" onclick="go('b'+document.getElementById('p').value)">Мигать</button><br>
период, мс: <input id="p" type="number" value="500" min="20" max="10000" style="width:90px;font-size:18px">
<script>
function show(t){document.getElementById('st').textContent='Состояние: '+t}
function go(c){fetch('/cmd?c='+encodeURIComponent(c)).then(r=>r.text()).then(show)}
fetch('/state').then(r=>r.text()).then(show);
</script></body></html>)HTML";

static void setupWeb() {
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  server.on("/", [] { server.send_P(200, "text/html; charset=utf-8", PAGE); });
  server.on("/state", [] { server.send(200, "text/plain", modeName()); });
  server.on("/cmd", [] {
    command(server.arg("c"));
    server.send(200, "text/plain", modeName());
  });
  server.begin();
}

void setup() {
  pinMode(LASER_PIN, OUTPUT);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BOOT_PIN, INPUT_PULLUP);
  apply(false);
  Serial.begin(115200);
  delay(200);
  Serial.println(F("\nЛазер ESP32: готов (D13)"));
  setupWeb();
  help();
}

void loop() {
  static String line;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') { command(line); line = ""; }
    else if (line.length() < 32) line += ch;
    // одиночные символы без Enter тоже работают
    if (line.length() == 1 && strchr("10tTsS", line[0])) { command(line); line = ""; }
  }

  // кнопка BOOT: переключение по нажатию (с антидребезгом)
  static bool lastBtn = true;
  static uint32_t tBtn = 0;
  bool b = digitalRead(BOOT_PIN);
  if (b != lastBtn && millis() - tBtn > 40) {
    tBtn = millis();
    lastBtn = b;
    if (!b) setMode(mode == OFF ? ON : OFF);
  }

  if (mode == BLINK) {
    static uint32_t tBlink = 0;
    if (millis() - tBlink >= blinkPeriod / 2) { tBlink = millis(); apply(!out); }
  }

  server.handleClient();
}
