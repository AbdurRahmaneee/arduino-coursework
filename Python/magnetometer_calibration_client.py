# Wireless magnetometer calibration + compass
# Talks to the Arduino sketch magnetometer_calibration_udp over Wi-Fi (UDP).
#
#   1. Press "Start collecting" and slowly rotate the sensor in every direction
#      (figure-8s, tilt it over on every side) until the raw plots are full ellipses.
#   2. Watch the "Calibrated" plots turn into circles of radius ~1 centred on 0.
#   3. Press "Send to Arduino". The board saves the calibration in EEPROM and its
#      heading now uses it (compare "Board heading" and "PC heading").
#
# Run:  python magnetometer_calibration_client.py              (uses HOST below)
#       python magnetometer_calibration_client.py 192.168.1.50 (IP from the Serial Monitor)

import sys
import csv
import json
import math
import socket
import time
from datetime import datetime

import numpy as np
import pyqtgraph as pg
from PyQt5.QtWidgets import (QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
                             QGridLayout, QLabel, QPushButton, QPlainTextEdit, QGroupBox)
from PyQt5.QtCore import QTimer

HOST = "192.168.10.42"   # Arduino's IP (printed on the Serial Monitor at startup)
PORT = 12345             # Must match PORT in the Arduino sketch
POLL_MS = 50             # Ask for a reading 20 times a second
PLOT_MS = 200            # Redraw the scatter plots 5 times a second
MAX_SAMPLES = 6000       # Calibration points kept (6000 x 50 ms = 5 minutes of rotating)
HISTORY = 400            # Points on the heading graph (400 x 50 ms = 20 s)
CAL_FILE = "magnetometer_calibration.json"
SAMPLES_FILE = "magnetometer_samples.csv"

if len(sys.argv) > 1:
    HOST = sys.argv[1]

mySocket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
mySocket.setblocking(False)


def send(msg):
    try:
        mySocket.sendto(msg.encode(), (HOST, PORT))
    except OSError as e:
        statusLabel.setText(f"Send failed: {e}")


# ---------- State ----------
collecting = False
samples = []                 # raw (x, y, z) collected for calibration
boardCal = None              # calibration currently on the Arduino (offsets, scales)
timer_clock = time.monotonic
lastReply = timer_clock()    # time of the last reply, for the connection indicator
replyCount = 0
connected = False            # False until the board answers (and again after a dropout)
headingBoard = []
headingPC = []


def computeCalibration():
    """Min/max (hard-iron offset + soft-iron scale) calibration, same maths as lesson 86."""
    if len(samples) < 20:
        return None
    a = np.array(samples, dtype=float)
    mx, mn = a.max(axis=0), a.min(axis=0)
    span = mx - mn
    if np.any(span <= 0):
        return None
    offsets = (mx + mn) / 2.0
    scales = 2.0 / span
    return offsets, scales, mn, mx


def activeCalibration():
    """New calibration while/after collecting, otherwise the one on the board."""
    c = computeCalibration()
    if c is not None:
        return c[0], c[1]
    if boardCal is not None:
        return boardCal
    return np.zeros(3), np.ones(3)


def headingFrom(x, y, offsets, scales):
    cx = (x - offsets[0]) * scales[0]
    cy = (y - offsets[1]) * scales[1]
    h = math.degrees(math.atan2(cy, cx))
    return h + 360 if h < 0 else h


# ---------- Window ----------
app = QApplication([])
window = QMainWindow()
window.setWindowTitle(f"Magnetometer Calibration - {HOST}:{PORT}")
window.setGeometry(60, 60, 1400, 860)

container = QWidget()
window.setCentralWidget(container)
mainLayout = QHBoxLayout(container)

# ----- Left: scatter plots -----
plots = pg.GraphicsLayoutWidget()
mainLayout.addWidget(plots, 3)

PAIRS = (("X", "Y", 0, 1), ("X", "Z", 0, 2), ("Y", "Z", 1, 2))
PAIR_COLORS = ("#d62728", "#2ca02c", "#1f77b4")
rawScatter, calScatter = [], []
unitCircle = np.linspace(0, 2 * np.pi, 120)

for row, title in enumerate(("Raw", "Calibrated")):
    for col, (a, b, _, _) in enumerate(PAIRS):
        p = plots.addPlot(row=row, col=col, title=f"{title} {a}-{b}")
        p.setAspectLocked(True)
        p.showGrid(x=True, y=True, alpha=0.3)
        p.setLabel("bottom", a)
        p.setLabel("left", b)
        p.addLine(x=0, pen=pg.mkPen("#888", width=1))
        p.addLine(y=0, pen=pg.mkPen("#888", width=1))
        s = pg.ScatterPlotItem(size=3, pen=None, brush=pg.mkBrush(PAIR_COLORS[col]))
        p.addItem(s)
        if title == "Raw":
            rawScatter.append(s)
        else:
            p.plot(np.cos(unitCircle), np.sin(unitCircle), pen=pg.mkPen("#ffbf00", width=2))
            p.setXRange(-1.5, 1.5)
            p.setYRange(-1.5, 1.5)
            calScatter.append(s)

# ----- Right: compass, heading graph, controls -----
right = QVBoxLayout()
mainLayout.addLayout(right, 2)

statusLabel = QLabel("Waiting for Arduino...")
statusLabel.setStyleSheet("font-size: 14px; padding: 4px;")
right.addWidget(statusLabel)

headRow = QHBoxLayout()
boardHeadLabel = QLabel("Board heading: --")
pcHeadLabel = QLabel("PC heading: --")
boardHeadLabel.setStyleSheet("font-size: 22px; font-weight: bold; color: #1f77b4;")
pcHeadLabel.setStyleSheet("font-size: 22px; font-weight: bold; color: #d62728;")
headRow.addWidget(boardHeadLabel)
headRow.addWidget(pcHeadLabel)
right.addLayout(headRow)

# Compass dial: N at the top, heading turns clockwise
dial = pg.PlotWidget()
dial.setAspectLocked(True)
dial.hideAxis("bottom")
dial.hideAxis("left")
dial.setMouseEnabled(False, False)
dial.setXRange(-1.3, 1.3)
dial.setYRange(-1.3, 1.3)
dial.plot(np.cos(unitCircle), np.sin(unitCircle), pen=pg.mkPen("#aaa", width=2))
for deg in range(0, 360, 30):
    r = math.radians(deg)
    dial.plot([0.9 * math.sin(r), math.sin(r)], [0.9 * math.cos(r), math.cos(r)], pen=pg.mkPen("#aaa"))
for txt, (tx, ty) in (("N", (0, 1.15)), ("E", (1.15, 0)), ("S", (0, -1.15)), ("W", (-1.15, 0))):
    t = pg.TextItem(txt, anchor=(0.5, 0.5), color="w")
    t.setPos(tx, ty)
    dial.addItem(t)
boardNeedle = dial.plot([0, 0], [0, 0], pen=pg.mkPen("#1f77b4", width=5))
pcNeedle = dial.plot([0, 0], [0, 0], pen=pg.mkPen("#d62728", width=2))
right.addWidget(dial, 3)

headPlot = pg.PlotWidget(title="Heading (deg)")
headPlot.setYRange(0, 360)
headPlot.showGrid(x=True, y=True, alpha=0.3)
headPlot.addLegend()
boardCurve = headPlot.plot(pen=pg.mkPen("#1f77b4", width=2), name="Board")
pcCurve = headPlot.plot(pen=pg.mkPen("#d62728", width=1), name="PC (new cal)")
right.addWidget(headPlot, 2)

# Calibration numbers
calBox = QGroupBox("Calibration")
calGrid = QGridLayout(calBox)
for c, h in enumerate(("", "Min", "Max", "New offset", "New scale", "Board offset", "Board scale")):
    calGrid.addWidget(QLabel(f"<b>{h}</b>"), 0, c)
calCells = []
for r, axis in enumerate("XYZ"):
    calGrid.addWidget(QLabel(f"<b>{axis}</b>"), r + 1, 0)
    rowCells = []
    for c in range(6):
        lbl = QLabel("--")
        calGrid.addWidget(lbl, r + 1, c + 1)
        rowCells.append(lbl)
    calCells.append(rowCells)
sampleLabel = QLabel("Samples: 0")
calGrid.addWidget(sampleLabel, 4, 0, 1, 7)
right.addWidget(calBox)

# Buttons
btnGrid = QGridLayout()
startBtn = QPushButton("Start collecting")
clearBtn = QPushButton("Clear samples")
sendBtn = QPushButton("Send to Arduino")
readBtn = QPushButton("Read from Arduino")
resetBtn = QPushButton("Reset Arduino calibration")
saveBtn = QPushButton("Save to file")
for i, b in enumerate((startBtn, clearBtn, sendBtn, readBtn, resetBtn, saveBtn)):
    b.setMinimumHeight(34)
    btnGrid.addWidget(b, i // 3, i % 3)
right.addLayout(btnGrid)

codeBox = QPlainTextEdit()
codeBox.setReadOnly(True)
codeBox.setMaximumHeight(110)
codeBox.setPlaceholderText("Arduino code for the new calibration appears here "
                           "(paste into calibrating_magnetometer.ino if you want it hard-coded).")
right.addWidget(codeBox)


# ---------- Button actions ----------
def toggleCollecting():
    global collecting
    collecting = not collecting
    startBtn.setText("Stop collecting" if collecting else "Start collecting")
    statusLabel.setText("Collecting: rotate the sensor slowly in every direction"
                        if collecting else "Collection stopped")


def clearSamples():
    samples.clear()
    for s in rawScatter + calScatter:
        s.clear()
    codeBox.clear()
    statusLabel.setText("Samples cleared")


def sendCalibration():
    c = computeCalibration()
    if c is None:
        statusLabel.setText("Collect samples first (rotate the sensor in every direction)")
        return
    if collecting:
        toggleCollecting()               # freeze the samples so the board gets what you see
    offsets, scales, _, _ = c
    send("c," + ",".join(f"{v:.2f}" for v in offsets) + "," + ",".join(f"{v:.6f}" for v in scales))
    statusLabel.setText("Calibration sent, waiting for OK...")


def saveCalibration():
    c = computeCalibration()
    if c is None:
        statusLabel.setText("Nothing to save yet")
        return
    offsets, scales, mn, mx = c
    data = {"saved": datetime.now().isoformat(timespec="seconds"), "samples": len(samples),
            "offsets": offsets.tolist(), "scales": scales.tolist(),
            "min": mn.tolist(), "max": mx.tolist()}
    with open(CAL_FILE, "w") as f:
        json.dump(data, f, indent=2)
    with open(SAMPLES_FILE, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["x", "y", "z"])
        w.writerows(samples)
    statusLabel.setText(f"Saved {CAL_FILE} and {SAMPLES_FILE}")


startBtn.clicked.connect(toggleCollecting)
clearBtn.clicked.connect(clearSamples)
sendBtn.clicked.connect(sendCalibration)
readBtn.clicked.connect(lambda: send("g"))
resetBtn.clicked.connect(lambda: send("x"))
saveBtn.clicked.connect(saveCalibration)


# ---------- Networking ----------
def handleReply(text):
    global boardCal, lastReply, replyCount, connected
    lastReply = timer_clock()
    replyCount += 1
    if not connected:                        # board (re)appeared, e.g. after a power swap
        connected = True
        statusLabel.setText(f"Connected to {HOST}:{PORT}")
        send("g")
    parts = text.split(",")

    if len(parts) == 4:                      # "x,y,z,heading"
        try:
            x, y, z = (int(float(p)) for p in parts[:3])
            hBoard = float(parts[3])
        except ValueError:
            return
        if collecting and len(samples) < MAX_SAMPLES:
            samples.append((x, y, z))
            if len(samples) == MAX_SAMPLES:
                statusLabel.setText(f"Reached {MAX_SAMPLES} samples, collection full")
        offsets, scales = activeCalibration()
        hPC = headingFrom(x, y, offsets, scales)
        updateHeading(hBoard, hPC)

    elif len(parts) == 6:                    # calibration read from the board
        try:
            v = [float(p) for p in parts]
        except ValueError:
            return
        boardCal = (np.array(v[:3]), np.array(v[3:]))
        for r in range(3):
            calCells[r][4].setText(f"{v[r]:.1f}")
            calCells[r][5].setText(f"{v[r + 3]:.6f}")
        statusLabel.setText("Read calibration from Arduino")

    elif text == "OK":
        statusLabel.setText("Arduino: OK (saved to EEPROM)")
        send("g")                            # refresh the board columns
    else:
        statusLabel.setText(f"Arduino: {text}")


def poll():
    global connected
    # Read everything that has arrived, then ask for the next reading
    while True:
        try:
            data, _ = mySocket.recvfrom(1024)
        except (BlockingIOError, ConnectionResetError, OSError):
            break
        handleReply(data.decode(errors="ignore").strip())
    send("r")

    if timer_clock() - lastReply > 2.0:
        connected = False
        statusLabel.setText(f"No reply from {HOST}:{PORT} - check the IP and Wi-Fi")


def updateHeading(hBoard, hPC):
    boardHeadLabel.setText(f"Board heading: {hBoard:6.1f}°")
    pcHeadLabel.setText(f"PC heading: {hPC:6.1f}°")
    for needle, h, length in ((boardNeedle, hBoard, 1.0), (pcNeedle, hPC, 0.8)):
        r = math.radians(h)
        needle.setData([0, length * math.sin(r)], [0, length * math.cos(r)])
    headingBoard.append(hBoard)
    headingPC.append(hPC)
    del headingBoard[:-HISTORY]
    del headingPC[:-HISTORY]
    boardCurve.setData(headingBoard)
    pcCurve.setData(headingPC)


def redrawPlots():
    sampleLabel.setText(f"Samples: {len(samples)} / {MAX_SAMPLES}    "
                        f"Replies: {replyCount}")
    if not samples:
        return
    a = np.array(samples, dtype=float)
    offsets, scales = activeCalibration()
    calibrated = (a - offsets) * scales
    for i, (_, _, ia, ib) in enumerate(PAIRS):
        rawScatter[i].setData(a[:, ia], a[:, ib])
        calScatter[i].setData(calibrated[:, ia], calibrated[:, ib])

    c = computeCalibration()
    if c is None:
        return
    offsets, scales, mn, mx = c
    for r in range(3):
        calCells[r][0].setText(f"{mn[r]:.0f}")
        calCells[r][1].setText(f"{mx[r]:.0f}")
        calCells[r][2].setText(f"{offsets[r]:.1f}")
        calCells[r][3].setText(f"{scales[r]:.6f}")
    codeBox.setPlainText(
        f"float xOffset = {offsets[0]:.2f};\nfloat yOffset = {offsets[1]:.2f};\n"
        f"float zOffset = {offsets[2]:.2f};\nfloat xScale = {scales[0]:.6f};\n"
        f"float yScale = {scales[1]:.6f};\nfloat zScale = {scales[2]:.6f};")



pollTimer = QTimer()
pollTimer.timeout.connect(poll)
pollTimer.start(POLL_MS)

plotTimer = QTimer()
plotTimer.timeout.connect(redrawPlots)
plotTimer.start(PLOT_MS)

send("g")                                   # show what the board already has
window.show()
sys.exit(app.exec_())
