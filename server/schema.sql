-- ============================================================
--  โครงสร้างฐานข้อมูล MySQL สำหรับเครื่องเฝ้าระวังพื้นที่อับอากาศ
--  วิศวกรรมไฟฟ้า สจล. / กฟผ. โรงไฟฟ้าพระนครเหนือ
-- ============================================================
--
--  วิธีใช้: เปิด phpMyAdmin -> แท็บ SQL -> วางไฟล์นี้ทั้งหมด -> กด Go
--  รันซ้ำได้ปลอดภัย เพราะทุกคำสั่งมี IF NOT EXISTS

CREATE DATABASE IF NOT EXISTS csmonitor
  CHARACTER SET utf8mb4
  COLLATE utf8mb4_unicode_ci;
-- utf8mb4 คือชุดอักขระที่เก็บภาษาไทยและอิโมจิได้ครบ ส่วน utf8 เฉยๆ ของ MySQL
-- เป็นของเก่าที่เก็บได้ไม่ครบทุกตัวอักษร ให้ใช้ utf8mb4 เสมอ

USE csmonitor;

-- ------------------------------------------------------------
--  ตารางค่าที่วัดได้ - หนึ่งแถวต่อหนึ่งครั้งที่บันทึก
-- ------------------------------------------------------------
CREATE TABLE IF NOT EXISTS readings (
  id        BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  device    VARCHAR(32)  NOT NULL,          -- รองรับหลายกล่องในอนาคต
  ts        DATETIME     NOT NULL,          -- เวลาที่วัด (ไม่ใช่เวลาที่บันทึก)

  -- ทุกช่องของเซนเซอร์ยอมให้เป็น NULL ได้ ซึ่งหมายถึง "ไม่มีเซนเซอร์ตัวนั้น
  -- หรืออ่านค่าไม่ได้" ตรงกับหลักการเดียวกับที่เฟิร์มแวร์ส่ง NAN ออกมาเป็น null
  -- ห้ามใช้เลข 0 แทนค่าที่หายไปเด็ดขาด เพราะ 0 %vol คือค่าที่มีความหมายจริง
  -- และเป็นค่าที่อันตรายถึงชีวิต
  o2        DECIMAL(4,1) NULL,              -- %vol   เช่น 20.9
  lel       DECIMAL(5,1) NULL,              -- %LEL   เช่น 12.5
  lel_mv    DECIMAL(6,2) NULL,              -- แรงดันดิบจากบริดจ์ pellistor
  temp_c    DECIMAL(4,1) NULL,              -- °C
  humidity  DECIMAL(4,1) NULL,              -- %RH
  pressure  DECIMAL(6,1) NULL,              -- hPa
  mq2_v     DECIMAL(4,2) NULL,              -- แรงดันดิบจากโมดูล MQ
  mq4_v     DECIMAL(4,2) NULL,
  mq7_v     DECIMAL(4,2) NULL,

  status    VARCHAR(24)  NULL,              -- NORMAL / O2 LOW! / SENSOR FAULT ...
  rssi      SMALLINT     NULL,              -- ความแรงสัญญาณ WiFi (dBm)
  uptime_s  INT UNSIGNED NULL,              -- กล่องเปิดมาแล้วกี่วินาที

  -- ใช้ DECIMAL ไม่ใช่ FLOAT เพราะ FLOAT เก็บทศนิยมได้ไม่ตรงเป๊ะ ค่า 20.9
  -- อาจกลายเป็น 20.899999 เวลาเอาไปเทียบกับเกณฑ์ 19.5 จะเกิดปัญหาได้
  -- ส่วน DECIMAL(4,1) เก็บ 4 หลักโดยมีทศนิยม 1 ตำแหน่ง ตรงตามที่ใส่เสมอ

  -- ดัชนีนี้ทำให้การค้นแบบ "กล่องนี้ ช่วงเวลานี้" เร็วมาก ซึ่งเป็นรูปแบบการ
  -- ค้นหาเกือบทั้งหมดที่ระบบนี้ใช้ ถ้าไม่มีดัชนี MySQL ต้องไล่อ่านทุกแถว
  INDEX idx_device_ts (device, ts),

  -- กันข้อมูลซ้ำ ถ้ากล่องส่งซ้ำเพราะเน็ตสะดุดแล้วลองใหม่ แถวเดิมจะถูกเขียนทับ
  -- แทนที่จะเพิ่มแถวใหม่ (ดูคำสั่ง ON DUPLICATE KEY UPDATE ใน ingest.php)
  UNIQUE KEY uniq_device_ts (device, ts)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- ------------------------------------------------------------
--  ตารางเหตุการณ์ - หนึ่งแถวต่อหนึ่งช่วงเหตุการณ์ผิดปกติ
-- ------------------------------------------------------------
--  แยกจากตาราง readings ด้วยเหตุผลเดียวกับที่ Firebase แยก node /events ออกมา
--  คือคำถามว่า "มีอะไรผิดปกติเกิดขึ้นบ้าง" ตอบไม่ได้ด้วยการไล่อ่านข้อมูลดิบ
--  หลายหมื่นแถว
CREATE TABLE IF NOT EXISTS events (
  id         BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  device     VARCHAR(32)  NOT NULL,
  started_at DATETIME     NOT NULL,
  ended_at   DATETIME     NULL,             -- NULL = ยังเกิดอยู่ หรือกล่องดับกลางคัน
  status     VARCHAR(24)  NOT NULL,         -- O2 LOW! / GAS ALARM! / SENSOR FAULT / ...

  -- ค่าที่แย่ที่สุดระหว่างเหตุการณ์ หน่วยขึ้นอยู่กับชนิดของเหตุการณ์:
  -- เหตุการณ์ของออกซิเจนเป็น %vol ส่วนเหตุการณ์ก๊าซติดไฟเป็น %LEL
  -- ช่อง status เป็นตัวบอกว่าเป็นหน่วยไหน จึงต้องอ่านคู่กันเสมอ
  peak       DECIMAL(5,1) NULL,
  duration_s INT UNSIGNED NULL,

  INDEX idx_device_started (device, started_at),

  -- กันข้อมูลซ้ำเวลาซิงก์ใหม่ โดยมี status รวมอยู่ในคีย์ด้วย
  --
  -- เดิมคีย์นี้เป็น (device, started_at) เฉยๆ ซึ่งพอเพียงตอนที่กล่องบันทึก
  -- เหตุการณ์เพียงสายเดียว แต่ตอนนี้มันบันทึกอันตรายสองชนิดที่เกิดพร้อมกันได้
  -- และมันเกิดพร้อมกันจริงเมื่อก๊าซที่รั่วเข้ามาไล่ที่ออกซิเจนไปในตัว เหตุการณ์
  -- ทั้งสองจะมีเวลาเริ่มเป็นวินาทีเดียวกัน แล้วอันหลังจะไปทับอันแรกหายไปเงียบๆ
  UNIQUE KEY uniq_device_start (device, started_at, status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- ------------------------------------------------------------
--  ปรับตารางเดิมที่สร้างไว้ก่อนหน้านี้
-- ------------------------------------------------------------
--  คำสั่ง CREATE TABLE IF NOT EXISTS ด้านบนจะข้ามตารางที่มีอยู่แล้วทั้งหมด
--  ตารางที่สร้างไว้ก่อนจึงยังถือคีย์ (device, started_at) แบบเดิมอยู่
--  สองบรรทัดนี้คือทางเดียวที่จะย้ายมาใช้คีย์ใหม่ และรันซ้ำได้ปลอดภัยเช่นกัน
--
--  ไวยากรณ์ IF EXISTS / IF NOT EXISTS ตรงนี้เป็นของ MariaDB ซึ่งเป็นตัวที่มา
--  กับ XAMPP ถ้าใช้ MySQL 8 ให้ตัดคำสองคำนั้นออกแล้วรันทีละบรรทัด
ALTER TABLE events DROP INDEX IF EXISTS uniq_device_start;
ALTER TABLE events ADD UNIQUE KEY IF NOT EXISTS uniq_device_start (device, started_at, status);

-- ------------------------------------------------------------
--  ผู้ใช้เฉพาะงาน - ไม่ใช้ root
-- ------------------------------------------------------------
--  root มีสิทธิ์ลบฐานข้อมูลทั้งเครื่องได้ ส่วนผู้ใช้นี้แตะได้แค่ csmonitor
--  ถ้าสคริปต์ API ถูกเจาะ ความเสียหายจะจำกัดอยู่แค่ฐานข้อมูลนี้เท่านั้น
--  *** เปลี่ยนรหัสผ่านก่อนใช้งานจริง ***
CREATE USER IF NOT EXISTS 'csmon'@'localhost' IDENTIFIED BY 'ChangeMe_2569';
GRANT SELECT, INSERT, UPDATE ON csmonitor.* TO 'csmon'@'localhost';
-- จงใจไม่ให้สิทธิ์ DELETE และ DROP เพราะ API ไม่มีเหตุผลต้องลบอะไรเลย
-- การให้สิทธิ์เท่าที่จำเป็นคือหลัก least privilege
FLUSH PRIVILEGES;
