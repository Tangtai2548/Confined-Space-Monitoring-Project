#pragma once
#include <Arduino.h>

// หน้า dashboard นี้ถูกส่งออกมาจากหน่วยความจำแฟลชของบอร์ดโดยตรง ทุกอย่างทั้ง
// CSS, JavaScript และตัววาดกราฟ ถูกฝังรวมอยู่ในไฟล์เดียวและทำงานได้ด้วยตัวเอง
// เพราะกล่องอาจอยู่บนฮอตสปอตมือถือที่ไม่มีเส้นทางออกอินเทอร์เน็ต จึงพึ่ง CDN
// ภายนอกไม่ได้เลย
//
// การจัดหน้ายึดตามธรรมเนียมของจอ HMI ในโรงงาน ไม่ได้ยึดตามแฟชั่นของเว็บทั่วไป
// คือใช้พื้นหลังสว่างที่อ่านได้กลางแดด มีแถบสถานะเดียวที่มองข้ามไม่ได้ ตัวเลข
// ขนาดใหญ่แบบความกว้างเท่ากันทุกหลัก และป้ายกำกับสองภาษาไทย/อังกฤษ เพื่อให้
// ทีมบำรุงรักษาทุกคนอ่านได้โดยไม่ต้องผ่านการอบรม

static const char INDEX_HTML[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="th">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Confined Space Monitor</title>
<style>
  :root {
    --bg:#eef1f4; --panel:#ffffff; --line:#c9d1d9; --line2:#e6eaef;
    --text:#11181f; --dim:#5b6773;
    --ok:#0f7a33; --ok-bg:#e6f4ea;
    --warn:#8a5a00; --warn-bg:#fdf3e0;
    --bad:#c02525; --bad-bg:#fdeaea;
    --accent:#0b5fbb;
  }
  @media (prefers-color-scheme: dark) {
    :root {
      --bg:#12171d; --panel:#1b222a; --line:#39434f; --line2:#2a323b;
      --text:#e8eef5; --dim:#9aa7b4;
      --ok:#5fd47f;   --ok-bg:#12331d;
      --warn:#e3b341; --warn-bg:#33280d;
      --bad:#ff6b64;  --bad-bg:#3d1616;
      --accent:#4d9bf0;
    }
  }
  * { box-sizing:border-box; }
  html { -webkit-text-size-adjust:100%; }
  body {
    margin:0; padding:14px; background:var(--bg); color:var(--text);
    font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,
                "Noto Sans Thai","Leelawadee UI",Tahoma,sans-serif;
    font-size:16px; line-height:1.5;
  }
  .wrap { max-width:900px; margin:0 auto; }

  header { display:flex; justify-content:space-between; align-items:center;
           gap:12px; flex-wrap:wrap; margin-bottom:12px; }
  h1 { font-size:19px; margin:0; font-weight:700; letter-spacing:-.01em; }
  h1 small { display:block; font-size:13px; font-weight:400; color:var(--dim); }
  .conn { font-size:13px; color:var(--dim); display:flex; align-items:center; gap:7px; }
  .conn i { width:9px; height:9px; border-radius:50%; background:var(--ok); flex:none; }
  .conn.off i { background:var(--bad); }

  /* Status banner - the one thing a person must be able to read across a room */
  .banner { border-radius:10px; padding:16px 18px; margin-bottom:14px;
            border:2px solid; display:flex; align-items:center; gap:14px; }
  .banner .big { font-size:26px; font-weight:800; letter-spacing:.01em; }
  .banner .note { font-size:14px; opacity:.9; }
  .b-ok   { background:var(--ok-bg);   border-color:var(--ok);   color:var(--ok); }
  .b-warn { background:var(--warn-bg); border-color:var(--warn); color:var(--warn); }
  .b-bad  { background:var(--bad-bg);  border-color:var(--bad);  color:var(--bad);
            animation:pulse 1.2s ease-in-out infinite; }
  @keyframes pulse { 50% { opacity:.55; } }

  .grid { display:grid; grid-template-columns:repeat(auto-fit,minmax(148px,1fr)); gap:12px; }
  .card { background:var(--panel); border:1px solid var(--line); border-radius:10px; padding:14px; }
  .card.hero { grid-column:span 2; }
  @media (max-width:520px) { .card.hero { grid-column:1/-1; } }

  .label { color:var(--dim); font-size:12px; font-weight:600;
           text-transform:uppercase; letter-spacing:.07em; }
  .label span { text-transform:none; letter-spacing:0; font-weight:400; }
  .value { font-weight:700; margin-top:4px; font-variant-numeric:tabular-nums;
           font-size:30px; letter-spacing:-.02em; }
  .hero .value { font-size:62px; line-height:1.1; }
  .unit { font-size:16px; color:var(--dim); margin-left:5px; font-weight:500; }
  .hero .unit { font-size:22px; }
  .na { color:var(--dim); font-weight:400; }
  .range-note { font-size:12px; color:var(--dim); margin-top:6px; }

  section { margin-top:14px; }
  .head { display:flex; justify-content:space-between; align-items:center;
          gap:10px; flex-wrap:wrap; margin-bottom:10px; }
  h2 { font-size:15px; margin:0; font-weight:700; }
  h2 span { font-weight:400; color:var(--dim); font-size:13px; }

  .tabs { display:flex; gap:6px; }
  .tabs button {
    font:inherit; font-size:14px; padding:7px 14px; min-height:38px;
    border:1px solid var(--line); background:var(--panel); color:var(--text);
    border-radius:7px; cursor:pointer;
  }
  .tabs button[aria-pressed="true"] { background:var(--accent); border-color:var(--accent); color:#fff; font-weight:600; }

  canvas { width:100%; height:280px; display:block; }

  .tblwrap { overflow-x:auto; -webkit-overflow-scrolling:touch; }
  table { border-collapse:collapse; width:100%; font-size:15px; }
  th, td { text-align:left; padding:9px 12px; border-bottom:1px solid var(--line2); white-space:nowrap; }
  th { color:var(--dim); font-size:12px; text-transform:uppercase; letter-spacing:.06em; }
  td.num { font-variant-numeric:tabular-nums; font-weight:600; }
  .pill { display:inline-block; padding:2px 9px; border-radius:20px; font-size:12px; font-weight:700; }
  .p-ok  { background:var(--ok-bg);   color:var(--ok);   }
  .p-bad { background:var(--bad-bg);  color:var(--bad);  }
  .p-na  { background:var(--line2);   color:var(--dim);  }

  .btn { display:inline-block; font-size:14px; padding:9px 14px; border-radius:7px;
         border:1px solid var(--line); background:var(--panel); color:var(--text);
         text-decoration:none; font-weight:600; }

  /* ปลายทางการแจ้งเตือน จงใจให้เล็กและอยู่มุม เพราะเป็นการตั้งค่า ไม่ใช่ค่าที่วัดได้
     ไม่ควรมีอะไรบนหน้านี้มาแย่งสายตาไปจากตัวเลขออกซิเจนกับ %LEL
     ยกเว้นสถานะ "ส่งหาคนเดียว" ที่ยังใช้สีคำเตือนแม้ตัวจะเล็ก เพราะถ้าถูกลืมไว้
     กล่องจะดูปกติทุกอย่างแต่มีคนเดียวที่ได้รับสัญญาณเตือน */
  .hdr-right { display:flex; flex-direction:column; align-items:flex-end; gap:2px; }
  .alertline { font-size:11px; color:var(--dim); line-height:1.4; text-align:right; }
  .alertline .one { color:var(--warn); font-weight:600; }

  .safety { margin-top:14px; border:1px solid var(--line); border-left:4px solid var(--warn);
            background:var(--panel); border-radius:8px; padding:12px 14px;
            color:var(--dim); font-size:13px; }
  .safety b { color:var(--text); }
</style>
</head>
<body>
<div class="wrap">

<header>
  <h1>Confined Space Monitor
    <small>เครื่องเฝ้าระวังพื้นที่อับอากาศ</small></h1>
  <div class="hdr-right">
    <div class="conn" id="conn"><i></i><span id="connText">กำลังเชื่อมต่อ…</span></div>
    <div class="alertline" id="alertLine">แจ้งเตือน: กำลังอ่าน…</div>
  </div>
</header>

<div class="banner b-warn" id="banner">
  <div>
    <div class="big" id="bannerText">— — —</div>
    <div class="note" id="bannerNote">รอข้อมูลจากเครื่อง</div>
  </div>
</div>

<div class="grid">
  <div class="card hero">
    <div class="label">Oxygen <span>· ออกซิเจน</span></div>
    <div class="value" id="o2">—<span class="unit">%vol</span></div>
    <div class="range-note">ช่วงปลอดภัย 19.5 – 23.5 %vol</div>
  </div>
  <!-- ก๊าซติดไฟได้การ์ดขนาดเท่าออกซิเจน เพราะเป็นอันตรายคนละชนิดที่มีน้ำหนัก
       เท่ากัน ไม่ใช่ข้อมูลประกอบ ส่วนตัวเลขจาก MQ ด้านล่างเป็นแรงดันดิบซึ่ง
       ไม่มีความหมายในตัวเอง จึงยังอยู่ในการ์ดเล็กตามเดิม -->
  <div class="card hero">
    <div class="label">Combustible <span>· ก๊าซติดไฟ</span></div>
    <div class="value" id="lel">—<span class="unit">%LEL</span></div>
    <div class="range-note" id="lelNote">เกณฑ์อันตราย 10 %LEL</div>
  </div>
  <div class="card">
    <div class="label">Temp <span>· อุณหภูมิ</span></div>
    <div class="value" id="temp">—<span class="unit">°C</span></div>
  </div>
  <div class="card">
    <div class="label">Humidity <span>· ความชื้น</span></div>
    <div class="value" id="hum">—<span class="unit">%RH</span></div>
  </div>
  <div class="card">
    <div class="label">Pressure <span>· ความดัน</span></div>
    <div class="value" id="pres">—<span class="unit">hPa</span></div>
  </div>
  <div class="card">
    <div class="label">MQ-2 <span>· ก๊าซติดไฟ</span></div>
    <div class="value" id="mq2">—</div>
  </div>
  <div class="card">
    <div class="label">MQ-4 <span>· มีเทน</span></div>
    <div class="value" id="mq4">—</div>
  </div>
  <div class="card">
    <div class="label">MQ-7 <span>· CO (ยังไม่ถูกต้อง)</span></div>
    <div class="value" id="mq7">—</div>
  </div>
</div>

<section>
  <div class="head">
    <h2>กราฟย้อนหลัง <span>· Trend</span></h2>
    <div class="tabs" id="tabs">
      <button data-min="5"  aria-pressed="false">5 นาที</button>
      <button data-min="15" aria-pressed="true">15 นาที</button>
      <button data-min="60" aria-pressed="false">1 ชม.</button>
    </div>
  </div>
  <div class="card"><canvas id="chart"></canvas></div>
</section>

<section>
  <div class="head">
    <h2>ประวัติการวัด <span>· History</span></h2>
    <a class="btn" href="/api/csv" download>ดาวน์โหลด CSV</a>
  </div>
  <div class="card" style="padding:0;">
    <div class="tblwrap">
      <table>
        <thead><tr><th>เวลา</th><th>O₂ (%vol)</th><th>สถานะ</th></tr></thead>
        <tbody id="tbody"><tr><td colspan="3" style="color:var(--dim)">กำลังเก็บข้อมูล…</td></tr></tbody>
      </table>
    </div>
  </div>
</section>

<div class="safety">
  <b>ไม่ใช่เครื่องตรวจวัดแก๊สที่ได้รับการรับรอง</b> —
  อุปกรณ์นี้ใช้เฝ้าระวังและบันทึกข้อมูลเท่านั้น
  การอนุญาตเข้าพื้นที่อับอากาศต้องตรวจวัดด้วยเครื่องที่ผ่านการสอบเทียบและได้รับการรับรอง
</div>

</div>

<script>
const MIN_SAFE = 19.5, MAX_SAFE = 23.5;
const TABLE_ROWS = 40;

let hist = null;
let rangeMin = 15;
let lastOk = 0;

// เฟิร์มแวร์รายงานสถานะเป็นภาษาอังกฤษ แต่แถบสถานะต้องเป็นภาษาไทยพร้อมคำแนะนำ
// ที่เข้าใจง่าย เพราะคนที่อ่านหน้านี้อาจไม่ใช่คนที่สร้างมันขึ้นมา
const STATUS = {
  'NORMAL':       ['ปกติ',              'ค่าออกซิเจนอยู่ในช่วงปลอดภัย',                    'b-ok'],
  'WARMING UP':   ['กำลังอุ่นเซนเซอร์',  'รอสักครู่ ค่าที่อ่านได้ยังเชื่อถือไม่ได้',          'b-warn'],
  'O2 LOW!':      ['ออกซิเจนต่ำ',        'อันตราย! ห้ามเข้าพื้นที่ ต้องระบายอากาศก่อน',      'b-bad'],
  'O2 HIGH!':     ['ออกซิเจนสูง',        'อันตราย! เสี่ยงติดไฟ ตรวจสอบแหล่งจ่ายออกซิเจน',   'b-bad'],
  'SENSOR FAULT': ['เซนเซอร์ขัดข้อง',    'อ่านค่าไม่ได้ ตรวจสอบสายและการต่อเซนเซอร์',       'b-bad'],
  'PROBE EXHAUSTED': ['หัววัดหมดอายุ',   'ห้ามใช้ค่านี้ตัดสินใจ ต้องเปลี่ยนหัววัดออกซิเจน',   'b-bad']
};

// สถานะก๊าซติดไฟมาเป็นคนละช่องกับ status เพราะเป็นอันตรายคนละชนิดที่เกิดพร้อมกันได้
// ข้อความตรงกับที่ dashboard บนคลาวด์ใช้ทุกคำ เพื่อให้คนที่เห็นสองหน้านี้คนละเวลา
// ไม่ต้องมานั่งเดาว่าคำที่ต่างกันหมายถึงอันตรายคนละอย่างหรือไม่
const GAS_STATUS = {
  'GAS ALARM!':     ['ก๊าซติดไฟอันตราย',   'เกิน 10 %LEL',                  'b-bad'],
  'GAS WARNING':    ['MQ-2 ผิดปกติ',       'ไม่มีตัวเลข %LEL — หาแหล่งรั่ว', 'b-bad'],
  'LEL UNRELIABLE': ['วัดก๊าซติดไฟไม่ได้', 'ออกซิเจนต่ำเกินกว่าที่เซนเซอร์จะเผาก๊าซได้ — ห้ามถือว่าไม่มีก๊าซ', 'b-bad']
};

const pad2 = n => String(n).padStart(2, '0');

function setCard(id, val, digits, unit) {
  const el = document.getElementById(id);
  if (val === null || val === undefined) {
    el.innerHTML = '<span class="na">ไม่มีข้อมูล</span>';
  } else {
    el.innerHTML = val.toFixed(digits) + '<span class="unit">' + unit + '</span>';
  }
}

function setConn(ok, text) {
  const c = document.getElementById('conn');
  c.className = 'conn' + (ok ? '' : ' off');
  document.getElementById('connText').textContent = text;
}

// การ์ดก๊าซติดไฟ ต้องแยกให้ออกระหว่าง "ไม่มีเซนเซอร์" กับ "มีเซนเซอร์ และวัดได้ว่า
// อากาศสะอาด" ซึ่งเป็นคนละเรื่องกันโดยสิ้นเชิง กล่องที่ไม่มี pellistor จะแสดง
// เลข 0.0 %LEL ค้างไว้ตลอดกาลถ้าไม่แยกสองกรณีนี้ออกจากกัน
function setLel(d) {
  const note = document.getElementById('lelNote');

  // ตัวเลขที่กล่องบอกเองว่าเชื่อไม่ได้ ต้องไม่ถูกแสดงเลย ไม่ใช่แสดงพร้อมคำเตือน
  // เพราะตัวเลขคือสิ่งที่คนอ่านแล้วจำไป ส่วนคำเตือนคือสิ่งที่คนอ่านผ่าน
  if (d.gas === 'LEL UNRELIABLE') {
    document.getElementById('lel').innerHTML = '<span class="na">เชื่อถือไม่ได้</span>';
    note.textContent = 'ออกซิเจนต่ำเกินกว่าที่ pellistor จะเผาก๊าซได้ — ค่าที่วัดจะต่ำกว่าจริง';
    return;
  }

  if (d.lel === null || d.lel === undefined) {
    document.getElementById('lel').innerHTML = '<span class="na">ไม่มีข้อมูล</span>';
    note.textContent = 'ไม่ได้ต่อ VQ21TB / ADS1115';
    return;
  }

  // ตรึงค่าต่ำสุดไว้ที่ศูนย์เฉพาะตอนแสดงผล ด้วยเหตุผลเดียวกับที่หน้าจอ OLED ทำ
  // คือบริดจ์แกว่งอยู่รอบๆ จุดที่ปรับศูนย์ไว้ ค่าติดลบที่กะพริบไปมาจะอ่านดูเหมือน
  // ความผิดปกติ ทั้งที่จริงคืออากาศสะอาด ส่วนตัวเลขมิลลิโวลต์ยังคงเครื่องหมายไว้
  // เพราะเป็นตัวเลขที่ใช้ตอนปรับตั้งศูนย์ ซึ่งเครื่องหมายคือสาระของมัน
  setCard('lel', Math.max(0, d.lel), 1, '%LEL');

  const mv = (d.lelMv === null || d.lelMv === undefined)
           ? '' : ' · ' + (d.lelMv >= 0 ? '+' : '') + d.lelMv.toFixed(2) + ' mV';
  note.textContent = 'เกณฑ์อันตราย 10 %LEL' + mv;
}

// แถบสถานะต้องพูดแทนอันตรายทั้งสองชนิด แต่มีที่ให้พูดได้ครั้งละเรื่องเดียว
// ลำดับการเลือกจึงเป็นลำดับเดียวกับที่หน้าจอ OLED ใช้:
//   อุ่นเครื่อง > ก๊าซระดับอันตราย > สถานะออกซิเจน > ก๊าซระดับเตือน > ปกติ
// ก๊าซระดับอันตรายมาก่อนทุกอย่าง เพราะบรรยากาศที่เข้าใกล้จุดติดไฟเป็นภัยต่อ
// ทุกคนที่อยู่แถวนั้น รวมถึงคนที่จะเข้าไปช่วย ไม่ใช่เฉพาะคนที่อยู่ข้างใน
// ส่วนตัวเลขของทั้งสองอันตรายแสดงครบอยู่แล้วในการ์ดด้านล่าง
function renderBanner(d) {
  const o2  = STATUS[d.status] || [d.status, '', 'b-warn'];
  const gas = GAS_STATUS[d.gas];

  let show;
  if      (d.status === 'WARMING UP') show = o2;
  else if (d.gas === 'GAS ALARM!')    show = gas;
  else if (d.status !== 'NORMAL')     show = o2;
  else if (gas)                       show = gas;
  else                                show = o2;

  document.getElementById('banner').className = 'banner ' + show[2];
  document.getElementById('bannerText').textContent = show[0];

  // สถานะ "วัดก๊าซไม่ได้" เกิดพร้อมออกซิเจนต่ำเสมอตามนิยาม (มันเกิดขึ้นเพราะ
  // ออกซิเจนต่ำ) ถ้าปล่อยให้ลำดับความสำคัญเลือกอันเดียว เรื่องก๊าซจะไม่มีวัน
  // ขึ้นแถบสถานะเลย จึงต่อท้ายเป็นบรรทัดรอง แทนที่จะแย่งหัวข้อกัน
  let note = show[1];
  if (d.gas === 'LEL UNRELIABLE' && show !== GAS_STATUS['LEL UNRELIABLE']) {
    note += ' · วัดก๊าซติดไฟไม่ได้ในสภาพนี้';
  }
  // ต้องบอกว่าสัญญาณค้างอยู่ ไม่งั้นคนจะเห็นคำเตือนคู่กับตัวเลขที่กลับมาปกติแล้ว
  // แล้วสรุปว่ากล่องเสีย ทั้งที่มันกำลังทำสิ่งที่ถูกต้องที่สุดที่มันทำได้
  if (d.gasLatched) note += ' · สัญญาณค้างไว้ กดปุ่มที่ตัวเครื่องค้าง 3 วินาทีเพื่อปลด';
  document.getElementById('bannerNote').textContent = note;
}

// รายการปลายทางการแจ้งเตือน อ่านจากกล่องโดยตรงทุกวินาที ไม่ใช่เขียนตายไว้ในหน้าเว็บ
// เพราะการตั้งค่าอยู่ใน secrets.h ที่ถูกคอมไพล์ฝังไปกับเฟิร์มแวร์ หน้าเว็บที่เขียน
// ข้อความไว้เองจะพูดถูกแค่วันที่เขียน แล้วโกหกตลอดไปหลังจากมีคนแก้ค่าแล้วแฟลชใหม่
function renderAlerts(d) {
  const parts = [];
  if (d.alertLineOne)   parts.push('<span class="one">LINE 1 คน (ทดสอบ)</span>');
  else if (d.alertLine) parts.push('LINE ทุกคน');
  if (d.alertPush)      parts.push('แอป');

  document.getElementById('alertLine').innerHTML =
    'แจ้งเตือน: ' + (parts.length ? parts.join(' · ') : 'ปิดทั้งหมด');
}

async function poll() {
  try {
    const d = await (await fetch('/api/now')).json();
    lastOk = Date.now();
    renderAlerts(d);

    setCard('o2',   d.o2,       1, '%vol');
    setLel(d);
    setCard('temp', d.tempC,    1, '°C');
    setCard('hum',  d.humidity, 1, '%RH');
    setCard('pres', d.pressure, 1, 'hPa');
    // แสดงเป็นอัตราส่วนเมื่อรู้ค่า R0 แล้ว ก่อนหน้านั้นแสดงเป็นแรงดันดิบ
    // และไม่แสดงเป็น ppm ที่กุขึ้นมาโดยเด็ดขาด
    for (const k of ['2', '4', '7']) {
      const ratio = d['mq' + k + 'Ratio'], volts = d['mq' + k + 'Volts'];
      if (ratio !== null) setCard('mq' + k, ratio, 2, 'Rs/R0');
      else                setCard('mq' + k, volts, 2, 'V');
    }

    renderBanner(d);

    const up = d.uptime;
    setConn(true, 'ออนไลน์ · สัญญาณ ' + d.rssi + ' dBm · เปิดมา ' +
                  pad2(Math.floor(up / 3600)) + ':' + pad2(Math.floor(up / 60) % 60));
  } catch (e) {
    setConn(false, 'ขาดการเชื่อมต่อ — กำลังลองใหม่');
  }
}

async function pollHistory() {
  try {
    hist = await (await fetch('/api/history')).json();
    draw();
    fillTable();
  } catch (e) { /* keep the last good view on a dropped poll */ }
}

// แสดงเป็นเวลานาฬิกาจริงเมื่อได้เวลามาแล้ว ก่อนหน้านั้นแสดงเป็นอายุของข้อมูล
// นับถอยหลังจากปัจจุบันแทน
function stampAt(i) {
  const n = hist.o2.length;
  const ageSec = (n - 1 - i) * hist.dt;
  if (hist.tLast) {
    const d = new Date((hist.tLast - ageSec) * 1000);
    return pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds());
  }
  return '-' + pad2(Math.floor(ageSec / 60)) + ':' + pad2(ageSec % 60);
}

// เอาเฉพาะตัวอย่างล่าสุด เรียงจากเก่าไปใหม่ ตามช่วงเวลาที่เลือกไว้
function windowStart() {
  if (!hist) return 0;
  const want = Math.ceil(rangeMin * 60 / hist.dt);
  return Math.max(0, hist.o2.length - want);
}

function fillTable() {
  const tb = document.getElementById('tbody');
  if (!hist || !hist.o2.length) return;

  const rows = [];
  for (let i = hist.o2.length - 1; i >= 0 && rows.length < TABLE_ROWS; i--) {
    const v = hist.o2[i];
    let pill;
    if (v === null)            pill = '<span class="pill p-na">ไม่มีข้อมูล</span>';
    else if (v < MIN_SAFE)     pill = '<span class="pill p-bad">ต่ำ</span>';
    else if (v > MAX_SAFE)     pill = '<span class="pill p-bad">สูง</span>';
    else                       pill = '<span class="pill p-ok">ปกติ</span>';
    rows.push('<tr><td>' + stampAt(i) + '</td><td class="num">' +
              (v === null ? '—' : v.toFixed(1)) + '</td><td>' + pill + '</td></tr>');
  }
  tb.innerHTML = rows.join('');
}

function draw() {
  const cv = document.getElementById('chart');
  // วาดใหม่ตามความหนาแน่นพิกเซลจริงของอุปกรณ์ มิฉะนั้นเส้นกราฟจะเบลอบนมือถือ
  const dpr = window.devicePixelRatio || 1;
  const w = cv.clientWidth, h = cv.clientHeight;
  cv.width = w * dpr; cv.height = h * dpr;
  const c = cv.getContext('2d');
  c.scale(dpr, dpr);
  c.clearRect(0, 0, w, h);

  const css = getComputedStyle(document.documentElement);
  const cLine = css.getPropertyValue('--line2').trim();
  const cDim  = css.getPropertyValue('--dim').trim();
  const cBad  = css.getPropertyValue('--bad').trim();
  const cAcc  = css.getPropertyValue('--accent').trim();

  c.font = '12px sans-serif';

  if (!hist || hist.o2.length < 2) {
    c.fillStyle = cDim;
    c.fillText('กำลังเก็บข้อมูล…', 12, 26);
    return;
  }

  const start = windowStart();
  const pts = hist.o2.slice(start);
  const valid = pts.filter(v => v !== null);
  if (valid.length < 2) { c.fillStyle = cDim; c.fillText('ยังไม่มีข้อมูลที่ใช้ได้', 12, 26); return; }

  // ปรับสเกลอัตโนมัติ แต่ห้ามแคบกว่าช่วง 1% เพราะเส้นกราฟที่ราบเรียบในอากาศนิ่ง
  // จะถูกขยายจนกลายเป็นสัญญาณรบกวนที่ไม่มีความหมาย
  let lo = Math.min(...valid), hi = Math.max(...valid);
  if (hi - lo < 1) { const m = (hi + lo) / 2; lo = m - 0.5; hi = m + 0.5; }
  // ต้องคงเส้นเกณฑ์ 19.5% ไว้ในกรอบเสมอ เพราะระยะห่างระหว่างเส้นกราฟกับเส้นนี้
  // คือสาระทั้งหมดของกราฟ
  lo = Math.min(lo, MIN_SAFE - 0.3);
  const padY = (hi - lo) * 0.12; lo -= padY; hi += padY;

  const L = 46, R = 12, T = 12, B = 28;
  const pw = w - L - R, ph = h - T - B;
  const X = i => L + (pts.length === 1 ? 0 : (i / (pts.length - 1)) * pw);
  const Y = v => T + (1 - (v - lo) / (hi - lo)) * ph;

  c.strokeStyle = cLine; c.fillStyle = cDim; c.lineWidth = 1;
  for (let i = 0; i <= 4; i++) {
    const v = lo + (hi - lo) * i / 4, y = Y(v);
    c.beginPath(); c.moveTo(L, y); c.lineTo(L + pw, y); c.stroke();
    c.fillText(v.toFixed(1), 6, y + 4);
  }

  // 19.5 % oxygen-deficiency limit
  c.save();
  c.strokeStyle = cBad; c.setLineDash([6, 4]); c.lineWidth = 1.5;
  c.beginPath(); c.moveTo(L, Y(MIN_SAFE)); c.lineTo(L + pw, Y(MIN_SAFE)); c.stroke();
  c.restore();
  c.fillStyle = cBad;
  c.fillText('19.5 ขั้นต่ำ', L + 4, Y(MIN_SAFE) - 5);

  // เส้นกราฟจะขาดตรงช่วงที่ข้อมูลหายไป ไม่ลากเชื่อมข้ามไป เพราะช่องว่างคือ
  // บันทึกที่ซื่อตรงของช่วงเวลาที่ไม่มีค่าที่เชื่อถือได้
  c.strokeStyle = cAcc; c.lineWidth = 2.5;
  c.lineJoin = 'round';
  c.beginPath();
  let pen = false;
  pts.forEach((v, i) => {
    if (v === null) { pen = false; return; }
    if (pen) c.lineTo(X(i), Y(v)); else { c.moveTo(X(i), Y(v)); pen = true; }
  });
  c.stroke();

  c.fillStyle = cDim;
  c.fillText(stampAt(start), L, h - 8);
  const nowLbl = 'ล่าสุด ' + stampAt(hist.o2.length - 1);
  c.fillText(nowLbl, L + pw - c.measureText(nowLbl).width, h - 8);
}

document.getElementById('tabs').addEventListener('click', e => {
  const b = e.target.closest('button');
  if (!b) return;
  rangeMin = +b.dataset.min;
  [...e.currentTarget.children].forEach(x => x.setAttribute('aria-pressed', x === b));
  draw(); fillTable();
});

window.addEventListener('resize', draw);

// แจ้งเตือนว่ากล่องหยุดส่งข้อมูล แม้ว่าคำสั่ง fetch เองจะยังไม่โยนข้อผิดพลาดออกมา
setInterval(() => {
  if (lastOk && Date.now() - lastOk > 6000) setConn(false, 'ไม่ตอบสนอง — ตรวจสอบเครื่อง');
}, 2000);

poll(); pollHistory();
setInterval(poll, 1000);
setInterval(pollHistory, 5000);
</script>
</body>
</html>
)HTML";
