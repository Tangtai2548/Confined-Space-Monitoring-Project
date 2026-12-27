// Service worker for the Confined Space Monitor PWA.
//
// Named OneSignalSDKWorker.js because that is the filename OneSignal looks for
// by default. Calling it sw.js and pointing OneSignal at it instead requires a
// matching setting in their dashboard, and a mismatch there fails silently:
// the page looks fine, permission is granted, and no subscription is ever
// created. Matching their default removes that failure mode entirely - this is
// still this app's own worker, doing its own caching, and it happens to carry
// the name OneSignal expects.
//
// It caches the app shell only - never sensor readings. Serving a stale gas
// measurement from cache would be worse than showing nothing at all on a
// safety device, so every Firebase request goes to the network and is allowed
// to fail; the page already knows how to display "no data".

// *** ต้องเปลี่ยนเลขนี้ทุกครั้งที่แก้ index.html แล้วจะ deploy ***
//
// ชื่อ cache คือสิ่งเดียวที่บอก service worker ว่ามีของใหม่ ถ้าไม่เปลี่ยน
// เครื่องที่เคยเปิดหน้านี้จะได้ไฟล์เดิมจาก cache ต่อไปเรื่อยๆ แม้ Netlify
// จะมีไฟล์ใหม่แล้วก็ตาม - อาการคือ "แก้แล้วแต่บนมือถือยังเป็นของเก่า"
//
// v3: เพิ่มแท็บหลัก, หน้ารายงานสรุป, แผงแอดมิน, บรรทัดบอกปลายทางการแจ้งเตือน
// v16: กราฟข้อมูลย้อนหลังเปลี่ยนเป็นสเกลแกน y แบบช่องละเท่ากันทุกครั้ง
// v17: ลากเพื่อซูมแกนเวลา/แกนค่า · แก้เส้นบอกตำแหน่งเยื้องจากเมาส์ 15 px
// v18: นาฬิกาปัจจุบันบนแถบล่าง · ถอดคำอธิบายวิธีซูมใต้กราฟออก
// v19: แก้บั๊กกราฟไม่อัปเดตเมื่อเปิดหน้าค้างไว้ (ด่านกันโหลดซ้ำดักรอบรีเฟรช)
// v20: งาน 18 ต.ค. - ปิดเสียงบัซเซอร์จากแผงแอดมิน · หมายเหตุอุณหภูมิวัดในกล่อง
//      (รวมงานเดือน ก.ย.-ต.ค. ที่ยังไม่เคย bump มาด้วย)
// v21: แผงแอดมินบอกสถานะปัจจุบันของทุกช่องทางแจ้งเตือน
// v22: หน้าสุขภาพเครื่อง · เปลี่ยนชื่อแท็บเป็นผังอุปกรณ์ · ถอดมองภายใน
// v23: ผังอุปกรณ์แสดงสเปก · ป้ายชี้เฉพาะชิ้นที่เห็นจากข้างนอก · ถอดหน้าสุขภาพ
// v24: ค่าของชิ้นที่อยู่ในกล่องแสดงเป็นบล็อกใต้ภาพ (ไม่มีเส้นโยง)
// v25: รายงานสรุปเลือกช่วงเวลาเองได้ (วันที่+เวลา) · ช่วงย่อยปรับตามความยาวช่วง
// v26: รายงานสรุปมีกราฟเส้นย้อนหลัง (ติดไปใน PDF ด้วย) · ซ่อนช่องเลือกช่วงตอนพิมพ์
// v27: กราฟเส้นในรายงานโผล่เฉพาะตอนพิมพ์ PDF — บนจอไม่แสดง
// v28: ถอดแท็บ "ผังอุปกรณ์" (มุมมอง 3D) ออกทั้งหมด
// v29: หน้าภาพรวมมีหน้าปัดเกจของออกซิเจนและก๊าซติดไฟใต้ตัวเลข
// v30: ย้ายตัวเลขเข้าไปอยู่กลางหน้าปัด แทนที่จะอยู่เหนือหน้าปัด
// v31: คำเตือนนาฬิกาย้ายออกจากกราฟ · หน้าข้อมูลย้อนหลังเลือกช่วงเวลาเองได้
// v32: หน้าปัดเป็นสีแดงทันทีที่พ้นเกณฑ์ ไม่มีแถบสีส้มคั่นอีก
const CACHE = 'csmonitor-shell-v32';

const SHELL = [
  './',
  './index.html',
  './manifest.webmanifest',
  './icon-192.png',
  './icon-512.png',
];

self.addEventListener('install', (e) => {
  // Take over straight away so an updated shell does not wait for every tab
  // to close first - important when the fix being shipped is to an alarm view.
  self.skipWaiting();
  e.waitUntil(caches.open(CACHE).then((c) => c.addAll(SHELL)));
});

self.addEventListener('activate', (e) => {
  e.waitUntil(
    caches.keys()
      .then((keys) => Promise.all(keys.filter((k) => k !== CACHE).map((k) => caches.delete(k))))
      .then(() => self.clients.claim())
  );
});

self.addEventListener('fetch', (e) => {
  const url = new URL(e.request.url);

  // Anything that is not our own shell - above all the Firebase database - is
  // left entirely alone. No caching, no fallback, no interception.
  if (url.origin !== self.location.origin) return;
  if (e.request.method !== 'GET') return;

  // Network-first for the shell as well, so a redeployed page is picked up on
  // the next load; the cache is only the offline safety net.
  e.respondWith(
    fetch(e.request)
      .then((res) => {
        const copy = res.clone();
        caches.open(CACHE).then((c) => c.put(e.request, copy));
        return res;
      })
      .catch(() => caches.match(e.request).then((hit) => hit || caches.match('./index.html')))
  );
});

// Tapping an alarm notification should bring the existing window forward
// rather than opening a second copy of the dashboard.
self.addEventListener('notificationclick', (e) => {
  e.notification.close();
  e.waitUntil(
    self.clients.matchAll({ type: 'window', includeUncontrolled: true }).then((list) => {
      for (const c of list) if ('focus' in c) return c.focus();
      if (self.clients.openWindow) return self.clients.openWindow('./index.html');
    })
  );
});

// OneSignal's push handling is pulled into THIS worker rather than letting it
// register a second one: only one service worker can control a scope, so two
// would fight over it and the loser's features would silently stop working.
//
// The SDK is served from THIS origin rather than OneSignal's CDN, and that is
// not a style choice. A failed importScripts aborts the whole worker install -
// measured, not assumed: with the CDN unreachable the shell cache came up
// empty every time, and neither a try/catch nor moving this to the end of the
// file prevented it. Loading from our own origin means the import can only
// fail when the site itself is unreachable, in which case there is nothing to
// install anyway.
//
// Trade-off: the file is a pinned copy, so it does not pick up OneSignal's
// updates. Re-download it from
//   https://cdn.onesignal.com/sdks/web/v16/OneSignalSDK.sw.js
// if push ever stops working after an SDK change.
importScripts('./OneSignalSDK.sw.js');
