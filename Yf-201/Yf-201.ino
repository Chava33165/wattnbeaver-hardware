/*
 * WattBeaver — Sensor de Agua YF-201 con ESP32-C3 SuperMini
 *
 * Hardware:
 *   GPIO 4  → YF-201 signal (interrupción RISING)
 *   GPIO 0  → LED Rojo   (RGB externo, cátodo común)
 *   GPIO 1  → LED Verde
 *   GPIO 2  → LED Azul
 *   GPIO 5  → Botón reset (INPUT_PULLUP, activo en LOW)
 *
 * Librerías requeridas (instalar en Arduino IDE):
 *   - ArduinoJson by Benoit Blanchon
 *
 * Board: ESP32C3 Dev Module
 */

#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>

// ─── Pines ────────────────────────────────────────────────────────────────────
#define FLOW_PIN    4
#define LED_R       0
#define LED_G       1
#define LED_B       2
#define BUTTON_PIN  5

// ─── Constantes ───────────────────────────────────────────────────────────────
#define FIRMWARE_VERSION  "2.0.0"
#define PULSES_PER_LITER  450.0f        // YF-S201: 7.5 Hz/(L/min) × 60s = 450 pulsos/litro
#define PUBLISH_INTERVAL  5000          // ms entre publicaciones HTTP
#define WIFI_TIMEOUT_MS   30000         // 30s para conectar WiFi
#define RESET_HOLD_MS     5000          // 5s pulsación para factory reset

// ─── Estados ──────────────────────────────────────────────────────────────────
enum DeviceState {
  STATE_AP_MODE,
  STATE_CONNECTING_WIFI,
  STATE_RUNNING,
  STATE_ERROR
};

// ─── Variables globales ───────────────────────────────────────────────────────
DeviceState currentState = STATE_AP_MODE;

// Sensor
volatile uint32_t pulseCount = 0;
float totalLiters = 0.0f;
unsigned long lastPublish = 0;

// Device ID
char deviceId[20];

// Credenciales (desde NVS)
char wifiSsid[64];
char wifiPass[64];
char serverUrl[128];
char apiKey[64];

// WiFi / HTTP
WebServer   server(80);
Preferences prefs;

// LED / timing
unsigned long ledTimer     = 0;
bool          ledState     = false;
float         breathValue  = 0.0f;
float         breathDir    = 0.01f;

// Botón
unsigned long buttonPressStart = 0;
bool          buttonHeld       = false;

// Reconexión
unsigned long wifiConnectStart = 0;

// ─── ISR Sensor ───────────────────────────────────────────────────────────────
void IRAM_ATTR onPulse() {
  pulseCount++;
}

// ─── LED helpers ──────────────────────────────────────────────────────────────
void setLed(int r, int g, int b) {
  // RGB externo cátodo común: HIGH = encendido
  digitalWrite(LED_R, r > 0 ? HIGH : LOW);
  digitalWrite(LED_G, g > 0 ? HIGH : LOW);
  digitalWrite(LED_B, b > 0 ? HIGH : LOW);
}

void setLedPwm(int r, int g, int b) {
  analogWrite(LED_R, r);
  analogWrite(LED_G, g);
  analogWrite(LED_B, b);
}

// Actualiza LED según estado (llamar en loop, no bloqueante)
void updateLed() {
  unsigned long now = millis();

  switch (currentState) {
    case STATE_AP_MODE:
      // Blanco pulsante (breathing)
      breathValue += breathDir;
      if (breathValue >= 1.0f || breathValue <= 0.0f) breathDir = -breathDir;
      {
        int v = (int)(breathValue * 200);
        setLedPwm(v, v, v);
      }
      break;

    case STATE_CONNECTING_WIFI:
      // Amarillo blink 300ms
      if (now - ledTimer >= 300) {
        ledTimer = now;
        ledState = !ledState;
        if (ledState) setLed(1, 1, 0); else setLed(0, 0, 0);
      }
      break;

    case STATE_RUNNING:
      // Verde sólido (el flash azul se hace en publishData)
      setLed(0, 1, 0);
      break;

    case STATE_ERROR:
      // Rojo blink rápido 200ms
      if (now - ledTimer >= 200) {
        ledTimer = now;
        ledState = !ledState;
        if (ledState) setLed(1, 0, 0); else setLed(0, 0, 0);
      }
      break;
  }
}

// ─── Device ID ────────────────────────────────────────────────────────────────
void buildDeviceId() {
  // Usar eFuse MAC (disponible sin inicializar WiFi)
  uint64_t mac = ESP.getEfuseMac();
  uint8_t* m = (uint8_t*)&mac;
  snprintf(deviceId, sizeof(deviceId), "yf201_%02x%02x%02x", m[3], m[4], m[5]);
  Serial.printf("Device ID: %s\n", deviceId);
}

// ─── NVS ──────────────────────────────────────────────────────────────────────
bool loadCredentials() {
  prefs.begin("wattnbeaver", true);
  String s = prefs.getString("ssid", "");
  prefs.end();
  if (s.isEmpty()) return false;

  prefs.begin("wattnbeaver", true);
  s.toCharArray(wifiSsid, sizeof(wifiSsid));
  prefs.getString("pass",       "").toCharArray(wifiPass,   sizeof(wifiPass));
  prefs.getString("server_url", "").toCharArray(serverUrl,  sizeof(serverUrl));
  prefs.getString("api_key",    "").toCharArray(apiKey,     sizeof(apiKey));
  prefs.end();

  Serial.printf("Credenciales cargadas: SSID=%s, Server=%s\n", wifiSsid, serverUrl);
  return true;
}

void saveCredentials(const char* ssid, const char* pass,
                     const char* srvUrl, const char* key,
                     const char* devId) {
  prefs.begin("wattnbeaver", false);
  prefs.putString("ssid",       ssid);
  prefs.putString("pass",       pass);
  prefs.putString("server_url", srvUrl);
  prefs.putString("api_key",    key);
  // Guardar device_id si viene del backend (opcional, sobreescribe el generado)
  if (strlen(devId) > 0) {
    prefs.putString("device_id", devId);
    strncpy(deviceId, devId, sizeof(deviceId) - 1);
  }
  prefs.end();
  Serial.println("Credenciales guardadas en NVS");
}

void factoryReset() {
  Serial.println("FACTORY RESET — borrando NVS y reiniciando");
  setLed(1, 0, 0);
  prefs.begin("wattnbeaver", false);
  prefs.clear();
  prefs.end();
  delay(1000);
  ESP.restart();
}

// ─── AP Mode ──────────────────────────────────────────────────────────────────
void startAPMode() {
  Serial.println("Iniciando modo AP...");
  currentState = STATE_AP_MODE;

  WiFi.disconnect(true);
  delay(100);
  WiFi.mode(WIFI_AP);

  char apSsid[30];
  uint8_t mac[6];
  WiFi.softAPmacAddress(mac);
  snprintf(apSsid, sizeof(apSsid), "WattBeaver-%02X%02X%02X",
           mac[3], mac[4], mac[5]);

  WiFi.softAPConfig(IPAddress(192, 168, 4, 1),
                    IPAddress(192, 168, 4, 1),
                    IPAddress(255, 255, 255, 0));
  WiFi.softAP(apSsid);

  Serial.printf("AP activo: SSID=%s, IP=192.168.4.1\n", apSsid);

  // HTTP endpoints
  server.on("/info", HTTP_GET, []() {
    StaticJsonDocument<128> doc;
    doc["device_id"] = deviceId;
    doc["type"]      = "water";
    doc["firmware"]  = FIRMWARE_VERSION;
    String json;
    serializeJson(doc, json);
    server.send(200, "application/json", json);
  });

  server.on("/configure", HTTP_POST, []() {
    if (!server.hasArg("plain")) {
      server.send(400, "application/json", "{\"error\":\"No body\"}");
      return;
    }

    StaticJsonDocument<384> doc;
    DeserializationError err = deserializeJson(doc, server.arg("plain"));
    if (err) {
      server.send(400, "application/json", "{\"error\":\"JSON invalido\"}");
      return;
    }

    const char* ssid   = doc["ssid"]       | "";
    const char* pass   = doc["password"]   | "";
    const char* srvUrl = doc["server_url"] | "https://wattnbeaver-api.wattnbeaver.site/api/v1";
    const char* key    = doc["api_key"]    | "";
    const char* devId  = doc["device_id"]  | "";

    if (strlen(ssid) == 0 || strlen(key) == 0) {
      server.send(400, "application/json", "{\"error\":\"ssid y api_key requeridos\"}");
      return;
    }

    saveCredentials(ssid, pass, srvUrl, key, devId);
    server.send(200, "application/json", "{\"success\":true}");

    Serial.println("Configuracion recibida. Reiniciando...");
    delay(1000);
    ESP.restart();
  });

  server.on("/", HTTP_GET, []() {
    server.send(200, "text/plain", "WattBeaver Device — POST /configure para configurar");
  });

  server.begin();
}

// ─── STA Mode ─────────────────────────────────────────────────────────────────
void startSTAMode() {
  Serial.printf("Conectando a WiFi: %s\n", wifiSsid);
  currentState = STATE_CONNECTING_WIFI;
  wifiConnectStart = millis();

  WiFi.mode(WIFI_STA);
  WiFi.begin(wifiSsid, wifiPass);
}

// ─── NTP ──────────────────────────────────────────────────────────────────────
void initNtp() {
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  Serial.print("Sincronizando NTP");
  struct tm t;
  int tries = 0;
  while (!getLocalTime(&t) && tries < 20) {
    delay(500);
    Serial.print(".");
    tries++;
  }
  Serial.println(tries < 20 ? " OK" : " timeout (continuando sin NTP)");
}

String getTimestamp() {
  struct tm t;
  if (!getLocalTime(&t)) return "1970-01-01T00:00:00Z";
  char buf[25];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &t);
  return String(buf);
}

// ─── Publicar datos vía HTTP ──────────────────────────────────────────────────
void publishData() {
  // Leer y resetear conteo de forma segura
  noInterrupts();
  uint32_t pulses = pulseCount;
  pulseCount = 0;
  interrupts();

  // Calcular caudal: pulses en PUBLISH_INTERVAL ms
  float intervalMin = PUBLISH_INTERVAL / 60000.0f;
  float flowRate    = (pulses / PULSES_PER_LITER) / intervalMin; // L/min
  totalLiters      += (pulses / PULSES_PER_LITER);               // total acumulado

  StaticJsonDocument<128> doc;
  doc["device_id"] = deviceId;
  doc["flow"]      = round(flowRate * 100.0f) / 100.0f;
  doc["total"]     = round(totalLiters * 1000.0f) / 1000.0f;
  doc["timestamp"] = getTimestamp();

  String payload;
  serializeJson(doc, payload);

  String endpoint = String(serverUrl) + "/ingest/water";

  WiFiClientSecure client;
  client.setInsecure(); // Sin validación de certificado (aceptable para IoT local)

  HTTPClient https;
  https.begin(client, endpoint);
  https.addHeader("Content-Type", "application/json");
  https.addHeader("X-Device-Api-Key", apiKey);
  https.setTimeout(5000);

  int httpCode = https.POST(payload);

  if (httpCode == 200) {
    Serial.printf("HTTP OK → %s\n", payload.c_str());
    // Flash azul breve al publicar
    setLed(0, 0, 1);
    delay(100);
    setLed(0, 1, 0);
  } else if (httpCode == 401) {
    Serial.println("HTTP 401 — API Key invalida");
    currentState = STATE_ERROR;
  } else if (httpCode == 404) {
    Serial.println("HTTP 404 — Dispositivo no encontrado en el servidor");
    currentState = STATE_ERROR;
  } else if (httpCode == 429) {
    Serial.println("HTTP 429 — Rate limit, reducir frecuencia");
  } else {
    Serial.printf("HTTP error: %d\n", httpCode);
    currentState = STATE_ERROR;
  }

  https.end();
}

// ─── Botón ────────────────────────────────────────────────────────────────────
void handleButton() {
  bool pressed = (digitalRead(BUTTON_PIN) == LOW);

  if (pressed) {
    if (buttonPressStart == 0) buttonPressStart = millis();
    if (!buttonHeld && (millis() - buttonPressStart >= RESET_HOLD_MS)) {
      buttonHeld = true;
      factoryReset();
    }
  } else {
    buttonPressStart = 0;
    buttonHeld = false;
  }
}

// ─── Setup ────────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== WattBeaver YF-201 Firmware v2.0.0 ===");

  // GPIO
  pinMode(LED_R, OUTPUT);
  pinMode(LED_G, OUTPUT);
  pinMode(LED_B, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(FLOW_PIN, INPUT_PULLUP);

  setLed(0, 0, 0);

  // Interrupción sensor
  attachInterrupt(digitalPinToInterrupt(FLOW_PIN), onPulse, RISING);

  // Device ID desde MAC
  buildDeviceId();

  // Cargar credenciales guardadas (si existen)
  prefs.begin("wattnbeaver", true);
  String savedDevId = prefs.getString("device_id", "");
  prefs.end();
  if (savedDevId.length() > 0) {
    savedDevId.toCharArray(deviceId, sizeof(deviceId));
  }

  // Iniciar según si hay credenciales guardadas
  if (loadCredentials()) {
    startSTAMode();
  } else {
    startAPMode();
  }
}

// ─── Loop ─────────────────────────────────────────────────────────────────────
void loop() {
  handleButton();
  updateLed();

  switch (currentState) {

    case STATE_AP_MODE:
      server.handleClient();
      break;

    case STATE_CONNECTING_WIFI:
      if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("WiFi conectado. IP local: %s\n",
                      WiFi.localIP().toString().c_str());
        initNtp();
        Serial.println("Iniciando monitoreo HTTP...");
        currentState = STATE_RUNNING;
        lastPublish = millis();
      } else if (millis() - wifiConnectStart >= WIFI_TIMEOUT_MS) {
        Serial.println("WiFi timeout. Volviendo a AP mode.");
        startAPMode();
      }
      break;

    case STATE_RUNNING:
      // Verificar WiFi sigue conectado
      if (WiFi.status() != WL_CONNECTED) {
        Serial.println("WiFi desconectado. Reconectando...");
        startSTAMode();
        break;
      }

      // Publicar cada PUBLISH_INTERVAL ms
      if (millis() - lastPublish >= PUBLISH_INTERVAL) {
        lastPublish = millis();
        publishData();
      }
      break;

    case STATE_ERROR:
      // Intentar recuperar después de 10s
      delay(10000);
      if (WiFi.status() == WL_CONNECTED) {
        Serial.println("Reintentando desde ERROR...");
        currentState = STATE_RUNNING;
        lastPublish = millis();
      } else {
        startSTAMode();
      }
      break;
  }

  delay(10);
}
