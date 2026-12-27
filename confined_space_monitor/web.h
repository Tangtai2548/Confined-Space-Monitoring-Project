#pragma once
#include <Arduino.h>
#include "sensors.h"

bool wifiBegin();          // พยายามเชื่อมต่อแบบไม่บล็อก คืนค่า true ถ้าต่ออยู่แล้ว
void wifiLoop();           // เชื่อมต่อใหม่ให้เองเบื้องหลังถ้าสัญญาณหลุด

void webBegin();
void webLoop();

// ส่งค่าที่วัดได้ล่าสุดให้ตัวจัดการ HTTP นำไปแสดง
void webUpdate(const Reading &r, AlarmState alarm, GasState gas);
