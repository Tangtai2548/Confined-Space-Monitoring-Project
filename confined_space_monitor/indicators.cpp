#include <Arduino.h>
#include "config.h"
#include "indicators.h"

// ============================================================
//  บัซเซอร์
// ============================================================

// ระดับขาที่ทำให้บัซเซอร์ "ดัง" หรือ "เงียบ" ตามชนิดของโมดูล (ดู config.h)
static inline uint8_t buzzerLevel(bool on) {
  return (on != (bool)BUZZER_ACTIVE_LOW) ? HIGH : LOW;
}

static int8_t buzzerLast = -1;

// เขียนขาจริงโดยไม่สนใจสถานะปิดเสียง - ใช้ตอนสั่งเงียบเองและตอนทดสอบเปิดเครื่อง
static void buzzerSetRaw(bool on) {
#if BUZZER_PIN >= 0
  if (buzzerLast == (int8_t)on) return;
  buzzerLast = on;
  digitalWrite(BUZZER_PIN, buzzerLevel(on));
#else
  (void)on;
#endif
}

/* ---------- ปิดเสียงชั่วคราวจากแผงแอดมิน ----------

   มีไว้เพื่อให้ทดสอบเส้นทางเตือนภัยในที่ทำงานได้โดยไม่รบกวนคนรอบข้าง

   เก็บไว้ใน RAM อย่างเดียว ไม่เขียนลง NVS โดยตั้งใจ - กล่องที่บูตขึ้นมาแล้ว
   "จำ" ว่าเคยถูกสั่งปิดเสียงไว้ คือกล่องที่เงียบอยู่โดยไม่มีใครรู้ว่าทำไม
   การรีบูตหรือไฟดับจึงคืนเสียงกลับมาเสมอ ซึ่งเป็นทิศทางที่ปลอดภัยกว่า
   (หลักเดียวกับโหมดปลายทาง LINE และโหมดป้อนค่าจำลอง)

   ปิดเฉพาะ "เสียง" เท่านั้น ไฟ RGB จอตัวเลข จอ OLED บันทึกเหตุการณ์ และ
   การแจ้งเตือนออกนอกเครื่อง ยังทำงานครบทุกอย่าง - สิ่งที่ถูกปิดคือช่องทาง
   ที่ดังรบกวนคนอื่น ไม่ใช่การเฝ้าระวัง */
static bool buzzerMuted = false;

void indicatorsSetBuzzerMuted(bool muted) {
  if (muted == buzzerMuted) return;
  buzzerMuted = muted;
  if (muted) buzzerSetRaw(false);        // เงียบทันที ไม่รอรอบถัดไป
  Serial.printf("[buzz] %s\n", muted ? "muted by admin panel" : "unmuted");
}

bool indicatorsBuzzerMuted() { return buzzerMuted; }

static void buzzerSet(bool on) {
  buzzerSetRaw(on && !buzzerMuted);
}

// ============================================================
//  ไฟ RGB - ใช้แค่ขาแดงกับขาเขียว ขาน้ำเงินไม่ได้ต่อ
// ============================================================

struct RgbLed {
  int8_t  pinR, pinG;
  uint8_t lastR, lastG;   // 2 = ยังไม่เคยเขียน บังคับให้เขียนครั้งแรกเสมอ
};

static RgbLed ledO2  = {LED_O2_R,  LED_O2_G,  2, 2};
static RgbLed ledLel = {LED_LEL_R, LED_LEL_G, 2, 2};

static void ledPin(int8_t pin, bool on, uint8_t &last) {
  if (pin < 0 || last == (uint8_t)on) return;
  last = on;
  digitalWrite(pin, on ? HIGH : LOW);    // โมดูลแบบแคโทดร่วม: HIGH = ติด
}

static void ledSet(RgbLed &l, bool red, bool green) {
  ledPin(l.pinR, red,   l.lastR);
  ledPin(l.pinG, green, l.lastG);
}

// รูปแบบไฟ ใช้แค่สองสี จึงแยกความหมายด้วย "จังหวะ" แทนการเพิ่มสี
//
//   เขียวค้าง          ปกติ
//   เขียวกะพริบช้า     กำลังอุ่นเครื่อง
//   แดงกะพริบช้า       เตือนจาก MQ-2 (ไม่มีตัวเลข %LEL ให้เทียบเกณฑ์)
//   แดงกะพริบเร็ว      อันตราย - ตรงกับจังหวะที่บัซเซอร์ดัง
//   แดง/เขียวสลับกัน   เซนเซอร์เสีย หรือค่าเชื่อถือไม่ได้
//
// อันตรายใช้ "กะพริบเร็ว" ไม่ใช่ "แดงค้าง" เพราะไฟค้างดวงเดียวแยกไม่ออกกับ
// หลอดที่ค้างเพราะโปรแกรมแฮงก์ และสิ่งที่ขยับอยู่ดึงสายตาได้ดีกว่าในที่มืด
enum LedPattern : uint8_t {
  PAT_OFF,
  PAT_GREEN,
  PAT_GREEN_SLOW,
  PAT_RED_SLOW,
  PAT_RED_FAST,
  PAT_FAULT
};

static void ledShow(RgbLed &l, LedPattern p, unsigned long now) {
  bool slow = ((now / 500) % 2) == 0;   // 1 Hz
  bool fast = ((now / 125) % 2) == 0;   // 4 Hz
  switch (p) {
    case PAT_OFF:        ledSet(l, false, false); break;
    case PAT_GREEN:      ledSet(l, false, true);  break;
    case PAT_GREEN_SLOW: ledSet(l, false, slow);  break;
    case PAT_RED_SLOW:   ledSet(l, slow,  false); break;
    case PAT_RED_FAST:   ledSet(l, fast,  false); break;
    case PAT_FAULT:      ledSet(l, slow,  !slow); break;
  }
}

static LedPattern o2Pattern(AlarmState a) {
  switch (a) {
    case ALARM_WARMUP:          return PAT_GREEN_SLOW;
    case ALARM_OK:              return PAT_GREEN;
    case ALARM_O2_LOW:
    case ALARM_O2_HIGH:         return PAT_RED_FAST;
    case ALARM_SENSOR_FAULT:
    case ALARM_PROBE_EXHAUSTED: return PAT_FAULT;
  }
  return PAT_FAULT;
}

static LedPattern lelPattern(GasState g) {
  switch (g) {
    case GAS_OK:         return PAT_GREEN;
    case GAS_WARN:       return PAT_RED_SLOW;
    case GAS_ALARM:      return PAT_RED_FAST;
    // ออกซิเจนต่ำเกินกว่าที่ bead จะเผาก๊าซได้ - ตัวเลขยังมีแต่ใช้ไม่ได้
    case GAS_UNRELIABLE: return PAT_FAULT;
    // ไม่มีเซนเซอร์ตัวไหนตอบได้: ช่วงอุ่นเครื่องถือว่าปกติ หลังจากนั้นถือว่าเสีย
    case GAS_UNKNOWN:    return sensorsWarmingUp() ? PAT_GREEN_SLOW : PAT_FAULT;
  }
  return PAT_FAULT;
}

// ============================================================
//  จอ 7-segment TM1637 (เขียนไดรเวอร์เอง ไม่ต้องลงไลบรารีเพิ่ม)
// ============================================================
//
// สองจอใช้ขา CLK ร่วมกัน แยกกันที่ขา DIO ได้เพราะ TM1637 เริ่มรับคำสั่ง
// เมื่อเห็น "DIO ตกลงขณะที่ CLK เป็น HIGH" (start condition) เท่านั้น ระหว่างที่
// คุยกับจอหนึ่ง ขา DIO ของอีกจอถูกปล่อยค้างไว้ที่ HIGH ตลอด มันจึงเห็นแค่
// สัญญาณนาฬิกาเปล่าๆ ที่ไม่มีจุดเริ่ม และไม่ตอบสนองอะไร
//
// ใช้โหมด open-drain (ESP32 ดึงลงได้อย่างเดียว ส่วน HIGH มาจากตัวต้านทาน
// ดึงขึ้นบนโมดูล) เพราะในบิต ACK ตัวชิปเป็นฝ่ายดึง DIO ลง ถ้าขับแบบ push-pull
// ขาสองฝั่งจะขับชนกันทุกไบต์ เปิด pull-up ภายในไว้อีกชั้นเผื่อโมดูลที่ไม่มี R
#if TM1637_ENABLED

static const uint8_t SEG_DIGIT[10] = {
  0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
};
#define SEG_DASH 0x40
#define SEG_E    0x79
#define SEG_r    0x50
#define SEG_O    0x3F
#define SEG_L    0x38
// บิตที่ 8 ของแต่ละหลัก: โมดูลแบบมีจุดทศนิยม = จุดหลังหลักนั้น
// โมดูลแบบนาฬิกา = โคลอนกลาง (มีผลเฉพาะหลักที่ 2)
#define SEG_SEP  0x80

#define TM_CMD_DATA_AUTO 0x40   // เขียนข้อมูล เลื่อนที่อยู่ให้เอง
#define TM_CMD_ADDR0     0xC0   // เริ่มที่หลักซ้ายสุด
#define TM_CMD_DISP_ON   0x88   // เปิดจอ | ความสว่าง 0-7

static inline void tmDelay() { delayMicroseconds(TM1637_BIT_DELAY_US); }
static inline void tmLine(uint8_t pin, bool high) { digitalWrite(pin, high ? HIGH : LOW); }

static void tmStart(uint8_t dio) {
  tmLine(TM1637_CLK, true);
  tmLine(dio, true);
  tmDelay();
  tmLine(dio, false);           // DIO ตกขณะ CLK สูง = เริ่ม
  tmDelay();
  tmLine(TM1637_CLK, false);
  tmDelay();
}

static void tmStop(uint8_t dio) {
  tmLine(TM1637_CLK, false);
  tmLine(dio, false);
  tmDelay();
  tmLine(TM1637_CLK, true);
  tmDelay();
  tmLine(dio, true);            // DIO ขึ้นขณะ CLK สูง = จบ
  tmDelay();
}

// ส่งหนึ่งไบต์ (บิตต่ำก่อน) คืนค่า true ถ้าชิปตอบรับในบิตที่ 9
static bool tmWriteByte(uint8_t dio, uint8_t b) {
  for (uint8_t i = 0; i < 8; i++) {
    tmLine(TM1637_CLK, false);
    tmLine(dio, b & 0x01);
    tmDelay();
    tmLine(TM1637_CLK, true);
    tmDelay();
    b >>= 1;
  }
  tmLine(TM1637_CLK, false);
  tmLine(dio, true);            // ปล่อยสายให้ชิปดึงลงเป็น ACK
  tmDelay();
  tmLine(TM1637_CLK, true);
  tmDelay();
  bool ack = (digitalRead(dio) == LOW);
  // ถ้าชิปตอบรับ (กำลังดึง DIO ลงอยู่) ให้ดึงลงเองซ้อนไว้ก่อนลด CLK - ชิปจะปล่อย
  // สายตอนขอบขาลงของ CLK ถ้าไม่ดึงไว้ DIO อาจเด้งขึ้นก่อน CLK ลงทัน ซึ่งชิปจะ
  // อ่านเป็นคำสั่ง "จบ" กลางคัน · ถ้าไม่มีการตอบรับ ห้ามดึงลงตอนนี้ เพราะ DIO
  // ตกขณะ CLK สูงคือคำสั่ง "เริ่ม" ใหม่
  if (ack) tmLine(dio, false);
  tmLine(TM1637_CLK, false);
  tmDelay();
  return ack;
}

static bool tmShow(uint8_t dio, const uint8_t seg[4], uint8_t brightness) {
  bool ok;
  tmStart(dio);
  ok = tmWriteByte(dio, TM_CMD_DATA_AUTO);
  tmStop(dio);

  tmStart(dio);
  ok &= tmWriteByte(dio, TM_CMD_ADDR0);
  for (uint8_t i = 0; i < 4; i++) ok &= tmWriteByte(dio, seg[i]);
  tmStop(dio);

  tmStart(dio);
  ok &= tmWriteByte(dio, TM_CMD_DISP_ON | (brightness & 0x07));
  tmStop(dio);
  return ok;
}

struct SevenSeg {
  uint8_t       dio;
  uint8_t       shown[4];
  unsigned long sentAt;
  bool          everSent;
  bool          ack;
};

static SevenSeg tmO2  = {TM1637_DIO_O2,  {0, 0, 0, 0}, 0, false, false};
static SevenSeg tmLel = {TM1637_DIO_LEL, {0, 0, 0, 0}, 0, false, false};

// ส่งเฉพาะตอนที่ภาพเปลี่ยน (หนึ่งเฟรมใช้เวลาราว 7 ms ที่ 50 us ต่อครึ่งบิต)
// แต่เขียนซ้ำทุก TM1637_REFRESH_MS แม้ภาพเดิม เผื่อชิปถูกสัญญาณรบกวนจาก
// ฮีตเตอร์หรือสายยาวรีเซ็ตจนจอดับ - จอที่ดับเงียบๆ อ่านแล้วเหมือน "ไม่มีค่า"
static void tmUpdate(SevenSeg &d, const uint8_t seg[4], unsigned long now) {
  bool same = d.everSent && memcmp(d.shown, seg, 4) == 0;
  if (same && now - d.sentAt < TM1637_REFRESH_MS) return;
  d.ack = tmShow(d.dio, seg, TM1637_BRIGHTNESS);
  memcpy(d.shown, seg, 4);
  d.sentAt   = now;
  d.everSent = true;
}

static void segFill(uint8_t out[4], uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  out[0] = a; out[1] = b; out[2] = c; out[3] = d;
}

// จำนวนเต็มชิดขวา 0-9999
static void segInt(uint8_t out[4], long n) {
  segFill(out, 0, 0, 0, 0);
  if (n < 0) n = 0;
  if (n > 9999) n = 9999;
  int8_t i = 3;
  do {
    out[i--] = SEG_DIGIT[n % 10];
    n /= 10;
  } while (n > 0 && i >= 0);
}

// ออกซิเจนทศนิยม 1 ตำแหน่ง
static void segO2(uint8_t out[4], float v) {
  long t = lroundf(v * 10.0f);   // หน่วย 0.1 %vol
  if (t < 0) t = 0;
  if (t >= 1000) { segInt(out, t / 10); return; }   // 100 %vol พอดี ไม่มีที่ให้ทศนิยม
  uint8_t tens = t / 100, ones = (t / 10) % 10, tenths = t % 10;
#if TM1637_DP_MODULE
  // " 20.9" ชิดขวา · บิตจุดอยู่ที่หลักไหนขึ้นกับโมดูล จึงอ่านจาก TM1637_DP_DIGIT
  // ไม่ใช่ฝังตายไว้ที่หลักที่ 3 - ดู TM1637_DP_PROBE ใน config.h
  segFill(out, 0, tens ? SEG_DIGIT[tens] : 0, SEG_DIGIT[ones], SEG_DIGIT[tenths]);
  out[TM1637_DP_DIGIT & 3] |= SEG_SEP;
#else
  // "20:9 " - โมดูลแบบนาฬิกามีแค่โคลอนระหว่างหลัก 2 กับ 3 ตัวเลขจึงต้องชิดซ้าย
  // ให้โคลอนตกตรงตำแหน่งทศนิยม (ชิดขวาแล้วโคลอนจะอยู่ผิดที่ อ่านเป็น "2:09")
  segFill(out, tens ? SEG_DIGIT[tens] : 0, SEG_DIGIT[ones] | SEG_SEP, SEG_DIGIT[tenths], 0);
#endif
}

/* ---------- จอ %LEL ใช้แค่สามหลักหน้า หลักสุดท้ายเว้นว่างเสมอ ----------

   ค่า %LEL ที่มีความหมายอยู่ในช่วง 0-100 ซึ่งใช้สามหลักพอดี หลักที่สี่จึงไม่เคย
   มีตัวเลขจริงมาลง การปล่อยว่างไว้ทำให้ตัวเลขอยู่ชิดซ้ายเป็นตำแหน่งเดียวกันทุกครั้ง
   อ่านจากระยะไกลได้เร็วกว่าเลขที่ขยับตำแหน่งไปมาตามจำนวนหลัก

   ทุกอย่างที่ขึ้นจอนี้จึงต้องเว้นหลักที่สี่เหมือนกันหมด ไม่ใช่เฉพาะตอนมีตัวเลข
   มิฉะนั้นขีดรอค่ากับคำว่า Err จะกินสี่หลักแล้วกระโดดกลับมาสามหลัก */

// จำนวนเต็มชิดขวาภายในสามหลักแรก (0-999) หลักที่สี่เว้นว่าง
static void segInt3(uint8_t out[4], long n) {
  segFill(out, 0, 0, 0, 0);
  if (n < 0) n = 0;
  if (n > 999) n = 999;
  int8_t i = 2;
  do {
    out[i--] = SEG_DIGIT[n % 10];
    n /= 10;
  } while (n > 0 && i >= 0);
}

// %LEL เป็นจำนวนเต็ม ปัดลง (ไม่ปัดขึ้น) เพื่อไม่ให้จอขึ้น "10" ทั้งที่สถานะ
// ยังไม่เป็นเตือน - เกณฑ์ตัดสินที่ 10.0 แต่ 9.6 ปัดขึ้นจะกลายเป็น 10 พอดี
// ซึ่งคนหน้างานจะอ่านว่ากล่องไม่เตือนทั้งที่ถึงเกณฑ์แล้ว
static void segLel(uint8_t out[4], float pct) {
  if (pct > 100.0f) { segFill(out, 0, SEG_O, SEG_L, 0); return; }   // " OL " เกินช่วงวัด
  segInt3(out, (long)floorf(pct < 0.0f ? 0.0f : pct));
}

// ขีดรอค่าและ Err ของจอ %LEL - สามหลักเท่ากับตอนมีตัวเลข
static void segDashes3(uint8_t out[4]) { segFill(out, SEG_DASH, SEG_DASH, SEG_DASH, 0); }
static void segErr3(uint8_t out[4])    { segFill(out, SEG_E, SEG_r, SEG_r, 0); }

static void segDashes(uint8_t out[4]) { segFill(out, SEG_DASH, SEG_DASH, SEG_DASH, SEG_DASH); }
static void segErr(uint8_t out[4])    { segFill(out, SEG_E, SEG_r, SEG_r, 0); }
static void segBlank(uint8_t out[4])  { segFill(out, 0, 0, 0, 0); }

#endif  // TM1637_ENABLED

// ============================================================
//  ฟังก์ชันที่เรียกจากภายนอก
// ============================================================

void indicatorsBegin() {
#if BUZZER_PIN >= 0
  // ใส่ระดับ "เงียบ" ลงรีจิสเตอร์ก่อนแล้วค่อยเปิดเป็นขาออก ถ้า pinMode(OUTPUT)
  // ก่อน ขาจะออก LOW ทันทีซึ่งคือ "ดัง" สำหรับโมดูลแบบ active-low
  // ระหว่างนี้ใช้ pull ภายในดึงขาไว้ฝั่งเงียบ
  pinMode(BUZZER_PIN, BUZZER_ACTIVE_LOW ? INPUT_PULLUP : INPUT_PULLDOWN);
  digitalWrite(BUZZER_PIN, buzzerLevel(false));
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, buzzerLevel(false));
  buzzerLast = 0;
#endif

  const int8_t leds[] = {LED_O2_R, LED_O2_G, LED_LEL_R, LED_LEL_G};
  for (int8_t p : leds) {
    if (p < 0) continue;
    pinMode(p, OUTPUT);
    digitalWrite(p, LOW);
  }
  ledO2.lastR = ledO2.lastG = ledLel.lastR = ledLel.lastG = 0;

#if TM1637_ENABLED
  const uint8_t tmPins[] = {TM1637_CLK, TM1637_DIO_O2, TM1637_DIO_LEL};
  for (uint8_t p : tmPins) {
    pinMode(p, OUTPUT_OPEN_DRAIN | PULLUP);
    digitalWrite(p, HIGH);      // ปล่อยสาย = สถานะว่าง
  }
#endif
}

void indicatorsSelfTest() {
  // 1) ไฟแดงทุกดวง + จอติดทุกส่วน + ปิ๊บสั้น
  ledSet(ledO2, true, false);
  ledSet(ledLel, true, false);
#if TM1637_ENABLED
  const uint8_t all[4] = {0xFF, 0xFF, 0xFF, 0xFF};
  tmO2.ack  = tmShow(tmO2.dio,  all, TM1637_BRIGHTNESS);
  tmLel.ack = tmShow(tmLel.dio, all, TM1637_BRIGHTNESS);
#endif
#if SELFTEST_BEEP
  buzzerSet(true);
  delay(80);
  buzzerSet(false);
  delay(320);
#else
  delay(400);
#endif

  // 2) ไฟเขียวทุกดวง
  ledSet(ledO2, false, true);
  ledSet(ledLel, false, true);
  delay(400);

  // 3) ดับไฟ และให้จอขึ้น "----" ไว้ระหว่างเชื่อม WiFi - loop() ยังไม่เริ่ม
  //    จึงยังกะพริบอะไรไม่ได้ ไฟเขียวค้างตอนนี้จะสื่อผิดว่า "ปกติ"
  ledSet(ledO2, false, false);
  ledSet(ledLel, false, false);

  Serial.printf("[led ] RGB O2 R=GPIO%d G=GPIO%d · %%LEL R=GPIO%d G=GPIO%d "
                "(self-test: red then green)\n",
                LED_O2_R, LED_O2_G, LED_LEL_R, LED_LEL_G);
#if BUZZER_PIN >= 0
  Serial.printf("[buz ] GPIO%d, active-%s%s\n", BUZZER_PIN,
                BUZZER_ACTIVE_LOW ? "LOW" : "HIGH",
                SELFTEST_BEEP ? ", beeped once" : "");
#endif
#if TM1637_ENABLED && TM1637_DP_PROBE
  /* ---------- ไล่หาว่าจุดทศนิยมอยู่บิตไหน ----------
     โมดูล TM1637 หน้าตาเหมือนกันแต่ต่อจุดไว้ไม่เหมือนกัน บางล็อตมีแค่โคลอน
     บางล็อตมีจุดครบทุกหลัก บางล็อตมีจุดพิมพ์ไว้บนกระจกแต่ไม่ได้ต่อสาย
     อ่านจาก datasheet ไม่ได้เพราะเป็นเรื่องของบอร์ด ไม่ใช่ของชิป - ต้องลองเท่านั้น

     แต่ละขั้นขึ้นเลขซ้ำกันทั้งสี่หลักเพื่อบอกว่าเป็นขั้นที่เท่าไร แล้วติดบิตจุด
     ของหลักนั้นหลักเดียว ดูว่าขั้นไหนมีอะไรติดขึ้นมา และติดตรงไหน */
  Serial.println(F("[tm  ] DP probe: 0000=bit0  1111=bit1  2222=bit2  3333=bit3"));
  for (uint8_t k = 0; k < 4; k++) {
    uint8_t pr[4] = {SEG_DIGIT[k], SEG_DIGIT[k], SEG_DIGIT[k], SEG_DIGIT[k]};
    pr[k] |= SEG_SEP;
    tmShow(tmO2.dio,  pr, TM1637_BRIGHTNESS);
    tmShow(tmLel.dio, pr, TM1637_BRIGHTNESS);
    delay(1500);
  }
  Serial.println(F("[tm  ] DP probe done - set TM1637_DP_DIGIT, then TM1637_DP_PROBE 0"));
#endif
#if TM1637_ENABLED
  uint8_t seg[4];
  segDashes(seg);
  tmUpdate(tmO2,  seg, millis());
  tmUpdate(tmLel, seg, millis());
  Serial.printf("[tm  ] TM1637 CLK GPIO%d (shared) · O2 DIO GPIO%d %s · %%LEL DIO GPIO%d %s\n",
                TM1637_CLK,
                TM1637_DIO_O2,  tmO2.ack  ? "OK" : "NO ACK - check wiring / 3V3",
                TM1637_DIO_LEL, tmLel.ack ? "OK" : "NO ACK - check wiring / 3V3");
#endif
}

void indicatorsUpdate(const Reading &r, AlarmState a, GasState g) {
  unsigned long now = millis();

  // ---------- บัซเซอร์ ----------
  // ก๊าซติดไฟที่ถึงเกณฑ์อันตรายต้องมีเสียงด้วย ไม่ใช่มีแต่ของออกซิเจน มิฉะนั้น
  // กล่องจะเงียบสนิทอยู่ในบรรยากาศที่กำลังเข้าใกล้จุดติดไฟ
  //
  // ตั้งแต่ 10 ต.ค. 2569 เกณฑ์ %LEL เหลือชั้นเดียวที่ 10% และชั้นนั้นคือ
  // GAS_ALARM บัซเซอร์จึงดังตั้งแต่ 10 %LEL (เดิมเงียบจนถึง 20%) ซึ่งเป็น
  // ผลลัพธ์ที่ตั้งใจ ไม่ใช่ผลข้างเคียง - เหตุผลอยู่ที่ LEL_ALARM_PERCENT
  //
  // ส่วน GAS_WARN ยังไม่ทำให้บัซเซอร์ดัง เพราะมันเหลือไว้ให้ MQ-2 เท่านั้น
  // ซึ่งบอกได้แค่ว่า "มีบางอย่างเปลี่ยนไป" ไม่ใช่ตัวเลขที่เทียบเกณฑ์ได้
  // และเสียงที่ดังบ่อยเกินไปคือเสียงที่คนจะปิดทิ้ง
  //
  // ดังสลับหยุดที่ 50% duty ความถี่ราว 1 Hz เพื่อให้เสียงเตือนเป็นจังหวะที่
  // สังเกตได้ ไม่ใช่เสียงยาวต่อเนื่องซึ่งหูจะชินและมองข้ามได้ง่ายกว่า
  // (ย้ายมาจาก updateBuzzer() ใน .ino เมื่อ 7 ต.ค. 2569 - ตรรกะเดิมทุกอย่าง)
  bool danger = (a == ALARM_O2_LOW || a == ALARM_O2_HIGH || g == GAS_ALARM);
  buzzerSet(danger && ((now / 500) % 2));

  // ---------- ไฟ RGB ----------
  ledShow(ledO2,  o2Pattern(a),  now);
  ledShow(ledLel, lelPattern(g), now);

#if TM1637_ENABLED
  // ---------- จอตัวเลข ----------
  // ช่วงอันตราย ตัวเลขกะพริบ (ติด 700 ms ดับ 300 ms) ให้ยังอ่านค่าได้ทันในรอบเดียว
  bool blankPhase = (now % 1000) >= 700;
  uint8_t seg[4];

  if (sensorsWarmingUp()) {
    segDashes(seg);
  } else if (!r.o2Valid || a == ALARM_SENSOR_FAULT || a == ALARM_PROBE_EXHAUSTED) {
    // หัววัดหมดอายุยังคืนตัวเลขที่ดูสมเหตุสมผล แต่เป็นตัวเลขที่ผิด จึงไม่โชว์
    segErr(seg);
  } else {
    segO2(seg, r.o2);
    if ((a == ALARM_O2_LOW || a == ALARM_O2_HIGH) && blankPhase) segBlank(seg);
  }
  tmUpdate(tmO2, seg, now);

  if (sensorsWarmingUp() || g == GAS_UNRELIABLE) {
    segDashes3(seg);
  } else if (isnan(r.lelPercent)) {
    segErr3(seg);
  } else {
    segLel(seg, r.lelPercent);
    if (g == GAS_ALARM && blankPhase) segBlank(seg);
  }
  tmUpdate(tmLel, seg, now);
#else
  (void)r;
#endif
}
