#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <time.h>
#include "config.h"
#include "secrets.h"
#include "web.h"
#include "webpage.h"
#include "history.h"
#include "notify.h"
#if WATCHDOG_ENABLED
#include <esp_task_wdt.h>
#endif

static WebServer server(80);
static WiFiMulti wifiMulti;

static Reading    lastReading = {NAN, NAN, NAN, NAN, false};
static AlarmState lastAlarm   = ALARM_WARMUP;
static GasState   lastGas     = GAS_UNKNOWN;

void webUpdate(const Reading &r, AlarmState alarm, GasState gas) {
  lastReading = r;
  lastAlarm = alarm;
  lastGas = gas;
}

// ---------------- WiFi ----------------

// ลงทะเบียนทุกเครือข่ายจาก WIFI_NETWORKS เข้ากับ WiFiMulti ซึ่งจะเลือกเกาะ
// เครือข่ายที่อยู่ในระยะและมีสัญญาณแรงที่สุดให้เอง เรียกครั้งเดียวตอนบูต
//
// นี่คือเหตุผลที่กล่องย้ายไปมาระหว่างหอพักกับโรงไฟฟ้าได้โดยไม่ต้องแฟลชใหม่
// ข้อควรระวัง: WiFiMulti เลือกจาก "สัญญาณแรงที่สุด" ไม่ใช่ลำดับที่เขียนไว้
// ถ้าต้องการบังคับให้เกาะเครือข่ายใดเครือข่ายหนึ่งเพื่อทดสอบ ต้องปิดอีกตัว
// หรือใช้สเก็ตช์แยกที่รู้จักเครือข่ายเดียว
static void wifiRegisterAll() {
  struct { const char *ssid; const char *pass; } nets[] = WIFI_NETWORKS;
  for (auto &n : nets) {
    wifiMulti.addAP(n.ssid, n.pass);
    Serial.printf("[wifi] known network: \"%s\"\n", n.ssid);
  }
}

static void wifiOnConnected() {
  Serial.printf("[wifi] connected to \"%s\", IP = %s (RSSI %d dBm)\n",
                WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());

  configTime(TZ_OFFSET_SEC, 0, NTP_SERVER);

  if (MDNS.begin(DEVICE_HOSTNAME)) {
    MDNS.addService("http", "tcp", 80);
    Serial.printf("[wifi] dashboard at http://%s.local/\n", DEVICE_HOSTNAME);
  }
}

bool wifiBegin() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(DEVICE_HOSTNAME);
  WiFi.setSleep(false);           // ปิดโหมดประหยัดไฟ เพื่อให้เว็บเซิร์ฟเวอร์ตอบสนองทันที
  wifiRegisterAll();

  Serial.print(F("[wifi] connecting"));
  unsigned long t0 = millis();
  while (wifiMulti.run() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();

  // พิมพ์ MAC ทุกครั้งที่บูต เพราะเป็นค่าที่ต้องส่งให้ฝ่าย IT ลงทะเบียนก่อนถึงจะ
  // เข้าเครือข่าย EGAT-IoT ได้ และมันเปลี่ยนทุกครั้งที่เปลี่ยนบอร์ด
  //
  // ต้องอ่านหลังจากพยายามเชื่อมต่อไปแล้ว ไม่ใช่ตอนลงทะเบียนเครือข่าย เพราะ
  // WiFi.macAddress() คืนค่า 00:00:00:00:00:00 จนกว่าไดรเวอร์ WiFi จะเริ่มทำงาน
  // จริง ซึ่ง WiFi.mode() อย่างเดียวยังไม่พอ (เจอมาแล้วตอนเปลี่ยนบอร์ด 7 ส.ค. 2569
  // - พิมพ์ออกมาเป็นศูนย์ทั้งแถว)
  //
  // พิมพ์ไม่ว่าจะต่อติดหรือไม่ เพราะกรณีที่ต้องใช้ค่านี้มากที่สุดคือกรณีที่
  // ยังต่อเครือข่ายนั้นไม่ได้
  Serial.printf("[wifi] this board's MAC: %s\n", WiFi.macAddress().c_str());

  if (WiFi.status() != WL_CONNECTED) {
    // ไม่ใช่ข้อผิดพลาดร้ายแรง จอ OLED ต้องทำงานได้แม้ไม่มีเครือข่าย และ
    // wifiLoop จะพยายามเชื่อมต่อทุกเครือข่ายใหม่เรื่อยๆ เบื้องหลังอยู่แล้ว
    Serial.println(F("[wifi] no known network in range - continuing offline"));
    return false;
  }

  wifiOnConnected();
  return true;
}

void wifiLoop() {
  static unsigned long lastCheck = 0;
  static bool wasUp = false;

  if (millis() - lastCheck < 5000) return;
  lastCheck = millis();

  // run() ทำหน้าที่เชื่อมต่อใหม่ และจะสลับไปเครือข่ายอื่นที่รู้จักถ้าตัวปัจจุบัน
  // หลุด เช่นตอนย้ายจากฮอตสปอตที่หอพักเข้ามาในระยะของ EGAT-IoT
  wifiMulti.run();

  bool up = (WiFi.status() == WL_CONNECTED);
  if (up != wasUp) {
    if (up) wifiOnConnected();
    else    Serial.println(F("[wifi] link lost"));
    wasUp = up;
  }
}

// ---------------- ตัวจัดการคำขอ HTTP ----------------

// ค่า float ที่เป็น NAN ไม่มีรูปแบบใน JSON จึงส่งออกเป็น null เพื่อให้หน้า
// dashboard แยกออกระหว่าง "ไม่มีเซนเซอร์" กับ "อ่านได้ศูนย์"
//
// พารามิเตอร์ digits เป็น unsigned int ไม่ใช่ uint8_t เพราะคลาส String มี
// constructor ทั้งแบบ (float, unsigned int) และ (long long, unsigned char)
// การส่ง uint8_t เข้าไปจะทำให้คอมไพเลอร์เลือก overload ไม่ได้
static void appendNum(String &s, float v, unsigned int digits) {
  if (isnan(v)) s += "null";
  else          s += String(v, digits);
}

static void handleRoot() {
  server.send_P(200, "text/html", INDEX_HTML);
}

static void handleNow() {
  uint32_t epoch = 0;
  time_t now = time(nullptr);
  // เชื่อค่าเวลาก็ต่อเมื่อได้เวลาจริงมาแล้วเท่านั้น ตัวเลข 1600000000 คือ
  // ราวเดือนกันยายน 2563 ค่าที่น้อยกว่านี้แปลว่านาฬิกายังไม่ถูกตั้ง
  if (now > 1600000000) epoch = (uint32_t)now;

  String j;
  j.reserve(300);
  j = "{\"o2\":";        appendNum(j, lastReading.o2, 1);
  // ค่าก๊าซติดไฟวางไว้ต่อจากออกซิเจนทันที ไม่ใช่ไปต่อท้ายกลุ่มของ MQ เพราะมันคือ
  // อีกค่าหนึ่งที่การตัดสินใจเข้าพื้นที่ต้องดูจริงๆ ในขณะที่ตัวเลขจาก MQ เป็นแค่
  // ข้อมูลประกอบ ลำดับของช่องใน JSON คือคำใบ้ว่าอะไรสำคัญ ให้กับคนที่มาอ่าน
  // API นี้ทีหลังโดยไม่มีเอกสารในมือ
  //
  // ส่ง lelMv ดิบมาด้วย เพราะเป็นหน่วยที่ใช้ตอนปรับตั้งศูนย์ของบริดจ์ และเป็น
  // ตัวบอกว่าค่าที่เห็นเป็นก๊าซจริงหรือเป็นค่าศูนย์ที่เลื่อนไป
  j += ",\"lel\":";      appendNum(j, lastReading.lelPercent, 1);
  j += ",\"lelMv\":";    appendNum(j, lastReading.lelMv, 2);
  j += ",\"gas\":\"";    j += gasText(lastGas); j += "\"";
  j += ",\"gasLatched\":"; j += gasLatched() ? "true" : "false";
  j += ",\"tempC\":";    appendNum(j, lastReading.tempC, 1);
  j += ",\"humidity\":"; appendNum(j, lastReading.humidity, 1);
  j += ",\"pressure\":"; appendNum(j, lastReading.pressure, 1);
  j += ",\"mq2Volts\":"; appendNum(j, lastReading.mq2Volts, 2);
  j += ",\"mq2Ratio\":"; appendNum(j, lastReading.mq2Ratio, 2);
  j += ",\"mq4Volts\":"; appendNum(j, lastReading.mq4Volts, 2);
  j += ",\"mq4Ratio\":"; appendNum(j, lastReading.mq4Ratio, 2);
  j += ",\"mq7Volts\":"; appendNum(j, lastReading.mq7Volts, 2);
  j += ",\"mq7Ratio\":"; appendNum(j, lastReading.mq7Ratio, 2);
  // ppm ที่กล่องคำนวณเอง - ส่งไปด้วยเพื่อให้หน้าเว็บไม่ต้องคำนวณซ้ำด้วยค่าคงที่
  // คนละชุด ซึ่งจะทำให้สองที่ขึ้นตัวเลขไม่ตรงกันโดยที่คนอ่านไม่มีทางรู้
  j += ",\"mq2Ppm\":";  appendNum(j, lastReading.mq2Ppm, 0);
  j += ",\"mq4Ppm\":";  appendNum(j, lastReading.mq4Ppm, 0);
  j += ",\"mq7Ppm\":";  appendNum(j, lastReading.mq7Ppm, 0);
  j += ",\"status\":\""; j += alarmText(lastAlarm); j += "\"";
  // ปลายทางของการแจ้งเตือน ส่งมาทุกรอบพร้อมข้อมูลปกติ ไม่ใช่ทำเป็น endpoint แยก
  // เพราะถ้าต้องเรียกเพิ่มอีกหนึ่งครั้งเพื่อจะรู้ ก็จะมีวันที่หน้าเว็บลืมเรียก
  // แล้วแสดงค่าที่ค้างจากการตั้งค่าชุดเก่า
  j += ",\"alertPush\":";   j += notifyPushOn()     ? "true" : "false";
  j += ",\"alertLine\":";   j += notifyLineOn()     ? "true" : "false";
  j += ",\"alertLineOne\":";j += notifyLineDirect() ? "true" : "false";
  j += ",\"i2cFix\":";   j += String(sensorsI2CFixCount());
  j += ",\"uptime\":";   j += String(millis() / 1000UL);
  j += ",\"rssi\":";     j += String(WiFi.RSSI());
  j += ",\"epoch\":";    j += String(epoch);
  j += "}";

  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", j);
}

// ส่งเป็นอาร์เรย์ขนานกัน ไม่ใช่อาร์เรย์ของอ็อบเจกต์ เพราะข้อมูล 720 จุดในรูปแบบ
// {"o2":20.9,"t":...} จะมีขนาดใหญ่กว่าหลายเท่าโดยไม่ได้ข้อมูลเพิ่มขึ้นเลย
// และส่งเฉพาะเวลาของจุดล่าสุดจุดเดียว เพราะช่วงเวลาระหว่างตัวอย่างคงที่
// หน้า dashboard จึงคำนวณเวลาของจุดอื่นย้อนกลับไปได้เอง
static void handleHistory() {
  uint16_t n = historyCount();

  uint32_t tLast = n ? historyAt(n - 1).epoch : 0;

  String j;
  j.reserve(n * 6 + 64);
  j = "{\"dt\":";
  j += String(HISTORY_INTERVAL_MS / 1000UL);
  j += ",\"tLast\":";
  j += String(tLast);
  j += ",\"o2\":[";
  for (uint16_t i = 0; i < n; i++) {
    if (i) j += ',';
    appendNum(j, historyAt(i).o2, 1);
  }
  j += "]}";

  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", j);
}

static void handleCsv() {
  server.sendHeader("Content-Disposition", "attachment; filename=o2_history.csv");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  server.sendContent("timestamp,epoch,o2_percent\r\n");

  uint16_t n = historyCount();
  String chunk;
  chunk.reserve(1024);

  for (uint16_t i = 0; i < n; i++) {
    HistoryPoint p = historyAt(i);

    char line[64];
    char ts[24] = "";
    if (p.epoch) {
      time_t t = (time_t)p.epoch;
      struct tm tmv;
      localtime_r(&t, &tmv);
      strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
    }
    if (isnan(p.o2)) snprintf(line, sizeof(line), "%s,%lu,\r\n", ts, (unsigned long)p.epoch);
    else             snprintf(line, sizeof(line), "%s,%lu,%.1f\r\n", ts, (unsigned long)p.epoch, p.o2);
    chunk += line;

    // ทยอยส่งออกเป็นช่วงๆ แทนที่จะสร้างไฟล์ทั้งก้อนไว้ใน RAM ก่อน
    // ประวัติ 720 จุดจะกินหน่วยความจำหลายสิบกิโลไบต์ ซึ่งมากเกินไปสำหรับ ESP32
    if (chunk.length() > 900) {
      server.sendContent(chunk);
      chunk = "";
#if WATCHDOG_ENABLED
      // ฟังก์ชันนี้บล็อก loop() ไว้ตลอดการสตรีม ซึ่งนานพอที่ watchdog จะรีเซ็ต
      // บอร์ดกลางการดาวน์โหลดได้เมื่อสัญญาณอ่อน · ป้อนอาหารตรงนี้ปลอดภัย เพราะ
      // เป็นจุดที่พิสูจน์แล้วว่างานคืบหน้าจริง (เพิ่งส่งข้อมูลออกไปหนึ่งก้อน)
      // ไม่ใช่การป้อนในลูปที่นั่งรออะไรอยู่เฉยๆ
      esp_task_wdt_reset();
#endif
    }
  }
  if (chunk.length()) server.sendContent(chunk);
  server.sendContent("");
}

void webBegin() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/now", HTTP_GET, handleNow);
  server.on("/api/history", HTTP_GET, handleHistory);
  server.on("/api/csv", HTTP_GET, handleCsv);
  server.onNotFound([]() { server.send(404, "text/plain", "not found"); });
  server.begin();
  Serial.println(F("[web ] HTTP server started on port 80"));
}

void webLoop() {
  server.handleClient();
}
