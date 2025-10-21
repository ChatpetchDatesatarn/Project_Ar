#include <Arduino.h>
#include <SPI.h>
#include <LoRa.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <limits.h>
#include <math.h>

// ---- WiFi / ThingsBoard ----
#define WIFI_SSID           "iPhone Perch"
#define WIFI_PASSWORD       "00000000"
#define THINGSBOARD_SERVER  "demo.thingsboard.io"
#define THINGSBOARD_PORT    1883
#define TOKEN               "Qry9AW0kIXTgKYWW8smQ"

// ---- LoRa pins/freq ----
#define LORA_SCK   18
#define LORA_MISO  19
#define LORA_MOSI  23
#define LORA_SS     5
#define LORA_RST   17
#define LORA_DIO0   4
#define LORA_FREQ  923E6

// ---- LED LoRa ----
#define LED_LORA   26
static inline void ledOn()      { digitalWrite(LED_LORA, HIGH); }
static inline void ledOff()     { digitalWrite(LED_LORA, LOW);  }
static inline void ledBlinkShort() { ledOff(); delay(100); ledOn(); }

// ---- Retry/Timeout ----
#define LORA_ACK_TIMEOUT_MS  1200UL
#define LORA_MAX_RETRY       3

WiFiClient espClient;
PubSubClient mqtt(espClient);

// ---- ACK tracking (optional debug) ----
String lastAck = "";
long   lastAckId = 0;

// ---- Utils ----
String makeClientId() {
  uint64_t id = ESP.getEfuseMac();
  char buf[32];
  snprintf(buf, sizeof(buf), "ESP32_LoRaGW_%04X", (uint16_t)(id & 0xFFFF));
  return String(buf);
}

void wifiConnect() {
  Serial.print("WiFi: connecting");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long t0 = millis();
  while (WiFi.status()!=WL_CONNECTED && millis()-t0<20000) {
    delay(250); Serial.print(".");
  }
  Serial.println(WiFi.status()==WL_CONNECTED ? " OK" : " FAIL");
  if (WiFi.status()==WL_CONNECTED) {
    Serial.print("IP: "); Serial.println(WiFi.localIP());
  }
}

void mqttConnect() {
  mqtt.setServer(THINGSBOARD_SERVER, THINGSBOARD_PORT);
  mqtt.setBufferSize(1024);
  while (!mqtt.connected()) {
    Serial.print("MQTT: connecting ... ");
    if (mqtt.connect(makeClientId().c_str(), TOKEN, "")) {
      Serial.println("OK");
      mqtt.subscribe("v1/devices/me/rpc/request/+");
      mqtt.publish("v1/devices/me/attributes", "{\"status\":\"online\"}");
    } else {
      Serial.printf("fail rc=%d, retry...\n", mqtt.state());
      delay(3000);
    }
  }
}

// ---- RPC reply ----
void replyRPC(const String& reqId, const String& json) {
  String topic = "v1/devices/me/rpc/response/" + reqId;
  mqtt.publish(topic.c_str(), json.c_str());
}

// ---- Small helpers: string parse ----
static long readIntField(const String& s, const char* key, long defVal=0) {
  int k = s.indexOf(String("\"")+key+"\":");
  if (k < 0) return defVal;
  int v = k + String("\"").length() + strlen(key) + 2;
  return (long) s.substring(v).toInt();
}
static float readFloatField(const String& s, const char* key, float defVal=NAN) {
  int k = s.indexOf(String("\"")+key+"\":");
  if (k < 0) return defVal;
  int v = k + String("\"").length() + strlen(key) + 2;
  return s.substring(v).toFloat();
}
static bool hasField(const String& s, const char* key, const char* value=nullptr) {
  String pattern = String("\"") + key + "\"";
  if (s.indexOf(pattern) < 0) return false;
  if (value) {
    String pv = String("\"") + value + "\"";
    return s.indexOf(pv) >= 0;
  }
  return true;
}

// ---- Forward telemetry prototype ----
void forwardTelemetryToTB(const String& s);

// ---- Command ID generator ----
static unsigned long cmdId = 100;
unsigned long nextCmdId() { return ++cmdId; }

// ---- Send LoRa command & wait ACK with retry ----
// cmdJson examples:
//   {"cmd":"mode","man":0/1,"id":123}
//   {"cmd":"pump","in":0/1,"out":0/1,"id":124}
//   {"cmd":"get","id":125}
String sendCmdWaitAckRetry(const String& cmdJson, unsigned long id) {
  for (int attempt = 1; attempt <= LORA_MAX_RETRY; ++attempt) {
    // send
    LoRa.beginPacket(); LoRa.print(cmdJson); LoRa.endPacket();
    Serial.printf("LoRa CMD sent (id=%lu) attempt %d/%d\n", id, attempt, LORA_MAX_RETRY);
    ledBlinkShort();

    // wait for ack
    unsigned long t0 = millis();
    while (millis() - t0 < LORA_ACK_TIMEOUT_MS) {
      mqtt.loop();  // keep MQTT alive
      int sz = LoRa.parsePacket();
      if (sz) {
        String s; while (LoRa.available()) s += (char)LoRa.read();
        ledBlinkShort();
        if (s.indexOf("\"ack\":") >= 0) {
          long aid = readIntField(s, "ack", -1);
          if (aid == (long)id) {
            Serial.printf("ACK received for id=%lu: %s\n", id, s.c_str());
            return s; // success
          } else {
            Serial.println("LoRa packet during wait (not our ACK) — will handle in loop()");
          }
        }
      }
      delay(1);
    }
    Serial.println("ACK timeout, retrying...");
  }
  return String(""); // all attempts failed
}

// ---- Forward Slave telemetry to ThingsBoard ----
// slave uplink: {"t":<seq>,"flL":0/1,"flH":0/1,"pIn":0/1,"pOut":0/1,"man":0/1,"wl":0/50/100,"tmp":25.4}
void forwardTelemetryToTB(const String& s) {
  auto asInt = [&](const char* shortKey, const char* name) -> String {
    long v = readIntField(s, shortKey, LONG_MIN);
    if (v != LONG_MIN) {
      String piece = "\""; piece += name; piece += "\":"; piece += String(v);
      return piece;
    }
    return String("");
  };
  auto asFloat = [&](const char* shortKey, const char* name) -> String {
    float v = readFloatField(s, shortKey, NAN);
    if (!isnan(v)) {
      String piece = "\""; piece += name; piece += "\":"; piece += String(v, 1);
      return piece;
    }
    return String("");
  };

  String out = "{";
  bool first = true;
  auto addItem = [&](const String& piece) {
    if (piece.length()) {
      if (!first) out += ",";
      out += piece;
      first = false;
    }
  };

  addItem(asInt("t","seq"));
  addItem(asInt("flL","floatLow"));
  addItem(asInt("flH","floatHigh"));
  addItem(asInt("pIn","pumpIn"));
  addItem(asInt("pOut","pumpOut"));
  addItem(asInt("man","manual"));
  addItem(asInt("wl","waterLevel"));
  addItem(asFloat("tmp","temperature"));
  out += "}";

  mqtt.publish("v1/devices/me/telemetry", out.c_str());
}

// ---- MQTT RPC ----
void onMqtt(char* topic, byte* payload, unsigned int len) {
  String t = topic;
  String reqId = t.substring(String("v1/devices/me/rpc/request/").length());
  String body((char*)payload, len);

  // method
  String method;
  int mpos = body.indexOf("\"method\"");
  if (mpos >= 0) {
    int q1 = body.indexOf('"', mpos + 8);
    int q2 = body.indexOf('"', q1 + 1);
    if (q1 >= 0 && q2 > q1) method = body.substring(q1 + 1, q2);
  }

  if (method == "setControlMode") {
    bool manual = (body.indexOf("\"manual\":true") >= 0) ||
                  (body.indexOf("\"controlMode\":\"manual\"") >= 0) ||
                  (body.indexOf("\"controlMode\":true") >= 0);
    unsigned long id = nextCmdId();
    String cmd = String("{\"cmd\":\"mode\",\"man\":") + (manual?1:0) + ",\"id\":" + id + "}";
    String ack = sendCmdWaitAckRetry(cmd, id);
    if (ack.length()) replyRPC(reqId, ack);
    else replyRPC(reqId, "{\"ok\":false,\"err\":\"no_ack\"}");
  }
  else if (method == "setPumpState") {
    bool in  = (body.indexOf("\"pumpIn\":true")  >= 0);
    bool out = (body.indexOf("\"pumpOut\":true") >= 0);
    unsigned long id = nextCmdId();
    String cmd = String("{\"cmd\":\"pump\",\"in\":") + (in?1:0) +
                 ",\"out\":" + (out?1:0) + ",\"id\":" + id + "}";
    String ack = sendCmdWaitAckRetry(cmd, id);
    if (ack.length()) replyRPC(reqId, ack);
    else replyRPC(reqId, "{\"ok\":false,\"err\":\"no_ack\"}");
  }
  else if (method == "getStatus") {
    unsigned long id = nextCmdId();
    String cmd = String("{\"cmd\":\"get\",\"id\":") + id + "}";
    String ack = sendCmdWaitAckRetry(cmd, id);
    if (ack.length()) replyRPC(reqId, ack);
    else replyRPC(reqId, "{\"ok\":false,\"err\":\"no_ack\"}");
  }
  else {
    replyRPC(reqId, "{\"ok\":false,\"err\":\"unknown_method\"}");
  }
}

void setup() {
  Serial.begin(115200);
  delay(50);
  Serial.println("\n[MASTER] Booting...");

  // LED
  pinMode(LED_LORA, OUTPUT);
  ledOff();

  // LoRa
  SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_SS);
  LoRa.setPins(LORA_SS, LORA_RST, LORA_DIO0);
  if (!LoRa.begin(LORA_FREQ)) {
    Serial.println("ERROR: LoRa init failed");
    // error blink
    while (1) { ledOn(); delay(500); ledOff(); delay(500); }
  }
  LoRa.enableCrc();
  // LoRa optional robustness:
  // LoRa.setSpreadingFactor(9);
  // LoRa.setSignalBandwidth(125E3);
  // LoRa.setCodingRate4(5);

  ledOn(); // LoRa ready
  Serial.println("[MASTER] LoRa Ready @ 923 MHz");

  // WiFi + MQTT
  wifiConnect();
  mqtt.setCallback(onMqtt);
  mqttConnect();
  Serial.println("[MASTER] Ready.");
}

void loop() {
  if (WiFi.status()!=WL_CONNECTED) wifiConnect();
  if (!mqtt.connected()) mqttConnect();
  mqtt.loop();

  // รับ uplink จาก SLAVE แล้วส่งขึ้น TB
  int sz = LoRa.parsePacket();
  if (sz) {
    String s; while (LoRa.available()) s += (char)LoRa.read();
    ledBlinkShort();

    if (s.indexOf("\"ack\":") >= 0) {
      long aid = readIntField(s, "ack", -1);
      lastAckId = aid; lastAck = s;
      Serial.printf("Recv ACK (id=%ld): %s\n", aid, s.c_str());
      // sendCmdWaitAckRetry() จะเป็นคน replyRPC เอง
    } else {
      Serial.println("Recv Uplink: " + s);
      forwardTelemetryToTB(s);
    }
  }
}
