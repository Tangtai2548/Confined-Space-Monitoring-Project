<?php
// ============================================================
//  รับข้อมูลจาก ESP32 แล้วเขียนลง MySQL
// ============================================================
//
//  ESP32 ส่ง HTTP POST มาที่ไฟล์นี้ พร้อม JSON ใน body และ token ใน header
//
//  จุดสำคัญของสถาปัตยกรรมนี้: ESP32 ไม่รู้จักฐานข้อมูลเลย มันรู้แค่ URL กับ
//  token หนึ่งชุด รหัสผ่านฐานข้อมูลอยู่แค่บนเซิร์ฟเวอร์ ถ้ามีคนถอดชิปจากกล่อง
//  ไปอ่านเฟิร์มแวร์ สิ่งที่ได้ไปคือ token ที่เพิกถอนได้ ไม่ใช่กุญแจฐานข้อมูล

require_once __DIR__ . '/config.php';

// ---------- 1. รับเฉพาะ POST ----------
if ($_SERVER['REQUEST_METHOD'] !== 'POST') {
  jsonOut(405, ['ok' => false, 'error' => 'ต้องส่งด้วยวิธี POST เท่านั้น']);
}

// ---------- 2. ตรวจ token ----------
//  ใช้ hash_equals ไม่ใช่ == เพราะการเปรียบเทียบสตริงแบบปกติจะหยุดทันทีที่เจอ
//  ตัวอักษรที่ต่างกัน ทำให้เวลาที่ใช้เปรียบเทียบบอกใบ้ได้ว่าเดาถูกไปกี่ตัว
//  (timing attack) ส่วน hash_equals ใช้เวลาเท่ากันเสมอไม่ว่าจะต่างกันตรงไหน
$token = $_SERVER['HTTP_X_TOKEN'] ?? '';
if (!hash_equals(API_TOKEN, $token)) {
  jsonOut(401, ['ok' => false, 'error' => 'token ไม่ถูกต้อง']);
}

// ---------- 3. อ่านและแปลง JSON ----------
$raw = file_get_contents('php://input');
$in  = json_decode($raw, true);
if (!is_array($in)) {
  jsonOut(400, ['ok' => false, 'error' => 'JSON ไม่ถูกต้อง']);
}

// ---------- 4. ตัวช่วยตรวจสอบข้อมูลขาเข้า ----------
//  คืนค่า null เมื่อไม่มีข้อมูล หรือข้อมูลอยู่นอกช่วงที่เป็นไปได้ทางฟิสิกส์
//  การปล่อยค่าที่เป็นไปไม่ได้เข้าฐานข้อมูลอันตรายกว่าการทิ้งไป เพราะภายหลัง
//  จะแยกไม่ออกว่าเป็นค่าจริงหรือข้อมูลเสีย
function num($v, $min, $max) {
  if ($v === null || $v === '' || !is_numeric($v)) return null;
  $f = (float)$v;
  if (!is_finite($f) || $f < $min || $f > $max) return null;
  return $f;
}

$device = substr(preg_replace('/[^A-Za-z0-9_-]/', '', $in['device'] ?? 'csmonitor'), 0, 32);
if ($device === '') $device = 'csmonitor';

// เวลาที่กล่องวัดได้ ส่งมาเป็น epoch วินาที
// ถ้าไม่มีหรือดูไม่สมเหตุสมผล (เช่นกล่องยังไม่ได้เวลาจาก NTP แล้วส่ง 0 มา)
// ให้ใช้เวลาของเซิร์ฟเวอร์แทน ดีกว่าปฏิเสธข้อมูลทิ้งไปทั้งชุด
$epoch = (int)($in['ts'] ?? 0);
$ts    = ($epoch > 1600000000) ? date('Y-m-d H:i:s', $epoch) : date('Y-m-d H:i:s');

$row = [
  'device'   => $device,
  'ts'       => $ts,
  'o2'       => num($in['o2']       ?? null,   0,   30),
  'lel'      => num($in['lel']      ?? null, -50,  200),
  'lel_mv'   => num($in['lelMv']    ?? null, -500, 500),
  'temp_c'   => num($in['tempC']    ?? null, -40,   85),
  'humidity' => num($in['humidity'] ?? null,   0,  100),
  'pressure' => num($in['pressure'] ?? null, 300, 1200),
  'mq2_v'    => num($in['mq2Volts'] ?? null,   0,   10),
  'mq4_v'    => num($in['mq4Volts'] ?? null,   0,   10),
  'mq7_v'    => num($in['mq7Volts'] ?? null,   0,   10),
  'status'   => substr((string)($in['status'] ?? ''), 0, 24),
  'rssi'     => num($in['rssi']     ?? null, -120,   0),
  'uptime_s' => num($in['uptime']   ?? null,   0, 4000000000),
];

// ---------- 5. เขียนลงฐานข้อมูล ----------
try {
  // *** นี่คือส่วนที่สำคัญที่สุดด้านความปลอดภัย ***
  //
  // สังเกตว่าไม่มีค่าจากผู้ใช้ต่อเข้าไปในสตริง SQL เลย ทุกค่าถูกใส่ผ่าน
  // placeholder ชื่อ :device :ts :o2 ... แล้วส่งแยกไปกับ execute()
  //
  // ถ้าเขียนแบบต่อสตริง เช่น "INSERT ... VALUES ('$device')" คนส่งข้อมูลจะใส่
  // ค่าที่ปิดเครื่องหมายคำพูดแล้วต่อคำสั่ง SQL ของตัวเองเข้ามาได้ ซึ่งเรียกว่า
  // SQL injection และเป็นช่องโหว่ที่พบบ่อยที่สุดในเว็บที่ต่อฐานข้อมูล
  // prepared statement ทำให้ค่าที่ส่งมาเป็น "ข้อมูล" เสมอ ไม่มีทางกลายเป็น "คำสั่ง"
  $sql = 'INSERT INTO readings
            (device, ts, o2, lel, lel_mv, temp_c, humidity, pressure,
             mq2_v, mq4_v, mq7_v, status, rssi, uptime_s)
          VALUES
            (:device, :ts, :o2, :lel, :lel_mv, :temp_c, :humidity, :pressure,
             :mq2_v, :mq4_v, :mq7_v, :status, :rssi, :uptime_s)
          ON DUPLICATE KEY UPDATE
            o2 = VALUES(o2), lel = VALUES(lel), lel_mv = VALUES(lel_mv),
            temp_c = VALUES(temp_c), humidity = VALUES(humidity),
            pressure = VALUES(pressure), mq2_v = VALUES(mq2_v),
            mq4_v = VALUES(mq4_v), mq7_v = VALUES(mq7_v),
            status = VALUES(status), rssi = VALUES(rssi), uptime_s = VALUES(uptime_s)';
  // ON DUPLICATE KEY UPDATE ทำงานร่วมกับ UNIQUE KEY (device, ts) ในตาราง
  // ถ้ากล่องส่งซ้ำเพราะเน็ตสะดุดแล้วลองใหม่ ข้อมูลจะถูกเขียนทับแถวเดิม
  // ไม่เกิดแถวซ้ำ ซึ่งจะทำให้ค่าเฉลี่ยในรายงานเพี้ยน

  db()->prepare($sql)->execute($row);

  jsonOut(200, ['ok' => true, 'ts' => $ts]);

} catch (Throwable $e) {
  // ไม่ส่งข้อความผิดพลาดจริงกลับไปตอนใช้งานจริง เพราะมักมีชื่อตาราง ชื่อไฟล์
  // และรายละเอียดโครงสร้างฐานข้อมูลติดไปด้วย
  error_log('[ingest] ' . $e->getMessage());
  jsonOut(500, [
    'ok'    => false,
    'error' => DEBUG ? $e->getMessage() : 'บันทึกข้อมูลไม่สำเร็จ',
  ]);
}
