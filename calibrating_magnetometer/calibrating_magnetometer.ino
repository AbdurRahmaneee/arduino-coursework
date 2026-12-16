#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <Wire.h>
#include <QMC5883LCompass.h>
float x, y, z, head;
float xOffset = -2736.00;
float yOffset = 903.50;
float zOffset = 772.00;
float xScale =0.00090;
float yScale = 0.00147;
float zScale = 0.00081;

Adafruit_MPU6050 mpu;
QMC5883LCompass compass;
void setup() {
  Serial.begin(115200);
  mpu.begin();
  mpu.setI2CBypass(true);
  compass.init();
}
void loop() {
  compass.read();
  int rawX = compass.getX();
  int rawY = compass.getY();
  int rawZ = compass.getZ();
  x = (rawX - xOffset) * xScale;
  y = (rawY - yOffset) * yScale;
  z = (rawZ - zOffset) * zScale;
  head = atan2(y, x) * 180 / PI;
  if (head < 0) head += 360;

  // "rawX,rawY,rawZ,heading" for Python/mag_cali.py
  // (raw values so the PC can work out new offsets/scales; heading uses the ones above)
  Serial.print(rawX);
  Serial.print(',');
  Serial.print(rawY);
  Serial.print(',');
  Serial.print(rawZ);
  Serial.print(',');
  Serial.println(head);

  delay(50);
}