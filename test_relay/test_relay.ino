#include <Wire.h>
#include <Adafruit_MCP23X17.h>

// สร้าง object สำหรับ MCP23017
Adafruit_MCP23X17 mcp;

// กำหนด Pin ของ MCP23017 สำหรับรีเลย์ 4 ตัว
#define RELAY_1   8   // MCP_PIN_4 - รีเลย์ตัวที่ 1
#define RELAY_2   9   // MCP_PIN_5 - รีเลย์ตัวที่ 2
#define RELAY_3   10   // MCP_PIN_6 - รีเลย์ตัวที่ 3
#define RELAY_4   11   // MCP_PIN_7 - รีเลย์ตัวที่ 4

// Array ของ relay pins สำหรับความสะดวกในการวนลูป
const int relayPins[] = {RELAY_1, RELAY_2, RELAY_3, RELAY_4};
const int numRelays = 4;

// ตัวแปรสำหรับควบคุมการทำงาน
unsigned long lastChange = 0;
int currentRelay = 0;
const unsigned long delayTime = 1000; // เปลี่ยนรีเลย์ทุก 1 วินาที

void setup() {
  Serial.begin(115200);
  Serial.println("MCP23017 Simple Relay Test - Loop Forever");
  Serial.println("==========================================");
  
  // เริ่มต้น I2C
  Wire.begin();
  
  // เริ่มต้น MCP23017
  if (!mcp.begin_I2C()) {
    Serial.println("Error: MCP23017 not found!");
    while (1) {
      delay(1000);
    }
  }
  Serial.println("MCP23017 initialized successfully");
  
  // ตั้งค่า Pin ของ MCP23017 สำหรับรีเลย์เป็น OUTPUT
  for (int i = 0; i < numRelays; i++) {
    mcp.pinMode(relayPins[i], OUTPUT);
    mcp.digitalWrite(relayPins[i], HIGH); // เริ่มต้นปิดรีเลย์ทั้งหมด (Active Low)
  }
  
  Serial.println("All relays initialized (OFF)");
  Serial.println("Starting continuous relay test...");
  Serial.println("Pattern: Relay 1 -> 2 -> 3 -> 4 -> repeat forever");
  Serial.println("----------------------------------------------");
  
  // เปิดรีเลย์ตัวแรก
  mcp.digitalWrite(relayPins[0], LOW);
  Serial.println("Relay 1 ON");
  lastChange = millis();
}

void loop() {
  // ตรวจสอบว่าถึงเวลาเปลี่ยนรีเลย์หรือไม่
  if (millis() - lastChange >= delayTime) {
    
    // ปิดรีเลย์ปัจจุบัน
    mcp.digitalWrite(relayPins[currentRelay], HIGH);
    Serial.print("Relay ");
    Serial.print(currentRelay + 1);
    Serial.println(" OFF");
    
    // ไปรีเลย์ตัวถัดไป
    currentRelay++;
    if (currentRelay >= numRelays) {
      currentRelay = 0; // วนกลับไปตัวแรก
    }
    
    // เปิดรีเลย์ตัวถัดไป
    mcp.digitalWrite(relayPins[currentRelay], LOW);
    Serial.print("Relay ");
    Serial.print(currentRelay + 1);
    Serial.println(" ON");
    
    // รีเซ็ตตัวจับเวลา
    lastChange = millis();
  }
}