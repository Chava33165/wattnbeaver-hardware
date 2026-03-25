# WattBeaver — Hardware DIY

Firmwares para construir tus propios sensores de energía y agua y conectarlos a la app **WattBeaver**.

Con menos de $10 USD en materiales puedes monitorear en tiempo real:
- ⚡ **Consumo eléctrico** — con un Sonoff S31 flasheado con firmware personalizado
- 💧 **Consumo de agua** — con un ESP32-C3 SuperMini + sensor YF-S201

---

## Repositorios relacionados

| Repo | Descripción |
|------|-------------|
| [wattnbeaver](https://github.com/salvaromanez/wattnbeaver) | App móvil Flutter (iOS/Android) |
| [wattnbeaver-backend](https://github.com/salvaromanez/wattnbeaver-backend) | API REST + MQTT backend (Node.js) |
| **wattnbeaver-hardware** | Firmwares Arduino para sensores (este repo) |

---

## Índice

1. [Sensor de Energía — Sonoff S31](#sensor-de-energía--sonoff-s31)
2. [Sensor de Agua — YF-201 + ESP32-C3](#sensor-de-agua--yf-201--esp32-c3)
3. [Registrar dispositivos en la app](#registrar-dispositivos-en-la-app)
4. [Configuración por AP Mode](#configuración-por-ap-mode)
5. [Solución de problemas](#solución-de-problemas)

---

## Sensor de Energía — Sonoff S31

El **Sonoff S31** es un enchufe inteligente con un ESP8266 y un chip medidor de energía CSE7766 en su interior. Con este firmware personalizado envía lecturas de potencia, voltaje y corriente a WattBeaver cada 5 segundos.

### Materiales necesarios

| Material | Precio aprox. |
|----------|--------------|
| Sonoff S31 (enchufe inteligente) | $10–15 USD |
| Programador USB-Serial CH340 o FTDI (3.3V) | $3–5 USD |
| Cables dupont (jumpers) × 4 | $1 USD |

> **Importante:** El programador USB-Serial **debe trabajar a 3.3V**, no a 5V. Un programador a 5V puede dañar el ESP8266.

### Abrir el Sonoff S31

1. Desconecta el S31 de la corriente.
2. Retira los **4 tornillos** de la parte trasera (debajo de las etiquetas adhesivas).
3. Separa las dos mitades de la carcasa con cuidado.
4. Verás la PCB con los pines de programación marcados en la serigrafía.

### Pines de programación (UART)

```
Sonoff S31 PCB  →  Programador USB-Serial
    3.3V        →       3.3V
    GND         →       GND
    TX          →       RX
    RX          →       TX
    GPIO0       →       GND  (solo durante el flash)
```

> **Para entrar en modo flash:** mantén presionado el **botón del S31** mientras conectas el USB al ordenador, O bien conecta GPIO0 a GND antes de enchufar.

### Configurar Arduino IDE para ESP8266

1. Abre Arduino IDE → **Archivo → Preferencias**
2. En "Gestor de URLs adicionales de tarjetas" añade:
   ```
   https://arduino.esp8266.com/stable/package_esp8266com_index.json
   ```
3. Ve a **Herramientas → Placa → Gestor de tarjetas**, busca `esp8266` e instala el paquete de **ESP8266 Community**.
4. Instala la librería **ArduinoJson** by Benoit Blanchon (versión 6.x):
   - **Herramientas → Administrar bibliotecas** → buscar `ArduinoJson` → instalar v6.

### Configuración de la placa

| Ajuste | Valor |
|--------|-------|
| Placa | Generic ESP8266 Module |
| Upload Speed | 115200 |
| CPU Frequency | 80 MHz |
| Flash Size | 1M (no SPIFFS) |
| Reset Method | dtr (para CH340) |

### Flashear el firmware

1. Clona este repositorio o descarga `S31/S31.ino`.
2. Abre `S31/S31.ino` en Arduino IDE.
3. Conecta el programador al S31 con GPIO0 a GND (modo flash).
4. Selecciona el puerto COM correcto en **Herramientas → Puerto**.
5. Haz clic en **Subir** (botón con flecha →).
6. Cuando aparezca `Leaving... Hard resetting via RTS pin.`, desconecta GPIO0 de GND.

### Indicadores LED del S31

El LED integrado (activo en LOW) indica el estado del dispositivo:

| Patrón LED | Estado |
|------------|--------|
| Parpadeo lento (500ms) | Modo AP — esperando configuración WiFi |
| Parpadeo rápido (200ms) | Conectando a WiFi |
| Luz fija encendida | Funcionando correctamente |
| Parpadeo muy rápido (100ms) | Error (WiFi caído o API key inválida) |
| Apagado breve (80ms) | Dato enviado correctamente al servidor |

### Pinout interno del S31 (referencia)

```
GPIO0  → Botón (INPUT_PULLUP, activo en LOW) — factory reset al mantener 5s
GPIO3  → CSE7766 RX (UART 4800 baud, 8E1) — chip medidor de energía
GPIO12 → Relay (HIGH = ON)
GPIO13 → LED built-in (LOW = ON)
```

---

## Sensor de Agua — YF-201 + ESP32-C3

El sensor **YF-S201** (también llamado YF-201) es un caudalímetro de efecto Hall que genera pulsos proporcionales al flujo de agua. El firmware calcula el caudal en L/min y el volumen acumulado en litros, y los envía a WattBeaver cada 5 segundos.

### Materiales necesarios

| Material | Precio aprox. |
|----------|--------------|
| ESP32-C3 SuperMini | $3–5 USD |
| Sensor de flujo YF-S201 / YF-201 | $2–4 USD |
| LED RGB de cátodo común (5mm) | $0.50 USD |
| Resistencias 220Ω × 3 | $0.10 USD |
| Botón pulsador (opcional, para reset) | $0.20 USD |
| Protoboard + cables dupont | $2 USD |
| Caja impermeable (para montaje final) | $3–8 USD |

**Total aproximado: $10–20 USD**

### Diagrama de conexiones

```
YF-S201              ESP32-C3 SuperMini
  VCC    ───────────  3.3V
  GND    ───────────  GND
  Signal ───────────  GPIO 4

LED RGB (cátodo común)
  Cátodo (GND largo) ─ GND
  R (rojo)   ──[220Ω]── GPIO 0
  G (verde)  ──[220Ω]── GPIO 1
  B (azul)   ──[220Ω]── GPIO 2

Botón reset (opcional)
  Pin 1  ───────────  GPIO 5
  Pin 2  ───────────  GND
```

> **Nota sobre el YF-S201:** Este sensor está diseñado para 5–18V, pero funciona correctamente a 3.3V para la señal de datos. Algunos usuarios alimentan el sensor desde el pin 5V del ESP32-C3 si disponen de él (cuando se alimenta por USB). La señal de salida es compatible directamente con los 3.3V del GPIO 4.

### Especificaciones del sensor YF-S201

| Parámetro | Valor |
|-----------|-------|
| Voltaje de operación | 5–18V (señal compatible con 3.3V) |
| Rango de flujo | 1–30 L/min |
| Precisión | ±3% |
| Pulsos por litro | 450 pulsos/litro |
| Presión máxima | 1.75 MPa |
| Temperatura máxima | 80°C |

### Configurar Arduino IDE para ESP32-C3

1. Abre Arduino IDE → **Archivo → Preferencias**
2. En "Gestor de URLs adicionales de tarjetas" añade:
   ```
   https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
   ```
3. Ve a **Herramientas → Placa → Gestor de tarjetas**, busca `esp32` e instala el paquete de **ESP32 by Espressif** (versión 2.x o 3.x).
4. Instala la librería **ArduinoJson** by Benoit Blanchon (versión 6.x).

### Configuración de la placa

| Ajuste | Valor |
|--------|-------|
| Placa | ESP32C3 Dev Module |
| USB CDC On Boot | Enabled (para ver Serial por USB) |
| Upload Speed | 921600 |
| CPU Frequency | 160 MHz |

### Flashear el firmware

1. Clona este repositorio o descarga `Yf-201/Yf-201.ino`.
2. Conecta el ESP32-C3 SuperMini por USB-C al ordenador.
3. Abre `Yf-201/Yf-201.ino` en Arduino IDE.
4. Selecciona el puerto COM correcto.
5. Haz clic en **Subir**.

> El ESP32-C3 SuperMini entra automáticamente en modo flash — no hace falta mantener ningún botón.

### Indicadores LED RGB del sensor de agua

| Color / Patrón | Estado |
|----------------|--------|
| Blanco pulsante (breathing) | Modo AP — esperando configuración |
| Amarillo parpadeando (300ms) | Conectando a WiFi |
| Verde sólido | Funcionando correctamente |
| Flash azul breve | Dato enviado correctamente al servidor |
| Rojo parpadeando rápido (200ms) | Error |

---

## Registrar dispositivos en la app

Antes de configurar el WiFi en el sensor, necesitas registrarlo en WattBeaver para obtener su **API Key**:

1. Abre la app WattBeaver en tu teléfono.
2. Ve a la sección **Dispositivos**.
3. Pulsa **"Vincular dispositivo"**.
4. Completa el formulario:
   - **Nombre:** el nombre que quieras (ej. "Cocina" o "Ducha")
   - **Tipo:** Energía (para S31) o Agua (para YF-201)
5. La app mostrará el **API Key** del dispositivo. **Cópialo**, lo necesitarás en el siguiente paso.

---

## Configuración por AP Mode

Cuando el sensor arranca por primera vez (o después de un factory reset), crea una red WiFi propia para recibir la configuración.

### Pasos para configurar

1. **Conecta tu teléfono o PC a la red WiFi del sensor:**
   - El nombre de la red será `WattBeaver-XXXXXX` (donde XXXXXX son los últimos bytes de la MAC)
   - No tiene contraseña

2. **Envía la configuración** haciendo un POST HTTP a `http://192.168.4.1/configure`:

   **Con curl (terminal):**
   ```bash
   curl -X POST http://192.168.4.1/configure \
     -H "Content-Type: application/json" \
     -d '{
       "ssid": "NombreDeTuWiFi",
       "password": "ContraseñaDeTuWiFi",
       "server_url": "https://wattnbeaver-api.wattnbeaver.site/api/v1",
       "api_key": "TU_API_KEY_AQUI"
     }'
   ```

   **Con Postman o cualquier cliente HTTP:**
   - Método: `POST`
   - URL: `http://192.168.4.1/configure`
   - Body (JSON):
   ```json
   {
     "ssid": "NombreDeTuWiFi",
     "password": "ContraseñaDeTuWiFi",
     "server_url": "https://wattnbeaver-api.wattnbeaver.site/api/v1",
     "api_key": "TU_API_KEY_AQUI"
   }
   ```

3. El sensor responderá `{"success": true}` y se reiniciará automáticamente conectándose a tu WiFi.

### Parámetros de configuración

| Campo | Requerido | Descripción |
|-------|-----------|-------------|
| `ssid` | Sí | Nombre de tu red WiFi |
| `password` | No | Contraseña WiFi (dejar vacío si es red abierta) |
| `server_url` | No | URL base del backend (por defecto la pública) |
| `api_key` | Sí | API Key obtenida desde la app |

### Factory Reset

Para borrar la configuración y volver a AP Mode:
- **S31:** Mantén presionado el botón físico del enchufe durante **5 segundos**.
- **YF-201:** Mantén presionado el botón de reset (GPIO 5) durante **5 segundos**.

El LED parpadeará indicando que se borró la configuración y el dispositivo se reiniciará en modo AP.

---

## Verificar que funciona

Una vez configurado:

1. El LED pasa a **verde sólido** (YF-201) o **luz fija** (S31).
2. En el **Dashboard de WattBeaver** aparecerán datos en tiempo real:
   - Potencia actual en Watts (energía)
   - Caudal en L/min (agua)
3. Los datos históricos estarán disponibles en las pantallas de Energía y Agua.

---

## Solución de problemas

| Síntoma | Causa probable | Solución |
|---------|---------------|----------|
| LED rojo parpadeando rápido | API Key inválida o dispositivo no registrado | Verifica el API Key en la app y haz factory reset |
| El sensor no aparece en red WiFi | No entró en AP Mode | Haz factory reset (botón 5s) |
| La red `WattBeaver-XXXXXX` desaparece | El sensor se conectó o entró en error | Reconecta al WiFi normal y revisa la app |
| Datos de energía en 0W | Sin carga conectada en el S31, o calibración | Normal si no hay ningún dispositivo enchufado |
| Datos de agua siempre en 0 | Sensor YF-201 sin flujo o conexión suelta | Verifica el GPIO 4 y que haya agua fluyendo |
| S31 LED apagado | El relay está en ON pero el LED está bajo | Normal — LED activo en LOW significa encendido |

### Ver logs de debug (S31)

Mientras el S31 esté conectado a WiFi, abre un navegador en la misma red y ve a:
```
http://<IP_DEL_S31>/
```
Verás una página con los valores raw del CSE7766 actualizándose cada 2 segundos.

---

## Estructura del repositorio

```
wattnbeaver-hardware/
├── README.md           ← Esta guía
├── S31/
│   └── S31.ino         ← Firmware Sonoff S31 (energía)
└── Yf-201/
    └── Yf-201.ino      ← Firmware sensor YF-201 (agua)
```

---

## Licencia

MIT — Libre para uso personal y educativo.
