#include <Wire.h>
#include <Adafruit_MCP23X17.h>
#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// =============== Config การเชื่อมต่อ ===============
#define WIFI_SSID           "iPhone Perch"
#define WIFI_PASSWORD       "00000000"
#define THINGSBOARD_SERVER  "demo.thingsboard.io"
#define THINGSBOARD_PORT    1883
#define TOKEN               "Qry9AW0kIXTgKYWW8smQ"

// =============== ไฟสถานะบนบอร์ด ESP32 ===============
#define LED_Status   25
#define LED_Error    33
#define LED_Builtin   2
#define LED_WiFi     27

// =============== MCP23017 ===============
// Float: INPUT_PULLUP → จมน้ำ = LOW, พ้นน้ำ = HIGH
// Relay: Active LOW → LOW = ON, HIGH = OFF
Adafruit_MCP23X17 mcp;
#define FLOAT_LOW       6   // 1.2 m
#define FLOAT_HIGH      7   // 1.5 m
#define RELAY_PUMP_IN   8   // ปั๊มน้ำเข้า
#define RELAY_PUMP_OUT  9   // ปั๊มน้ำออก

// =============== DS18B20 Temperature on pin 32 ===============
#define ONE_WIRE_BUS 32
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature sensors(&oneWire);
float currentTemperature = NAN;

// =============== Timing / ระบบ ===============
#define JSON_BUFFER_SIZE         512
#define MQTT_RECONNECT_DELAY     5000
#define STATUS_INTERVAL          2000
#define TELEMETRY_INTERVAL       5000
#define WIFI_RECHECK_INTERVAL   10000
#define FLOAT_DEBOUNCE_MS         500
#define FLOAT_TIMEOUT_MS        30000
#define TEMP_READ_INTERVAL      10000
#define STATUS_BLINK_INTERVAL    1000

// =============== ตัวแปรระบบ ===============
WiFiClient espClient;
PubSubClient mqttClient(espClient);

// Debounce float
unsigned long lastDebounceTime = 0;
bool lastFloatLowState  = HIGH;
bool lastFloatHighState = HIGH;
bool floatLowState  = HIGH;
bool floatHighState = HIGH;

// สถานะปั๊ม
bool pumpInState  = false;
bool pumpOutState = false;

// โหมดควบคุม
bool manualControl = false;  // false = AUTO, true = MANUAL

// สถานะเวลา
unsigned long lastStatusPrint   = 0;
unsigned long lastSend          = 0;
unsigned long lastWiFiCheck     = 0;
unsigned long lastTempRead      = 0;
unsigned long lastBlink         = 0;

// ความปลอดภัย float ไม่ตอบสนอง
unsigned long lastFloatResponse = 0;
bool floatFault = false;

// WiFi LED กระพริบเมื่อเชื่อมต่อ
unsigned long lastWiFiBlink = 0;
const unsigned long WIFI_BLINK_INTERVAL = 500; // 0.5 วินาที
bool wifiLedState = false;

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
    digitalWrite(LED_Builtin, !digitalRead(LED_Builtin)); // กระพริบระหว่าง connect
  }
  digitalWrite(LED_Builtin, LOW);
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected, IP: " + WiFi.localIP().toString());
  } else {
    Serial.println("\nWiFi connection FAILED");
  }
}

void publishAttributesImmediate() {
  if (!mqttClient.connected()) return;
  StaticJsonDocument<JSON_BUFFER_SIZE> doc;
  doc["pumpIn"]      = pumpInState ? "ON" : "OFF";
  doc["pumpOut"]     = pumpOutState ? "ON" : "OFF";
  doc["pumpInBool"]  = pumpInState;
  doc["pumpOutBool"] = pumpOutState;
  doc["controlMode"] = manualControl ? "manual" : "auto";
  doc["floatFault"]  = floatFault;
  if (!isnan(currentTemperature)) doc["temperature"] = currentTemperature;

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
    StaticJsonDocument<128> will;
    will["status"] = "offline";
    char willBuf[128];
    serializeJson(will, willBuf, sizeof(willBuf));

    String clientId = makeClientId();
    bool ok = mqttClient.connect(
      clientId.c_str(),
      TOKEN, "", "v1/devices/me/attributes",
      0, false, willBuf
    );

    if (ok) {
      Serial.println("Connected to ThingsBoard");
      mqttClient.subscribe("v1/devices/me/rpc/request/+");
      publishLWTOnline();
      publishAttributesImmediate();
      digitalWrite(LED_Error, LOW);
    } else {
      attempts++;
      Serial.print("Failed, rc="); Serial.println(mqttClient.state());
      if (attempts < 3) { 
        Serial.println("Retrying in 5 seconds...");
        delay(MQTT_RECONNECT_DELAY);
      }
    }
  }
}

// =============== Temperature ===============
void readTemperature() {
  sensors.requestTemperatures();
  float t = sensors.getTempCByIndex(0);
  if (t > -100 && t < 150) {
    currentTemperature = t;
    Serial.print("Temperature: "); Serial.print(currentTemperature); Serial.println(" °C");
  } else {
    Serial.println("Temperature sensor read error");
  }
}

// =============== Float Switches ===============
void readFloatSwitches() {
  bool currentFloatLow  = mcp.digitalRead(FLOAT_LOW);
  bool currentFloatHigh = mcp.digitalRead(FLOAT_HIGH);

  if (currentFloatLow != lastFloatLowState || currentFloatHigh != lastFloatHighState) {
    lastDebounceTime = millis();
  }

  if ((millis() - lastDebounceTime) > FLOAT_DEBOUNCE_MS) {
    if (currentFloatLow != floatLowState) {
      floatLowState = currentFloatLow;
      Serial.print("Float Low changed: ");
      Serial.println(floatLowState ? "EXPOSED (HIGH)" : "SUBMERGED (LOW)");
      lastFloatResponse = millis(); floatFault = false;
    }
    if (currentFloatHigh != floatHighState) {
      floatHighState = currentFloatHigh;
      Serial.print("Float High changed: ");
      Serial.println(floatHighState ? "EXPOSED (HIGH)" : "SUBMERGED (LOW)");
      lastFloatResponse = millis(); floatFault = false;
    }
  }

  lastFloatLowState  = currentFloatLow;
  lastFloatHighState = currentFloatHigh;
}

// =============== Logic AUTO Mode ===============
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
    Serial.println("WARNING: Invalid float combination. Fail-safe all OFF.");
  }

  bool changed = false;
  if (newPumpIn != pumpInState) {
    pumpInState = newPumpIn;
    mcp.digitalWrite(RELAY_PUMP_IN, pumpInState ? LOW : HIGH);
    changed = true;
  }
  if (newPumpOut != pumpOutState) {
    pumpOutState = newPumpOut;
    mcp.digitalWrite(RELAY_PUMP_OUT, pumpOutState ? LOW : HIGH);
    changed = true;
  }
  if (changed) publishAttributesImmediate();
}

// =============== Telemetry ===============
int calcWaterLevelPercent() {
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
    if (!isnan(currentTemperature)) {
      Serial.print("Temperature: "); Serial.print(currentTemperature); Serial.println(" °C");
    }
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
  doc["pumpInBool"]  = pumpInState;
  doc["pumpOutBool"] = pumpOutState;
  doc["controlMode"] = manualControl ? "manual" : "auto";
  doc["waterLevel"]  = calcWaterLevelPercent();
  doc["floatFault"]  = floatFault;
  if (!isnan(currentTemperature)) doc["temperature"] = currentTemperature;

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

  // ====== setPumpState (ทำงานเฉพาะโหมด MANUAL) ======
  if (strcmp(method, "setPumpState") == 0) {
    StaticJsonDocument<JSON_BUFFER_SIZE> resp;
    if (!manualControl) {
      resp["ok"] = false;
      resp["error"] = "Device is in AUTO mode. Switch to MANUAL first.";
    } else {
      bool in  = params["pumpIn"]  | false;
      bool out = params["pumpOut"] | false;
      pumpInState  = in;
      pumpOutState = out;
      mcp.digitalWrite(RELAY_PUMP_IN,  pumpInState  ? LOW : HIGH);
      mcp.digitalWrite(RELAY_PUMP_OUT, pumpOutState ? LOW : HIGH);
      publishAttributesImmediate();
      resp["ok"]      = true;
      resp["pumpIn"]  = pumpInState;
      resp["pumpOut"] = pumpOutState;
    }
    char buf[JSON_BUFFER_SIZE];
    size_t n = serializeJson(resp, buf, sizeof(buf));
    String responseTopic = "v1/devices/me/rpc/response/" + requestId;
    mqttClient.publish(responseTopic.c_str(), buf, n);
  }

  // ====== setControlMode ======
  else if (strcmp(method, "setControlMode") == 0) {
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
    if (manualControl) {
      safePumpOffAll();   // เข้าโหมด MANUAL → ปิดทุกปั๊มทันที
    } else {
      processWaterLevelLogic();  // กลับไป AUTO → ทำงานตาม float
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

  // ====== getStatus ======
  else if (strcmp(method, "getStatus") == 0 || strcmp(method, "checkStatus") == 0) {
    bool pumpInRunning  = (mcp.digitalRead(RELAY_PUMP_IN)  == LOW);
    bool pumpOutRunning = (mcp.digitalRead(RELAY_PUMP_OUT) == LOW);
    bool lowSubmerged   = (floatLowState  == LOW);
    bool highSubmerged  = (floatHighState == LOW);

    StaticJsonDocument<JSON_BUFFER_SIZE> resp;
    resp["pumpIn"]      = pumpInRunning;
    resp["pumpOut"]     = pumpOutRunning;
    resp["floatLow"]    = lowSubmerged;
    resp["floatHigh"]   = highSubmerged;
    resp["controlMode"] = manualControl ? "manual" : "auto";
    resp["manual"]      = manualControl;
    resp["waterLevel"]  = highSubmerged ? 100 : (lowSubmerged ? 50 : 0);
    resp["floatFault"]  = floatFault;
    if (!isnan(currentTemperature)) resp["temperature"] = currentTemperature;

    char buf[JSON_BUFFER_SIZE];
    size_t n = serializeJson(resp, buf, sizeof(buf));
    String responseTopic = "v1/devices/me/rpc/response/" + requestId;
    mqttClient.publish(responseTopic.c_str(), buf, n);
  }
}

// =============== Setup / Loop ===============
void setup() {
  Serial.begin(115200);
  Serial.println("\n=== Water Level Control (MCP23017 + ThingsBoard + DS18B20) ===");

  pinMode(LED_Status, OUTPUT);
  pinMode(LED_Error,  OUTPUT);
  pinMode(LED_Builtin,OUTPUT);
  pinMode(LED_WiFi,   OUTPUT);
  digitalWrite(LED_Status, LOW);
  digitalWrite(LED_Error,  LOW);
  digitalWrite(LED_Builtin,LOW);
  digitalWrite(LED_WiFi,   LOW);

  Wire.begin();
  if (!mcp.begin_I2C()) {
    Serial.println("Error: MCP23017 not found!");
    digitalWrite(LED_Error, HIGH);
    while (1) { delay(1000); }
  }
  Serial.println("MCP23017 initialized.");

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

  // DS18B20
  sensors.begin();
  readTemperature();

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
  Serial.println("- DS18B20  on GPIO32");
}

void loop() {
  unsigned long now = millis();

  // กระพริบไฟสถานะหลัก
  if (now - lastBlink > STATUS_BLINK_INTERVAL) {
    digitalWrite(LED_Status, !digitalRead(LED_Status));
    lastBlink = now;
  }

  // ตรวจ WiFi เป็นช่วงๆ และจัดการกระพริบ LED_WiFi
  if (now - lastWiFiCheck > WIFI_RECHECK_INTERVAL) {
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("WiFi disconnected. Reconnecting...");
      connectWiFi();
    }
    lastWiFiCheck = now;
  }
  if (WiFi.status() == WL_CONNECTED) {
    if (now - lastWiFiBlink > WIFI_BLINK_INTERVAL) {
      wifiLedState = !wifiLedState;
      digitalWrite(LED_WiFi, wifiLedState);
      lastWiFiBlink = now;
    }
  } else {
    digitalWrite(LED_WiFi, LOW);
  }

  // MQTT loop/reconnect + ไฟ Error
  if (!mqttClient.connected()) {
    digitalWrite(LED_Error, HIGH);
    reconnectMQTT();
  } else {
    mqttClient.loop();
    digitalWrite(LED_Error, floatFault ? HIGH : LOW); // fault → ติดไฟ error
  }

  // อ่าน float + คุมปั๊ม (เฉพาะโหมด AUTO)
  readFloatSwitches();
  if (!manualControl) {
    processWaterLevelLogic();
  }

  // อ่านอุณหภูมิเป็นช่วงๆ
  if (now - lastTempRead > TEMP_READ_INTERVAL) {
    readTemperature();
    lastTempRead = now;
  }

  // Safety float ไม่ตอบสนอง
  checkFloatSafety();

  // ส่ง Telemetry ทุก 5 วิ
  if (now - lastSend > TELEMETRY_INTERVAL) {
    sendTelemetry();
    lastSend = now;
  }

  // พิมพ์สถานะทุก 2 วิ
  printSystemStatus();

  delay(10);
}
