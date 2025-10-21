/*
  ESP32-S3 5" Touch LCD Wi‑Fi Scanner (LVGL + LovyanGFX) — SAFE VERSION
  - แสดงรายการเครือข่าย Wi‑Fi 2.4/5 GHz, RSSI, Channel, BSSID
  - UI ด้วย LVGL (800x480) + LovyanGFX
  - เลือก AP ด้วยทัชสกรีน (หรือสำรองด้วยปุ่ม A/B)
  - ตั้งค่า Scan Interval (วินาที) ด้วยปุ่ม/ทัช

  IMPORTANT:
  - โค้ดนี้ไม่มีฟังก์ชัน deauth หรือการรบกวนเครือข่าย
  - ESP32‑S3 ไม่มี GPIO36 → เปลี่ยน POT_PIN เป็นพิน ADC ที่มีจริง เช่น GPIO4
  - ต้องตั้งค่าพาเนลจอและทัชให้ตรงบอร์ดในโซน // ===== LGFX Config =====
*/

#include <WiFi.h>
#include <lvgl.h>
#include <LovyanGFX.hpp>
#include <Wire.h>

/************ User Pins (ปรับให้ตรงบอร์ดจริง) ************/
#define BTN_A            0     // ปุ่มซ้าย/ยืนยัน สำรองทัช
#define BTN_B            4     // ปุ่มขวา/ย้อนกลับ สำรองทัช
#define POT_PIN          4     // ADC สำหรับตั้งค่า (ESP32-S3 มี ADC บน GPIO1..10 ฯลฯ ตรวจบอร์ดก่อน)
#define I2C_SDA          21    // ถ้า CTP เป็น I2C (เช่น FT5x06/GT911)
#define I2C_SCL          22

/************ Wi-Fi ************/
#define MAX_APS          32
#define RES_H            800
#define RES_V            480

/************ LGFX Config (จำเป็นต้องแก้ให้ตรงรุ่นจอ) ************/
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_RGB _panel;          // สำหรับจอ RGB 16/24-bit เช่น ST7701 ผ่าน RGB
  lgfx::Bus_RGB   _bus;            // บัส RGB
  lgfx::Light_PWM _light;          // แบ็คไลท์

public:
  LGFX() {
    auto bcfg = _bus.config();
    // ===== TODO: กำหนดพินสัญญาณ RGB ตามบอร์ดจริง =====
    // ตัวอย่างสำหรับบอร์ดที่แมปไว้แล้วในเอกสาร (ใส่พินถูกต้อง):
    // bcfg.panel = &_panel;
    // bcfg.pin_d0  = 48; bcfg.pin_d1  = 47; bcfg.pin_d2  = 21; ...
    // bcfg.pin_de  = 41; bcfg.pin_vsync = 40; bcfg.pin_hsync = 39; bcfg.pin_pclk = 42;
    // bcfg.freq_write = 16000000; // ปรับตามความไหว
    _bus.config(bcfg);
    _panel.setBus(&_bus);

    auto pcfg = _panel.config();
    pcfg.memory_width  = 800;
    pcfg.memory_height = 480;
    pcfg.panel_width   = 800;
    pcfg.panel_height  = 480;
    pcfg.offset_x      = 0;
    pcfg.offset_y      = 0;
    pcfg.rgb_order     = false;   // ปรับ BGR/RGB ตามจอจริง (true=RGB, false=BGR)
    pcfg.invert        = false;   // บางรุ่นต้องกลับสี
    _panel.config(pcfg);

    auto lcfg = _light.config();
    // ===== TODO: ตั้งพิน PWM แบ็คไลท์ =====
    // lcfg.pin_bl = 45; // ตัวอย่าง
    lcfg.freq = 12000;  // PWM ความถี่สูงกันสั่น
    lcfg.pwm_channel = 0;
    _light.config(lcfg);
    _panel.setLight(&_light);

    setPanel(&_panel);
  }
};

static LGFX lcd;
static lv_disp_draw_buf_t draw_buf;
static lv_color_t *buf1 = nullptr;
static lv_color_t *buf2 = nullptr;

/************ Touch Driver (ตัวอย่างโครง; ใส่ไลบรารีจริงของบอร์ด) ************/
// ใส่ไลบรารีทัชตามชิปรุ่นบอร์ด: เช่น FT5x06/FT6236/GT911
// ตัวอย่างสมมุติใช้อินเทอร์เฟซง่าย ๆ ผ่าน I2C: ctp_read(&x,&y,&pressed)
static bool ctp_init() {
  Wire.begin(I2C_SDA, I2C_SCL);
  // TODO: init ชิปทัชที่ใช้จริง
  return true;
}

static bool ctp_read(uint16_t *x, uint16_t *y, bool *pressed) {
  // TODO: อ่านตำแหน่งจาก CTP จริง แล้วรีเทิร์น true เมื่ออ่านได้
  // สำหรับทดสอบ: อ่านสถานะปุ่มแทนทัช (กดปุ่มใดปุ่มหนึ่ง = pressed)
  static uint32_t t0=0; if(millis()-t0<20) return false; t0=millis();
  bool p = (digitalRead(BTN_A)==LOW || digitalRead(BTN_B)==LOW);
  *pressed = p;
  *x = p ? (digitalRead(BTN_A)==LOW ? 100 : 700) : 0;
  *y = p ? 240 : 0;
  return p;
}

/************ LVGL Display & Input Drivers ************/
static void my_disp_flush(lv_disp_drv_t *disp, const lv_area_t *area, lv_color_t const *color_p) {
  int32_t w = (area->x2 - area->x1 + 1);
  int32_t h = (area->y2 - area->y1 + 1);
  lcd.startWrite();
  lcd.setAddrWindow(area->x1, area->y1, w, h);
  lcd.pushPixels((lgfx::rgb565_t *)&color_p->full, w*h);
  lcd.endWrite();
  lv_disp_flush_ready(disp);
}

static void my_touch_read(lv_indev_drv_t *indev, lv_indev_data_t *data) {
  static uint16_t last_x=0, last_y=0; bool pressed=false; uint16_t x=0,y=0;
  if (ctp_read(&x,&y,&pressed)) { last_x=x; last_y=y; }
  data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  data->point.x = last_x; data->point.y = last_y;
}

/************ App State ************/
struct APInfo {
  String ssid; uint8_t bssid[6]; int channel; int rssi;
};
static APInfo aps[MAX_APS];
static int apCount=0; int sel=0;
static uint32_t lastScan=0; uint32_t scanIntervalMs=5000; // ตั้งค่าได้ใน Settings

/************ LVGL UI Objects ************/
static lv_obj_t *list;        // รายการ AP
static lv_obj_t *infoPanel;   // แผงรายละเอียด
static lv_obj_t *statusBar;   // แถบสถานะด้านบน

/************ Helpers ************/
static String macToStr(const uint8_t *m){ char b[18]; sprintf(b,"%02X:%02X:%02X:%02X:%02X:%02X",m[0],m[1],m[2],m[3],m[4],m[5]); return String(b);} 
static const char* bandOf(int ch){ return (ch>14)?"5G":"2G"; }

static void refresh_list();
static void show_info(int index);

static void scan_wifi(){
  WiFi.mode(WIFI_MODE_STA);
  int n = WiFi.scanNetworks(/*async=*/false, /*show_hidden=*/true);
  apCount = (n>MAX_APS)?MAX_APS:n;
  for(int i=0;i<apCount;i++){
    aps[i].ssid = WiFi.SSID(i);
    memcpy(aps[i].bssid, WiFi.BSSID(i), 6);
    aps[i].channel = WiFi.channel(i);
    aps[i].rssi = WiFi.RSSI(i);
  }
  WiFi.scanDelete();
}

/************ UI Callbacks ************/
static void on_list_item(lv_event_t *e){
  lv_obj_t *btn = lv_event_get_target(e);
  intptr_t idx = (intptr_t)lv_event_get_user_data(e);
  sel = (int)idx;
  show_info(sel);
}

static void on_btn_rescan(lv_event_t *e){ (void)e; scan_wifi(); refresh_list(); show_info(sel=0); }
static void on_btn_settings(lv_event_t *e){ (void)e; 
  lv_obj_t *dlg = lv_obj_create(lv_scr_act());
  lv_obj_set_size(dlg, 420, 220); lv_obj_center(dlg); lv_obj_set_style_pad_all(dlg, 16, 0);
  lv_obj_t *lab = lv_label_create(dlg); lv_label_set_text(lab, "Scan interval (s)");
  lv_obj_align(lab, LV_ALIGN_TOP_LEFT, 0, 0);
  lv_obj_t *slider = lv_slider_create(dlg); lv_obj_set_width(slider, 360);
  lv_obj_align(slider, LV_ALIGN_TOP_LEFT, 0, 40);
  lv_slider_set_range(slider, 2, 30);
  lv_slider_set_value(slider, scanIntervalMs/1000, LV_ANIM_OFF);
  lv_obj_t *valL = lv_label_create(dlg); lv_obj_align(valL, LV_ALIGN_TOP_LEFT, 0, 80);
  lv_label_set_text_fmt(valL, "%d s", (int)(scanIntervalMs/1000));
  lv_obj_add_event_cb(slider, [](lv_event_t *e){
    auto s = (lv_obj_t*)lv_event_get_target(e);
    int v = lv_slider_get_value(s);
    lv_obj_t *val = (lv_obj_t*)lv_event_get_user_data(e);
    lv_label_set_text_fmt(val, "%d s", v);
  }, LV_EVENT_VALUE_CHANGED, valL);

  lv_obj_t *ok = lv_btn_create(dlg); lv_obj_align(ok, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
  lv_obj_t *okL = lv_label_create(ok); lv_label_set_text(okL, "OK"); lv_obj_center(okL);
  lv_obj_add_event_cb(ok, [](lv_event_t *e){
    LV_UNUSED(e);
    // หา slider ใน dlg แล้วอ่านค่า
    lv_obj_t *dlg = lv_obj_get_parent(lv_event_get_target(e));
    lv_obj_t *child = lv_obj_get_child(dlg, 1); // slider เป็นลูกลำดับ 1 ในที่เราสร้าง
    int v = lv_slider_get_value(child);
    scanIntervalMs = v*1000;
    lv_obj_del(dlg);
  }, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *cancel = lv_btn_create(dlg); lv_obj_align(cancel, LV_ALIGN_BOTTOM_RIGHT, -100, 0);
  lv_obj_t *cL = lv_label_create(cancel); lv_label_set_text(cL, "Cancel"); lv_obj_center(cL);
  lv_obj_add_event_cb(cancel, [](lv_event_t *e){ lv_obj_del(lv_obj_get_parent(lv_event_get_target(e))); }, LV_EVENT_CLICKED, nullptr);
}

static void build_ui(){
  // Status bar
  statusBar = lv_obj_create(lv_scr_act());
  lv_obj_set_size(statusBar, RES_H, 40); lv_obj_align(statusBar, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_t *title = lv_label_create(statusBar); lv_label_set_text(title, "ESP32-S3 Wi‑Fi Scanner (SAFE)");
  lv_obj_align(title, LV_ALIGN_LEFT_MID, 10, 0);
  lv_obj_t *btnRescan = lv_btn_create(statusBar); lv_obj_align(btnRescan, LV_ALIGN_RIGHT_MID, -10, 0);
  lv_obj_t *labR = lv_label_create(btnRescan); lv_label_set_text(labR, "Rescan"); lv_obj_center(labR);
  lv_obj_add_event_cb(btnRescan, on_btn_rescan, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *btnSet = lv_btn_create(statusBar); lv_obj_align(btnSet, LV_ALIGN_RIGHT_MID, -120, 0);
  lv_obj_t *labS = lv_label_create(btnSet); lv_label_set_text(labS, "Settings"); lv_obj_center(labS);
  lv_obj_add_event_cb(btnSet, on_btn_settings, LV_EVENT_CLICKED, nullptr);

  // List panel
  list = lv_list_create(lv_scr_act());
  lv_obj_set_size(list, 420, RES_V - 60);
  lv_obj_align(list, LV_ALIGN_LEFT_MID, 0, 20);

  // Info panel
  infoPanel = lv_obj_create(lv_scr_act());
  lv_obj_set_size(infoPanel, RES_H - 440, RES_V - 60);
  lv_obj_align(infoPanel, LV_ALIGN_RIGHT_MID, 0, 20);
}

static void refresh_list(){
  lv_list_clean(list);
  for(int i=0;i<apCount;i++){
    String line = String(i+1) + ". " + aps[i].ssid + "  (" + bandOf(aps[i].channel) + ")";
    lv_obj_t *btn = lv_list_add_btn(list, LV_SYMBOL_WIFI, line.c_str());
    lv_obj_add_event_cb(btn, on_list_item, LV_EVENT_CLICKED, (void*)(intptr_t)i);
  }
}

static void show_info(int index){
  lv_obj_clean(infoPanel);
  if(index<0 || index>=apCount){ lv_label_set_text(lv_label_create(infoPanel), "No AP selected"); return; }
  auto &a = aps[index];
  lv_obj_t *h = lv_label_create(infoPanel);
  lv_label_set_text_fmt(h, "SSID: %s", a.ssid.c_str()); lv_obj_align(h, LV_ALIGN_TOP_LEFT, 10, 10);
  lv_obj_t *b = lv_label_create(infoPanel);
  lv_label_set_text_fmt(b, "BSSID: %s", macToStr(a.bssid).c_str()); lv_obj_align(b, LV_ALIGN_TOP_LEFT, 10, 50);
  lv_obj_t *c = lv_label_create(infoPanel);
  lv_label_set_text_fmt(c, "Channel: %d  Band: %s", a.channel, bandOf(a.channel)); lv_obj_align(c, LV_ALIGN_TOP_LEFT, 10, 90);
  lv_obj_t *r = lv_label_create(infoPanel);
  lv_label_set_text_fmt(r, "RSSI: %d dBm", a.rssi); lv_obj_align(r, LV_ALIGN_TOP_LEFT, 10, 130);

  // แถบความแรงสัญญาณ
  int w = (RES_H - 480);
  lv_obj_t *bar = lv_bar_create(infoPanel); lv_obj_set_size(bar, w-40, 20); lv_obj_align(bar, LV_ALIGN_TOP_LEFT, 10, 170);
  lv_bar_set_range(bar, -100, -20); lv_bar_set_value(bar, a.rssi, LV_ANIM_OFF);
}

/************ Setup & Loop ************/
void setup(){
  pinMode(BTN_A, INPUT_PULLUP); pinMode(BTN_B, INPUT_PULLUP);
  Serial.begin(115200);

  // Init LCD
  lcd.init(); lcd.setRotation(1); // แนวนอน 800x480

  // Init LVGL buffers (double-buffer)
  size_t buf_pixels = RES_H * 40; // แถวละ 40 พิกเซล
  buf1 = (lv_color_t*)heap_caps_malloc(buf_pixels * sizeof(lv_color_t), MALLOC_CAP_DMA);
  buf2 = (lv_color_t*)heap_caps_malloc(buf_pixels * sizeof(lv_color_t), MALLOC_CAP_DMA);
  lv_init(); lv_disp_draw_buf_init(&draw_buf, buf1, buf2, buf_pixels);

  static lv_disp_drv_t disp_drv; lv_disp_drv_init(&disp_drv);
  disp_drv.hor_res = RES_H; disp_drv.ver_res = RES_V; disp_drv.flush_cb = my_disp_flush; disp_drv.draw_buf = &draw_buf;
  lv_disp_drv_register(&disp_drv);

  // Touch
  ctp_init();
  static lv_indev_drv_t indev_drv; lv_indev_drv_init(&indev_drv);
  indev_drv.type = LV_INDEV_TYPE_POINTER; indev_drv.read_cb = my_touch_read; lv_indev_drv_register(&indev_drv);

  // Build UI
  build_ui();
  scan_wifi(); refresh_list(); show_info(sel=0);
  lastScan = millis();
}

void loop(){
  lv_timer_handler();
  delay(5);

  // ปุ่มสำรองการเลื่อน (กรณีทัชยังไม่พร้อม)
  static uint32_t lastBtn=0; if (millis()-lastBtn>180){
    if (digitalRead(BTN_A)==LOW){ sel = (sel-1+apCount)%apCount; show_info(sel); lastBtn=millis(); }
    if (digitalRead(BTN_B)==LOW){ sel = (sel+1)%apCount; show_info(sel); lastBtn=millis(); }
  }

  // สแกนอัตโนมัติตามคาบ
  if (millis()-lastScan > scanIntervalMs){ lastScan = millis(); scan_wifi(); refresh_list(); if(sel>=apCount) sel=apCount-1; if(sel<0) sel=0; show_info(sel); }
}
