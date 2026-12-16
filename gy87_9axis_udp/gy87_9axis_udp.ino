// GY-87 9-axis sensor over Wi-Fi (UDP), with calibration stored in EEPROM
//   Accelerometer + gyroscope: MPU6050      Magnetometer: QMC5883L (behind the MPU6050)
// The PC app (Python/gy87_calibration_client.py) calibrates all three sensors and
// sends the result here. The board saves it in EEPROM and applies it to every reading.
//
// Requests (UDP packet to port 12345):
//   "r"           -> 26 values:
//                    raw ax,ay,az (g), gx,gy,gz (deg/s), mx,my,mz (counts), the same 9 calibrated,
//                    roll, pitch, yaw fused, yaw magnetometer only, yaw gyro only (deg),
//                    sensor ok (1/0), samples per second, board time (ms)
//   "z"           -> "OK" (gyro-only yaw starts again from the fused yaw)
//   "g"           -> 15 values: accOffset x3, accScale x3, gyroOffset x3, magOffset x3, magScale x3
//   "c,<15 vals>" -> "OK" (applied and saved to EEPROM) or "ERR"   same order as "g"
//   "x"           -> "OK" (calibration reset to offset 0 / scale 1 and saved)
//   "?"           -> "GY87"  (discovery: the PC app broadcasts this to find the board's IP)
// Calibrated = (raw - offset) * scale   (gyro: raw - offset)
//
// Orientation: the gyro turns the "up" and "magnetic field" directions from one sample to the
// next (fast, smooth); the accelerometer and magnetometer slowly pull them back to the truth
// (no drift). Yaw is computed from those two directions, so it is tilt compensated.
//
// LED matrix: big X = sensor not answering, filling bars = connecting to Wi-Fi, scrolling IP = connected,
//             dot on a ring = running (dot points along the compass heading).
// OLED (SSD1306 128x64, I2C 0x3C, optional): roll, pitch, yaw in degrees, a dial for each
//   (the yaw needle points to magnetic north) and the IP address.
//   Wire it to the same SDA/SCL as the GY-87, VCC to 5V (or 3.3V), GND to GND.

#include <Wire.h>
#include <WiFiS3.h>
#include <EEPROM.h>
#include "ArduinoGraphics.h"     // must come before Arduino_LED_Matrix.h
#include "Arduino_LED_Matrix.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "secrets.h"            // copy secrets.h.example to secrets.h and fill in your Wi-Fi

const byte MPU_ADDR = 0x68;
const byte QMC_ADDR = 0x0D;
ArduinoLEDMatrix matrix;
// 400 kHz during and after each OLED update (the library would otherwise drop the bus to 100 kHz)
Adafruit_SSD1306 oled(128, 64, &Wire, -1, 400000UL, 400000UL);
const byte OLED_ADDR = 0x3C;
bool oledOk = false;
const unsigned long OLED_MS = 200;       // a full screen takes ~25 ms on the bus; the MPU6050 FIFO covers it
unsigned long lastOled = 0;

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
const unsigned long SAMPLE_MS = 5;
unsigned long lastSample = 0;
const float FIFO_DT = 0.005;     // the MPU6050 stores a sample every 5 ms in its own buffer

// ---------- Sensor health ----------
bool sensorOk = false;
int failedReads = 0;
byte lastMag[6];
unsigned long lastMotionMs = 0, lastMagMs = 0;   // when each chip last gave new data
unsigned long lastRecovery = 0;
int sampleCount = 0, samplesPerSecond = 0;
unsigned long lastRateMs = 0;

// ---------- Orientation ----------
const float ACC_TIME = 0.5;      // seconds for the accelerometer to correct roll/pitch
const float MAG_TIME = 2.0;      // seconds for the magnetometer to correct yaw
bool filterReady = false;
float up[3], field[3];           // fused directions, seen from the sensor
float fieldGyro[3];              // same as field but never corrected: shows pure gyro drift
float roll = 0, pitch = 0, yaw = 0, yawMag = 0, yawGyro = 0;

// Gyro zero drifts with temperature, so it is re-measured whenever the sensor lies still
float gyroDrift[3] = {0, 0, 0};
float gyroMean[3] = {0, 0, 0}, gyroVar = 100;
float stillTime = 0;

// ---------- Wi-Fi watchdog / LED matrix ----------
const unsigned long WIFI_CHECK_MS = 5000;
unsigned long lastWiFiCheck = 0;
const unsigned long MATRIX_MS = 100;
unsigned long lastMatrix = 0;
unsigned long lastUdpPoll = 0;
uint8_t frame[8][12];

void setup() {
  Serial.begin(115200);
  matrix.begin();

  recoverBus();
  startOled();
  loadCalibration();
  connectWiFi();
}

void loop() {
  if (millis() - lastSample >= SAMPLE_MS) {
    lastSample = millis();
    readSensors();
  }
  if (millis() - lastUdpPoll >= 10) {      // asking the Wi-Fi module takes time, so not every loop
    lastUdpPoll = millis();
    checkUDP();
  }

  if (millis() - lastMatrix >= MATRIX_MS) {
    lastMatrix = millis();
    drawHeading();
  }

  if (millis() - lastOled >= OLED_MS) {
    lastOled = millis();
    drawOled();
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

bool writeReg(byte dev, byte reg, byte value) {
  Wire.beginTransmission(dev);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

bool readRegs(byte dev, byte reg, byte* buf, int n) {
  Wire.beginTransmission(dev);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if ((int)Wire.requestFrom(dev, (byte)n) != n) return false;
  for (int i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

bool initSensors() {
  if (!writeReg(MPU_ADDR, 0x6B, 0x80)) return false;   // reset
  delay(100);
  bool ok = writeReg(MPU_ADDR, 0x6B, 0x01);            // wake up, clock from gyro
  delay(50);
  ok &= writeReg(MPU_ADDR, 0x19, 0x04);                // 200 samples per second
  ok &= writeReg(MPU_ADDR, 0x1A, 0x04);                // 21 Hz filter
  ok &= writeReg(MPU_ADDR, 0x1B, 0x08);                // gyro +-500 deg/s
  ok &= writeReg(MPU_ADDR, 0x1C, 0x00);                // accelerometer +-2 g
  ok &= writeReg(MPU_ADDR, 0x23, 0x78);                // store accelerometer + gyro in the FIFO
  ok &= writeReg(MPU_ADDR, 0x6A, 0x44);                // empty the FIFO and start it
  ok &= writeReg(MPU_ADDR, 0x37, 0x02);                // bypass: reach the QMC5883L directly
  ok &= writeReg(QMC_ADDR, 0x0B, 0x01);
  ok &= writeReg(QMC_ADDR, 0x09, 0x1D);                // continuous, 200 Hz, +-8 gauss
  delay(20);
  return ok;
}

// If the board resets in the middle of a message, a sensor can be left holding the data
// line low, which blocks the whole bus. Clocking it by hand lets it finish and let go.
void recoverBus() {
  Wire.end();
  pinMode(SDA, INPUT_PULLUP);
  pinMode(SCL, INPUT_PULLUP);
  delayMicroseconds(10);
  for (int i = 0; i < 18 && digitalRead(SDA) == LOW; i++) {
    digitalWrite(SCL, LOW);
    pinMode(SCL, OUTPUT);
    delayMicroseconds(10);
    pinMode(SCL, INPUT_PULLUP);
    delayMicroseconds(10);
  }
  digitalWrite(SDA, LOW);                              // stop condition
  pinMode(SDA, OUTPUT);
  delayMicroseconds(10);
  pinMode(SDA, INPUT_PULLUP);
  delayMicroseconds(10);
  Wire.begin();
  Wire.setClock(400000);
  sensorOk = initSensors();
  failedReads = 0;
  lastMotionMs = lastMagMs = millis();
  filterReady = false;
  lastRecovery = millis();
  Serial.println(sensorOk ? "Sensors started" : "Sensors not answering, check the wiring");
}

int16_t toInt(byte high, byte low) {
  return (int16_t)((high << 8) | low);
}

void readSensors() {
  if (!sensorOk) {
    if (millis() - lastRecovery > 1000) recoverBus();
    return;
  }
  // The FIFO keeps collecting while Wi-Fi keeps the board busy, so no rotation is missed
  byte m[6], c[2], b[120];
  bool ok = readRegs(QMC_ADDR, 0x00, m, 6) && readRegs(MPU_ADDR, 0x72, c, 2);
  int bytes = ok ? (c[0] << 8) | c[1] : 0;
  if (bytes >= 1008) {                     // full (over 0.4 s behind): samples were lost
    writeReg(MPU_ADDR, 0x6A, 0x44);
    filterReady = false;
    return;
  }
  if (ok && memcmp(m, lastMag, 6) != 0) {
    memcpy(lastMag, m, 6);
    lastMagMs = millis();
  }
  for (int i = 0; i < 3; i++) {
    if (!ok) break;
    raw[i + 6] = toInt(m[2 * i + 1], m[2 * i]);
    calibrated[i + 6] = (raw[i + 6] - cal.magOffset[i]) * cal.magScale[i];
  }
  int samples = bytes / 12;
  while (ok && samples > 0) {
    int n = min(samples, 10);
    ok = readRegs(MPU_ADDR, 0x74, b, n * 12);
    if (!ok) {                             // position in the FIFO is unknown now
      writeReg(MPU_ADDR, 0x6A, 0x44);
      break;
    }
    for (int k = 0; k < n; k++) useMotionSample(b + 12 * k);
    samples -= n;
    lastMotionMs = millis();
  }

  failedReads = ok ? 0 : failedReads + 1;
  // A live sensor always has some noise, so a second without any change is a fault too
  if (failedReads >= 5 || millis() - lastMotionMs > 1000 || millis() - lastMagMs > 1000) {
    sensorOk = false;
    Serial.println("Sensor stopped answering");
  }
}

void useMotionSample(const byte* b) {
  for (int i = 0; i < 3; i++) {
    raw[i]     = toInt(b[2 * i], b[2 * i + 1]) / 16384.0;
    raw[i + 3] = toInt(b[2 * i + 6], b[2 * i + 7]) / 65.5;
    calibrated[i]     = (raw[i] - cal.accOffset[i]) * cal.accScale[i];
    calibrated[i + 3] = raw[i + 3] - cal.gyroOffset[i] - gyroDrift[i];
  }
  updateOrientation(FIFO_DT);

  sampleCount++;
  if (millis() - lastRateMs >= 1000) {
    samplesPerSecond = sampleCount * 1000L / (millis() - lastRateMs);
    sampleCount = 0;
    lastRateMs = millis();
  }
}

// ---------- Orientation ----------

float length(const float* v) {
  return sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

// Turn a direction by the gyro rates w (rad/s): dv/dt = v x w, seen from the sensor
void rotateByGyro(float* v, const float* w, float dt) {
  float d1[3], mid[3];
  d1[0] = v[1] * w[2] - v[2] * w[1];
  d1[1] = v[2] * w[0] - v[0] * w[2];
  d1[2] = v[0] * w[1] - v[1] * w[0];
  for (int i = 0; i < 3; i++) mid[i] = v[i] + d1[i] * dt / 2;
  v[0] += (mid[1] * w[2] - mid[2] * w[1]) * dt;
  v[1] += (mid[2] * w[0] - mid[0] * w[2]) * dt;
  v[2] += (mid[0] * w[1] - mid[1] * w[0]) * dt;
  float len = length(v);
  if (len > 0) for (int i = 0; i < 3; i++) v[i] /= len;
}

void pullTowards(float* v, const float* target, float amount) {
  float len = length(target);
  if (len < 0.01) return;
  for (int i = 0; i < 3; i++) v[i] += (target[i] / len - v[i]) * amount;
  len = length(v);
  if (len > 0) for (int i = 0; i < 3; i++) v[i] /= len;
}

// Compass heading of the sensor's X axis (0-360, clockwise from magnetic north), at any tilt
float yawFrom(const float* u, const float* m) {
  float east[3] = {m[1] * u[2] - m[2] * u[1], m[2] * u[0] - m[0] * u[2], m[0] * u[1] - m[1] * u[0]};
  float northX = u[1] * east[2] - u[2] * east[1];
  float h = atan2(east[0], northX) * 180.0 / PI;
  return h < 0 ? h + 360.0 : h;
}

void trackGyroDrift(const float* g, float accLen, float dt) {
  float k = min(dt / 0.5, 1.0);
  float change = 0;
  for (int i = 0; i < 3; i++) {
    float d = g[i] - gyroMean[i];
    gyroMean[i] += d * k;
    change += d * d;
  }
  gyroVar += (change - gyroVar) * k;
  bool still = gyroVar < 0.1 && length(gyroMean) < 2.0 && fabs(accLen - 1.0) < 0.08;
  stillTime = still ? stillTime + dt : 0;
  if (stillTime > 2.0) {
    for (int i = 0; i < 3; i++) {
      float step = gyroMean[i] * min(dt / 3.0, 1.0);
      gyroDrift[i] += step;
      gyroMean[i] -= step;
    }
  }
}

void restartFilter() {                     // after the calibration changed
  filterReady = false;
  for (int i = 0; i < 3; i++) gyroDrift[i] = gyroMean[i] = 0;
  gyroVar = 100;
  stillTime = 0;
}

void updateOrientation(float dt) {
  const float* a = calibrated;
  const float* g = calibrated + 3;
  const float* m = calibrated + 6;
  float accLen = length(a), magLen = length(m);

  if (!filterReady) {                      // first sample: start from the measured directions
    for (int i = 0; i < 3; i++) { up[i] = a[i]; field[i] = m[i]; }
    pullTowards(up, a, 1);
    pullTowards(field, m, 1);
    memcpy(fieldGyro, field, sizeof(field));
    filterReady = true;
  } else {
    trackGyroDrift(g, accLen, dt);
    float w[3] = {g[0] * (float)DEG_TO_RAD, g[1] * (float)DEG_TO_RAD, g[2] * (float)DEG_TO_RAD};
    rotateByGyro(up, w, dt);
    rotateByGyro(field, w, dt);
    rotateByGyro(fieldGyro, w, dt);

    // Trust the accelerometer less while shaking, the magnetometer less near metal/motors
    float accTrust = fabs(accLen - 1.0) < 0.1 ? 1.0 : 0.1;
    float magTrust = fabs(magLen - 1.0) < 0.2 ? 1.0 : 0.1;
    pullTowards(up, a, min(dt / ACC_TIME, 1.0) * accTrust);
    pullTowards(field, m, min(dt / MAG_TIME, 1.0) * magTrust);
  }

  roll  = atan2(up[1], up[2]) * 180.0 / PI;
  pitch = atan2(up[0], sqrt(up[1] * up[1] + up[2] * up[2])) * 180.0 / PI;   // nose (X axis) up = positive
  yaw = yawFrom(up, field);
  yawMag = yawFrom(a, m);                  // accelerometer + magnetometer only, no gyro
  yawGyro = yawFrom(up, fieldGyro);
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
  for (int i = 0; i < 9; i++) s += String(calibrated[i], 4) + ",";
  s += String(roll, 2) + "," + String(pitch, 2) + "," + String(yaw, 2) + ",";
  s += String(yawMag, 2) + "," + String(yawGyro, 2) + ",";
  s += String(sensorOk ? 1 : 0) + "," + String(samplesPerSecond) + "," + String(millis());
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
    oledMessage("Connecting to Wi-Fi", "attempt " + String(attempt));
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
  // One request per call: answering takes ~50 ms, so with "while" here a fast client
  // could keep the board answering forever and the sensors would never be read
  if (udp.parsePacket()) {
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
        restartFilter();
        saveCalibration();
        Serial.println("New calibration received and saved");
        reply("OK");
      } else {
        reply("ERR");
      }
    } else if (rqt == "z") {
      memcpy(fieldGyro, field, sizeof(field));
      reply("OK");
    } else if (rqt == "x") {
      setDefaultCalibration();
      restartFilter();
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
  if (!sensorOk) {
    for (int i = 0; i < 8; i++) frame[i][i + 2] = frame[i][9 - i] = 1;   // X = sensor fault
    matrix.renderBitmap(frame, 8, 12);
    return;
  }
  frame[3][5] = frame[3][6] = frame[4][5] = frame[4][6] = 1;
  float r = yaw * PI / 180.0;
  for (float len = 1.5; len <= 3.6; len += 0.7) {
    int col = round(5.5 + len * sin(r));
    int row = round(3.5 - len * cos(r));
    if (row >= 0 && row < 8 && col >= 0 && col < 12) frame[row][col] = 1;
  }
  matrix.renderBitmap(frame, 8, 12);
}

// ---------- OLED ----------

bool startOled() {
  Wire.beginTransmission(OLED_ADDR);
  oledOk = Wire.endTransmission() == 0 && oled.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (oledOk) {
    oled.setTextWrap(false);             // the angles fill the whole line
    oled.setTextColor(SSD1306_WHITE);
  }
  Serial.println(oledOk ? "OLED found" : "No OLED at 0x3C");
  return oledOk;
}

void oledMessage(const String& line1, const String& line2) {
  if (!oledOk) return;
  oled.clearDisplay();
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.println(line1);
  oled.println(line2);
  oled.display();
}

const int DIAL_R = 20, DIAL_Y = 31;      // three dials side by side, centres at x = 21, 64, 107

// Characters are 6 pixels wide. Roll needs 6 (-179.9), pitch and yaw only 5 (-89.9, 359.9),
// which leaves a 7 pixel gap between the three.
void oledAngle(int dialX, int textX, const char* name, float value, int width) {
  char text[12];
  dtostrf(value, width, 1, text);            // fixed width so the numbers do not jump around
  oled.setCursor(textX, 0);
  oled.print(name);
  oled.print(text);
  oled.drawCircle(dialX, DIAL_Y, DIAL_R, SSD1306_WHITE);
}

// Roll: the vehicle seen from behind.
// The long line is the vehicle, the short one its top. The dots at the sides are the horizon.
void drawRoll(int x) {
  float c = cos(roll * DEG_TO_RAD), s = sin(roll * DEG_TO_RAD);
  int dx = round(15 * c), dy = round(15 * s);
  oled.drawLine(x - dx, DIAL_Y - dy, x + dx, DIAL_Y + dy, SSD1306_WHITE);
  oled.drawLine(x, DIAL_Y, x + round(7 * s), DIAL_Y - round(7 * c), SSD1306_WHITE);
  oled.drawPixel(x - 18, DIAL_Y, SSD1306_WHITE);
  oled.drawPixel(x + 18, DIAL_Y, SSD1306_WHITE);
}

// Pitch like a cockpit display: the vehicle symbol stays in the middle and the level horizon
// line slides down when the nose goes up. It stops near the edge at about 42 degrees.
// The marks at the sides are 30 degrees up and down.
void drawPitch(int x) {
  const float PIXELS_PER_DEG = 0.4;
  int dy = constrain((int)round(pitch * PIXELS_PER_DEG), -17, 17);
  int half = sqrt(19 * 19 - dy * dy);
  oled.drawFastHLine(x - half, DIAL_Y + dy, 2 * half + 1, SSD1306_WHITE);
  for (int y = DIAL_Y - 12; y <= DIAL_Y + 12; y += 24) {
    oled.drawFastHLine(x - 15, y, 4, SSD1306_WHITE);
    oled.drawFastHLine(x + 12, y, 4, SSD1306_WHITE);
  }
  oled.fillCircle(x, DIAL_Y, 4, SSD1306_BLACK);        // gap, so the symbol shows on top of the line
  oled.drawCircle(x, DIAL_Y, 2, SSD1306_WHITE);
  oled.fillRect(x - 9, DIAL_Y - 1, 6, 3, SSD1306_WHITE);
  oled.fillRect(x + 4, DIAL_Y - 1, 6, 3, SSD1306_WHITE);
}

// Compass needle: the filled half points to magnetic north.
// The tick at the top of the dial is the sensor's X axis (the nose of the vehicle).
void drawCompass(int x) {
  float c = cos(yaw * DEG_TO_RAD), s = sin(yaw * DEG_TO_RAD);
  int tipX = round(-15 * s), tipY = round(-15 * c);      // north is yaw degrees anticlockwise of the nose
  int sideX = round(4 * c), sideY = round(-4 * s);
  oled.fillTriangle(x + tipX, DIAL_Y + tipY, x + sideX, DIAL_Y + sideY,
                    x - sideX, DIAL_Y - sideY, SSD1306_WHITE);
  oled.drawTriangle(x - tipX, DIAL_Y - tipY, x + sideX, DIAL_Y + sideY,
                    x - sideX, DIAL_Y - sideY, SSD1306_WHITE);
  oled.drawFastVLine(x, DIAL_Y - DIAL_R, 4, SSD1306_WHITE);
}

void drawOled() {
  static unsigned long lastProbe = 0;
  if (!oledOk) {                         // plugged in later? look for it every 3 s
    if (millis() - lastProbe >= 3000) {
      lastProbe = millis();
      startOled();
    }
    return;
  }
  oled.clearDisplay();
  oled.setTextSize(1);
  oled.setCursor(0, 56);
  if (WiFi.status() == WL_CONNECTED) {
    oled.print("IP ");
    oled.print(WiFi.localIP());
  } else {
    oled.print("Wi-Fi lost");
  }
  if (!sensorOk) {
    oled.setTextSize(2);
    oled.setCursor(0, 14);
    oled.println("SENSOR");
    oled.println("ERROR");
  } else {
    oledAngle(21, 0, "R", roll, 6);
    oledAngle(64, 49, "P", pitch, 5);
    oledAngle(107, 92, "Y", yaw, 5);
    drawRoll(21);
    drawPitch(64);
    drawCompass(107);
  }
  oled.display();
}
