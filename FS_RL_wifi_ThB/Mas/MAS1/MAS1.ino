#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <LoRa.h>
#include <Adafruit_MCP23X17.h>
#include <OneWire.h>
#include <DallasTemperature.h>

#define LORA_SCK   18
#define LORA_MISO  19
#define LORA_MOSI  23
#define LORA_SS     5
#define LORA_RST   17
#define LORA_DIO0   4
#define LORA_FREQ  923E6

#define LED_LORA   26
static inline void ledOn()      { digitalWrite(LED_LORA, HIGH); }
static inline void ledOff()     { digitalWrite(LED_LORA, LOW);  }
static inline void ledBlinkShort() { ledOff(); delay(100); ledOn(); }

Adafruit_MCP23X17 mcp;
#define FLOAT_LOW       6
#define FLOAT_HIGH      7
#define RELAY_PUMP_IN   8
#define RELAY_PUMP_OUT  9

#define ONE_WIRE_BUS 34
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature sensors(&oneWire);

bool manualControl = false;
bool pumpInState  = false;
bool pumpOutState = false;
bool floatLowState  = HIGH;
bool floatHighState = HIGH;
float tempC = NAN;

uint32_t seqTx = 0;
unsigned long lastUplink = 0;
unsigned long lastTempPoll = 0;

static int waterLevelPct() {
  if (floatHighState == LOW) return 100;
  if (floatLowState  == LOW) return 50;
  return 0;
}

static void printStatusLine(const char* tag = nullptr) {
  if (tag) Serial.printf("[%s] ", tag);
  Serial.printf("MODE=%s | PumpIn=%s PumpOut=%s | FloatL=%s FloatH=%s | WL=%d%% | Temp=%.1fC\n",
    manualControl ? "MANUAL" : "AUTO",
    pumpInState ? "ON" : "OFF",
    pumpOutState ? "ON" : "OFF",
    (floatLowState==LOW) ? "LOW(ON)" : "HIGH(OFF)",
    (floatHighState==LOW)? "LOW(ON)" : "HIGH(OFF)",
    waterLevelPct(),
    isnan(tempC) ? -127.0f : tempC
  );
}

static inline void relayApply() {
  mcp.digitalWrite(RELAY_PUMP_IN,  pumpInState  ? LOW : HIGH);
  mcp.digitalWrite(RELAY_PUMP_OUT, pumpOutState ? LOW : HIGH);
}

static inline void safeOffAll() {
  pumpInState = false; pumpOutState = false;
  relayApply();
  Serial.println("[Safety] All pumps OFF");
  printStatusLine("SAFE");
}

static void autoLogic(const char* reason = "AUTO") {
  if (!manualControl) {
    if (floatLowState==HIGH && floatHighState==HIGH) {
      pumpInState=true; pumpOutState=false;
      relayApply();
      Serial.println("[AutoLogic] LOW (<1.2m) → In=ON, Out=OFF");
    } else if (floatLowState==LOW && floatHighState==HIGH) {
      pumpInState=false; pumpOutState=false;
      relayApply();
      Serial.println("[AutoLogic] MID (1.2–1.5m) → In=OFF, Out=OFF");
    } else if (floatLowState==LOW && floatHighState==LOW) {
      pumpInState=false; pumpOutState=true;
      relayApply();
      Serial.println("[AutoLogic] HIGH (>1.5m) → In=OFF, Out=ON");
    } else {
      Serial.println("[AutoLogic] Unexpected floats → Safety OFF");
      safeOffAll();
    }
    printStatusLine(reason);
  }
}

static void sendTelemetry() {
  String j = "{";
  j += "\"t\":"   + String(seqTx++) + ",";
  j += "\"flL\":" + String(floatLowState==LOW?1:0) + ",";
  j += "\"flH\":" + String(floatHighState==LOW?1:0) + ",";
  j += "\"pIn\":" + String(pumpInState?1:0) + ",";
  j += "\"pOut\":"+ String(pumpOutState?1:0) + ",";
  j += "\"man\":" + String(manualControl?1:0) + ",";
  j += "\"wl\":"  + String(waterLevelPct()) + ",";
  if (!isnan(tempC)) j += "\"tmp\":" + String(tempC,1);
  else j += "\"tmp\":-127";
  j += "}";

  LoRa.beginPacket();
  LoRa.print(j);
  LoRa.endPacket();
  ledBlinkShort();

  Serial.print("[Uplink → GW] ");
  Serial.println(j);
  printStatusLine("TX");
}

static void handleDownlink(const String& s) {
  int rssi = LoRa.packetRssi();
  float snr = LoRa.packetSnr();

  Serial.println("------------------------------------------------------------");
  Serial.printf("[Downlink ← GW] RAW: %s\n", s.c_str());
  Serial.printf("[Downlink Info] RSSI=%d dBm | SNR=%.1f dB\n", rssi, snr);

  bool hasMode = s.indexOf("\"cmd\":\"mode\"") >= 0;
  bool hasPump = s.indexOf("\"cmd\":\"pump\"") >= 0;
  bool hasGet  = s.indexOf("\"cmd\":\"get\"")  >= 0;

  auto readBool = [&](const char* key, bool def=false) -> bool {
    int k = s.indexOf(String("\"") + key + "\":");
    if (k < 0) return def;
    int v = k + String("\"").length() + strlen(key) + 2;
    if (v < (int)s.length()) {
      char c = s[v];
      return (c=='1' || c=='t' || c=='T' || c=='y' || c=='Y');
    }
    return def;
  };
  auto readInt = [&](const char* key, long def=0) -> long {
    int k = s.indexOf(String("\"") + key + "\":");
    if (k < 0) return def;
    int v = k + String("\"").length() + strlen(key) + 2;
    return (long)s.substring(v).toInt();
  };

  long cmdId = readInt("id", 0);

  if (hasMode) {
    bool reqManual = readBool("man", false);
    Serial.printf("[Command] MODE → %s\n", reqManual ? "MANUAL" : "AUTO");
    manualControl = reqManual;

    if (manualControl) {
      safeOffAll();
      Serial.println("[Action] Enter MANUAL → All pumps OFF (await explicit command)");
    } else {
      autoLogic("AUTO-SET");
      Serial.println("[Action] Enter AUTO → Apply auto logic");
    }
  }
  else if (hasPump) {
    bool reqIn  = readBool("in",  false);
    bool reqOut = readBool("out", false);
    Serial.printf("[Command] PUMP → IN=%s, OUT=%s\n", reqIn ? "ON" : "OFF", reqOut ? "ON" : "OFF");

    if (manualControl) {
      pumpInState  = reqIn;
      pumpOutState = reqOut;
      relayApply();
      Serial.println("[Action] MANUAL pump set applied");
      printStatusLine("MANUAL");
    } else {
      Serial.println("[Action] Ignored PUMP because MODE=AUTO (safety)");
      printStatusLine("AUTO");
    }
  }
  else if (hasGet) {
    Serial.println("[Command] GET status");
  } else {
    Serial.println("[Warn] Unknown command");
  }

  String ack = "{";
  ack += "\"ack\":" + String(cmdId) + ",";
  ack += "\"man\":" + String(manualControl?1:0) + ",";
  ack += "\"pIn\":" + String(pumpInState?1:0) + ",";
  ack += "\"pOut\":" + String(pumpOutState?1:0) + ",";
  ack += "\"wl\":" + String(waterLevelPct());
  ack += "}";

  LoRa.beginPacket();
  LoRa.print(ack);
  LoRa.endPacket();
  ledBlinkShort();

  Serial.print("[ACK → GW] ");
  Serial.println(ack);
  printStatusLine("ACK");
  Serial.println("------------------------------------------------------------");
}

void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println();
  Serial.println("============================================================");
  Serial.println("[SLAVE] Booting...");

  pinMode(LED_LORA, OUTPUT);
  ledOff();

  Wire.begin();
  if (!mcp.begin_I2C()) {
    Serial.println("ERROR: MCP23017 not found! (addr 0x20)");
    while (1) { ledOn(); delay(500); ledOff(); delay(500); }
  }
  mcp.pinMode(FLOAT_LOW,  INPUT_PULLUP);
  mcp.pinMode(FLOAT_HIGH, INPUT_PULLUP);
  mcp.pinMode(RELAY_PUMP_IN,  OUTPUT);
  mcp.pinMode(RELAY_PUMP_OUT, OUTPUT);
  safeOffAll();

  floatLowState  = mcp.digitalRead(FLOAT_LOW);
  floatHighState = mcp.digitalRead(FLOAT_HIGH);

  sensors.begin();
  sensors.requestTemperatures();
  tempC = sensors.getTempCByIndex(0);
  Serial.printf("[DS18B20] Temp init: %.1f C\n", tempC);

  SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_SS);
  LoRa.setPins(LORA_SS, LORA_RST, LORA_DIO0);
  if (!LoRa.begin(LORA_FREQ)) {
    Serial.println("ERROR: LoRa init failed! Check wiring/pins/frequency.");
    while (1) { ledOn(); delay(500); ledOff(); delay(500); }
  }
  LoRa.enableCrc();

  ledOn();
  long freq = (long)LORA_FREQ;
  Serial.printf("[LoRa] OK @ %ld Hz (AS923)\n", freq);
  Serial.println("[SLAVE] Ready. Waiting for commands...");
  printStatusLine("BOOT");
  Serial.println("============================================================");
}

void loop() {
  unsigned long now = millis();

  bool flL = mcp.digitalRead(FLOAT_LOW);
  bool flH = mcp.digitalRead(FLOAT_HIGH);
  if (flL != floatLowState || flH != floatHighState) {
    floatLowState  = flL;
    floatHighState = flH;
    Serial.printf("[Float] Change → L=%s, H=%s\n",
      (floatLowState==LOW) ? "LOW(ON)" : "HIGH(OFF)",
      (floatHighState==LOW)? "LOW(ON)" : "HIGH(OFF)");
    autoLogic("FLOAT");
  }

  if (now - lastTempPoll > 5000) {
    sensors.requestTemperatures();
    tempC = sensors.getTempCByIndex(0);
    Serial.printf("[Temp] DS18B20=%.1f C\n", tempC);
    lastTempPoll = now;
  }

  if (now - lastUplink > 5000) {
    sendTelemetry();
    lastUplink = now;
  }

  int sz = LoRa.parsePacket();
  if (sz) {
    String s;
    while (LoRa.available()) s += (char)LoRa.read();
    handleDownlink(s);
  }
}
