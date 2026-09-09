import serial, time, json, threading

s = serial.Serial('COM5', 115200, timeout=1)
# 复位设备
s.dtr = False; s.rts = True
time.sleep(0.1)
s.rts = False
s.reset_input_buffer()

logs = []
stop = False
def reader():
    while not stop:
        d = s.read(2048)
        if d:
            logs.append(d.decode('utf-8', 'replace'))
th = threading.Thread(target=reader)
th.start()
time.sleep(12)   # 等待联网 + SNTP 同步

# 每 15s 查询一次设备时间，共 ~2.5 分钟（跨分钟边界验证进位）
for i in range(10):
    s.write(b'{"t":"getwifi"}\n')
    time.sleep(0.6)
th_stop = True
stop = True
th.join()
s.close()

for line in ''.join(logs).split('\n'):
    ln = line.strip()
    if '"time"' in ln:
        print(ln)
    elif 'SNTP' in ln or 'weather' in ln:
        print('[log]', ln)
