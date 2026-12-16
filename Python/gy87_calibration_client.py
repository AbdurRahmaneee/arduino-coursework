# GY-87 9-axis calibration over Wi-Fi
# Talks to the Arduino sketch gy87_9axis_udp over UDP.
#
#   Accelerometer tab: lay the sensor still on each of its 6 faces and press "Capture" each time.
#   Gyroscope tab:     keep the sensor still and press "Measure offset".
#   Magnetometer tab:  press "Start collecting" and rotate the sensor slowly in every direction.
#   Then press "Send to Arduino": the board saves everything in EEPROM.
#   Live tab:          the board's calibrated readings, to check the result.
#   Roll Pitch Yaw tab: one graph each for the fused angles.
#   Orientation tab:   roll, pitch and yaw. Compares yaw from the magnetometer only, from the
#                      gyro only, and the board's fusion of both.
#
# Run:  python gy87_calibration_client.py              (uses HOST below)
#       python gy87_calibration_client.py 192.168.1.50 (IP from the LED matrix / Serial Monitor)
# If the board doesn't answer at HOST (the router gave it a new IP), the app broadcasts
# a "?" on the network and switches to whichever board answers "GY87".

import sys
import json
import math
import time
import socket
from collections import deque
from datetime import datetime

import numpy as np
import pyqtgraph as pg
from PyQt5.QtWidgets import (QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
                             QGridLayout, QLabel, QPushButton, QGroupBox, QTabWidget, QFileDialog)
from PyQt5.QtCore import QTimer, Qt

HOST = "192.168.10.43"   # Arduino's IP (scrolls on the LED matrix); found automatically if it changes
PORT = 12345             # Must match PORT in the Arduino sketch
POLL_MS = 10             # How often to look for a reply; the next request is sent once it is in
REPLY_TIMEOUT = 0.3      # Ask again if a reply got lost (the board needs ~60 ms per reply)
PLOT_MS = 200            # Redraw plots 5 times a second
HISTORY = 200            # Points on the live graphs (about 12 s)
MAX_MAG_SAMPLES = 6000
ACC_CAPTURE = 20         # Samples averaged per accelerometer position (about 1 s)
GYRO_CAPTURE = 60        # Samples averaged for the gyro offset (about 4 s)
CAL_FILE = "gy87_calibration.json"

if len(sys.argv) > 1:
    HOST = sys.argv[1]

AXES = "XYZ"
COLORS = ("#d62728", "#2ca02c", "#1f77b4")
FACES = ("+X", "-X", "+Y", "-Y", "+Z", "-Z")

mySocket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
mySocket.setblocking(False)
mySocket.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
lastDiscovery = 0.0


def send(msg):
    try:
        mySocket.sendto(msg.encode(), (HOST, PORT))
    except OSError as e:
        statusLabel.setText(f"Send failed: {e}")


# ---------- State ----------
def defaultCal():
    return {"accOffset": np.zeros(3), "accScale": np.ones(3), "gyroOffset": np.zeros(3),
            "magOffset": np.zeros(3), "magScale": np.ones(3)}


boardCal = None                 # what the Arduino has (read with "g")
newCal = {}                     # parts calibrated in this session, same keys as defaultCal()
accFaces = {}                   # "+X" -> averaged (ax, ay, az) for that position
magSamples = []
magCollecting = False
capture = None                  # {"kind": "acc"/"gyro", "data": [...]} while capturing
lastRaw = None
lastCal = None
connected = False
lastReply = time.monotonic()
replyCount = 0
live = [deque(maxlen=HISTORY) for _ in range(9)]
orient = None                   # roll, pitch, yaw fused, yaw magnetometer, yaw gyro (deg)
orientHist = [deque(maxlen=HISTORY) for _ in range(5)]
sensorOk = True
boardRate = 0                   # sensor samples per second on the board
waitingSince = None             # when the unanswered request was sent


def mergedCal():
    """What would be sent: new values where calibrated, otherwise the board's."""
    c = {k: v.copy() for k, v in (boardCal or defaultCal()).items()}
    c.update(newCal)
    return c


# ---------- Window ----------
# Without these, Windows display scaling (125 %, 150 %) draws the graph axes and
# grid smaller than the curves
QApplication.setAttribute(Qt.AA_EnableHighDpiScaling, True)
QApplication.setAttribute(Qt.AA_UseHighDpiPixmaps, True)
app = QApplication([])
window = QMainWindow()
window.setWindowTitle(f"GY-87 Calibration - {HOST}:{PORT}")
window.setGeometry(60, 60, 1300, 880)
container = QWidget()
window.setCentralWidget(container)
mainLayout = QVBoxLayout(container)

topRow = QHBoxLayout()
statusLabel = QLabel("Waiting for Arduino...")
statusLabel.setStyleSheet("font-size: 14px; padding: 4px;")
topRow.addWidget(statusLabel, 1)
readBtn = QPushButton("Read from Arduino")
sendBtn = QPushButton("Send to Arduino")
resetBtn = QPushButton("Reset Arduino calibration")
saveBtn = QPushButton("Save to file")
loadBtn = QPushButton("Load file")
for b in (readBtn, sendBtn, resetBtn, saveBtn, loadBtn):
    b.setMinimumHeight(32)
    topRow.addWidget(b)
sendBtn.setStyleSheet("font-weight: bold;")
mainLayout.addLayout(topRow)

tabs = QTabWidget()
mainLayout.addWidget(tabs)


def compactLegend(plot):
    """Small one-row X/Y/Z legend in the top-right corner, see-through so it hides nothing."""
    return plot.addLegend(offset=(-5, 2), colCount=3, labelTextSize="8pt",
                          brush=pg.mkBrush(0, 0, 0, 120), verSpacing=-6, horSpacing=12)


def resultGrid(title, columns):
    """Group box with one row per axis; returns (box, cells[axis][column])."""
    box = QGroupBox(title)
    grid = QGridLayout(box)
    for c, h in enumerate([""] + list(columns)):
        grid.addWidget(QLabel(f"<b>{h}</b>"), 0, c)
    cells = []
    for r, axis in enumerate(AXES):
        grid.addWidget(QLabel(f"<b>{axis}</b>"), r + 1, 0)
        row = []
        for c in range(len(columns)):
            lbl = QLabel("--")
            grid.addWidget(lbl, r + 1, c + 1)
            row.append(lbl)
        cells.append(row)
    return box, cells


def instructions(text):
    lbl = QLabel(text)
    lbl.setWordWrap(True)
    lbl.setStyleSheet("font-size: 13px; padding: 6px;")
    return lbl


# ----- Live tab -----
liveTab = QWidget()
liveLayout = QVBoxLayout(liveTab)
liveInfo = QLabel("--")
liveInfo.setStyleSheet("font-size: 16px; font-weight: bold; padding: 4px;")
liveLayout.addWidget(liveInfo)
liveGraphs = pg.GraphicsLayoutWidget()
liveLayout.addWidget(liveGraphs)
liveCurves = []
for row, (title, unit) in enumerate((("Accelerometer", "g"), ("Gyroscope", "deg/s"),
                                     ("Magnetometer", "calibrated"))):
    p = liveGraphs.addPlot(row=row, col=0, title=f"{title} ({unit}) - calibrated by the board")
    p.showGrid(x=True, y=True, alpha=0.3)
    compactLegend(p)
    for i in range(3):
        liveCurves.append(p.plot(pen=pg.mkPen(COLORS[i], width=2), name=AXES[i]))
tabs.addTab(liveTab, "Live")

# ----- Roll / pitch / yaw tab -----
rpyTab = QWidget()
rpyLayout = QVBoxLayout(rpyTab)
rpyGraphs = pg.GraphicsLayoutWidget()
rpyLayout.addWidget(rpyGraphs)
rpyPlots, rpyCurves = [], []
for row, name in enumerate(("Roll", "Pitch", "Yaw")):
    p = rpyGraphs.addPlot(row=row, col=0, title=name)
    p.showGrid(x=True, y=True, alpha=0.3)
    p.setLabel("left", "deg")
    p.getViewBox().setLimits(minYRange=10)   # don't zoom in on noise when lying still
    rpyPlots.append(p)
    rpyCurves.append(p.plot(pen=pg.mkPen(COLORS[row], width=2)))
tabs.addTab(rpyTab, "Roll Pitch Yaw")

# ----- Orientation tab -----
orientTab = QWidget()
orientLayout = QVBoxLayout(orientTab)
orientLayout.addWidget(instructions(
    "<b>Fused</b> yaw follows the gyro for quick turns and the magnetometer in the long run. "
    "<b>Magnetometer only</b> is noisy and jumps when shaken. <b>Gyro only</b> is smooth but "
    "slowly drifts away. Turn the sensor quickly, shake it, and leave it to compare them."))
orientLabel = QLabel("--")
orientLabel.setStyleSheet("font-size: 22px; font-weight: bold; padding: 4px;")
orientLayout.addWidget(orientLabel)
yawLabel = QLabel("--")
yawLabel.setStyleSheet("font-size: 14px; padding: 4px;")
orientLayout.addWidget(yawLabel)
gyroYawBtn = QPushButton("Restart gyro-only yaw from fused yaw")
gyroYawBtn.setMinimumHeight(32)
orientLayout.addWidget(gyroYawBtn)
orientGraphs = pg.GraphicsLayoutWidget()
orientLayout.addWidget(orientGraphs, 1)
p = orientGraphs.addPlot(row=0, col=0, title="Yaw (deg, 0 = magnetic north, can run past 360)")
p.showGrid(x=True, y=True, alpha=0.3)
compactLegend(p)
yawCurves = [p.plot(pen=pg.mkPen(c, width=w), name=n) for c, w, n in
             (("#d62728", 1, "Magnetometer only"), ("#2ca02c", 2, "Gyro only"), ("#4da3ff", 3, "Fused"))]
p = orientGraphs.addPlot(row=1, col=0, title="Roll and pitch (deg)")
p.showGrid(x=True, y=True, alpha=0.3)
compactLegend(p)
tiltCurves = [p.plot(pen=pg.mkPen(c, width=2), name=n) for c, n in
              (("#d62728", "Roll"), ("#2ca02c", "Pitch"))]
tabs.addTab(orientTab, "Orientation")

# ----- Accelerometer tab -----
accTab = QWidget()
accLayout = QVBoxLayout(accTab)
accLayout.addWidget(instructions(
    "Lay the sensor <b>completely still</b> on each of its 6 faces (flat on the table, then upside "
    "down, then on each side) and press <b>Capture position</b> each time. The app works out which "
    "face is down. When all 6 are done the new calibration appears below."))
accRawLabel = QLabel("Raw: --")
accRawLabel.setStyleSheet("font-size: 18px; font-weight: bold; padding: 4px;")
accLayout.addWidget(accRawLabel)
accBtnRow = QHBoxLayout()
accCaptureBtn = QPushButton("Capture position")
accClearBtn = QPushButton("Clear positions")
for b in (accCaptureBtn, accClearBtn):
    b.setMinimumHeight(40)
    accBtnRow.addWidget(b)
accLayout.addLayout(accBtnRow)
faceBox = QGroupBox("Positions (axis pointing up -> measured g)")
faceGrid = QGridLayout(faceBox)
faceLabels = {}
for i, f in enumerate(FACES):
    faceGrid.addWidget(QLabel(f"<b>{f} up</b>"), i // 2, (i % 2) * 2)
    lbl = QLabel("not captured")
    faceGrid.addWidget(lbl, i // 2, (i % 2) * 2 + 1)
    faceLabels[f] = lbl
accLayout.addWidget(faceBox)
accBox, accCells = resultGrid("Accelerometer calibration",
                              ("Min (g)", "Max (g)", "New offset", "New scale",
                               "Board offset", "Board scale"))
accLayout.addWidget(accBox)
accLayout.addStretch()
tabs.addTab(accTab, "Accelerometer")

# ----- Gyroscope tab -----
gyroTab = QWidget()
gyroLayout = QVBoxLayout(gyroTab)
gyroLayout.addWidget(instructions(
    "A gyro that is not moving should read 0 deg/s, but every chip has a small offset. Put the "
    "sensor down, <b>don't touch it or the table</b>, and press <b>Measure offset</b> (4 seconds)."))
gyroBtn = QPushButton("Measure offset")
gyroBtn.setMinimumHeight(40)
gyroLayout.addWidget(gyroBtn)
gyroPlot = pg.PlotWidget(title="Raw gyro (deg/s)")
gyroPlot.showGrid(x=True, y=True, alpha=0.3)
compactLegend(gyroPlot)
gyroRawCurves = [gyroPlot.plot(pen=pg.mkPen(COLORS[i], width=2), name=AXES[i]) for i in range(3)]
gyroRawHist = [deque(maxlen=HISTORY) for _ in range(3)]
gyroLayout.addWidget(gyroPlot, 1)
gyroBox, gyroCells = resultGrid("Gyroscope calibration", ("New offset (deg/s)", "Board offset (deg/s)"))
gyroLayout.addWidget(gyroBox)
tabs.addTab(gyroTab, "Gyroscope")

# ----- Magnetometer tab -----
magTab = QWidget()
magLayout = QHBoxLayout(magTab)
magPlots = pg.GraphicsLayoutWidget()
magLayout.addWidget(magPlots, 3)
PAIRS = ((0, 1), (0, 2), (1, 2))
rawScatter, calScatter = [], []
ring = np.linspace(0, 2 * np.pi, 120)
for row, title in enumerate(("Raw", "Calibrated")):
    for col, (a, b) in enumerate(PAIRS):
        p = magPlots.addPlot(row=row, col=col, title=f"{title} {AXES[a]}-{AXES[b]}")
        p.setAspectLocked(True)
        p.showGrid(x=True, y=True, alpha=0.3)
        p.addLine(x=0, pen=pg.mkPen("#888"))
        p.addLine(y=0, pen=pg.mkPen("#888"))
        s = pg.ScatterPlotItem(size=3, pen=None, brush=pg.mkBrush(COLORS[col]))
        p.addItem(s)
        if title == "Raw":
            rawScatter.append(s)
        else:
            p.plot(np.cos(ring), np.sin(ring), pen=pg.mkPen("#ffbf00", width=2))
            p.setXRange(-1.5, 1.5)
            p.setYRange(-1.5, 1.5)
            calScatter.append(s)
magSide = QVBoxLayout()
magLayout.addLayout(magSide, 2)
magSide.addWidget(instructions(
    "Press <b>Start collecting</b> and slowly rotate the sensor in every direction: turn it "
    "around, tilt it, put it upside down and on its sides. Stop when the calibrated plots are "
    "round and touch the yellow ring on all sides. Keep magnets and metal away."))
magStartBtn = QPushButton("Start collecting")
magClearBtn = QPushButton("Clear samples")
for b in (magStartBtn, magClearBtn):
    b.setMinimumHeight(40)
    magSide.addWidget(b)
magCountLabel = QLabel("Samples: 0")
magSide.addWidget(magCountLabel)
magBox, magCells = resultGrid("Magnetometer calibration",
                              ("Min", "Max", "New offset", "New scale", "Board offset", "Board scale"))
magSide.addWidget(magBox)
magSide.addStretch()
tabs.addTab(magTab, "Magnetometer")


# ---------- Calibration maths ----------
def computeAcc():
    if any(f not in accFaces for f in FACES):
        return None
    mx = np.array([accFaces["+X"][0], accFaces["+Y"][1], accFaces["+Z"][2]])
    mn = np.array([accFaces["-X"][0], accFaces["-Y"][1], accFaces["-Z"][2]])
    return (mx + mn) / 2, 2 / (mx - mn), mn, mx


def fitMag(a):
    """Best-fitting ellipsoid through all samples (offset and scale per axis), ignoring outliers.
    Returns None if the samples don't cover enough directions for a reliable fit."""
    x = a / 1000.0                           # keeps the numbers near 1 for the solver
    keep = np.ones(len(x), bool)
    for _ in range(5):
        if keep.sum() < 50:
            return None
        k = x[keep]
        params, _, rank, _ = np.linalg.lstsq(np.hstack([k ** 2, k]), np.ones(len(k)), rcond=None)
        A, B = params[:3], params[3:]
        if rank < 6 or np.any(A == 0):
            return None
        centre = -B / (2 * A)
        q = A / (1 + np.sum(A * centre ** 2))
        if np.any(q <= 0):
            return None
        error = np.abs(np.linalg.norm((x - centre) * np.sqrt(q), axis=1) - 1)
        keep = error < max(3 * error[keep].std(), 0.02)
    return centre * 1000, np.sqrt(q) / 1000


def computeMag():
    if len(magSamples) < 20:
        return None
    a = np.array(magSamples, dtype=float)
    mx, mn = a.max(axis=0), a.min(axis=0)
    if np.any(mx - mn <= 0):
        return None
    offset, scale = (mx + mn) / 2, 2 / (mx - mn)
    fit = fitMag(a)
    # Use the fit only where it roughly agrees with min/max; it can go wild on poor coverage
    if fit and np.all(np.abs(fit[0] - offset) * scale < 0.2) and np.all(np.abs(fit[1] / scale - 1) < 0.2):
        offset, scale = fit
    return offset, scale, mn, mx


# ---------- Actions ----------
def startAccCapture():
    global capture
    if capture:
        return
    capture = {"kind": "acc", "data": []}
    statusLabel.setText("Capturing accelerometer position - keep still...")


def finishAccCapture(data):
    a = np.array(data)
    acc, gyro = a[:, 0:3], a[:, 3:6]
    if acc.std(axis=0).max() > 0.02 or np.abs(gyro - gyro.mean(axis=0)).max() > 15:
        statusLabel.setText("Sensor moved during capture - keep it still and try again")
        return
    avg = acc.mean(axis=0)
    axis = int(np.argmax(np.abs(avg)))
    if abs(avg[axis]) < 0.8:
        statusLabel.setText("No axis is pointing straight up - lay the sensor flat on one face")
        return
    face = ("+" if avg[axis] > 0 else "-") + AXES[axis]
    accFaces[face] = avg
    faceLabels[face].setText(f"{avg[axis]:+.4f} g")
    done = sum(f in accFaces for f in FACES)
    statusLabel.setText(f"Captured {face} up ({done}/6)")
    res = computeAcc()
    if res:
        newCal["accOffset"], newCal["accScale"] = res[0], res[1]
        statusLabel.setText("Accelerometer calibrated - press Send to Arduino")
    refreshTables()


def clearAcc():
    accFaces.clear()
    newCal.pop("accOffset", None)
    newCal.pop("accScale", None)
    for lbl in faceLabels.values():
        lbl.setText("not captured")
    refreshTables()


def startGyroCapture():
    global capture
    if capture:
        return
    capture = {"kind": "gyro", "data": []}
    statusLabel.setText("Measuring gyro offset - don't touch anything (4 s)...")


def finishGyroCapture(data):
    gyro = np.array(data)[:, 3:6]
    if np.abs(gyro - gyro.mean(axis=0)).max() > 2.0:
        statusLabel.setText("Sensor moved while measuring the gyro - try again")
        return
    newCal["gyroOffset"] = gyro.mean(axis=0)
    statusLabel.setText("Gyro offset measured - press Send to Arduino")
    refreshTables()


def toggleMag():
    global magCollecting
    magCollecting = not magCollecting
    magStartBtn.setText("Stop collecting" if magCollecting else "Start collecting")
    statusLabel.setText("Collecting: rotate the sensor slowly in every direction"
                        if magCollecting else "Magnetometer collection stopped")


def clearMag():
    magSamples.clear()
    newCal.pop("magOffset", None)
    newCal.pop("magScale", None)
    for s in rawScatter + calScatter:
        s.clear()
    refreshTables()


def sendCalibration():
    if not newCal:
        statusLabel.setText("Nothing new to send - calibrate at least one sensor first")
        return
    if magCollecting:
        toggleMag()
    res = computeMag()                       # use every sample collected so far
    if res:
        newCal["magOffset"], newCal["magScale"] = res[0], res[1]
    c = mergedCal()
    vals = (list(c["accOffset"]) + list(c["accScale"]) + list(c["gyroOffset"]) +
            list(c["magOffset"]) + list(c["magScale"]))
    send("c," + ",".join(f"{v:.7g}" for v in vals))
    statusLabel.setText("Calibration sent, waiting for OK...")


def saveFile():
    c = mergedCal()
    data = {"saved": datetime.now().isoformat(timespec="seconds"),
            **{k: v.tolist() for k, v in c.items()},
            "accFaces": {f: v.tolist() for f, v in accFaces.items()},
            "magSamples": len(magSamples)}
    path, _ = QFileDialog.getSaveFileName(window, "Save calibration", CAL_FILE, "JSON (*.json)")
    if path:
        with open(path, "w") as f:
            json.dump(data, f, indent=2)
        statusLabel.setText(f"Saved {path}")


def loadFile():
    path, _ = QFileDialog.getOpenFileName(window, "Load calibration", CAL_FILE, "JSON (*.json)")
    if not path:
        return
    try:
        with open(path) as f:
            data = json.load(f)
        loaded = {k: np.array(data[k], dtype=float) for k in defaultCal()}
    except (OSError, KeyError, ValueError) as e:
        statusLabel.setText(f"Could not load {path}: {e}")
        return
    clearMag()                              # loaded values replace anything collected here
    newCal.update(loaded)
    refreshTables()
    statusLabel.setText(f"Loaded {path} - press Send to Arduino to put it on the board")


readBtn.clicked.connect(lambda: send("g"))
gyroYawBtn.clicked.connect(lambda: send("z"))
sendBtn.clicked.connect(sendCalibration)
resetBtn.clicked.connect(lambda: send("x"))
saveBtn.clicked.connect(saveFile)
loadBtn.clicked.connect(loadFile)
accCaptureBtn.clicked.connect(startAccCapture)
accClearBtn.clicked.connect(clearAcc)
gyroBtn.clicked.connect(startGyroCapture)
magStartBtn.clicked.connect(toggleMag)
magClearBtn.clicked.connect(clearMag)


# ---------- Networking ----------
def handleReply(text, addr):
    global boardCal, lastReply, replyCount, connected, lastRaw, lastCal, capture, HOST
    global orient, sensorOk, boardRate, waitingSince
    if text == "GY87":                       # answer to a discovery broadcast
        if addr[0] != HOST:
            HOST = addr[0]
            window.setWindowTitle(f"GY-87 Calibration - {HOST}:{PORT}")
            statusLabel.setText(f"Found the board at {HOST}")
        return
    if addr[0] != HOST:
        return
    lastReply = time.monotonic()
    replyCount += 1
    if not connected:
        connected = True
        statusLabel.setText(f"Connected to {HOST}:{PORT}")
        send("g")
    parts = text.split(",")

    if len(parts) == 18:                     # sketch from before the yaw fusion
        waitingSince = None
        statusLabel.setText("The board runs an old sketch - upload gy87_9axis_udp again")

    elif len(parts) == 26:                   # 9 raw, 9 calibrated, 5 angles, ok, rate, time
        waitingSince = None
        try:
            v = [float(p) for p in parts]
        except ValueError:
            return
        if not v[23]:                        # old values: never plot or calibrate with them
            sensorOk, capture = False, None
            statusLabel.setText("SENSOR NOT ANSWERING - check the GY-87 wires (the board keeps retrying)")
            return
        if not sensorOk:
            sensorOk = True
            statusLabel.setText("Sensor is working again")
        lastRaw, lastCal, orient, boardRate = np.array(v[:9]), np.array(v[9:18]), v[18:23], v[24]
        for i in range(5):
            orientHist[i].append(orient[i])
        for i in range(9):
            live[i].append(lastCal[i])
        for i in range(3):
            gyroRawHist[i].append(lastRaw[3 + i])
        if magCollecting and len(magSamples) < MAX_MAG_SAMPLES:
            magSamples.append(tuple(lastRaw[6:9]))
        if capture:
            capture["data"].append(lastRaw)
            need = ACC_CAPTURE if capture["kind"] == "acc" else GYRO_CAPTURE
            if len(capture["data"]) >= need:
                done, capture = capture, None
                (finishAccCapture if done["kind"] == "acc" else finishGyroCapture)(done["data"])

    elif len(parts) == 15:                   # calibration stored on the board
        try:
            v = np.array([float(p) for p in parts])
        except ValueError:
            return
        boardCal = {"accOffset": v[0:3], "accScale": v[3:6], "gyroOffset": v[6:9],
                    "magOffset": v[9:12], "magScale": v[12:15]}
        refreshTables()

    elif text == "OK":
        statusLabel.setText("Arduino: OK")
        send("g")
    else:
        statusLabel.setText(f"Arduino: {text}")


def poll():
    global connected, lastDiscovery, waitingSince
    while True:
        try:
            data, addr = mySocket.recvfrom(1024)
        except (BlockingIOError, ConnectionResetError, OSError):
            break
        handleReply(data.decode(errors="ignore").strip(), addr)
    now = time.monotonic()
    if waitingSince is None or now - waitingSince > REPLY_TIMEOUT:
        waitingSince = now
        send("r")
    if now - lastReply > 2.0:
        connected = False
        statusLabel.setText(f"No reply from {HOST}:{PORT} - searching the network for the board...")
        if now - lastDiscovery > 2.0:
            lastDiscovery = now
            try:
                mySocket.sendto(b"?", ("255.255.255.255", PORT))
            except OSError:
                pass


# ---------- Display ----------
def setCells(cells, col, values, fmt):
    for r in range(3):
        cells[r][col].setText("--" if values is None else format(values[r], fmt))


def refreshTables():
    acc = computeAcc()
    setCells(accCells, 0, acc and acc[2], ".4f")
    setCells(accCells, 1, acc and acc[3], ".4f")
    setCells(accCells, 2, newCal.get("accOffset"), ".4f")
    setCells(accCells, 3, newCal.get("accScale"), ".5f")
    setCells(gyroCells, 0, newCal.get("gyroOffset"), ".3f")
    mag = computeMag()
    setCells(magCells, 0, mag and mag[2], ".0f")
    setCells(magCells, 1, mag and mag[3], ".0f")
    setCells(magCells, 2, newCal.get("magOffset"), ".1f")
    setCells(magCells, 3, newCal.get("magScale"), ".6f")
    b = boardCal
    setCells(accCells, 4, b and b["accOffset"], ".4f")
    setCells(accCells, 5, b and b["accScale"], ".5f")
    setCells(gyroCells, 1, b and b["gyroOffset"], ".3f")
    setCells(magCells, 4, b and b["magOffset"], ".1f")
    setCells(magCells, 5, b and b["magScale"], ".6f")


def redraw():
    for i in range(9):
        liveCurves[i].setData(list(live[i]))
    for i in range(3):
        gyroRawCurves[i].setData(list(gyroRawHist[i]))

    if lastCal is not None:
        a, g, m = lastCal[0:3], lastCal[3:6], lastCal[6:9]
        roll, pitch, yaw, yawMag, yawGyro = orient
        mLen = np.linalg.norm(m)
        warning = "    MAGNETIC INTERFERENCE" if abs(mLen - 1) > 0.2 else ""
        liveInfo.setText(f"|a| = {np.linalg.norm(a):.3f} g    |gyro| = {np.linalg.norm(g):.2f} deg/s    "
                         f"|m| = {mLen:.3f}{warning}    {boardRate:.0f} samples/s")
        orientLabel.setText(f"Roll {roll:+.1f}°     Pitch {pitch:+.1f}°     Yaw {yaw:.1f}°")
        yawLabel.setText(f"Magnetometer only {yawMag:.1f}°     Gyro only {yawGyro:.1f}°     "
                         f"Fused {yaw:.1f}°" +
                         ("     Magnetic interference: move away from metal, or recalibrate" if warning else ""))
        # Unwrap so a turn past north is a smooth line instead of a 360 -> 0 jump
        fused = np.degrees(np.unwrap(np.radians(list(orientHist[2]))))
        for curve, hist in ((yawCurves[0], orientHist[3]), (yawCurves[1], orientHist[4])):
            curve.setData(fused + (np.array(hist) - fused + 180) % 360 - 180)
        yawCurves[2].setData(fused)
        tiltCurves[0].setData(list(orientHist[0]))
        tiltCurves[1].setData(list(orientHist[1]))
        for i, values in enumerate((list(orientHist[0]), list(orientHist[1]), fused)):
            rpyCurves[i].setData(values)
        rpyPlots[0].setTitle(f"Roll  {roll:+.1f}°", size="14pt")
        rpyPlots[1].setTitle(f"Pitch  {pitch:+.1f}°", size="14pt")
        rpyPlots[2].setTitle(f"Yaw  {yaw:.1f}°   (0 = magnetic north, the graph can run past 360)", size="14pt")
        r = lastRaw
        accRawLabel.setText(f"Raw: X {r[0]:+.3f} g    Y {r[1]:+.3f} g    Z {r[2]:+.3f} g")

    if magSamples:
        a = np.array(magSamples, dtype=float)
        res = computeMag()
        if res:
            newCal["magOffset"], newCal["magScale"] = res[0], res[1]
        c = mergedCal()
        calibrated = (a - c["magOffset"]) * c["magScale"]
        for i, (ia, ib) in enumerate(PAIRS):
            rawScatter[i].setData(a[:, ia], a[:, ib])
            calScatter[i].setData(calibrated[:, ia], calibrated[:, ib])
        magCountLabel.setText(f"Samples: {len(magSamples)} / {MAX_MAG_SAMPLES}")
        refreshTables()


pollTimer = QTimer()
pollTimer.timeout.connect(poll)
pollTimer.start(POLL_MS)
plotTimer = QTimer()
plotTimer.timeout.connect(redraw)
plotTimer.start(PLOT_MS)

send("g")
window.show()
sys.exit(app.exec_())
