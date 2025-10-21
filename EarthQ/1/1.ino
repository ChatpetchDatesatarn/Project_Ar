#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// I2C & D7S Pin definitions
#define I2C_SDA 8
#define I2C_SCL 9
#define D7S_ADDR 0x55
#define SETTING_PIN 2

// OLED config
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define OLED_ADDR 0x3C
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

// ==== Predefine Function Prototypes ====
uint16_t readRegister16(uint16_t reg);
void readEarthquakeEventBlock(uint8_t blockIndex);

// ==== Status Function ====
static inline const char* bandText(uint16_t si, uint16_t pga) {
  if (si < 5  && pga < 50)   return "NORMAL";
  if (si < 25 || pga < 100)  return "LOW";
  if (si < 80 || pga < 200)  return "MEDIUM";
  if (si < 160|| pga < 400)  return "HIGH";
  return "DANGER!";
}

void setup() {
  Serial.begin(115200);
  delay(100);

  Wire.begin(I2C_SDA, I2C_SCL);

  // OLED init
  Serial.println("Initializing OLED...");
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println(F("SSD1306 allocation failed"));
    for (;;);
  }
  Serial.println("OLED Initialized.");
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println("D7S Earthquake Sensor");
  display.display();

  pinMode(SETTING_PIN, OUTPUT);
  digitalWrite(SETTING_PIN, HIGH);
  delay(100);

  display.clearDisplay();
  display.setCursor(0, 0);
  display.println("Initializing D7S...");
  display.display();

  // Initial Installation Mode
  Serial.println("Starting Initial Installation Mode...");
  digitalWrite(SETTING_PIN, LOW);
  delay(5000);
  digitalWrite(SETTING_PIN, HIGH);
  Serial.println("Initial Installation Complete.");
  delay(100);

  display.clearDisplay();
  display.setCursor(0, 0);
  display.println("D7S Initialized.");
  display.display();
}

void loop() {
  Serial.println("Reading SI & PGA values...");
  uint16_t si = readRegister16(0x2000);
  uint16_t pga = readRegister16(0x2002);

  const char* status = bandText(si, pga);

  Serial.print("SI: "); Serial.print(si);
  Serial.print(" | PGA: "); Serial.print(pga);
  Serial.print(" | Status: "); Serial.println(status);

  display.clearDisplay();
  display.setCursor(0, 0);
  display.print("SI: ");
  display.println(si);
  display.print("PGA: ");
  display.println(pga);
  display.print("Status: ");
  display.println(status);
  display.display();

  delay(2000);

  Serial.println("Reading last 3 saved events:");
  for (int i = 0; i < 3; i++) {
    readEarthquakeEventBlock(i);
    delay(200);
  }

  delay(5000);
}

// ==== Function Definitions ====

uint16_t readRegister16(uint16_t reg) {
  Wire.beginTransmission(D7S_ADDR);
  Wire.write(highByte(reg));
  Wire.write(lowByte(reg));
  Wire.endTransmission(false);

  Wire.requestFrom(D7S_ADDR, (uint8_t)2);
  if (Wire.available() >= 2) {
    uint16_t val = (Wire.read() << 8) | Wire.read();
    return val;
  }
  return 0;
}

void readEarthquakeEventBlock(uint8_t blockIndex) {
  if (blockIndex > 9) return;

  uint16_t baseAddr = 0x3000 + (blockIndex * 0x100);

  uint16_t si = readRegister16(baseAddr + 0x08);
  uint16_t pga = readRegister16(baseAddr + 0x0A);

  const char* status = bandText(si, pga);

  Serial.print("Block ");
  Serial.print(blockIndex);
  Serial.print(" | SI: ");
  Serial.print(si);
  Serial.print(" | PGA: ");
  Serial.print(pga);
  Serial.print(" | Status: ");
  Serial.println(status);
}
