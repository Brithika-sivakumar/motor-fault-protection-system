/*
 * ESP32_MotorMonitor.ino
 * Motor Fault Detection & Protection System - ESP32 gateway
 *
 *  - Reads lines from the STM32 on Serial2 (RX=GPIO16, TX=GPIO17, 115200):
 *        "I=<mA>,V=<mV>,T=<0.1degC>,F=<fault code>\n"
 *    Other lines (e.g. "DBG ...") are just printed to the Serial Monitor.
 *  - Uploads to ThingSpeak (min. 16 s apart):
 *        field1 = current (A), field2 = voltage (V), field3 = temperature (degC), field4 = fault code
 *        + channel "status" text when a fault is active (ThingSpeak notification)
 *  - Sends ONE email (ThingSpeak Alerts API) when the fault code becomes non-zero.
 *    It re-arms only after the STM32 reports F=0 again (i.e. after its RESET).
 *
 * Board: "ESP32 Dev Module" (esp32 core by Espressif)
 * Setup: copy secrets.example.h to secrets.h and fill in your credentials.
 */
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

// ======================= USER SETTINGS =======================
// Wi-Fi credentials and ThingSpeak keys live in secrets.h (not committed).
// Copy secrets.example.h -> secrets.h and fill in your values.
#include "secrets.h"

const unsigned long UPLOAD_PERIOD_MS  = 16000;   // ThingSpeak free: >= 15 s
const unsigned long EMAIL_RETRY_MS    = 30000;   // retry if email failed (no Wi-Fi etc.)
const unsigned long EMAIL_429_WAIT_MS = 5UL * 60UL * 1000UL; // ThingSpeak: 2 alerts / 30 min
const unsigned long WIFI_RETRY_MS     = 10000;
const unsigned long DATA_STALE_MS     = 40000;   // warn if STM32 silent this long
// =============================================================

#define STM_RX_PIN 16
#define STM_TX_PIN 17

struct MotorData {
  long currentmA;
  long voltagemV;
  long tempDeciC;
  int  fault;
};

static MotorData     latest = {0, 0, 0, 0};
static bool          haveData        = false;
static bool          uploadPending   = false;
static unsigned long lastRxMs        = 0;
static unsigned long lastUploadMs    = 0;
static bool          everUploaded    = false;

static int           prevFault       = 0;
static bool          emailPending    = false;
static int           emailFaultCode  = 0;
static MotorData     emailSnapshot;
static unsigned long nextEmailTryMs  = 0;

static unsigned long lastWifiAttempt = 0;
static bool          wifiWasUp       = false;

static char          rxBuf[128];
static size_t        rxLen = 0;

const char *faultName(int f) {
  switch (f) {
    case 0: return "NONE";
    case 1: return "OVER-CURRENT";
    case 2: return "OVER-VOLTAGE";
    case 3: return "UNDER-VOLTAGE";
    case 4: return "OVER-TEMPERATURE";
    default: return "UNKNOWN";
  }
}

// ---------------------------------------------------------------- Wi-Fi
void wifiStart() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.persistent(false);
  Serial.printf("[WiFi] Connecting to %s ...\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWifiAttempt = millis();
}

void wifiMaintain() {
  bool up = (WiFi.status() == WL_CONNECTED);
  if (up && !wifiWasUp) {
    Serial.printf("[WiFi] Connected, IP %s, RSSI %d dBm\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else if (!up && wifiWasUp) {
    Serial.println("[WiFi] Connection lost");
  }
  wifiWasUp = up;

  if (!up && millis() - lastWifiAttempt >= WIFI_RETRY_MS) {
    Serial.println("[WiFi] Reconnecting ...");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    lastWifiAttempt = millis();
  }
}

// ---------------------------------------------------------------- UART
void handleDataLine(const MotorData &d) {
  latest = d;
  haveData = true;
  uploadPending = true;
  lastRxMs = millis();

  Serial.printf("[STM32] I=%.3f A  V=%.2f V  T=%.1f C  F=%d (%s)\n",
                d.currentmA / 1000.0, d.voltagemV / 1000.0, d.tempDeciC / 10.0,
                d.fault, faultName(d.fault));

  if (d.fault != 0 && prevFault == 0) {
    emailPending   = true;
    emailFaultCode = d.fault;
    emailSnapshot  = d;
    nextEmailTryMs = millis();          // send now
    Serial.printf("[ALERT] Fault detected: %s -> email queued\n", faultName(d.fault));
  } else if (d.fault == 0 && prevFault != 0) {
    emailPending = false;               // STM32 was reset -> re-arm
    Serial.println("[ALERT] Fault cleared (STM32 reset) - email re-armed");
  }
  prevFault = d.fault;
}

void processLine(char *line) {
  size_t n = strlen(line);
  while (n && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = 0;
  if (n == 0) return;

  MotorData d;
  if (strncmp(line, "I=", 2) == 0 &&
      sscanf(line, "I=%ld,V=%ld,T=%ld,F=%d", &d.currentmA, &d.voltagemV,
             &d.tempDeciC, &d.fault) == 4 &&
      d.fault >= 0 && d.fault <= 4) {
    handleDataLine(d);
  } else {
    Serial.printf("[STM32 raw] %s\n", line);   // DBG lines, garbage, ...
  }
}

void readStm32() {
  while (Serial2.available()) {
    char c = (char)Serial2.read();
    if (c == '\n') {
      rxBuf[rxLen] = 0;
      processLine(rxBuf);
      rxLen = 0;
    } else if (rxLen < sizeof(rxBuf) - 1) {
      rxBuf[rxLen++] = c;
    } else {
      rxLen = 0;                         // overflow -> drop line
    }
  }
}

// ---------------------------------------------------------------- ThingSpeak
bool thingSpeakUpload(const MotorData &d) {
  String url = "http://api.thingspeak.com/update?api_key=";
  url += TS_WRITE_API_KEY;
  url += "&field1=" + String(d.currentmA / 1000.0, 3);
  url += "&field2=" + String(d.voltagemV / 1000.0, 2);
  url += "&field3=" + String(d.tempDeciC / 10.0, 1);
  url += "&field4=" + String(d.fault);
  if (d.fault != 0) {
    url += "&status=FAULT%20";
    url += faultName(d.fault);
  }

  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(url)) {
    Serial.println("[TS] http.begin failed");
    return false;
  }
  int code = http.GET();
  String body = http.getString();
  http.end();

  // ThingSpeak returns the new entry id, or "0" if the update was rejected
  if (code == 200 && body.toInt() > 0) {
    Serial.printf("[TS] Upload OK, entry %s\n", body.c_str());
    return true;
  }
  Serial.printf("[TS] Upload FAILED (HTTP %d, body '%s')\n", code, body.c_str());
  return false;
}

// returns HTTP code (202 = accepted)
int thingSpeakSendAlert(const MotorData &d) {
  char subject[61];
  snprintf(subject, sizeof(subject), "MOTOR FAULT: %s", faultName(d.fault));

  char body[400];
  snprintf(body, sizeof(body),
           "Motor stopped by protection relay.\\n"
           "Fault: %s (code %d)\\n"
           "Current: %.3f A\\nVoltage: %.2f V\\nTemperature: %.1f C\\n"
           "Press RESET on the STM32 Blue Pill after fixing the cause.",
           faultName(d.fault), d.fault,
           d.currentmA / 1000.0, d.voltagemV / 1000.0, d.tempDeciC / 10.0);

  String json = String("{\"subject\":\"") + subject + "\",\"body\":\"" + body + "\"}";

  WiFiClientSecure client;
  client.setInsecure();                 // skip certificate check (simple project setup)
  HTTPClient https;
  https.setTimeout(10000);
  if (!https.begin(client, "https://api.thingspeak.com/alerts/send")) {
    Serial.println("[MAIL] https.begin failed");
    return -1;
  }
  https.addHeader("Content-Type", "application/json");
  https.addHeader("ThingSpeak-Alerts-API-Key", TS_ALERTS_API_KEY);
  int code = https.POST(json);
  String resp = https.getString();
  https.end();
  Serial.printf("[MAIL] Alert HTTP %d %s\n", code, resp.c_str());
  return code;
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.println("=== Motor Fault Monitor (ESP32) ===");

  Serial2.begin(115200, SERIAL_8N1, STM_RX_PIN, STM_TX_PIN);
  wifiStart();
}

void loop() {
  readStm32();
  wifiMaintain();
  bool online = (WiFi.status() == WL_CONNECTED);

  // 1) Email alert - once per fault
  if (emailPending && online && (long)(millis() - nextEmailTryMs) >= 0) {
    int code = thingSpeakSendAlert(emailSnapshot);
    if (code == 202 || code == 200) {
      emailPending = false;
      Serial.println("[MAIL] Email alert accepted by ThingSpeak");
    } else if (code == 429) {
      nextEmailTryMs = millis() + EMAIL_429_WAIT_MS;
      Serial.println("[MAIL] Rate-limited (2 alerts / 30 min) - retry in 5 min");
    } else {
      nextEmailTryMs = millis() + EMAIL_RETRY_MS;
    }
  }

  // 2) ThingSpeak upload - newest data, at most every 16 s
  if (uploadPending && online &&
      (!everUploaded || millis() - lastUploadMs >= UPLOAD_PERIOD_MS)) {
    lastUploadMs = millis();
    everUploaded = true;
    if (thingSpeakUpload(latest)) {
      uploadPending = false;
    }
  }

  // 3) Link check
  static unsigned long lastStaleWarn = 0;
  if (millis() - (haveData ? lastRxMs : 0) > DATA_STALE_MS &&
      millis() - lastStaleWarn > DATA_STALE_MS) {
    lastStaleWarn = millis();
    Serial.println("[STM32] No data line received for 40 s - check UART wiring / GND / STM32 power");
  }

  delay(5);
}
