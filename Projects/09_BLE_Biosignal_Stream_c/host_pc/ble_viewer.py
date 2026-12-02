"""09_BLE_Biosignal_Stream PC 수신기: Feather nRF52840의 Nordic UART Service(NUS)로 06 형식 프레임을 받아 그린다.

사용
    pip install -r requirements.txt
    python ble_viewer.py                          # 이름 "F103-BioSignal"인 장치를 찾아 연결
    python ble_viewer.py --synth --csv rec.csv    # 보드의 합성 ECG로 시작하고 CSV 저장
    python ble_viewer.py --scan                   # 주변 BLE 장치 목록만
    python ble_viewer.py --demo                   # BLE 없이: 모의 프레임을 20 B 조각으로 잘라 넣어 재조립 시험

구조
    파서(frame_parser.py)와 화면(serial_viewer.run)은 06과 같은 파일이다. 이 파일은 전송 계층만 바꾼다.
    BLE 알림은 MTU에 따라 프레임을 여러 조각으로 나눠 도착한다. 파서가 동기 바이트·길이·CRC로 다시 잇는다.
    명령(set src 1, start 등)은 NUS RX 특성에 쓰기(응답 없음)로 보낸다. Feather가 USART1로 넘기면 STM32 셸이 실행한다.

UUID (Adafruit Bluefruit nRF52 라이브러리 services/BLEUart.cpp)
    서비스 6E400001-B5A3-F393-E0A9-E50E24DCCA9E, RX(쓰기) 6E400002-..., TX(알림) 6E400003-...
"""
import argparse
import asyncio
import queue
import sys
import threading
import time

import serial_viewer as sv

NUS_SERVICE = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
NUS_RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"     # PC -> Feather (쓰기)
NUS_TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"     # Feather -> PC (알림)


class BleSource:
    """bleak 비동기 연결을 별도 스레드에서 돌리고, 뷰어에는 read()/write()/close()만 보인다."""

    def __init__(self, name, address=None, start_cmds=()):
        self.rxq, self.txq = queue.Queue(), queue.Queue()
        self.name, self.address, self.running = name, address, True
        self.status = "connecting"
        for c in start_cmds:
            self.txq.put((c + "\n").encode())
        self.t = threading.Thread(target=lambda: asyncio.run(self._main()), daemon=True)
        self.t.start()

    async def _main(self):
        from bleak import BleakClient, BleakScanner
        dev = (await BleakScanner.find_device_by_address(self.address, timeout=10) if self.address
               else await BleakScanner.find_device_by_name(self.name, timeout=10))
        if dev is None:
            self.status = "not found"
            print(f"BLE device '{self.address or self.name}' not found", file=sys.stderr)
            return
        async with BleakClient(dev) as client:
            self.status = "connected"
            await client.start_notify(NUS_TX, lambda _h, data: self.rxq.put(bytes(data)))
            while self.running and client.is_connected:
                while not self.txq.empty():
                    await client.write_gatt_char(NUS_RX, self.txq.get(), response=False)
                await asyncio.sleep(0.05)
            self.status = "closed"

    def read(self, _n):
        try:
            return self.rxq.get(timeout=0.05)
        except queue.Empty:
            return b""

    def write(self, b):
        self.txq.put(b.replace(b"\r", b"\n"))

    def close(self):
        time.sleep(0.3)                                 # 마지막 명령(stop)이 나갈 시간
        self.running = False


class ChunkedDemo(sv.DemoSource):
    """BLE 없이 시험: 모의 프레임을 20 B(기본 MTU 23 - 3) 조각으로 잘라 따로따로 돌려준다."""

    def __init__(self, chunk=20):
        super().__init__()
        self.buf, self.chunk = b"", chunk

    def read(self, n):
        if not self.buf:
            self.buf = super().read(n)
        out, self.buf = self.buf[:self.chunk], self.buf[self.chunk:]
        return out


async def scan():
    from bleak import BleakScanner
    for d in await BleakScanner.discover(timeout=5):
        print(f"{d.address}  {d.name}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", default="F103-BioSignal", help="광고 이름 (nrf52840/src/main.cpp의 setName)")
    ap.add_argument("--address", help="장치 주소로 연결 (이름 대신)")
    ap.add_argument("--synth", action="store_true", help="보드의 합성 ECG로 시작 (set src 1)")
    ap.add_argument("--csv", help="원시 데이터 CSV")
    ap.add_argument("--seconds", type=float, default=0)
    ap.add_argument("--snapshot", help="창 없이 --seconds 동안 받은 뒤 PNG로 저장")
    ap.add_argument("--scan", action="store_true")
    ap.add_argument("--demo", action="store_true", help="BLE 없이 조각난 모의 프레임으로 시험")
    args = ap.parse_args()

    if args.scan:
        asyncio.run(scan())
        return 0
    if args.demo:
        src = ChunkedDemo()
        sv.run(src, args, title="[demo, 20 B chunks] ")
        return 0
    cmds = ["stop", "set out 2"] + (["set src 1"] if args.synth else []) + ["start"]
    src = BleSource(args.name, args.address, cmds)
    sv.run(src, args, stop_cmds=["stop"], title="[BLE] ")
    return 0


if __name__ == "__main__":
    sys.exit(main())
