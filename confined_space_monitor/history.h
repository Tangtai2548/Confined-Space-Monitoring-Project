#pragma once
#include <Arduino.h>

// บัฟเฟอร์วงแหวน (ring buffer) ขนาดคงที่ เก็บค่าที่วัดได้ย้อนหลังไว้ใน RAM
// HISTORY_SIZE x HISTORY_INTERVAL_MS เป็นตัวกำหนดว่ากราฟจะย้อนหลังได้ไกลแค่ไหน
// RAM เป็นหน่วยความจำชั่วคราว ข้อมูลทั้งหมดในนี้จะหายเมื่อรีเซ็ต
// การบันทึกลง SD card หรือส่งขึ้นฐานข้อมูลบนคลาวด์เป็นงานของ milestone ถัดไป

struct HistoryPoint {
  float    o2;     // NAN = ตัวอย่างนี้ใช้ไม่ได้
  // %LEL ของช่วงเดียวกัน เก็บ "ค่าสูงสุด" ไม่ใช่ต่ำสุดเหมือนออกซิเจน เพราะ
  // ทิศทางที่แย่ของก๊าซติดไฟคือสูง ส่วนของออกซิเจนคือต่ำ - ทั้งสองช่องจึงเก็บ
  // ค่าที่แย่ที่สุดของช่วงเหมือนกัน แค่คนละทิศ
  float    lel;    // NAN = ช่วงนี้ไม่มีค่า %LEL ที่เชื่อถือได้
  uint32_t epoch;  // เวลา unix เป็นวินาที, 0 หมายถึงยังไม่ได้เวลาจาก NTP
};

void historyBegin();
void historyPush(float o2, float lel, uint32_t epoch);

uint16_t historyCount();

// index 0 = ตัวอย่างเก่าสุดที่ยังเก็บอยู่, count-1 = ตัวอย่างใหม่สุด
HistoryPoint historyAt(uint16_t index);
