#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <Wire.h>
float Ax;
float Ay;
float Az;

float xMax = 1.02;
float xMin = -.98;
float yMax = 1.00;
float yMin = -.99;
float zMax = 1.10;
float zMin = -.91;

float xOffset = (xMax + xMin) / 2;
float yOffset = (yMax + yMin) / 2;
float zOffset = (zMax + zMin) / 2;

float xScale = 2 / (xMax - xMin);
float yScale = 2 / (yMax - yMin);
float zScale = 2 / (zMax - zMin);

float roll = 0;
float pitch = 0;
float rollRAW;
float pitchRAW;

Adafruit_MPU6050 mpu;

void setup() {
  // put your setup code here, to run once:
  Serial.begin(115200);
  mpu.begin();
  Serial.println("MPU6050 Started!");
  mpu.setAccelerometerRange(MPU6050_RANGE_2_G);
  mpu.setFilterBandwidth(MPU6050_BAND_21_HZ);
}

void loop() {
  // put your main code here, to run repeatedly:
  sensors_event_t a, g, temp;
  mpu.getEvent(&a, &g, &temp);
  Ax = a.acceleration.x / 9.81;
  Ay = a.acceleration.y / 9.81;
  Az = a.acceleration.z / 9.81;

  Ax = xScale * (Ax - xOffset);
  Ay = yScale * (Ay - yOffset);
  Az = zScale * (Az - zOffset);

  pitchRAW = atan2(Ay, sqrt(Az * Az + Ax * Ax)) * (180 / 3.14);
  rollRAW = atan2(Ax, sqrt(Az * Az + Ay * Ay)) * (180 / 3.14);

  pitch = .75 * pitch + .25 * pitchRAW;
  roll = .75 * roll + .25 * rollRAW;

  Serial.print("RollRAW:");
  Serial.print(rollRAW);
  Serial.print(',');
  Serial.print("PitchRAW:");
  Serial.println(pitchRAW);
  Serial.print(',');

  Serial.print("Roll:");
  Serial.print(roll);
  Serial.print(',');
  Serial.print("Pitch:");
  Serial.println(pitch);

  // Serial.print("Ax:");
  // Serial.print(Ax);
  // Serial.print(',');
  // Serial.print("Ay:");
  // Serial.print(Ay);
  // Serial.print(',');
  // Serial.print("Az:");
  // Serial.print(Az);
  Serial.print(',');
  Serial.print("UL:");
  Serial.print(90);
  Serial.print(',');
  Serial.print("LL:");
  Serial.println(-90);


  delay(100);
}