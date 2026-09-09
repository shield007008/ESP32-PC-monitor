import serial, time, json, threading

s = serial.Serial('COM5', 115200, timeout=1)
out = []
def reader():
    t0 = time.time()
    while time.time() - t0 < 15:
        d = s.read(2048)
        if d:
            out.append(d.decode('utf-8', 'replace'))
th = threading.Thread(target=reader)
th.start()
time.sleep(2)
s.write(b'{"t":"getwifi"}\n')
th.join()
s.close()
print(''.join(out))
