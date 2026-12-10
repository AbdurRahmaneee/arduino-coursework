import serial
import numpy as np
from PyQt5 import QtWidgets, QtCore
import pyqtgraph as pg
serialPort = 'COM3'
baudRate = 115200
to = .1
ser = serial.Serial(serialPort, baudRate, timeout=to)
while True:
    line=ser.readline().decode('utf-8').strip()
    print(line)
     