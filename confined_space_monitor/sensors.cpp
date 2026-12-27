#include <Arduino.h>
#include <Wire.h>
#include <DFRobot_OxygenSensor.h>
#include <Adafruit_BME280.h>
#include <Preferences.h>
#include "config.h"
#include "sensors.h"

static DFRobot_OxygenSensor oxygen;
static bool o2Present = false;
static bool probeExhausted = false;

// เวลาที่ sensorsBegin() ถูกเรียก ใช้เป็นจุดอ้างอิงของทุกช่วงอุ่นเครื่อง
//
// ต้องเทียบด้วย "ผลต่าง" ไม่ใช่เทียบ millis() กับค่าคงที่ตรงๆ เพราะ millis()
// วนกลับเป็นศูนย์ทุก 49.7 วัน เครื่องที่เปิดค้างนานกว่านั้นจะย้อนเข้าสถานะ
// อุ่นเครื่องขึ้นมาเองหนึ่งครั้งกลางการใช้งาน ซึ่งแปลว่าหยุดตัดสินสถานะก๊าซ
// ไป 10 วินาที และ mqWarm เด้งกลับไปอีก 3 นาที โดยไม่มีอะไรผิดปกติเกิดขึ้นจริง
//
// การลบกันของเลขไม่มีเครื่องหมายให้ผลถูกต้องข้ามจุดวนกลับเสมอ ซึ่งเป็นวิธีที่
// จุดอื่นทุกจุดในโปรเจ็คนี้ใช้อยู่แล้ว มีแต่สองจุดนี้ที่หลุดไป
static unsigned long bootMs = 0;
static unsigned long sinceBoot() { return millis() - bootMs; }

static Adafruit_BME280 bme;
static bool bmePresent = false;

#if MQ_ENABLED
// นิยามอยู่ท้ายไฟล์ในบล็อกของ MQ แต่ sensorsBegin() ด้านบนต้องเรียกใช้
static void mqLoadR0();

// ด้วยเหตุผลเดียวกัน - นิยามอยู่ในบล็อกของ O2 ด้านล่าง
#if O2_CAL_ENABLED
static void o2LoadCal();
#endif
#endif

#if VQ21_ENABLED
// ---------- ADS1115 ----------
// เขียนคุยกับชิปโดยตรงแทนการใช้ไลบรารี เพราะชิปตัวนี้มีรีจิสเตอร์ที่เกี่ยวข้อง
// กับงานนี้เพียงสองตัว การเขียนเองทำให้การเลือกอัตราขยายและช่องอินพุตมองเห็นได้
// ชัดเจนในโค้ด แทนที่จะถูกซ่อนไว้หลังไลบรารี ซึ่งเป็นเรื่องสำคัญ เพราะการเลือก
// ช่วงการวัดผิดจะเปลี่ยนสัญญาณก๊าซขนาด 3 มิลลิโวลต์ให้กลายเป็นสัญญาณรบกวน
// โดยไม่มีอะไรเตือน
#define ADS_REG_CONV    0x00
#define ADS_REG_CONFIG  0x01

#define ADS_OS_SINGLE   0x8000   // เริ่มการแปลงหนึ่งครั้ง
#define ADS_MUX_01      0x0000   // AIN0 - AIN1 แบบ differential
#define ADS_PGA_256     0x0A00   // เต็มสเกล +/-0.256 V -> 7.8125 ไมโครโวลต์ต่อหนึ่งหน่วยนับ
#define ADS_MODE_SINGLE 0x0100
#define ADS_DR_8SPS     0x0000
#define ADS_COMP_OFF    0x0003

#define ADS_UV_PER_COUNT 7.8125f

static bool adsPresent = false;

static bool adsStartConversion() {
  Wire.beginTransmission(ADS1115_ADDR);
  Wire.write(ADS_REG_CONFIG);
  uint16_t cfg = ADS_OS_SINGLE | ADS_MUX_01 | ADS_PGA_256 |
                 ADS_MODE_SINGLE | ADS_DR_8SPS | ADS_COMP_OFF;
  Wire.write((uint8_t)(cfg >> 8));
  Wire.write((uint8_t)(cfg & 0xFF));
  return Wire.endTransmission() == 0;
}

static int16_t adsFetchResult() {
  Wire.beginTransmission(ADS1115_ADDR);
  Wire.write(ADS_REG_CONV);
  if (Wire.endTransmission() != 0) return INT16_MIN;
  if (Wire.requestFrom((int)ADS1115_ADDR, 2) != 2) return INT16_MIN;
  uint8_t hi = Wire.read(), lo = Wire.read();
  return (int16_t)((hi << 8) | lo);
}

// เติมค่า lelMv และ lelPercent หรือปล่อยไว้เป็น NAN เมื่อไม่มีอะไรที่เชื่อถือ
// ได้จะรายงาน ค่า NAN จะเดินทางไปจนถึงหน้า dashboard ในรูปของ null ทำให้
// เซนเซอร์ที่หายไปแสดงเป็นสีจาง แทนที่จะแสดงเป็นเลขศูนย์ที่ดูเหมือนค่าจริง
//
// ฟังก์ชันนี้ไม่บล็อกเลยแม้แต่มิลลิวินาทีเดียว การแปลงค่าที่ 8 SPS ใช้เวลา
// 125 มิลลิวินาที และฟังก์ชันนี้ถูกเรียกทุกหนึ่งวินาที จึงออกแบบให้เก็บผลลัพธ์
// ในการเรียก "ครั้งถัดไป" แล้วสั่งแปลงค่าใหม่ทันที กว่าจะถึงตอนนั้นผลลัพธ์
// พร้อมมานานกว่า 800 มิลลิวินาทีแล้ว
//
// เดิมทีเขียนแบบรอผลในบรรทัดเดียวกัน ซึ่งกิน 135 มิลลิวินาทีต่อหนึ่งตัวอย่าง
// โดยที่ interrupt ยังทำงานแต่ loop หยุดนิ่ง อาการที่เห็นคือจอกระตุกและปุ่ม
// เปลี่ยนหน้ากดไม่ค่อยติด ผลที่ได้จากวิธีใหม่คือค่าที่รายงานเก่ากว่าความจริง
// หนึ่งวินาที เทียบกับเซนเซอร์ที่มีเวลาตอบสนอง t50 สองวินาทีอยู่แล้ว
// จึงเป็นความล่าช้าที่ไม่มีนัยสำคัญ
static void readVQ21(Reading &out) {
  static int16_t ring[VQ21_SAMPLES];
  static uint8_t rn = 0, ri = 0;
  static bool pending = false;

  out.lelMv = NAN;
  out.lelPercent = NAN;
  if (!adsPresent) return;

  if (pending) {
    int16_t v = adsFetchResult();
    // ค่าที่ติดอยู่สุดปลายช่วงการวัดคือค่าที่ชนขอบ ไม่ใช่ค่าที่วัดได้จริง
    // สาเหตุที่เป็นไปได้มากที่สุดคือบริดจ์ไม่มีไฟเลี้ยง หรือตัวต้านทานปรับค่า
    // ถูกหมุนไปสุดทาง จึงทิ้งข้อมูลทั้งหน้าต่างการเฉลี่ย เพื่อไม่ให้ตัวอย่าง
    // เสียเพียงตัวเดียวถูกเฉลี่ยจนกลายเป็นระดับก๊าซที่ดูสมเหตุสมผล
    if (v == INT16_MIN || v > 32700 || v < -32700) {
      rn = ri = 0;
    } else {
      ring[ri] = v;
      ri = (ri + 1) % VQ21_SAMPLES;
      if (rn < VQ21_SAMPLES) rn++;
    }
  }
  pending = adsStartConversion();

  if (!rn) return;
  long sum = 0;
  for (uint8_t i = 0; i < rn; i++) sum += ring[i];

  float mv = ((float)sum / rn) * ADS_UV_PER_COUNT / 1000.0f - VQ21_ZERO_MV;
  out.lelMv = mv;
  out.lelPercent = mv / VQ21_MV_PER_PERCENT_LEL;
}
#endif

void sensorsScanI2C() {
  Serial.println(F("[i2c] scanning..."));
  uint8_t found = 0;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf("[i2c]   device found at 0x%02X\n", addr);
      found++;
    }
  }
  if (found == 0) {
    Serial.println(F("[i2c]   NOTHING FOUND - check SDA/SCL wiring, 3V3 and GND"));
  }
}

/* ============================================================
   การกู้บัส I2C อัตโนมัติ (17 ธ.ค. 2569)
   เหตุผลทั้งหมด ข้อจำกัด และที่มาของค่าคงที่อยู่ใน config.h
   ============================================================ */
#if I2C_RECOVER_ENABLED
static bool          i2cBusOk    = true;   // รอบที่แล้วอ่านช่องออกซิเจนได้ไหม
static bool          i2cAlive    = true;   // มีใครบนบัสตอบบ้างไหม แม้ O2 จะเงียบ
static unsigned long i2cBadSince = 0;
static unsigned long i2cLastFix  = 0;
static unsigned long i2cFixGap   = I2C_FIX_GAP_MS;
static uint32_t      i2cFixCount = 0;

uint32_t sensorsI2CFixCount() { return i2cFixCount; }

/* ปลดสเลฟที่ค้างกด SDA ไว้ต่ำ คืนค่าว่าสายกลับขึ้นไปสูงแล้วหรือยัง
   ครึ่งคาบ 5 ไมโครวินาทีเท่ากับ 100 kHz ซึ่งเป็นความเร็วเดียวกับที่บัสใช้จริง
   ไม่ได้ยิงรัวกว่านั้น เพราะจุดเชื่อมต่อที่หลวมเล็กน้อยคือเหตุผลที่บัสนี้ลดจาก
   400 kHz ลงมาแต่แรก */
static bool i2cUnstick() {
  Wire.end();
  pinMode(I2C_SDA, INPUT_PULLUP);
  pinMode(I2C_SCL, OUTPUT_OPEN_DRAIN);
  digitalWrite(I2C_SCL, HIGH);
  delayMicroseconds(5);

  bool freed = (digitalRead(I2C_SDA) == HIGH);
  for (uint8_t i = 0; i < 9 && !freed; i++) {
    digitalWrite(I2C_SCL, LOW);
    delayMicroseconds(5);
    digitalWrite(I2C_SCL, HIGH);
    delayMicroseconds(5);
    freed = (digitalRead(I2C_SDA) == HIGH);
  }

  // STOP - ดึง SDA ขึ้นขณะที่ SCL อยู่สูง บอกทุกตัวบนบัสว่าจบรายการแล้ว
  pinMode(I2C_SDA, OUTPUT_OPEN_DRAIN);
  digitalWrite(I2C_SDA, LOW);
  delayMicroseconds(5);
  digitalWrite(I2C_SCL, HIGH);
  delayMicroseconds(5);
  digitalWrite(I2C_SDA, HIGH);
  delayMicroseconds(5);

  pinMode(I2C_SDA, INPUT_PULLUP);
  pinMode(I2C_SCL, INPUT_PULLUP);
  return freed;
}

static void i2cReopen() {
  Wire.end();
  Wire.setPins(I2C_SDA, I2C_SCL);
  Wire.begin();
  Wire.setClock(I2C_CLOCK_HZ);
}
#else
static inline void i2cNote(bool, bool) {}
static inline void i2cMaintain() {}
uint32_t sensorsI2CFixCount() { return 0; }
#endif

/* ตรวจและเปิดใช้งานอุปกรณ์ทุกตัวที่อยู่บนบัส I2C
   เรียกทั้งตอนบูตและหลังกู้บัส จึงต้องเป็นที่เดียวในโปรแกรมที่รู้วิธีเปิดอุปกรณ์
   เหล่านี้ ถ้าแยกเป็นสองชุดเมื่อไร วันที่แก้ชุดหนึ่งแล้วลืมอีกชุดคือวันที่กล่อง
   กลับมาทำงานด้วยการตั้งค่าที่ไม่เหมือนตอนบูต - BME280 เป็นตัวอย่างที่ชัดที่สุด
   เพราะถ้า begin() ใหม่แล้วไม่ตั้ง setSampling() ซ้ำ ชิปจะกลับไปอยู่โหมดหลับ
   แล้วคืนค่าเดิมค้างไว้ตลอดโดยไม่แจ้งข้อผิดพลาดอะไรเลย

   boot = true พิมพ์รายละเอียดทั้งหมดเหมือนเดิม · false พิมพ์เฉพาะตัวที่สถานะ
   เปลี่ยนไป เพราะการกู้ที่ไม่สำเร็จจะเกิดซ้ำได้ทุกห้านาทีไปเรื่อย ๆ และ log ที่
   ถูกถมด้วยบรรทัดเดิมคือ log ที่ไม่มีใครอ่าน */
static bool i2cDevicesBegin(bool boot) {
  bool hadO2 = o2Present;
  o2Present = oxygen.begin(O2_I2C_ADDR);
  if (boot) {
    if (o2Present) {
      Serial.printf("[o2 ] SEN0322 ready at 0x%02X\n", O2_I2C_ADDR);
    } else {
      Serial.printf("[o2 ] SEN0322 NOT FOUND at 0x%02X - check the DIP switch\n", O2_I2C_ADDR);
    }
  } else if (o2Present != hadO2) {
    Serial.printf("[o2 ] SEN0322 %s at 0x%02X\n",
                  o2Present ? "answers again" : "has stopped answering", O2_I2C_ADDR);
  }

#if VQ21_ENABLED
  bool hadAds = adsPresent;
  Wire.beginTransmission(ADS1115_ADDR);
  adsPresent = (Wire.endTransmission() == 0);
  if (boot) {
    if (adsPresent) {
      Serial.printf("[lel ] ADS1115 at 0x%02X, VQ21TB pellistor, +/-0.256 V, 8 SPS\n",
                    ADS1115_ADDR);
      Serial.printf("[lel ] %.2f mV per %%LEL (methane), zero offset %.2f mV\n",
                    VQ21_MV_PER_PERCENT_LEL, VQ21_ZERO_MV);
      Serial.println(F("[lel ] NOTE: %LEL is methane-calibrated - LPG and propane read LOW"));
    } else {
      Serial.printf("[lel ] ADS1115 NOT FOUND at 0x%02X - no combustible gas reading\n",
                    ADS1115_ADDR);
    }
  } else if (adsPresent != hadAds) {
    Serial.printf("[lel ] ADS1115 %s at 0x%02X\n",
                  adsPresent ? "answers again" : "has stopped answering", ADS1115_ADDR);
  }
#endif

  bool hadBme = bmePresent;
  bmePresent = bme.begin(BME280_I2C_ADDR, &Wire);
  if (bmePresent) {
    // โหมด FORCED พร้อม oversampling เหมาะกับกล่องที่อ่านค่าวินาทีละครั้ง
    // เพราะชิปจะหลับระหว่างการอ่านแต่ละครั้งแทนที่จะทำงานตลอดจนร้อนขึ้นเอง
    // ซึ่งความร้อนนั้นจะดันค่าอุณหภูมิที่ชิปอ่านได้ให้สูงกว่าอุณหภูมิห้องจริง
    // ราวหนึ่งองศา
    bme.setSampling(Adafruit_BME280::MODE_FORCED,
                    Adafruit_BME280::SAMPLING_X1,   // temperature
                    Adafruit_BME280::SAMPLING_X1,   // pressure
                    Adafruit_BME280::SAMPLING_X1,   // humidity
                    Adafruit_BME280::FILTER_OFF);
  }
  if (boot) {
    if (bmePresent) {
      Serial.printf("[bme ] BME280 ready at 0x%02X\n", BME280_I2C_ADDR);
    } else {
      // begin() จะล้มเหลวด้วยเช่นกันเมื่อโมดูลที่เสียบอยู่เป็น BMP280 ซึ่งตอบที่
      // ที่อยู่เดียวกันแต่รายงานรหัสชิปคนละค่า
      Serial.printf("[bme ] BME280 NOT FOUND at 0x%02X - check wiring, or the part "
                    "may be a BMP280\n", BME280_I2C_ADDR);
    }
  } else if (bmePresent != hadBme) {
    Serial.printf("[bme ] BME280 %s at 0x%02X\n",
                  bmePresent ? "answers again" : "has stopped answering", BME280_I2C_ADDR);
  }

  return o2Present;
}

#if I2C_RECOVER_ENABLED
/* บันทึกผลการอ่านรอบล่าสุด เรียกที่ทุกทางออกของ sensorsRead()
   busAlive = มีอุปกรณ์ตัวใดตัวหนึ่งบนบัสตอบกลับมาในรอบนี้
   o2Fail   = ช่องออกซิเจนอ่านไม่ได้ ซึ่งเป็นช่องเดียวที่ทำให้จอขึ้น Err */
static void i2cNote(bool busAlive, bool o2Fail) {
  if (!o2Fail) {
    if (!i2cBusOk) Serial.println(F("[i2c] the O2 channel is answering again"));
    i2cBusOk = true;
    i2cAlive = true;
    i2cBadSince = 0;
    i2cFixGap = I2C_FIX_GAP_MS;
    return;
  }
  if (i2cBusOk) {
    i2cBusOk = false;
    i2cBadSince = millis();
  }
  i2cAlive = busAlive;
}

/* เรียกต้นรอบการอ่านทุกรอบ ตัดสินใจเองว่าถึงเวลากู้หรือยัง
   ถอยห่างขึ้นเป็นสองเท่าทุกครั้งที่กู้ไม่ขึ้น เพราะกล่องที่สายหลุดจริงจะกู้ไม่ขึ้น
   ตลอดไป และการพยายามทุกสามสิบวินาทีไปเรื่อย ๆ มีแต่จะกินเวลาของลูปที่ต้องเอาไป
   เฝ้าระวังก๊าซ */
static void i2cMaintain() {
  if (i2cBusOk) return;

  unsigned long now = millis();
  if (now - i2cBadSince < I2C_BAD_BEFORE_FIX_MS) return;
  if (i2cLastFix && now - i2cLastFix < i2cFixGap) return;

  i2cLastFix = now;
  i2cFixCount++;

  if (!i2cAlive) {
    Serial.printf("[i2c] silent for %lu s - fix %lu: clocking SDA free\n",
                  (now - i2cBadSince) / 1000UL, (unsigned long)i2cFixCount);
    bool freed = i2cUnstick();
    Serial.printf("[i2c]   SDA %s\n", freed ? "released" : "still held LOW");
    i2cReopen();
  } else {
    Serial.printf("[i2c] bus answers but O2 does not - fix %lu: reopening the devices\n",
                  (unsigned long)i2cFixCount);
  }

  if (!i2cDevicesBegin(false)) {
    i2cFixGap *= 2;
    if (i2cFixGap > I2C_FIX_GAP_MAX_MS) i2cFixGap = I2C_FIX_GAP_MAX_MS;
    Serial.printf("[i2c]   still no O2 - next try in %lu s\n", i2cFixGap / 1000UL);
  }
}
#endif

bool sensorsBegin() {
  bootMs = millis();
#if MQ_ENABLED
  mqLoadR0();
#if O2_CAL_ENABLED
  o2LoadCal();
#endif
#endif

  // ไลบรารีของ DFRobot เรียก Wire.begin() ภายในตัวเองโดยไม่ส่งพารามิเตอร์ใดๆ
  // ขา I2C ที่กำหนดเองจึงต้องลงทะเบียนกับไดรเวอร์ให้เสร็จก่อนที่จะถึงจุดนั้น
  Wire.setPins(I2C_SDA, I2C_SCL);
  Wire.begin();
  Wire.setClock(I2C_CLOCK_HZ);

  sensorsScanI2C();

  i2cDevicesBegin(true);

#if MQ_ENABLED
  // การลดทอน 11 dB ให้ช่วงอินพุตกว้างที่สุด (ราว 0-3.1 V) ถ้าไม่ตั้งค่านี้
  // ช่วงเริ่มต้นจะตัดยอดที่ประมาณ 1 V และค่าที่สูงกว่านั้นจะอ่านได้เป็นเต็มสเกลหมด
  analogSetPinAttenuation(MQ2_PIN, ADC_11db);
  analogSetPinAttenuation(MQ4_PIN, ADC_11db);
  analogSetPinAttenuation(MQ7_PIN, ADC_11db);
  Serial.printf("[mq  ] MQ-2 GPIO%d, MQ-4 GPIO%d, MQ-7 GPIO%d, %lu s warm-up\n",
                MQ2_PIN, MQ4_PIN, MQ7_PIN, MQ_WARMUP_MS / 1000UL);
  #if MQ_DIVIDER_FITTED
  Serial.printf("[mq  ] divider %.0f/%.0f fitted, AO scaled back by x%.2f\n",
                MQ_DIVIDER_R_TOP, MQ_DIVIDER_R_BOTTOM,
                (MQ_DIVIDER_R_TOP + MQ_DIVIDER_R_BOTTOM) / MQ_DIVIDER_R_BOTTOM);
  #else
  Serial.println(F("[mq  ] WARNING: no divider - AO can exceed 3.3 V and damage the pin"));
  #endif
  #if !MQ7_HEATER_CYCLED
  Serial.println(F("[mq  ] NOTE: MQ-7 heater is not cycled - its output is not a valid CO reading"));
  #endif
#endif

  return o2Present;
}

/* ============================================================
   ค่าอ้างอิงของช่องออกซิเจน และคำสั่งสอบเทียบจากแผงแอดมิน (5 ธ.ค. 2569)

   ค่าอ้างอิงย้ายจาก #define มาเป็นตัวแปรที่อ่านจาก NVS ได้ ด้วยเหตุผลเดียวกับ
   ที่ R0 ของ MQ ย้ายไปเมื่อ 10 ต.ค. คือการสอบเทียบไม่ควรต้องถอดกล่องออกมา
   แฟลชใหม่ · เหตุผลของด่านกันพลาดทุกชั้นอยู่ใน config.h
   ============================================================ */
#if O2_CAL_ENABLED
static Preferences o2Prefs;
static float o2CalRawAir  = O2_CAL_RAW_AIR;   // ค่าที่ใช้จริง NVS ทับค่าในโค้ดได้
static char  o2CalMsg[32] = "ready";

#if O2_CAL_CMD_ENABLED
/* หน้าต่างค่าชดเชยอุณหภูมิล่าสุด มีไว้ตอบคำถามเดียวคือ "ตอนนี้ค่านิ่งจริงไหม"
   เก็บค่าหลังชดเชยไม่ใช่ค่าดิบ เพราะค่าดิบขยับตามอุณหภูมิที่กำลังไต่ขึ้นอยู่
   ตลอดชั่วโมงแรก ถ้าดูค่าดิบจะสรุปว่า "ไม่นิ่ง" ตลอดกาลทั้งที่การชดเชยจัดการ
   ส่วนนั้นไปแล้ว - สิ่งที่ต้องนิ่งคือค่าที่จะถูกนำไปใช้จริง */
static float   o2Win[O2_CAL_WIN];
static uint8_t o2WinHead = 0, o2WinFill = 0;

static void o2WinPush(float comp) {
  o2Win[o2WinHead] = comp;
  o2WinHead = (uint8_t)((o2WinHead + 1) % O2_CAL_WIN);
  if (o2WinFill < O2_CAL_WIN) o2WinFill++;
}
#endif

static void o2LoadCal() {
  o2Prefs.begin("o2cal", false);
  float v = o2Prefs.getFloat("rawair", 0.0f);
  // ค่าใน NVS ต้องผ่านด่านพิสัยเดียวกับตอนเขียน แฟลชที่เสียหายหรือค่าจาก
  // เฟิร์มแวร์รุ่นอื่นจึงไม่มีทางกลายเป็นค่าอ้างอิงที่ใช้จริง
  if (v >= O2_CAL_RAW_MIN && v <= O2_CAL_RAW_MAX) {
    o2CalRawAir = v;
    Serial.printf("[o2cal] ค่าอ้างอิงอากาศ = %.2f (อ่านจาก NVS)\n", v);
  } else {
    Serial.printf("[o2cal] ค่าอ้างอิงอากาศ = %.2f (ค่าตั้งต้นใน config.h)\n", o2CalRawAir);
  }
}

float       o2CalRawAirAt() { return o2CalRawAir; }
const char *o2CalStatus()   { return o2CalMsg; }

#if O2_CAL_CMD_ENABLED
void sensorsRecalO2() {
  // ---------- ด่าน 1: เพิ่งเปิดเครื่อง ----------
  unsigned long up = sinceBoot();
  if (up < O2_CAL_MIN_UPTIME_MS) {
    unsigned long left = (O2_CAL_MIN_UPTIME_MS - up + 59999UL) / 60000UL;
    snprintf(o2CalMsg, sizeof(o2CalMsg), "warm%lu", (unsigned long)left);
    Serial.printf("[o2cal] ปฏิเสธ - เพิ่งเปิดเครื่อง ต้องรออีกราว %lu นาที\n", left);
    return;
  }

  // ---------- ด่าน 2: ค่ายังไม่นิ่ง ----------
  if (o2WinFill < O2_CAL_WIN_MIN) {
    snprintf(o2CalMsg, sizeof(o2CalMsg), "%s", "nodata");
    Serial.println(F("[o2cal] ปฏิเสธ - ยังอ่านค่าที่ชดเชยอุณหภูมิได้ไม่พอ"));
    return;
  }
  float lo = o2Win[0], hi = o2Win[0];
  double sum = 0;
  for (uint8_t i = 0; i < o2WinFill; i++) {
    float v = o2Win[i];
    sum += v;
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
  float mean   = (float)(sum / o2WinFill);
  float spread = hi - lo;
  if (spread > O2_CAL_MAX_SPREAD) {
    snprintf(o2CalMsg, sizeof(o2CalMsg), "moving%.2f", spread);
    Serial.printf("[o2cal] ปฏิเสธ - ค่ายังไม่นิ่ง พิสัย %.2f เกิน %.2f %%vol\n",
                  spread, (float)O2_CAL_MAX_SPREAD);
    return;
  }

  // ---------- ด่าน 3: ค่าอยู่นอกพิสัยที่เป็นไปได้ ----------
  if (mean < O2_CAL_RAW_MIN || mean > O2_CAL_RAW_MAX) {
    snprintf(o2CalMsg, sizeof(o2CalMsg), "range%.1f", mean);
    Serial.printf("[o2cal] ปฏิเสธ - ค่า %.2f อยู่นอกพิสัย %.1f ถึง %.1f\n",
                  mean, (float)O2_CAL_RAW_MIN, (float)O2_CAL_RAW_MAX);
    return;
  }

  // ---------- ผ่านครบ เขียนค่าใหม่ ----------
  float old = o2CalRawAir;
  o2CalRawAir = mean;
  o2Prefs.putFloat("rawair", mean);
  snprintf(o2CalMsg, sizeof(o2CalMsg), "ok%.2f", mean);
  Serial.printf("[o2cal] สอบเทียบใหม่ %.2f -> %.2f (พิสัย %.2f, %u ตัวอย่าง) บันทึกลง NVS\n",
                old, mean, spread, (unsigned)o2WinFill);
}
#endif
#endif

bool sensorsWarmingUp() {
  return sinceBoot() < WARMUP_MS;
}

uint16_t sensorsSettleMinLeft(SettleCh ch) {
  unsigned long need = (ch == SETTLE_O2)  ? SETTLE_O2_MS
                     : (ch == SETTLE_LEL) ? SETTLE_LEL_MS
                                          : SETTLE_MQ_MS;
  unsigned long up = sinceBoot();
  if (up >= need) return 0;
  // ปัดขึ้น เพราะ "เหลืออีก 0 นาที" ขณะที่ยังเหลือ 40 วินาที คือการบอกว่าพร้อม
  // ทั้งที่ยังไม่พร้อม ซึ่งเป็นทิศทางที่ผิดพลาดไม่ได้สำหรับตัวบอกความพร้อม
  return (uint16_t)((need - up + 59999UL) / 60000UL);
}

#if MQ_ENABLED
// แปลงแรงดันขาออกของโมดูลให้เป็นความต้านทานของตัวเซนเซอร์
// ได้จากวงจรแบ่งแรงดันที่เกิดจากตัวเซนเซอร์กับตัวต้านทานโหลดบนโมดูล:
// Rs = RL * (Vcc - Vout) / Vout
static float mqResistance(float volts) {
  if (volts <= 0.01f) return NAN;              // open circuit or no power
  return MQ_RL_OHMS * (MQ_VCC - volts) / volts;
}

// งานสำหรับหนึ่งช่องสัญญาณ ใช้ร่วมกันทั้งสามเซนเซอร์ การเพิ่มหรือย้ายเซนเซอร์
// จึงเป็นแค่การแก้ตาราง ไม่ใช่การคัดลอกตรรกะชุดนี้ไปอีกหนึ่งชุด
static void readMqChannel(int pin, float r0, const char *label,
                          float &volts, float &ratio, bool warm, float *rsOut = nullptr) {
  // การเฉลี่ยสำคัญมากตรงนี้ เพราะการอ่าน ADC ของ ESP32 เพียงครั้งเดียวแกว่งได้
  // ถึงหลายสิบมิลลิโวลต์ ซึ่งมากกว่าการเปลี่ยนแปลงที่เราต้องการตรวจจับเสียอีก
  uint32_t sum = 0;
  for (int i = 0; i < MQ_SAMPLES; i++) {
    sum += analogReadMilliVolts(pin);
    delayMicroseconds(200);
  }
  volts = (sum / (float)MQ_SAMPLES) / 1000.0f;

#if MQ_DIVIDER_FITTED
  // คำนวณย้อนกลับผลของ voltage divider เพื่อให้ตัวแปร volts เป็นแรงดันที่ขา AO
  // ของโมดูลจริงๆ ซึ่งเป็นค่าที่ทั้งสูตรหา Rs และกราฟใน datasheet อ้างอิงถึง
  volts /= (MQ_DIVIDER_R_BOTTOM / (MQ_DIVIDER_R_TOP + MQ_DIVIDER_R_BOTTOM));
#endif

  float rs = mqResistance(volts);
  if (rsOut) *rsOut = rs;
  ratio = (r0 > 0.0f && !isnan(rs)) ? (rs / r0) : NAN;

  // ระหว่างที่ยังไม่ได้สอบเทียบ ให้พิมพ์ค่าที่ควรตั้งเป็น R0 ออกมา เพราะค่าที่
  // เซนเซอร์อ่านได้ในอากาศสะอาด "คือ" ค่า R0 ของมันตามนิยามอยู่แล้ว บรรทัดนี้
  // จึงเป็นขั้นตอนการสอบเทียบทั้งหมด: เปิดทิ้งไว้กลางแจ้งจนอุ่นได้ที่
  // แล้วคัดลอกตัวเลขที่ได้ไปใส่ใน config.h
  // ตัวจับเวลาต้องแยกต่อช่อง ไม่ใช่ตัวเดียวใช้ร่วมกัน
  //
  // เดิมประกาศเป็น static ในฟังก์ชันที่ทั้งสามช่องเรียกใช้ร่วมกัน ผลคือทั้งสาม
  // ช่องแย่งโควตาเดียวกัน ทำให้เห็นค่าของช่องเดิมซ้ำๆ ส่วนอีกสองช่องแทบไม่โผล่
  // ต้องนั่งรอเป็นนาทีกว่าจะได้ครบสามค่าเพื่อเอาไปสอบเทียบ
  //
  // ใช้ที่อยู่ของตัวแปร r0 เป็นตัวแยกช่อง เพราะแต่ละช่องส่งตัวแปรคนละตัวเข้ามา
  if (r0 <= 0.0f && warm && !isnan(rs)) {
    static unsigned long lastHint[3] = {0, 0, 0};
    static const void   *slotOwner[3] = {nullptr, nullptr, nullptr};
    int slot = -1;
    for (int i = 0; i < 3; i++) {
      if (slotOwner[i] == label) { slot = i; break; }
      if (slotOwner[i] == nullptr) { slotOwner[i] = label; slot = i; break; }
    }
    if (slot >= 0 && millis() - lastHint[slot] > 10000UL) {
      lastHint[slot] = millis();
      Serial.printf("[mq  ] uncalibrated. In clean air now? Set %s to %.0f\n", label, rs);
    }
  }
}

/* ============================================================
   สอบเทียบ R0 เองในอากาศสะอาด · 10 ต.ค. 2569

   R0 คือความต้านทานของเซนเซอร์ตัวนั้นเองขณะอยู่ในอากาศสะอาด กราฟทุกเส้นใน
   datasheet อ้างอิงด้วย Rs/R0 ไม่ใช่ Rs เพราะค่าสัมบูรณ์ต่างกันเป็นเท่าตัว
   ระหว่างเซนเซอร์แต่ละตัว การวัด R0 จึงเป็นแค่การอ่านค่าในอากาศสะอาด
   ไม่ต้องใช้ก๊าซมาตรฐานใดๆ

   ทำครั้งเดียวแล้วเก็บลง NVS ด้วยเหตุผลด้านความปลอดภัย: กล่องที่สอบเทียบใหม่
   ทุกครั้งที่บูต ถ้าบังเอิญเปิดเครื่องในที่ที่มีก๊าซ จะจำที่นั่นว่าเป็นศูนย์
   แล้วอ่านก๊าซต่ำกว่าความจริงตลอดไปโดยไม่มีอะไรฟ้อง
   ============================================================ */
static Preferences  mqPrefs;
static float        mqR0[3]   = {MQ2_R0_OHMS, MQ4_R0_OHMS, MQ7_R0_OHMS};
static const char  *MQ_KEY[3]  = {"r0mq2", "r0mq4", "r0mq7"};
static const char  *MQ_NAME[3] = {"MQ-2", "MQ-4", "MQ-7"};

/* ---------- สถานะการสอบเทียบที่เปิดให้ภายนอกอ่าน (10 ต.ค. 2569) ----------
   เหตุผลที่ต้องมีอยู่ใน sensors.h · ย่อ: Serial Monitor ใช้ไม่ได้เมื่อกล่อง
   ประกอบเข้าที่แล้ว ผลการสอบเทียบจึงต้องเดินทางขึ้นคลาวด์ไปด้วย

   รูปแบบ "<ระยะ> 2:<รหัส> 4:<รหัส> 7:<รหัส>" ตั้งใจให้สั้นและเป็น ASCII ล้วน
   เพราะถูกยัดลง JSON ที่ส่งขึ้น Firebase ตรงๆ โดยไม่มีการ escape
   ระยะ: warm = ยังอุ่น/ทิ้งค่า · fillNN = เก็บหน้าต่างแล้ว NN% · check = ตรวจอยู่
         done = จบแล้ว · gaveup = หมดเวลา
   รหัส: - = ยังไม่สรุป · ok = ได้ค่าแล้ว · driftN.N / spreadNN = ไม่นิ่ง
         range = ค่าเพี้ยน · nosig = อ่านไม่ได้ */
static char mqCalPhase[12] = "warm";
static char mqCalCode[3][12] = {"-", "-", "-"};
static char mqCalMsg[72]   = "warm 2:- 4:- 7:-";

static void mqCalRefresh() {
  snprintf(mqCalMsg, sizeof(mqCalMsg), "%s 2:%s 4:%s 7:%s",
           mqCalPhase, mqCalCode[0], mqCalCode[1], mqCalCode[2]);
}

// ช่องที่ได้ค่าแล้วในรอบปัจจุบัน - แยกจาก "mqR0 > 0" เพราะระหว่างสอบเทียบใหม่
// ตามคำสั่ง ช่องนั้นมี R0 เดิมใช้งานอยู่แต่ยังไม่ได้ค่าใหม่
static bool acGot[3] = {false, false, false};

float mqR0At(int i) { return (i >= 0 && i < 3) ? mqR0[i] : 0.0f; }
const char *mqCalStatus() { return mqCalMsg; }

static void mqLoadR0() {
  mqPrefs.begin("mqcal", false);
#if MQ_AUTOCAL_FORCE
  mqPrefs.clear();
  Serial.println(F("[mqcal] MQ_AUTOCAL_FORCE = 1 - ลบค่าเดิมทิ้ง จะสอบเทียบใหม่รอบนี้"));
#endif
  for (int i = 0; i < 3; i++) {
    float v = mqPrefs.getFloat(MQ_KEY[i], 0.0f);
    if (v > 0.0f) {
      mqR0[i] = v;
      Serial.printf("[mqcal] %s R0 = %.0f ohm (อ่านจาก NVS)\n", MQ_NAME[i], v);
    } else if (mqR0[i] > 0.0f) {
      Serial.printf("[mqcal] %s R0 = %.0f ohm (ค่าตั้งต้นใน config.h)\n", MQ_NAME[i], mqR0[i]);
    }
    // ช่องที่มีค่ามาตั้งแต่บูตไม่ต้องสอบเทียบ รายงานว่า ok ไปเลย
    if (mqR0[i] > 0.0f) {
      acGot[i] = true;
      snprintf(mqCalCode[i], sizeof(mqCalCode[i]), "%s", "ok");
    }
  }
  mqCalRefresh();
}

#if MQ_AUTOCAL_ENABLED
/* ============================================================
   สอบเทียบ R0 จากหน้าต่างย้อนหลัง 10 นาที (เขียนใหม่ 10 ต.ค. 2569)

   เหตุผลที่เปลี่ยนจากแบบเดิมอยู่ที่ MQ_AUTOCAL_WINDOW_MS ใน config.h
   โดยย่อ: แบบเดิมสรุปจาก 60 วินาทีแรกหลังอุ่นเครื่อง ซึ่งเป็นช่วงที่ค่ายังไหล
   ลงอยู่ ได้ R0 สูงเกินจริง แล้ว ppm ที่คำนวณจากมันก็ต่ำกว่าจริงไปตลอด

   สามอย่างที่ต่างจากเดิม
     1. ทิ้งช่วงต้นก่อน แล้วเก็บหน้าต่าง "ย้อนหลัง" แบบเลื่อนไปเรื่อยๆ
     2. มีตัวจับการไหลช้าๆ (drift) เพิ่มจากตัวจับความเหวี่ยง (spread)
        ความเหวี่ยงจับการกระโดด แต่จับการไหลทิศทางเดียวไม่ได้ ซึ่งเป็นอาการ
        ที่ทำให้แบบเดิมพลาด
     3. ไม่ผ่านแล้วไม่จบ - รอต่อแล้วลองใหม่ทุกรอบด้วย 10 นาทีล่าสุด จนกว่าจะ
        ผ่านหรือหมดเวลาตาม MQ_AUTOCAL_DEADLINE_MS

   แต่ละช่องแยกกันเด็ดขาด ช่องที่ผ่านแล้วบันทึกและหยุด ช่องที่ยังไม่ผ่านรอต่อ
   ไม่ใช่ตัดสินพร้อมกันทั้งสามแบบเดิม เพราะเซนเซอร์ตัวเดียวที่มีปัญหาไม่ควร
   ทำให้อีกสองตัวไม่ได้ค่า
   ============================================================ */
#define AC_SLOTS ((uint16_t)(MQ_AUTOCAL_WINDOW_MS / MQ_AUTOCAL_SAMPLE_MS))

static float         acBuf[3][AC_SLOTS];
static uint16_t      acHead = 0, acFill = 0;
static unsigned long acWarmAt = 0, acLastPush = 0, acLastLog = 0;
static bool          acDone = false;
// true = รอบนี้มาจากการกดปุ่ม ไม่ใช่จากการบูตแล้วพบว่าไม่มี R0
// ต่างกันตรงที่รอบที่สั่งเองจะวัดใหม่ทุกช่อง แม้ช่องนั้นจะมีค่าอยู่แล้ว
static bool          acForced = false;

/* สถิติของช่องหนึ่งจากทั้งหน้าต่าง - คืน false เมื่อตัวอย่างไม่พอจะสรุป
   k = 0 คือตัวอย่างเก่าสุดเสมอ จึงแบ่งครึ่งแรก/ครึ่งหลังตามเวลาได้ตรงๆ */
static bool acStats(int ch, float &mean, float &spread, float &drift, uint16_t &n) {
  const uint16_t half = AC_SLOTS / 2;
  double sum = 0, sum1 = 0, sum2 = 0;
  uint16_t n1 = 0, n2 = 0;
  float lo = 1e30f, hi = 0.0f;
  n = 0;

  for (uint16_t k = 0; k < AC_SLOTS; k++) {
    float v = acBuf[ch][(uint16_t)((acHead + k) % AC_SLOTS)];
    if (isnan(v) || v <= 0.0f) continue;
    sum += v; n++;
    if (v < lo) lo = v;
    if (v > hi) hi = v;
    if (k < half) { sum1 += v; n1++; } else { sum2 += v; n2++; }
  }

  // ต้องได้อย่างน้อย 90% ของช่อง และต้องมีข้อมูลทั้งสองครึ่ง มิฉะนั้นตัวเลข
  // drift จะคำนวณจากครึ่งเดียวซึ่งไม่มีความหมาย
  if (n < (uint16_t)(AC_SLOTS * 9 / 10) || !n1 || !n2) return false;
  mean = (float)(sum / n);
  if (mean <= 0.0f) return false;
  spread = (hi - lo) / mean;
  drift  = fabsf((float)(sum2 / n2) - (float)(sum1 / n1)) / mean;
  return true;
}

void sensorsRecalMq() {
  acForced = true;
  acDone   = false;
  acWarmAt = 0;            // ให้เริ่มนับช่วงทิ้งค่าใหม่ตั้งแต่ตอนนี้
  acHead = acFill = 0;
  acLastPush = acLastLog = 0;
  for (int i = 0; i < 3; i++) {
    acGot[i] = false;
    snprintf(mqCalCode[i], sizeof(mqCalCode[i]), "%s", "-");
  }
  snprintf(mqCalPhase, sizeof(mqCalPhase), "%s", "warm");
  mqCalRefresh();
  Serial.println(F("[mqcal] ได้รับคำสั่งสอบเทียบใหม่ - ถือว่าอากาศตอนนี้สะอาด"));
}

static void mqAutoCal(const float rs[3], bool warm) {
  if (acDone || !warm) return;

  // ครั้งแรกที่ฮีตเตอร์อุ่นครบ: ตัดสินว่าต้องทำไหม แล้วล้างหน้าต่าง
  if (!acWarmAt) {
    acWarmAt = millis();
    // รอบที่สั่งเองวัดใหม่เสมอ ส่วนรอบอัตโนมัติทำเฉพาะเมื่อยังขาด R0 อยู่
    bool need = acForced;
    for (int i = 0; i < 3; i++) if (mqR0[i] <= 0.0f) need = true;
    if (!need) { acDone = true; return; }
    for (int i = 0; i < 3; i++)
      for (uint16_t k = 0; k < AC_SLOTS; k++) acBuf[i][k] = NAN;
    Serial.printf("[mqcal] ถือว่าอากาศตอนนี้สะอาด · ทิ้งค่าอีก %lu นาที แล้วสรุปจาก"
                  "หน้าต่างย้อนหลัง %lu นาที (ได้ค่าราวนาทีที่ %lu หลังเปิดเครื่อง)\n",
                  (unsigned long)(MQ_AUTOCAL_SETTLE_MS / 60000UL),
                  (unsigned long)(MQ_AUTOCAL_WINDOW_MS / 60000UL),
                  (unsigned long)((MQ_WARMUP_MS + MQ_AUTOCAL_SETTLE_MS +
                                   MQ_AUTOCAL_WINDOW_MS) / 60000UL));
  }

  unsigned long now = millis();
  if (now - acWarmAt < MQ_AUTOCAL_SETTLE_MS) return;   // ช่วงทิ้ง - ไม่เก็บด้วยซ้ำ
  if (acLastPush && now - acLastPush < MQ_AUTOCAL_SAMPLE_MS) return;
  acLastPush = now;

  for (int i = 0; i < 3; i++) acBuf[i][acHead] = rs[i];
  acHead = (uint16_t)((acHead + 1) % AC_SLOTS);
  if (acFill < AC_SLOTS) acFill++;

  bool logNow = (now - acLastLog >= 60000UL);
  if (logNow) acLastLog = now;

  if (acFill < AC_SLOTS) {
    snprintf(mqCalPhase, sizeof(mqCalPhase), "fill%u",
             (unsigned)((uint32_t)acFill * 100UL / AC_SLOTS));
    mqCalRefresh();
    if (logNow)
      Serial.printf("[mqcal] กำลังเก็บหน้าต่าง %u/%u ตัวอย่าง - เหลืออีกราว %lu นาที\n",
                    (unsigned)acFill, (unsigned)AC_SLOTS,
                    (unsigned long)((AC_SLOTS - acFill) * MQ_AUTOCAL_SAMPLE_MS / 60000UL) + 1UL);
    return;
  }

  // หน้าต่างเต็มแล้ว ตรวจทีละช่อง ช่องที่ผ่านบันทึกทันที ช่องที่ไม่ผ่านรอรอบหน้า
  bool expired = (now - acWarmAt >= MQ_AUTOCAL_DEADLINE_MS);
  bool pending = false;
  snprintf(mqCalPhase, sizeof(mqCalPhase), "%s", "check");

  for (int i = 0; i < 3; i++) {
    if (acGot[i]) continue;                  // ช่องนี้ได้ค่าแล้วในรอบนี้
    pending = true;

    // ตั้งค่าเริ่มต้นไว้ทั้งสี่ตัว เพราะกิ่งแรกข้างล่างใช้ n ตอนที่ acStats
    // คืน false ซึ่งเป็นกรณีที่อีกสามตัวยังไม่ถูกเขียน
    float mean = 0.0f, spread = 0.0f, drift = 0.0f; uint16_t n = 0;
    const char *why = nullptr;
    char detail[72] = "";

    if (!acStats(i, mean, spread, drift, n)) {
      snprintf(mqCalCode[i], sizeof(mqCalCode[i]), "%s", "nosig");
      why = "อ่านค่าไม่ได้บ่อยเกินไป - ตรวจสายและไฟ 5V";
      snprintf(detail, sizeof(detail), "ได้ %u จาก %u ช่อง", (unsigned)n, (unsigned)AC_SLOTS);
    } else if (mean < MQ_AUTOCAL_MIN_OHMS || mean > MQ_AUTOCAL_MAX_OHMS) {
      snprintf(mqCalCode[i], sizeof(mqCalCode[i]), "%s", "range");
      why = "ค่าอยู่นอกช่วงที่เป็นไปได้ - ตรวจสายและไฟ 5V";
      snprintf(detail, sizeof(detail), "%.0f ohm", mean);
    } else if (spread > MQ_AUTOCAL_MAX_SPREAD) {
      // นี่คือสิ่งที่เกิดกับ MQ-2 เมื่อ 7 ส.ค. (เหวี่ยง 86% เพราะขายังลอย)
      snprintf(mqCalCode[i], sizeof(mqCalCode[i]), "spread%d", (int)(spread * 100.0f));
      why = "ค่าเหวี่ยงแรง - ขาน่าจะลอย ไม่ได้ต่อเซนเซอร์จริง";
      snprintf(detail, sizeof(detail), "เหวี่ยง %.0f%%", spread * 100.0f);
    } else if (drift > MQ_AUTOCAL_MAX_DRIFT) {
      snprintf(mqCalCode[i], sizeof(mqCalCode[i]), "drift%.1f", drift * 100.0f);
      // ไม่ใช่ความผิดพลาด เป็นเรื่องปกติของฮีตเตอร์ที่ยังเข้าที่ไม่สนิท
      // ข้อความจึงบอกว่า "ยังไม่นิ่ง" ไม่ใช่ "ไม่ผ่าน" - คนอ่านจะได้ไม่ไปรื้อสาย
      why = "ค่ายังไหลอยู่ ยังไม่นิ่งพอจะใช้เป็นศูนย์ - รอต่อ";
      snprintf(detail, sizeof(detail), "ครึ่งหลังต่างจากครึ่งแรก %.1f%%", drift * 100.0f);
    }

    if (!why) {
      snprintf(mqCalCode[i], sizeof(mqCalCode[i]), "%s", "ok");
      acGot[i] = true;
      mqR0[i] = mean;
      mqPrefs.putFloat(MQ_KEY[i], mean);
      Serial.printf("[mqcal] %s R0 = %.0f ohm · เหวี่ยง %.1f%% · ไหล %.1f%% "
                    "จาก %u ตัวอย่างใน %lu นาที · บันทึกแล้ว\n",
                    MQ_NAME[i], mean, spread * 100.0f, drift * 100.0f, (unsigned)n,
                    (unsigned long)(MQ_AUTOCAL_WINDOW_MS / 60000UL));
      continue;
    }

    if (expired)
      Serial.printf("[mqcal] %s เลิกพยายามแล้ว (ครบ %lu นาที) - %s [%s]\n",
                    MQ_NAME[i], (unsigned long)(MQ_AUTOCAL_DEADLINE_MS / 60000UL),
                    why, detail);
    else if (logNow)
      Serial.printf("[mqcal] %s ยังไม่สรุป - %s [%s]\n", MQ_NAME[i], why, detail);
  }

  // เสร็จเมื่อได้ครบทุกช่อง หรือเมื่อหมดเวลา · ช่องที่ไม่ได้ค่าจะปล่อยให้ R0
  // เป็น 0 ซึ่งทำให้ ppm ขึ้นว่าไม่มีค่า แทนที่จะเดาตัวเลขออกมา
  mqCalRefresh();

  if (!pending || expired) {
    acDone   = true;
    acForced = false;
    // ผ่าน "%s" ไม่ใช่ส่งตัวแปรเป็นรูปแบบตรงๆ มิฉะนั้นติด -Wformat-security
    snprintf(mqCalPhase, sizeof(mqCalPhase), "%s", (expired && pending) ? "gaveup" : "done");
    mqCalRefresh();
    Serial.println(F("[mqcal] จบการสอบเทียบ - อย่าลืมตั้ง MQ_AUTOCAL_FORCE กลับเป็น 0"));
  }
}
#endif  // MQ_AUTOCAL_ENABLED

// ppm = A * (Rs/R0)^B พร้อมเงื่อนไขครบชุด คืน NAN เมื่อเงื่อนไขข้อใดข้อหนึ่งขาด
//   - ต้องมีอัตราส่วน Rs/R0 (แปลว่าสอบเทียบ R0 แล้ว)
//   - ฮีตเตอร์ต้องอุ่นได้ที่แล้ว
//   - ผลลัพธ์ต้องอยู่ในช่วงที่กราฟใน datasheet ครอบคลุมจริง
// clean = อัตราส่วน Rs/R0 ในอากาศสะอาดตาม datasheet · ตัวแปลงระหว่าง "R0 ที่
// กล่องวัดเองในอากาศสะอาด" กับ "R0 ที่เส้นโค้งใน datasheet หมายถึง"
// เหตุผลเต็มอยู่ที่ MQn_CLEAN_RATIO ใน config.h - ถ้าลืมตัวนี้ อากาศสะอาดจะ
// ให้ ppm เท่ากับค่า A ของเส้นโค้ง ไม่ใช่ใกล้ศูนย์
static float mqCurvePpm(float ratio, bool warm, float a, float b, float ppmMax, float clean) {
  if (!warm || isnan(ratio) || ratio <= 0.0f) return NAN;
  float ppm = a * powf(ratio * clean, b);
  if (!isfinite(ppm) || ppm < 0.0f || ppm > ppmMax) return NAN;
  return ppm;
}

static void readMQ(Reading &out) {
  out.mqWarm = (sinceBoot() >= MQ_WARMUP_MS);
  float rs[3] = {NAN, NAN, NAN};
  readMqChannel(MQ2_PIN, mqR0[0], "MQ2_R0_OHMS", out.mq2Volts, out.mq2Ratio, out.mqWarm, &rs[0]);
  readMqChannel(MQ4_PIN, mqR0[1], "MQ4_R0_OHMS", out.mq4Volts, out.mq4Ratio, out.mqWarm, &rs[1]);
  readMqChannel(MQ7_PIN, mqR0[2], "MQ7_R0_OHMS", out.mq7Volts, out.mq7Ratio, out.mqWarm, &rs[2]);
#if MQ_AUTOCAL_ENABLED
  mqAutoCal(rs, out.mqWarm);
#endif

  // แปลง MQ-4 เป็น ppm แล้วต่อเป็น %LEL เพื่อให้เทียบกับ pellistor ได้ตรงหน่วย
  // เงื่อนไขครบทุกข้อจึงจะคำนวณ ขาดข้อใดข้อหนึ่งให้เป็น NAN ไม่ใช่เดาต่อ:
  //   - ต้องมีอัตราส่วน Rs/R0 (แปลว่าสอบเทียบ R0 แล้ว)
  //   - ฮีตเตอร์ต้องอุ่นได้ที่แล้ว มิฉะนั้นค่าที่ได้ไม่มีความหมาย
  //   - ผลลัพธ์ต้องอยู่ในช่วงที่กราฟใน datasheet ครอบคลุมจริง
  out.mq4Ppm = NAN;
  out.mq4Lel = NAN;
  if (out.mqWarm && !isnan(out.mq4Ratio) && out.mq4Ratio > 0.0f) {
    float ppm = MQ4_CURVE_A * powf(out.mq4Ratio * MQ4_CLEAN_RATIO, MQ4_CURVE_B);
    if (isfinite(ppm) && ppm >= 0.0f && ppm <= MQ4_PPM_MAX) {
      out.mq4Ppm = ppm;
      out.mq4Lel = ppm / CH4_LEL_PPM * 100.0f;
    }
  }

  // MQ-2 (เส้น LPG) และ MQ-7 (เส้น CO) ใช้เงื่อนไขชุดเดียวกับ MQ-4 ทุกข้อ
  // ขาดข้อใดข้อหนึ่งคือ NAN ไม่ใช่เดาต่อ - ดูคำเตือนของแต่ละตัวใน config.h
  out.mq2Ppm = mqCurvePpm(out.mq2Ratio, out.mqWarm,
                          MQ2_CURVE_A, MQ2_CURVE_B, MQ2_PPM_MAX, MQ2_CLEAN_RATIO);
  out.mq7Ppm = mqCurvePpm(out.mq7Ratio, out.mqWarm,
                          MQ7_CURVE_A, MQ7_CURVE_B, MQ7_PPM_MAX, MQ7_CLEAN_RATIO);
}
#endif

void sensorsRead(Reading &out) {
  i2cMaintain();

  out.tempC    = NAN;
  out.humidity = NAN;
  out.pressure = NAN;
  out.mq2Volts = out.mq2Ratio = NAN;
  out.mq4Volts = out.mq4Ratio = NAN;
  out.mq7Volts = out.mq7Ratio = NAN;
  out.mq4Ppm   = out.mq4Lel   = NAN;
  out.mq2Ppm   = out.mq7Ppm    = NAN;
  out.mqWarm   = false;
  out.lelMv    = NAN;
  out.lelPercent = NAN;

#if MQ_ENABLED
  readMQ(out);
#endif

#if VQ21_ENABLED
  readVQ21(out);
#endif

  if (bmePresent) {
    // ในโหมด FORCED ต้องสั่งให้ชิปวัดค่าทุกครั้ง ถ้าไม่สั่ง มันจะคืนค่าเดิม
    // ที่ค้างอยู่กลับมาตลอดไป
    if (bme.takeForcedMeasurement()) {
      float t = bme.readTemperature();
      float h = bme.readHumidity();
      float p = bme.readPressure() / 100.0f;   // Pa -> hPa

      // BME280 ที่หลุดจากบัสจะคืนค่า 0 กลับมา ไม่ใช่คืนข้อผิดพลาด อากาศจริง
      // ไม่มีทางมีความกดอากาศ 0 hPa และค่า 0 %RH หรือ 0 องศาก็อยู่ไกลเกินกว่า
      // สภาพใดๆ ที่กล่องนี้จะไปตั้งอยู่ จึงถือว่าค่าเหล่านั้นคือการอ่านที่ล้มเหลว
      // ไม่ใช่ข้อมูล
      out.tempC    = (t > -40.0f && t < 85.0f) ? t : NAN;
      out.humidity = (h > 0.0f  && h <= 100.0f) ? h : NAN;
      out.pressure = (p > 300.0f && p < 1100.0f) ? p : NAN;
    }
  }

  if (!o2Present) {
    out.o2 = NAN;
    out.o2Valid = false;
    i2cNote(!isnan(out.tempC) || !isnan(out.lelMv), true);
    return;
  }

  // เซลล์เคมีไฟฟ้ามีอายุการใช้งานและเสื่อมได้ เซลล์ที่หมดอายุแล้วจะยังคืนตัวเลข
  // ที่ดูสมเหตุสมผลกลับมาเรื่อยๆ แต่เป็นตัวเลขที่ผิด ซึ่งอันตรายกว่าเซนเซอร์ที่
  // เสียจนอ่านค่าไม่ได้ไปเลย ตรวจไม่บ่อยเพราะสถานะนี้ไม่ได้เปลี่ยนเป็นรายวินาที
  static unsigned long lastLifeCheck = 0;
  if (millis() - lastLifeCheck > PROBE_LIFE_CHECK_MS) {
    lastLifeCheck = millis();
    probeExhausted = (oxygen.checkProbeLife() == eProbenExhausted);
    if (probeExhausted) Serial.println(F("[o2 ] PROBE EXHAUSTED - readings are not trustworthy"));
  }

  float v = oxygen.getOxygenData(O2_COLLECT_NUM);

  // ฟังก์ชัน getOxygenData() ไม่ตรวจสอบข้อผิดพลาดของ I2C เลย เมื่อบัสล่ม
  // บัฟเฟอร์รับข้อมูลของมันจะเป็นศูนย์ทั้งหมดและมันจะคืนค่า 0.0 กลับมาอย่าง
  // หน้าตาเฉย อากาศปกติมีออกซิเจนราว 20.9% ค่าที่เป็นศูนย์หรือต่ำกว่าจึงหมายถึง
  // "การอ่านล้มเหลว" ไม่ใช่ "อากาศเป็นแบบนั้นจริง"
  //
  // ---------- เพดานบนเพิ่มเมื่อ 7 ส.ค. 2569 ----------
  //
  // เดิมดักแต่ขาต่ำ ทำให้ค่าขยะที่โผล่ขึ้นมาทางฝั่งสูงผ่านเข้าไปได้ เจอของจริง
  // แล้ว: บัสอ่านผิดพลาดคืนค่า **7863.1 %vol** ซึ่งเป็นไปไม่ได้ทางฟิสิกส์
  // (อากาศทั้งก้อนเป็นออกซิเจนล้วนยังได้แค่ 100) แต่กล่องรับไปคำนวณแล้วขึ้น
  // สัญญาณเตือน O2 HIGH! - เตือนภัยจากตัวเลขที่ไม่มีทางเกิดขึ้นจริง
  //
  // ค่าที่เป็นไปไม่ได้ต้องถูกปฏิเสธเป็น "อ่านไม่ได้" ไม่ใช่เอาไปเทียบเกณฑ์
  // เพราะสัญญาณเตือนปลอมกัดกร่อนความเชื่อถือของสัญญาณจริงไปพร้อมกัน
  //
  // ใช้ 100 เป็นเพดานตามนิยามของหน่วย %vol ไม่ใช่ตัวเลขที่เดาเอา และไม่ตั้ง
  // ให้แคบกว่านั้น เพราะบรรยากาศที่ออกซิเจนสูงผิดปกติจริงๆ คืออันตรายที่กล่อง
  // ต้องรายงานได้ ไม่ใช่กรองทิ้ง
  if (isnan(v) || v <= 0.0f || v > 100.0f) {
    if (v > 100.0f) {
      Serial.printf("[o2 ] impossible reading %.1f %%vol - treated as a failed read\n", v);
    }
    out.o2 = NAN;
    out.o2Valid = false;
    i2cNote(!isnan(out.tempC) || !isnan(out.lelMv), true);
    return;
  }

  // ---------- สอบเทียบค่าที่อ่านได้ ----------
  // ลำดับสำคัญ: ด่านค่าที่เป็นไปไม่ได้ข้างบนตรวจ "ค่าดิบ" เพราะเพดาน 100 %vol
  // เป็นนิยามของหน่วย %vol ซึ่งใช้กับค่าที่เซนเซอร์ให้มา ไม่ใช่กับค่าที่ถูกคูณแล้ว
  // ที่มาของค่าคงที่ทุกตัวและเหตุผลที่ต้องแก้สองชั้นอยู่ใน config.h
#if O2_CAL_ENABLED
  float o2Raw  = v;
  float o2Comp = v;
  if (!isnan(out.tempC)) {
    float t = constrain(out.tempC, O2_TEMP_CLAMP_LO, O2_TEMP_CLAMP_HI);
    o2Comp = v + O2_TEMP_COEF * (O2_CAL_TEMP_REF - t);
  }
#if O2_CAL_CMD_ENABLED
  // เก็บเฉพาะค่าที่ชดเชยอุณหภูมิแล้วจริง ๆ · ถ้า BME280 อ่านไม่ได้ o2Comp จะเท่ากับ
  // ค่าดิบ ซึ่งเอาไปเป็นค่าอ้างอิงไม่ได้ เพราะมันคือค่าที่ยังไม่ได้ชดเชย การไม่ใส่
  // ลงหน้าต่างเลยทำให้ด่าน "ข้อมูลไม่พอ" ปฏิเสธคำสั่งให้เอง โดยไม่ต้องมีด่านแยก
  if (!isnan(out.tempC)) o2WinPush(o2Comp);
#endif
  v = o2Comp * (O2_AIR_PERCENT / o2CalRawAir);

  // พิมพ์ทั้งสามค่าไว้ เพราะการวัด O2_CAL_RAW_AIR ใหม่ใช้เลขช่อง comp ตรง ๆ
  // ถ้าไม่พิมพ์ไว้ คนที่ต้องสอบเทียบรอบหน้าจะไม่มีทางรู้ค่าดิบได้เลย เพราะทุกทาง
  // ที่ค่าออกจากกล่อง (จอ เว็บ คลาวด์) เห็นแต่ค่าที่แก้แล้ว
  static unsigned long lastCalLog = 0;
  static bool calLogged = false;
  if (!calLogged || millis() - lastCalLog > O2_CAL_LOG_MS) {
    calLogged = true;
    lastCalLog = millis();
    if (isnan(out.tempC)) {
      Serial.printf("[o2 ] raw %.1f  comp -- (no temp)  -> %.2f %%vol\n", o2Raw, v);
    } else {
      Serial.printf("[o2 ] raw %.1f  comp %.2f at %.1f C  -> %.2f %%vol\n",
                    o2Raw, o2Comp, out.tempC, v);
    }
  }
#endif

  out.o2 = v;
  out.o2Valid = true;
  i2cNote(true, false);
}

// การประเมินสถานะ ณ ขณะนั้นทันที โดยไม่มีการจดจำอะไรเป็นของตัวเอง นอกจากรับ
// สถานะที่ค้างอยู่มาใช้คำนวณ hysteresis แยกออกมาจาก evaluateAlarm() เพื่อให้
// กลไกหน่วงสถานะในนั้นมีข้อมูลที่ชัดเจนไม่กำกวมไว้ทำงานด้วย
static AlarmState rawAlarm(const Reading &r, AlarmState latched) {
  if (sensorsWarmingUp())      return ALARM_WARMUP;
  if (!r.o2Valid)              return ALARM_SENSOR_FAULT;
  // ตรวจก่อนเช็คเกณฑ์ เพราะเซลล์ที่หมดอายุอาจอ่านได้ 20.9% ทั้งที่อยู่ในถังที่
  // เต็มไปด้วยไนโตรเจน คำว่า "ค่าอยู่ในเกณฑ์" จึงไม่มีความหมายเลย จนกว่าจะรู้ว่า
  // หัววัดยังใช้งานได้อยู่
  if (probeExhausted)          return ALARM_PROBE_EXHAUSTED;

  // Hysteresis ที่ทำงาน "ทางเดียว" เท่านั้น การเตือนภัยยังเกิดขึ้นที่ค่า
  // O2_MIN_SAFE พอดีเป๊ะ การขยายเกณฑ์ขาเข้าจะทำให้บรรยากาศที่พร่องออกซิเจนจริง
  // ถูกอ่านว่าปลอดภัย ซึ่งเป็นความผิดพลาดชนิดเดียวที่อุปกรณ์นี้ห้ามทำเด็ดขาด
  // สิ่งที่มันทำคือทำให้ "ออก" จากสถานะเตือนยากขึ้นเท่านั้น ค่าที่คาอยู่ตรงเกณฑ์
  // จึงค้างอยู่ในสถานะเตือน แทนที่จะกะพริบข้ามเส้นไปมา
  float lo = O2_MIN_SAFE, hi = O2_MAX_SAFE;
  if (latched == ALARM_O2_LOW)  lo += O2_HYSTERESIS;
  if (latched == ALARM_O2_HIGH) hi -= O2_HYSTERESIS;

  if (r.o2 < lo) return ALARM_O2_LOW;
  if (r.o2 > hi) return ALARM_O2_HIGH;
  return ALARM_OK;
}

// ระดับความเร่งด่วนของแต่ละสถานะ ใช้เพื่อตัดสินว่าการเปลี่ยนสถานะแบบไหนได้รับ
// อนุญาตให้เกิดขึ้นทันทีเท่านั้น ค่านี้ไม่ได้ถูกนำไปแสดงที่ใดเลย
static int severity(AlarmState s) {
  switch (s) {
    case ALARM_OK:              return 0;
    case ALARM_WARMUP:          return 0;
    case ALARM_PROBE_EXHAUSTED: return 2;
    case ALARM_SENSOR_FAULT:    return 3;
    case ALARM_O2_HIGH:         return 4;
    case ALARM_O2_LOW:          return 4;
  }
  return 0;
}

AlarmState evaluateAlarm(const Reading &r) {
  static AlarmState    latched      = ALARM_WARMUP;
  static AlarmState    pending      = ALARM_WARMUP;
  static unsigned long pendingSince = 0;

  AlarmState raw = rawAlarm(r, latched);

  if (raw == latched) { pending = latched; return latched; }

  // การยกระดับความรุนแรงจะไม่ถูกหน่วงเวลาเด็ดขาด การรอเพื่อยืนยันอันตรายก่อน
  // เป็นการแลกที่ผิดอย่างชัดเจนสำหรับอุปกรณ์ที่มีจุดประสงค์ทั้งหมดคือการเตือน
  // ถึงอันตรายนั้น และวินาทีที่ประหยัดได้จากการรอ คือวินาทีที่คนกำลังปีนลงไป
  //
  // การเข้าและออกจากสถานะอุ่นเครื่องก็เกิดทันทีเช่นกัน เพราะการอุ่นเครื่องเป็น
  // ช่วงเริ่มต้นทำงาน ไม่ใช่สภาวะที่ต้องกรองสัญญาณเด้ง
  if (severity(raw) > severity(latched) ||
      raw == ALARM_WARMUP || latched == ALARM_WARMUP) {
    latched = pending = raw;
    return latched;
  }

  // การ "ลดระดับ" ต้องคงสภาพไว้ระยะหนึ่งก่อน ถ้าไม่มีกลไกนี้ ค่าที่คาอยู่ตรง
  // เกณฑ์พอดีจะสลับไปมาระหว่างสถานะเตือนกับปกติทุกหนึ่งถึงสองวินาที ทำให้บันทึก
  // เหตุการณ์เต็มไปด้วยเหตุการณ์ที่กินเวลาสองวินาที และยิงการแจ้งเตือนเข้ามือถือ
  // ทุกครั้งที่สลับ จนคนเลิกอ่านการแจ้งเตือนไปเลย
  // และสัญญาณเตือนที่ไม่มีใครอ่าน ก็ไม่ได้ปกป้องใครทั้งนั้น
  if (raw != pending) {
    pending = raw;
    pendingSince = millis();
    return latched;
  }
  if (millis() - pendingSince >= ALARM_CLEAR_DELAY_MS) latched = raw;
  return latched;
}

const char *alarmText(AlarmState s) {
  switch (s) {
    case ALARM_WARMUP:           return "WARMING UP";
    case ALARM_OK:               return "NORMAL";
    case ALARM_O2_LOW:           return "O2 LOW!";
    case ALARM_O2_HIGH:          return "O2 HIGH!";
    case ALARM_SENSOR_FAULT:     return "SENSOR FAULT";
    case ALARM_PROBE_EXHAUSTED:  return "PROBE EXHAUSTED";
  }
  return "?";
}

// ---------------- ก๊าซติดไฟ ----------------
//
// ลำดับการตัดสินเหมือนกับที่ notify.cpp เคยตัดสินไว้ในตัวเอง คือ pellistor
// มาก่อนและมาโดยลำพัง เพราะมันรายงานเป็น %LEL ซึ่งเป็นหน่วยจริงที่มีเกณฑ์จริง
// เขียนอ้างอิงไว้ ส่วน MQ บอกได้แค่ว่า "มีบางอย่างเปลี่ยนไป" จึงเป็นได้แค่ตัวสำรอง
// ตอนที่ไม่มี pellistor และไปได้ไกลสุดแค่ระดับเตือน ไม่มีวันขึ้นถึงระดับอันตราย
// เพราะการประกาศว่าเกินเกณฑ์ %LEL จากเซนเซอร์ที่ยังไม่เคยเจอก๊าซที่ทราบความเข้มข้น
// คือการอ้างความแม่นยำที่ไม่มีอยู่จริง
static GasState rawGas(const Reading &r, GasState latched) {
  // ค่าที่อ่านได้ระหว่างอุ่นเครื่องเชื่อถือไม่ได้ ทั้ง bead ของ pellistor และ
  // ฮีตเตอร์ของ MQ ยังไม่ถึงอุณหภูมิทำงาน
  if (sensorsWarmingUp()) return GAS_UNKNOWN;

  // มีเซนเซอร์ตัวไหนให้คำตอบได้บ้างหรือไม่ ต้องรู้ก่อนตรวจเรื่องออกซิเจน
  // เพราะกล่องที่ไม่มีเซนเซอร์ก๊าซเลยต้องรายงานว่า "ไม่รู้" ไม่ใช่ "เชื่อไม่ได้"
  // ซึ่งเป็นคนละความหมาย - อย่างหลังแปลว่ามีตัวเลขอยู่แต่ห้ามเชื่อ
  bool haveSource = !isnan(r.lelPercent);
#if MQ_ENABLED
  haveSource = haveSource || (r.mqWarm &&
                 (!isnan(r.mq2Ratio) || (MQ_ALARM_VOLTS > 0.0f && !isnan(r.mq2Volts))));
#endif
  if (!haveSource) return GAS_UNKNOWN;

  // ออกซิเจนต่ำเกินกว่าที่เซนเซอร์จะเผาก๊าซได้ ตัวเลขที่ได้จะต่ำกว่าความจริง
  // ต้องหยุดรายงานมันเป็นผลการวัดทันที ดูเหตุผลเชิงฟิสิกส์ที่ LEL_MIN_O2_PERCENT
  //
  // เช็คก่อนอ่านค่าใดๆ เพราะไม่ว่าตัวเลขจะออกมาเท่าไร มันก็ไม่มีความหมายแล้ว
  // และตอนนี้ ALARM_O2_LOW ดังอยู่แล้วแน่นอน คนจึงถูกเตือนอยู่ดี สิ่งที่โค้ด
  // บรรทัดนี้ป้องกันคือการที่ตัวเลข %LEL ต่ำๆ ไปหลอกคนอ่านว่า "ไม่มีก๊าซ"
  if (r.o2Valid && r.o2 < LEL_MIN_O2_PERCENT) return GAS_UNRELIABLE;

  if (!isnan(r.lelPercent)) {
    /* ---------- เกณฑ์เดียวที่ LEL_ALARM_PERCENT (แก้ 10 ต.ค. 2569) ----------
       เดิมตรงนี้มีสองชั้น: ถึง 10 ขึ้น GAS_WARN ถึง 20 ขึ้น GAS_ALARM
       เหตุผลที่ยุบเหลือชั้นเดียวอยู่ที่ LEL_ALARM_PERCENT ใน config.h

       ชั้นที่เหลือถูกยกให้เป็น GAS_ALARM ไม่ใช่ GAS_WARN เพราะ GAS_WARN
       ไม่ทำให้บัซเซอร์ดัง การเลือกอย่างหลังจะเป็นการลดระดับการเตือนลงจากเดิม
       ที่ 20% เคยดัง ไม่ใช่การรวมสองชั้น

       GAS_WARN ไม่ได้ถูกลบจาก enum เพราะเส้นทางสำรองของ MQ-2 ข้างล่างยังใช้มัน
       อยู่ และต้องใช้ต่อไป - MQ-2 บอกได้แค่ว่า "มีบางอย่างเปลี่ยนไป" จะให้มัน
       ขึ้นถึงระดับอันตรายไม่ได้ */
    // ขยายเฉพาะ "ขาออก" เหมือนกับของออกซิเจน ค่าที่คาอยู่ตรงเกณฑ์จึงค้างอยู่ใน
    // สถานะเตือน แทนที่จะกะพริบข้ามเส้นไปมาตามการแกว่งของบริดจ์
    //
    // รับ latched ทั้งสองค่า เพราะกล่องที่เพิ่งอัปเดตเฟิร์มแวร์ขณะกำลังค้าง
    // สถานะ GAS_WARN จาก MQ-2 อยู่ ต้องได้ hysteresis เหมือนกัน
    float evac = LEL_ALARM_PERCENT;
    if (latched == GAS_ALARM || latched == GAS_WARN) evac -= LEL_HYSTERESIS;

    if (r.lelPercent >= evac) return GAS_ALARM;
    return GAS_OK;
  }

#if MQ_ENABLED
  if (r.mqWarm) {
    // ไม่มี hysteresis ให้เส้นทางนี้ เพราะ MQ_ALARM_RATIO เป็นเส้นแบ่งแบบหลวมๆ
    // ที่ไม่ได้อ้างอิงเกณฑ์ใด การขยายเส้นที่ประมาณเอาไว้แล้วให้กว้างขึ้นไปอีก
    // ไม่ได้เพิ่มความหมายอะไร ส่วนการกะพริบถูกกลไกหน่วงเวลาใน evaluateGas() รับไว้
    if (!isnan(r.mq2Ratio)) {
      // ค่า Rs ลดลงเมื่อก๊าซเพิ่มขึ้น อัตราส่วนที่ต่ำจึงเป็นทิศทางที่อันตราย
      return (r.mq2Ratio < MQ_ALARM_RATIO) ? GAS_WARN : GAS_OK;
    }
    if (MQ_ALARM_VOLTS > 0.0f && !isnan(r.mq2Volts)) {
      return (r.mq2Volts > MQ_ALARM_VOLTS) ? GAS_WARN : GAS_OK;
    }
  }
#endif

  return GAS_UNKNOWN;
}

// สัญญาณเตือนที่ค้างไว้เพราะค่าเคยแตะระดับ over-range
//
// เก็บเป็นตัวแปรใน RAM ไม่ได้เก็บถาวร - กล่องที่ถูกรีเซ็ตหรือไฟดับจะเริ่มใหม่
// จากสถานะไม่ค้าง ซึ่งถูกต้อง เพราะการรีบูตหมายความว่าไม่มีใครรู้ว่าเกิดอะไรขึ้น
// ระหว่างที่มันดับอยู่ และค่าที่อ่านได้หลังบูตคือความจริงล่าสุดที่มีอยู่
static bool lelLatched = false;

bool gasLatched() { return lelLatched; }

void gasLatchRelease() {
  if (!lelLatched) return;
  lelLatched = false;
  Serial.println(F("[lel ] over-range alarm latch cleared by button"));
}

GasState evaluateGas(const Reading &r) {
  static GasState      latched      = GAS_UNKNOWN;
  static GasState      pending      = GAS_UNKNOWN;
  static unsigned long pendingSince = 0;

  // ตรวจการแตะระดับ over-range จาก "ค่าดิบ" ก่อนเข้ากลไกใดๆ เพราะจุดประสงค์คือ
  // จับค่าที่พุ่งขึ้นชั่วขณะแล้ววกกลับลงมา ซึ่งเป็นค่าที่กลไก hysteresis กับ
  // การหน่วงเวลาถูกออกแบบมาให้กลบพอดี
  //
  // ไม่ตรวจระหว่างอุ่นเครื่อง เพราะค่าที่อ่านได้ตอนนั้นไม่มีความหมาย และการ
  // ค้างสัญญาณเตือนจากค่าขยะตอนบูต จะทำให้ต้องกดปุ่มปลดทุกครั้งที่เปิดเครื่อง
  // จนคนเลิกสนใจว่าการค้างนั้นแปลว่าอะไร
  if (!sensorsWarmingUp() && !isnan(r.lelPercent) && r.lelPercent >= LEL_LATCH_PERCENT) {
    if (!lelLatched) {
      lelLatched = true;
      Serial.printf("[lel ] %.1f %%LEL reached the over-range level - alarm latched, "
                    "hold the button %lu s to clear\n",
                    r.lelPercent, LATCH_RELEASE_HOLD_MS / 1000UL);
    }
  }

  // ค้างอยู่ = เตือนต่อไม่ว่าค่าปัจจุบันจะเป็นอย่างไร รวมถึงกรณีที่เซนเซอร์
  // เชื่อถือไม่ได้แล้วด้วย เพราะสิ่งที่รู้แน่คือ "เคยเห็นระดับที่ระเบิดได้"
  // ซึ่งเป็นข้อมูลที่หนักแน่นกว่าค่าที่อ่านได้ตอนนี้
  if (lelLatched) {
    latched = pending = GAS_ALARM;
    return GAS_ALARM;
  }

  GasState raw = rawGas(r, latched);

  if (raw == latched) { pending = latched; return latched; }

  // ยกระดับทันทีเสมอ และลดระดับต้องคงสภาพไว้ก่อน ด้วยเหตุผลชุดเดียวกันกับที่
  // อธิบายไว้ใน evaluateAlarm() คือวินาทีที่ประหยัดได้จากการรอยืนยันอันตราย
  // คือวินาทีที่คนกำลังปีนลงไป ส่วนสถานะที่กะพริบไปมาจะทำให้บันทึกเหตุการณ์
  // เต็มไปด้วยเหตุการณ์กินเวลาสองวินาที และแจ้งเตือนเข้ามือถือทุกครั้งที่สลับ
  if (raw > latched) { latched = pending = raw; return latched; }

  if (raw != pending) {
    pending = raw;
    pendingSince = millis();
    return latched;
  }
  if (millis() - pendingSince >= ALARM_CLEAR_DELAY_MS) latched = raw;
  return latched;
}

const char *gasText(GasState s) {
  switch (s) {
    case GAS_UNKNOWN:    return "GAS UNKNOWN";
    case GAS_OK:         return "GAS NORMAL";
    case GAS_UNRELIABLE: return "LEL UNRELIABLE";
    case GAS_WARN:       return "GAS WARNING";
    case GAS_ALARM:      return "GAS ALARM!";
  }
  return "?";
}

// ---------- โหมดป้อนค่าจำลอง ----------
//
// เหตุผลเชิงออกแบบและกลไกกันพลาดทั้งสี่ชั้นอยู่ที่ config.h ตรงนี้เป็นการลงมือ
// ทุกตัวแปรอยู่ใน RAM ล้วน จงใจไม่เขียนลง NVS/EEPROM เพราะกล่องที่บูตขึ้นมาแล้ว
// ยังป้อนค่าปลอมให้ตัวเองอยู่ คือกล่องที่โกหกโดยไม่มีใครสั่ง

#if SIM_ENABLED
static bool          simOn        = false;
static float         simO2Val     = NAN;
static float         simLelVal    = NAN;
static uint32_t      simLastId    = 0;
static unsigned long simLastCmdMs = 0;   // ได้ยินจากหน้าเว็บครั้งล่าสุดเมื่อไร
static unsigned long simStartedMs = 0;
static char          simStopMsg[40] = "";

bool        simActive()   { return simOn; }
const char *simLastStop() { return simStopMsg; }

void simStop(const char *reason) {
  if (!simOn) return;
  simOn = false;
  simO2Val = simLelVal = NAN;
  snprintf(simStopMsg, sizeof(simStopMsg), "%s", reason ? reason : "");
  Serial.printf("[sim ] simulation OFF - %s\n", simStopMsg);
}

void simSet(float o2, float lelPercent, uint32_t id) {
  // คำสั่งเดิมที่ยังค้างอยู่ใน node ไม่ใช่สัญญาณว่ายังมีคนดูอยู่ - ถ้านับ id ซ้ำ
  // เป็นการต่ออายุ dead-man's switch มันจะไม่มีวันหมดอายุเลย ซึ่งทำให้ชั้นที่ 2
  // ไม่มีความหมายทั้งชั้น
  if (id == simLastId) return;
  simLastId = id;

  // ค่าที่อ่านได้ระหว่างอุ่นเครื่องไม่มีความหมายอยู่แล้ว และเหตุการณ์ในช่วงนั้น
  // ก็ถูกข้ามทั้งหมด การเริ่มโหมดตอนนี้จึงให้ผลที่ตีความไม่ได้
  if (sensorsWarmingUp()) {
    Serial.println(F("[sim ] refused - still warming up"));
    return;
  }

  simO2Val     = o2;
  simLelVal    = lelPercent;
  simLastCmdMs = millis();
  if (!simOn) {
    simOn        = true;
    simStartedMs = simLastCmdMs;
    simStopMsg[0] = '\0';
    Serial.printf("[sim ] simulation ON - values are NOT from the sensors "
                  "(auto-off in %lu s of silence, hard cap %lu s)\n",
                  SIM_TTL_MS / 1000UL, SIM_MAX_SESSION_MS / 1000UL);
  }
  Serial.printf("[sim ] inject O2 %.1f %%vol, LEL %.1f %%\n", o2, lelPercent);
}

uint32_t simSecondsLeft() {
  if (!simOn) return 0;
  unsigned long now  = millis();
  unsigned long ttl  = (now - simLastCmdMs >= SIM_TTL_MS)
                         ? 0 : (SIM_TTL_MS - (now - simLastCmdMs));
  unsigned long cap  = (now - simStartedMs >= SIM_MAX_SESSION_MS)
                         ? 0 : (SIM_MAX_SESSION_MS - (now - simStartedMs));
  unsigned long left = ttl < cap ? ttl : cap;
  return (uint32_t)(left / 1000UL);
}

void simApply(Reading &r) {
  if (!simOn) return;

  unsigned long now = millis();

  // ---- ชั้นที่ 2: เงียบจากหน้าเว็บนานเกินไป ----
  if (now - simLastCmdMs >= SIM_TTL_MS) { simStop("no command"); return; }

  // ---- ชั้นที่ 3: เพดานเวลารวม ----
  if (now - simStartedMs >= SIM_MAX_SESSION_MS) { simStop("time limit"); return; }

  // ---- ชั้นที่ 1: ค่าจริงชนะค่าปลอมเสมอ ----
  //
  // ตรวจกับค่าดิบที่เพิ่งอ่านมา ไม่ใช่กับผลของ evaluateAlarm()/evaluateGas()
  // เพราะสองฟังก์ชันนั้นมีกลไกหน่วงสถานะอยู่ข้างใน และต้องถูกเรียกครั้งเดียว
  // ต่อรอบ การเรียกซ้ำเพื่อมาตรวจตรงนี้จะทำให้กลไกหน่วงเดินเร็วเป็นสองเท่า
  // การเทียบกับเกณฑ์ตรงๆ ให้คำตอบที่ต้องการอยู่แล้วคือ "ของจริงผิดปกติไหม"
  // และเป็นการตัดสินใจที่ไม่มีสถานะค้าง จึงปลอดภัยที่จะทำทุกรอบ
  //
  // ไม่ต้องกลัวว่าจะหลุดโหมดง่ายเกินไป: ระหว่างทดสอบกล่องวางอยู่ในอากาศปกติ
  // ค่าจริงจึงอยู่ในช่วงปลอดภัยตลอด ถ้ามันหลุดโหมดขึ้นมาจริง แปลว่ามีอะไร
  // เกิดขึ้นรอบตัวกล่องที่สำคัญกว่าการทดสอบที่กำลังทำอยู่
  if (!r.o2Valid) { simStop("real O2 fault"); return; }
  if (r.o2 < O2_MIN_SAFE || r.o2 > O2_MAX_SAFE) { simStop("real O2 alarm"); return; }
  if (!isnan(r.lelPercent) && r.lelPercent >= LEL_WARN_PERCENT) {
    simStop("real gas detected");
    return;
  }

  // ผ่านครบทุกชั้นแล้วจึงป้อนค่าทับ
  if (!isnan(simO2Val)) {
    r.o2      = simO2Val;
    r.o2Valid = true;
  }
  if (!isnan(simLelVal)) {
    r.lelPercent = simLelVal;
    // เขียน lelMv ย้อนกลับจาก %LEL ให้ตรงกันด้วย เพราะ lelMv คือช่องวินิจฉัยที่
    // ขึ้นทั้งจอและ Firebase ถ้าปล่อยให้เป็นค่าจริงคู่กับ %LEL ปลอม คนที่ไล่ดู
    // ทีหลังจะเจอสองตัวเลขที่ขัดกันเองโดยไม่มีทางรู้ว่าอันไหนคือของจริง
    r.lelMv = simLelVal * VQ21_MV_PER_PERCENT_LEL;
  }
}

#else   // SIM_ENABLED == 0 - ตัดออกทั้งหมด ไม่เหลือทางเข้าถึงเลย
bool        simActive()      { return false; }
const char *simLastStop()    { return ""; }
uint32_t    simSecondsLeft() { return 0; }
void        simStop(const char *) {}
void        simSet(float, float, uint32_t) {}
void        simApply(Reading &) {}
#endif

/* ---------- ตัวแทนสำหรับคอนฟิกที่ปิดเซนเซอร์ MQ ไว้ ----------
   firebase.cpp เรียกสามฟังก์ชันนี้โดยไม่มี #if ครอบ เพราะการเอา #if ของคอนฟิก
   อีกไฟล์ไปโรยไว้ตามจุดที่เรียกใช้ คือวิธีที่ทำให้ไฟล์อ่านยากและพังเงียบๆ เวลา
   มีคนสลับคอนฟิก · ให้ไฟล์ที่เป็นเจ้าของเรื่องรับผิดชอบการมีตัวตนของมันเองดีกว่า */
#if !MQ_ENABLED
float       mqR0At(int)   { return 0.0f; }
const char *mqCalStatus() { return "off"; }
void        sensorsRecalMq() { }
#elif !MQ_AUTOCAL_ENABLED
void        sensorsRecalMq() { }
#endif

// ด้วยเหตุผลเดียวกันกับข้างบน สำหรับคอนฟิกที่ปิดการสอบเทียบออกซิเจนไว้
#if !O2_CAL_ENABLED
float       o2CalRawAirAt() { return 0.0f; }
const char *o2CalStatus()   { return "off"; }
void        sensorsRecalO2() { }
#elif !O2_CAL_CMD_ENABLED
void        sensorsRecalO2() { }
#endif
