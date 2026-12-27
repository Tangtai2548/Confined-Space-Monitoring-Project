<?php
// ============================================================
//  ไฟล์ตัวอย่างของ config.php — ปลอดภัยที่จะอัปขึ้น GitHub
// ============================================================
//
//  วิธีใช้: คัดลอกไฟล์นี้เป็น config.php แล้วกรอกค่าจริงลงในไฟล์ที่คัดลอก
//      copy config.example.php config.php
//  config.php ถูกกันไว้ใน .gitignore แล้ว จึงไม่มีทางหลุดขึ้น repo
// ============================================================
//  ค่าตั้งต้นของ API - แก้ไฟล์นี้ไฟล์เดียว
// ============================================================
//
//  แยกออกมาจากไฟล์อื่นเพื่อให้รหัสผ่านและ token อยู่ที่เดียว เวลาเอาโค้ดไป
//  แชร์หรือแนบรายงาน จะได้ตัดไฟล์นี้ออกไฟล์เดียวจบ (หลักการเดียวกับ secrets.h
//  ของฝั่งเฟิร์มแวร์)

// ---------- การเชื่อมต่อฐานข้อมูล ----------
define('DB_HOST', '127.0.0.1');
define('DB_NAME', 'csmonitor');
define('DB_USER', 'csmon');
define('DB_PASS', 'YOUR_DB_PASSWORD');   // ต้องตรงกับที่ตั้งไว้ใน schema.sql

// ---------- token สำหรับให้ ESP32 ยืนยันตัวตน ----------
//  ไม่ใช่ระบบความปลอดภัยระดับสูง แต่ป้องกันไม่ให้ใครก็ได้ที่รู้ URL ยิงข้อมูล
//  ปลอมเข้าฐานข้อมูล ต้องตรงกับ MYSQL_API_TOKEN ใน secrets.h ของเฟิร์มแวร์
//
//  *** เปลี่ยนเป็นข้อความสุ่มยาวๆ ของตัวเองก่อนใช้งานจริง ***
define('API_TOKEN', 'YOUR_LONG_RANDOM_TOKEN');

// ---------- เขตเวลา ----------
//  ตั้งให้ตรงกับเวลาไทย ไม่เช่นนั้น NOW() ของ MySQL กับเวลาที่กล่องส่งมาจะ
//  ไม่ตรงกัน 7 ชั่วโมง
date_default_timezone_set('Asia/Bangkok');

// ---------- เปิด/ปิดการแสดงข้อความผิดพลาด ----------
//  ตอนพัฒนาให้เป็น true จะได้เห็นว่าพังตรงไหน
//  ตอนใช้งานจริงต้องเป็น false เพราะข้อความผิดพลาดของ PHP มักเปิดเผยชื่อไฟล์
//  ชื่อตาราง และบางครั้งรหัสผ่าน ให้คนที่พยายามเจาะระบบเห็น
define('DEBUG', true);

// ---------- เชื่อมต่อฐานข้อมูลด้วย PDO ----------
//  ใช้ PDO ไม่ใช่ mysql_* แบบเก่า เพราะ PDO รองรับ prepared statement ซึ่งเป็น
//  วิธีเดียวที่กัน SQL injection ได้จริง (ดูคำอธิบายใน ingest.php)
function db() {
  static $pdo = null;
  if ($pdo !== null) return $pdo;

  $dsn = 'mysql:host=' . DB_HOST . ';dbname=' . DB_NAME . ';charset=utf8mb4';
  $pdo = new PDO($dsn, DB_USER, DB_PASS, [
    // ให้ PDO โยน exception เมื่อเกิดข้อผิดพลาด แทนที่จะคืนค่า false เงียบๆ
    // ซึ่งเป็นสาเหตุที่ทำให้บั๊กฐานข้อมูลถูกมองข้ามไปได้ง่ายมาก
    PDO::ATTR_ERRMODE            => PDO::ERRMODE_EXCEPTION,
    PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
    // ใช้ prepared statement จริงของฝั่งเซิร์ฟเวอร์ ไม่ใช่การจำลองในฝั่ง PHP
    PDO::ATTR_EMULATE_PREPARES   => false,
  ]);
  return $pdo;
}

// ---------- ตอบกลับเป็น JSON ----------
function jsonOut($httpCode, $payload) {
  http_response_code($httpCode);
  header('Content-Type: application/json; charset=utf-8');
  echo json_encode($payload, JSON_UNESCAPED_UNICODE);
  exit;
}
