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
  // delay(1000);

  pinMode(SETTING_PIN, OUTPUT);
  digitalWrite(SETTING_PIN, HIGH);
  delay(100);

  display.clearDisplay();
  display.setCursor(0, 0);
  display.println("Initializing D7S...");
  display.display();
  // delay(2000);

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
  Serial.println("Reading real-time SI & PGA values...");
  uint16_t si = readRegister16(0x2000);
  uint16_t pga = readRegister16(0x2002);
  uint16_t tRaw = readRegister16(0x2008);
  float temp    = tRaw / 10.0;  // ค่า temp หน่วย °C



  Serial.print("SI: "); Serial.print(si);
  Serial.print(" | PGA: "); Serial.print(pga);
  Serial.print(" | Temp: "); Serial.print(temp); Serial.println(" °C");

  display.clearDisplay();
  display.setCursor(0, 0);
  display.println("Real-Time Data");
  display.print("SI: ");
  display.println(si);
  display.print("PGA: ");
  display.println(pga);
  display.print("Temp: ");
  display.print(temp);
  display.println(" °C");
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
  uint16_t temp = readRegister16(baseAddr + 0x06); // 0.1 °C units

  Serial.print("Block ");
  Serial.print(blockIndex);
  Serial.print(" | SI: ");
  Serial.print(si);
  Serial.print(" | PGA: ");
  Serial.print(pga);
  Serial.print(" | Temp: ");
  Serial.print(temp / 10.0);
  Serial.println(" °C");

  // Display on OLED


  
}