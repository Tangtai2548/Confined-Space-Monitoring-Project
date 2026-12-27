# ตั้งค่า Firebase — ดูค่าจากที่ไหนก็ได้

> ทำไมต้องใช้ cloud: กล่องอยู่บนเน็ตมือถือซึ่งใช้ **CGNAT** คุณไม่มี public IP เป็นของตัวเอง
> จึงเปิด port ให้เข้าจากข้างนอกไม่ได้เลย ทางเดียวคือให้กล่อง **ส่งข้อมูลออก** ไปที่ cloud
> แล้วเราเปิดดูจาก cloud แทน

**ผมทำโค้ดไว้ให้ครบแล้ว คุณแค่สร้างโปรเจ็คแล้ววางค่า 2 ตัว** — ผมสร้างบัญชี Google
หรือ login แทนคุณไม่ได้ ต้องทำเอง

---

## ขั้นที่ 1 — สร้าง Firebase project

1. เข้า <https://console.firebase.google.com> แล้ว login ด้วย Google
2. กด **Add project** ตั้งชื่อ เช่น `csmonitor` → กด Continue ไปเรื่อยๆ
   (Google Analytics จะเปิดหรือปิดก็ได้ ไม่ได้ใช้)

## ขั้นที่ 2 — สร้าง Realtime Database

1. เมนูซ้าย **Build › Realtime Database** → **Create Database**
2. เลือก location — แนะนำ **Singapore (asia-southeast1)** เพราะใกล้ไทยที่สุด หน่วงต่ำสุด
3. เลือก **Start in locked mode** (เดี๋ยวเราตั้ง rules เองในขั้นที่ 4)
4. จะได้ URL หน้าตาแบบนี้ — **ก๊อปเก็บไว้**

   ```
   https://csmonitor-xxxxx-default-rtdb.asia-southeast1.firebasedatabase.app
   ```

## ขั้นที่ 3 — เอา database secret

1. กดรูป **เฟือง ⚙ ข้างๆ Project Overview** → **Project settings**
2. แท็บ **Service accounts** → เมนูย่อย **Database secrets**
3. จะเห็นค่ายาวๆ ให้กด **Show** แล้วก๊อปเก็บไว้

> **ถ้าหา Database secrets ไม่เจอ** — Google ซ่อนเมนูนี้ในบางโปรเจ็คใหม่เพราะถือว่าเป็นของเก่า
> **บอกผมได้เลย** ผมจะเปลี่ยนโค้ดไปใช้วิธีอื่น (Firebase Auth แบบ anonymous) แทนให้

## ขั้นที่ 4 — ตั้ง Rules

ที่ **Realtime Database › แท็บ Rules** วางทับของเดิมด้วยอันนี้ แล้วกด **Publish**

```json
{
  "rules": {
    ".read": true,
    ".write": false
  }
}
```

**อ่านตรงนี้ก่อน — สำคัญ:**

- `".write": false` **ไม่ได้ห้าม ESP32 เขียน** เพราะ database secret มีสิทธิ์ระดับ admin
  ซึ่งข้ามกฎนี้ไปเลย แต่มัน **ห้ามคนอื่นเขียน** ซึ่งเป็นสิ่งที่เราต้องการ
- `".read": true` แปลว่า **ใครก็ตามที่รู้ URL เปิดดูข้อมูลได้** โดยไม่ต้อง login
  ทำแบบนี้เพื่อให้หน้าเว็บไม่ต้องฝัง secret (ถ้าฝังใน HTML คนอื่นก็เห็นแล้วเขียนทับข้อมูลได้)
  ข้อมูลที่เปิดเผยมีแค่ค่า O₂ กับเวลา — ยอมรับได้สำหรับโปรเจ็คนักศึกษา
  **แต่ถ้าจะติดตั้งจริงในโรงไฟฟ้า ต้องเปลี่ยนเป็น Firebase Auth**

## ขั้นที่ 5 — ใส่ค่าลง firmware

เปิด [`confined_space_monitor/secrets.h`](confined_space_monitor/secrets.h) แก้ 2 บรรทัด

```c
// เอา https:// ออก และห้ามมี / ปิดท้าย
#define FIREBASE_HOST "csmonitor-xxxxx-default-rtdb.asia-southeast1.firebasedatabase.app"
#define FIREBASE_AUTH "ค่า database secret ที่ก๊อปมาจากขั้นที่ 3"
```

แล้ว **อัปโหลดใหม่** เปิด Serial Monitor ควรเห็น

```
[fb  ] pushing to csmonitor-xxxxx-default-rtdb.asia-southeast1.firebasedatabase.app
```

ถ้ายังขึ้น `[fb ] disabled` แปลว่ายังแก้ `secrets.h` ไม่ครบ

> **ต้องตั้ง Partition Scheme ด้วย** — ใน Arduino IDE ไปที่
> **Tools › Partition Scheme › Huge APP (3MB No OTA/1MB SPIFFS)**
> ไม่งั้นโค้ดที่มี TLS จะกินพื้นที่ถึง 88% ซึ่งเหลือที่ให้ MQ sensors น้อยเกินไป

## ขั้นที่ 6 — ใส่ค่าลงหน้าเว็บ

เปิด [`web/index.html`](web/index.html) หาบรรทัดที่มีคอมเมนต์ `แก้ 2 บรรทัดนี้` แล้วแก้

```js
const FIREBASE_HOST = "csmonitor-xxxxx-default-rtdb.asia-southeast1.firebasedatabase.app";
const DEVICE        = "csmonitor";
```

**หน้าเว็บไม่ต้องใส่ secret** — มันอ่านอย่างเดียว ตาม rules ที่ตั้งไว้

จากนั้น **ดับเบิลคลิกเปิดไฟล์ได้เลย** ใช้งานได้ทันทีจากทุกที่ที่มีเน็ต
(หน้าเว็บดึงข้อมูลจาก Firebase ตรงๆ ไม่ต้องมี server)

---

## ถ้าอยากได้ URL จริงให้คนอื่นเปิดดูได้ (Firebase Hosting)

เครื่องนี้ไม่มี Node.js ซึ่ง Firebase CLI ต้องใช้ มี 2 ทาง:

1. **โหลด Firebase CLI แบบ standalone** (ไฟล์ .exe เดี่ยว ไม่ต้องลง Node) จาก
   <https://firebase.tools/bin/win/instant/latest> แล้วรัน `firebase login` → `firebase init hosting` → `firebase deploy`
   **บอกผมได้ถ้าอยากให้ช่วยตรงนี้** (แต่ตอน login ต้องคุณกดเอง ผมใส่รหัส Google ให้ไม่ได้)
2. **ลากไฟล์ไปวางที่ <https://app.netlify.com/drop>** — ง่ายสุด ได้ URL ใน 10 วินาที ไม่ต้องลงอะไร

---

## โครงสร้างข้อมูลใน Firebase

```
devices/
  csmonitor/
    current/                 <- อัปเดตทุก 5 วินาที (หน้าเว็บฟังแบบ realtime)
      o2: 20.1
      status: "NORMAL"
      ts: 1752648123
      rssi: -51
      uptime: 8321
    history/
      1752648120: 20.1       <- key คือ epoch seconds, เขียนทุก 30 วินาที
      1752648150: 20.0
```

**history ทำไมเป็น 30 วินาที ไม่ใช่ 5 วินาที** — ทุกจุดคือข้อมูลที่อยู่ในฐานข้อมูลถาวร
ที่ 30 วิ. = ~2,880 จุด/วัน (~86,000/เดือน) ซึ่งอยู่ในโควต้าฟรีสบายๆ
ถ้าใช้ 5 วิ. จะเป็น ~17,000 จุด/วัน แก้ได้ที่ `FIREBASE_HISTORY_INTERVAL_MS` ใน `config.h`

**ข้อมูลไม่ถูกลบเอง** — ถ้ารันยาวๆ ต้องเข้าไปลบ node `history` เองใน console เป็นระยะ
(ยังไม่ได้ทำ auto-prune ให้)

---

## ข้อควรระวังที่ต้องเขียนในรายงาน

| ประเด็น | รายละเอียด |
|---|---|
| **ข้อมูลเปิดสาธารณะ** | ใครรู้ URL ก็อ่านได้ ยอมรับได้ในเชิงต้นแบบ ไม่เหมาะกับงานจริง |
| **secret ฝังใน firmware** | ใครดึง flash ออกมาได้ ก็ได้สิทธิ์ admin ของ database |
| **ไม่ตรวจสอบใบรับรอง TLS** | โค้ดใช้ `setInsecure()` เพราะถ้า pin ใบรับรองไว้ พอมันหมดอายุกล่องจะส่งข้อมูลไม่ได้โดยไม่มีสาเหตุที่มองเห็น |
| **นโยบายเครือข่ายของ EGAT** | เครือข่าย OT ของโรงไฟฟ้าน่าจะไม่ยอมให้อุปกรณ์ยิงข้อมูลออก cloud ภายนอก **ควรถามพี่เลี้ยงและฝ่าย IT ตั้งแต่ตอนนี้** อาจต้องเปลี่ยนไปใช้ MQTT broker ในวง LAN แทน |
