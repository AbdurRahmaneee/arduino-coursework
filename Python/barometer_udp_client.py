# Remote barometer client
# Asks the Arduino (barometer_with_graph_OLED_udp) for its readings over UDP
# and shows temperature, humidity and pressure as live graphs on the laptop.
#
# Run:  python barometer_udp_client.py              (uses HOST below)
#       python barometer_udp_client.py 192.168.1.50 (IP shown on the OLED / Serial Monitor)

import sys
import csv
import time
import socket
from datetime import datetime

import pyqtgraph as pg
from PyQt5.QtWidgets import QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout, QLabel, QPushButton
from PyQt5.QtCore import QTimer

HOST = "192.168.10.42"   # Arduino's IP (printed on the OLED and Serial Monitor at startup)
PORT = 12345             # Must match PORT in the Arduino sketch
POLL_MS = 2000           # Arduino samples every 2 s, so asking faster gives repeated values
NUM_POINTS = 300         # Points kept on each graph (300 x 2 s = 10 minutes)
LOG_FILE = "barometer_log.csv"

if len(sys.argv) > 1:
    HOST = sys.argv[1]

mySocket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
mySocket.settimeout(1.0)


def requestReadings():
    """Send 'a' and return (temp, hum, pres) as floats, or None if no answer."""
    # Throw away any late replies from earlier requests that timed out
    mySocket.setblocking(False)
    try:
        while True:
            mySocket.recvfrom(1024)
    except (BlockingIOError, OSError):
        pass
    mySocket.settimeout(1.0)

    mySocket.sendto(b"a", (HOST, PORT))
    try:
        data, _ = mySocket.recvfrom(1024)
    except socket.timeout:
        return None
    parts = data.decode().strip().split(",")
    if len(parts) != 3:
        return None
    try:
        return tuple(float(p) for p in parts)   # "nan" becomes float('nan')
    except ValueError:
        return None


# ---------- Window ----------
app = QApplication([])
window = QMainWindow()
window.setWindowTitle(f"Remote Barometer - {HOST}:{PORT}")
window.setGeometry(100, 100, 900, 750)

container = QWidget()
window.setCentralWidget(container)
mainLayout = QVBoxLayout(container)

# Top row: big value labels
labelStyle = "font-size: 22px; font-weight: bold; padding: 6px;"
tempLabel = QLabel("TEMP -- C")
humLabel = QLabel("HUMID -- %")
presLabel = QLabel("PRESS -- inHg")
valueRow = QHBoxLayout()
for lbl, color in ((tempLabel, "#d62728"), (humLabel, "#1f77b4"), (presLabel, "#2ca02c")):
    lbl.setStyleSheet(labelStyle + f"color: {color};")
    valueRow.addWidget(lbl)
mainLayout.addLayout(valueRow)

# Three stacked graphs sharing the time axis
graphs = pg.GraphicsLayoutWidget()
mainLayout.addWidget(graphs)

tempPlot = graphs.addPlot(row=0, col=0, title="Temperature")
tempPlot.setLabel("left", "Temp", units="C")
humPlot = graphs.addPlot(row=1, col=0, title="Humidity")
humPlot.setLabel("left", "Humidity", units="%")
presPlot = graphs.addPlot(row=2, col=0, title="Pressure (sea-level)")
presPlot.setLabel("left", "Pressure (inHg)")
presPlot.setLabel("bottom", "Time (s)")
for p in (humPlot, presPlot):
    p.setXLink(tempPlot)
for p in (tempPlot, humPlot, presPlot):
    p.showGrid(x=True, y=True, alpha=0.3)

tempCurve = tempPlot.plot(pen=pg.mkPen("#d62728", width=2))
humCurve = humPlot.plot(pen=pg.mkPen("#1f77b4", width=2))
presCurve = presPlot.plot(pen=pg.mkPen("#2ca02c", width=2))

# Bottom row: status + logging button
statusLabel = QLabel("Waiting for Arduino...")
logButton = QPushButton("Start logging to CSV")
bottomRow = QHBoxLayout()
bottomRow.addWidget(statusLabel, 1)
bottomRow.addWidget(logButton)
mainLayout.addLayout(bottomRow)

# ---------- Data ----------
timeData, tempData, humData, presData = [], [], [], []
tStart = time.perf_counter()
logFile = None
logWriter = None


def toggleLogging():
    global logFile, logWriter
    if logFile is None:
        newFile = not _fileHasData(LOG_FILE)
        logFile = open(LOG_FILE, "a", newline="")
        logWriter = csv.writer(logFile)
        if newFile:
            logWriter.writerow(["timestamp", "temp_C", "humidity_pct", "pressure_inHg"])
        logButton.setText("Stop logging")
    else:
        logFile.close()
        logFile = None
        logWriter = None
        logButton.setText("Start logging to CSV")


def _fileHasData(path):
    try:
        with open(path) as f:
            return bool(f.read(1))
    except FileNotFoundError:
        return False


logButton.clicked.connect(toggleLogging)


def fmt(v, decimals):
    return "--" if v != v else f"{v:.{decimals}f}"   # v != v is True only for NaN


def updateGraph():
    readings = requestReadings()
    now = datetime.now().strftime("%H:%M:%S")
    if readings is None:
        statusLabel.setText(f"{now}  No response from {HOST}:{PORT}")
        return

    temp, hum, pres = readings
    t = time.perf_counter() - tStart

    for lst, v in ((timeData, t), (tempData, temp), (humData, hum), (presData, pres)):
        lst.append(v)
        if len(lst) > NUM_POINTS:
            lst.pop(0)

    # connect="finite" leaves a gap where a reading was NaN
    tempCurve.setData(timeData, tempData, connect="finite")
    humCurve.setData(timeData, humData, connect="finite")
    presCurve.setData(timeData, presData, connect="finite")

    tempLabel.setText(f"TEMP {fmt(temp, 1)} C")
    humLabel.setText(f"HUMID {fmt(hum, 1)} %")
    presLabel.setText(f"PRESS {fmt(pres, 2)} inHg")
    statusLabel.setText(f"{now}  Connected to {HOST}:{PORT}" + ("   (logging)" if logWriter else ""))

    if logWriter:
        logWriter.writerow([datetime.now().isoformat(timespec="seconds"), temp, hum, pres])
        logFile.flush()


timer = QTimer()
timer.timeout.connect(updateGraph)
timer.start(POLL_MS)
updateGraph()

window.show()
exitCode = app.exec_()
if logFile:
    logFile.close()
mySocket.close()
sys.exit(exitCode)
