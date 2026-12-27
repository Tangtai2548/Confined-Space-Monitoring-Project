/*
 * เครื่องเฝ้าระวังพื้นที่อับอากาศ (Confined Space Monitor)
 *
 *   ESP32 + จอ OLED 0.91" I2C + เซนเซอร์ออกซิเจน DFRobot SEN0322
 *   + BME280 + เซนเซอร์ก๊าซ MQ-2/4/7 + pellistor VQ21TB ผ่าน ADS1115
 *   แสดงผลที่จอในเครื่อง เก็บกราฟแนวโน้ม 60 นาที และมี dashboard บนเว็บ
 *
 *   โครงงานสหกิจศึกษา
 *   วิศวกรรมไฟฟ้า สจล. / กฟผ. โรงไฟฟ้าพระนครเหนือ
 *   แผนกบำรุงรักษาไฟฟ้า
 *
 * -----------------------------------------------------------------
 *  ความปลอดภัย: อุปกรณ์นี้เป็นเครื่องช่วยเฝ้าระวังและบันทึกข้อมูล
 *  ไม่ใช่เครื่องตรวจวัดก๊าซที่ได้รับการรับรอง การอนุญาตให้เข้าพื้นที่
 *  อับอากาศต้องใช้เครื่องมือที่ผ่านการสอบเทียบและได้รับการรับรองเสมอ
 * -----------------------------------------------------------------
 *
 *  การต่อสาย (แก้ไขได้ที่ config.h):
 *    จอ OLED, SEN0322, BME280 และ ADS1115 ใช้บัส I2C ร่วมกันเส้นเดียว
 *      SDA = GPIO21, SCL = GPIO22
 *    เซนเซอร์บนบัส I2C ทั้งหมดใช้ไฟ 3V3 และ GND
 *    เซนเซอร์ MQ ใช้ไฟ 5V แยกต่างหาก โดยต่อ GND ร่วมกัน และผ่าน
 *      voltage divider 10k/10k เข้าขา GPIO32 / 35 / 34
 *    ปุ่มกด GPIO15 · บัซเซอร์ GPIO14 · ไฟ RGB O2 (4/19) และ %LEL (13/2)
 *      จอ TM1637 สองจอ CLK GPIO27 ร่วมกัน DIO GPIO26 (O2) / GPIO25 (%LEL)
 *      - รายละเอียดอยู่ที่หัวข้อ "ภาคขาออก" ใน config.h และ indicators.cpp
 *
 *  บอร์ด:     ESP32 Dev Module (ต้องใช้ partition แบบ huge_app)
 *  ไลบรารี:   U8g2 (olikraus), DFRobot_OxygenSensor, Adafruit BME280
 *             ส่วน ADS1115 เขียนคุยกับรีจิสเตอร์โดยตรง ไม่ต้องลงไลบรารีเพิ่ม
 */

#include <Arduino.h>
#include <time.h>
#include "config.h"
// ต้องมาหลัง config.h เพราะค่า WATCHDOG_ENABLED ถูกนิยามอยู่ในนั้น
#if WATCHDOG_ENABLED
#include <esp_task_wdt.h>
#endif
#include "sensors.h"
#include "display.h"
#include "history.h"
#include "web.h"
#include "firebase.h"
#include "notify.h"
#include "dbupload.h"
#include "indicators.h"

static Reading    reading = {NAN, NAN, NAN, NAN, false};
// จงใจไม่ตั้งชื่อว่า "alarm" เพราะ unistd.h (ซึ่งถูกดึงเข้ามาผ่าน Arduino.h)
// ประกาศฟังก์ชันชื่อ alarm(unsigned) ไว้แล้ว
static AlarmState alarmState = ALARM_WARMUP;
// อันตรายคนละชนิดที่เกิดพร้อมกันได้ จึงเป็นคนละตัวแปร - ดูเหตุผลเต็มที่ sensors.h
static GasState   gasState   = GAS_UNKNOWN;

static unsigned long tRead = 0, tHist = 0, tDisp = 0, tLog = 0;

// ค่าออกซิเจนต่ำสุดที่เห็นระหว่างสองจุดของประวัติใน RAM (ดูเหตุผลใน loop())
static float histO2Min = NAN;
// ค่า %LEL ที่แย่ที่สุด (สูงสุด) ของช่วงเดียวกัน - ดูเหตุผลที่ history.h
static float histLelMax = NAN;

// พิมพ์ค่าที่อ่านได้ออกทาง Serial Monitor หน้า dashboard เข้าถึงได้เฉพาะจาก
// เครือข่ายเดียวกับกล่องเท่านั้น บรรทัดนี้จึงเป็นมุมมองเดียวที่ใช้งานได้เสมอ
// โดยมีแค่สาย USB เส้นเดียว และเป็นข้อมูลที่นำไปวางในรายงานได้โดยตรง
static void logSerial(const Reading &r, AlarmState a, GasState g) {
  char o2[16], env[48];

  if (r.o2Valid) snprintf(o2, sizeof(o2), "%5.1f", r.o2);
  else           snprintf(o2, sizeof(o2), "  --.-");

  // BME280 เป็นอุปกรณ์เสริม ครึ่งหลังของบรรทัดนี้จึงปรากฏก็ต่อเมื่อมีการต่อจริง
  // เท่านั้น เพราะรายงานไม่ควรมีคอลัมน์ว่างของเซนเซอร์ที่ไม่เคยอยู่บนกล่อง
  if (isnan(r.tempC)) env[0] = '\0';
  else snprintf(env, sizeof(env), "   %4.1f C  %4.1f %%RH  %6.1f hPa",
                r.tempC, r.humidity, r.pressure);

  // เซนเซอร์ MQ แสดงเป็นแรงดัน (และแสดงเป็นอัตราส่วน Rs/R0 เมื่อสอบเทียบแล้ว)
  // แทนที่จะแสดงเป็น ppm ซึ่งจะเป็นความละเอียดที่กุขึ้นมา ตราบใดที่ยังไม่ได้
  // ตรวจสอบคุณลักษณะเทียบกับก๊าซที่ทราบความเข้มข้นแน่นอน
  // แต่ละช่องเลือกหน่วยของตัวเอง ไม่ใช่ให้ทั้งสามช่องขึ้นกับว่า MQ-2 สอบเทียบ
  // แล้วหรือยัง - เดิมใช้ mq2Ratio ตัวเดียวเป็นตัวตัดสินทั้งบรรทัด ทำให้ตอนที่
  // MQ-4 กับ MQ-7 สอบเทียบเสร็จแล้วแต่ MQ-2 ยังไม่เสร็จ ทั้งสามช่องถูกแสดงเป็น
  // แรงดันหมด ซึ่งซ่อนความคืบหน้าที่มีอยู่จริงไปสองในสามช่อง
  char mq[110];
  if (isnan(r.mq2Volts)) {
    mq[0] = '\0';
  } else {
    char c2[24], c4[24], c7[24];
    // ppm ก่อน ถ้าคำนวณไม่ได้จึงถอยไปอัตราส่วน แล้วจึงถอยไปแรงดัน - เหตุผล
    // และคำเตือนของแต่ละตัวอยู่ใน config.h
    #define MQ_CELL(buf, ppm, ratio, volts) \
      (!isnan(ppm)   ? snprintf(buf, sizeof(buf), "%.0fppm", ppm) \
     : !isnan(ratio) ? snprintf(buf, sizeof(buf), "%.2f", ratio) \
                     : snprintf(buf, sizeof(buf), "%.2fV", volts))
    MQ_CELL(c2, r.mq2Ppm, r.mq2Ratio, r.mq2Volts);
    MQ_CELL(c4, r.mq4Ppm, r.mq4Ratio, r.mq4Volts);
    MQ_CELL(c7, r.mq7Ppm, r.mq7Ratio, r.mq7Volts);
    #undef MQ_CELL

    // ค่า %LEL จาก MQ-4 พิมพ์ต่อท้ายเมื่อคำนวณได้ เพื่อให้เห็นคู่กับ %LEL ของ
    // pellistor ในบรรทัดเดียวกัน ซึ่งคือจุดประสงค์ทั้งหมดของการแปลงหน่วยนี้
    char m4lel[32];
    if (isnan(r.mq4Lel)) m4lel[0] = '\0';
    else snprintf(m4lel, sizeof(m4lel), " MQ4~%.1f%%LEL", r.mq4Lel);

    snprintf(mq, sizeof(mq), "   MQ 2/4/7 %s %s %s%s%s",
             c2, c4, c7, m4lel, r.mqWarm ? "" : " (warming)");
  }

  // ค่า %LEL วางไว้ข้างตัวเลขออกซิเจน ไม่ใช่ไปรวมกับแรงดันของ MQ เพราะมันคือ
  // อีกค่าหนึ่งที่การตัดสินใจเข้าพื้นที่ต้องดูจริงๆ
  char lel[32];
  if (isnan(r.lelPercent)) lel[0] = '\0';
  else snprintf(lel, sizeof(lel), "   LEL %5.1f %% (%+.2f mV)", r.lelPercent, r.lelMv);

  // สถานะก๊าซถูกต่อท้ายเฉพาะตอนที่มีอะไรให้พูดถึงจริงๆ เพราะบรรทัดนี้ต้องอ่าน
  // ง่ายในสภาพปกติ ซึ่งเป็นสภาพที่มันอยู่เกือบตลอดเวลา
  const char *gas = (g == GAS_WARN || g == GAS_ALARM) ? gasText(g) : "";
  const char *sep = *gas ? " + " : "";

  Serial.printf("[data] O2 = %s %%vol%s%s%s   %s%s%s\n",
                o2, lel, env, mq, alarmText(a), sep, gas);
}

// ปุ่มกด (GPIO15) ทำงานสองหน้าที่ แยกกันด้วยระยะเวลาที่กดค้าง
//   กดสั้น   = เปลี่ยนหน้าจอ
//   กดค้าง   = ปลดสัญญาณเตือนก๊าซที่ค้างอยู่
//
// การปลดสัญญาณเตือนต้องกดค้าง ไม่ใช่กดผ่านๆ เพราะปุ่มเดียวกันนี้ใช้ไล่ดูหน้าจอ
// ซึ่งเป็นสิ่งที่คนทำบ่อยที่สุดตอนอยู่หน้ากล่อง การเผลอปลดสัญญาณเตือนระหว่าง
// ไล่ดูหน้าจอเป็นความผิดพลาดที่ต้องกันไว้ตั้งแต่การออกแบบ ไม่ใช่ไปเตือนทีหลัง
// ใช้ค่าคงที่แทน enum เพราะ Arduino สร้าง prototype ของฟังก์ชันแล้วแทรกไว้
// ก่อนนิยาม enum ในไฟล์ .ino เสมอ ทำให้คอมไพเลอร์ยังไม่รู้จักชนิดนั้นตอนอ่าน
// prototype (error: 'ButtonEvent' does not name a type)
#define BTN_NONE  0
#define BTN_SHORT 1
#define BTN_HOLD  2

static inline bool buttonPressed() {
  return digitalRead(BUTTON_PIN) == (BUTTON_ACTIVE_LOW ? LOW : HIGH);
}

static void buttonBegin() {
  pinMode(BUTTON_PIN, BUTTON_ACTIVE_LOW ? INPUT_PULLUP : INPUT_PULLDOWN);
  delay(5);
  bool idle = digitalRead(BUTTON_PIN);
  Serial.printf("[btn ] GPIO%d idle = %s (BUTTON_ACTIVE_LOW %d)\n",
                BUTTON_PIN, idle ? "HIGH" : "LOW", BUTTON_ACTIVE_LOW);
  if (buttonPressed()) {
    Serial.println(F("[btn ] WARNING: button reads PRESSED at boot - if nobody is "
                     "pressing it, flip BUTTON_ACTIVE_LOW in config.h"));
  }
}

static uint8_t buttonEvent() {
  static bool          lastState  = false;   // true = กดอยู่
  static unsigned long lastChange = 0;
  static unsigned long pressedAt  = 0;
  static bool          holdFired  = false;
  // ไม่นับเหตุการณ์ใดๆ จนกว่าจะเห็นปุ่ม "ปล่อย" อย่างน้อยหนึ่งครั้ง ถ้าตั้ง
  // BUTTON_ACTIVE_LOW กลับขั้ว ปุ่มที่ไม่มีใครแตะจะอ่านได้ว่า "กดค้าง" ตั้งแต่
  // เปิดเครื่อง และจะยิง BTN_HOLD ปลดสัญญาณเตือนที่ค้างอยู่เองหลัง 3 วินาที
  static bool          armed      = false;

  bool s = buttonPressed();
  if (!s) armed = true;
  if (!armed) return BTN_NONE;

  if (s != lastState && millis() - lastChange > 50) {
    lastChange = millis();
    lastState  = s;
    if (s) {                        // เพิ่งกดลง เริ่มจับเวลา
      pressedAt = millis();
      holdFired = false;
    } else if (!holdFired) {        // ปล่อยก่อนครบเวลา = กดสั้น
      return BTN_SHORT;
    }
  }

  // ครบเวลาแล้วทำงานทันทีโดยไม่รอให้ปล่อยปุ่ม เพื่อให้คนที่กดค้างได้เห็นผล
  // ตอนที่ยังกดอยู่ ว่ากดนานพอแล้ว ไม่ต้องเดาว่าต้องค้างอีกนานแค่ไหน
  if (s && !holdFired && millis() - pressedAt >= LATCH_RELEASE_HOLD_MS) {
    holdFired = true;
    return BTN_HOLD;
  }
  return BTN_NONE;
}

// บัซเซอร์ ไฟ RGB และจอ TM1637 อยู่ใน indicators.cpp (ย้ายมาเมื่อ 7 ต.ค. 2569)

void setup() {
  // ภาคขาออกต้องมาก่อนทุกอย่าง: บัซเซอร์แบบดังเมื่อ LOW จะร้องค้างตลอดช่วงที่
  // ขายังไม่ถูกตั้งค่า ถ้ารอไปตั้งหลัง delay(200) ของ Serial
  indicatorsBegin();

  Serial.begin(115200);
  delay(200);
  Serial.println(F("\n=== Confined Space Monitor ==="));

  buttonBegin();
  historyBegin();

  if (!displayBegin()) {
    Serial.println(F("[oled] begin() failed - check the I2C address and driver in display.cpp"));
  }
  displaySplash("Confined Space Mon.", "starting...");
  indicatorsSelfTest();   // ไฟแดง + ปิ๊บ -> ไฟเขียว -> จอขึ้น ---- (ราว 1 วินาที)

  sensorsBegin();

  displaySplash("Confined Space Mon.", "connecting WiFi...");
  wifiBegin();          // คืนค่าแม้เชื่อมต่อไม่สำเร็จ เพราะจอ OLED ต้องทำงานได้แม้ไม่มีเน็ต
  webBegin();
  firebaseBegin();
  dbUploadBegin();
  notifyBegin();

#if WATCHDOG_ENABLED
  // เปิดหลังทุกอย่างเริ่มเสร็จ เพราะขั้นตอนเริ่มต้น (สแกน I2C, ต่อ WiFi,
  // TLS handshake ครั้งแรก) กินเวลานานกว่าช่วง timeout ปกติได้
  //
  // init อาจคืน ESP_ERR_INVALID_STATE ถ้าเฟรมเวิร์กเปิดไว้ให้แล้ว ซึ่งไม่ใช่
  // ข้อผิดพลาด - สิ่งที่ต้องการคือบรรทัดถัดไปที่สมัคร loop เข้าไปเฝ้า
  esp_task_wdt_config_t wdtCfg = {
    .timeout_ms     = (uint32_t)WATCHDOG_TIMEOUT_MS,
    .idle_core_mask = 0,
    .trigger_panic  = true,
  };
  esp_task_wdt_init(&wdtCfg);
  esp_task_wdt_add(NULL);
  Serial.printf("[sys ] task watchdog armed on loop, timeout %lu s\n",
                WATCHDOG_TIMEOUT_MS / 1000UL);
#endif

  Serial.println(F("[sys ] ready"));
}

void loop() {
  wifiLoop();
  webLoop();

  switch (buttonEvent()) {
    // กดครั้งแรกตอนจอดับ = ปลุกจอเฉยๆ ไม่เปลี่ยนหน้า คนจึงได้เห็นหน้าเดิม
    // ที่ค้างไว้ ไม่ใช่โดนข้ามไปหนึ่งหน้าทุกครั้งที่กลับมาดู
    case BTN_SHORT: if (!displayWake()) displayNextPage();  break;
    case BTN_HOLD:  gasLatchRelease();  break;
    default: break;
  }

  unsigned long now = millis();

  if (now - tRead >= SENSOR_READ_INTERVAL_MS) {
    tRead = now;
    sensorsRead(reading);
    // ป้อนค่าจำลองทับตรงนี้จุดเดียว - หลังการอ่านจริง ก่อนการตัดสินทั้งหมด
    // ทุกอย่างที่อยู่ถัดจากบรรทัดนี้จึงทำงานตามเส้นทางจริงทุกขั้นตอน ซึ่งเป็น
    // ประเด็นทั้งหมดของโหมดนี้: ทดสอบเส้นทางจริง ไม่ใช่ทดสอบทางลัดที่สร้างขึ้น
    // มาเพื่อการทดสอบ · ตัวฟังก์ชันไม่ทำอะไรเลยเมื่อไม่ได้อยู่ในโหมด และตรวจ
    // กลไกกันพลาดทั้งสี่ชั้นให้เองข้างใน (ดู config.h)
    simApply(reading);
    alarmState = evaluateAlarm(reading);
    // ทั้งสองฟังก์ชันมีกลไกหน่วงสถานะอยู่ข้างใน จึงต้องเรียกที่เดียวรอบละครั้ง
    // แล้วส่งผลลัพธ์ต่อไปให้ทุกส่วนใช้ ถ้าปล่อยให้แต่ละส่วนไปตัดสินเองจากตัวเลขดิบ
    // จอ บันทึกเหตุการณ์ และการแจ้งเตือน จะเถียงกันเองได้ในช่วงที่ค่าคาอยู่ตรงเกณฑ์
    gasState   = evaluateGas(reading);
    webUpdate(reading, alarmState, gasState);

    time_t t = time(nullptr);
    firebaseUpdate(reading, alarmState, gasState, t > 1600000000 ? (uint32_t)t : 0);
    notifyUpdate(reading, alarmState, gasState);

    /* ---------- สะสมค่าออกซิเจนต่ำสุดไว้ให้ประวัติใน RAM (10 ต.ค. 2569) ----------
       เซนเซอร์ถูกอ่านทุก 1 วินาที แต่ประวัติใน RAM เก็บทุก 5 วินาที เดิมบล็อก
       ข้างล่างหยิบ "ค่าที่ค้างอยู่ใน reading ตอนครบกำหนด" ไปเก็บ ซึ่งแปลว่าอีก
       4 ตัวอย่างถูกทิ้ง และค่าที่ดิ่งลงไปแล้วเด้งกลับภายในช่วงนั้นหายไปทั้งหมด

       เหตุผลและวิธีเดียวกับประวัติบนคลาวด์ใน firebase.cpp ต่างกันแค่ที่นี่มี
       เฉพาะออกซิเจน และ "แย่" คือต่ำ จึงเก็บแต่ค่าต่ำสุด */
    if (!(sensorsWarmingUp() || simActive()) && reading.o2Valid && !isnan(reading.o2) &&
        (isnan(histO2Min) || reading.o2 < histO2Min))
      histO2Min = reading.o2;

    // %LEL เก็บค่าสูงสุดของช่วง ด้วยเหตุผลกลับทิศกับออกซิเจน และข้ามช่วงที่
    // gasState บอกว่าเชื่อถือไม่ได้ เพราะตัวเลขตอนนั้นไม่ใช่ผลการวัด
    if (!(sensorsWarmingUp() || simActive()) && gasState != GAS_UNRELIABLE &&
        !isnan(reading.lelPercent) &&
        (isnan(histLelMax) || reading.lelPercent > histLelMax))
      histLelMax = reading.lelPercent;
  }

  if (now - tHist >= HISTORY_INTERVAL_MS) {
    tHist = now;
    // บันทึกค่า NAN ในช่วงอุ่นเครื่องด้วย เพราะช่องว่างบนกราฟคือบันทึกที่ซื่อตรง
    // ของช่วงเวลาที่เซนเซอร์ยังไม่มีผลลัพธ์ที่เชื่อถือได้
    //
    // ช่วงที่อยู่ในโหมดจำลองใช้เหตุผลเดียวกันเป๊ะ และเป็นเหตุผลที่หนักกว่าด้วย:
    // ช่วงนั้นไม่มีการวัดเกิดขึ้นจริงเลย ค่าที่เห็นคือค่าที่คนเลื่อนเอง
    // การเขียนมันลงกราฟประวัติเท่ากับกุข้อมูลการวัด - ช่องว่างคือความจริง
    uint32_t epoch = 0;
    time_t t = time(nullptr);
    if (t > 1600000000) epoch = (uint32_t)t;
    // histO2Min เป็น NAN อยู่แล้วเมื่อช่วงนี้ไม่มีตัวอย่างที่ใช้ได้ (อุ่นเครื่อง
    // โหมดจำลอง หรือเซนเซอร์อ่านไม่ได้) จึงไม่ต้องเช็คเงื่อนไขพวกนั้นซ้ำที่นี่
    historyPush(histO2Min, histLelMax, epoch);
    histO2Min = NAN;   // ช่วงใหม่เริ่มจากว่าง ไม่สืบทอดค่าต่ำสุดของช่วงก่อน
    histLelMax = NAN;
  }

  if (now - tDisp >= DISPLAY_REFRESH_MS) {
    tDisp = now;
    displayRender(reading, alarmState, gasState);
  }

  if (now - tLog >= SERIAL_LOG_INTERVAL_MS) {
    tLog = now;
    logSerial(reading, alarmState, gasState);
  }

  indicatorsUpdate(reading, alarmState, gasState);

#if WATCHDOG_ENABLED
  // ป้อนอาหาร watchdog ที่ท้าย loop เท่านั้น ถ้าไปป้อนกลางทางหรือในโค้ดที่วน
  // รออะไรอยู่ มันจะกลายเป็นการรับรองว่า "โปรแกรมยังเดินอยู่" ทั้งที่งานจริง
  // ไม่ได้คืบหน้า ซึ่งทำให้ watchdog ไม่มีความหมาย
  esp_task_wdt_reset();
#endif
}
