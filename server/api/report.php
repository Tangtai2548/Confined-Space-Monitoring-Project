<?php
// ============================================================
//  สรุปข้อมูลสำหรับทำรายงาน - เปิดดูในเบราว์เซอร์ได้เลย
// ============================================================
//
//  นี่คือเหตุผลหลักที่เพิ่ม MySQL เข้ามา: Firebase Realtime Database ทำ
//  aggregate query (AVG, MIN, MAX, COUNT, GROUP BY) ไม่ได้เลย ต้องโหลดข้อมูล
//  ทั้งหมดมานั่งคำนวณเอง แต่ SQL ทำได้ในคำสั่งเดียว
//
//  วิธีใช้: เปิด http://localhost/csmonitor/api/report.php?days=7

require_once __DIR__ . '/config.php';

$device = preg_replace('/[^A-Za-z0-9_-]/', '', $_GET['device'] ?? 'csmonitor');
$days   = max(1, min(365, (int)($_GET['days'] ?? 7)));

try {
  $pdo = db();

  // ---------- สรุปรายวัน ----------
  // ค่า ? คือ placeholder ของ PDO แบบไม่ระบุชื่อ ทำหน้าที่เดียวกับ :name
  // คือกัน SQL injection
  $daily = $pdo->prepare(
    'SELECT DATE(ts)                AS วันที่,
            COUNT(*)                AS จำนวนตัวอย่าง,
            ROUND(AVG(o2), 2)       AS ออกซิเจนเฉลี่ย,
            MIN(o2)                 AS ออกซิเจนต่ำสุด,
            MAX(o2)                 AS ออกซิเจนสูงสุด,
            ROUND(AVG(lel), 2)      AS LELเฉลี่ย,
            MAX(lel)                AS LELสูงสุด,
            ROUND(AVG(temp_c), 1)   AS อุณหภูมิเฉลี่ย,
            ROUND(AVG(humidity), 1) AS ความชื้นเฉลี่ย
     FROM readings
     WHERE device = ? AND ts >= DATE_SUB(NOW(), INTERVAL ? DAY)
     GROUP BY DATE(ts)
     ORDER BY วันที่ DESC');
  $daily->execute([$device, $days]);

  // ---------- นับเหตุการณ์ผิดปกติแยกตามประเภท ----------
  //
  // รายงานทั้งค่าต่ำสุดและสูงสุดของ peak แทนที่จะเลือกมาค่าเดียว เพราะทิศทาง
  // ของคำว่า "แย่ที่สุด" ไม่เหมือนกันในแต่ละประเภท: ออกซิเจนพร่องดูที่ค่าต่ำสุด
  // ออกซิเจนเกินและก๊าซติดไฟดูที่ค่าสูงสุด และหน่วยก็คนละหน่วยกันด้วย
  // (%vol กับ %LEL) เนื่องจากผลลัพธ์จัดกลุ่มตาม status อยู่แล้ว คนอ่านจึงรู้ได้
  // ทันทีว่าแถวนั้นต้องดูช่องไหน การเลือกมาให้ค่าเดียวต่างหากที่จะซ่อนความจริง
  $ev = $pdo->prepare(
    'SELECT status                    AS เหตุการณ์,
            COUNT(*)                  AS จำนวนครั้ง,
            SUM(duration_s)           AS รวมวินาที,
            ROUND(AVG(duration_s), 1) AS เฉลี่ยวินาที,
            MIN(peak)                 AS ค่าต่ำสุด,
            MAX(peak)                 AS ค่าสูงสุด
     FROM events
     WHERE device = ? AND started_at >= DATE_SUB(NOW(), INTERVAL ? DAY)
     GROUP BY status
     ORDER BY จำนวนครั้ง DESC');
  $ev->execute([$device, $days]);

  // ---------- ภาพรวมทั้งช่วง ----------
  $sum = $pdo->prepare(
    'SELECT COUNT(*)                                       AS ตัวอย่างทั้งหมด,
            MIN(ts)                                        AS เริ่มบันทึก,
            MAX(ts)                                        AS ล่าสุด,
            SUM(CASE WHEN o2  < 19.5 THEN 1 ELSE 0 END)    AS ครั้งที่ออกซิเจนต่ำ,
            SUM(CASE WHEN o2  > 23.5 THEN 1 ELSE 0 END)    AS ครั้งที่ออกซิเจนเกิน,
            SUM(CASE WHEN lel >= 10  THEN 1 ELSE 0 END)    AS ครั้งที่ก๊าซเกินเกณฑ์
     FROM readings
     WHERE device = ? AND ts >= DATE_SUB(NOW(), INTERVAL ? DAY)');
  $sum->execute([$device, $days]);

  jsonOut(200, [
    'ok'        => true,
    'device'    => $device,
    'ช่วงข้อมูล' => $days . ' วันล่าสุด',
    'ภาพรวม'    => $sum->fetch(),
    'รายวัน'     => $daily->fetchAll(),
    'เหตุการณ์'  => $ev->fetchAll(),
  ]);

} catch (Throwable $e) {
  error_log('[report] ' . $e->getMessage());
  jsonOut(500, ['ok' => false, 'error' => DEBUG ? $e->getMessage() : 'ดึงข้อมูลไม่สำเร็จ']);
}
