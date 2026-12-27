#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <sys/time.h>
#include "config.h"
#include "secrets.h"
#include "firebase.h"
#include "dbupload.h"
#include "notify.h"
// สำหรับ mqR0At() และ mqCalStatus() - ผลการสอบเทียบที่ส่งขึ้น /current
#include "sensors.h"
// สำหรับ indicatorsSetBuzzerMuted() - คำสั่งปิดเสียงจากแผงแอดมิน
#include "indicators.h"

// ข้อมูลที่ task ผู้ส่งคัดลอกออกมาจาก loop() ช่อง status ชี้ไปยังสตริงคงที่
// ที่ alarmText() คืนมา จึงไม่ต้องจองหน่วยความจำเก็บข้อความเป็นของตัวเอง
struct Snapshot {
  float       o2;
  bool        valid;
  float       tempC;
  float       humidity;
  float       pressure;
  float       mq2Volts, mq2Ratio;
  float       mq4Volts, mq4Ratio;
  float       mq7Volts, mq7Ratio;
  float       mq2Ppm, mq4Ppm, mq7Ppm;   // ค่าบ่งชี้ - ดูคำเตือนใน config.h
  float       lelMv, lelPercent;
  const char *status;
  const char *gas;      // ชี้ไปยังสตริงคงที่จาก gasText() ด้วยหลักการเดียวกัน
  uint32_t    epoch;
  int         rssi;
  uint32_t    uptime;
  // ค่าชุดนี้มาจากคนเลื่อนสไลเดอร์ ไม่ใช่จากเซนเซอร์ ต้องเดินทางไปพร้อมกับ
  // ตัวเลขเสมอ ไม่ใช่ให้ปลายทางไปถามเอาทีหลัง เพราะระหว่างที่ snapshot รอคิว
  // ส่งอยู่ กล่องอาจออกจากโหมดไปแล้ว แล้วตัวเลขปลอมจะถูกส่งขึ้นไปโดยไม่มีธง
  bool        sim;
  uint32_t    simLeft;
};

static Snapshot      snap = {NAN, false, NAN, NAN, NAN,
                             NAN, NAN, NAN, NAN, NAN, NAN,
                             NAN, NAN, NAN,          // mq2Ppm / mq4Ppm / mq7Ppm
                             NAN, NAN, "", "", 0, 0, 0, false, 0};
static volatile bool snapFresh = false;
static portMUX_TYPE  snapMux = portMUX_INITIALIZER_UNLOCKED;

static WiFiClientSecure secureClient;
static volatile bool online = false;
static char statusMsg[72] = "disabled";

#if CMD_ENABLED
// id ของคำสั่งทดสอบล่าสุดที่กล่องดำเนินการไปแล้ว ส่งกลับขึ้น /current เพื่อให้
// หน้า dashboard ยืนยันได้ว่า "กล่องได้รับและทำแล้ว" ไม่ใช่แค่ "เขียนคำสั่งสำเร็จ"
static uint32_t cmdAckId = 0;
static void pollCommands();
#endif

// ---------- บันทึกเหตุการณ์เตือนภัย ----------
//
// node ชื่อ history เก็บตัวเลขออกซิเจนหนึ่งค่าทุก 10 วินาที ซึ่งเป็นรูปแบบที่
// เหมาะกับการวาดกราฟ แต่เป็นรูปแบบที่ผิดสำหรับคำถามที่คนถามกันจริงๆ
// คำถามว่า "สัปดาห์ที่แล้วมีอะไรผิดปกติไหม" ตอบไม่ได้ด้วยการไล่เลื่อนดูข้อมูล
// สองหมื่นแถว
//
// เหตุการณ์หนึ่งรายการคือหนึ่งช่วง - กล่องเข้าสู่สถานะเตือน อยู่ในสถานะนั้น
// สักพัก แล้วกลับสู่ปกติ - ถูกยุบให้เหลือระเบียนเดียวที่มีทั้งค่าที่แย่ที่สุด
// และระยะเวลาที่กินไป
//
// ใช้ epoch ตอนเริ่มเป็น key เหมือน history เพื่อให้หน้า dashboard ขอข้อมูล
// N รายการล่าสุดด้วย orderBy="$key" ได้โดยไม่ต้องประกาศ index

// ช่อง why มีไว้เพื่อระบุข้อความบน Serial เท่านั้น ถ้าไม่มี การเปิดเหตุการณ์ใหม่
// กับการเขียนซ้ำตามรอบจะพิมพ์ออกมาเหมือนกันเป๊ะ ทำให้ log ดูเหมือนกล่องกำลัง
// เปิดเหตุการณ์ใหม่รัวๆ ทั้งที่ไม่ใช่ ซึ่งเป็นความเข้าใจผิดที่ไม่ควรเกิดที่สุด
// ในขณะที่กำลังไล่หาปัญหาของเส้นทางแจ้งเตือน
enum EventWhy : uint8_t { EV_OPEN, EV_REFRESH, EV_CLOSE };

struct EventRec {
  uint32_t    key;      // key ที่ใช้ใน Firebase ปกติเท่ากับ start ค่า 0 = ไม่มีเหตุการณ์ค้างอยู่
  const char *status;   // ชี้ไปยังสตริงคงที่จาก alarmText() หรือ gasText()
  uint32_t    start;
  uint32_t    end;      // 0 ระหว่างที่เหตุการณ์ยังดำเนินอยู่
  float       peak;     // ค่าที่แย่ที่สุดในช่วงนั้น NAN ถ้าไม่เคยอ่านได้เลย
  EventWhy    why;
  // เหตุการณ์นี้เกิดจากค่าที่คนป้อนเอง ไม่ใช่จากก๊าซจริง
  //
  // เลือกบันทึกแล้วติดธง แทนที่จะไม่บันทึกเลย เพราะเส้นทาง "ค่าข้ามเกณฑ์ ->
  // เปิดเหตุการณ์ -> ปิดเหตุการณ์พร้อมค่าสูงสุดและระยะเวลา" คือสิ่งที่ต้องการ
  // ทดสอบโดยตรง ถ้าไม่บันทึกก็ไม่มีอะไรให้ดูว่าถูกหรือผิด
  //
  // ธงนี้คือสิ่งที่ทำให้ลบทิ้งก่อนเขียนรายงานได้ด้วยเงื่อนไขเดียว โดยไม่ต้อง
  // ไล่เดาจากเวลาว่ารายการไหนคือของทดสอบ - ซึ่งเป็นวิธีที่เคยต้องใช้มาแล้ว
  // ตอนล้างข้อมูลรอบก่อน และเป็นวิธีที่ผิดพลาดได้ง่ายมาก
  bool        sim;
};

static EventRec     evQ[EVENT_QUEUE_LEN];
static uint8_t      evHead = 0, evTail = 0;
static portMUX_TYPE evMux = portMUX_INITIALIZER_UNLOCKED;

// ---------- สองสายเหตุการณ์ที่เป็นอิสระต่อกัน ----------
//
// ออกซิเจนพร่องกับก๊าซติดไฟเกิดพร้อมกันได้ และในเหตุจริงมักเกิดพร้อมกัน เพราะ
// ก๊าซที่รั่วเข้ามาไล่ที่ออกซิเจนไปในตัว ถ้ามีตัวเก็บเหตุการณ์ที่เปิดค้างได้
// ทีละหนึ่งรายการ เหตุการณ์ที่มาทีหลังจะไปปิดเหตุการณ์ที่กำลังเกิดอยู่ทิ้ง
// แล้วบันทึกจะเหลือแค่อันตรายเดียว พอดีในนาทีที่มีอันตรายสองอย่างพร้อมกัน
//
// ทั้งสองสายเขียนลง node /events เดียวกัน ในรูปแบบเดียวกัน หน้า dashboard และ
// ตาราง events ใน MySQL จึงไม่ต้องรู้ด้วยซ้ำว่ามีสองสาย มันเห็นเป็นรายการ
// เหตุการณ์เรียงตามเวลาชุดเดียวเหมือนเดิม
struct EventTrack {
  EventRec    open;
  const char *last;        // สถานะครั้งก่อนของสายนี้ nullptr = ปกติ
  uint32_t    lastRefresh;
};

static EventTrack trO2  = {{0, "", 0, 0, NAN, EV_OPEN, false}, nullptr, 0};
static EventTrack trGas = {{0, "", 0, 0, NAN, EV_OPEN, false}, nullptr, 0};

static void evEnqueue(const EventRec &e) {
  portENTER_CRITICAL(&evMux);
  uint8_t next = (evHead + 1) % EVENT_QUEUE_LEN;
  // เมื่อคิวเต็มจะทิ้งรายการ "เก่าที่สุด" ซึ่งจะเกิดขึ้นก็ต่อเมื่อการเชื่อมต่อ
  // ขาขึ้นล่มนานพอที่จะทำให้ข้อมูลค้าง และในสถานการณ์นั้น เหตุการณ์ล่าสุดคือ
  // สิ่งที่ควรเก็บไว้มากกว่า
  if (next == evTail) evTail = (evTail + 1) % EVENT_QUEUE_LEN;
  evQ[evHead] = e;
  evHead = next;
  portEXIT_CRITICAL(&evMux);
}

static bool evDequeue(EventRec &out) {
  bool got = false;
  portENTER_CRITICAL(&evMux);
  if (evTail != evHead) {
    out = evQ[evTail];
    evTail = (evTail + 1) % EVENT_QUEUE_LEN;
    got = true;
  }
  portEXIT_CRITICAL(&evMux);
  return got;
}

bool firebaseEnabled() {
  // ถือว่าค่าตัวอย่างที่แถมมากับโค้ดคือ "ยังไม่ได้ตั้งค่า" ดีกว่ายิงคำขอที่
  // ล้มเหลวแน่นอนไปยังโฮสต์ที่ไม่มีอยู่จริง
  return strncmp(FIREBASE_HOST, "YOUR_", 5) != 0 &&
         strncmp(FIREBASE_AUTH, "YOUR_", 5) != 0;
}

bool firebaseOnline() { return online; }
const char *firebaseStatus() { return statusMsg; }

// หา key ที่ยังไม่มีใครใช้ให้เหตุการณ์ที่กำลังจะเปิด
//
// key คือ epoch ตอนเริ่ม ซึ่งมีความละเอียดแค่ระดับวินาที สองสายจึงเริ่ม
// เหตุการณ์ในวินาทีเดียวกันได้ และนั่นไม่ใช่กรณีประหลาด มันคือสิ่งที่เกิดขึ้น
// ตอนที่ก๊าซพุ่งเข้ามาจนข้ามเกณฑ์ทั้งของตัวเองและของออกซิเจนพร้อมกัน ถ้าปล่อยให้
// key ซ้ำ การเขียนครั้งที่สองจะทับรายการแรกหายไปเงียบๆ ซึ่งเป็นการสูญหายของ
// ข้อมูลในที่ที่ยอมให้เกิดไม่ได้ที่สุด
//
// จงใจไม่ใช้วิธีเติมตัวอักษรต่อท้าย key เพราะ Firebase เรียง key ที่หน้าตาเป็น
// จำนวนเต็มไว้ก่อน key ที่เป็นข้อความทั้งหมด คำสั่ง limitToLast ของหน้า dashboard
// จะเพี้ยนทันที และฝั่ง JavaScript ที่แปลง key เป็นตัวเลขเพื่อจัดเรียงจะได้ NaN
// การขยับ key ไปข้างหน้าหนึ่งวินาทีจึงเป็นทางที่กระทบน้อยกว่ามาก โดยช่อง start
// ยังคงเวลาจริงไว้เสมอ - key เป็นแค่ที่อยู่ ไม่ใช่ข้อมูล
static uint32_t freeEventKey(uint32_t epoch) {
  for (uint32_t k = epoch; k < epoch + 4; k++) {
    if (k != trO2.open.key && k != trGas.open.key) return k;
  }
  return epoch;
}

// แปลงกระแสสถานะที่มาทุกวินาทีของ "หนึ่งสาย" ให้กลายเป็นเหตุการณ์ที่แยกเป็นช่วงๆ
// ค่า status เป็น nullptr หมายถึงสายนี้กลับสู่ปกติแล้ว
//
// การเทียบสถานะใช้การเทียบตัวชี้ ไม่ใช่ strcmp เพราะทั้ง alarmText() และ
// gasText() คืนค่าเป็นสตริงคงที่ตัวเดิมเสมอสำหรับสถานะเดียวกัน สถานะที่ต่างกัน
// จึงได้คนละที่อยู่ และต่อให้คอมไพเลอร์ยุบสตริงที่เหมือนกันเข้าด้วยกัน สตริงที่
// เหมือนกันก็คือสถานะเดียวกันอยู่ดี
static void trackOne(EventTrack &t, const char *status,
                     float worst, bool worstIsMax, uint32_t epoch) {
  if (status != t.last) {
    if (t.open.key) {                  // ปิดเหตุการณ์ที่ค้างอยู่ก่อน
      t.open.end = epoch;
      t.open.why = EV_CLOSE;
      evEnqueue(t.open);
      t.open.key = 0;
    }
    if (status) {                      // แล้วเปิดเหตุการณ์ใหม่
      t.open.key    = freeEventKey(epoch);
      t.open.status = status;
      t.open.start  = epoch;
      t.open.end    = 0;
      t.open.peak   = worst;
      t.open.why    = EV_OPEN;
      t.open.sim    = simActive();
      // เขียนทันที ไม่ใช่รอตอนจบ เพราะเหตุการณ์ต้องมองเห็นได้ระหว่างที่กำลังเกิด
      evEnqueue(t.open);
      t.lastRefresh = epoch;
    }
    t.last = status;
    return;
  }

  if (!t.open.key) return;

  // ธง sim ติดแล้วไม่ปลด: เหตุการณ์ที่เริ่มจากค่าจำลองแล้วดำเนินต่อจนกล่อง
  // ออกจากโหมดไปแล้ว (เช่นค่าจริงผิดปกติจนตัดโหมดทิ้งกลางคัน) ยังเป็นเหตุการณ์
  // ที่มีค่าปลอมปนอยู่ในช่วงหนึ่งอยู่ดี ค่าสูงสุดของมันจึงเชื่อไม่ได้ทั้งรายการ
  // ทิศทางที่ปลอดภัยคือทำเครื่องหมายเกินไว้ ไม่ใช่ปล่อยให้รายการที่ปนเปื้อน
  // หลุดไปนับรวมในรายงาน
  if (simActive()) t.open.sim = true;

  // คำว่า "แย่ที่สุด" มีทิศทาง เหตุการณ์ออกซิเจนเกินวัดกันที่ค่าสูงสุด ส่วน
  // เหตุการณ์ออกซิเจนพร่องวัดกันที่ค่าต่ำสุด และก๊าซติดไฟวัดกันที่ค่าสูงสุดเสมอ
  if (!isnan(worst)) {
    if      (isnan(t.open.peak)) t.open.peak = worst;
    else if (worstIsMax)         t.open.peak = max(t.open.peak, worst);
    else                         t.open.peak = min(t.open.peak, worst);
  }

  // เขียนซ้ำเป็นระยะ เพื่อให้เหตุการณ์ที่จบลงเพราะกล่องดับกลางคัน ยังทิ้ง
  // บันทึกไว้ว่าสถานการณ์แย่ไปถึงไหน แทนที่จะหายไปทั้งรายการ
  if (epoch - t.lastRefresh >= EVENT_REFRESH_SEC) {
    t.lastRefresh = epoch;
    t.open.why    = EV_REFRESH;
    evEnqueue(t.open);
  }
}

// ทำงานอยู่บนคอร์เดียวกับ loop ทุกอย่างที่ฟังก์ชันนี้สร้างขึ้นจะส่งต่อไปยัง
// task เครือข่ายผ่านคิว evQ
static void trackEvents(const Reading &r, AlarmState alarm, GasState gas, uint32_t epoch) {
  if (alarm == ALARM_WARMUP) return;   // ค่าที่อ่านได้ระหว่างอุ่นเครื่องเชื่อถือไม่ได้
  // ถ้ายังไม่ได้เวลาจริง key จะกลายเป็นจำนวนเต็มเล็กๆ ที่เรียงมาก่อนเหตุการณ์
  // จริงทุกรายการ และทำให้ลำดับของทั้ง node เสียหาย
  if (!epoch) return;

  trackOne(trO2, alarm == ALARM_OK ? nullptr : alarmText(alarm),
           r.o2Valid ? r.o2 : NAN, alarm == ALARM_O2_HIGH, epoch);

  // ช่อง peak ของสายก๊าซเก็บ %LEL ที่สูงที่สุดของช่วงนั้น และจะเป็น null เมื่อ
  // เหตุการณ์มาจากเซนเซอร์ MQ เพราะอัตราส่วน Rs/R0 ไม่ใช่หน่วยเดียวกับ %LEL
  // การยัดตัวเลขคนละหน่วยลงช่องเดียวกันจะทำให้ค่าเฉลี่ยและค่าสูงสุดในรายงาน
  // กลายเป็นตัวเลขที่ไม่มีความหมาย ส่วนตัวเหตุการณ์ยังถูกบันทึกครบเหมือนเดิม
  // ชื่อสถานะเป็นตัวบอกว่าเกิดอะไรขึ้น
  // GAS_UNRELIABLE ถูกบันทึกเป็นเหตุการณ์ด้วย เพราะช่วงเวลาที่เครื่องตรวจก๊าซ
  // ไม่ได้ คือช่วงที่ต้องตอบให้ได้ทีหลังว่าเกิดอะไรขึ้น ไม่ใช่ช่องว่างเงียบๆ
  // ในบันทึก · ค่า peak เป็น NAN เพราะไม่มีตัวเลขที่เชื่อได้ให้เก็บ
  const char *gasStatus =
      (gas == GAS_WARN || gas == GAS_ALARM || gas == GAS_UNRELIABLE) ? gasText(gas) : nullptr;
  trackOne(trGas, gasStatus,
           gas == GAS_UNRELIABLE ? NAN : r.lelPercent, true, epoch);
}

void firebaseUpdate(const Reading &r, AlarmState alarm, GasState gas, uint32_t epoch) {
  if (!firebaseEnabled()) return;

  trackEvents(r, alarm, gas, epoch);

  // เก็บข้อมูลทุกอย่างให้ครบ "ก่อน" เข้าสู่ critical section เพราะคำสั่ง
  // portENTER_CRITICAL จะปิดการขัดจังหวะ (interrupt) บนคอร์นี้ การเรียกเข้าไป
  // ในไดรเวอร์ WiFi (เช่น WiFi.RSSI) ขณะที่ interrupt ถูกปิดอยู่ จะทำให้
  // interrupt watchdog อดตายและชิปแพนิกรีเซ็ตทันที
  int         rssi = WiFi.RSSI();
  uint32_t    up   = millis() / 1000UL;
  const char *st   = alarmText(alarm);
  const char *gs   = gasText(gas);
  bool        sim  = simActive();
  uint32_t    sLeft = simSecondsLeft();

  portENTER_CRITICAL(&snapMux);
  snap.o2       = r.o2;
  snap.valid    = r.o2Valid;
  snap.tempC    = r.tempC;
  snap.humidity = r.humidity;
  snap.pressure = r.pressure;
  snap.mq2Volts = r.mq2Volts;
  snap.mq2Ratio = r.mq2Ratio;
  snap.mq4Volts = r.mq4Volts;
  snap.mq4Ratio = r.mq4Ratio;
  snap.mq7Volts = r.mq7Volts;
  snap.mq7Ratio = r.mq7Ratio;
  snap.mq2Ppm   = r.mq2Ppm;
  snap.mq4Ppm   = r.mq4Ppm;
  snap.mq7Ppm   = r.mq7Ppm;
  snap.lelMv      = r.lelMv;
  snap.lelPercent = r.lelPercent;
  snap.status   = st;
  snap.gas      = gs;
  snap.epoch    = epoch;
  snap.rssi     = rssi;
  snap.uptime   = up;
  snap.sim      = sim;
  snap.simLeft  = sLeft;
  snapFresh     = true;
  portEXIT_CRITICAL(&snapMux);
}

// ---------- ตั้งนาฬิกาจากส่วนหัวของ HTTPS ----------
//
// โปรโตคอล NTP วิ่งออกทาง UDP พอร์ต 123 ซึ่งเครือข่าย OT ของ EGAT-IoT บล็อกไว้
// บอร์ดเกาะเครือข่ายได้และเข้าถึง Firebase ผ่าน HTTPS ได้ แต่ pool.ntp.org
// ไม่เคยตอบกลับมาเลย ทำให้ time(nullptr) ค้างอยู่ที่จุดเริ่มต้นของ epoch และ
// การเขียน history กับ event ถูกข้ามทั้งหมด (เพราะ key ของทั้งสองอย่างคือ epoch)
//
// โค้ดยังเรียก configTime() ไว้เหมือนเดิมสำหรับเครือข่ายที่ NTP ใช้งานได้ปกติ
// แต่เพิ่มการตั้งนาฬิกาจากส่วนหัว Date ที่ทุกคำตอบจาก Firebase มีติดมาอยู่แล้ว
// เครือข่ายใดก็ตามที่ปล่อย HTTPS ไปถึง Firebase ได้ จึงให้นาฬิกากับเราได้ด้วย
// โดยไม่ต้องพึ่งบริการเวลาแยกต่างหาก
//
// ความละเอียดอยู่ที่ระดับวินาที (ส่วนหัวไม่มีหน่วยย่อยกว่านั้น) ซึ่งเพียงพอ
// สำหรับ key ที่ห่างกัน 30 วินาที และจะอ่านซ้ำทุกชั่วโมงเพื่อชดเชยการเคลื่อน
// ของนาฬิกา RC ภายในชิป

static bool     clockSet      = false;
static uint32_t lastClockSync = 0;

// คำนวณจำนวนวันนับจาก 1 ม.ค. 1970 สำหรับวันที่แบบปฏิทิน (อัลกอริทึมของ
// Howard Hinnant) เลือกเขียนเองเพื่อเลี่ยง mktime()/timegm() ซึ่งจะลากการ
// จัดการเขตเวลาเข้ามาด้วย ทั้งที่ส่วนหัว Date เป็นเวลา GMT เสมอ ฟังก์ชันนี้
// จึงทำงานบน UTC ล้วนๆ
static long daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  long era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (long)doe - 719468;
}

// แยกส่วนข้อความรูปแบบ "Wed, 23 Jul 2026 13:55:28 GMT" แล้วนำไปตั้งนาฬิการะบบ
static void syncClockFromDate(const String &s) {
  time_t nowc = time(nullptr);
  bool   valid = nowc > 1600000000;
  // มีนาฬิกาที่ใช้ได้อยู่แล้วและเพิ่งซิงก์ไปไม่นาน จึงไม่ต้องทำอะไร
  if (valid && (uint32_t)nowc - lastClockSync < 3600) return;

  int comma = s.indexOf(", ");
  if (comma < 0) return;                       // ไม่มีชื่อวัน แปลว่าไม่ใช่รูปแบบวันที่ของ HTTP

  char mo[4] = {0};
  int d, y, hh, mm, ss;
  if (sscanf(s.c_str() + comma + 2, "%d %3s %d %d:%d:%d",
             &d, mo, &y, &hh, &mm, &ss) != 6) return;

  static const char *MON = "JanFebMarAprMayJunJulAugSepOctNovDec";
  const char *p = strstr(MON, mo);
  if (!p) return;
  int month = (int)(p - MON) / 3 + 1;

  int64_t epoch = (int64_t)daysFromCivil(y, month, d) * 86400
                + hh * 3600 + mm * 60 + ss;
  if (epoch < 1600000000LL) return;            // ค่าต่ำกว่านี้ถือว่าเป็นข้อมูลเสีย ไม่รับ

  struct timeval tv = { (time_t)epoch, 0 };
  settimeofday(&tv, nullptr);
  lastClockSync = (uint32_t)epoch;
  if (!clockSet) {
    clockSet = true;
    Serial.printf("[time] clock set from HTTPS Date header (epoch %lld)\n",
                  (long long)epoch);
  }
}

// เขียนค่า JSON หนึ่งค่าไปยัง path ที่กำหนด คืนค่าเป็นรหัสสถานะ HTTP หรือ
// ตัวเลขติดลบเมื่อเกิดข้อผิดพลาดในระดับ HTTPClient
static int get(const String &path, String &out) {
  HTTPClient http;
  String url = "https://" FIREBASE_HOST + path + ".json?auth=" FIREBASE_AUTH;

  if (!http.begin(secureClient, url)) return -1000;
  http.setTimeout(8000);
  int code = http.GET();
  if (code == 200) out = http.getString();
  http.end();
  return code;
}

static int put(const String &path, const String &body) {
  HTTPClient http;
  String url = "https://" FIREBASE_HOST + path + ".json?auth=" FIREBASE_AUTH;

  if (!http.begin(secureClient, url)) return -1000;
  http.setTimeout(8000);
  http.addHeader("Content-Type", "application/json");
  const char *collect[] = {"Date"};
  http.collectHeaders(collect, 1);
  int code = http.PUT(body);
  // คำตอบจากเซิร์ฟเวอร์มีเวลาติดมาด้วยเสมอ ไม่ว่าการเขียนจะสำเร็จหรือไม่
  // จึงอ่านเวลาจากคำตอบ HTTP ทุกครั้งที่ได้รับจริง ไม่ใช่เฉพาะตอนได้รหัส 200
  if (code > 0) {
    String date = http.header("Date");
    if (date.length()) syncClockFromDate(date);
  }
  http.end();
  return code;
}

static void pushTask(void *) {
  unsigned long lastHistory = 0;
  unsigned long lastDb = 0;

  /* ---------- ตัวสะสม "ค่าแย่สุดของช่วง" (เพิ่ม 10 ต.ค. 2569) ----------

     อาการที่ทำให้ต้องแก้: ก๊าซที่พุ่งขึ้นแล้วลงภายในไม่กี่วินาที กล่องเห็น
     บัซเซอร์ดัง LINE ส่งไปแล้ว แต่กราฟย้อนหลังเรียบเป็นเส้นตรง เพราะบล็อก
     ข้างล่างเขียน "ค่าที่อ่านได้ตอนครบรอบ" เท่านั้น ตัวอย่างที่เหลือในช่วง
     (รอบละ 2 วินาที จึงมี 4 ตัวต่อหนึ่งช่วง 10 วินาที) ถูกทิ้งทั้งหมด

     ผลคือกราฟย้อนหลังขัดกับสิ่งที่กล่องเตือนไป ซึ่งเป็นปัญหาตระกูลเดียวกับที่
     แก้ไว้เมื่อ 7 ส.ค. เรื่อง LEL UNRELIABLE คือกฎถูกบังคับใช้ที่หน้าจอสด
     แต่หลุดที่ประวัติ - และประวัติคือส่วนที่จะถูกเอาไปเขียนรายงาน

     เก็บ "ค่าที่แย่ที่สุด" ไม่ใช่ค่าเฉลี่ย ด้วยหลักเดียวกับ heatmap บนหน้าเว็บ
     (ค่าแย่สุดของชั่วโมง ไม่ใช่ค่าเฉลี่ย) ค่าเฉลี่ยกลืนยอดแหลมหายไปพอดีกับที่
     ยอดแหลมคือสิ่งเดียวที่ต้องเห็น · ทิศทางที่ "แย่" ของสองค่านี้ตรงข้ามกัน
     ออกซิเจนแย่เมื่อต่ำ ก๊าซติดไฟแย่เมื่อสูง จึงเก็บ min กับ max ตามลำดับ */
  float accO2Min  = NAN;   // ออกซิเจนต่ำสุดที่วัดได้จริงในช่วงนี้
  float accLelMax = NAN;   // %LEL สูงสุดที่ "เชื่อถือได้" ในช่วงนี้
  bool  accReal   = false; // ช่วงนี้มีตัวอย่างที่ไม่ใช่โหมดจำลองอยู่หรือไม่
                           // ใช้แทน !s.sim ตอนตัดสินใจเขียน เพราะถ้าโหมดจำลอง
                           // ถูกเปิดกลางช่วง ตัวอย่างจริงที่สะสมไว้ก่อนหน้านั้น
                           // ต้องไม่หายไปพร้อมกัน

  // สถานะของจุดประวัติล่าสุดที่เขียนไป ใช้ตรวจว่าสถานะเปลี่ยนไปแล้วหรือยัง
  // เก็บเป็นพอยน์เตอร์ได้เพราะทั้งสองช่องชี้ไปที่สตริงคงที่จาก statusText()
  // และ gasText() เสมอ (ดูคำอธิบายในโครงสร้าง Snapshot)
  const char *lastHistStatus = "";
  const char *lastHistGas    = "";

  for (;;) {
    if (!firebaseEnabled() || WiFi.status() != WL_CONNECTED || !snapFresh) {
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }

    // จับเวลาที่ใช้ไปกับงานเครือข่ายหนึ่งรอบ เพื่อให้รู้ว่ายังมีที่ว่างให้ลด
    // ช่วงเวลาส่งได้อีกไหม · จำเป็นเพราะ vTaskDelay อยู่ท้ายลูป รอบจริงจึงเท่ากับ
    // "เวลาที่ใช้ทำงาน + ช่วงหน่วง" ไม่ใช่ช่วงหน่วงเฉยๆ ถ้างานกินเวลานานกว่า
    // ช่วงหน่วง การลดตัวเลขในคอนฟิกลงจะไม่ทำให้อะไรเร็วขึ้นเลย
    //
    // ตัวเลขนี้ยังใช้เป็นข้อมูล latency ของการทดลอง T4 ได้ด้วย
    unsigned long tStart = millis();

    Snapshot s;
    portENTER_CRITICAL(&snapMux);
    s = snap;
    snapFresh = false;
    portEXIT_CRITICAL(&snapMux);

    // เซนเซอร์ที่ไม่มีหรืออ่านค่าไม่ได้ ถูกส่งเป็น null ใน JSON ไม่ใช่เลข 0
    // เพราะหน้า dashboard จะแสดง null เป็นสีจางว่าไม่มีข้อมูล แต่จะวาดเลข 0
    // เป็นค่าที่วัดได้จริง ซึ่งในกรณีของออกซิเจนคือค่าที่ถึงตาย
    String cur = "{\"o2\":";
    cur += s.valid ? String(s.o2, 1) : String("null");
    cur += ",\"tempC\":";     cur += isnan(s.tempC)    ? String("null") : String(s.tempC, 1);
    cur += ",\"humidity\":";  cur += isnan(s.humidity) ? String("null") : String(s.humidity, 1);
    cur += ",\"pressure\":";  cur += isnan(s.pressure) ? String("null") : String(s.pressure, 1);
    cur += ",\"mq2Volts\":";  cur += isnan(s.mq2Volts) ? String("null") : String(s.mq2Volts, 2);
    cur += ",\"mq2Ratio\":";  cur += isnan(s.mq2Ratio) ? String("null") : String(s.mq2Ratio, 2);
    cur += ",\"mq4Volts\":";  cur += isnan(s.mq4Volts) ? String("null") : String(s.mq4Volts, 2);
    cur += ",\"mq4Ratio\":";  cur += isnan(s.mq4Ratio) ? String("null") : String(s.mq4Ratio, 2);
    cur += ",\"mq7Volts\":";  cur += isnan(s.mq7Volts) ? String("null") : String(s.mq7Volts, 2);
    cur += ",\"mq7Ratio\":";  cur += isnan(s.mq7Ratio) ? String("null") : String(s.mq7Ratio, 2);
    // ppm ที่กล่องคำนวณเอง - ส่งขึ้นไปเป็นแหล่งเดียวของตัวเลขนี้ หน้าเว็บจะได้
    // ไม่คำนวณซ้ำด้วยค่าคงที่คนละชุดจนขึ้นตัวเลขไม่ตรงกัน
    cur += ",\"mq2Ppm\":";    cur += isnan(s.mq2Ppm)   ? String("null") : String(s.mq2Ppm, 0);
    cur += ",\"mq4Ppm\":";    cur += isnan(s.mq4Ppm)   ? String("null") : String(s.mq4Ppm, 0);
    cur += ",\"mq7Ppm\":";    cur += isnan(s.mq7Ppm)   ? String("null") : String(s.mq7Ppm, 0);
    /* ---------- ผลการสอบเทียบ R0 (เพิ่ม 10 ต.ค. 2569) ----------
       ส่งขึ้นมาเพราะ Serial Monitor อ่านไม่ได้เมื่อกล่องประกอบเข้าที่แล้ว -
       ต้องถอด ESP32 ออกมาเสียบ USB ถึงจะเห็นผล ซึ่งแปลว่าต้องรื้อสิ่งที่เพิ่ง
       ประกอบเสร็จเพื่อดูผลของการประกอบนั้น

       หน้า dashboard ยังใช้ค่านี้แทนค่า R0 ที่เขียนตายไว้ในหน้าเว็บด้วย
       มิฉะนั้นกราฟ ppm ย้อนหลัง (ซึ่งคำนวณจากแรงดันใน historyEnv) จะใช้ R0
       คนละตัวกับที่กล่องใช้ แล้วตัวเลขสองที่จะไม่ตรงกันโดยไม่มีอะไรฟ้อง

       อ่านตรงจาก sensors.cpp ไม่ผ่าน Snapshot เพราะเปลี่ยนค่าอย่างมากครั้งเดียว
       ตลอดการทำงาน การลากผ่านโครงสร้างที่ถูกคัดลอกทุก 2 วินาทีจึงไม่คุ้ม */
    for (int i = 0; i < 3; i++) {
      float r0 = mqR0At(i);
      cur += (i == 0) ? ",\"r0mq2\":" : (i == 1) ? ",\"r0mq4\":" : ",\"r0mq7\":";
      cur += (r0 > 0.0f) ? String(r0, 0) : String("null");
    }
    cur += ",\"mqcal\":\"";  cur += mqCalStatus(); cur += "\"";
    /* ค่าอ้างอิงอากาศที่ใช้อยู่ กับผลการสอบเทียบครั้งล่าสุด (5 ธ.ค. 2569)
       ต้องเดินทางขึ้นคลาวด์ด้วยเหตุผลเดียวกับ mqcal: เมื่อกล่องประกอบเข้าที่แล้ว
       Serial Monitor ใช้ไม่ได้ คนที่กดปุ่มจากหน้าเว็บจึงต้องเห็นผลจากหน้าเว็บ
       ไม่ใช่ต้องเดาว่ากล่องทำตามหรือเปล่า */
    cur += ",\"o2ref\":";   cur += String(o2CalRawAirAt(), 2);
    cur += ",\"o2cal\":\"";  cur += o2CalStatus(); cur += "\"";
    cur += ",\"lelMv\":";     cur += isnan(s.lelMv)      ? String("null") : String(s.lelMv, 2);
    // ส่ง %LEL เป็น null เมื่อกล่องตัดสินแล้วว่าค่านั้นเชื่อถือไม่ได้ ไม่ใช่ส่ง
    // ตัวเลขไปแล้วหวังว่าปลายทางจะอ่านช่อง gas ประกอบ - ผู้อ่านที่ไม่รู้จักสถานะ
    // ใหม่นี้จะเห็นตัวเลขต่ำๆ แล้วสรุปว่าปลอดภัย ซึ่งเป็นทิศทางที่ผิดพลาดไม่ได้
    // ส่วน lelMv ดิบยังส่งต่อไปตามเดิม เพราะเป็นข้อมูลวินิจฉัย ไม่ใช่ผลการวัด
    cur += ",\"lel\":";
    cur += (isnan(s.lelPercent) || strcmp(s.gas, "LEL UNRELIABLE") == 0)
             ? String("null") : String(s.lelPercent, 1);
    cur += ",\"status\":\"";  cur += s.status;
    // สถานะก๊าซเดินทางมาเป็นช่องของตัวเอง หน้า dashboard บนคลาวด์ยังตัดสินจาก
    // ตัวเลข lel ด้วยตัวเองอยู่ (เพื่อให้ข้อมูลเก่าที่ไม่มีช่องนี้ยังใช้ได้)
    // ช่องนี้จึงมีไว้ให้รู้ว่ากล่อง "ตัดสินว่าอย่างไร" ซึ่งผ่าน hysteresis มาแล้ว
    // และเป็นสิ่งเดียวกับที่ถูกบันทึกเป็นเหตุการณ์และส่งเข้ามือถือ
    cur += "\",\"gas\":\"";   cur += s.gas;
    // ต้องบอกด้วยว่าสัญญาณที่เห็นเป็นการค้างไว้ ไม่ใช่ค่าปัจจุบัน มิฉะนั้นคนที่
    // เปิดดูจากที่อื่นจะเห็น GAS ALARM! คู่กับตัวเลขต่ำๆ แล้วสรุปว่ากล่องเสีย
    cur += "\",\"gasLatched\":"; cur += gasLatched() ? "true" : "false";
    // ปลายทางของการแจ้งเตือน ส่งขึ้นไปด้วยเพื่อให้ dashboard บนคลาวด์บอกได้ว่า
    // ตอนนี้กล่องส่งสัญญาณเตือนไปหาใคร ค่านี้อยู่ใน secrets.h ที่ถูกคอมไพล์ฝัง
    // ไปกับเฟิร์มแวร์ ไม่มีทางอื่นที่หน้าเว็บจะรู้ได้เลยนอกจากกล่องบอกมาเอง
    //
    // อ่านตรงนี้ได้เลยโดยไม่ต้องผ่าน snapshot เพราะเป็นค่าที่ไม่เปลี่ยนหลังบูต
    cur += ",\"alertPush\":";      cur += notifyPushOn()     ? "true" : "false";
    cur += ",\"alertLine\":";      cur += notifyLineOn()     ? "true" : "false";
    cur += ",\"alertLineOne\":";   cur += notifyLineDirect() ? "true" : "false";
#if CMD_ENABLED
    // หน้าเว็บต้องเห็นได้ว่ากล่องถูกสั่งปิดเสียงอยู่ ไม่ใช่เดาจากปุ่มที่ตัวเอง
    // เคยกด - คนละเครื่องที่เปิดดูพร้อมกันต้องเห็นตรงกัน
    cur += ",\"buzzerMuted\":";   cur += indicatorsBuzzerMuted() ? "true" : "false";
    cur += ",\"cmdAck\":";         cur += String(cmdAckId);
#endif
    // ธงบอกว่าตัวเลขในก้อนนี้เป็นค่าที่คนป้อนเอง ไม่ใช่ค่าที่วัดได้
    //
    // ส่งขึ้นไปเสมอทั้งตอนจริงและตอนจำลอง ไม่ใช่ส่งเฉพาะตอนจำลอง เพราะผู้อ่าน
    // ที่เห็นช่องนี้หายไปแยกไม่ออกระหว่าง "ไม่ได้จำลอง" กับ "เฟิร์มแวร์รุ่นเก่า
    // ที่ไม่รู้จักช่องนี้" ซึ่งเป็นความกำกวมที่ยอมให้เกิดไม่ได้ในเรื่องนี้
    cur += ",\"sim\":";            cur += s.sim ? "true" : "false";
    // วินาทีที่เหลือก่อนกล่องออกจากโหมดเอง หน้าเว็บเอาไปนับถอยหลังให้คนเห็นว่า
    // โหมดนี้มีวันหมดอายุจริง ไม่ใช่สิ่งที่ค้างไว้ได้ตลอดกาล
    cur += ",\"simLeft\":";        cur += String(s.simLeft);
    cur += ",\"ts\":";        cur += String(s.epoch);
    cur += ",\"rssi\":";      cur += String(s.rssi);
    cur += ",\"uptime\":";    cur += String(s.uptime);
    cur += "}";

    int code = put("/devices/" DEVICE_HOSTNAME "/current", cur);
    if (code == 200) {
      online = true;
      snprintf(statusMsg, sizeof(statusMsg), "ok");
    } else {
      online = false;
      snprintf(statusMsg, sizeof(statusMsg), "push failed (HTTP %d)", code);
      Serial.printf("[fb  ] current push failed: %d\n", code);
    }

    // ประวัติใช้ epoch เป็น key เพื่อให้หน้า dashboard ขอข้อมูล N รายการล่าสุด
    // ด้วย orderBy="$key" ได้ และจะข้ามการเขียนทั้งหมดจนกว่าจะได้เวลาจริงมาก่อน
    // เพราะจุดข้อมูลที่ประทับเวลาเป็น 0 จะถูกเรียงไปอยู่หน้าสุดและทำให้ทุก
    // การค้นหาเสียหาย
    //
    // ระหว่างอยู่ในโหมดจำลองจะเขียนเป็น null ไม่ใช่ข้ามการเขียนไปเฉยๆ เพราะ
    // การข้ามจะทิ้งช่องว่างที่หน้าตาเหมือนกับช่วงที่กล่องออฟไลน์ทุกประการ
    // ส่วน null คือการบันทึกตรงๆ ว่า "ช่วงนี้ไม่มีการวัดเกิดขึ้น" ซึ่งเป็นความจริง
    // และเป็นรูปแบบเดียวกับที่ใช้ตอนอุ่นเครื่องกับตอนเซนเซอร์อ่านไม่ได้อยู่แล้ว
    // สะสมก่อนตัดสินใจเขียนเสมอ ตัวอย่างรอบนี้จึงถูกนับรวมในจุดที่กำลังจะเขียน
    // ไม่ใช่ตกไปอยู่ในจุดถัดไป - สำคัญมากกับรอบที่สถานะเพิ่งเปลี่ยน เพราะรอบนั้น
    // คือรอบที่ถือค่าที่ทำให้ข้ามเกณฑ์อยู่
    if (!s.sim) {
      accReal = true;
      if (s.valid && !isnan(s.o2) && (isnan(accO2Min) || s.o2 < accO2Min))
        accO2Min = s.o2;
#if VQ21_ENABLED
      // ใช้เงื่อนไข "เชื่อถือได้" ชุดเดียวกับที่บล็อกเขียนประวัติใช้อยู่ ไม่ใช่
      // เก็บทุกค่าแล้วไปกรองทีหลัง เพราะค่าที่เชื่อถือไม่ได้มักเป็นค่าที่ "สูง
      // ผิดปกติ" อยู่แล้ว ถ้าเก็บเข้ามาด้วยมันจะชนะ max ทุกครั้งและกลายเป็น
      // ยอดแหลมปลอมที่ลบไม่ออก
      if (!isnan(s.lelPercent) && strcmp(s.gas, "LEL UNRELIABLE") != 0 &&
          (isnan(accLelMax) || s.lelPercent > accLelMax))
        accLelMax = s.lelPercent;
#endif
    }

    /* ---------- บังคับเขียนจุดเพิ่มเมื่อสถานะเปลี่ยน ----------
       การเก็บค่าแย่สุดทำให้ "ความสูง" ของยอดแหลมถูกต้อง แต่ "เวลา" ของมันยัง
       คลาดได้ถึงหนึ่งช่วง เพราะจุดถูกเขียนด้วย epoch ของรอบที่ครบกำหนด
       จุดที่บังคับเขียนตรงนี้ทำให้วินาทีที่ข้ามเกณฑ์มีจุดข้อมูลของตัวเอง
       ซึ่งเป็นจุดที่คนจะชี้ตอนอธิบายว่า "มันเกิดตอนไหน"

       FIREBASE_HISTORY_MIN_GAP_MS เป็นเพดานกันการเขียนรัว ส่วน lastHistory
       ที่ต้องไม่เป็น 0 กันไม่ให้จุดแรกหลังบูตถูกนับเป็น "การเปลี่ยนสถานะ" */
    unsigned long sinceHist = millis() - lastHistory;
    bool histDue = sinceHist >= FIREBASE_HISTORY_INTERVAL_MS;
    if (!histDue && lastHistory && sinceHist >= FIREBASE_HISTORY_MIN_GAP_MS &&
        (strcmp(s.status, lastHistStatus) != 0 || strcmp(s.gas, lastHistGas) != 0)) {
      histDue = true;
      Serial.printf("[fb  ] history forced: %s / %s\n", s.status, s.gas);
    }

    if (online && s.epoch && histDue) {
      lastHistory    = millis();
      lastHistStatus = s.status;
      lastHistGas    = s.gas;
      String hp = "/devices/" DEVICE_HOSTNAME "/history/" + String(s.epoch);
      // เขียนค่าต่ำสุดของช่วง ไม่ใช่ค่าที่อ่านได้รอบนี้ · null เมื่อช่วงนี้ไม่มี
      // ตัวอย่างที่ใช้ได้เลย ซึ่งมีความหมายเดิมทุกอย่าง (ดูคำอธิบายข้างบน)
      int hc = put(hp, !isnan(accO2Min) ? String(accO2Min, 1) : String("null"));
      if (hc != 200) Serial.printf("[fb  ] history push failed: %d\n", hc);

      // ค่าก๊าซติดไฟถูกเขียนลง node ของตัวเอง แทนที่จะเปลี่ยนแต่ละรายการใน
      // ประวัติให้กลายเป็นอ็อบเจกต์ เพราะ node เดิมเก็บเป็นตัวเลขล้วนและมี
      // ข้อมูลสะสมมาหลายเดือนแล้ว การเปลี่ยนรูปแบบจะทำให้ข้อมูลเก่าใช้ไม่ได้
      // และบังคับให้กราฟต้องรองรับข้อมูลสองรูปแบบไปตลอด การใช้ node คู่ขนานที่
      // ใช้ epoch เดียวกันเป็น key ทำให้นำมารวมกันได้ง่ายมาก และมีต้นทุนเพียง
      // การเขียนเพิ่มอีกหนึ่งครั้งต่อรอบ
#if VQ21_ENABLED
      /* ---------- แก้ 7 ส.ค. 2569: ประวัติต้องใช้กฎเดียวกับ /current ----------

         เดิมบล็อกนี้เขียนตัวเลข %LEL ลงประวัติ "ทุกครั้งที่อ่านค่าได้" โดยไม่ดู
         ว่ากล่องตัดสินว่าค่านั้นเชื่อถือได้หรือไม่ ผลคือหน้าจอสดซ่อนตัวเลขตอน
         LEL UNRELIABLE ถูกต้องแล้ว (ดูบรรทัด "lel" ข้างบน) แต่กราฟย้อนหลังกลับ
         แสดงตัวเลขเดิมนั้นออกมา - กฎที่สำคัญที่สุดของโปรเจ็คนี้ถูกบังคับใช้
         แค่ครึ่งเดียว และครึ่งที่หลุดคือครึ่งที่ถูกเอาไปเขียนรายงาน

         เขียนเป็น null ไม่ใช่ข้ามการเขียน เพราะ null ทำให้เส้นกราฟขาดตรงนั้น
         ซึ่งบอกว่า "ช่วงนี้วัดไม่ได้" ส่วนการข้ามทำให้เส้นถูกลากเชื่อมข้ามไป
         เหมือนไม่มีอะไรเกิดขึ้น · เหตุผลเดียวกับที่ node history เขียน null
         ตอนอุ่นเครื่อง

         ค่า lelMv ดิบยังถูกส่งขึ้น /current ตามเดิม เพราะเป็นข้อมูลวินิจฉัย
         ไม่ใช่ผลการวัดที่คนจะเอาไปตัดสินใจเข้าพื้นที่ */
      //
      // แก้ 10 ต.ค. 2569: เขียนค่าสูงสุดของช่วง (accLelMax) ไม่ใช่ค่ารอบนี้
      // การกรอง "เชื่อถือได้" ย้ายไปอยู่ตอนสะสมแล้ว จึงไม่ต้องกรองซ้ำที่นี่
      // ส่วนเงื่อนไขนอกสุดเปลี่ยนจาก !s.sim เป็น accReal เพื่อไม่ให้ตัวอย่างจริง
      // ที่สะสมไว้ก่อนเปิดโหมดจำลองหายไปทั้งช่วง
      if (accReal) {
        String lp = "/devices/" DEVICE_HOSTNAME "/historyLel/" + String(s.epoch);
        int lc = put(lp, !isnan(accLelMax) ? String(accLelMax, 1) : String("null"));
        if (lc != 200) Serial.printf("[fb  ] LEL history push failed: %d\n", lc);
      }
#endif

      /* ---------- ประวัติของค่าที่เหลือ ----------
         เดิมกล่องส่งขึ้นคลาวด์แค่ O2 กับ %LEL ค่าอื่น (อุณหภูมิ ความชื้น
         ความกดอากาศ ความแรงสัญญาณ MQ) จึงมีให้ดูเฉพาะช่วงที่เปิดหน้าเว็บค้างไว้
         เพราะหน้าเว็บเป็นคนเก็บเองในหน่วยความจำของเบราว์เซอร์ ปิดแท็บแล้วหาย

         เขียนเป็น "อ็อบเจกต์เดียวต่อหนึ่งช่วงเวลา" ไม่ใช่แยก node ละค่าแบบที่
         historyLel ทำ เพราะถ้าแยกจะกลายเป็นการเขียนเพิ่มอีก 4-7 ครั้งต่อรอบ
         ซึ่งกินโควตาและเวลาของ task นี้โดยไม่จำเป็น ค่าชุดนี้ถูกอ่านพร้อมกันเสมอ
         จึงควรอยู่ด้วยกัน · ส่วน history/historyLel ยังแยกไว้เหมือนเดิม เพราะมี
         ข้อมูลสะสมมาหลายเดือนในรูปแบบตัวเลขล้วน การเปลี่ยนรูปแบบจะทำให้ของเก่า
         ใช้ไม่ได้ทั้งหมด

         ใช้ชื่อฟิลด์สั้น (t/h/p/r/...) เพราะชื่อถูกส่งซ้ำทุกจุดข้อมูล จุดละ
         2,880 ครั้งต่อวัน ชื่อยาวจึงกลายเป็นค่าใช้จ่ายจริงทั้งด้านโควตาและ
         เวลาโหลดของหน้าเว็บ */
      if (!s.sim) {
        String ev = "{";
        bool first = true;
        auto add = [&](const char *k, float v, int dec) {
          if (isnan(v)) return;               // ไม่มีค่า = ไม่ต้องมีฟิลด์ ประหยัดกว่าเขียน null
          if (!first) ev += ',';
          first = false;
          ev += '"'; ev += k; ev += "\":"; ev += String(v, dec);
        };
        add("t", s.tempC,    1);
        add("h", s.humidity, 1);
        add("p", s.pressure, 1);
        ev += first ? "" : ",";
        ev += "\"r\":"; ev += String(s.rssi);   // RSSI มีค่าเสมอเมื่อออนไลน์
#if MQ_ENABLED
        first = false;
        add("m2", s.mq2Volts, 2);
        add("m4", s.mq4Volts, 2);
        add("m7", s.mq7Volts, 2);
#endif
        ev += "}";

        String ep = "/devices/" DEVICE_HOSTNAME "/historyEnv/" + String(s.epoch);
        int ec2 = put(ep, ev);
        if (ec2 != 200) Serial.printf("[fb  ] env history push failed: %d\n", ec2);
      }

      // ล้างตัวสะสม ช่วงใหม่ต้องเริ่มจากว่าง ไม่ใช่สืบทอดยอดแหลมของช่วงก่อนมา
      // ค้างไว้ ซึ่งจะทำให้เส้นกราฟขึ้นแล้วไม่เคยลงอีกเลย
      accO2Min = accLelMax = NAN;
      accReal  = false;
    }

#if MYSQL_ENABLED
    // ส่งชุดเดียวกันไปเก็บที่ MySQL ด้วย ทำในงาน (task) เดียวกันนี้เพราะที่นี่มี
    // stack 16 KB และถูกปักไว้ที่คอร์ 1 เรียบร้อยแล้ว การสร้าง task ใหม่อีกตัว
    // เพื่อทำ HTTP เหมือนกันจะกิน RAM เพิ่มอีก 16 KB โดยไม่ได้อะไรกลับมา
    //
    // ถ้าเซิร์ฟเวอร์ MySQL ล่ม จะเสียเวลารอ timeout 8 วินาทีในรอบนั้น แต่ไม่
    // กระทบการทำงานของกล่อง เพราะทั้งหมดนี้อยู่นอก loop() อยู่แล้ว และ Firebase
    // ในรอบถัดไปก็ยังส่งได้ตามปกติ
    // ไม่ส่งค่าจำลองเข้า MySQL เลยแม้แต่แถวเดียว ตารางนี้คือแหล่งข้อมูลที่
    // report.php ใช้สร้างตารางสรุปรายวันที่จะถูกก๊อปลงรายงาน ค่าที่คนเลื่อนเอง
    // ปนอยู่ในนั้นแม้แถวเดียวก็ทำให้ค่าเฉลี่ยทั้งวันผิด และไม่มีทางแยกออก
    // ทีหลังเพราะตารางนี้ไม่มีช่องบอกที่มาของแต่ละแถว
    if (online && s.epoch && !s.sim && millis() - lastDb >= MYSQL_INTERVAL_MS) {
      lastDb = millis();
      Reading tmp;
      tmp.o2 = s.o2;             tmp.o2Valid   = s.valid;
      tmp.tempC = s.tempC;       tmp.humidity  = s.humidity;
      tmp.pressure = s.pressure;
      tmp.mq2Volts = s.mq2Volts; tmp.mq2Ratio  = s.mq2Ratio;
      tmp.mq4Volts = s.mq4Volts; tmp.mq4Ratio  = s.mq4Ratio;
      tmp.mq7Volts = s.mq7Volts; tmp.mq7Ratio  = s.mq7Ratio;
      tmp.mq2Ppm = s.mq2Ppm;     tmp.mq4Ppm    = s.mq4Ppm;
      tmp.mq7Ppm = s.mq7Ppm;     tmp.mq4Lel    = NAN;
      tmp.mqWarm = false;
      tmp.lelMv = s.lelMv;       tmp.lelPercent = s.lelPercent;
      dbUploadReading(tmp, s.status, s.epoch, s.rssi, s.uptime);
    }
#endif

    // ทยอยส่งเหตุการณ์ที่ค้างในคิวออกให้หมด แต่ละระเบียนเป็นการ PUT ทั้ง
    // อ็อบเจกต์โดยใช้เวลาเริ่มต้นเป็น key การส่งซ้ำจึงไม่มีผลเสีย ซึ่งเป็นสิ่งที่
    // ทำให้เหตุการณ์ที่กำลังดำเนินอยู่ถูกเขียนซ้ำได้ และการเขียนที่ล้มเหลวถูก
    // ลองใหม่ผ่านเส้นทางเดียวกันนี้ได้
    EventRec e;
    while (online && evDequeue(e)) {
      String body = "{\"status\":\"";  body += e.status;
      body += "\",\"start\":";         body += String(e.start);
      body += ",\"end\":";             body += e.end ? String(e.end) : String("null");
      body += ",\"dur\":";             body += e.end ? String(e.end - e.start) : String("null");
      body += ",\"peak\":";            body += isnan(e.peak) ? String("null") : String(e.peak, 1);
      // ส่งช่องนี้ทุกรายการ ไม่ใช่เฉพาะรายการที่เป็นการจำลอง ด้วยเหตุผลเดียว
      // กับช่อง sim ใน /current คือรายการที่ไม่มีช่องนี้ต้องแปลว่า "บันทึกไว้
      // ก่อนที่ระบบจะรู้จักการจำลอง" ไม่ใช่แปลว่า "ยืนยันแล้วว่าเป็นของจริง"
      body += ",\"sim\":";             body += e.sim ? "true" : "false";
      body += "}";

      int ec = put("/devices/" DEVICE_HOSTNAME "/events/" + String(e.key), body);
      if (ec != 200) {
        // ใส่กลับเข้าคิวแล้วหยุดรอบนี้ไว้ก่อน เพราะบันทึกเหตุการณ์เตือนภัยคือ
        // ส่วนที่สำคัญที่สุดของข้อมูลทั้งหมด การเขียนที่ล้มเหลวจึงถูกนำมาลองใหม่
        // ไม่ใช่ถูกทิ้ง ส่วนกฎการล้นคิวของตัวคิวเองเป็นตัวจำกัดว่าจะสะสมได้แค่ไหน
        Serial.printf("[fb  ] event push failed: %d\n", ec);
        evEnqueue(e);
        break;
      }
      static const char *whyText[] = {"opened", "refreshed", "closed"};
      Serial.printf("[fb  ] event %s %s\n", e.status, whyText[e.why]);
    }

#if CMD_ENABLED
    // อ่านคำสั่งใน task เดียวกับการส่งข้อมูล เพราะที่นี่มี TLS session ที่เปิด
    // ค้างอยู่แล้ว การเปิด task ใหม่เพื่อ HTTPS อีกตัวจะกิน stack เพิ่ม 16 KB
    // โดยไม่ได้อะไรกลับมา (เหตุผลเดียวกับที่ dbupload อยู่ใน task นี้)
    static unsigned long lastCmd = 0;
    if (online && millis() - lastCmd >= CMD_POLL_INTERVAL_MS) {
      lastCmd = millis();
      pollCommands();
    }
#endif

    // รายงานเวลาที่ใช้จริงเป็นระยะ และรายงานทันทีเมื่อรอบหนึ่งกินเวลานานกว่า
    // ช่วงหน่วงที่ตั้งไว้ ซึ่งแปลว่าตั้งไว้เร็วเกินกว่าที่เครือข่ายจะตามทัน
    {
      unsigned long took = millis() - tStart;
      static unsigned long lastReport = 0;
      if (took > FIREBASE_PUSH_INTERVAL_MS) {
        Serial.printf("[fb  ] push cycle took %lu ms - longer than the %lu ms interval\n",
                      took, (unsigned long)FIREBASE_PUSH_INTERVAL_MS);
      } else if (millis() - lastReport >= 60000UL) {
        lastReport = millis();
        Serial.printf("[fb  ] push cycle %lu ms (interval %lu ms)\n",
                      took, (unsigned long)FIREBASE_PUSH_INTERVAL_MS);
      }
    }

    vTaskDelay(pdMS_TO_TICKS(FIREBASE_PUSH_INTERVAL_MS));
  }
}

#if CMD_ENABLED
// ---------- คำสั่งจากแผงแอดมิน ----------
//
// แกะค่าจาก JSON ด้วยมือ ไม่ดึงไลบรารี parser เข้ามา เพราะรูปแบบของ node นี้
// เรากำหนดเองทั้งหมดและมีแค่สามช่อง การเพิ่มไลบรารีเพื่ออ่านสามช่องจะกินแฟลช
// และเพิ่มสิ่งที่ต้องดูแลโดยไม่ได้อะไรกลับมา (หลักเดียวกับที่คุยกับ ADS1115
// ผ่านรีจิสเตอร์โดยตรงแทนการใช้ไลบรารี)
static bool jsonStr(const String &src, const char *key, String &out) {
  String pat = String("\"") + key + "\":\"";
  int i = src.indexOf(pat);
  if (i < 0) return false;
  i += pat.length();
  int j = src.indexOf('"', i);
  if (j < 0) return false;
  out = src.substring(i, j);
  return true;
}

static bool jsonNum(const String &src, const char *key, uint32_t &out) {
  String pat = String("\"") + key + "\":";
  int i = src.indexOf(pat);
  if (i < 0) return false;
  i += pat.length();
  uint32_t v = 0;
  bool any = false;
  while (i < (int)src.length() && isdigit(src[i])) { v = v * 10 + (src[i] - '0'); i++; any = true; }
  if (any) out = v;
  return any;
}

#if SIM_ENABLED
// อ่านตัวเลขทศนิยมที่ติดลบได้ ต่างจาก jsonNum() ที่รับเฉพาะจำนวนเต็มบวก
// เพราะค่าที่สไลเดอร์ส่งมามีทั้งทศนิยม (O2 19.5) และค่าติดลบ (%LEL -0.4 ซึ่งเป็น
// ค่าที่เกิดขึ้นจริงได้เมื่อค่าศูนย์ของบริดจ์เลื่อน จึงต้องจำลองได้ด้วย)
static bool jsonFloat(const String &src, const char *key, float &out) {
  String pat = String("\"") + key + "\":";
  int i = src.indexOf(pat);
  if (i < 0) return false;
  i += pat.length();
  int j = i;
  while (j < (int)src.length() &&
         (isdigit(src[j]) || src[j] == '-' || src[j] == '+' ||
          src[j] == '.'   || src[j] == 'e' || src[j] == 'E')) j++;
  if (j == i) return false;
  out = src.substring(i, j).toFloat();
  return true;
}
#endif

// อ่านคำสั่งแล้วทำตาม คืนค่า true เมื่อมีคำสั่งใหม่ที่ถูกดำเนินการ
//
// ตัวคำสั่งทดสอบใช้เลข id (เวลาที่กดปุ่ม) เป็นตัวแยกว่าเป็นคำสั่งใหม่หรือคำสั่ง
// เดิมที่ยังค้างอยู่ใน node - ถ้าดูแค่เนื้อคำสั่ง กล่องจะยิงข้อความทดสอบซ้ำ
// ทุกๆ ห้าวินาทีไปตลอดกาล
static void pollCommands() {
  static uint32_t lastTestId = 0;
  static uint32_t lastCalId  = 0;
  static uint32_t lastO2CalId = 0;
  static bool     firstPoll  = true;
#if SIM_ENABLED
  static bool     firstPollSim = true;
#endif

  String body;
  // อ่านคำสั่งไม่สำเร็จ = ไม่รู้ว่าตอนนี้หน้าเว็บสั่งอะไรอยู่ ซึ่งไม่ใช่เหตุผล
  // ให้ออกจากโหมดทันที (เน็ตกระตุกรอบเดียวไม่ควรตัดการทดสอบทิ้ง) แต่ก็ไม่ได้
  // ต่ออายุอะไรทั้งสิ้น ตัวจับเวลาใน simApply() เดินต่อไปตามปกติและจะพากล่อง
  // ออกจากโหมดเองถ้าอ่านไม่สำเร็จติดกันจนครบ SIM_TTL_MS
  if (get("/devices/" DEVICE_HOSTNAME "/cmd", body) != 200) return;
  if (body.length() < 3 || body == "null") return;

  String mode;
  if (jsonStr(body, "lineMode", mode)) {
    if      (mode == "one") notifySetLineMode(1);
    else if (mode == "all") notifySetLineMode(2);
    else if (mode == "off") notifySetLineMode(3);   // ปิดการแจ้งเตือน LINE
    else                    notifySetLineMode(0);
  }

  /* ---------- ปิด/เปิดเสียงบัซเซอร์ ----------
     ไม่มี id กำกับเหมือนคำสั่งทดสอบ เพราะเป็นสถานะไม่ใช่เหตุการณ์ - การอ่านค่า
     เดิมซ้ำทุกห้าวินาทีแล้วสั่งค่าเดิมไม่ได้ทำให้เกิดอะไรขึ้น (ตัวเซ็ตเช็คก่อน
     ว่าค่าเปลี่ยนจริงไหม) ส่วนคำสั่งทดสอบถ้าไม่มี id จะถูกยิงซ้ำทุกรอบ */
  String buzz;
  if (jsonStr(body, "buzzer", buzz)) indicatorsSetBuzzerMuted(buzz == "off");

  uint32_t testId = 0;
  String kind;
  if (jsonNum(body, "testId", testId) && jsonStr(body, "testKind", kind)) {
    // การบูตครั้งใหม่ต้องไม่ยิงคำสั่งทดสอบเก่าที่ค้างอยู่ใน node ซ้ำ - จำ id
    // ที่เห็นครั้งแรกไว้เฉยๆ แล้วรอ id ที่ใหม่กว่านั้นจริงๆ
    if (firstPoll) {
      lastTestId = testId;
    } else if (testId != lastTestId) {
      lastTestId = testId;
      Serial.printf("[cmd ] demo alert requested: %s (id %lu)\n",
                    kind.c_str(), (unsigned long)testId);
      notifySendDemo(kind.c_str());
    }
  }

  /* ---------- คำสั่งสอบเทียบ R0 ของ MQ ใหม่ (10 ต.ค. 2569) ----------
     ใช้กลไก id เดียวกับคำสั่งทดสอบข้างบนด้วยเหตุผลเดียวกัน: กล่องที่บูตขึ้นมา
     แล้วทำตามคำสั่งที่ค้างอยู่ใน node ตั้งแต่เมื่อวาน คือกล่องที่สอบเทียบตัวเอง
     ใหม่ในอากาศที่ไม่มีใครยืนยันว่าสะอาด - ซึ่งเป็นความผิดพลาดที่มองไม่เห็น
     เพราะมันไม่ทำให้อะไรพัง แค่ทำให้ตัวเลขผิดไปเงียบๆ ตลอดไป */
  uint32_t calId = 0;
  if (jsonNum(body, "calId", calId)) {
    if (firstPoll) {
      lastCalId = calId;
    } else if (calId != lastCalId) {
      lastCalId = calId;
      Serial.printf("[cmd ] MQ recalibration requested (id %lu)\n", (unsigned long)calId);
      sensorsRecalMq();
    }
  }

  /* ---------- คำสั่งสอบเทียบค่าอ้างอิงอากาศของช่องออกซิเจน (5 ธ.ค. 2569) ----------
     กลไก id เดียวกับสองคำสั่งข้างบน และด้วยเหตุผลเดียวกัน แต่ร้ายแรงกว่าทั้งคู่
     เพราะช่องออกซิเจนเป็นช่องเดียวที่ถูกใช้ตัดสินสถานะความปลอดภัยจริง ๆ -
     กล่องที่บูตขึ้นมาแล้วสอบเทียบตัวเองตามคำสั่งที่ค้างอยู่ใน node ตั้งแต่เมื่อวาน
     คือกล่องที่จำอากาศซึ่งไม่มีใครยืนยันว่าสะอาด ไว้เป็น 20.9 %vol ตลอดไป

     ด่านกันพลาดที่เหลืออยู่ใน sensorsRecalO2() ไม่ใช่ที่นี่ เพราะเป็นเรื่องของ
     สภาพเซนเซอร์ ซึ่งเป็นความรู้ของ sensors.cpp ไม่ใช่ของชั้นสื่อสาร */
  uint32_t o2CalId = 0;
  if (jsonNum(body, "o2CalId", o2CalId)) {
    if (firstPoll) {
      lastO2CalId = o2CalId;
    } else if (o2CalId != lastO2CalId) {
      lastO2CalId = o2CalId;
      Serial.printf("[cmd ] O2 recalibration requested (id %lu)\n", (unsigned long)o2CalId);
      sensorsRecalO2();
    }
  }

#if SIM_ENABLED
  // ---------- คำสั่งป้อนค่าจำลอง ----------
  //
  // หน้าเว็บส่ง simId ใหม่เข้ามาเรื่อยๆ ตราบใดที่แผงยังเปิดอยู่ (ทั้งตอนเลื่อน
  // สไลเดอร์และตอนอยู่เฉยๆ) แต่ละครั้งที่ id เปลี่ยนคือการต่ออายุ dead-man's
  // switch หนึ่งครั้ง กล่องจึงไม่ต้องรู้เลยว่าหน้าเว็บยังเปิดอยู่หรือไม่ -
  // มันรู้แค่ว่า "เงียบไปนานแค่ไหนแล้ว" ซึ่งเป็นสิ่งเดียวที่ตัดสินใจได้อย่าง
  // ปลอดภัยจากฝั่งกล่อง
  //
  // การถอนคำสั่ง (simOn:false) มีผลทันทีโดยไม่ต้องดู id เพราะการ "หยุด" คือ
  // ทิศทางที่ปลอดภัยเสมอ จึงไม่ควรมีเงื่อนไขใดมาขวาง ต่างจากการ "เริ่ม"
  bool simOnCmd = body.indexOf("\"simOn\":true") >= 0;
  if (!simOnCmd) {
    simStop("stopped from admin panel");
  } else {
    uint32_t simId = 0;
    float    so2 = NAN, slel = NAN;
    if (jsonNum(body, "simId", simId) &&
        jsonFloat(body, "simO2", so2) && jsonFloat(body, "simLel", slel)) {
      // ไม่รับคำสั่งเก่าที่ค้างอยู่ใน node ตอนเพิ่งบูต ด้วยเหตุผลเดียวกับ
      // คำสั่งทดสอบข้างบน แต่หนักกว่า: กล่องที่บูตขึ้นมาแล้วเข้าโหมดจำลองเอง
      // จากคำสั่งที่ค้างไว้เมื่อวาน คือกล่องที่ไม่ได้เฝ้าอะไรเลยโดยไม่มีใครรู้
      if (!firstPollSim) simSet(so2, slel, simId);
      else               Serial.println(F("[sim ] ignoring stale command from before boot"));
    }
  }
  firstPollSim = false;
#endif

  firstPoll = false;

  // ตอบกลับว่าอ่านคำสั่งไหนไปแล้ว หน้า dashboard ใช้ยืนยันว่ากล่องได้รับจริง
  // ไม่ใช่แค่เขียนคำสั่งลง Firebase สำเร็จ ซึ่งเป็นคนละเรื่องกัน
  cmdAckId = lastTestId;
}
#endif

void firebaseBegin() {
  if (!firebaseEnabled()) {
    Serial.println(F("[fb  ] disabled - fill in FIREBASE_HOST/FIREBASE_AUTH in secrets.h"));
    return;
  }

  // ไม่ตรวจสอบใบรับรอง การตรึงใบรับรองรากของ Google (cert pinning) จะปลอดภัย
  // กว่า แต่ใบรับรองที่ตรึงไว้จะหมดอายุในวันหนึ่ง แล้วทำให้การส่งข้อมูลตายสนิท
  // ในภาคสนามโดยไม่มีสาเหตุที่มองเห็นได้ ประเด็นนี้ควรทบทวนใหม่ก่อนนำไปติดตั้ง
  // ใช้งานถาวร
  secureClient.setInsecure();

  snprintf(statusMsg, sizeof(statusMsg), "starting");
  Serial.printf("[fb  ] pushing to %s\n", FIREBASE_HOST);

  // ปักไว้ที่คอร์ 1 (คอร์ของแอปพลิเคชัน ใช้ร่วมกับ loop) ไม่ใช่คอร์ 0
  // เพราะคอร์ 0 รันไดรเวอร์ WiFi อยู่ การปัก TLS handshake ที่กินซีพียูหนักไว้
  // ที่นั่นเคยทำให้ interrupt watchdog ของ CPU0 ทำงานจนบอร์ดรีเซ็ตวนซ้ำ
  // FreeRTOS ยังแบ่งเวลาให้ task นี้สลับกับ loop() อยู่ดี loop จึงยังตอบสนองปกติ
  // ส่วน stack ขนาด 16 KB จำเป็นเพราะ handshake ของ mbedTLS ใช้เกิน 8 KB
  xTaskCreatePinnedToCore(pushTask, "firebase", 16384, nullptr, 1, nullptr, 1);
}
