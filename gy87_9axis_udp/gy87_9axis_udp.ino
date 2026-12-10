// GY-87 9-axis sensor over Wi-Fi (UDP), with calibration stored in EEPROM
//   Accelerometer + gyroscope: MPU6050      Magnetometer: QMC5883L (behind the MPU6050)
// The PC app (Python/gy87_calibration_client.py) calibrates all three sensors and
// sends the result here. The board saves it in EEPROM and applies it to every reading.
//
// Requests (UDP packet to port 12345):
//   "r"           -> 18 values: raw ax,ay,az (g), gx,gy,gz (deg/s), mx,my,mz (counts),
//                    then the same 9 values calibrated
//   "g"           -> 15 values: accOffset x3, accScale x3, gyroOffset x3, magOffset x3, magScale x3
//   "c,<15 vals>" -> "OK" (applied and saved to EEPROM) or "ERR"   same order as "g"
//   "x"           -> "OK" (calibration reset to offset 0 / scale 1 and saved)
//   "?"           -> "GY87"  (discovery: the PC app broadcasts this to find the board's IP)
// Calibrated = (raw - offset) * scale   (gyro: raw - offset)
//
// LED matrix: filling bars = connecting to Wi-Fi, scrolling IP = connected,
//             dot on a ring = running (dot points along the compass heading).

#include <Wire.h>
#include <WiFiS3.h>
#include <EEPROM.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <QMC5883LCompass.h>
#include "ArduinoGraphics.h"     // must come before Arduino_LED_Matrix.h
#include "Arduino_LED_Matrix.h"
#include "secrets.h"            // copy secrets.h.example to secrets.h and fill in your Wi-Fi

Adafruit_MPU6050 mpu;
QMC5883LCompass compass;
ArduinoLEDMatrix matrix;

// ---------- Wi-Fi / UDP ----------
WiFiUDP udp;
const int PORT = 12345;
char myPacket[256];

// ---------- Calibration ----------
struct Calibration {
  uint32_t magic;
  float accOffset[3], accScale[3];
  float gyroOffset[3];
  float magOffset[3], magScale[3];
};
const uint32_t CAL_MAGIC = 0x39415831;    // "9AX1"
const int CAL_ADDR = 0;
Calibration cal;

// Layout used by magnetometer_calibration_udp, so its saved calibration can be reused
struct OldMagCalibration {
  uint32_t magic;
  float xOffset, yOffset, zOffset, xScale, yScale, zScale;
};
const uint32_t OLD_MAG_MAGIC = 0x4D414731;   // "MAG1"

// ---------- Readings ----------
float raw[9];          // ax ay az gx gy gz mx my mz
float calibrated[9];
float heading = NAN;
const unsigned long SAMPLE_MS = 10;
unsigned long lastSample = 0;

// ---------- Wi-Fi watchdog / LED matrix ----------
const unsigned long WIFI_CHECK_MS = 5000;
unsigned long lastWiFiCheck = 0;
const unsigned long MATRIX_MS = 100;
unsigned long lastMatrix = 0;
uint8_t frame[8][12];

void setup() {
  Serial.begin(115200);
  matrix.begin();

  Wire.begin();
  if (!mpu.begin()) {
    Serial.println("MPU6050 not found, check connections");
  }
  mpu.setAccelerometerRange(MPU6050_RANGE_2_G);
  mpu.setGyroRange(MPU6050_RANGE_500_DEG);
  mpu.setFilterBandwidth(MPU6050_BAND_21_HZ);
  mpu.setI2CBypass(true);       // lets the R4 talk to the QMC5883L directly
  compass.init();

  loadCalibration();
  connectWiFi();
}

void loop() {
  if (millis() - lastSample >= SAMPLE_MS) {
    lastSample = millis();
    readSensors();
  }
  checkUDP();

  if (millis() - lastMatrix >= MATRIX_MS) {
    lastMatrix = millis();
    drawHeading();
  }

  if (millis() - lastWiFiCheck >= WIFI_CHECK_MS) {
    lastWiFiCheck = millis();
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("WiFi lost, reconnecting");
      udp.stop();
      connectWiFi();
    }
  }
}

// ---------- Sensors ----------

void readSensors() {
  sensors_event_t a, g, temp;
  mpu.getEvent(&a, &g, &temp);
  raw[0] = a.acceleration.x / 9.81;
  raw[1] = a.acceleration.y / 9.81;
  raw[2] = a.acceleration.z / 9.81;
  raw[3] = g.gyro.x * 180.0 / PI;
  raw[4] = g.gyro.y * 180.0 / PI;
  raw[5] = g.gyro.z * 180.0 / PI;

  compass.read();
  raw[6] = compass.getX();
  raw[7] = compass.getY();
  raw[8] = compass.getZ();

  for (int i = 0; i < 3; i++) {
    calibrated[i]     = (raw[i] - cal.accOffset[i]) * cal.accScale[i];
    calibrated[i + 3] = raw[i + 3] - cal.gyroOffset[i];
    calibrated[i + 6] = (raw[i + 6] - cal.magOffset[i]) * cal.magScale[i];
  }
  heading = atan2(calibrated[7], calibrated[6]) * 180.0 / PI;
  if (heading < 0) heading += 360.0;
}

// ---------- Calibration storage ----------

void setDefaultCalibration() {
  cal.magic = CAL_MAGIC;
  for (int i = 0; i < 3; i++) {
    cal.accOffset[i] = 0;  cal.accScale[i] = 1;
    cal.gyroOffset[i] = 0;
    cal.magOffset[i] = 0;  cal.magScale[i] = 1;
  }
}

void loadCalibration() {
  EEPROM.get(CAL_ADDR, cal);
  if (cal.magic == CAL_MAGIC) {
    Serial.println("Calibration loaded from EEPROM");
    return;
  }
  setDefaultCalibration();
  OldMagCalibration old;
  EEPROM.get(CAL_ADDR, old);
  if (old.magic == OLD_MAG_MAGIC && old.xScale > 0 && old.yScale > 0 && old.zScale > 0) {
    cal.magOffset[0] = old.xOffset; cal.magOffset[1] = old.yOffset; cal.magOffset[2] = old.zOffset;
    cal.magScale[0]  = old.xScale;  cal.magScale[1]  = old.yScale;  cal.magScale[2]  = old.zScale;
    Serial.println("Imported magnetometer calibration from magnetometer_calibration_udp");
    saveCalibration();
  } else {
    Serial.println("No saved calibration, using defaults");
  }
}

void saveCalibration() {
  cal.magic = CAL_MAGIC;
  EEPROM.put(CAL_ADDR, cal);
}

// Parse "c,v1,...,v15" into a Calibration. Scales must be positive.
bool parseCalibration(const String& msg, Calibration& out) {
  float v[15];
  int start = msg.indexOf(',') + 1;
  for (int i = 0; i < 15; i++) {
    if (start <= 0) return false;
    int comma = msg.indexOf(',', start);
    String part = (comma < 0) ? msg.substring(start) : msg.substring(start, comma);
    part.trim();
    if (part.length() == 0) return false;
    v[i] = part.toFloat();
    start = (comma < 0) ? 0 : comma + 1;
  }
  for (int i = 0; i < 3; i++) {
    out.accOffset[i]  = v[i];
    out.accScale[i]   = v[3 + i];
    out.gyroOffset[i] = v[6 + i];
    out.magOffset[i]  = v[9 + i];
    out.magScale[i]   = v[12 + i];
    if (out.accScale[i] <= 0 || out.magScale[i] <= 0) return false;
  }
  return true;
}

String calibrationString() {
  String s;
  for (int i = 0; i < 3; i++) s += String(cal.accOffset[i], 4) + ",";
  for (int i = 0; i < 3; i++) s += String(cal.accScale[i], 5) + ",";
  for (int i = 0; i < 3; i++) s += String(cal.gyroOffset[i], 3) + ",";
  for (int i = 0; i < 3; i++) s += String(cal.magOffset[i], 2) + ",";
  for (int i = 0; i < 3; i++) s += String(cal.magScale[i], 7) + (i < 2 ? "," : "");
  return s;
}

String readingString() {
  String s;
  for (int i = 0; i < 9; i++) s += String(raw[i], i < 3 ? 4 : (i < 6 ? 3 : 0)) + ",";
  for (int i = 0; i < 9; i++) s += String(calibrated[i], i < 6 ? 4 : 4) + (i < 8 ? "," : "");
  return s;
}

// ---------- Wi-Fi / UDP ----------

// Keeps calling WiFi.begin() until it works (one failed attempt must not hang the board)
void connectWiFi() {
  int attempt = 0;
  while (WiFi.status() != WL_CONNECTED) {
    attempt++;
    Serial.print("Connecting to ");
    Serial.print(SSID);
    Serial.print(" (attempt ");
    Serial.print(attempt);
    Serial.println(")");
    drawConnecting(attempt);
    WiFi.begin(SSID, PASS);
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) {
      delay(250);
    }
    if (WiFi.status() != WL_CONNECTED) {
      WiFi.disconnect();
      delay(1000);
    }
  }
  while (WiFi.localIP() == IPAddress(0, 0, 0, 0)) {
    delay(100);
  }
  Serial.print("Connected, IP address: ");
  Serial.println(WiFi.localIP());

  udp.begin(PORT);
  Serial.print("UDP server started on port ");
  Serial.println(PORT);

  IPAddress ip = WiFi.localIP();
  scrollText(String(ip[0]) + "." + String(ip[1]) + "." + String(ip[2]) + "." + String(ip[3]));
}

void reply(const String& msg) {
  udp.beginPacket(udp.remoteIP(), udp.remotePort());
  udp.print(msg);
  udp.endPacket();
}

void checkUDP() {
  while (udp.parsePacket()) {
    int len = udp.read(myPacket, sizeof(myPacket) - 1);
    if (len < 0) len = 0;
    myPacket[len] = 0;

    String rqt = String(myPacket);
    rqt.trim();

    if (rqt == "?") {
      reply("GY87");
    } else if (rqt == "r") {
      reply(readingString());
    } else if (rqt == "g") {
      reply(calibrationString());
    } else if (rqt.startsWith("c,")) {
      Calibration incoming = cal;
      if (parseCalibration(rqt, incoming)) {
        cal = incoming;
        saveCalibration();
        Serial.println("New calibration received and saved");
        reply("OK");
      } else {
        reply("ERR");
      }
    } else if (rqt == "x") {
      setDefaultCalibration();
      saveCalibration();
      Serial.println("Calibration reset");
      reply("OK");
    } else {
      reply("ERR unknown request");
    }
  }
}

// ---------- LED matrix ----------

void scrollText(const String& text) {
  matrix.beginDraw();
  matrix.stroke(0xFFFFFFFF);
  matrix.textScrollSpeed(60);
  matrix.textFont(Font_5x7);
  matrix.beginText(0, 1, 0xFFFFFF);
  matrix.print("  " + text + "  ");
  matrix.endText(SCROLL_LEFT);      // blocks until the text has scrolled past
  matrix.endDraw();
}

void drawConnecting(int attempt) {
  memset(frame, 0, sizeof(frame));
  int bars = (attempt - 1) % 6 + 1;
  for (int b = 0; b < bars; b++) {
    for (int r = 7 - (b + 1); r < 8; r++) {
      frame[r][b * 2] = 1;
    }
  }
  matrix.renderBitmap(frame, 8, 12);
}

void drawHeading() {
  memset(frame, 0, sizeof(frame));
  frame[3][5] = frame[3][6] = frame[4][5] = frame[4][6] = 1;
  if (!isnan(heading)) {
    float r = heading * PI / 180.0;
    for (float len = 1.5; len <= 3.6; len += 0.7) {
      int col = round(5.5 + len * sin(r));
      int row = round(3.5 - len * cos(r));
      if (row >= 0 && row < 8 && col >= 0 && col < 12) frame[row][col] = 1;
    }
  }
  matrix.renderBitmap(frame, 8, 12);
}
