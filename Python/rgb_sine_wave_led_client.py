import pyqtgraph as pg
from PyQt5.QtWidgets import *
from PyQt5.QtCore import *
from PyQt5.QtGui import QGuiApplication
import sys
from math import sin,pi
import time
import socket

# Arduino’s IP address (from Arduino Serial Monitor)
HOST = "192.168.10.42"  # Use Your Arduino's IP. It will print when
                        #You Run the Arduino Server Program
PORT = 12345            # Must match Arduino’s UDP port

# Create a UDP socket
mySocket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

SEND_EVERY = 2          # Send brightness every Nth timer tick (2 -> ~50 packets/s)
tickCount = 0

Period = 5
frequency = 1/Period
numPoints = 375
timeStep = Period/numPoints

# Three evenly spaced phases: 0, 120 and 240 degrees
redPhase = 0
greenPhase = 2*pi/3
bluePhase = 4*pi/3

redData = [0]*numPoints
greenData = [0]*numPoints
blueData = [0]*numPoints
timeData = [0]*numPoints

app = QApplication([])
window = QMainWindow()
window.setWindowTitle("RGB Sine Wave Graph")
window.setGeometry(100,100,800,600)

screens = QGuiApplication.screens()
if len(screens) > 1:    # Only move to the second monitor if there is one
    window.move(screens[1].geometry().x() + 100, screens[1].geometry().y() + 100)

widgetContainer = QWidget()
window.setCentralWidget(widgetContainer)

mainLayout = QVBoxLayout(widgetContainer)

plotWidget = pg.PlotWidget()
plotWidget.setLabel("left", "y=sin(2*Pi*f*t + phase)")
plotWidget.setLabel("bottom", "Time (s)")
plotWidget.setTitle("Three Phase RGB Sine Waves")
plotWidget.addLegend()
mainLayout.addWidget(plotWidget)

for i in range(numPoints):
    t = i * timeStep
    timeData[i] = t
    redData[i] = sin(2*pi*frequency*t + redPhase)
    greenData[i] = sin(2*pi*frequency*t + greenPhase)
    blueData[i] = sin(2*pi*frequency*t + bluePhase)

redPlot = plotWidget.plot(timeData, redData, pen=pg.mkPen("r",width=3),name="Red")
greenPlot = plotWidget.plot(timeData, greenData, pen=pg.mkPen("g",width=3),name="Green")
bluePlot = plotWidget.plot(timeData, blueData, pen=pg.mkPen("b",width=3),name="Blue")

def toBrightness(y):
    # Scale a sine value from -1..1 to an LED brightness of 0..255
    return int((y + 1) / 2 * 255)

tStart = time.perf_counter()
def updateGraph():
    global t, tStart, tickCount
    t = t + timeStep
    r = sin(2*pi*frequency*t + redPhase)
    g = sin(2*pi*frequency*t + greenPhase)
    b = sin(2*pi*frequency*t + bluePhase)
    for i in range(numPoints - 1):
        redData[i] = redData[i+1]
        greenData[i] = greenData[i+1]
        blueData[i] = blueData[i+1]
        timeData[i] = timeData[i+1]
    redData[numPoints -1] = r
    greenData[numPoints -1] = g
    blueData[numPoints -1] = b
    timeData[numPoints -1] = t
    redPlot.setData(timeData,redData)
    greenPlot.setData(timeData,greenData)
    bluePlot.setData(timeData,blueData)

    # Send the newest R,G,B point to the Arduino as text, e.g. "255,32,32"
    tickCount = tickCount + 1
    if tickCount % SEND_EVERY == 0:
        cmd = str(toBrightness(r)) + "," + str(toBrightness(g)) + "," + str(toBrightness(b))
        try:
            mySocket.sendto(cmd.encode(), (HOST,PORT))
        except OSError as e:
            print("Send failed:", e)

    if redData[0] <=0 and redData[1] > 0:
        measuredPeriod = time.perf_counter() - tStart
        print("Measured Period: ", measuredPeriod)
        tStart = time.perf_counter()
timer = QTimer()
timer.timeout.connect(updateGraph)
timer.start(int(timeStep*1000))

window.show()
sys.exit(app.exec_())
