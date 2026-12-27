#!/usr/bin/env python3
"""ดึงข้อมูลจาก Firebase มาเก็บลง MySQL

ทำไมต้องมีสคริปต์นี้
--------------------
เครือข่ายของ กฟผ. แยก EGAT-IoT (ที่กล่อง ESP32 ต้องใช้) ออกจาก EGAT-Guest
(ที่คอมใช้ได้) อย่างสิ้นเชิง สองเครื่องนี้ ping หากันไม่เจอ กล่องจึงส่งข้อมูล
มาที่ API บนคอมโดยตรงไม่ได้

แต่ทั้งสองเครื่อง "ออกอินเทอร์เน็ตได้" เหมือนกัน (พิสูจน์แล้วจากการที่กล่อง
ส่งข้อมูลขึ้น Firebase สำเร็จตลอด) จึงใช้ Firebase เป็นจุดนัดพบแทน

    ESP32 ──► Firebase ◄── สคริปต์นี้ ──► MySQL

ผลพลอยได้ที่สำคัญ: ไม่ต้องแก้เฟิร์มแวร์เลยแม้แต่บรรทัดเดียว และดึงข้อมูลเก่า
ที่สะสมใน Firebase อยู่แล้วย้อนหลังได้ทั้งหมดในการรันครั้งแรก

ทำไมส่งผ่าน API แทนที่จะเขียน MySQL ตรงๆ
------------------------------------------
สคริปต์นี้ POST ไปที่ ingest.php บนเครื่องเดียวกัน แทนที่จะต่อ MySQL โดยตรง
ด้วยเหตุผลสองข้อ:
  1. ใช้โค้ดตรวจสอบข้อมูล กันข้อมูลซ้ำ และกัน SQL injection ที่เขียนและทดสอบ
     ไว้แล้วซ้ำได้ทันที ไม่ต้องเขียนตรรกะเดิมสองรอบให้มีโอกาสไม่ตรงกัน
  2. ใช้แต่ไลบรารีมาตรฐานของ Python (urllib, json) ไม่ต้อง pip install
     ไดรเวอร์ MySQL ให้ยุ่งยาก

วิธีใช้
------
    python sync_firebase.py              ซิงก์ข้อมูลใหม่ตั้งแต่ครั้งก่อน
    python sync_firebase.py --all        ดึงย้อนหลังทั้งหมดเท่าที่ Firebase มี
    python sync_firebase.py --loop 60    ทำงานค้างไว้ ซิงก์ทุก 60 วินาที
"""

import argparse
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

# ---------------- ตั้งค่า ----------------
FIREBASE = "https://csmonitor-d2dad-default-rtdb.asia-southeast1.firebasedatabase.app"
DEVICE   = "csmonitor"
API_BASE = "http://localhost/csmonitor/api"
# token อ่านจากตัวแปรสภาพแวดล้อม ไม่ฝังไว้ในไฟล์ เพราะไฟล์นี้ขึ้น GitHub
#   Windows : set CSM_API_TOKEN=ค่าเดียวกับ API_TOKEN ใน config.php
#   Linux   : export CSM_API_TOKEN=...
API_TOKEN = os.environ.get("CSM_API_TOKEN", "")
if not API_TOKEN:
    raise SystemExit("ยังไม่ได้ตั้ง CSM_API_TOKEN - ดูคำอธิบายข้างบน")

# เก็บ epoch ล่าสุดที่ซิงก์ไปแล้ว เพื่อให้รันครั้งถัดไปไม่ต้องดึงซ้ำทั้งหมด
STATE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), ".sync_state.json")

# Firebase จำกัดจำนวนที่ดึงได้ต่อครั้ง ค่านี้ครอบคลุมข้อมูลราวหนึ่งวัน
# ที่ความถี่ 30 วินาทีต่อจุด
FETCH_LIMIT = 5000


def fetch_json(url, timeout=30):
    """ดึง JSON จาก URL คืนค่า None เมื่อไม่มีข้อมูล"""
    req = urllib.request.Request(url, headers={"Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def fetch_series(node, limit):
    """ดึง node ที่เก็บข้อมูลแบบ key เป็น epoch คืนเป็น dict {epoch: value}"""
    q = urllib.parse.urlencode({"orderBy": '"$key"', "limitToLast": limit})
    url = f"{FIREBASE}/devices/{DEVICE}/{node}.json?{q}"
    try:
        data = fetch_json(url)
    except urllib.error.HTTPError as e:
        print(f"  ! ดึง {node} ไม่ได้: HTTP {e.code}")
        return {}
    if not isinstance(data, dict):
        return {}
    out = {}
    for k, v in data.items():
        try:
            out[int(k)] = v
        except (TypeError, ValueError):
            continue          # key ที่ไม่ใช่ตัวเลข = ข้อมูลเสีย ข้ามไป
    return out


def post_api(path, payload):
    """ส่ง POST ไปที่ API คืน (สำเร็จหรือไม่, ข้อความ)"""
    body = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        f"{API_BASE}/{path}", data=body, method="POST",
        headers={"Content-Type": "application/json", "X-Token": API_TOKEN},
    )
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            return True, r.status
    except urllib.error.HTTPError as e:
        return False, f"HTTP {e.code}: {e.read().decode('utf-8', 'replace')[:160]}"
    except Exception as e:
        return False, str(e)


def load_state():
    try:
        with open(STATE_FILE, "r", encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return {}


def save_state(state):
    with open(STATE_FILE, "w", encoding="utf-8") as f:
        json.dump(state, f)


def sync_readings(since):
    """ซิงก์ค่าที่วัดได้ คืน epoch ล่าสุดที่ส่งสำเร็จ"""
    o2   = fetch_series("history", FETCH_LIMIT)
    lel  = fetch_series("historyLel", FETCH_LIMIT)

    # รวมสอง node เข้าด้วยกันด้วย epoch เพราะทั้งคู่ใช้ key เดียวกัน
    # (เฟิร์มแวร์เขียนทั้งสองในจังหวะเดียวกัน) node ไหนไม่มีค่าก็เป็น None
    epochs = sorted(set(o2) | set(lel))
    todo = [e for e in epochs if e > since]
    if not todo:
        print("  ค่าที่วัดได้: ไม่มีข้อมูลใหม่")
        return since

    sent = failed = 0
    newest = since
    for e in todo:
        payload = {
            "device": DEVICE,
            "ts": e,
            "o2":  o2.get(e),
            "lel": lel.get(e),
            "status": "",          # history เก็บแค่ตัวเลข ไม่มีสถานะ
        }
        ok, msg = post_api("ingest.php", payload)
        if ok:
            sent += 1
            newest = max(newest, e)
        else:
            failed += 1
            if failed <= 3:
                print(f"  ! ส่ง epoch {e} ไม่สำเร็จ: {msg}")
            if failed > 20:
                print("  ! ล้มเหลวเกิน 20 ครั้ง หยุดรอบนี้ก่อน")
                break

    print(f"  ค่าที่วัดได้: ส่งสำเร็จ {sent} รายการ, ล้มเหลว {failed}")
    return newest


def sync_events():
    """ซิงก์บันทึกเหตุการณ์

    ไม่ใช้ตัวนับ since เหมือน readings เพราะเหตุการณ์ที่ยังไม่จบจะถูกเขียนซ้ำ
    ใน Firebase เรื่อยๆ จนกว่าจะจบ ถ้าข้ามไปเพราะเคยซิงก์แล้ว เวลาสิ้นสุดจะไม่
    ถูกเติมลงฐานข้อมูล ฝั่ง API ใช้ ON DUPLICATE KEY UPDATE อยู่แล้ว การส่งซ้ำ
    จึงเป็นการอัปเดตแถวเดิม ไม่เกิดข้อมูลซ้ำ
    """
    q = urllib.parse.urlencode({"orderBy": '"$key"', "limitToLast": 500})
    try:
        data = fetch_json(f"{FIREBASE}/devices/{DEVICE}/events.json?{q}")
    except urllib.error.HTTPError as e:
        print(f"  ! ดึงเหตุการณ์ไม่ได้: HTTP {e.code}")
        return
    if not isinstance(data, dict) or not data:
        print("  เหตุการณ์: ไม่มีข้อมูล")
        return

    sent = failed = 0
    for _, ev in sorted(data.items()):
        if not isinstance(ev, dict):
            continue
        ok, msg = post_api("ingest_event.php", {
            "device": DEVICE,
            "start":  ev.get("start"),
            "end":    ev.get("end") or 0,
            "status": ev.get("status", ""),
            "peak":   ev.get("peak"),
        })
        if ok:
            sent += 1
        else:
            failed += 1
            if failed <= 3:
                print(f"  ! ส่งเหตุการณ์ไม่สำเร็จ: {msg}")

    print(f"  เหตุการณ์: ส่งสำเร็จ {sent} รายการ, ล้มเหลว {failed}")


def run_once(full):
    state = load_state()
    since = 0 if full else int(state.get("last_epoch", 0))
    if full:
        print("โหมดดึงย้อนหลังทั้งหมด")
    print(f"[{time.strftime('%H:%M:%S')}] เริ่มซิงก์ (ตั้งแต่ epoch {since})")

    newest = sync_readings(since)
    sync_events()

    if newest > since:
        state["last_epoch"] = newest
        save_state(state)
    print(f"[{time.strftime('%H:%M:%S')}] เสร็จ\n")


def main():
    ap = argparse.ArgumentParser(description="ดึงข้อมูลจาก Firebase มาเก็บลง MySQL")
    ap.add_argument("--all", action="store_true", help="ดึงย้อนหลังทั้งหมด ไม่สนตัวนับเดิม")
    ap.add_argument("--loop", type=int, metavar="วินาที", help="ทำงานค้างไว้ ซิงก์ตามรอบเวลา")
    args = ap.parse_args()

    if args.loop:
        print(f"ทำงานแบบวนรอบทุก {args.loop} วินาที (กด Ctrl+C เพื่อหยุด)\n")
        full = args.all
        try:
            while True:
                run_once(full)
                full = False        # ดึงย้อนหลังทั้งหมดเฉพาะรอบแรก
                time.sleep(args.loop)
        except KeyboardInterrupt:
            print("หยุดแล้ว")
    else:
        run_once(args.all)


if __name__ == "__main__":
    sys.exit(main())
