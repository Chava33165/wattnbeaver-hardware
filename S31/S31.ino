/*
 * WattBeaver — Sonoff S31 Custom Firmware
 * ESP8266/ESP8285
 *
 * Pines:
 *   GPIO0  → Botón (INPUT_PULLUP, activo en LOW) — factory reset
 *   GPIO12 → Relay (OUTPUT, HIGH = ON)
 *   GPIO13 → LED built-in (OUTPUT, LOW = ON)
 *   GPIO3  → CSE7766 data RX via hardware UART (4800 baud, 8E1)
 *
 * Librerías requeridas (instalar en Arduino IDE):
 *   - ArduinoJson by Benoit Blanchon
 *   - ESP8266 board support (https://arduino.esp8266.com/stable/package_esp8266com_index.json)
 *
 * Board: Generic ESP8266 Module
 */

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecure.h>
#include <EEPROM.h>
#include <ArduinoJson.h>
#include <time.h>

// ─── Pines ────────────────────────────────────────────────────────────────────
#define BUTTON_PIN   0
#define RELAY_PIN    12
#define LED_PIN      13

// ─── Constantes ───────────────────────────────────────────────────────────────
#define FIRMWARE_VERSION   "1.1.0"
#define PUBLISH_INTERVAL   5000      // ms entre publicaciones
#define WIFI_TIMEOUT_MS    30000     // timeout WiFi
#define RESET_HOLD_MS      5000      // ms para factory reset

// Calibración CSE7766 — validada contra datos reales del frame
// V_CAL: vRaw [2:4] / V_CAL = voltaje (funciona correctamente)
// I_CAL_INV: corriente real está en bytes [17:19] con relación INVERSA
//   → current = I_CAL_INV / iRaw2  (mayor iRaw2 = menos corriente)
//   → derivado de: Tasmota leyó 11.142A a 108V → a 98.36V ≈ 10.15A, iRaw2 = 4291
// I_NO_LOAD: si iRaw2 supera este umbral → sin carga → reportar 0
#define V_CAL       1950.0f
#define I_CAL_INV  43500.0f
#define I_NO_LOAD  1000000UL

// EEPROM
#define EEPROM_SIZE   512
#define EEPROM_MAGIC  0xAB

// ─── Config struct ────────────────────────────────────────────────────────────
struct Config {
  uint8_t magic;
  char    ssid[64];
  char    password[64];
  char    serverUrl[128];
  char    apiKey[64];
  char    deviceId[32];
};

// ─── Estados ──────────────────────────────────────────────────────────────────
enum DeviceState { STATE_AP_MODE, STATE_CONNECTING_WIFI, STATE_RUNNING, STATE_ERROR };

// ─── Globales ─────────────────────────────────────────────────────────────────
DeviceState currentState = STATE_AP_MODE;
Config      cfg;
char        deviceId[32];

float       g_voltage  = 0, g_current = 0, g_power = 0, g_energy = 0;
bool        g_hasReading = false;  // true después de la primera lectura válida del CSE7766
// Variables raw del CSE7766 — para página web de debug
uint8_t     g_statusByte = 0;
uint32_t    g_vRaw = 0, g_cRaw = 0, g_pRaw = 0;
uint8_t     g_lastFrame[24] = {0};  // copia del último frame completo
unsigned long lastPublish    = 0;
unsigned long wifiStart      = 0;
unsigned long buttonStart    = 0;
bool          buttonHeld     = false;

ESP8266WebServer server(80);

// ─── LED ──────────────────────────────────────────────────────────────────────
void setLed(bool on) { digitalWrite(LED_PIN, on ? LOW : HIGH); } // active LOW

unsigned long ledTimer = 0;
bool          ledState = false;

void updateLed() {
  unsigned long now = millis();
  switch (currentState) {
    case STATE_AP_MODE:
      if (now - ledTimer >= 500) { ledTimer = now; ledState = !ledState; setLed(ledState); }
      break;
    case STATE_CONNECTING_WIFI:
      if (now - ledTimer >= 200) { ledTimer = now; ledState = !ledState; setLed(ledState); }
      break;
    case STATE_RUNNING:
      setLed(true);
      break;
    case STATE_ERROR:
      if (now - ledTimer >= 100) { ledTimer = now; ledState = !ledState; setLed(ledState); }
      break;
  }
}

// ─── Device ID ────────────────────────────────────────────────────────────────
void buildDeviceId() {
  uint32_t id = ESP.getChipId();
  snprintf(deviceId, sizeof(deviceId), "s31_%06x", id & 0xFFFFFF);
}

// ─── EEPROM ───────────────────────────────────────────────────────────────────
bool loadConfig() {
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.get(0, cfg);
  EEPROM.end();
  return cfg.magic == EEPROM_MAGIC;
}

void saveConfig(const char* ssid, const char* pass,
                const char* url, const char* key, const char* devId) {
  cfg.magic = EEPROM_MAGIC;
  strncpy(cfg.ssid,      ssid,  sizeof(cfg.ssid) - 1);
  strncpy(cfg.password,  pass,  sizeof(cfg.password) - 1);
  strncpy(cfg.serverUrl, url,   sizeof(cfg.serverUrl) - 1);
  strncpy(cfg.apiKey,    key,   sizeof(cfg.apiKey) - 1);
  if (strlen(devId) > 0) {
    strncpy(cfg.deviceId, devId, sizeof(cfg.deviceId) - 1);
    strncpy(deviceId, devId, sizeof(deviceId) - 1);
  }
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.put(0, cfg);
  EEPROM.commit();
  EEPROM.end();
}

void factoryReset() {
  setLed(true);
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.put(0, Config{0});
  EEPROM.commit();
  EEPROM.end();
  delay(1000);
  ESP.restart();
}

// ─── CSE7766 ──────────────────────────────────────────────────────────────────
static uint8_t  cseBuf[24];
static uint8_t  cseIdx = 0;
static uint32_t cseEnergy = 0;        // acumulado del chip

bool readCSE7766() {
  static unsigned long lastByteMs = 0;
  unsigned long now = millis();

  // Fix #1: Resync si pasan >200ms sin completar frame (detecta desalineación)
  if (cseIdx > 0 && (now - lastByteMs) > 200) {
    cseIdx = 0;
  }

  while (Serial.available()) {
    uint8_t b = Serial.read();
    lastByteMs = millis();

    // Sincronizar al byte de header 0x55
    if (cseIdx == 0 && b != 0x55) continue;
    cseBuf[cseIdx++] = b;

    if (cseIdx < 24) continue;
    cseIdx = 0;

    // Verificar checksum (suma bytes 2..22)
    uint8_t sum = 0;
    for (int i = 2; i < 23; i++) sum += cseBuf[i];
    if (sum != cseBuf[23]) return false;

    // Fix #2: Leer byte de status (byte 1)
    // Bit 7: chip en calibración inicial → descartar frame
    // Bit 4 (LOUT): 1 = sin carga, el chip entrega coeficientes (no mediciones reales)
    uint8_t status = cseBuf[1];
    if (status & 0x80) return false;

    // Extraer valores raw
    uint32_t vRaw  = ((uint32_t)(cseBuf[2] & 0x0F) << 16) | ((uint32_t)cseBuf[3] << 8) | cseBuf[4];
    uint32_t cRaw  = ((uint32_t)(cseBuf[5] & 0x0F) << 16) | ((uint32_t)cseBuf[6] << 8) | cseBuf[7];
    uint32_t pRaw  = ((uint32_t)(cseBuf[8] & 0x0F) << 16) | ((uint32_t)cseBuf[9] << 8) | cseBuf[10];
    // Bytes [17:19]: medición real de corriente — relación INVERSA (mayor = menos corriente)
    uint32_t iRaw2 = ((uint32_t)cseBuf[17] << 16) | ((uint32_t)cseBuf[18] << 8) | cseBuf[19];

    if (vRaw == 0) return false;

    // Guardar raw para página web de debug
    g_statusByte = status;
    g_vRaw = vRaw; g_cRaw = cRaw; g_pRaw = pRaw;
    memcpy(g_lastFrame, cseBuf, 24);

    g_voltage = vRaw / V_CAL;

    // Corriente desde bytes [17:19] con fórmula inversa
    // iRaw2 muy alto = sin carga (chip en reposo), iRaw2 bajo = corriente real
    if (iRaw2 == 0 || iRaw2 > I_NO_LOAD) {
      g_current = 0.0f;
      g_power   = 0.0f;
    } else {
      g_current = I_CAL_INV / (float)iRaw2;
      g_power   = g_voltage * g_current;
    }

    g_hasReading = true;
    return true;
  }
  return false;
}

// ─── NTP + Timestamp ──────────────────────────────────────────────────────────
void initNtp() {
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  time_t now = time(nullptr);
  int tries = 0;
  while (now < 8 * 3600 * 2 && tries++ < 20) {
    delay(500);
    now = time(nullptr);
  }
}

String getTimestamp() {
  time_t now = time(nullptr);
  if (now < 8 * 3600 * 2) return "1970-01-01T00:00:00Z";
  struct tm t;
  gmtime_r(&now, &t);
  char buf[25];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &t);
  return String(buf);
}

// ─── HTTP Publish ─────────────────────────────────────────────────────────────
void publishData() {
  if (!g_hasReading) return;  // Esperar primera lectura válida del CSE7766

  StaticJsonDocument<128> doc;
  doc["device_id"] = deviceId;
  doc["power"]     = round(g_power   * 100.0f) / 100.0f;
  doc["voltage"]   = round(g_voltage * 100.0f) / 100.0f;
  doc["current"]   = round(g_current * 1000.0f) / 1000.0f;
  doc["timestamp"] = getTimestamp();

  String payload;
  serializeJson(doc, payload);

  String endpoint = String(cfg.serverUrl) + "/ingest/energy";

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient https;
  https.begin(client, endpoint);
  https.addHeader("Content-Type", "application/json");
  https.addHeader("X-Device-Api-Key", cfg.apiKey);
  https.setTimeout(5000);

  int code = https.POST(payload);
  if (code == 200) {
    setLed(false); delay(80); setLed(true);
  } else if (code == 401) {
    currentState = STATE_ERROR;
  } else if (code == 404) {
    currentState = STATE_ERROR;
  } else if (code == 429) {
    // Rate limit — no entrar en error, simplemente esperar
  } else if (code != 200) {
    currentState = STATE_ERROR;
  }
  https.end();
}

// ─── AP Mode ──────────────────────────────────────────────────────────────────
void startAPMode() {
  currentState = STATE_AP_MODE;
  WiFi.disconnect(true);
  delay(100);
  WiFi.mode(WIFI_AP);

  char apSsid[30];
  snprintf(apSsid, sizeof(apSsid), "WattBeaver-%s", deviceId + 4); // sin "s31_"
  WiFi.softAPConfig(IPAddress(192,168,4,1), IPAddress(192,168,4,1), IPAddress(255,255,255,0));
  WiFi.softAP(apSsid);

  server.on("/info", HTTP_GET, []() {
    StaticJsonDocument<128> doc;
    doc["device_id"] = deviceId;
    doc["type"]      = "energy";
    doc["firmware"]  = FIRMWARE_VERSION;
    String json; serializeJson(doc, json);
    server.send(200, "application/json", json);
  });

  server.on("/configure", HTTP_POST, []() {
    if (!server.hasArg("plain")) {
      server.send(400, "application/json", "{\"error\":\"No body\"}"); return;
    }
    StaticJsonDocument<384> doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "application/json", "{\"error\":\"JSON invalido\"}"); return;
    }
    const char* ssid   = doc["ssid"]       | "";
    const char* pass   = doc["password"]   | "";
    const char* url    = doc["server_url"] | "https://wattnbeaver-api.wattnbeaver.site/api/v1";
    const char* key    = doc["api_key"]    | "";
    const char* devId  = doc["device_id"]  | "";

    if (strlen(ssid) == 0 || strlen(key) == 0) {
      server.send(400, "application/json", "{\"error\":\"ssid y api_key requeridos\"}"); return;
    }
    saveConfig(ssid, pass, url, key, devId);
    server.send(200, "application/json", "{\"success\":true}");
    delay(500);
    ESP.restart();
  });

  server.on("/", HTTP_GET, []() {
    server.send(200, "text/plain", "WattBeaver S31 — POST /configure para configurar");
  });

  server.begin();
}

// ─── Botón ────────────────────────────────────────────────────────────────────
void handleButton() {
  bool pressed = (digitalRead(BUTTON_PIN) == LOW);
  if (pressed) {
    if (buttonStart == 0) buttonStart = millis();
    if (!buttonHeld && (millis() - buttonStart >= RESET_HOLD_MS)) {
      buttonHeld = true;
      factoryReset();
    }
  } else {
    buttonStart = 0;
    buttonHeld  = false;
  }
}

// ─── Setup ────────────────────────────────────────────────────────────────────
void setup() {
  // Serial se usa para CSE7766 — 4800 baud, 8E1
  Serial.begin(4800, SERIAL_8E1);

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(RELAY_PIN,  OUTPUT);
  pinMode(LED_PIN,    OUTPUT);

  digitalWrite(RELAY_PIN, HIGH); // Relay encendido al arrancar
  setLed(false);

  buildDeviceId();

  if (loadConfig()) {
    // Sobrescribir deviceId si había uno guardado
    if (cfg.deviceId[0] != '\0') strncpy(deviceId, cfg.deviceId, sizeof(deviceId));
    WiFi.mode(WIFI_STA);
    WiFi.begin(cfg.ssid, cfg.password);
    currentState   = STATE_CONNECTING_WIFI;
    wifiStart      = millis();
  } else {
    startAPMode();
  }
}

// ─── Loop ─────────────────────────────────────────────────────────────────────
void loop() {
  handleButton();
  updateLed();
  readCSE7766();

  switch (currentState) {

    case STATE_AP_MODE:
      server.handleClient();
      break;

    case STATE_CONNECTING_WIFI:
      if (WiFi.status() == WL_CONNECTED) {
        initNtp();
        // Página web de debug — abrir navegador con la IP del Sonoff
        server.on("/", HTTP_GET, []() {
          String html = "<!DOCTYPE html><html><head>"
            "<meta http-equiv='refresh' content='2'>"
            "<meta charset='utf-8'>"
            "<title>WattBeaver Debug</title>"
            "<style>body{font-family:monospace;padding:20px;background:#111;color:#0f0}"
            "table{border-collapse:collapse}td{padding:8px 20px;border:1px solid #333}"
            "th{padding:8px 20px;background:#222;color:#fff}</style></head><body>"
            "<h2>CSE7766 Debug</h2>";
          html += "<p>IP: " + WiFi.localIP().toString() + " | ID: " + String(deviceId) + "</p>";
          html += "<table><tr><th>Campo</th><th>Valor</th></tr>";
          html += "<tr><td>Status byte</td><td>0x" + String(g_statusByte, HEX) + "</td></tr>";
          html += "<tr><td>bit4 (LOUT)</td><td>" + String((g_statusByte >> 4) & 1) + "</td></tr>";
          html += "<tr><td>vRaw</td><td>" + String(g_vRaw) + "</td></tr>";
          html += "<tr><td>cRaw</td><td>" + String(g_cRaw) + "</td></tr>";
          html += "<tr><td>pRaw (fijo)</td><td>" + String(g_pRaw) + "</td></tr>";
          uint32_t iRaw2 = ((uint32_t)g_lastFrame[17] << 16) | ((uint32_t)g_lastFrame[18] << 8) | g_lastFrame[19];
          html += "<tr><td>iRaw2 [17:19]</td><td>" + String(iRaw2) + "</td></tr>";
          html += "<tr><td>Voltaje</td><td>" + String(g_voltage, 2) + " V</td></tr>";
          html += "<tr><td>Corriente</td><td>" + String(g_current, 3) + " A</td></tr>";
          html += "<tr><td>Potencia</td><td>" + String(g_power, 2) + " W</td></tr>";
          html += "</table><h3>Frame hex completo (24 bytes)</h3><p style='word-break:break-all'>";
          for (int i = 0; i < 24; i++) {
            char h[8];
            snprintf(h, sizeof(h), "[%d]%02X ", i, g_lastFrame[i]);
            html += h;
          }
          html += "</p><p style='color:#555'>Auto-refresh 2s</p></body></html>";
          server.send(200, "text/html", html);
        });
        server.begin();
        currentState = STATE_RUNNING;
        lastPublish  = millis();
      } else if (millis() - wifiStart >= WIFI_TIMEOUT_MS) {
        startAPMode();
      }
      break;

    case STATE_RUNNING:
      server.handleClient();
      if (WiFi.status() != WL_CONNECTED) {
        WiFi.begin(cfg.ssid, cfg.password);
        currentState = STATE_CONNECTING_WIFI;
        wifiStart    = millis();
        break;
      }
      if (millis() - lastPublish >= PUBLISH_INTERVAL) {
        lastPublish = millis();
        publishData();
      }
      break;

    case STATE_ERROR:
      delay(10000);
      if (WiFi.status() == WL_CONNECTED) {
        currentState = STATE_RUNNING;
        lastPublish  = millis();
      } else {
        WiFi.begin(cfg.ssid, cfg.password);
        currentState = STATE_CONNECTING_WIFI;
        wifiStart    = millis();
      }
      break;
  }

  delay(5);
}
