// Barometer with OLED graph + UDP server
// Same as barometer_with_graph_OLED (DHT11 + BMP180, button cycles OLED screens),
// plus a UDP server so a laptop can read the values over Wi-Fi.
//
// Requests (send as a UDP packet to port 12345):
//   "a"  -> "temp,hum,pres"   e.g. "23.4,45.0,29.92"  (CSV, used by the Python client)
//   "t"  -> "TEMP 23.4 C"
//   "h"  -> "HUMID 45.0 %"
//   "p"  -> "PRESS 29.92 inHg"
// Readings that are not available are sent as "nan".

#include <SPI.h>
#include <Wire.h>
#include <WiFiS3.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_BMP085.h>
#include <DHT.h>
#include "secrets.h"            // copy secrets.h.example to secrets.h and fill in your Wi-Fi

// ---------- Pins ----------
#define DHTPIN     9
#define DHTTYPE    DHT11
#define BUTTON_PIN 8            // button between pin 8 and GND

DHT dht(DHTPIN, DHTTYPE);
Adafruit_BMP085 BP;
bool BMPconnected = false;

// ---------- Wi-Fi / UDP ----------
WiFiUDP udp;
const int PORT = 12345;
char myPacket[64];

// ---------- OLED ----------
const int screenWidth  = 128;
const int screenHeight = 64;
const int oledReset    = -1;
#define SCREEN_ADDRESS 0x3C
Adafruit_SSD1306 oled(screenWidth, screenHeight, &Wire, oledReset);

// ---------- Sensors ----------
enum { SENS_TEMP, SENS_HUM, SENS_PRES, NUM_SENSORS };

const char* sensorLabel[NUM_SENSORS]    = {"TEMP", "HUMID", "PRESS"};
const char* sensorUnit[NUM_SENSORS]     = {"C", "%", "inHg"};
const int   sensorDecimals[NUM_SENSORS] = {1, 1, 2};
const float sensorMinSpan[NUM_SENSORS]  = {0.5, 2.0, 0.05};   // smallest graph range per sensor

float alt = 37.5;                             // station altitude (m), used for pressure
float value[NUM_SENSORS] = {NAN, NAN, NAN};   // latest reading (NAN = no reading)
float smoothPres = NAN;                       // smoothed pressure

// ---------- Screens ----------
// 0 = overview, 1 = temperature graph, 2 = humidity graph, 3 = pressure graph
const int NUM_SCREENS = 4;
int currentScreen = 0;

// ---------- Graph ----------
const int GRAPH_W     = 128;
const int GRAPH_TOP   = 18;
const int GRAPH_BOT   = screenHeight - 1;
const unsigned long SAMPLE_MS = 2000;         // DHT needs at least 2 s between reads

float history[NUM_SENSORS][GRAPH_W];          // [s][0] = oldest (left), [s][127] = newest (right)
int   histCount = 0;
unsigned long lastSample = 0;

// ---------- Button ----------
const unsigned long DEBOUNCE_MS = 50;
bool lastRaw     = HIGH;
bool buttonState = HIGH;
unsigned long lastChange = 0;

void setup() {
  Serial.begin(9600);

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  dht.begin();

  BMPconnected = BP.begin();
  Serial.println(BMPconnected ? "BMP180 found" : "BMP180 not found, check connections");

  oled.begin(SSD1306_SWITCHCAPVCC, SCREEN_ADDRESS);
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.clearDisplay();
  oled.setCursor(0, 0);
  oled.print("Connecting to WiFi...");
  oled.display();

  connectWiFi();
}

void loop() {
  checkButton();
  checkUDP();

  if (millis() - lastSample >= SAMPLE_MS) {
    lastSample = millis();
    takeSample();
    drawScreen();
  }
}

// ---------- Wi-Fi / UDP ----------

void connectWiFi() {
  Serial.print("Connecting to ");
  Serial.println(SSID);
  WiFi.begin(SSID, PASS);
  while (WiFi.status() != WL_CONNECTED) {
    delay(100);
    Serial.print(".");
  }
  // The R4 can report 0.0.0.0 for a moment after connecting; wait for a real IP
  while (WiFi.localIP() == IPAddress(0, 0, 0, 0)) {
    delay(100);
  }
  Serial.println("\nConnected to WiFi");
  Serial.print("IP address: ");
  Serial.println(WiFi.localIP());

  udp.begin(PORT);
  Serial.print("UDP server started on port ");
  Serial.println(PORT);

  // Show the IP on the OLED so you know what to put in the Python client
  oled.clearDisplay();
  oled.setCursor(0, 0);
  oled.print("WiFi connected");
  oled.setCursor(0, 16);
  oled.print("IP: ");
  oled.print(WiFi.localIP());
  oled.setCursor(0, 32);
  oled.print("UDP port: ");
  oled.print(PORT);
  oled.display();
  delay(3000);
}

// Answer every waiting request with the latest sampled values
void checkUDP() {
  while (udp.parsePacket()) {
    int len = udp.read(myPacket, sizeof(myPacket) - 1);
    if (len < 0) len = 0;
    myPacket[len] = 0;

    String rqt = String(myPacket);
    rqt.trim();
    rqt.toLowerCase();

    String rsp;
    if (rqt == "a") {
      rsp = String(value[SENS_TEMP], 1) + "," +
            String(value[SENS_HUM], 1) + "," +
            String(value[SENS_PRES], 2);
    } else if (rqt == "t") {
      rsp = valueText(SENS_TEMP);
    } else if (rqt == "h") {
      rsp = valueText(SENS_HUM);
    } else if (rqt == "p") {
      rsp = valueText(SENS_PRES);
    } else {
      rsp = "unknown request, use a / t / h / p";
    }

    udp.beginPacket(udp.remoteIP(), udp.remotePort());
    udp.print(rsp);
    udp.endPacket();

    Serial.print("Request: ");
    Serial.print(rqt);
    Serial.print("  Sent: ");
    Serial.println(rsp);
  }
}

String valueText(int s) {
  return String(sensorLabel[s]) + " " + String(value[s], sensorDecimals[s]) + " " + sensorUnit[s];
}

// ---------- Button ----------

void checkButton() {
  bool raw = digitalRead(BUTTON_PIN);
  if (raw != lastRaw) {
    lastRaw = raw;
    lastChange = millis();
  }
  if (millis() - lastChange >= DEBOUNCE_MS && raw != buttonState) {
    buttonState = raw;
    if (buttonState == LOW) {
      currentScreen = (currentScreen + 1) % NUM_SCREENS;
      drawScreen();
    }
  }
}

// ---------- Reading and history ----------

void takeSample() {
  value[SENS_TEMP] = dht.readTemperature();
  value[SENS_HUM]  = dht.readHumidity();

  if (BMPconnected) {
    float p = normPress(alt);
    smoothPres = isnan(smoothPres) ? p : 0.95 * smoothPres + 0.05 * p;
  }
  value[SENS_PRES] = smoothPres;

  Serial.print("Temp: ");   Serial.print(value[SENS_TEMP]);
  Serial.print("  Hum: ");  Serial.print(value[SENS_HUM]);
  Serial.print("  Pres: "); Serial.println(value[SENS_PRES]);

  pushSample();
}

void pushSample() {
  for (int s = 0; s < NUM_SENSORS; s++) {
    for (int i = 0; i < GRAPH_W - 1; i++) {
      history[s][i] = history[s][i + 1];
    }
    history[s][GRAPH_W - 1] = value[s];
  }
  if (histCount < GRAPH_W) histCount++;
}

float normPress(float elev) {
  float T0 = 288.15;
  float L  = .0065;
  float R  = 8.3144598;
  float M  = .0289644;
  float g  = 9.8;
  float c  = M * g / (R * L);
  float BPRaw  = BP.readPressure() * .0002953;   // Pa -> inHg
  return BPRaw / pow(1 - L * elev / T0, c);
}

// ---------- Drawing ----------

void drawScreen() {
  oled.clearDisplay();

  if (currentScreen == 0) {
    for (int s = 0; s < NUM_SENSORS; s++) {
      drawValueRow(s * 22, s);
    }
  } else {
    int s = currentScreen - 1;
    drawValueRow(0, s);
    drawGraph(s);
  }

  oled.display();
}

void drawValueRow(int y, int s) {
  oled.setTextSize(1);
  oled.setCursor(0, y + 4);
  oled.print(sensorLabel[s]);

  oled.setTextSize(2);
  oled.setCursor(36, y);
  if (isnan(value[s])) oled.print("--");
  else                 oled.print(value[s], sensorDecimals[s]);

  oled.setTextSize(1);
  oled.setCursor(100, y + 4);
  oled.print(sensorUnit[s]);
}

void drawGraph(int s) {
  int first = GRAPH_W - histCount;

  bool any = false;
  float lo = 0, hi = 0;
  for (int x = first; x < GRAPH_W; x++) {
    float v = history[s][x];
    if (isnan(v)) continue;
    if (!any) { lo = hi = v; any = true; }
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
  if (!any) {
    oled.setTextSize(1);
    oled.setCursor(40, 36);
    oled.print("no data");
    return;
  }

  float span = max(hi - lo, sensorMinSpan[s]);
  float mid  = (lo + hi) / 2;
  lo = mid - span / 2;
  hi = mid + span / 2;

  for (int x = first + 1; x < GRAPH_W; x++) {
    float a = history[s][x - 1];
    float b = history[s][x];
    if (isnan(a) || isnan(b)) continue;
    oled.drawLine(x - 1, valueToY(a, lo, hi),
                  x,     valueToY(b, lo, hi),
                  SSD1306_WHITE);
  }
}

int valueToY(float v, float lo, float hi) {
  float t = (v - lo) / (hi - lo);
  int y = GRAPH_BOT - (int)(t * (GRAPH_BOT - GRAPH_TOP) + 0.5f);
  return constrain(y, GRAPH_TOP, GRAPH_BOT);
}
