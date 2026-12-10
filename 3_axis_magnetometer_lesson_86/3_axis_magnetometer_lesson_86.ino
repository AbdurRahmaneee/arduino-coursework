#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <Wire.h>
#include <QMC5883LCompass.h>
int x, y, z;
int xMax = -10000;
int xMin = 10000;
int yMax = -10000;
int yMin = 10000;
int zMax = -10000;
int zMin = 10000;
float xOffset, xScale, yOffset, yScale, zOffset, zScale;
Adafruit_MPU6050 mpu;
QMC5883LCompass compass;

void setup() {
  // put your setup code here, to run once:
  Serial.begin(115200);
  mpu.begin();
  mpu.setI2CBypass(true);
  compass.init();
}

void loop() {
  // put your main code here, to run repeatedly:
  compass.read();
  x = compass.getX();
  y = compass.getY();
  z = compass.getZ();
  if (x > xMax) {
    xMax = x;
  }
  if (x < xMin) {
    xMin = x;
  }
  if (z > zMax) {
    zMax = z;
  }
  if (z < zMin) {
    zMin = z;
  }
  if (y > yMax) {
    yMax = y;
  }
  if (y < yMin) {
    yMin = y;
  }
  xOffset = (xMax + xMin) / 2.;
  yOffset = (yMax + yMin) / 2.;
  zOffset = (zMax + zMin) / 2.;
  xScale = 2. / (xMax - xMin);
  yScale = 2. / (yMax - yMin);
  zScale = 2. / (zMax - zMin);
  Serial.print(x);
  Serial.print(',');
  Serial.print(y);
  Serial.print(',');
  Serial.print(z);
  Serial.print(',');
  Serial.print(xMax);
  Serial.print(',');
  Serial.print(xMin);
  Serial.print(',');
  Serial.print(yMax);
  Serial.print(',');
  Serial.print(yMin);
  Serial.print(',');
  Serial.print(zMax);
  Serial.print(',');
  Serial.print(zMin);
  Serial.print(',');
  Serial.print("xOffset: ");
  Serial.print(xOffset);
  Serial.print(',');
  Serial.print(yOffset);
  Serial.print(',');
  Serial.print(zOffset);
  Serial.print(',');
  Serial.print(xScale,5);
  Serial.print(',');
  Serial.print(yScale,5);
  Serial.print(',');
  Serial.println(zScale,5);
  delay(10);
}
