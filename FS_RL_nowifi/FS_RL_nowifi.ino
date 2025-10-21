#include <Wire.h>
#include <Adafruit_MCP23X17.h>

// สร้าง object สำหรับ MCP23017
Adafruit_MCP23X17 mcp;

// กำหนด Pin ของ MCP23017 สำหรับ Float Switch (INPUT)
#define FLOAT_LOW   6  // MCP_PIN_6 - ลูกลอยล่าง 1.2 m (น้ำถึง = LOW, ไม่ถึง = HIGH)
#define FLOAT_HIGH  7  // MCP_PIN_7 - ลูกลอยบน  1.5 m (น้ำถึง = LOW, ไม่ถึง = HIGH)

// กำหนด Pin ของ MCP23017 สำหรับรีเลย์ (OUTPUT)
#define RELAY_PUMP_IN   8   // MCP_PIN_8 - รีเลย์ปั๊มดูดน้ำเข้า
#define RELAY_PUMP_OUT  9   // MCP_PIN_9 - รีเลย์ปั๊มสูบน้ำออก

// ตัวแปรสำหรับ Debouncing
unsigned long lastDebounceTime = 0;
const unsigned long debounceDelay = 50;
bool lastFloatLowState = HIGH;
bool lastFloatHighState = HIGH;
bool floatLowState = HIGH;
bool floatHighState = HIGH;

// ตัวแปรสำหรับสถานะปั๊ม
bool pumpInState = false;
bool pumpOutState = false;

// ตัวแปรสำหรับการแสดงผลสถานะ
unsigned long lastStatusPrint = 0;
const unsigned long statusInterval = 2000; // แสดงสถานะทุก 2 วินาที

void setup() {
  Serial.begin(115200);
  Serial.println("Water Level Control System Starting...");
  Serial.println("Using MCP23017 for both INPUT and OUTPUT");
  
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
  
  // ตั้งค่า Pin ของ MCP23017 สำหรับ Float Switch เป็น INPUT_PULLUP
  mcp.pinMode(FLOAT_LOW, INPUT_PULLUP);
  mcp.pinMode(FLOAT_HIGH, INPUT_PULLUP);
  
  // ตั้งค่า Pin ของ MCP23017 สำหรับรีเลย์เป็น OUTPUT
  mcp.pinMode(RELAY_PUMP_IN, OUTPUT);
  mcp.pinMode(RELAY_PUMP_OUT, OUTPUT);
  
  // เริ่มต้นด้วยการปิดรีเลย์ทั้งหมด (HIGH = OFF สำหรับ Active Low Relay)
  mcp.digitalWrite(RELAY_PUMP_IN, HIGH);
  mcp.digitalWrite(RELAY_PUMP_OUT, HIGH);
  
  Serial.println("System ready!");
  Serial.println("Pin Configuration:");
  Serial.println("- MCP_PIN_6: Float Switch Low (1.2m)");
  Serial.println("- MCP_PIN_7: Float Switch High (1.5m)");
  Serial.println("- MCP_PIN_8: Relay Pump In");
  Serial.println("- MCP_PIN_9: Relay Pump Out");
  Serial.println();
  Serial.println("Water Level Logic:");
  Serial.println("- Below 1.2m: Pump In ON,  Pump Out OFF");
  Serial.println("- 1.2-1.5m:   Pump In OFF, Pump Out OFF");
  Serial.println("- Above 1.5m: Pump In OFF, Pump Out ON");
  Serial.println("- Error:      All pumps OFF");
  Serial.println("----------------------------------------");
}

void loop() {
  // อ่านสถานะของ Float Switch จาก MCP23017
  readFloatSwitches();
  
  // ประมวลผลตรรกะการควบคุมระดับน้ำ
  processWaterLevelLogic();
  
  // แสดงสถานะระบบ
  printSystemStatus();
  
  delay(10); // หน่วงเวลาเล็กน้อย
}

void readFloatSwitches() {
  // อ่านค่าจาก MCP23017
  bool currentFloatLow = mcp.digitalRead(FLOAT_LOW);
  bool currentFloatHigh = mcp.digitalRead(FLOAT_HIGH);
  
  // Debouncing
  if (currentFloatLow != lastFloatLowState || currentFloatHigh != lastFloatHighState) {
    lastDebounceTime = millis();
  }
  
  if ((millis() - lastDebounceTime) > debounceDelay) {
    if (currentFloatLow != floatLowState) {
      floatLowState = currentFloatLow;
      Serial.print("Float Low (MCP_PIN_6) changed: ");
      Serial.println(floatLowState ? "EXPOSED (HIGH)" : "SUBMERGED (LOW)");
    }
    
    if (currentFloatHigh != floatHighState) {
      floatHighState = currentFloatHigh;
      Serial.print("Float High (MCP_PIN_7) changed: ");
      Serial.println(floatHighState ? "EXPOSED (HIGH)" : "SUBMERGED (LOW)");
    }
  }
  
  lastFloatLowState = currentFloatLow;
  lastFloatHighState = currentFloatHigh;
}

void processWaterLevelLogic() {
  bool newPumpInState = false;
  bool newPumpOutState = false;
  String waterLevel = "";
  
  // ตรรกะการควบคุมตามระดับน้ำ
  if (floatLowState == HIGH && floatHighState == HIGH) {
    // ต่ำกว่า 1.2m: LOW=EXPOSED, HIGH=EXPOSED
    newPumpInState = true;   // เปิดปั๊มดูดน้ำเข้า
    newPumpOutState = false; // ปิดปั๊มสูบน้ำออก
    waterLevel = "Below 1.2m";
    
  } else if (floatLowState == LOW && floatHighState == HIGH) {
    // 1.2–1.5m: LOW=SUBMERGED, HIGH=EXPOSED
    newPumpInState = false;  // ปิดปั๊มดูดน้ำเข้า
    newPumpOutState = false; // ปิดปั๊มสูบน้ำออก
    waterLevel = "1.2-1.5m (Normal)";
    
  } else if (floatLowState == LOW && floatHighState == LOW) {
    // สูงกว่า 1.5m: LOW=SUBMERGED, HIGH=SUBMERGED
    newPumpInState = false;  // ปิดปั๊มดูดน้ำเข้า
    newPumpOutState = true;  // เปิดปั๊มสูบน้ำออก
    waterLevel = "Above 1.5m";
    
  } else {
    // ผิดปกติ: LOW=EXPOSED, HIGH=SUBMERGED (ไม่เป็นไปได้ทางฟิสิกส์)
    newPumpInState = false;  // ปิดทั้งหมด
    newPumpOutState = false; // เพื่อความปลอดภัย
    waterLevel = "ERROR - Invalid sensor reading!";
    Serial.println("WARNING: Invalid float switch combination detected!");
  }
  
  // อัพเดทสถานะรีเลย์หากมีการเปลี่ยนแปลง
  if (newPumpInState != pumpInState) {
    pumpInState = newPumpInState;
    mcp.digitalWrite(RELAY_PUMP_IN, pumpInState ? LOW : HIGH); // Active Low
    Serial.print("Pump In (MCP_PIN_8): ");
    Serial.println(pumpInState ? "ON" : "OFF");
  }
  
  if (newPumpOutState != pumpOutState) {
    pumpOutState = newPumpOutState;
    mcp.digitalWrite(RELAY_PUMP_OUT, pumpOutState ? LOW : HIGH); // Active Low
    Serial.print("Pump Out (MCP_PIN_9): ");
    Serial.println(pumpOutState ? "ON" : "OFF");
  }
}

void printSystemStatus() {
  // แสดงสถานะระบบทุก ๆ 2 วินาที
  if (millis() - lastStatusPrint >= statusInterval) {
    lastStatusPrint = millis();
    
    Serial.println("\n=== System Status ===");
    Serial.print("Float Low (1.2m) - MCP_PIN_6: ");
    Serial.println(floatLowState ? "EXPOSED" : "SUBMERGED");
    Serial.print("Float High (1.5m) - MCP_PIN_7: ");
    Serial.println(floatHighState ? "EXPOSED" : "SUBMERGED");
    
    // กำหนดระดับน้ำ
    String level = "";
    if (floatLowState == HIGH && floatHighState == HIGH) {
      level = "Below 1.2m";
    } else if (floatLowState == LOW && floatHighState == HIGH) {
      level = "1.2-1.5m (Normal)";
    } else if (floatLowState == LOW && floatHighState == LOW) {
      level = "Above 1.5m";
    } else {
      level = "ERROR";
    }
    
    Serial.print("Water Level: ");
    Serial.println(level);
    Serial.print("Pump In (MCP_PIN_8): ");
    Serial.println(pumpInState ? "ON" : "OFF");
    Serial.print("Pump Out (MCP_PIN_9): ");
    Serial.println(pumpOutState ? "ON" : "OFF");
    Serial.println("====================\n");
  }
}

// ฟังก์ชันสำหรับการทดสอบรีเลย์ (เรียกใช้ใน setup หากต้องการทดสอบ)
void testRelays() {
  Serial.println("Testing relays...");
  
  Serial.println("Pump In ON (MCP_PIN_8)");
  mcp.digitalWrite(RELAY_PUMP_IN, LOW);
  delay(2000);
  
  Serial.println("Pump In OFF (MCP_PIN_8)");
  mcp.digitalWrite(RELAY_PUMP_IN, HIGH);
  delay(1000);
  
  Serial.println("Pump Out ON (MCP_PIN_9)");
  mcp.digitalWrite(RELAY_PUMP_OUT, LOW);
  delay(2000);
  
  Serial.println("Pump Out OFF (MCP_PIN_9)");
  mcp.digitalWrite(RELAY_PUMP_OUT, HIGH);
  delay(1000);
  
  Serial.println("Relay test completed");
}

// ฟังก์ชันสำหรับทดสอบอ่านค่า Float Switch
void testFloatSwitches() {
  Serial.println("Testing Float Switches...");
  
  for (int i = 0; i < 10; i++) {
    bool low = mcp.digitalRead(FLOAT_LOW);
    bool high = mcp.digitalRead(FLOAT_HIGH);
    
    Serial.print("Test ");
    Serial.print(i + 1);
    Serial.print(": Low=");
    Serial.print(low ? "HIGH" : "LOW");
    Serial.print(", High=");
    Serial.println(high ? "HIGH" : "LOW");
    
    delay(500);
  }
  
  Serial.println("Float switch test completed");
}