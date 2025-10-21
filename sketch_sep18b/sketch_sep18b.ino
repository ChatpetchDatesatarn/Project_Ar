#include <Wire.h>
#include <Adafruit_MCP23X17.h>
#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// =============== Config การเชื่อมต่อ ===============
#define WIFI_SSID           "iPhone Perch"
#define WIFI_PASSWORD       "00000000"
#define THINGSBOARD_SERVER  "demo.thingsboard.io"
#define THINGSBOARD_PORT    1883
#define TOKEN               "Qry9AW0kIXTgKYWW8smQ"

// =============== MCP23017 (ยึดพินตามสเก็ตช์ของพืช) ===============
// Float: INPUT_PULLUP → จมน้ำ = LOW, พ้นน้ำ = HIGH
// Relay: Active LOW → LOW = ON, HIGH = OFF
Adafruit_MCP23X17 mcp;
#define FLOAT_LOW       6   // 1.2 m
#define FLOAT_HIGH      7   // 1.5 m
#define RELAY_PUMP_IN   8   // ปั๊มน้ำเข้า
#define RELAY_PUMP_OUT  9   // ปั๊มน้ำออก

// =============== Timing / ระบบ ===============
#define JSON_BUFFER_SIZE         512
#define MQTT_RECONNECT_DELAY     5000
#define STATUS_INTERVAL          2000
#define TELEMETRY_INTERVAL       5000
#define WIFI_RECHECK_INTERVAL    10000
#define BLINK_INTERVAL           1000
#define FLOAT_DEBOUNCE_MS        50
#define FLOAT_TIMEOUT_MS         30000

// =============== ตัวแปรระบบ ===============
WiFiClient espClient;
PubSubClient mqttClient(espClient);

// Debounce float (อิงสเก็ตช์เดิมของพืช)
unsigned long lastDebounceTime = 0;
bool lastFloatLowState  = HIGH;
bool lastFloatHighState = HIGH;
bool floatLowState  = HIGH;
bool floatHighState = HIGH;

// สถานะปั๊ม (จำแบบ boolean ที่ “เปิด” = true)
bool pumpInState  = false;
bool pumpOutState = false;

// โหมดควบคุม
bool manualControl = false;  // false = AUTO, true = MANUAL

// สถานะเวลา/แสดงผล/ส่งข้อมูล
unsigned long lastStatusPrint   = 0;
unsigned long lastSend          = 0;
unsigned long lastBlink         = 0;
unsigned long lastWiFiCheck     = 0;

// ความปลอดภัย float ไม่ตอบสนอง
unsigned long lastFloatResponse = 0;
bool floatFault = false;

// =============== Utilities ===============
String makeClientId() {
  uint64_t id = ESP.getEfuseMac();
  char buf[32];
  snprintf(buf, sizeof(buf), "ESP32_WaterController_%04X", (uint16_t)(id & 0xFFFF));
  return String(buf);
}

void safePumpOffAll() {
  mcp.digitalWrite(RELAY_PUMP_IN,  HIGH);
  mcp.digitalWrite(RELAY_PUMP_OUT, HIGH);
  pumpInState  = false;
  pumpOutState = false;
}

// =============== WiFi / MQTT ===============
void connectWiFi() {
  Serial.print("Connecting to WiFi");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(250);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected, IP: " + WiFi.localIP().toString());
  } else {
    Serial.println("\nWiFi connection FAILED");
  }
}

void publishAttributesImmediate() {
  if (!mqttClient.connected()) return;
  StaticJsonDocument<JSON_BUFFER_SIZE> doc;
  doc["pumpIn"]      = pumpInState  ? "ON" : "OFF";
  doc["pumpOut"]     = pumpOutState ? "ON" : "OFF";
  doc["controlMode"] = manualControl ? "manual" : "auto";
  doc["floatFault"]  = floatFault;
  char buf[JSON_BUFFER_SIZE];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  mqttClient.publish("v1/devices/me/attributes", buf, n);
}

void publishLWTOnline() {
  if (!mqttClient.connected()) return;
  StaticJsonDocument<128> doc;
  doc["status"] = "online";
  char buf[128];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  mqttClient.publish("v1/devices/me/attributes", buf, n);
}

void setupMqtt() {
  mqttClient.setServer(THINGSBOARD_SERVER, THINGSBOARD_PORT);
  mqttClient.setBufferSize(JSON_BUFFER_SIZE);
}

void reconnectMQTT() {
  int attempts = 0;
  while (!mqttClient.connected() && attempts < 3) {
    Serial.println("Connecting to ThingsBoard...");

    // LWT: offline
    StaticJsonDocument<128> will;
    will["status"] = "offline";
    char willBuf[128];
    size_t willLen = serializeJson(will, willBuf, sizeof(willBuf));
    (void)willLen;

    String clientId = makeClientId();
    bool ok = mqttClient.connect(
      clientId.c_str(),
      TOKEN,                      // username (TB Access Token)
      "",                         // password
      "v1/devices/me/attributes", // willTopic
      0,                          // willQoS
      false,                      // willRetain
      willBuf                     // willMessage
    );

    if (ok) {
      Serial.println("Connected to ThingsBoard");
      mqttClient.subscribe("v1/devices/me/rpc/request/+");
      publishLWTOnline();
      publishAttributesImmediate();
    } else {
      attempts++;
      Serial.print("Failed, rc=");
      Serial.println(mqttClient.state());
      if (attempts < 3) {
        Serial.println("Retrying in 5 seconds...");
        delay(MQTT_RECONNECT_DELAY);
      }
    }
  }
}

// =============== Float → Relay (ตามสเก็ตช์ของพืช) ===============
void readFloatSwitches() {
  bool currentFloatLow  = mcp.digitalRead(FLOAT_LOW);
  bool currentFloatHigh = mcp.digitalRead(FLOAT_HIGH);

  if (currentFloatLow != lastFloatLowState || currentFloatHigh != lastFloatHighState) {
    lastDebounceTime = millis();
  }

  if ((millis() - lastDebounceTime) > FLOAT_DEBOUNCE_MS) {
    if (currentFloatLow != floatLowState) {
      floatLowState = currentFloatLow;
      Serial.print("Float Low (PIN "); Serial.print(FLOAT_LOW); Serial.print(") changed: ");
      Serial.println(floatLowState ? "EXPOSED (HIGH)" : "SUBMERGED (LOW)");
      lastFloatResponse = millis(); floatFault = false;
    }
    if (currentFloatHigh != floatHighState) {
      floatHighState = currentFloatHigh;
      Serial.print("Float High (PIN "); Serial.print(FLOAT_HIGH); Serial.print(") changed: ");
      Serial.println(floatHighState ? "EXPOSED (HIGH)" : "SUBMERGED (LOW)");
      lastFloatResponse = millis(); floatFault = false;
    }
  }

  lastFloatLowState  = currentFloatLow;
  lastFloatHighState = currentFloatHigh;
}

// ลอจิก 4 กรณี (ต่ำ/กลาง/สูง/ผิดปกติ) + เขียนรีเลย์ Active LOW
void processWaterLevelLogic() {
  bool newPumpIn  = pumpInState;
  bool newPumpOut = pumpOutState;

  if (floatLowState == HIGH && floatHighState == HIGH) {
    // ต่ำกว่า 1.2m → เติมน้ำเข้า
    newPumpIn  = true;
    newPumpOut = false;
  } else if (floatLowState == LOW && floatHighState == HIGH) {
    // 1.2–1.5m → ปิดทั้งคู่
    newPumpIn  = false;
    newPumpOut = false;
  } else if (floatLowState == LOW && floatHighState == LOW) {
    // สูงกว่า 1.5m → ระบายน้ำออก
    newPumpIn  = false;
    newPumpOut = true;
  } else {
    // ผิดปกติ → ปิดทั้งหมด
    newPumpIn  = false;
    newPumpOut = false;
    Serial.println("WARNING: Invalid float combination (LOW=EXPOSED, HIGH=SUBMERGED). Fail-safe all OFF.");
  }

  // อัปเดตรีเลย์ถ้ามีการเปลี่ยน
  if (newPumpIn != pumpInState) {
    pumpInState = newPumpIn;
    mcp.digitalWrite(RELAY_PUMP_IN, pumpInState ? LOW : HIGH);
    Serial.print("Pump In  -> "); Serial.println(pumpInState ? "ON" : "OFF");
  }
  if (newPumpOut != pumpOutState) {
    pumpOutState = newPumpOut;
    mcp.digitalWrite(RELAY_PUMP_OUT, pumpOutState ? LOW : HIGH);
    Serial.print("Pump Out -> "); Serial.println(pumpOutState ? "ON" : "OFF");
  }
}

// =============== Telemetry / Status ===============
int calcWaterLevelPercent() {
  // 0 / 50 / 100 ตามลูกลอย
  if (floatHighState == LOW) return 100;
  if (floatLowState  == LOW) return 50;
  return 0;
}

void printSystemStatus() {
  if (millis() - lastStatusPrint >= STATUS_INTERVAL) {
    lastStatusPrint = millis();
    Serial.println("\n=== System Status ===");
    Serial.print("Float Low  (1.2m): ");  Serial.println(floatLowState  ? "EXPOSED"   : "SUBMERGED");
    Serial.print("Float High (1.5m): ");  Serial.println(floatHighState ? "EXPOSED"   : "SUBMERGED");
    Serial.print("Water Level: ");         Serial.println(calcWaterLevelPercent());
    Serial.print("Pump In : ");            Serial.println(pumpInState  ? "ON" : "OFF");
    Serial.print("Pump Out: ");            Serial.println(pumpOutState ? "ON" : "OFF");
    Serial.print("Mode    : ");            Serial.println(manualControl ? "MANUAL" : "AUTO");
    Serial.print("Float Fault: ");         Serial.println(floatFault ? "YES" : "NO");
    Serial.println("====================\n");
  }
}

void sendTelemetry() {
  if (!mqttClient.connected()) return;
  StaticJsonDocument<JSON_BUFFER_SIZE> doc;
  doc["floatLow"]    = (floatLowState  == LOW) ? "SUBMERGED" : "EXPOSED";
  doc["floatHigh"]   = (floatHighState == LOW) ? "SUBMERGED" : "EXPOSED";
  doc["pumpIn"]      = pumpInState  ? "ON" : "OFF";
  doc["pumpOut"]     = pumpOutState ? "ON" : "OFF";
  doc["controlMode"] = manualControl ? "manual" : "auto";
  doc["waterLevel"]  = calcWaterLevelPercent();
  doc["floatFault"]  = floatFault;

  char json[JSON_BUFFER_SIZE];
  size_t n = serializeJson(doc, json, sizeof(json));
  mqttClient.publish("v1/devices/me/telemetry", json, n);
}

void pushFaultAttributeIfNeeded() {
  if (!mqttClient.connected()) return;
  StaticJsonDocument<128> doc;
  doc["floatFault"] = true;
  char buf[128];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  mqttClient.publish("v1/devices/me/attributes", buf, n);
}

// =============== Safety: float ไม่ตอบสนอง ===============
void checkFloatSafety() {
  // ถ้าไม่มี state change เกิน FLOAT_TIMEOUT_MS ให้ฟ้อง fault + ปิดปั๊ม
  if ((millis() - lastFloatResponse > FLOAT_TIMEOUT_MS) && !floatFault) {
    Serial.println("⚠️ Float switch unresponsive timeout. All pumps OFF.");
    safePumpOffAll();
    floatFault = true;
    pushFaultAttributeIfNeeded();
    publishAttributesImmediate();
  }
}

// =============== RPC Handler ===============
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String t = String(topic);
  if (!t.startsWith("v1/devices/me/rpc/request/")) return;
  String requestId = t.substring(26);

  StaticJsonDocument<JSON_BUFFER_SIZE> doc;
  DeserializationError err = deserializeJson(doc, payload, length);
  if (err) { Serial.printf("JSON parse error: %s\n", err.c_str()); return; }

  const char* method = doc["method"] | "";
  JsonVariant params = doc["params"];

  if (strcmp(method, "setPumpState") == 0) {
    // {"pumpIn":true/false, "pumpOut":true/false}
    bool in  = params["pumpIn"]  | false;
    bool out = params["pumpOut"] | false;

    manualControl = true;          // สั่งตรง → manual
    pumpInState  = in;
    pumpOutState = out;
    mcp.digitalWrite(RELAY_PUMP_IN,  pumpInState  ? LOW : HIGH);
    mcp.digitalWrite(RELAY_PUMP_OUT, pumpOutState ? LOW : HIGH);
    publishAttributesImmediate();

    StaticJsonDocument<JSON_BUFFER_SIZE> resp;
    resp["pumpIn"]  = pumpInState;
    resp["pumpOut"] = pumpOutState;
    char buf[JSON_BUFFER_SIZE];
    size_t n = serializeJson(resp, buf, sizeof(buf));
    String responseTopic = "v1/devices/me/rpc/response/" + requestId;
    mqttClient.publish(responseTopic.c_str(), buf, n);
  }

  else if (strcmp(method, "setControlMode") == 0) {
    // รองรับทั้ง {"manual":true/false} หรือ {"controlMode":"manual"/"auto"/"on"/"off"/true/false/1/0}
    bool manual = false;
    if (params.containsKey("manual")) {
      manual = params["manual"].as<bool>();
    } else if (params.containsKey("controlMode")) {
      if (params["controlMode"].is<const char*>()) {
        String m = String(params["controlMode"].as<const char*>());
        m.toLowerCase();
        manual = (m == "manual" || m == "on" || m == "true" || m == "1");
      } else if (params["controlMode"].is<bool>()) {
        manual = params["controlMode"].as<bool>();
      } else if (params["controlMode"].is<int>()) {
        manual = (params["controlMode"].as<int>() != 0);
      }
    } else if (params.is<bool>()) {
      manual = params.as<bool>();
    }

    manualControl = manual;
    if (!manualControl) {
      // กลับ AUTO → ประมวลผลตาม float ทันที
      processWaterLevelLogic();
    }
    publishAttributesImmediate();

    StaticJsonDocument<JSON_BUFFER_SIZE> resp;
    resp["controlMode"] = manualControl ? "manual" : "auto";
    resp["manual"]      = manualControl;
    char buf[JSON_BUFFER_SIZE];
    size_t n = serializeJson(resp, buf, sizeof(buf));
    String responseTopic = "v1/devices/me/rpc/response/" + requestId;
    mqttClient.publish(responseTopic.c_str(), buf, n);
  }

  else if (strcmp(method, "getStatus") == 0) {
    StaticJsonDocument<JSON_BUFFER_SIZE> resp;
    resp["floatLow"]    = (floatLowState  == LOW);
    resp["floatHigh"]   = (floatHighState == LOW);
    resp["pumpIn"]      = pumpInState;
    resp["pumpOut"]     = pumpOutState;
    resp["controlMode"] = manualControl ? "manual" : "auto";
    resp["manual"]      = manualControl;
    resp["waterLevel"]  = calcWaterLevelPercent();
    resp["floatFault"]  = floatFault;

    char buf[JSON_BUFFER_SIZE];
    size_t n = serializeJson(resp, buf, sizeof(buf));
    String responseTopic = "v1/devices/me/rpc/response/" + requestId;
    mqttClient.publish(responseTopic.c_str(), buf, n);
  }
}

// =============== Setup / Loop ===============
void setup() {
  Serial.begin(115200);
  Serial.println("\n=== Water Level Control (MCP23017 + ThingsBoard) ===");

  // I2C + MCP
  Wire.begin();
  if (!mcp.begin_I2C()) {
    Serial.println("Error: MCP23017 not found!");
    while (1) { delay(1000); }
  }
  Serial.println("MCP23017 initialized.");

  // ตั้งโหมดพิน
  mcp.pinMode(FLOAT_LOW,  INPUT_PULLUP);
  mcp.pinMode(FLOAT_HIGH, INPUT_PULLUP);
  mcp.pinMode(RELAY_PUMP_IN,  OUTPUT);
  mcp.pinMode(RELAY_PUMP_OUT, OUTPUT);
  safePumpOffAll();

  // เก็บสถานะเริ่มต้นของ float
  floatLowState  = mcp.digitalRead(FLOAT_LOW);
  floatHighState = mcp.digitalRead(FLOAT_HIGH);
  lastFloatLowState  = floatLowState;
  lastFloatHighState = floatHighState;
  lastFloatResponse  = millis();

  // WiFi + MQTT
  connectWiFi();
  setupMqtt();
  mqttClient.setCallback(mqttCallback);
  reconnectMQTT();

  Serial.println("System ready!");
  Serial.println("- LOW  (PIN 6)  → 1.2 m");
  Serial.println("- HIGH (PIN 7)  → 1.5 m");
  Serial.println("- Relay IN  (PIN 8)");
  Serial.println("- Relay OUT (PIN 9)");
}

void loop() {
  unsigned long now = millis();

  // WiFi ตรวจเป็นช่วงๆ
  if (now - lastWiFiCheck > WIFI_RECHECK_INTERVAL) {
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("WiFi disconnected. Reconnecting...");
      connectWiFi();
    }
    lastWiFiCheck = now;
  }

  // MQTT loop/reconnect
  if (!mqttClient.connected()) {
    reconnectMQTT();
  } else {
    mqttClient.loop();
  }

  // อ่าน float + คุมปั๊ม
  readFloatSwitches();
  if (!manualControl) {
    processWaterLevelLogic();
  }

  // Safety float ไม่ตอบสนอง
  checkFloatSafety();

  // ส่ง Telemetry
  if (now - lastSend > TELEMETRY_INTERVAL) {
    sendTelemetry();
    lastSend = now;
  }

  // พิมพ์สถานะ
  printSystemStatus();

  delay(10);
}
