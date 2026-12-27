#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <time.h>
#include "config.h"
#include "secrets.h"
#include "notify.h"

// คิวเก็บการแจ้งเตือนที่รอส่ง
//
// เดิมเก็บได้ทีละหนึ่งรายการ โดยให้เหตุผลว่าถ้าสถานการณ์เปลี่ยนเร็วกว่าที่วิทยุ
// จะส่งทัน สถานะปัจจุบันย่อมสำคัญกว่าสถานะที่มันเพิ่งแทนที่ไป - ซึ่งเป็นเหตุผล
// ที่ถูกต้องตราบใดที่มีอันตรายชนิดเดียว แต่ผิดทันทีเมื่อมีสองชนิด เพราะข้อความ
// ที่มาทีหลังไม่ได้ "แทนที่" ข้อความแรก มันพูดถึงคนละอันตรายกัน
//
// อาการที่พบจากการทดสอบจริง: ตั้งเกณฑ์ให้ทั้งออกซิเจนและก๊าซข้ามเส้นพร้อมกัน
// แล้วมือถือได้รับแค่ "ตรวจพบก๊าซติดไฟ" ข้อความเดียว ไม่มีอะไรบอกเลยว่า
// ออกซิเจนหลุดเกณฑ์ด้วย ทั้งที่ event log บันทึกไว้ครบทั้งสองรายการ
struct PendingAlert {
  char        title[96];
  char        body[320];
  int         priority;
  const char *tags;
};

static PendingAlert pendQ[NOTIFY_QUEUE_LEN];
static uint8_t      pendHead = 0, pendTail = 0;
static portMUX_TYPE pendMux = portMUX_INITIALIZER_UNLOCKED;

static WiFiClientSecure secureClient;
static char statusMsg[72] = "disabled";

#if LINE_ENABLED
/* ---------- บัญชี LINE หลายตัว และการสลับเมื่อโควตาหมด ----------

   บัญชีทางการแบบฟรีจำกัดข้อความไว้เดือนละ 300 ฉบับ **ต่อหนึ่งบัญชี** พอเต็มแล้ว
   LINE ตอบ 429 ทุกครั้งและข้อความหายเงียบ ซึ่งเป็นความล้มเหลวชนิดที่มองไม่เห็น
   จากภายนอก - กล่องยังอ่านค่า ยังบันทึก ยังขึ้นจอครบทุกอย่าง แค่ไม่มีใครได้รับ
   แจ้งเตือน ซึ่งบนเครื่องมือความปลอดภัยคือความล้มเหลวที่แย่ที่สุด

   ตรงนี้เก็บบัญชีไว้หลายตัว พอตัวที่ใช้อยู่ตอบ 429 ก็ทำเครื่องหมายว่าเต็ม
   สลับไปตัวถัดไป แล้ว**ส่งซ้ำทันทีในการเรียกครั้งเดียวกัน** ข้อความจึงไม่หาย
   ไม่ใช่รอให้ข้อความถัดไปมาแล้วค่อยได้บัญชีใหม่

   จำสถานะไว้ใน NVS ด้วยเหตุผลเดียว: ถ้าไม่จำ ทุกครั้งที่บูตจะกลับไปลองบัญชีที่
   เต็มก่อนเสมอ เสียเวลาไป-กลับหนึ่งรอบทุกครั้ง · และล้างสถานะเองเมื่อขึ้นเดือน
   ใหม่ เพราะโควตาของ LINE รีเซ็ตรายเดือน ไม่ใช่รีเซ็ตเมื่อครบ 30 วันนับจากที่เต็ม */
struct LineAccount { const char *token; const char *userId; };

static const LineAccount LINE_ACCT[] = {
  { LINE_CHANNEL_TOKEN,   LINE_TO_USER_ID   },
#ifdef LINE_CHANNEL_TOKEN_2
  { LINE_CHANNEL_TOKEN_2, LINE_TO_USER_ID_2 },
#endif
};
static const uint8_t LINE_ACCT_N = sizeof(LINE_ACCT) / sizeof(LINE_ACCT[0]);

static Preferences linePrefs;
static uint8_t lineActive    = 0;   // บัญชีที่ใช้อยู่ตอนนี้
static uint8_t lineFullMask  = 0;   // บิตที่ตั้ง = บัญชีนั้นโควตาเต็มแล้วในเดือนนี้
static uint8_t lineFullMonth = 0;   // เดือนที่ mask ข้างบนอ้างถึง (1-12, 0 = ยังไม่รู้)

// บัญชีที่กรอก token ไว้จริง - ช่องที่ยังเป็น YOUR_ ถือว่าไม่มีอยู่
static bool lineAcctReady(uint8_t i) {
  return i < LINE_ACCT_N && strncmp(LINE_ACCT[i].token, "YOUR_", 5) != 0;
}
#endif

// แต่ละช่องทางเปิดใช้งานแยกกันได้ กล่องที่กรอกแต่ token ของ LINE จะแจ้งเตือน
// ทาง LINE อย่างเดียว โดยไม่ต้องไปยุ่งกับ OneSignal เลย และกลับกันก็ได้เช่นกัน
static bool pushEnabled() {
  return strncmp(ONESIGNAL_APP_ID,  "YOUR_", 5) != 0 &&
         strncmp(ONESIGNAL_API_KEY, "YOUR_", 5) != 0;
}

// โหมดที่แผงแอดมินสั่งมา 0 = ตามค่าใน secrets.h · 1 = คนเดียว · 2 = ทุกคน
// 3 = ปิดการแจ้งเตือน LINE ทั้งหมด (เพิ่ม 8 ต.ค. 2569)
//
// ประกาศไว้เหนือ lineEnabled() เพราะฟังก์ชันนั้นต้องอ่านค่านี้ - โหมด "ปิด"
// ถูกบังคับที่จุดเดียวตรงนี้ ไม่ใช่ไปไล่ใส่เงื่อนไขตามจุดที่เรียกใช้ทีละจุด
// ซึ่งเป็นวิธีที่จะมีจุดใดจุดหนึ่งหลุดไปเสมอ
static uint8_t lineModeOverride = 0;

static bool lineEnabled() {
  if (lineModeOverride == 3) return false;   // แอดมินสั่งปิดไว้
#if LINE_ENABLED
  for (uint8_t i = 0; i < LINE_ACCT_N; i++) if (lineAcctReady(i)) return true;
  return false;
#else
  return false;
#endif
}

bool notifyEnabled() { return pushEnabled() || lineEnabled(); }
const char *notifyStatus() { return statusMsg; }

#if LINE_ENABLED
static bool lineDirect();   // นิยามอยู่ข้างล่างพร้อมกับตัวส่งของ LINE
#endif

uint8_t notifyLineMode() { return lineModeOverride; }

void notifySetLineMode(uint8_t mode) {
  if (mode > 3 || mode == lineModeOverride) return;
  lineModeOverride = mode;
  Serial.printf("[line] mode set by admin panel -> %s\n",
                mode == 1 ? "one user only" :
                mode == 2 ? "broadcast to everyone" :
                mode == 3 ? "LINE DISABLED" : "default from secrets.h");
}

bool notifyPushOn() { return pushEnabled(); }
bool notifyLineOn() { return lineEnabled(); }

bool notifyLineDirect() {
#if LINE_ENABLED
  return lineEnabled() && lineDirect();
#else
  return false;
#endif
}

// เวลาที่จะติดไปกับข้อความ คืนสตริงว่างเมื่อนาฬิกายังไม่ถูกตั้ง
//
// จงใจไม่พิมพ์อะไรเลยแทนที่จะพิมพ์เวลาที่นับจากตอนบูต เพราะข้อความที่บอกว่า
// "เวลา 01/01 00:04:12" จะถูกอ่านเป็นเวลานาฬิกาจริง แล้วคนจะเข้าใจว่าเหตุเกิด
// ตอนตีสี่ ข้อความที่ไม่มีเวลาบอกน้อยกว่า แต่ไม่มีข้อความไหนที่บอกผิด
static String stampNow() {
  time_t t = time(nullptr);
  if (t < 1600000000) return String();

  struct tm tmv;
  localtime_r(&t, &tmv);
  char buf[24];
  strftime(buf, sizeof(buf), "%d/%m %H:%M:%S", &tmv);
  return String("เวลา ") + buf + " น.";
}

// ระยะเวลาแบบอ่านออกด้วยตาเปล่า ไม่ใช่จำนวนวินาทีดิบ เพราะ "ผิดปกตินาน 4 นาที
// 12 วินาที" บอกความรุนแรงของเหตุการณ์ได้ทันที ในขณะที่ "252 วินาที" ต้องหาร
// ในหัวก่อน และคนที่เพิ่งได้รับสัญญาณเตือนไม่ได้อยู่ในสภาพที่จะมานั่งหาร
static String fmtDuration(uint32_t sec) {
  if (sec < 60)   return String(sec) + " วินาที";
  if (sec < 3600) return String(sec / 60) + " นาที " + String(sec % 60) + " วินาที";
  return String(sec / 3600) + " ชั่วโมง " + String((sec / 60) % 60) + " นาที";
}

// ตัด ".0" ท้ายทิ้ง เพื่อให้เกณฑ์ 20.0 อ่านว่า "20" ตามที่คนเขียนไว้ในเอกสาร
// ความปลอดภัย แต่เกณฑ์ที่ตั้งเป็น 0.3 ตอนทดสอบยังคงทศนิยมไว้ครบ
static String fmtNum(float v) {
  String s(v, 1);
  if (s.endsWith(".0")) s.remove(s.length() - 2);
  return s;
}

// ต่อเวลาเข้าท้ายข้อความแล้วใส่คิว - ทุกข้อความจึงมีเวลากำกับเสมอโดยที่ผู้เรียก
// ไม่ต้องจำ ถ้าปล่อยให้แต่ละจุดที่เรียกเป็นคนใส่เอง จะมีบางจุดที่ลืม และข้อความ
// ที่ไม่มีเวลาปนอยู่กับข้อความที่มีเวลา อ่านแล้วชวนให้เข้าใจว่าอันที่ไม่มีเวลา
// คือเหตุที่ "เพิ่งเกิด"
// ตัดหางที่เป็นอักขระ UTF-8 ไม่ครบตัวออกจากสตริงที่เพิ่งถูกตัดตามความยาวบัฟเฟอร์
//
// strncpy ตัดที่ขอบ "ไบต์" ไม่ใช่ขอบ "อักขระ" ตัวอักษรไทยหนึ่งตัวกิน 3 ไบต์
// พอถูกตัดกลางตัว ไบต์ที่ค้างอยู่กลายเป็นลำดับ UTF-8 ที่ไม่ถูกต้อง และ LINE
// ปฏิเสธทั้งข้อความด้วย 400 โดยบอกแค่หมายเลขคอลัมน์ ไม่บอกว่าผิดเพราะอะไร
// ซึ่งไล่หาสาเหตุแทบไม่ได้ถ้าไม่รู้ว่าต้องมองตรงไหน (เจอของจริงมาแล้ว 18 ส.ค. 2569)
static void trimUtf8(char *str) {
  size_t n = strlen(str);
  while (n > 0) {
    unsigned char last = (unsigned char)str[n - 1];
    if ((last & 0x80) == 0) break;              // ตัวสุดท้ายเป็น ASCII ครบตัวแน่นอน
    size_t start = n - 1;                        // ถอยไปหาไบต์นำของอักขระตัวสุดท้าย
    while (start > 0 && ((unsigned char)str[start] & 0xC0) == 0x80) start--;
    unsigned char lead = (unsigned char)str[start];
    size_t need = ((lead & 0xE0) == 0xC0) ? 2 :
                  ((lead & 0xF0) == 0xE0) ? 3 :
                  ((lead & 0xF8) == 0xF0) ? 4 : 1;
    if (start + need <= n) break;                // อักขระตัวสุดท้ายครบแล้ว
    str[start] = '\0';                          // ไม่ครบ - ตัดทิ้งทั้งตัว
    n = start;
  }
}

static void queueAlert(const char *title, const String &body, int priority, const char *tags) {
  String full = body;
  String ts   = stampNow();
  if (ts.length()) { full += '\n'; full += ts; }

  // ติดป้ายให้ข้อความที่เกิดจากค่าที่คนป้อนเอง ไม่ใช่ค่าที่วัดได้
  //
  // ทำที่นี่จุดเดียวโดยเจตนา ไม่ไปไล่ใส่ตามจุดที่เรียก เพราะ "จุดที่ลืมใส่"
  // ในเรื่องนี้ไม่ได้แปลว่าข้อความหน้าตาไม่สวย แต่แปลว่ามีข้อความทดสอบหลุด
  // เข้าห้องแชทโดยแยกจากเหตุจริงไม่ออก - ทุกเส้นทางที่ส่งอะไรออกจากกล่องได้
  // ผ่านฟังก์ชันนี้ทั้งหมด การใส่ที่คอขวดเดียวจึงเป็นการรับประกัน ไม่ใช่ความตั้งใจ
  //
  // ใช้ป้าย [ทดสอบ] คำเดียวกับข้อความทดสอบจากปุ่มในแผงแอดมิน เพื่อให้คนที่
  // เห็นในห้องแชทเรียนรู้ป้ายเดียว ไม่ใช่สองป้ายที่ต้องแยกความหมายกันเอง
  String tagged;
  if (simActive()) {
    tagged  = "[ทดสอบ] ";
    tagged += title;
    title   = tagged.c_str();
  }

  // ประกอบสตริงให้เสร็จก่อนเข้า critical section เพราะคลาส String จองหน่วยความจำ
  // ระหว่างทาง และการจองหน่วยความจำขณะที่ interrupt ถูกปิดอยู่คือทางลัดไปสู่
  // การค้างแบบหาสาเหตุไม่เจอ
  portENTER_CRITICAL(&pendMux);
  uint8_t next = (pendHead + 1) % NOTIFY_QUEUE_LEN;
  // คิวเต็มให้ทิ้งตัวเก่าสุด ด้วยเหตุผลเดียวกับคิวเหตุการณ์ใน firebase.cpp
  if (next == pendTail) pendTail = (pendTail + 1) % NOTIFY_QUEUE_LEN;
  strncpy(pendQ[pendHead].title, title, sizeof(pendQ[0].title) - 1);
  pendQ[pendHead].title[sizeof(pendQ[0].title) - 1] = '\0';
  trimUtf8(pendQ[pendHead].title);
  strncpy(pendQ[pendHead].body, full.c_str(), sizeof(pendQ[0].body) - 1);
  pendQ[pendHead].body[sizeof(pendQ[0].body) - 1] = '\0';
  trimUtf8(pendQ[pendHead].body);
  pendQ[pendHead].priority = priority;
  pendQ[pendHead].tags     = tags;
  pendHead = next;
  portEXIT_CRITICAL(&pendMux);
}

static bool dequeueAlert(PendingAlert &out) {
  bool got = false;
  portENTER_CRITICAL(&pendMux);
  if (pendTail != pendHead) {
    out = pendQ[pendTail];
    pendTail = (pendTail + 1) % NOTIFY_QUEUE_LEN;
    got = true;
  }
  portEXIT_CRITICAL(&pendMux);
  return got;
}

// แปลงอักขระไม่กี่ตัวที่จะทำให้โครงสร้าง JSON พัง ข้อความภาษาไทยไม่ต้องแปลง
// เพราะเดินทางเป็น UTF-8 ดิบภายใน JSON ได้เลย ซึ่งเป็นเหตุผลที่ข้อความแจ้งเตือน
// ถูกวางไว้ใน body ไม่ใช่ใน header เพราะ HTTP header รองรับแต่ ASCII หัวข้อ
// ภาษาไทยที่ใส่ใน header จะไปถึงปลายทางแบบเพี้ยน
static String jsonEscape(const char *s) {
  String out;
  for (const char *p = s; *p; p++) {
    if (*p == '"' || *p == '\\') { out += '\\'; out += *p; }
    else if (*p == '\n')         { out += "\\n"; }
    else                          { out += *p; }
  }
  return out;
}

static bool sendOneSignal(const char *title, const char *body, int priority, const char *tags) {
  HTTPClient http;
  if (!http.begin(secureClient, "https://" ONESIGNAL_HOST "/notifications")) return false;
  http.setTimeout(10000);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", "Key " ONESIGNAL_API_KEY);

  // คำว่า "priority" ตรงนี้คือระดับความเร่งด่วนในการส่งของ Android
  // (10 = ส่งทันทีแม้เครื่องอยู่ในโหมด doze) ไม่ใช่ระดับความรุนแรงที่แสดงให้
  // ผู้ใช้เห็น การแจ้งเตือนภัยต้องทะลุระบบประหยัดแบตเตอรี่ให้ได้ จึงส่งที่ 10 เสมอ
  String payload = "{\"app_id\":\"" ONESIGNAL_APP_ID "\"";
  payload += ",\"target_channel\":\"push\"";
  payload += ",\"included_segments\":[\"" ONESIGNAL_SEGMENT "\"]";
  payload += ",\"headings\":{\"en\":\"" + jsonEscape(title) + "\"}";
  payload += ",\"contents\":{\"en\":\"" + jsonEscape(body) + "\"}";
  payload += ",\"url\":\"" ONESIGNAL_LAUNCH_URL "\"";
  payload += ",\"priority\":" + String(priority >= 5 ? 10 : 5);
  payload += "}";

  int code = http.POST(payload);
  String resp = http.getString();
  http.end();

  if (code == 200) {
    // การได้รหัส 200 พร้อมกับคำว่า "errors" ในคำตอบ ยังหมายความว่าไม่มีอะไร
    // ถูกส่งถึงใครเลย สาเหตุที่พบบ่อยที่สุดคือยังไม่มีมือถือเครื่องไหนสมัครรับ
    // การแจ้งเตือน ซึ่งควรพูดออกมาให้ชัด ดีกว่าบันทึกว่าสำเร็จอย่างเงียบๆ
    if (resp.indexOf("\"errors\"") >= 0) {
      snprintf(statusMsg, sizeof(statusMsg), "accepted but not delivered");
      Serial.printf("[push] no recipients: %s\n", resp.c_str());
      return true;
    }
    snprintf(statusMsg, sizeof(statusMsg), "ok");
    return true;
  }

  snprintf(statusMsg, sizeof(statusMsg), "send failed (HTTP %d)", code);
  Serial.printf("[push] send failed: %d %s\n", code, resp.c_str());
  return false;
}

#if LINE_ENABLED
// ส่งข้อความเข้า LINE ผ่าน Messaging API ของบัญชีทางการ
//
// หัวข้อกับเนื้อความถูกรวมเป็นข้อความเดียวคั่นด้วยการขึ้นบรรทัดใหม่ เพราะ LINE
// ไม่มีแนวคิดเรื่อง "หัวข้อ" แบบการแจ้งเตือนของระบบปฏิบัติการ มันมีแต่ข้อความ
// ล้วนๆ การวางหัวข้อไว้บรรทัดแรกทำให้อ่านในรายการแชทแล้วเห็นใจความทันทีโดยไม่ต้องเปิด
//
// ข้อความภาษาไทยเดินทางเป็น UTF-8 ดิบภายใน JSON ได้เลย ด้วยเหตุผลเดียวกับที่
// อธิบายไว้ข้างบน คือมันอยู่ใน body ไม่ใช่ใน HTTP header
// การส่งหาคนเดียวต้องมี user ID เสมอ ถ้าแผงแอดมินสั่งโหมดนี้มาโดยที่ไม่ได้กรอก
// LINE_TO_USER_ID ไว้ ก็ทำไม่ได้จริง จึงถอยไป broadcast แทนที่จะเงียบหายไปเฉยๆ
static bool lineDirect() {
  bool haveUser = strlen(LINE_ACCT[lineActive].userId) > 0;
  if (lineModeOverride == 1) return haveUser;
  if (lineModeOverride == 2) return false;
  return haveUser;
}

// ส่งผ่านบัญชีที่ระบุหนึ่งครั้ง คืนรหัส HTTP ตามจริง (-1 = ต่อไม่ติด)
// แยกออกมาจากตัวตัดสินใจ เพื่อให้ตรรกะการสลับบัญชีอ่านได้โดยไม่ปนกับการประกอบ
// คำขอ และเพื่อให้เรียกซ้ำกับอีกบัญชีได้โดยไม่ต้องเขียนอะไรซ้ำ
static int sendLineVia(uint8_t idx, const char *title, const char *body) {
  const LineAccount &acct = LINE_ACCT[idx];
  // ปลายทางขึ้นกับว่าบัญชีนี้มี user ID ไหม ไม่ใช่ของบัญชีแรกเสมอไป
  bool direct = (lineModeOverride == 2) ? false : (strlen(acct.userId) > 0);

  HTTPClient http;
  // ปลายทางต่างกันคนละเส้นระหว่างส่งหาคนเดียวกับส่งหาทุกคน ไม่ใช่แค่พารามิเตอร์
  // ที่ต่างกัน จึงเลือกที่ URL ตั้งแต่ต้น
  String url = String("https://") + LINE_HOST + (direct ? LINE_ENDPOINT_PUSH : LINE_ENDPOINT);
  if (!http.begin(secureClient, url)) return -1;
  http.setTimeout(10000);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", String("Bearer ") + acct.token);

  String payload = "{";
  if (direct) { payload += "\"to\":\""; payload += acct.userId; payload += "\","; }
  payload += "\"messages\":[{\"type\":\"text\",\"text\":\"";
  payload += jsonEscape(title);
  payload += "\\n";
  payload += jsonEscape(body);
  payload += "\"}]}";

  int code = http.POST(payload);
  String resp = http.getString();
  http.end();

  if (code != 200) {
    // แยกสาเหตุที่พบบ่อยออกมาบอกให้ชัด เพราะทั้งสามกรณีนี้แก้คนละวิธีกันสิ้นเชิง
    // และการเห็นแค่ตัวเลข 401 หรือ 429 ไม่ได้ช่วยให้รู้ว่าต้องไปทำอะไรต่อ
    const char *why = (code == 401) ? "token ผิดหรือถูกเพิกถอน"
                    : (code == 403) ? "แผนของบัญชีนี้ส่ง broadcast ไม่ได้"
                    : (code == 429) ? "โควตาข้อความต่อเดือนหมดแล้ว"
                                    : "";
    Serial.printf("[line] acct %u send failed: %d %s %s\n",
                  (unsigned)(idx + 1), code, why, resp.c_str());
    // พิมพ์คำขอที่ส่งไปด้วยเมื่อพลาด เพราะ 400 ของ LINE บอกแค่ตำแหน่งคอลัมน์
    // ซึ่งไล่หาสาเหตุไม่ได้เลยถ้าไม่เห็นตัวคำขอจริง · ไม่มีความลับอยู่ในนี้
    // token อยู่ใน header ไม่ได้อยู่ใน body
    if (code == 400) Serial.printf("[line] payload (%u bytes): %s\n",
                                   (unsigned)payload.length(), payload.c_str());
  }
  return code;
}

static void lineSaveState() {
  linePrefs.putUChar("act",  lineActive);
  linePrefs.putUChar("full", lineFullMask);
  linePrefs.putUChar("mon",  lineFullMonth);
}

// เดือนปัจจุบันตามนาฬิกาของกล่อง คืน 0 เมื่อนาฬิกายังไม่ถูกตั้ง ซึ่งกรณีนั้น
// จะไม่แตะสถานะโควตาเลย ดีกว่าล้างมันทิ้งเพราะเข้าใจผิดว่าขึ้นเดือนใหม่
static uint8_t lineNowMonth() {
  time_t t = time(nullptr);
  if (t < 1600000000) return 0;
  struct tm tmv;
  localtime_r(&t, &tmv);
  return (uint8_t)(tmv.tm_mon + 1);
}

// เลือกบัญชีถัดไปที่ยังใช้ได้และยังไม่เต็ม คืน LINE_ACCT_N เมื่อไม่เหลือแล้ว
static uint8_t lineNextUsable(uint8_t from) {
  for (uint8_t k = 1; k <= LINE_ACCT_N; k++) {
    uint8_t c = (uint8_t)((from + k) % LINE_ACCT_N);
    if (lineAcctReady(c) && !(lineFullMask & (1u << c))) return c;
  }
  return LINE_ACCT_N;
}

static bool sendLine(const char *title, const char *body) {
  // ขึ้นเดือนใหม่ = โควตาของทุกบัญชีรีเซ็ตพร้อมกัน กลับไปเริ่มที่บัญชีแรกเสมอ
  uint8_t m = lineNowMonth();
  if (m && m != lineFullMonth) {
    if (lineFullMask) Serial.println(F("[line] เดือนใหม่ - ล้างสถานะโควตาเต็มของทุกบัญชี"));
    lineFullMonth = m;
    lineFullMask  = 0;
    lineActive    = lineAcctReady(0) ? 0 : lineNextUsable(0);
    if (lineActive >= LINE_ACCT_N) return false;
    lineSaveState();
  }

  // บัญชีที่ใช้อยู่ถูกทำเครื่องหมายว่าเต็มไว้ตั้งแต่ก่อนหน้านี้ ให้ย้ายก่อน
  // โดยไม่ต้องยิงคำขอทิ้งเปล่าๆ ให้รู้ผลเดิมซ้ำอีกรอบ
  if (!lineAcctReady(lineActive) || (lineFullMask & (1u << lineActive))) {
    uint8_t c = lineNextUsable(lineActive);
    if (c >= LINE_ACCT_N) return false;
    lineActive = c;
    lineSaveState();
  }

  for (uint8_t attempt = 0; attempt < LINE_ACCT_N; attempt++) {
    int code = sendLineVia(lineActive, title, body);
    if (code == 200) return true;
    // ปัญหาที่ไม่ใช่เรื่องโควตา (token ผิด เน็ตหลุด) สลับบัญชีไปก็ไม่ได้ช่วยอะไร
    if (code != 429) return false;

    lineFullMask |= (uint8_t)(1u << lineActive);
    uint8_t next = lineNextUsable(lineActive);
    if (next >= LINE_ACCT_N) {
      Serial.println(F("[line] ทุกบัญชีโควตาเต็มหมดแล้ว - ข้อความนี้ส่งทาง LINE ไม่ได้"));
      lineSaveState();
      return false;
    }
    Serial.printf("[line] โควตาบัญชี %u เต็ม สลับไปบัญชี %u แล้วส่งซ้ำ\n",
                  (unsigned)(lineActive + 1), (unsigned)(next + 1));
    lineActive = next;
    lineSaveState();
  }
  return false;
}
#endif

// ส่งออกทุกช่องทางที่เปิดใช้งานอยู่ ถือว่าสำเร็จถ้ามีช่องทางใดช่องทางหนึ่งส่งได้
// เพราะจุดประสงค์คือ "ข่าวถึงคน" ไม่ใช่ "ทุกเส้นทางต้องทำงานครบ" - กล่องที่
// OneSignal ล่มแต่ LINE ยังส่งได้ ยังทำหน้าที่ของมันสำเร็จอยู่
static bool sendAlert(const char *title, const char *body, int priority, const char *tags) {
  bool ok = false;

  if (pushEnabled()) ok |= sendOneSignal(title, body, priority, tags);

#if LINE_ENABLED
  // ตัวกรองอยู่ตรงนี้ ไม่ได้อยู่ตอนเข้าคิว เพื่อให้ข้อความเดียวกันไปถึง OneSignal
  // ครบทุกข้อความเสมอ ส่วน LINE รับเฉพาะที่ผ่านเกณฑ์ - โควตาที่จำกัดเป็นข้อจำกัด
  // ของช่องทางนั้น ไม่ใช่ของระบบแจ้งเตือนทั้งระบบ
  if (lineEnabled() && priority >= LINE_MIN_PRIORITY) {
    bool lineOk = sendLine(title, body);
    ok |= lineOk;
    // คัดลอกสถานะเดิมออกมาก่อน เพราะการอ่านและเขียนบัฟเฟอร์เดียวกันใน snprintf
    // เป็นพฤติกรรมที่ไม่นิยาม (undefined behaviour) ไม่ใช่แค่เรื่องสไตล์
    char prev[48];
    snprintf(prev, sizeof(prev), "%s", pushEnabled() ? statusMsg : "push off");
    snprintf(statusMsg, sizeof(statusMsg), "%s · line%u %s",
             prev, (unsigned)(lineActive + 1), lineOk ? "ok" : "failed");
  }
#endif

  return ok;
}

#if HEALTHCHECK_ENABLED
// สวิตช์คนตาย (dead-man's switch) กล่องรายงานการตายของตัวเองไม่ได้ เพราะบอร์ด
// ที่แครชหรือถูกถอดปลั๊กจะไม่ส่งอะไรออกมาเลย จึงต้องให้บริการภายนอกคอยเฝ้า
// "ความเงียบ" แทน โดย healthchecks.io จะแจ้งเตือนเมื่อสัญญาณเหล่านี้หยุดส่งมา
static void pingHealthcheck() {
  HTTPClient http;
  if (!http.begin(secureClient, HEALTHCHECK_URL)) return;
  http.setTimeout(6000);
  int code = http.GET();
  http.end();
  if (code != 200) Serial.printf("[push] healthcheck ping failed: %d\n", code);
}
#endif

static void notifyTask(void *) {
#if NOTIFY_STARTUP_MESSAGE
  bool startupSent = false;
#endif
#if HEALTHCHECK_ENABLED
  unsigned long lastPing = 0;
#endif

  for (;;) {
    if (!notifyEnabled() || WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }

#if NOTIFY_STARTUP_MESSAGE
    // ประกาศหนึ่งครั้งต่อการบูตหนึ่งรอบ ทำหน้าที่เป็นหลักฐานว่าเส้นทางการแจ้ง
    // เตือนทั้งเส้นใช้งานได้จริงไปในตัว มิฉะนั้นเส้นทางนี้จะถูกทดสอบก็ต่อเมื่อ
    // เกิดเหตุจริงเท่านั้น ซึ่งเป็นจังหวะที่แย่ที่สุดที่จะมารู้ว่าตั้งค่าผิด
    if (!startupSent) {
      startupSent = sendAlert("เครื่องเริ่มทำงาน", "Confined Space Monitor พร้อมใช้งาน", 2, "white_check_mark");
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
#endif

    // ระบายคิวให้หมดในรอบเดียว ไม่ใช่ส่งทีละหนึ่งแล้วรอรอบถัดไป เพราะข้อความ
    // ที่อยู่ในคิวพร้อมกันคืออันตรายที่เกิดขึ้นพร้อมกัน การทยอยส่งจะทำให้
    // ข้อความที่สองมาถึงช้ากว่าข้อความแรกโดยไม่มีเหตุผล
    PendingAlert a;
    while (dequeueAlert(a)) {
      sendAlert(a.title, a.body, a.priority, a.tags);
    }

#if HEALTHCHECK_ENABLED
    if (millis() - lastPing > HEALTHCHECK_INTERVAL_MS) {
      lastPing = millis();
      pingHealthcheck();
    }
#endif

    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

void notifyUpdate(const Reading &r, AlarmState alarm, GasState gas) {
  if (!notifyEnabled()) return;

  // เริ่มต้นที่สถานะปกติ ไม่ใช่ "สถานะแรกที่เจอ" การยึดค่าที่อ่านได้ครั้งแรก
  // เป็นค่าตั้งต้น จะทำให้กล่องที่ถูกเปิดขึ้นมาในบรรยากาศที่อันตรายอยู่แล้ว
  // มองว่าอันตรายนั้นคือภาวะปกติ และไม่ส่งสัญญาณเตือนเลย ซึ่งเป็นสถานการณ์
  // เดียวกันกับที่อุปกรณ์นี้ถูกสร้างขึ้นมาเพื่อตรวจจับพอดี
  static AlarmState lastAlarm = ALARM_OK;
  static GasState   lastGas   = GAS_OK;

  // เวลาที่เข้าสู่สถานะผิดปกติ เก็บเป็น millis() ไม่ใช่ epoch เพราะต้องการแค่
  // ผลต่าง และ millis() เดินตั้งแต่วินาทีแรกที่บูต ไม่ต้องรอให้นาฬิกาถูกตั้งก่อน
  // ข้อความบอกระยะเวลาจึงถูกต้องเสมอ แม้เครือข่ายจะไม่ยอมให้เวลามาเลย
  static unsigned long alarmSince = 0;
  static unsigned long gasSince   = 0;

  // ยังคงข้ามช่วงอุ่นเครื่องไว้ เพราะทั้งเซลล์ออกซิเจนและฮีตเตอร์ของ MQ ให้ค่า
  // ที่ไม่มีความหมายจนกว่าจะถึงอุณหภูมิทำงาน การแจ้งเตือนจากค่าเหล่านั้นจะทำให้
  // มีสัญญาณเตือนทุกครั้งที่เปิดเครื่อง
  if (alarm == ALARM_WARMUP) return;

  if (alarm != lastAlarm) {
    String o2 = String(r.o2, 1);
    switch (alarm) {
      case ALARM_O2_LOW:
        alarmSince = millis();
        queueAlert("ออกซิเจนต่ำ!",
                   "O2 " + o2 + " %vol - ต่ำกว่า " + fmtNum(O2_MIN_SAFE) + " ห้ามเข้าพื้นที่",
                   5, "rotating_light");
        break;
      case ALARM_O2_HIGH:
        alarmSince = millis();
        queueAlert("ออกซิเจนสูง!",
                   "O2 " + o2 + " %vol - สูงกว่า " + fmtNum(O2_MAX_SAFE) + " ห้ามเข้าพื้นที่",
                   5, "rotating_light");
        break;
      case ALARM_SENSOR_FAULT:
        alarmSince = millis();
        queueAlert("เซนเซอร์ผิดปกติ", "อ่านค่าออกซิเจนไม่ได้ - ตรวจสอบกล่อง", 4, "warning");
        break;
      case ALARM_PROBE_EXHAUSTED:
        alarmSince = millis();
        queueAlert("หัววัดหมดอายุ", "ค่าที่อ่านได้เชื่อถือไม่ได้ - ต้องเปลี่ยนหัววัด", 4, "warning");
        break;
      case ALARM_OK: {
        // บอกด้วยว่าผิดปกติอยู่นานเท่าไร เพราะ "กลับสู่ปกติแล้ว" เพียงลำพัง
        // ไม่ได้บอกว่าเหตุนั้นกินเวลา 8 วินาทีหรือ 40 นาที ซึ่งเป็นคนละเรื่อง
        // กันสิ้นเชิงเวลาต้องรายงานว่าเกิดอะไรขึ้นระหว่างที่ไม่มีใครดูอยู่
        String body = "O2 " + o2 + " %vol";
        if (alarmSince) body += "\nผิดปกตินาน " + fmtDuration((millis() - alarmSince) / 1000UL);
        queueAlert("กลับสู่ภาวะปกติ", body, 2, "white_check_mark");
        alarmSince = 0;
        break;
      }
      default:
        break;
    }
    lastAlarm = alarm;
  }

  // ก๊าซติดไฟถูกแจ้งแยกจากออกซิเจน เพราะเป็นอันตรายคนละชนิดที่เกิดพร้อมกันได้
  // และการแจ้งเตือนสองข้อความคือสิ่งที่ถูกต้องเมื่อมีสองอันตราย ไม่ใช่ข้อความ
  // เดียวที่พูดถึงอันใดอันหนึ่ง (เหตุผลเต็มอยู่ที่ enum GasState ใน sensors.h)
  //
  // ตัวสถานะถูกตัดสินมาแล้วที่ evaluateGas() พร้อมกลไก hysteresis และการหน่วง
  // เวลาชุดเดียวกับของออกซิเจน โค้ดตรงนี้จึงเหลือหน้าที่เดียวคือเขียนข้อความ
  // ซึ่งแปลว่าสิ่งที่จอแสดง สิ่งที่บันทึกเป็นเหตุการณ์ และสิ่งที่ส่งเข้ามือถือ
  // มาจากการตัดสินครั้งเดียวกันเสมอ ไม่มีทางขัดกันเองได้
  if (gas != lastGas) {
    if (gas == GAS_WARN || gas == GAS_ALARM) {
      // บอกระดับที่วัดได้ ไม่ได้บอกว่าต้องทำอะไร เพราะกล่องนี้ไม่ได้รับการ
      // รับรองให้อนุญาตหรือห้ามการเข้าพื้นที่ คำสั่งที่ออกจากมันจึงจะเป็นการ
      // อ้างอำนาจที่มันไม่มี
      String body;
      if (!isnan(r.lelPercent)) {
        // ทศนิยมหนึ่งตำแหน่ง ไม่ใช่ปัดเป็นจำนวนเต็ม ด้วยเหตุผลเดียวกับที่หน้าจอ
        // OLED ทำ - การปัดทำให้ค่า 0.4 %LEL กลายเป็น "0 %LEL" ข้างข้อความที่บอกว่า
        // เกินเกณฑ์ ซึ่งอ่านแล้วเหมือนกล่องเสีย และเกณฑ์ก็ดึงมาจากค่าที่ตั้งไว้จริง
        // ไม่ใช่เขียนตัวเลขทับไว้ในข้อความ ซึ่งจะโกหกทันทีที่มีคนแก้เกณฑ์
        //
        // ข้อความเดียว ไม่แยกสองระดับอีกต่อไป (แก้ 10 ต.ค. 2569) - เกณฑ์ %LEL
        // เหลือชั้นเดียวแล้ว และเส้นทางที่อ่าน lelPercent ได้จะขึ้นได้แค่
        // GAS_ALARM เท่านั้น ส่วน GAS_WARN เหลือไว้ให้ MQ-2 ซึ่งไปเข้าสองกิ่ง
        // ข้างล่างนี้ ไม่ผ่านกิ่งนี้
        body = String(r.lelPercent, 1) + " %LEL";
        body += " - เกินเกณฑ์อันตราย " + fmtNum(LEL_ALARM_PERCENT) + " %LEL";
      } else if (!isnan(r.mq2Ratio)) {
        // ค่า Rs จะ "ลดลง" เมื่อก๊าซเพิ่มขึ้น อัตราส่วนที่ "ต่ำ" จึงเป็นทิศทางที่อันตราย
        body = String("MQ-2 Rs/R0 ") + String(r.mq2Ratio, 2) + " - ต่ำผิดปกติ";
      } else {
        body = String("MQ-2 ") + String(r.mq2Volts, 2) + " V - สูงผิดปกติ";
      }
      // ไม่รีเซ็ตเวลาเริ่มเมื่อยกระดับจากเตือนเป็นอันตราย เพราะเป็นเหตุการณ์
      // เดียวกันที่แย่ลง ไม่ใช่เหตุการณ์ใหม่ - ระยะเวลาต้องนับตั้งแต่ก๊าซเริ่ม
      // เกินเกณฑ์ครั้งแรก ตรงกับที่ event log บันทึกไว้
      if (lastGas != GAS_WARN && lastGas != GAS_ALARM) gasSince = millis();
      queueAlert("ตรวจพบก๊าซติดไฟ!", body, 5, "fire");

    } else if (gas == GAS_UNRELIABLE) {
      // แจ้งทุกครั้งที่เข้าสถานะนี้ ไม่ว่ามาจากปกติหรือมาจากสถานะเตือน เพราะ
      // "เครื่องตรวจก๊าซไม่ได้แล้ว" เป็นข่าวที่ต้องรู้พอๆ กับ "ตรวจพบก๊าซ"
      // และห้ามใช้ข้อความ "กลับสู่ระดับปกติ" เด็ดขาด เพราะไม่ได้กลับสู่ปกติ
      queueAlert("ค่าก๊าซเชื่อถือไม่ได้!",
                 "ออกซิเจนต่ำเกินกว่าที่เซนเซอร์จะเผาก๊าซได้"
                 "\nห้ามอ่านค่า %LEL ว่าไม่มีก๊าซ",
                 5, "warning");
      gasSince = 0;

    } else if (lastGas == GAS_UNRELIABLE) {
      // ออกจากสถานะเชื่อถือไม่ได้ แปลว่าออกซิเจนกลับมาพอให้เซนเซอร์ทำงาน
      // ไม่ใช่ "ก๊าซลดลง" - ใช้ข้อความคนละชุดกัน เพราะสองเรื่องนี้ไม่เหมือนกัน
      String body = "ออกซิเจนกลับมาพอให้เซนเซอร์ทำงานแล้ว";
      if (!isnan(r.lelPercent)) body += "\nอ่านได้ " + String(r.lelPercent, 1) + " %LEL";
      queueAlert("ค่าก๊าซเชื่อถือได้อีกครั้ง", body, 2, "white_check_mark");

    } else if (lastGas == GAS_WARN || lastGas == GAS_ALARM) {
      // ส่งข้อความ "จบแล้ว" เฉพาะตอนที่เพิ่งออกมาจากสถานะเตือนจริงๆ การเปลี่ยน
      // จาก GAS_UNKNOWN เป็น GAS_OK ตอนเซนเซอร์เพิ่งอุ่นเสร็จ ไม่ใช่ข่าวดี
      // มันคือการเริ่มต้นทำงานตามปกติ ซึ่งไม่มีใครอยากได้เป็นการแจ้งเตือน
      String body = (gas == GAS_UNKNOWN) ? "เซนเซอร์ก๊าซหยุดให้ค่า - ตรวจสอบกล่อง"
                                         : "ต่ำกว่าเกณฑ์เตือนแล้ว";
      if (!isnan(r.lelPercent)) body += " (" + String(r.lelPercent, 1) + " %LEL)";
      if (gasSince) body += "\nเกินเกณฑ์นาน " + fmtDuration((millis() - gasSince) / 1000UL);
      queueAlert("ก๊าซกลับสู่ระดับปกติ", body, 2, "white_check_mark");
      gasSince = 0;
    }
    lastGas = gas;
  }
}

// ข้อความทดสอบที่สั่งจากแผงแอดมิน
//
// ทุกข้อความติดป้าย [ทดสอบ] ไว้ที่หัวข้อเสมอ ป้ายนี้คือสิ่งเดียวที่แยกข้อความ
// ทดสอบออกจากเหตุจริง เมื่อมันไปอยู่ในห้องแชทปนกับข้อความอื่น หรือถูกถ่าย
// หน้าจอไปใช้ที่อื่น - เครื่องมือความปลอดภัยที่สร้างหลักฐานปลอมได้โดยแยกไม่ออก
// คือเครื่องมือที่เชื่อไม่ได้ ห้ามถอดป้ายนี้ออกไม่ว่ากรณีใด
//
// ตัวเลขในข้อความเป็นค่าสมมติที่เขียนไว้ตายตัว ไม่ได้ดึงค่าจริงจากเซนเซอร์มาใส่
// เพราะถ้าใช้ค่าจริง ข้อความทดสอบกับข้อความจริงจะเหลือความต่างแค่ป้ายอย่างเดียว
void notifySendDemo(const char *kind) {
  if (!notifyEnabled() || !kind) return;

  if (!strcmp(kind, "ping")) {
    queueAlert("[ทดสอบ] ระบบแจ้งเตือน",
               "ข้อความนี้ส่งจากแผงแอดมิน เพื่อยืนยันว่าเส้นทางแจ้งเตือนใช้งานได้",
               4, "white_check_mark");

  } else if (!strcmp(kind, "o2low")) {
    queueAlert("[ทดสอบ] ออกซิเจนต่ำ!",
               "O2 17.2 %vol - ต่ำกว่า " + fmtNum(O2_MIN_SAFE) + " ห้ามเข้าพื้นที่",
               5, "rotating_light");

  } else if (!strcmp(kind, "o2high")) {
    queueAlert("[ทดสอบ] ออกซิเจนสูง!",
               "O2 24.8 %vol - สูงกว่า " + fmtNum(O2_MAX_SAFE) + " ห้ามเข้าพื้นที่",
               5, "rotating_light");

  } else if (!strcmp(kind, "gashigh")) {
    queueAlert("[ทดสอบ] ตรวจพบก๊าซติดไฟ!",
               "24.3 %LEL - เกินเกณฑ์อันตราย " + fmtNum(LEL_ALARM_PERCENT) + " %LEL",
               5, "fire");

  } else if (!strcmp(kind, "gasbad")) {
    queueAlert("[ทดสอบ] ค่าก๊าซเชื่อถือไม่ได้!",
               "ออกซิเจนต่ำเกินกว่าที่เซนเซอร์จะเผาก๊าซได้"
               "\nห้ามอ่านค่า %LEL ว่าไม่มีก๊าซ",
               5, "warning");

  // ---------- ข้อความ "จบเหตุ" สามแบบ ต้องแยกกันให้ครบเหมือนเส้นทางจริง ----------
  //
  // เดิมมีแบบเดียวคือ "clear" ซึ่งใช้บอดี้เป็นค่าออกซิเจนล้วน แปลว่าการทดสอบ
  // เหตุก๊าซจบลงด้วยข้อความที่พูดถึงออกซิเจน - ผิดทั้งเนื้อหาและผิดหลักที่
  // โปรเจ็คนี้ยึดมาตลอดว่าออกซิเจนกับก๊าซติดไฟเป็นอันตรายคนละชนิดที่ต้องแจ้ง
  // แยกกัน (เหตุผลเต็มอยู่ที่ enum GasState ใน sensors.h) ชุดข้อความทดสอบที่
  // ยุบสองอันตรายเป็นข้อความเดียว ทำให้การทดสอบไม่ได้ทดสอบสิ่งที่ระบบทำจริง
  } else if (!strcmp(kind, "o2clear") || !strcmp(kind, "clear")) {
    // รับชื่อเดิม "clear" ไว้ด้วย เพราะหน้าเว็บที่ deploy อยู่ตอนนี้ยังส่งชื่อนั้น
    // การเปลี่ยนชื่อคำสั่งแล้วปล่อยให้ปุ่มเดิมเงียบหายไป จะถูกเข้าใจว่ากล่องพัง
    queueAlert("[ทดสอบ] กลับสู่ภาวะปกติ",
               "O2 20.9 %vol"
               "\nผิดปกตินาน 2 นาที 14 วินาที",
               2, "white_check_mark");

  } else if (!strcmp(kind, "gasclear")) {
    queueAlert("[ทดสอบ] ก๊าซกลับสู่ระดับปกติ",
               "ต่ำกว่าเกณฑ์เตือนแล้ว (0.4 %LEL)"
               "\nเกินเกณฑ์นาน 1 นาที 30 วินาที",
               2, "white_check_mark");

  } else if (!strcmp(kind, "gasok")) {
    // ออกจากสถานะเชื่อถือไม่ได้ ห้ามใช้คำว่า "กลับสู่ระดับปกติ" เด็ดขาด
    // เพราะสิ่งที่กลับมาคือความสามารถในการวัด ไม่ใช่ระดับก๊าซที่ลดลง
    queueAlert("[ทดสอบ] ค่าก๊าซเชื่อถือได้อีกครั้ง",
               "ออกซิเจนกลับมาพอให้เซนเซอร์ทำงานแล้ว"
               "\nอ่านได้ 0.4 %LEL",
               2, "white_check_mark");
  }
}

void notifyBegin() {
  if (!notifyEnabled()) {
    Serial.println(F("[push] disabled - set ONESIGNAL_APP_ID / ONESIGNAL_API_KEY "
                     "or LINE_CHANNEL_TOKEN in secrets.h"));
    return;
  }

  // ใช้การแลกเปลี่ยนแบบเดียวกับการเชื่อมต่อ Firebase คือไม่ตรึงใบรับรอง
  // (cert pinning) เพราะใบรับรองรากที่ตรึงไว้จะหมดอายุในวันหนึ่ง แล้วทำให้ระบบ
  // แจ้งเตือนตายเงียบๆ ในภาคสนามโดยไม่มีใครรู้สาเหตุ
  secureClient.setInsecure();

  snprintf(statusMsg, sizeof(statusMsg), "starting");
  if (pushEnabled()) Serial.printf("[push] alerts -> OneSignal app %s\n", ONESIGNAL_APP_ID);
  else               Serial.println(F("[push] OneSignal off - no app id/key in secrets.h"));

#if LINE_ENABLED
  // อ่านสถานะบัญชีที่จำไว้ก่อน แล้วค่อยรายงานว่าจะใช้บัญชีไหน
  linePrefs.begin("line", false);
  lineActive    = linePrefs.getUChar("act",  0);
  lineFullMask  = linePrefs.getUChar("full", 0);
  lineFullMonth = linePrefs.getUChar("mon",  0);
  if (lineActive >= LINE_ACCT_N) lineActive = 0;
  if (lineEnabled()) {
    if (!lineAcctReady(lineActive) || (lineFullMask & (1u << lineActive))) {
      uint8_t c = lineNextUsable(lineActive);
      if (c < LINE_ACCT_N) { lineActive = c; lineSaveState(); }
    }
    Serial.printf("[line] มีบัญชีที่ใช้ได้ %u ตัว - เริ่มที่บัญชี %u\n",
                  (unsigned)LINE_ACCT_N, (unsigned)(lineActive + 1));
    if (lineFullMask)
      Serial.printf("[line] บัญชีที่โควตาเต็มไว้เดือนที่ %u: mask 0x%02X\n",
                    (unsigned)lineFullMonth, (unsigned)lineFullMask);
    if (lineDirect()) {
      Serial.printf("[line] alerts -> LINE direct to one user, priority >= %d\n", LINE_MIN_PRIORITY);
      Serial.println(F("[line] NOTE: test mode - clear LINE_TO_USER_ID to reach the whole team"));
    } else {
      Serial.printf("[line] alerts -> LINE broadcast, priority >= %d\n", LINE_MIN_PRIORITY);
      Serial.println(F("[line] NOTE: reaches everyone who added the Official Account as a friend"));
    }
  } else {
    Serial.println(F("[line] off - set LINE_CHANNEL_TOKEN in secrets.h"));
  }
#endif

  // ปักไว้ที่คอร์ 1 พร้อม stack ขนาด 16 KB ด้วยเหตุผลเดียวกับ task ของ Firebase
  // คือขั้นตอน handshake ของ mbedTLS ใช้ stack เกิน 8 KB และการปักไว้ที่คอร์ 0
  // จะไปกระตุ้น interrupt watchdog ของไดรเวอร์ WiFi จนบอร์ดรีเซ็ตวนซ้ำ
  xTaskCreatePinnedToCore(notifyTask, "notify", 16384, nullptr, 1, nullptr, 1);
}
