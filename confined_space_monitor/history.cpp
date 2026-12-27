#include "config.h"
#include "history.h"

static HistoryPoint buf[HISTORY_SIZE];
static uint16_t head  = 0;  // ช่องถัดไปที่จะเขียน
static uint16_t count = 0;  // จำนวนตัวอย่างที่ใช้ได้ เพิ่มได้สูงสุดถึง HISTORY_SIZE

void historyBegin() {
  head = 0;
  count = 0;
}

void historyPush(float o2, float lel, uint32_t epoch) {
  buf[head].o2 = o2;
  buf[head].lel = lel;
  buf[head].epoch = epoch;
  head = (head + 1) % HISTORY_SIZE;
  if (count < HISTORY_SIZE) count++;
}

uint16_t historyCount() {
  return count;
}

HistoryPoint historyAt(uint16_t index) {
  if (index >= count) return {NAN, NAN, 0};
  // เมื่อบัฟเฟอร์วนกลับมาเขียนทับแล้ว ตัวอย่างที่เก่าสุดจะอยู่ที่ตำแหน่ง head พอดี
  uint16_t start = (count == HISTORY_SIZE) ? head : 0;
  return buf[(start + index) % HISTORY_SIZE];
}
