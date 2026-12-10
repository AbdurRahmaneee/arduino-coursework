// VIN / battery power test for the UNO R4 WiFi
// Shows on the LED matrix how far start-up gets, so it works without a computer:
//   1  -> board is running (matrix works)
//   2  -> MPU6050 + QMC5883L found on I2C     (E = sensor not found, carries on anyway)
//   w  -> trying to connect to Wi-Fi (stays here if Wi-Fi can't connect)
//   3  -> Wi-Fi connected
// After that the top-right pixel blinks every half second: the sketch is alive.
// No Serial is used, so nothing depends on USB.

#include <Wire.h>
#include <WiFiS3.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <QMC5883LCompass.h>
#include "ArduinoGraphics.h"     // must come before Arduino_LED_Matrix.h
#include "Arduino_LED_Matrix.h"
#include "secrets.h"

ArduinoLEDMatrix matrix;
Adafruit_MPU6050 mpu;
QMC5883LCompass compass;

char stage = ' ';
bool beat = false;

void show(char c, bool heartbeat = false) {
  stage = c;
  matrix.beginDraw();
  matrix.clear();
  matrix.stroke(0xFFFFFFFF);
  matrix.textFont(Font_5x7);
  matrix.beginText(3, 1, 0xFFFFFF);
  matrix.print(c);
  matrix.endText();
  if (heartbeat) matrix.point(11, 0);
  matrix.endDraw();
}

void setup() {
  matrix.begin();
  show('1');
  delay(1500);

  Wire.begin();
  bool ok = mpu.begin();
  if (ok) {
    mpu.setI2CBypass(true);
    compass.init();
  }
  show(ok ? '2' : 'E');
  delay(1500);

  show('w');
  while (WiFi.status() != WL_CONNECTED) {
    WiFi.begin(SSID, PASS);
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) {
      delay(250);
    }
  }
  show('3');
}

void loop() {
  compass.read();                // keep the sensor busy like the real sketch
  beat = !beat;
  show(stage, beat);
  delay(500);
}
