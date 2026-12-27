<?php
// ============================================================
//  รับบันทึกเหตุการณ์ (event) ลงตาราง events
// ============================================================
//
//  แยกจาก ingest.php เพราะเป็นข้อมูลคนละรูปแบบ: readings คือค่าที่วัดได้ ณ
//  จุดเวลาหนึ่ง ส่วน events คือช่วงเวลาที่มีจุดเริ่มและจุดจบ

require_once __DIR__ . '/config.php';

if ($_SERVER['REQUEST_METHOD'] !== 'POST') {
  jsonOut(405, ['ok' => false, 'error' => 'ต้องส่งด้วยวิธี POST เท่านั้น']);
}

$token = $_SERVER['HTTP_X_TOKEN'] ?? '';
if (!hash_equals(API_TOKEN, $token)) {
  jsonOut(401, ['ok' => false, 'error' => 'token ไม่ถูกต้อง']);
}

$in = json_decode(file_get_contents('php://input'), true);
if (!is_array($in)) {
  jsonOut(400, ['ok' => false, 'error' => 'JSON ไม่ถูกต้อง']);
}

$device = substr(preg_replace('/[^A-Za-z0-9_-]/', '', $in['device'] ?? 'csmonitor'), 0, 32);
if ($device === '') $device = 'csmonitor';

$start = (int)($in['start'] ?? 0);
if ($start < 1600000000) {
  jsonOut(400, ['ok' => false, 'error' => 'เวลาเริ่มต้นไม่ถูกต้อง']);
}
$end = (int)($in['end'] ?? 0);

// ค่า peak อาจเป็น null ได้จริง เช่นเหตุการณ์ SENSOR FAULT ที่อ่านค่าอะไรไม่ได้เลย
// หรือเหตุการณ์ก๊าซติดไฟที่ตัดสินจากเซนเซอร์ MQ ซึ่งไม่มีตัวเลข %LEL ให้บันทึก
//
// หน่วยของ peak ขึ้นอยู่กับ status: เหตุการณ์ออกซิเจนเป็น %vol ส่วนเหตุการณ์
// ก๊าซติดไฟเป็น %LEL ทั้งสองอยู่ในช่วง 0-100 และเก็บทศนิยมหนึ่งตำแหน่งเหมือนกัน
// จึงใช้คอลัมน์เดียวกันได้ โดยมี status เป็นตัวกำกับหน่วย
$peak = (isset($in['peak']) && is_numeric($in['peak'])) ? (float)$in['peak'] : null;

try {
  // ON DUPLICATE KEY UPDATE ทำงานร่วมกับ UNIQUE KEY (device, started_at, status)
  // ทำให้ซิงก์ซ้ำกี่รอบก็ได้ เหตุการณ์เดิมจะถูกอัปเดตแทนที่จะเพิ่มแถวใหม่
  // ซึ่งจำเป็นมาก เพราะเหตุการณ์ที่ยังไม่จบใน Firebase จะถูกเขียนซ้ำเรื่อยๆ
  // จนกว่ามันจะจบ และเราต้องการให้แถวเดิมได้เวลาสิ้นสุดเติมเข้าไป
  //
  // ที่ต้องมี status อยู่ในคีย์ด้วย เพราะออกซิเจนพร่องกับก๊าซติดไฟเริ่มขึ้นใน
  // วินาทีเดียวกันได้ ถ้าคีย์มีแค่เวลา เหตุการณ์ที่มาทีหลังจะทับอันแรกทิ้ง
  // (ถ้าฐานข้อมูลนี้สร้างไว้ก่อน ให้รัน ALTER TABLE ท้าย schema.sql ก่อน)
  $sql = 'INSERT INTO events (device, started_at, ended_at, status, peak, duration_s)
          VALUES (:device, FROM_UNIXTIME(:start), :ended, :status, :peak, :dur)
          ON DUPLICATE KEY UPDATE
            ended_at = VALUES(ended_at), status = VALUES(status),
            peak = VALUES(peak), duration_s = VALUES(duration_s)';

  db()->prepare($sql)->execute([
    'device' => $device,
    'start'  => $start,
    'ended'  => $end > 0 ? date('Y-m-d H:i:s', $end) : null,
    'status' => substr((string)($in['status'] ?? ''), 0, 24),
    'peak'   => $peak,
    'dur'    => $end > 0 ? ($end - $start) : null,
  ]);

  jsonOut(200, ['ok' => true]);

} catch (Throwable $e) {
  error_log('[ingest_event] ' . $e->getMessage());
  jsonOut(500, ['ok' => false, 'error' => DEBUG ? $e->getMessage() : 'บันทึกไม่สำเร็จ']);
}
