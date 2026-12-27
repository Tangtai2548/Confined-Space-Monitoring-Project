#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include "config.h"
#include "secrets.h"
#include "dbupload.h"

#if MYSQL_ENABLED

static char statusMsg[72] = "ยังไม่ได้ส่ง";

// รองรับทั้ง http:// และ https:// เพราะเซิร์ฟเวอร์ในเครือข่ายภายในของ กฟผ.
// ส่วนใหญ่เป็น http ธรรมดา ส่วนโฮสติ้งภายนอกจะเป็น https
// ประกาศไว้ตัวเดียวใช้ตลอดอายุโปรแกรม เพราะการสร้าง WiFiClientSecure ใหม่ทุก
// ครั้งที่ส่งจะจองหน่วยความจำก้อนใหญ่ซ้ำๆ จนหน่วยความจำแตกเป็นเสี่ยง
static WiFiClientSecure secureClient;
static WiFiClient       plainClient;

bool dbUploadEnabled() {
  return strlen(MYSQL_API_URL) > 8 &&
         strncmp(MYSQL_API_URL, "http", 4) == 0 &&
         strncmp(MYSQL_API_TOKEN, "YOUR_", 5) != 0;
}

const char *dbUploadStatus() { return statusMsg; }

void dbUploadBegin() {
  if (!dbUploadEnabled()) {
    Serial.println(F("[db  ] ปิดใช้งาน - ยังไม่ได้ตั้ง MYSQL_API_URL / MYSQL_API_TOKEN ใน secrets.h"));
    snprintf(statusMsg, sizeof(statusMsg), "ปิดใช้งาน");
    return;
  }
  // ไม่ตรวจสอบใบรับรอง ด้วยเหตุผลเดียวกับ Firebase และ OneSignal: ใบรับรองที่
  // ฝังไว้จะหมดอายุแล้วทำให้การส่งข้อมูลตายเงียบๆ ในภาคสนามโดยไม่มีใครรู้สาเหตุ
  secureClient.setInsecure();
  Serial.printf("[db  ] ส่งข้อมูลไปที่ %s\n", MYSQL_API_URL);
  snprintf(statusMsg, sizeof(statusMsg), "พร้อม");
}

// แปลงค่า float เป็นข้อความ JSON โดยค่า NAN จะกลายเป็น null
// ตรงกับหลักการเดียวกับที่ใช้ทุกที่ในโปรเจกต์นี้: เซนเซอร์ที่ไม่มีหรืออ่านไม่ได้
// ต้องเป็น null ห้ามเป็น 0 เพราะ 0 %vol เป็นค่าที่มีความหมายจริงและถึงตายได้
static String jnum(float v, int decimals) {
  return isnan(v) ? String("null") : String(v, decimals);
}

int dbUploadReading(const Reading &r, const char *status,
                    uint32_t epoch, int rssi, uint32_t uptime) {
  if (!dbUploadEnabled() || WiFi.status() != WL_CONNECTED) return -1;

  String body = "{";
  body += "\"device\":\"" DEVICE_HOSTNAME "\"";
  body += ",\"ts\":";       body += String(epoch);
  body += ",\"o2\":";       body += r.o2Valid ? String(r.o2, 1) : String("null");
  body += ",\"lel\":";      body += jnum(r.lelPercent, 1);
  body += ",\"lelMv\":";    body += jnum(r.lelMv, 2);
  body += ",\"tempC\":";    body += jnum(r.tempC, 1);
  body += ",\"humidity\":"; body += jnum(r.humidity, 1);
  body += ",\"pressure\":"; body += jnum(r.pressure, 1);
  body += ",\"mq2Volts\":"; body += jnum(r.mq2Volts, 2);
  body += ",\"mq4Volts\":"; body += jnum(r.mq4Volts, 2);
  body += ",\"mq7Volts\":"; body += jnum(r.mq7Volts, 2);
  body += ",\"status\":\""; body += status;
  body += "\",\"rssi\":";   body += String(rssi);
  body += ",\"uptime\":";   body += String(uptime);
  body += "}";

  bool https = (strncmp(MYSQL_API_URL, "https", 5) == 0);
  HTTPClient http;
  bool ok = https ? http.begin(secureClient, MYSQL_API_URL)
                  : http.begin(plainClient,  MYSQL_API_URL);
  if (!ok) {
    snprintf(statusMsg, sizeof(statusMsg), "URL ไม่ถูกต้อง");
    return -1000;
  }

  http.setTimeout(8000);
  http.addHeader("Content-Type", "application/json");
  // token เดินทางใน header ไม่ใช่ใน URL เพราะ URL มักถูกบันทึกลง access log
  // ของเว็บเซิร์ฟเวอร์แบบเต็มบรรทัด ซึ่งจะทำให้ token ไปนอนอยู่ในไฟล์ log
  http.addHeader("X-Token", MYSQL_API_TOKEN);

  int code = http.POST(body);
  if (code == 200) {
    snprintf(statusMsg, sizeof(statusMsg), "ok");
  } else {
    // เก็บคำตอบไว้ดูด้วย เพราะ API ตอบกลับมาเป็น JSON ที่บอกสาเหตุ เช่น
    // token ไม่ถูกต้อง ซึ่งช่วยแยกปัญหาได้เร็วกว่าเห็นแค่รหัส HTTP
    String resp = http.getString();
    resp.replace("\n", " ");
    snprintf(statusMsg, sizeof(statusMsg), "HTTP %d", code);
    Serial.printf("[db  ] ส่งไม่สำเร็จ: %d %s\n", code, resp.substring(0, 120).c_str());
  }
  http.end();
  return code;
}

#else   // MYSQL_ENABLED == 0 - คอมไพล์ทิ้งทั้งหมด ไม่กินพื้นที่โปรแกรม

void dbUploadBegin() {}
bool dbUploadEnabled() { return false; }
int  dbUploadReading(const Reading &, const char *, uint32_t, int, uint32_t) { return -1; }
const char *dbUploadStatus() { return "ปิดใช้งานตอนคอมไพล์"; }

#endif
