// Magnetometer calibration + compass over Wi-Fi (UDP)
// QMC5883L (on the GY-87, behind the MPU6050) read by the UNO R4 WiFi.
// The PC client (Python/magnetometer_calibration_client.py) does the calibration
// with live PyQtGraph plots and sends the result back. The board stores it in
// EEPROM, so the compass stays calibrated after a reset or power cycle.
//
// Requests (UDP packet to port 12345):
//   "r"                       -> "x,y,z,heading"   raw counts + heading (deg, 0-360) using the stored calibration
//   "g"                       -> "xOff,yOff,zOff,xScale,yScale,zScale"   current calibration
//   "c,xO,yO,zO,xS,yS,zS"     -> "OK" (calibration applied and saved to EEPROM) or "ERR"
//   "x"                       -> "OK" (calibration reset to offset 0, scale 1, and saved)
//
// Running on a power bank (no Serial Monitor), the LED matrix tells you what is going on:
//   bars filling up      -> connecting to Wi-Fi (it keeps retrying)
//   scrolling IP address -> connected; put this IP in the Python client
//   dot on a ring        -> running; the dot points where the sensor's heading points (N = top)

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
char myPacket[128];

// ---------- Calibration ----------
// Corrected value = (raw - offset) * scale
struct Calibration {
  uint32_t magic;               // tells us whether EEPROM holds a saved calibration
  float xOffset, yOffset, zOffset;
  float xScale, yScale, zScale;
};
const uint32_t CAL_MAGIC = 0x4D414731;   // "MAG1"
const int CAL_ADDR = 0;
Calibration cal;

// ---------- Readings ----------
int rawX, rawY, rawZ;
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
  mpu.setI2CBypass(true);       // lets the R4 talk to the QMC5883L directly
  compass.init();

  loadCalibration();
  printCalibration();

  connectWiFi();
}

void loop() {
  if (millis() - lastSample >= SAMPLE_MS) {
    lastSample = millis();
    readCompass();
  }
  checkUDP();

  if (millis() - lastMatrix >= MATRIX_MS) {
    lastMatrix = millis();
    drawHeading();
  }

  // Reconnect if the router drops us (or the power bank browned out the Wi-Fi module)
  if (millis() - lastWiFiCheck >= WIFI_CHECK_MS) {
    lastWiFiCheck = millis();
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("WiFi lost, reconnecting");
      udp.stop();
      connectWiFi();
    }
  }
}

// ---------- Sensor ----------

void readCompass() {
  compass.read();
  rawX = compass.getX();
  rawY = compass.getY();
  rawZ = compass.getZ();

  float x = (rawX - cal.xOffset) * cal.xScale;
  float y = (rawY - cal.yOffset) * cal.yScale;
  heading = atan2(y, x) * 180.0 / PI;
  if (heading < 0) heading += 360.0;
}

// ---------- Calibration storage ----------

void setDefaultCalibration() {
  cal.magic = CAL_MAGIC;
  cal.xOffset = cal.yOffset = cal.zOffset = 0.0;
  cal.xScale = cal.yScale = cal.zScale = 1.0;
}

void loadCalibration() {
  EEPROM.get(CAL_ADDR, cal);
  if (cal.magic != CAL_MAGIC || isnan(cal.xScale) || isnan(cal.yScale) || isnan(cal.zScale)) {
    Serial.println("No saved calibration, using defaults");
    setDefaultCalibration();
  } else {
    Serial.println("Calibration loaded from EEPROM");
  }
}

void saveCalibration() {
  cal.magic = CAL_MAGIC;
  EEPROM.put(CAL_ADDR, cal);
}

void printCalibration() {
  Serial.print("Offsets: ");
  Serial.print(cal.xOffset); Serial.print(", ");
  Serial.print(cal.yOffset); Serial.print(", ");
  Serial.println(cal.zOffset);
  Serial.print("Scales:  ");
  Serial.print(cal.xScale, 6); Serial.print(", ");
  Serial.print(cal.yScale, 6); Serial.print(", ");
  Serial.println(cal.zScale, 6);
}

// Parse "c,xO,yO,zO,xS,yS,zS". Returns true if all six numbers are valid.
bool parseCalibration(const String& msg) {
  float v[6];
  int start = msg.indexOf(',') + 1;
  for (int i = 0; i < 6; i++) {
    if (start <= 0) return false;
    int comma = msg.indexOf(',', start);
    String part = (comma < 0) ? msg.substring(start) : msg.substring(start, comma);
    part.trim();
    if (part.length() == 0) return false;
    v[i] = part.toFloat();
    start = (comma < 0) ? 0 : comma + 1;
  }
  if (v[3] <= 0 || v[4] <= 0 || v[5] <= 0) return false;   // scales must be positive
  cal.xOffset = v[0]; cal.yOffset = v[1]; cal.zOffset = v[2];
  cal.xScale  = v[3]; cal.yScale  = v[4]; cal.zScale  = v[5];
  return true;
}

// ---------- Wi-Fi / UDP ----------

// Keeps calling WiFi.begin() until it works. Calling it only once can hang forever
// if the first attempt fails, which happens more often on a cold power-up.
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
  // The R4 can report 0.0.0.0 for a moment after connecting; wait for a real IP
  while (WiFi.localIP() == IPAddress(0, 0, 0, 0)) {
    delay(100);
  }
  Serial.println("Connected to WiFi");
  Serial.print("IP address: ");
  Serial.println(WiFi.localIP());

  udp.begin(PORT);
  Serial.print("UDP server started on port ");
  Serial.println(PORT);

  scrollText(ipToString(WiFi.localIP()));
}

// ---------- LED matrix ----------

String ipToString(IPAddress ip) {
  return String(ip[0]) + "." + String(ip[1]) + "." + String(ip[2]) + "." + String(ip[3]);
}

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

// Bars that fill up with each Wi-Fi attempt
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

// Ring with a dot that points along the heading (N at the top, clockwise)
void drawHeading() {
  memset(frame, 0, sizeof(frame));
  frame[3][5] = frame[3][6] = frame[4][5] = frame[4][6] = 1;   // centre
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

    if (rqt == "r") {
      reply(String(rawX) + "," + String(rawY) + "," + String(rawZ) + "," + String(heading, 1));
    } else if (rqt == "g") {
      reply(String(cal.xOffset, 2) + "," + String(cal.yOffset, 2) + "," + String(cal.zOffset, 2) + "," +
            String(cal.xScale, 6) + "," + String(cal.yScale, 6) + "," + String(cal.zScale, 6));
    } else if (rqt.startsWith("c,")) {
      Calibration backup = cal;
      if (parseCalibration(rqt)) {
        saveCalibration();
        Serial.println("New calibration received and saved");
        printCalibration();
        reply("OK");
      } else {
        cal = backup;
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
