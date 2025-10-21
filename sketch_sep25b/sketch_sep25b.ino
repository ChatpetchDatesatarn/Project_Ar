#include <Wire.h>
#include <Adafruit_MCP23X17.h>
#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// =============== คอนฟิกการเชื่อมต่อ ===============
// (แนะนำย้ายไป config.h และ .gitignore ไฟล์นั้น)
#define WIFI_SSID "iPhone Perch"
#define WIFI_PASSWORD "00000000"
#define TOKEN "Qry9AW0kIXTgKYWW8smQ"
#define THINGSBOARD_SERVER "demo.thingsboard.io"
#define THINGSBOARD_PORT 1883

// =============== พินของ LED แสดงสถานะ ===============
#define LED_Status   25
#define LED_Error    33
#define LED_Builtin   2
#define LED_WiFi     27

// =============== พินของลูกลอยและปั๊ม (ผ่าน MCP23017) ===============
#define FLOAT_LOW   8   // ลูกลอยล่าง (น้ำถึง=LOW)
#define FLOAT_HIGH  9   // ลูกลอยบน  (น้ำถึง=LOW)
#define PUMP_IN     7   // ปั๊มน้ำเข้า (Active LOW)
#define PUMP_OUT    6   // ปั๊มน้ำออก (Active LOW)

// =============== ค่าคงที่สำหรับไลบรารี/ระบบ ===============
#define MCP_ADDRESS 0x20
#define JSON_BUFFER_SIZE 256
#define MQTT_RECONNECT_DELAY 5000
#define STATUS_INTERVAL 2000
#define TELEMETRY_INTERVAL 5000

// =============== การเชื่อมต่อ ===============
WiFiClient espClient;
PubSubClient mqttClient(espClient);
Adafruit_MCP23X17 mcp;

// =============== ตัวแปรระบบ ===============
unsigned long lastSend = 0;
unsigned long lastStatusPrint = 0;
unsigned long lastBlink = 0;
unsigned long lastWiFiCheck = 0;

bool manualControl = false;  // false=AUTO, true=MANUAL

// เพื่อลดสแปมการอัปเดตสถานะ
bool lastPumpInState  = false; // true=ON
bool lastPumpOutState = false; // true=ON

// ความปลอดภัยลูกลอย/เซนเซอร์
unsigned long lastFloatResponse = 0;       // เวลาที่อ่าน float ได้ล่าสุด
const unsigned long FLOAT_TIMEOUT = 30000; // 30 วินาที
bool floatFault = false;

// -------- ฟังก์ชันเชื่อมต่อ WiFi --------
void connectWiFi() {
  Serial.print("Connecting to WiFi");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long startAttemptTime = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startAttemptTime < 20000) {
    delay(500);
    digitalWrite(LED_Builtin, !digitalRead(LED_Builtin));
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println();
    Serial.println("WiFi connected");
    Serial.println("IP address: " + WiFi.localIP().toString());
    digitalWrite(LED_WiFi, HIGH);
  } else {
    Serial.println();
    Serial.println("WiFi connection FAILED");
    digitalWrite(LED_WiFi, LOW);
  }
}

// -------- ฟังก์ชันอัปเดตสถานะปั๊มไป ThingsBoard (attributes) แบบทันที --------
// ส่งค่า pumpIn/pumpOut เป็น "ON"/"OFF" เพื่อใช้กับ Value Card (Entity)
void updatePumpStatusOnThingsBoard() {
  if (!mqttClient.connected()) return;

  bool pumpInRunning  = (mcp.digitalRead(PUMP_IN)  == LOW); // Active LOW
  bool pumpOutRunning = (mcp.digitalRead(PUMP_OUT) == LOW); // Active LOW

  StaticJsonDocument<JSON_BUFFER_SIZE> doc;
  doc["pumpIn"]  = pumpInRunning  ? "ON" : "OFF";
  doc["pumpOut"] = pumpOutRunning ? "ON" : "OFF";

  char buffer[JSON_BUFFER_SIZE];
  serializeJson(doc, buffer);
  // ใช้ attributes เพื่อให้แดชบอร์ดที่ bind กับ Attributes อัปเดตไว
  mqttClient.publish("v1/devices/me/attributes", buffer);
}

// -------- ฟังก์ชันเชื่อมต่อ MQTT --------
void reconnectMQTT() {
  int attempts = 0;
  while (!mqttClient.connected() && attempts < 3) {
    Serial.println("Connecting to ThingsBoard...");
    digitalWrite(LED_Error, HIGH);

    if (mqttClient.connect("ESP32_WaterController", TOKEN, NULL)) {
      Serial.println("Connected to ThingsBoard");
      digitalWrite(LED_Error, LOW);
      mqttClient.subscribe("v1/devices/me/rpc/request/+");
      // อัปเดตสถานะปั๊มทันทีหลังต่อสำเร็จ
      updatePumpStatusOnThingsBoard();
    } else {
      attempts++;
      Serial.print("Failed to connect to ThingsBoard, rc=");
      Serial.println(mqttClient.state());
      if (attempts < 3) {
        Serial.println("Retrying in 5 seconds...");
        delay(MQTT_RECONNECT_DELAY);
      }
    }
  }
}

// -------- ฟังก์ชันควบคุมปั๊มอัตโนมัติ --------
void controlPumps() {
  // อ่านลูกลอย (LOW = จมน้ำถึงระดับนั้น)
  bool lowFloatSubmerged  = (mcp.digitalRead(FLOAT_LOW)  == LOW);
  bool highFloatSubmerged = (mcp.digitalRead(FLOAT_HIGH) == LOW);

  // ตรรกะ 2 ลูกลอย
  if (!lowFloatSubmerged && !highFloatSubmerged) {
    // น้ำต่ำกว่าทั้ง 2 ระดับ -> เติมน้ำ (เปิดปั๊มเข้า)
    mcp.digitalWrite(PUMP_IN, LOW);   // ON
    mcp.digitalWrite(PUMP_OUT, HIGH); // OFF
  } else if (lowFloatSubmerged && !highFloatSubmerged) {
    // น้ำอยู่ระหว่าง LOW และ HIGH -> ปิดทุกปั๊ม
    mcp.digitalWrite(PUMP_IN, HIGH);  // OFF
    mcp.digitalWrite(PUMP_OUT, HIGH); // OFF
  } else if (lowFloatSubmerged && highFloatSubmerged) {
    // น้ำล้นถึง HIGH -> ระบายน้ำ (เปิดปั๊มออก)
    mcp.digitalWrite(PUMP_IN, HIGH);  // OFF
    mcp.digitalWrite(PUMP_OUT, LOW);  // ON
  } else {
    // กรณีอื่นๆ -> ปิดเพื่อความปลอดภัย
    mcp.digitalWrite(PUMP_IN, HIGH);
    mcp.digitalWrite(PUMP_OUT, HIGH);
  }

  // อัปเดตเวลาการตอบสนองของลูกลอย (ถือว่าอ่านได้)
  lastFloatResponse = millis();
  floatFault = false;

  // แจ้งสถานะไป TB เฉพาะเมื่อ "มีการเปลี่ยนแปลง" ลดสแปม
  bool nowPumpIn  = (mcp.digitalRead(PUMP_IN)  == LOW);
  bool nowPumpOut = (mcp.digitalRead(PUMP_OUT) == LOW);
  if (nowPumpIn != lastPumpInState || nowPumpOut != lastPumpOutState) {
    lastPumpInState  = nowPumpIn;
    lastPumpOutState = nowPumpOut;
    updatePumpStatusOnThingsBoard();
  }
}

// -------- ฟังก์ชันพิมพ์สถานะ Serial --------
void printStatus() {
  bool waterAboveLow  = (mcp.digitalRead(FLOAT_LOW)  == LOW);
  bool waterAboveHigh = (mcp.digitalRead(FLOAT_HIGH) == LOW);

  bool pumpInRunning  = (mcp.digitalRead(PUMP_IN)  == LOW);
  bool pumpOutRunning = (mcp.digitalRead(PUMP_OUT) == LOW);

  Serial.println("=== System Status ===");
  Serial.println("Float Switches:");
  Serial.println("  LOW : "  + String(waterAboveLow  ? "SUBMERGED" : "EXPOSED"));
  Serial.println("  HIGH: " + String(waterAboveHigh ? "SUBMERGED" : "EXPOSED"));
  Serial.println("Pump Status:");
  Serial.println("  Pump In : "  + String(pumpInRunning  ? "ON" : "OFF"));
  Serial.println("  Pump Out: " + String(pumpOutRunning ? "ON" : "OFF"));
  Serial.println("Control Mode: " + String(manualControl ? "MANUAL" : "AUTO"));
  Serial.println("WiFi: " + String(WiFi.status() == WL_CONNECTED ? "Connected" : "Disconnected"));
  Serial.println("MQTT: " + String(mqttClient.connected() ? "Connected" : "Disconnected"));
  Serial.println("Float Fault: " + String(floatFault ? "YES" : "NO"));
  Serial.println("====================");
}

// -------- ฟังก์ชันส่ง Telemetry ไป ThingsBoard (ทุก 5 วินาที) --------
void sendDataToThingsBoard() {
  if (!mqttClient.connected()) return;

  bool waterAboveLow  = (mcp.digitalRead(FLOAT_LOW)  == LOW);
  bool waterAboveHigh = (mcp.digitalRead(FLOAT_HIGH) == LOW);

  bool pumpInRunning  = (mcp.digitalRead(PUMP_IN)  == LOW);
  bool pumpOutRunning = (mcp.digitalRead(PUMP_OUT) == LOW);

  StaticJsonDocument<JSON_BUFFER_SIZE> doc;
  doc["floatLow"]   = waterAboveLow  ? "SUBMERGED" : "EXPOSED";
  doc["floatHigh"]  = waterAboveHigh ? "SUBMERGED" : "EXPOSED";
  doc["pumpIn"]     = pumpInRunning  ? "ON" : "OFF";   // ใช้กับ Value Card (Telemetry ก็ได้)
  doc["pumpOut"]    = pumpOutRunning ? "ON" : "OFF";
  doc["controlMode"]= manualControl ? "manual" : "auto";
  doc["waterLevel"] = waterAboveHigh ? 100 : (waterAboveLow ? 50 : 0);
  doc["floatFault"] = floatFault; // <<<<<<<<<<<<<< ใส่ตรงนี้ (ตามที่ถาม)

  char jsonBuffer[JSON_BUFFER_SIZE];
  serializeJson(doc, jsonBuffer);

  if (mqttClient.publish("v1/devices/me/telemetry", jsonBuffer)) {
    Serial.println(String("Data sent to ThingsBoard: ") + jsonBuffer);
  } else {
    Serial.println("Failed to send data to ThingsBoard");
  }
}

// -------- ฟังก์ชันความปลอดภัย: ลูกลอยไม่ตอบสนองเกินเวลา --------
void checkFloatSafety() {
  unsigned long now = millis();
  if ((now - lastFloatResponse > FLOAT_TIMEOUT) && !floatFault) {
    // ปิดปั๊มทั้งหมด
    mcp.digitalWrite(PUMP_IN, HIGH);
    mcp.digitalWrite(PUMP_OUT, HIGH);

    Serial.println("⚠️ Float switch unresponsive > 30s. Pumps OFF for safety.");
    floatFault = true;

    // แจ้ง attributes เพิ่ม (เลือกทำ)
    if (mqttClient.connected()) {
      StaticJsonDocument<JSON_BUFFER_SIZE> doc;
      doc["floatFault"] = true;
      char buf[JSON_BUFFER_SIZE];
      serializeJson(doc, buf);
      mqttClient.publish("v1/devices/me/attributes", buf);
    }

    // กระพริบ LED_Error เร็วๆ ให้เห็นชัด
    for (int i = 0; i < 8; i++) {
      digitalWrite(LED_Error, HIGH); delay(100);
      digitalWrite(LED_Error, LOW);  delay(100);
    }

    // อัปเดตสถานะปั๊ม
    updatePumpStatusOnThingsBoard();
  }
}

// -------- MQTT Callback --------
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  payload[length] = '\0';
  String message = String((char*)payload);
  Serial.println("Message arrived [" + String(topic) + "]: " + message);

  String topicStr = String(topic);
  if (topicStr.startsWith("v1/devices/me/rpc/request/")) {
    String requestId = topicStr.substring(26);

    StaticJsonDocument<JSON_BUFFER_SIZE> doc;
    DeserializationError error = deserializeJson(doc, message);
    if (error) {
      Serial.print("deserializeJson() failed: ");
      Serial.println(error.c_str());
      return;
    }

    String method = doc["method"] | "";

    if (method == "setPumpState") {
      bool pumpIn  = doc["params"]["pumpIn"]  | false;
      bool pumpOut = doc["params"]["pumpOut"] | false;

      manualControl = true;

      // สั่งปั๊ม (Active LOW)
      mcp.digitalWrite(PUMP_IN,  pumpIn  ? LOW : HIGH);
      mcp.digitalWrite(PUMP_OUT, pumpOut ? LOW : HIGH);

      // อัปเดตทันที
      updatePumpStatusOnThingsBoard();

      Serial.println("Manual control: Pump In=" + String(pumpIn ? "ON" : "OFF") +
                     ", Pump Out=" + String(pumpOut ? "ON" : "OFF"));

      String responseMsg = String("{\"pumpIn\":") + (pumpIn ? "true" : "false") +
                           ",\"pumpOut\":" + (pumpOut ? "true" : "false") + "}";
      String responseTopic = "v1/devices/me/rpc/response/" + requestId;
      mqttClient.publish(responseTopic.c_str(), responseMsg.c_str());
    }
    else if (method == "setControlMode") {
      manualControl = doc["params"]["manual"] | false;

      Serial.println("Control mode set to: " + String(manualControl ? "MANUAL" : "AUTO"));

      String responseMsg = String("{\"mode\":\"") + (manualControl ? "manual" : "auto") + "\"}";
      String responseTopic = "v1/devices/me/rpc/response/" + requestId;
      mqttClient.publish(responseTopic.c_str(), responseMsg.c_str());

      if (!manualControl) {
        controlPumps();              // กลับมา AUTO ก็เช็คตรรกะทันที
        updatePumpStatusOnThingsBoard();
      }
    }
    else if (method == "getStatus") {
      bool waterAboveLow  = (mcp.digitalRead(FLOAT_LOW)  == LOW);
      bool waterAboveHigh = (mcp.digitalRead(FLOAT_HIGH) == LOW);
      bool pumpInRunning  = (mcp.digitalRead(PUMP_IN)  == LOW);
      bool pumpOutRunning = (mcp.digitalRead(PUMP_OUT) == LOW);

      StaticJsonDocument<JSON_BUFFER_SIZE> resp;
      resp["floatLow"]    = waterAboveLow;
      resp["floatHigh"]   = waterAboveHigh;
      resp["pumpIn"]      = pumpInRunning;
      resp["pumpOut"]     = pumpOutRunning;
      resp["controlMode"] = manualControl ? "manual" : "auto";
      resp["waterLevel"]  = waterAboveHigh ? 100 : (waterAboveLow ? 50 : 0);
      resp["floatFault"]  = floatFault;

      char buf[JSON_BUFFER_SIZE];
      serializeJson(resp, buf);
      String responseTopic = "v1/devices/me/rpc/response/" + requestId;
      mqttClient.publish(responseTopic.c_str(), buf);
    }
  }
}

// =============== setup / loop ===============
void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println("\n=== Water Pump Control System ===");

  pinMode(LED_Status, OUTPUT);
  pinMode(LED_Error, OUTPUT);
  pinMode(LED_Builtin, OUTPUT);
  pinMode(LED_WiFi, OUTPUT);

  digitalWrite(LED_Status, LOW);
  digitalWrite(LED_Error, LOW);
  digitalWrite(LED_Builtin, LOW);
  digitalWrite(LED_WiFi, LOW);

  connectWiFi();

  mqttClient.setServer(THINGSBOARD_SERVER, THINGSBOARD_PORT);
  mqttClient.setCallback(mqttCallback);

  Wire.begin();
  if (!mcp.begin_I2C(MCP_ADDRESS)) {
    Serial.println("MCP23017 Not Found!");
    digitalWrite(LED_Error, HIGH);
    while (1) { digitalWrite(LED_Builtin, !digitalRead(LED_Builtin)); delay(200); }
  }

  // ตั้งค่า I/O MCP
  mcp.pinMode(FLOAT_LOW,  INPUT_PULLUP);
  mcp.pinMode(FLOAT_HIGH, INPUT_PULLUP);
  mcp.pinMode(PUMP_IN,  OUTPUT);
  mcp.pinMode(PUMP_OUT, OUTPUT);

  // ปิดปั๊มทั้งหมดตอนเริ่ม
  mcp.digitalWrite(PUMP_IN,  HIGH);
  mcp.digitalWrite(PUMP_OUT, HIGH);

  // เก็บสถานะเริ่มต้น
  lastPumpInState  = (mcp.digitalRead(PUMP_IN)  == LOW);
  lastPumpOutState = (mcp.digitalRead(PUMP_OUT) == LOW);

  reconnectMQTT();

  // เริ่มจับเวลา float response เพื่อความปลอดภัย
  lastFloatResponse = millis();

  Serial.println("System Started Successfully");
}

void loop() {
  unsigned long currentMillis = millis();

  // กระพริบไฟสถานะ
  if (currentMillis - lastBlink > 1000) {
    digitalWrite(LED_Status, !digitalRead(LED_Status));
    lastBlink = currentMillis;
  }

  // ตรวจ WiFi ทุก 10 วิ
  if (currentMillis - lastWiFiCheck > 10000) {
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("WiFi disconnected. Reconnecting...");
      connectWiFi();
    }
    digitalWrite(LED_WiFi, WiFi.status() == WL_CONNECTED ? HIGH : LOW);
    lastWiFiCheck = currentMillis;
  }

  // ตรวจ MQTT
  if (!mqttClient.connected()) {
    digitalWrite(LED_Error, HIGH);
    reconnectMQTT();
  } else {
    digitalWrite(LED_Error, LOW);
    mqttClient.loop();
  }

  // โหมด AUTO ควบคุมปั๊มตามลูกลอย
  if (!manualControl) {
    controlPumps();
  }

  // ความปลอดภัยลูกลอย
  checkFloatSafety();

  // ส่ง Telemetry ทุก 5 วิ
  if (currentMillis - lastSend > TELEMETRY_INTERVAL) {
    sendDataToThingsBoard();
    lastSend = currentMillis;
  }

  // พิมพ์สถานะทุก 2 วิ
  if (currentMillis - lastStatusPrint > STATUS_INTERVAL) {
    printStatus();
    lastStatusPrint = currentMillis;
  }
}
