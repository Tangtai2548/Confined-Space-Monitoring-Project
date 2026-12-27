#include <Arduino.h>
#include <U8g2lib.h>
#include <SPI.h>
#include <WiFi.h>
#include <time.h>
#include "config.h"
#include "display.h"
#include "history.h"

// ถ้าจอยังดับสนิท ให้ดูผลการสแกนบัส I2C บน Serial ก่อน จอ OLED จะตอบที่ที่อยู่
// 0x3C บางรุ่นเป็น 0x3D ถ้าที่อยู่ถูกแล้วแต่ภาพเพี้ยน แปลว่าเดาชิปควบคุมผิด
// ให้ลองเปลี่ยนไปใช้ตัวใดตัวหนึ่งต่อไปนี้แทน:
//   U8G2_SSD1309_128X64_NONAME2_F_HW_I2C   (จอ SSD1309 อีกรุ่นย่อยหนึ่ง)
//   U8G2_SH1106_128X64_NONAME_F_HW_I2C     (โมดูลขนาด 1.3 นิ้ว)
//
// ข้อควรรู้ที่สำคัญ: การสแกน I2C ตรวจหาอุปกรณ์จากการตอบ ACK แต่ชิป SSD1306/1309
// ในโหมด I2C เป็นอุปกรณ์ที่ "เขียนอย่างเดียว" บอร์ดบางรุ่นไม่เชื่อมขา SDAIN กับ
// SDAOUT เข้าด้วยกัน จอจึงตอบ ACK ไม่ได้ทั้งที่รับคำสั่งได้ครบทุกอย่าง
// การที่จอไม่ปรากฏในผลสแกนจึงยังพิสูจน์ไม่ได้ว่าจอเสีย ต้องลองสั่งให้มันวาดภาพดู
#if OLED_SPI
// จอ 2.42" บนบัส SPI ของตัวเอง ขา SCK/MOSI ถูกตรึงไว้ที่ฮาร์ดแวร์ SPI ของ ESP32
// จึงไม่ปรากฏในบรรทัดนี้ - ต้องต่อตามที่ตรึงไว้เท่านั้น (ดู config.h)
//
// ถ้าภาพขึ้นแต่เพี้ยนหรือเลื่อน ให้ลองเปลี่ยนเป็น NONAME2 ซึ่งเป็นรุ่นย่อยที่ลำดับ
// การจ่ายไฟภายในต่างกันเล็กน้อย เป็นวิธีแก้เดียวกับฝั่ง I2C
static U8G2_SSD1309_128X64_NONAME0_F_4W_HW_SPI u8g2(U8G2_R0, OLED_SPI_CS, OLED_SPI_DC, OLED_SPI_RST);
#elif OLED_128X32
static U8G2_SSD1306_128X32_UNIVISION_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE, I2C_SCL, I2C_SDA);
#else
static U8G2_SSD1309_128X64_NONAME0_F_HW_I2C   u8g2(U8G2_R0, U8X8_PIN_NONE, I2C_SCL, I2C_SDA);
#endif

static Page currentPage = PAGE_SUMMARY;   // หน้าแรกที่เห็นตอนเปิดเครื่อง

/* ---------- สถานะการดับจอ ----------
   lastWake  เวลาที่มีคนกดปุ่มครั้งล่าสุด (เริ่มนับจากตอนบูต ถือว่าเพิ่งมีคนดู)
   asleep    จอดับอยู่จริงหรือไม่ ใช้กันไม่ให้ส่งภาพเปล่าซ้ำทุก 250 ms */
static unsigned long lastWake = 0;
static bool          asleep   = false;

bool displayBegin() {
#if OLED_SPI
  // เปิดบัส SPI เองก่อนโดยไม่ผูกขา MISO (-1) จอเป็นอุปกรณ์รับอย่างเดียวจึงไม่ใช้
  // MISO อยู่แล้ว แต่ถ้าปล่อยให้ U8g2 เปิดเอง มันจะยึด GPIO19 เป็น MISO ซึ่งตอนนี้
  // เป็นขาไฟเขียวของ O2 (ผังขา 7 ต.ค. 2569) · การเรียก SPI.begin() ซ้ำภายใน
  // u8g2.begin() จะไม่ทำอะไรเพราะบัสเปิดอยู่แล้ว
  SPI.begin(SCK, -1, MOSI, -1);
#endif
  bool ok = u8g2.begin();
#if OLED_SPI
  u8g2.setBusClock(OLED_SPI_CLOCK_HZ);
#else
  u8g2.setBusClock(I2C_CLOCK_HZ);
#endif
  u8g2.enableUTF8Print();
  lastWake = millis();
  return ok;
}

bool displayWake() {
  lastWake = millis();
  if (!asleep) return false;
  asleep = false;
  return true;        // การกดครั้งนี้ถูกใช้ไปกับการปลุกจอ ไม่ใช่เปลี่ยนหน้า
}

void displayNextPage() {
  currentPage = (Page)((currentPage + 1) % PAGE_COUNT);
}

Page displayCurrentPage() {
  return currentPage;
}

void displaySplash(const char *line1, const char *line2) {
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x12_tr);
  u8g2.drawStr(0, 12, line1);
  u8g2.drawStr(0, 26, line2);
  u8g2.sendBuffer();
}

// แถบสถานะด้านบนที่ทุกหน้าใช้ร่วมกัน ชื่อหน้าอยู่ซ้าย สถานะ WiFi อยู่ขวา
//
// ระหว่างอยู่ในโหมดป้อนค่าจำลอง แถบทั้งแถบถูกกลับสีแล้วขึ้นคำว่า SIM
// การกลับสีถูกเลือกเพราะเป็นสัญญาณที่มองเห็นได้จากมุมตาโดยไม่ต้องอ่านตัวอักษร
// และเห็นเหมือนกันทุกหน้า - คนที่ยืนอยู่ข้างกล่องต้องรู้ภายในหนึ่งวินาทีว่า
// ตัวเลขบนจอนี้ไม่ใช่ค่าที่วัดได้ ถ้าไม่มีสัญญาณนี้ กล่องที่ถูกตั้งให้แสดง
// "ปกติ" ค้างไว้จะดูเหมือนกล่องที่ทำงานปกติทุกประการ ซึ่งคืออันตรายทั้งหมด
// ของการมีโหมดนี้อยู่ในเครื่อง
static void drawHeader(const char *title) {
  u8g2.setFont(u8g2_font_5x8_tr);

  if (simActive()) {
    u8g2.drawBox(0, 0, 128, 9);
    u8g2.setDrawColor(0);            // วาดตัวอักษรเป็นสีพื้น = ตัวหนังสือกลับสี
    u8g2.drawStr(0, 6, title);
    char sim[12];
    // นับถอยหลังบนจอด้วย เพราะคนที่ยืนอยู่ตรงนั้นควรรู้ว่ากล่องจะกลับมาเฝ้าจริง
    // อีกกี่วินาที โดยไม่ต้องไปเปิดหน้าเว็บดู
    snprintf(sim, sizeof(sim), "SIM %lus", (unsigned long)simSecondsLeft());
    u8g2.drawStr(128 - u8g2.getStrWidth(sim), 6, sim);
    u8g2.setDrawColor(1);
    return;
  }

  u8g2.drawStr(0, 6, title);

  const char *net = (WiFi.status() == WL_CONNECTED) ? "WiFi" : "----";
  const int netW = u8g2.getStrWidth(net);
  u8g2.drawStr(128 - netW, 6, net);

  /* ---------- นาฬิกาบนแถบสถานะ ----------

     วางชิดซ้ายของป้าย WiFi ไม่ใช่กึ่งกลางแถบ เพราะชื่อหน้าที่ยาวที่สุด
     ("ENVIRONMENT" / "COMBUSTIBLE") กว้าง 55 px ด้วยฟอนต์ 5x8 ซึ่งกินถึง
     กึ่งกลางพอดี · ชิดขวาแบบนี้เหลือช่องว่างเสมอไม่ว่าหน้าไหน

     ยังไม่ได้ตั้งนาฬิกา = ขึ้น --:-- ไม่ใช่เวลาที่นับจากตอนบูต ด้วยเหตุผล
     เดียวกับที่ stampNow() ใน notify.cpp ยอมไม่พิมพ์เวลาเลยดีกว่าพิมพ์ผิด:
     ตัวเลขที่ดูเหมือนเวลาจะถูกอ่านเป็นเวลาจริงเสมอ · และบนเครือข่าย OT ของ
     กฟผ. ที่ NTP ถูกบล็อก กรณีนี้เกิดขึ้นจริงมาแล้ว ไม่ใช่กรณีสมมติ
     (ดู syncClockFromDate() ใน firebase.cpp) - เกณฑ์ 1600000000 เป็นตัวเดียว
     กับที่อีกสองไฟล์ใช้ตัดสินว่านาฬิกาใช้ได้แล้วหรือยัง */
  char hm[8];
  const time_t tnow = time(nullptr);
  if (tnow > 1600000000) {
    struct tm tmv;
    localtime_r(&tnow, &tmv);
    snprintf(hm, sizeof(hm), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
  } else {
    snprintf(hm, sizeof(hm), "--:--");
  }
  u8g2.drawStr(128 - netW - 3 - u8g2.getStrWidth(hm), 6, hm);

  u8g2.drawHLine(0, 8, 128);
}

static void drawMain(const Reading &r, AlarmState alarm, GasState gas) {
  drawHeader("OXYGEN");

  char buf[16];
  if (r.o2Valid) snprintf(buf, sizeof(buf), "%.1f", r.o2);
  else           snprintf(buf, sizeof(buf), "--.-");

  const char *txt = alarmText(alarm);
  bool danger = (alarm == ALARM_O2_LOW || alarm == ALARM_O2_HIGH || alarm == ALARM_SENSOR_FAULT);

  // ก๊าซติดไฟไม่ได้อยู่ใน AlarmState แต่หน้าแรกต้องพูดแทนอันตรายทั้งสองชนิด
  // มิฉะนั้นกล่องที่วัดได้ 24 %LEL พร้อมออกซิเจนปกติ จะขึ้นคำว่า NORMAL ตัวโต
  // ค้างไว้ ซึ่งแย่กว่าการไม่มีคำบอกสถานะเลย
  //
  // ช่องข้อความมีที่ให้คำเดียว จึงต้องเลือก และเลือกตามลำดับนี้: ก๊าซระดับ
  // อันตรายมาก่อนทุกอย่าง เพราะบรรยากาศที่กำลังเข้าใกล้จุดติดไฟเป็นภัยต่อทุกคน
  // ที่อยู่แถวนั้น รวมถึงคนที่จะเข้าไปช่วย ไม่ใช่เฉพาะคนที่อยู่ข้างใน ส่วนระดับ
  // เตือนมาทีหลังสถานะของออกซิเจน ตัวเลขของทั้งสองอันตรายดูได้ครบที่หน้า
  // COMBUSTIBLE และที่หน้าเว็บ
  if (gas == GAS_ALARM) {
    txt = "GAS ALARM";
    danger = true;
  } else if (gas == GAS_WARN && !danger) {
    txt = "GAS WARN";
    danger = true;
  }

#if OLED_128X32
  // ใต้แถบหัวเหลือพื้นที่เพียง 23 พิกเซล ข้อความสถานะจึงถูกวางไว้ข้างตัวเลข
  // แทนที่จะมีแถบของตัวเอง และตัวเลขลดขนาดฟอนต์ลงเหลือ 18 พิกเซล
  u8g2.setFont(u8g2_font_helvB18_tr);
  int w = u8g2.getStrWidth(buf);
  u8g2.drawStr(2, 30, buf);

  u8g2.setFont(u8g2_font_5x8_tr);
  u8g2.drawStr(2 + w + 3, 30, "%");

  // กลับสีพื้นหลังตรงคำที่บอกสถานะ ให้ผลแบบ "มองข้ามไม่ได้" เหมือนกับที่
  // layout ของจอ 128x64 ได้จากแถบเต็มความกว้าง
  int sw = u8g2.getStrWidth(txt);
  int sx = 128 - sw - 2;
  if (danger) {
    u8g2.drawBox(sx - 2, 12, sw + 4, 11);
    u8g2.setDrawColor(0);
  }
  u8g2.drawStr(sx, 20, txt);
  u8g2.setDrawColor(1);
#else
  u8g2.setFont(u8g2_font_helvB24_tr);
  int w = u8g2.getStrWidth(buf);
  u8g2.drawStr(4, 40, buf);

  u8g2.setFont(u8g2_font_6x12_tr);
  u8g2.drawStr(4 + w + 4, 40, "%");

  /* ---------- ยังไม่ถึงเวลาที่ค่าจะเข้าที่ (5 ธ.ค. 2569) ----------
     ตัวเลขที่อ่านได้ตอนนี้ใช้ตัดสินอันตรายได้ (แถบสถานะข้างล่างยังทำงานเต็มที่)
     แต่ยังไม่ควรจดไปใช้เป็นค่าวัดเชิงปริมาณ บรรทัดนี้บอกความต่างนั้นให้คนที่
     ยืนอยู่หน้ากล่องรู้ โดยไม่ต้องไปเปิดรายงานดู

     หายไปเองเมื่อถึงเวลา เพราะบรรทัดที่ขึ้นค้างตลอดจะกลายเป็นส่วนหนึ่งของ
     ฉากหลังภายในหนึ่งสัปดาห์ แล้วไม่มีใครอ่านมันอีกเลย */
  uint16_t o2Left = sensorsSettleMinLeft(SETTLE_O2);
  if (o2Left) {
    char st[28];
    snprintf(st, sizeof(st), "settling - %u min", (unsigned)o2Left);
    u8g2.setFont(u8g2_font_5x8_tr);
    u8g2.drawStr(4, 48, st);
  }

  // แถบสถานะ จะกลับสีเมื่อค่าที่อ่านได้อยู่นอกช่วงปลอดภัย เพื่อให้มองปราดเดียว
  // ก็รู้ทันทีโดยไม่มีทางเข้าใจผิด
  if (danger) {
    u8g2.drawBox(0, 50, 128, 14);
    u8g2.setDrawColor(0);
  }
  u8g2.setFont(u8g2_font_6x12_tr);
  u8g2.drawStr((128 - u8g2.getStrWidth(txt)) / 2, 61, txt);
  u8g2.setDrawColor(1);
#endif
}

/* ---------- หน้ารวมสี่ค่าหลัก ----------

   มีไว้ตอบคำถาม "ตอนนี้เป็นยังไงบ้าง" ในการมองครั้งเดียว โดยไม่ต้องกดปุ่มไล่
   สี่หน้า ซึ่งเป็นสิ่งที่ต้องทำบ่อยที่สุดตอนใช้งานจริง

   กฎที่ห้ามผ่อนแม้พื้นที่จะน้อยลง เพราะเป็นกฎเรื่องความปลอดภัย ไม่ใช่เรื่องพื้นที่:

     1. เมื่อ %LEL เชื่อถือไม่ได้ ห้ามแสดงตัวเลข ต้องขึ้นคำว่า UNRELIABLE แทน
        (ตัวเลขคือสิ่งที่คนอ่านแล้วจำไป คำเตือนข้างๆ คือสิ่งที่คนอ่านผ่าน)
     2. แถบสถานะด้านล่างพูดแทนอันตรายทั้งสองชนิด และกลับสีเมื่อมีอันตราย
        หน้ารวมที่ขึ้นตัวเลขสวยๆ สี่ค่าโดยไม่บอกว่ากำลังมีเหตุ จะแย่กว่าไม่มี
        หน้านี้เลย
     3. สัญญาณที่ค้างอยู่ (latched) ต้องมองเห็น เพราะตัวเลข %LEL ที่กลับมาปกติ
        แล้วคู่กับคำว่า ALARM จะถูกอ่านว่ากล่องเสีย ถ้าไม่บอกว่าค้างไว้ตั้งใจ */
static void drawSummary(const Reading &r, AlarmState alarm, GasState gas) {
  drawHeader("SUMMARY");

  char val[16], buf[28];

  // เลือกข้อความสถานะด้วยกฎชุดเดียวกับหน้าแรกเป๊ะๆ ไม่ตัดสินใหม่เอง
  // ถ้าสองหน้าใช้กฎคนละชุด จะมีบางสถานการณ์ที่สองหน้าบอกไม่ตรงกัน
  const char *txt = alarmText(alarm);
  bool danger = (alarm == ALARM_O2_LOW || alarm == ALARM_O2_HIGH ||
                 alarm == ALARM_SENSOR_FAULT);
  if (gas == GAS_ALARM)                  { txt = "GAS ALARM"; danger = true; }
  else if (gas == GAS_WARN && !danger)   { txt = "GAS WARN";  danger = true; }
  else if (gas == GAS_UNRELIABLE && !danger) { txt = "LEL UNRELIABLE"; danger = true; }
  if (gasLatched()) txt = "GAS ALARM (LATCHED)";

#if OLED_128X32
  // ใต้แถบหัวเหลือ 23 พิกเซล พอสำหรับสองแถวเล็กเท่านั้น จึงตัดชื่อค่าออก
  // แล้วให้หน่วยทำหน้าที่สื่อความหมายแทน
  u8g2.setFont(u8g2_font_5x8_tr);

  if (r.o2Valid) snprintf(val, sizeof(val), "%.1f", r.o2);
  else           snprintf(val, sizeof(val), "--.-");
  if (gas == GAS_UNRELIABLE)      snprintf(buf, sizeof(buf), "O2 %s  LEL ----", val);
  else if (isnan(r.lelPercent))   snprintf(buf, sizeof(buf), "O2 %s  LEL --.-", val);
  else snprintf(buf, sizeof(buf), "O2 %s  LEL %.1f", val,
                r.lelPercent < 0.0f ? 0.0f : r.lelPercent);
  u8g2.drawStr(2, 17, buf);

  if (isnan(r.tempC)) snprintf(buf, sizeof(buf), "--.-C");
  else                snprintf(buf, sizeof(buf), "%.1fC", r.tempC);
  u8g2.drawStr(2, 26, buf);
  if (isnan(r.humidity)) snprintf(buf, sizeof(buf), "--.-%%RH");
  else                   snprintf(buf, sizeof(buf), "%.0f%%RH", r.humidity);
  u8g2.drawStr(40, 26, buf);

  int sw = u8g2.getStrWidth(txt);
  int sx = 128 - sw - 2;
  if (danger) { u8g2.drawBox(sx - 2, 19, sw + 4, 9); u8g2.setDrawColor(0); }
  u8g2.drawStr(sx, 26, txt);
  u8g2.setDrawColor(1);
#else
  // จอ 128x64: สองแถวบนเป็นค่าที่ใช้ตัดสินความปลอดภัย จึงได้ฟอนต์ใหญ่กว่า
  // ส่วนอุณหภูมิกับความชื้นเป็นข้อมูลประกอบ อยู่แถวเล็กแถวเดียวกัน
  u8g2.setFont(u8g2_font_5x8_tr);
  u8g2.drawStr(2, 22, "O2");
  u8g2.drawStr(2, 36, "LEL");

  u8g2.setFont(u8g2_font_8x13B_tr);
  if (r.o2Valid) snprintf(val, sizeof(val), "%.1f", r.o2);
  else           snprintf(val, sizeof(val), "--.-");
  u8g2.drawStr(30, 23, val);
  u8g2.setFont(u8g2_font_5x8_tr);
  u8g2.drawStr(30 + 34, 23, "%vol");

  if (gas == GAS_UNRELIABLE) {
    // กลับสีเฉพาะแถบของแถวนี้ ให้เห็นชัดว่าค่านี้ใช้ไม่ได้ โดยไม่กลบอีกสามค่า
    u8g2.drawBox(28, 26, 100, 12);
    u8g2.setDrawColor(0);
    u8g2.setFont(u8g2_font_6x12_tr);
    u8g2.drawStr(31, 36, "UNRELIABLE");
    u8g2.setDrawColor(1);
  } else if (isnan(r.lelPercent)) {
    u8g2.setFont(u8g2_font_8x13B_tr);
    u8g2.drawStr(30, 37, "--.-");
    u8g2.setFont(u8g2_font_5x8_tr);
    u8g2.drawStr(30 + 34, 37, "%LEL");
  } else {
    u8g2.setFont(u8g2_font_8x13B_tr);
    snprintf(val, sizeof(val), "%.1f", r.lelPercent < 0.0f ? 0.0f : r.lelPercent);
    u8g2.drawStr(30, 37, val);
    u8g2.setFont(u8g2_font_5x8_tr);
    u8g2.drawStr(30 + 34, 37, "%LEL");
  }

  u8g2.setFont(u8g2_font_5x8_tr);
  if (isnan(r.tempC)) snprintf(buf, sizeof(buf), "--.- C");
  else                snprintf(buf, sizeof(buf), "%.1f C", r.tempC);
  u8g2.drawStr(2, 47, buf);
  if (isnan(r.humidity)) snprintf(buf, sizeof(buf), "--.- %%RH");
  else                   snprintf(buf, sizeof(buf), "%.1f %%RH", r.humidity);
  u8g2.drawStr(128 - u8g2.getStrWidth(buf) - 2, 47, buf);

  // ช่องว่างระหว่างอุณหภูมิกับความชื้นพอดีกับตัวย่อสั้น ๆ · หน้ารวมคือหน้าที่
  // คนมองเพื่อตัดสินใจว่า "ใช้ตัวเลขนี้ได้ไหม" จึงต้องมีตัวบอกด้วย แม้จะสั้นกว่า
  // หน้า OXYGEN ก็ตาม
  uint16_t o2Left = sensorsSettleMinLeft(SETTLE_O2);
  if (o2Left) {
    char st[12];
    snprintf(st, sizeof(st), "O2 %um", (unsigned)o2Left);
    u8g2.drawStr((128 - u8g2.getStrWidth(st)) / 2, 47, st);
  }

  // แถบสถานะเต็มความกว้าง เหมือนหน้าแรก เพื่อให้ "มองข้ามไม่ได้"
  if (danger) { u8g2.drawBox(0, 50, 128, 14); u8g2.setDrawColor(0); }
  u8g2.setFont(u8g2_font_6x12_tr);
  u8g2.drawStr((128 - u8g2.getStrWidth(txt)) / 2, 61, txt);
  u8g2.setDrawColor(1);
#endif
}

// วาดหนึ่งแถวในรูปแบบ "ชื่อค่า        ตัวเลข หน่วย" โดยชิดตัวเลขไปทางขอบขวา
static void drawEnvRow(int y, const char *label, float v, const char *unit) {
  char buf[24];
  u8g2.drawStr(2, y, label);
  if (isnan(v)) snprintf(buf, sizeof(buf), "--.- %s", unit);
  else          snprintf(buf, sizeof(buf), "%.1f %s", v, unit);
  u8g2.drawStr(128 - u8g2.getStrWidth(buf) - 2, y, buf);
}

static void drawEnv(const Reading &r) {
  drawHeader("ENVIRONMENT");

  // BME280 เป็นอุปกรณ์เสริม จึงบอกไปตรงๆ ว่าไม่มี ดีกว่าแสดงเป็นแถวขีดๆ
  // ซึ่งจะอ่านดูเหมือนเซนเซอร์ที่เพิ่งเสียไป
  bool none = isnan(r.tempC) && isnan(r.humidity) && isnan(r.pressure);

#if OLED_128X32
  u8g2.setFont(u8g2_font_5x8_tr);
  if (none) { u8g2.drawStr(30, 22, "no BME280"); return; }

  // ใช้สองแถวแทนสามแถว โดยตัดชื่อค่าออกและให้หน่วยเป็นตัวสื่อความหมายแทน
  // ซึ่งเป็นวิธีเดียวที่จะใส่ค่าสามค่าลงในพื้นที่สูง 23 พิกเซลได้
  char buf[32];
  if (isnan(r.tempC)) snprintf(buf, sizeof(buf), "--.-C");
  else                snprintf(buf, sizeof(buf), "%.1fC", r.tempC);
  u8g2.drawStr(2, 19, buf);

  if (isnan(r.humidity)) snprintf(buf, sizeof(buf), "--.-%%RH");
  else                   snprintf(buf, sizeof(buf), "%.1f%%RH", r.humidity);
  u8g2.drawStr(128 - u8g2.getStrWidth(buf) - 2, 19, buf);

  if (isnan(r.pressure)) snprintf(buf, sizeof(buf), "---- hPa");
  else                   snprintf(buf, sizeof(buf), "%.1f hPa", r.pressure);
  u8g2.drawStr((128 - u8g2.getStrWidth(buf)) / 2, 30, buf);
#else
  u8g2.setFont(u8g2_font_6x12_tr);
  if (none) { u8g2.drawStr(22, 36, "no BME280"); return; }

  drawEnvRow(22, "Temp",     r.tempC,    "C");
  drawEnvRow(37, "Humidity", r.humidity, "%RH");
  drawEnvRow(52, "Pressure", r.pressure, "hPa");

  /* BME280 ติดอยู่ "ในกล่อง" ร่วมกับฮีตเตอร์ MQ ที่กินไฟราว 450 mA และบริดจ์
     pellistor อีก 300 mA ซึ่งทั้งหมดกลายเป็นความร้อนอยู่ในกล่องเดียวกัน
     อุณหภูมิที่อ่านได้จึงสูงกว่าอากาศข้างนอกเสมอ ไม่ใช่อุณหภูมิของบรรยากาศ
     ที่กำลังเฝ้าระวัง - ต้องเขียนกำกับไว้ ไม่งั้นจะถูกอ่านว่าเป็นค่าของพื้นที่ */
  u8g2.setFont(u8g2_font_5x8_tr);
  u8g2.drawStr(2, 63, "measured inside enclosure");
#endif
}

// หน้าแสดงก๊าซติดไฟ ค่า %LEL มาก่อนและตัวใหญ่ที่สุด เพราะเป็นตัวเลขเดียวในหน้านี้
// ที่อยู่ในหน่วยซึ่งเกณฑ์ความปลอดภัยเขียนอ้างอิงไว้จริง ส่วนตัวเลขจาก MQ ที่อยู่
// ด้านล่างเป็นแรงดันดิบซึ่งไม่มีความหมายในตัวเอง
static void drawLel(const Reading &r, GasState gas) {
  drawHeader("COMBUSTIBLE");

  char buf[24];
  if (isnan(r.lelPercent)) {
    u8g2.setFont(u8g2_font_5x8_tr);
    u8g2.drawStr(20, OLED_H / 2 + 6, "no VQ21TB / ADS1115");
    return;
  }

  // ออกซิเจนต่ำเกินกว่าที่ bead จะเผาก๊าซได้ ตัวเลขที่มีอยู่ต่ำกว่าความจริง
  // จึงต้องไม่แสดงมันเลย ไม่ใช่แสดงพร้อมคำเตือน - ตัวเลขที่อยู่บนจอคือสิ่งที่คน
  // อ่านแล้วจำไป ส่วนคำเตือนข้างๆ คือสิ่งที่คนอ่านผ่าน
  if (gas == GAS_UNRELIABLE) {
    u8g2.drawBox(0, 10, 128, OLED_H - 10);
    u8g2.setDrawColor(0);
    u8g2.setFont(u8g2_font_6x12_tr);
    u8g2.drawStr((128 - u8g2.getStrWidth("LEL UNRELIABLE")) / 2, OLED_H == 32 ? 22 : 34,
                 "LEL UNRELIABLE");
    u8g2.setFont(u8g2_font_5x8_tr);
    u8g2.drawStr((128 - u8g2.getStrWidth("O2 too low to burn gas")) / 2,
                 OLED_H == 32 ? 31 : 48, "O2 too low to burn gas");
    u8g2.setDrawColor(1);
    return;
  }

  // ตรึงค่าต่ำสุดไว้ที่ศูนย์เฉพาะตอนแสดงผล เพราะบริดจ์จะแกว่งอยู่รอบๆ จุดที่
  // ปรับศูนย์ไว้ ค่าติดลบที่กะพริบไปมาอย่าง "-1 %LEL" จะอ่านดูเหมือนความผิดปกติ
  // ทั้งที่จริงคืออากาศสะอาด ส่วนตัวเลขมิลลิโวลต์ด้านล่างยังคงเครื่องหมายไว้
  //
  // ใช้ทศนิยมหนึ่งตำแหน่ง ไม่ใช่ปัดเป็นจำนวนเต็ม เพราะการปัดทำให้ค่า 19.9
  // แสดงเป็น "20" ข้างๆ สถานะที่ยังบอกว่า WARNING ตัวเลขจึงดูเหมือนแตะเกณฑ์
  // อันตรายแล้วทั้งที่คำข้างๆ บอกตรงกันข้าม
  float pct = r.lelPercent < 0.0f ? 0.0f : r.lelPercent;
  snprintf(buf, sizeof(buf), "%.1f", pct);

  // รับสถานะที่ตัดสินมาแล้วมาใช้ ไม่เทียบเกณฑ์เองซ้ำอีกรอบ เพราะสถานะที่ส่งมา
  // ผ่านกลไก hysteresis และการหน่วงเวลามาแล้ว การเทียบเองจากตัวเลขดิบตรงนี้จะทำให้
  // ป้ายบนจอกะพริบเป็น ok/WARNING สลับกันไปมา ในขณะที่บันทึกเหตุการณ์และการแจ้ง
  // เตือนยังถือว่าเหตุการณ์เดียวกันนั้นดำเนินอยู่ต่อเนื่อง
  bool danger = (gas == GAS_ALARM);
  bool warn   = (gas == GAS_WARN);

#if OLED_128X32
  u8g2.setFont(u8g2_font_helvB18_tr);
  int w = u8g2.getStrWidth(buf);
  u8g2.drawStr(2, 30, buf);
  u8g2.setFont(u8g2_font_5x8_tr);
  u8g2.drawStr(2 + w + 3, 30, "%LEL");

  // ระหว่างอุ่นเครื่องยังไม่มีการตัดสินใดๆ เกิดขึ้น จึงต้องบอกไปตรงๆ ไม่ใช่
  // แสดงคำว่า ok ข้างตัวเลขที่ยังไม่ได้ถูกตรวจสอบกับเกณฑ์เลยสักครั้ง
  //
  // คำว่า LATCHED มาก่อน DANGER เพราะเมื่อสัญญาณค้างอยู่ ตัวเลขที่เห็นข้างๆ
  // อาจกลับมาปกติแล้ว คนที่เห็นแค่ DANGER คู่กับเลขต่ำๆ จะสรุปว่ากล่องเสีย
  const char *tag = gasLatched() ? "LATCHED"
                  : danger ? "DANGER" : warn ? "WARNING"
                  : (gas == GAS_UNKNOWN) ? "warming" : "ok";
  int sw = u8g2.getStrWidth(tag);
  if (danger || warn) {
    u8g2.drawBox(128 - sw - 4, 12, sw + 4, 11);
    u8g2.setDrawColor(0);
  }
  u8g2.drawStr(128 - sw - 2, 20, tag);
  u8g2.setDrawColor(1);

  snprintf(buf, sizeof(buf), "%+.2f mV", r.lelMv);
  u8g2.drawStr(128 - u8g2.getStrWidth(buf) - 2, 30, buf);
#else
  u8g2.setFont(u8g2_font_helvB24_tr);
  int w = u8g2.getStrWidth(buf);
  u8g2.drawStr(4, 40, buf);
  u8g2.setFont(u8g2_font_6x12_tr);
  u8g2.drawStr(4 + w + 4, 40, "%LEL");

  snprintf(buf, sizeof(buf), "%+.2f mV  (methane cal)", r.lelMv);
  u8g2.setFont(u8g2_font_5x8_tr);
  u8g2.drawStr(4, 50, buf);

  char settleTag[30];
  const char *tag = gasLatched() ? "LATCHED - hold BTN 3s to clear"
                  : danger ? "DANGER" : warn ? "WARNING"
                  : (gas == GAS_UNKNOWN) ? "warming up" : "below alarm level";

  /* คำว่า "below alarm level" ตอนที่ค่ายังไม่นิ่ง คือการรับรองสิ่งที่ยังรับรอง
     ไม่ได้ · ช่วงนั้นจึงบอกเวลาที่เหลือแทน ส่วนคำเตือนและสัญญาณที่ค้างอยู่
     ห้ามถูกแทนที่เด็ดขาด เพราะอันตรายที่เห็นแล้วสำคัญกว่าความไม่นิ่งของค่า */
  if (!danger && !warn && !gasLatched() && gas != GAS_UNKNOWN) {
    uint16_t lelLeft = sensorsSettleMinLeft(SETTLE_LEL);
    if (lelLeft) {
      snprintf(settleTag, sizeof(settleTag), "settling - %u min",
               (unsigned)lelLeft);
      tag = settleTag;
    }
  }
  if (danger || warn) {
    u8g2.drawBox(0, 52, 128, 12);
    u8g2.setDrawColor(0);
  }
  u8g2.setFont(u8g2_font_6x12_tr);
  u8g2.drawStr((128 - u8g2.getStrWidth(tag)) / 2, 62, tag);
  u8g2.setDrawColor(1);
#endif
}

static void drawGas(const Reading &r) {
  drawHeader("GAS (MQ)");
  u8g2.setFont(u8g2_font_5x8_tr);

  if (isnan(r.mq2Volts)) {
    u8g2.drawStr(30, OLED_H / 2 + 6, "no MQ sensors");
    return;
  }

  char buf[48];
  bool calibrated = !isnan(r.mq2Ratio);
  bool anyPpm = !isnan(r.mq2Ppm) || !isnan(r.mq4Ppm) || !isnan(r.mq7Ppm);

  // ไล่จากหน่วยที่มีความหมายมากสุดลงไปหาน้อยสุด ทีละช่องแยกกัน:
  //   ppm   เมื่อสอบเทียบ R0 แล้ว ฮีตเตอร์อุ่นได้ที่ และผลอยู่ในช่วงกราฟ
  //   Rs/R0 เมื่อสอบเทียบแล้วแต่ผลหลุดช่วงกราฟ (นอกช่วง = "ไม่รู้" ไม่ใช่ตัวเลข)
  //   แรงดัน เมื่อยังไม่ได้สอบเทียบ
  // แยกทีละช่องเพราะสามตัวสอบเทียบเสร็จไม่พร้อมกัน การใช้ตัวใดตัวหนึ่งตัดสิน
  // ทั้งบรรทัดจะซ่อนความคืบหน้าของอีกสองตัว
  char c2[14], c4[14], c7[14];
  // ติดหน่วยไปกับตัวเลขทุกช่อง ไม่ใช่บอกหน่วยรวมไว้บรรทัดเดียวข้างล่าง เพราะ
  // สามช่องนี้อยู่คนละหน่วยกันได้พร้อมกัน (สอบเทียบเสร็จไม่พร้อมกัน) หน่วยเดียว
  // กำกับทั้งบรรทัดจึงอ่านผิดได้ว่าเลขทุกตัวเป็น ppm
  #define MQ_OLED_CELL(b, ppm, ratio, volts)                        \
    (!isnan(ppm)   ? snprintf(b, sizeof(b), "%.0f ppm", ppm)        \
   : !isnan(ratio) ? snprintf(b, sizeof(b), "%.2f Rs/R0", ratio)    \
                   : snprintf(b, sizeof(b), "%.2f V", volts))
  MQ_OLED_CELL(c2, r.mq2Ppm, r.mq2Ratio, r.mq2Volts);
  MQ_OLED_CELL(c4, r.mq4Ppm, r.mq4Ratio, r.mq4Volts);
  MQ_OLED_CELL(c7, r.mq7Ppm, r.mq7Ratio, r.mq7Volts);
  #undef MQ_OLED_CELL
  snprintf(buf, sizeof(buf), "2:%s 4:%s 7:%s", c2, c4, c7);

#if OLED_128X32
  u8g2.drawStr(2, 19, buf);
  u8g2.drawStr(2, 30, !r.mqWarm ? "heaters warming up"
                      : anyPpm  ? "ppm approx - not for decisions"
                                : (calibrated ? "Rs/R0" : "volts - uncalibrated"));
#else
  // จอใหญ่แยกบรรทัดละตัว เพราะมีหน่วยติดมาด้วยแล้วสามตัวใส่บรรทัดเดียวไม่พอ
  (void)buf;
  char row[36];
  snprintf(row, sizeof(row), "MQ-2 %s", c2);  u8g2.drawStr(2, 19, row);
  snprintf(row, sizeof(row), "MQ-4 %s", c4);  u8g2.drawStr(2, 29, row);
  snprintf(row, sizeof(row), "MQ-7 %s", c7);  u8g2.drawStr(2, 39, row);
  /* MQ_WARMUP_MS (3 นาที) สั้นกว่าที่วัดได้จริงถึง 35 เท่า ตามหัวข้อ 4.10 ·
     บรรทัดนี้จึงไม่หยุดเตือนที่ 3 นาทีเหมือนเดิม แต่ไล่ต่อจนถึงเวลาที่วัดได้จริง */
  char mqLine[34];
  uint16_t mqLeft = sensorsSettleMinLeft(SETTLE_MQ);
  if (!r.mqWarm) {
    snprintf(mqLine, sizeof(mqLine), "%s", "heaters warming up");
  } else if (mqLeft) {
    snprintf(mqLine, sizeof(mqLine), "settling - %u min", (unsigned)mqLeft);
  } else {
    snprintf(mqLine, sizeof(mqLine), "%s",
             anyPpm ? "ppm approx - not for use"
                    : (calibrated ? "ratio only - no ppm curve"
                                  : "volts - uncalibrated"));
  }
  u8g2.drawStr(2, 49, mqLine);

  // บรรทัดเทียบ MQ-4 กับ pellistor - เหตุผลที่ทำเฉพาะ MQ-4 อยู่ใน sensors.h
  // แสดงคู่กันบรรทัดเดียวเพราะจุดประสงค์คือ "เทียบ" ไม่ใช่ดูทีละตัว
  // และติดคำว่า approx ไว้เสมอ เพราะค่าจาก MQ ยังไม่เคยเทียบกับก๊าซที่ทราบ
  // ความเข้มข้น มันเป็นค่าบ่งชี้ ไม่ใช่ผลการวัด
  if (!isnan(r.mq4Lel)) {
    snprintf(row, sizeof(row), "MQ4~%.1f bead %.1f %%LEL",
             r.mq4Lel, isnan(r.lelPercent) ? 0.0f : r.lelPercent);
    u8g2.drawStr(2, 59, row);
  } else {
    u8g2.drawStr(2, 59, "MQ7 not CO-valid (no cycling)");
  }
#endif
}

/* กราฟแนวโน้มใช้โค้ดชุดเดียวกันทั้งออกซิเจนและก๊าซติดไฟ ต่างกันแค่สามอย่าง:
   ช่องข้อมูลที่อ่าน เส้นเกณฑ์ที่วาด และการยึดพื้นกราฟ

   %LEL ยึดพื้นไว้ที่ 0 เสมอ ไม่ปล่อยให้ซูมตามข้อมูลเหมือนออกซิเจน เพราะเส้นที่
   ราบอยู่ก้นกรอบคือคำตอบว่า "ไม่มีก๊าซ" ซึ่งต้องอ่านออกทันที ส่วนออกซิเจนสนใจ
   การแกว่งรอบ 20.9 จึงต้องซูม */
static void drawTrend(bool lelMode) {
  drawHeader(lelMode ? "LEL TREND" : "O2 TREND");

  // กรอบกราฟคำนวณจากความสูงของจอ เพื่อให้จอทั้งสองขนาดใช้โค้ดชุดเดียวกันได้
  // ระยะขอบด้านล่างมีเฉพาะบนจอสูง ซึ่งเป็นที่วางข้อความบอกช่วงเวลา "n min"
  // ไว้ใต้กรอบ
  const int x0 = 22, y0 = (OLED_H == 32) ? 10 : 12, x1 = 127;
  const int y1 = (OLED_H == 32) ? OLED_H - 1 : 54;
  const int plotW = x1 - x0;
  const int plotH = y1 - y0;

  uint16_t n = historyCount();
  if (n < 2) {
    u8g2.setFont(u8g2_font_5x8_tr);
    u8g2.drawStr(28, OLED_H / 2 + 4, "collecting...");
    return;
  }
  #define HIST_VAL(i) (lelMode ? historyAt(i).lel : historyAt(i).o2)

  // ปรับสเกลตามข้อมูลอัตโนมัติ แต่ห้ามซูมแคบกว่าช่วง 1% เด็ดขาด มิฉะนั้นเส้น
  // กราฟที่ราบเรียบจะถูกขยายจนกลายเป็นสัญญาณรบกวนที่ไม่มีความหมาย
  float lo = 1e9f, hi = -1e9f;
  for (uint16_t i = 0; i < n; i++) {
    float v = HIST_VAL(i);
    if (isnan(v)) continue;
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
  if (lo > hi) {
    u8g2.setFont(u8g2_font_5x8_tr);
    u8g2.drawStr(40, OLED_H / 2 + 4, "no data");
    return;
  }
  if (lelMode) {
    // ยึดพื้นที่ 0 และสูงพ้นเกณฑ์อันตรายหนึ่งช่วงเสมอ
    lo = 0.0f;
    if (hi < LEL_ALARM_PERCENT * 1.3f) hi = LEL_ALARM_PERCENT * 1.3f;
    hi *= 1.05f;
  } else {
    if (hi - lo < 1.0f) {
      float mid = (hi + lo) / 2.0f;
      lo = mid - 0.5f;
      hi = mid + 0.5f;
    }
    float pad = (hi - lo) * 0.1f;
    lo -= pad;
    hi += pad;
  }

  u8g2.drawFrame(x0, y0, plotW + 1, plotH + 1);

  char lbl[8];
  u8g2.setFont(u8g2_font_5x8_tr);
  snprintf(lbl, sizeof(lbl), "%.1f", hi);
  u8g2.drawStr(0, y0 + 6, lbl);
  snprintf(lbl, sizeof(lbl), "%.1f", lo);
  u8g2.drawStr(0, y1, lbl);

  // เส้นประที่เกณฑ์ออกซิเจนพร่อง 19.5% จะวาดเมื่อเส้นนั้นอยู่ในกรอบที่มองเห็น
  float limit = lelMode ? LEL_ALARM_PERCENT : O2_MIN_SAFE;
  if (limit > lo && limit < hi) {
    int y = y1 - (int)((limit - lo) / (hi - lo) * plotH);
    for (int x = x0; x < x1; x += 4) u8g2.drawPixel(x, y);
  }

  // ตัวอย่างใหม่สุดอยู่ขอบขวา ข้อมูลเก่าจะเลื่อนออกไปทางซ้าย
  int prevX = -1, prevY = -1;
  for (int px = 0; px <= plotW; px++) {
    uint16_t idx = (n <= (uint16_t)plotW)
                     ? (uint16_t)((long)px * (n - 1) / plotW)
                     : (uint16_t)(n - 1 - (long)(plotW - px) * (n - 1) / plotW);
    float v = HIST_VAL(idx);
    if (isnan(v)) { prevX = -1; continue; }

    int x = x0 + px;
    int y = y1 - (int)((v - lo) / (hi - lo) * plotH);
    if (prevX >= 0) u8g2.drawLine(prevX, prevY, x, y);
    prevX = x;
    prevY = y;
  }

  // จอเตี้ยไม่มีที่ว่างใต้กราฟสำหรับข้อความบอกช่วงเวลา เพราะกรอบกราฟกินพื้นที่
  // ลงไปจนถึงขอบล่างอยู่แล้ว
#if !OLED_128X32
  u8g2.setFont(u8g2_font_5x8_tr);
  snprintf(lbl, sizeof(lbl), "%u min", (unsigned)(n * HISTORY_INTERVAL_MS / 60000UL));
  u8g2.drawStr(x0 + 2, 63, lbl);
#endif
  #undef HIST_VAL
}

/* ---------- หน้ารายงานสรุป ----------

   ตอบคำถามเดียวกับแท็บ "รายงานสรุป" บนหน้าเว็บ แต่คิดจากบัฟเฟอร์ในเครื่อง
   จึงอ่านได้แม้ไม่มีเน็ตและไม่มีใครเปิดหน้าเว็บ - ซึ่งเป็นสภาพปกติของคนที่
   ยืนอยู่หน้ากล่องจริง

   ช่วงเวลาที่สรุปคือเท่าที่บัฟเฟอร์เก็บไว้ (HISTORY_SIZE x HISTORY_INTERVAL_MS)
   ไม่ใช่ตั้งแต่เปิดเครื่อง จึงเขียนจำนวนนาทีกำกับไว้เสมอ ไม่ให้อ่านเป็น
   "ตลอดกะ" ทั้งที่เป็นแค่ชั่วโมงล่าสุด

   ช่องที่ไม่มีข้อมูลขึ้นขีด ไม่ขึ้นเลขศูนย์ ด้วยเหตุผลเดียวกับทุกที่ในโปรเจ็คนี้ */
static void drawReport() {
  drawHeader("REPORT");
  u8g2.setFont(u8g2_font_5x8_tr);

  uint16_t n = historyCount();
  if (n < 2) {
    u8g2.drawStr(24, OLED_H / 2 + 4, "collecting...");
    return;
  }

  float o2min = NAN, o2sum = 0, lelmax = NAN;
  uint16_t o2n = 0, okn = 0, valid = 0;
  for (uint16_t i = 0; i < n; i++) {
    HistoryPoint h = historyAt(i);
    bool o2ok = false, lelok = false;
    if (!isnan(h.o2)) {
      if (isnan(o2min) || h.o2 < o2min) o2min = h.o2;
      o2sum += h.o2; o2n++;
      o2ok = (h.o2 >= O2_MIN_SAFE && h.o2 <= O2_MAX_SAFE);
    }
    if (!isnan(h.lel)) {
      if (isnan(lelmax) || h.lel > lelmax) lelmax = h.lel;
      lelok = (h.lel < LEL_ALARM_PERCENT);
    }
    if (!isnan(h.o2)) valid++;
    // "อยู่ในเกณฑ์" ต้องผ่านทั้งสองแกน และนับเฉพาะช่วงที่วัดออกซิเจนได้จริง
    if (o2ok && (lelok || isnan(h.lel))) okn++;
  }

  char buf[34];
  int y = (OLED_H == 32) ? 18 : 20;
  const int step = (OLED_H == 32) ? 11 : 11;

  snprintf(buf, sizeof(buf), "last %u min  data %u%%",
           (unsigned)(n * HISTORY_INTERVAL_MS / 60000UL),
           (unsigned)lroundf(valid * 100.0f / n));
  u8g2.drawStr(2, y, buf); y += step;

  if (o2n) snprintf(buf, sizeof(buf), "O2 min %.1f  avg %.1f", o2min, o2sum / o2n);
  else     snprintf(buf, sizeof(buf), "O2 min --.-  avg --.-");
  u8g2.drawStr(2, y, buf); y += step;

#if !OLED_128X32
  if (!isnan(lelmax)) snprintf(buf, sizeof(buf), "LEL max %.1f %%LEL", lelmax);
  else                snprintf(buf, sizeof(buf), "LEL max --.- %%LEL");
  u8g2.drawStr(2, y, buf); y += step;

  snprintf(buf, sizeof(buf), "in range %u%% of samples",
           (unsigned)lroundf(okn * 100.0f / n));
  u8g2.drawStr(2, y, buf);
#else
  snprintf(buf, sizeof(buf), "LEL max %.1f  ok %u%%",
           isnan(lelmax) ? 0.0f : lelmax, (unsigned)lroundf(okn * 100.0f / n));
  u8g2.drawStr(2, y, buf);
#endif
}

static void drawNet() {
  drawHeader("NETWORK");
  char buf[40];
  unsigned long s = millis() / 1000UL;

#if OLED_128X32
  // มีแค่สองแถว หมายเลข IP เป็นสิ่งเดียวที่คุ้มค่าจะอ่านจากตัวกล่องโดยตรง
  // (เพราะเป็นทางที่ใช้เข้าถึงหน้า dashboard) จึงได้แถวเป็นของตัวเอง
  // ส่วนชื่อเครือข่ายกับความแรงสัญญาณใช้อีกแถวร่วมกัน
  u8g2.setFont(u8g2_font_5x8_tr);
  if (WiFi.status() == WL_CONNECTED) {
    snprintf(buf, sizeof(buf), "%s  %d", WiFi.SSID().c_str(), WiFi.RSSI());
    u8g2.drawStr(0, 19, buf);
    u8g2.drawStr(0, 30, WiFi.localIP().toString().c_str());
  } else {
    u8g2.drawStr(0, 19, "WiFi offline");
    snprintf(buf, sizeof(buf), "up %02lu:%02lu:%02lu", s / 3600, (s / 60) % 60, s % 60);
    u8g2.drawStr(0, 30, buf);
  }
#else
  u8g2.setFont(u8g2_font_6x12_tr);
  if (WiFi.status() == WL_CONNECTED) {
    snprintf(buf, sizeof(buf), "SSID %s", WiFi.SSID().c_str());
    u8g2.drawStr(0, 22, buf);
    u8g2.drawStr(0, 34, WiFi.localIP().toString().c_str());
    snprintf(buf, sizeof(buf), "RSSI %d dBm", WiFi.RSSI());
    u8g2.drawStr(0, 46, buf);
  } else {
    u8g2.drawStr(0, 22, "WiFi disconnected");
    u8g2.drawStr(0, 34, "retrying...");
  }

  snprintf(buf, sizeof(buf), "up %02lu:%02lu:%02lu", s / 3600, (s / 60) % 60, s % 60);
  u8g2.drawStr(0, 60, buf);
#endif
}

void displayRender(const Reading &r, AlarmState alarm, GasState gas) {
#if OLED_BLANK_AFTER_MS
  /* จอดับได้ก็ต่อเมื่อ "ทุกอย่างปกติ" เท่านั้น

     มีอันตรายอยู่ = ปลุกจอทันทีและกันไม่ให้ดับซ้ำตราบใดที่ยังไม่จบเหตุ
     รวมถึงสัญญาณที่ค้างรอคนกดรับทราบด้วย เพราะช่วงนั้นค่าที่วัดได้กลับมาปกติ
     แล้วแต่เรื่องยังไม่จบ - จอที่ดับไปตอนนั้นจะลบหลักฐานออกจากสายตาคนที่
     เพิ่งเดินมาถึง

     ช่วงอุ่นเครื่องก็ไม่ดับ เพราะเป็นช่วงที่คนยืนรอดูว่ากล่องเริ่มทำงานไหม */
  bool danger = (alarm != ALARM_OK && alarm != ALARM_WARMUP) ||
                gas == GAS_WARN || gas == GAS_ALARM || gasLatched() ||
                sensorsWarmingUp();
  if (danger) {
    lastWake = millis();
    asleep   = false;
  } else if (millis() - lastWake >= OLED_BLANK_AFTER_MS) {
    if (!asleep) {              // ส่งภาพเปล่าครั้งเดียว ไม่ใช่ทุกรอบที่วาด
      asleep = true;
      u8g2.clearBuffer();
      u8g2.sendBuffer();
    }
    return;
  }
#endif

  u8g2.clearBuffer();
  switch (currentPage) {
    case PAGE_SUMMARY: drawSummary(r, alarm, gas); break;
    case PAGE_MAIN:    drawMain(r, alarm, gas);    break;
    case PAGE_LEL:   drawLel(r, gas);    break;
    case PAGE_GRAPH:     drawTrend(false); break;
    case PAGE_GRAPH_LEL: drawTrend(true);  break;
    case PAGE_REPORT:    drawReport();     break;
    case PAGE_ENV:   drawEnv(r);         break;
    case PAGE_GAS:   drawGas(r);         break;
    case PAGE_NET:   drawNet();          break;
    default: break;
  }
  u8g2.sendBuffer();
}
