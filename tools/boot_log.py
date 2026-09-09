import serial, time, threading

s = serial.Serial('COM5', 115200, timeout=1)
# USB-Serial-JTAG 复位
s.dtr = False; s.rts = True
time.sleep(0.1)
s.rts = False
s.reset_input_buffer()
out = []
def reader():
    t0 = time.time()
    while time.time() - t0 < 30:
        d = s.read(2048)
        if d:
            out.append(d.decode('utf-8', 'replace'))
th = threading.Thread(target=reader)
th.start()
th.join()
s.close()
print(''.join(out))
