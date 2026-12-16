// GY-87: all 9 axes on the Serial Monitor
//   Accelerometer (MPU6050)  ->  Ax, Ay, Az  in g      (1 g = gravity; flat on a table Az ~ 1)
//   Gyroscope     (MPU6050)  ->  Gx, Gy, Gz  in deg/s  (0 when still)
//   Magnetometer  (QMC5883L) ->  Mx, My, Mz  calibrated, about -1..1 (length ~1 in any direction)
//
// Output is "label:value" pairs, one line per reading, so it reads well in the
// Serial Monitor and also draws in the Serial Plotter. 115200 baud.
//
// Keep the sensor still for the first second after reset: the gyro measures its zero offset.

#include <Wire.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <QMC5883LCompass.h>

Adafruit_MPU6050 mpu;
QMC5883LCompass compass;

// ---------- Accelerometer calibration (from mpu5060_lesson78) ----------
const float accXMax = 1.02, accXMin = -0.98;
const float accYMax = 1.00, accYMin = -0.99;
const float accZMax = 1.10, accZMin = -0.91;
const float accXOffset = (accXMax + accXMin) / 2, accXScale = 2 / (accXMax - accXMin);
const float accYOffset = (accYMax + accYMin) / 2, accYScale = 2 / (accYMax - accYMin);
const float accZOffset = (accZMax + accZMin) / 2, accZScale = 2 / (accZMax - accZMin);

// ---------- Magnetometer calibration (from the wireless calibration app) ----------
const float magXOffset = -3400.00, magXScale = 0.000765;
const float magYOffset = 1365.00,  magYScale = 0.000628;
const float magZOffset = 990.50,   magZScale = 0.000836;

// ---------- Gyro zero offset (measured at start-up, in rad/s) ----------
float gyroXOffset = 0, gyroYOffset = 0, gyroZOffset = 0;

const unsigned long PRINT_MS = 100;   // 10 lines per second
unsigned long lastPrint = 0;

void calibrateGyro() {
  Serial.println("Calibrating gyro: keep the sensor completely still...");
  delay(1000);
  const int numPoints = 200;
  float sumX = 0, sumY = 0, sumZ = 0;
  for (int i = 0; i < numPoints; i++) {
    sensors_event_t a, g, temp;
    mpu.getEvent(&a, &g, &temp);
    sumX += g.gyro.x;
    sumY += g.gyro.y;
    sumZ += g.gyro.z;
    delay(5);
  }
  gyroXOffset = sumX / numPoints;
  gyroYOffset = sumY / numPoints;
  gyroZOffset = sumZ / numPoints;
  Serial.println("Gyro calibrated");
}

void setup() {
  Serial.begin(115200);
  delay(500);

  if (!mpu.begin()) {
    Serial.println("MPU6050 not found, check the wiring (SDA, SCL, VCC, GND)");
    while (true) delay(1000);
  }
  mpu.setAccelerometerRange(MPU6050_RANGE_2_G);
  mpu.setGyroRange(MPU6050_RANGE_500_DEG);
  mpu.setFilterBandwidth(MPU6050_BAND_21_HZ);
  mpu.setI2CBypass(true);       // lets the board reach the QMC5883L directly
  compass.init();
  Serial.println("MPU6050 + QMC5883L started");

  calibrateGyro();
}

void printValue(const char* label, float value, int decimals, bool last = false) {
  Serial.print(label);
  Serial.print(':');
  Serial.print(value, decimals);
  if (last) {
    Serial.println();
  } else {
    Serial.print(',');
  }
}

void loop() {
  if (millis() - lastPrint < PRINT_MS) return;
  lastPrint = millis();

  // Accelerometer + gyro
  sensors_event_t a, g, temp;
  mpu.getEvent(&a, &g, &temp);

  float Ax = accXScale * (a.acceleration.x / 9.81 - accXOffset);
  float Ay = accYScale * (a.acceleration.y / 9.81 - accYOffset);
  float Az = accZScale * (a.acceleration.z / 9.81 - accZOffset);

  float Gx = (g.gyro.x - gyroXOffset) * 180.0 / PI;
  float Gy = (g.gyro.y - gyroYOffset) * 180.0 / PI;
  float Gz = (g.gyro.z - gyroZOffset) * 180.0 / PI;

  // Magnetometer
  compass.read();
  float Mx = (compass.getX() - magXOffset) * magXScale;
  float My = (compass.getY() - magYOffset) * magYScale;
  float Mz = (compass.getZ() - magZOffset) * magZScale;

  printValue("Ax", Ax, 3);
  printValue("Ay", Ay, 3);
  printValue("Az", Az, 3);
  printValue("Gx", Gx, 2);
  printValue("Gy", Gy, 2);
  printValue("Gz", Gz, 2);
  printValue("Mx", Mx, 3);
  printValue("My", My, 3);
  printValue("Mz", Mz, 3, true);
}
