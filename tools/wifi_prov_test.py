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
    time.sleep(1.5)   # 等 hello
    for c in cmds:
        s.write((json.dumps(c) + '\n').encode())
        time.sleep(3)
    th.join()
    s.close()
    return ''.join(out)

print('== 下发测试 SSID ==')
print(session([{"t": "wifi", "ssid": "TestAP_888", "pass": "12345678"}]))
print('== 查询 + 清除 ==')
print(session([{"t": "getwifi"}, {"t": "wifi", "ssid": "", "pass": ""}]))
