import serial, time, json, threading

def session(cmds, wait=8):
    s = serial.Serial('COM5', 115200, timeout=1)
    out = []
    def reader():
        t0 = time.time()
        while time.time() - t0 < wait:
            d = s.read(2048)
            if d:
                out.append(d.decode('utf-8', 'replace'))
    th = threading.Thread(target=reader)
    th.start()
    time.sleep(1.5)
    for c in cmds:
        s.write((json.dumps(c) + '\n').encode())
        time.sleep(3)
    th.join()
    s.close()
    return ''.join(out)

# 模拟 PC 待机场景推送（带 clock）→ 固件应解析并驱动待机页时钟
print('== 待机场景 + PC 时钟 ==')
print(session([{"t": "i", "clock": "20:30:45"}, {"t": "i", "clock": "20:31:05"}]))
