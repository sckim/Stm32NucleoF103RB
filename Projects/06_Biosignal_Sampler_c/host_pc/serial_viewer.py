"""06_Biosignal_Sampler 실시간 뷰어: ST-Link 가상 COM으로 이진 프레임을 받아 그리고 CSV로 저장한다.

사용
    pip install -r requirements.txt
    python serial_viewer.py --port COM9                 # 보드의 A0/A1
    python serial_viewer.py --port COM9 --synth         # 보드의 합성 ECG (set src 1)
    python serial_viewer.py --port COM9 --csv rec.csv   # rec.csv(원시), rec_events.csv(R 피크) 저장
    python serial_viewer.py --demo                      # 보드 없이 화면만 시험 (PC에서 만든 프레임)
    python serial_viewer.py --port COM9 --seconds 10 --snapshot shot.png   # 창 없이 10 s 받고 그림 파일로

동작
    연결하면 셸 명령 "set out 1"(이진 출력)과 "start"를 보내고, 창을 닫으면 "stop", "set out 0"을 보낸다.
    위: 채널 0(검정 선)과 R 피크(빨간 점), 아래: 채널 1. 제목: 알고리즘 결과(예: bpm), 프레임·CRC·손실 통계.
    값은 핀 전압[V]으로 그린다(Q15 -> (q/16 + 2048) x 3.3 / 4096).
"""
import argparse
import collections
import csv
import queue
import struct
import sys
import threading
import time

import frame_parser as fp

WINDOW_S = 5.0


class Reader(threading.Thread):
    """바이트를 읽어 파서에 넣고, 해석한 내용을 큐로 보낸다. 시리얼이든 모의 데이터든 read()만 있으면 된다."""

    def __init__(self, src, q):
        super().__init__(daemon=True)
        self.src, self.q, self.parser, self.running = src, q, fp.FrameParser(), True

    def run(self):
        while self.running:
            data = self.src.read(4096)
            if not data:
                continue
            for f in self.parser.feed(data):
                self.q.put(fp.decode(f))


class DemoSource:
    """보드 없이 시험: 250 Hz, 72 bpm 모양의 펄스와 1 Hz 톱니파를 펌웨어와 같은 프레임으로 만든다."""

    def __init__(self):
        self.t, self.seq, self.t_wall = 0, 0, time.time()

    def _frame(self, ftype, payload):
        b = fp.encode(ftype, self.seq, payload); self.seq += 1
        return b

    def read(self, _n):
        if self.t == 0:
            out = self._frame(fp.META, struct.pack("<HBBB", 250, 2, 2, 32) + b"hr_ecg;bpm_x10,rr_ms,beats,spki")
        else:
            out = b""
        while time.time() - self.t_wall < 0.128:
            time.sleep(0.01)
        self.t_wall += 0.128
        x = []
        ev = []
        for i in range(32):
            n = self.t + i
            k = n % 208                                                    # 72 bpm = 208 샘플
            ecg = 950 if k == 55 else (-170 if k in (60, 61) else (300 if 95 <= k < 120 else 0))
            tri = (n % 250) * 8 - 1000
            x += [ecg * 16, tri * 16]
            if k == 55:
                ev.append(n)
        out += self._frame(fp.RAW, struct.pack("<IBB64h", self.t, 2, 32, *x))
        out += self._frame(fp.RESULT, struct.pack("<IBB4i", self.t, 2, 4, 721, 832, self.t // 208, 0))
        for n in ev:
            out += self._frame(fp.EVENT, struct.pack("<IBi", n, 1, 832))
        out += b"> "                                                        # 셸 텍스트가 섞여도 된다
        self.t += 32
        return out

    def write(self, _b):
        pass

    def close(self):
        pass


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="예: COM9, /dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--synth", action="store_true", help="보드의 합성 ECG 사용 (set src 1)")
    ap.add_argument("--csv", help="원시 데이터 CSV 파일 이름")
    ap.add_argument("--demo", action="store_true", help="보드 없이 PC에서 만든 프레임으로 시험")
    ap.add_argument("--seconds", type=float, default=0, help="이 시간 뒤 자동 종료 (0 = 창을 닫을 때까지)")
    ap.add_argument("--snapshot", help="창 없이 --seconds 동안 받은 뒤 이 PNG 파일로 저장")
    args = ap.parse_args()

    if args.demo:
        src = DemoSource()
    else:
        if not args.port:
            ap.error("--port 또는 --demo가 필요하다")
        import serial                                                     # pyserial
        src = serial.Serial(args.port, args.baud, timeout=0.05)
        src.reset_input_buffer()
        cmds = ["", "stop", "set out 1"] + (["set src 1"] if args.synth else []) + ["start"]
        for c in cmds:
            src.write((c + "\r").encode())
            time.sleep(0.05)

    run(src, args, stop_cmds=None if args.demo else ["stop", "set out 0"])


def run(src, args, stop_cmds=None, title=""):
    """화면 갱신과 CSV 저장. src는 read(n) -> bytes, write(bytes), close()만 있으면 된다(시리얼, BLE, 모의).
    args에는 csv, seconds, snapshot 속성이 있어야 한다. 09의 ble_viewer.py가 이 함수를 그대로 쓴다."""
    import matplotlib
    if args.snapshot:
        matplotlib.use("Agg")                                             # 창 없이
    import matplotlib.pyplot as plt
    from matplotlib.animation import FuncAnimation

    q = queue.Queue()
    rd = Reader(src, q)
    rd.start()

    st = {"fs": 250, "names": [], "algo": "?", "vals": [], "t_last": 0}
    ch = [collections.deque(maxlen=int(WINDOW_S * 500)) for _ in range(2)]
    tt = collections.deque(maxlen=int(WINDOW_S * 500))
    peaks = collections.deque(maxlen=64)

    wr = ev_wr = None
    if args.csv:
        f_raw = open(args.csv, "w", newline="")
        f_ev = open(args.csv.rsplit(".", 1)[0] + "_events.csv", "w", newline="")
        wr, ev_wr = csv.writer(f_raw), csv.writer(f_ev)
        wr.writerow(["sample", "t_s", "ch0_V", "ch1_V"])
        ev_wr.writerow(["sample", "t_s", "code", "val"])

    fig, (a0, a1) = plt.subplots(2, 1, sharex=True, figsize=(10, 6))
    l0, = a0.plot([], [], lw=1, color="k")
    pk, = a0.plot([], [], "o", color="tab:red", ms=5)
    l1, = a1.plot([], [], lw=1, color="tab:blue")
    a0.set_ylabel("A0 [V]"); a1.set_ylabel("A1 [V]"); a1.set_xlabel("t [s]")
    for a in (a0, a1):
        a.set_ylim(0, 3.3); a.grid(alpha=0.3)

    def update(_):
        while True:
            try:
                d = q.get_nowait()
            except queue.Empty:
                break
            if d["type"] == "meta":
                st.update(fs=d["fs"], names=d["val_names"], algo=d["algo_name"])
            elif d["type"] == "raw":
                for i in range(d["n"]):
                    n = d["t0"] + i
                    v = [fp.q15_to_volt(d["ch"][c][i]) for c in range(min(2, d["nch"]))]
                    tt.append(n / st["fs"])
                    for c in range(len(v)):
                        ch[c].append(v[c])
                    if wr:
                        wr.writerow([n, f"{n / st['fs']:.4f}"] + [f"{x:.4f}" for x in v])
                st["t_last"] = (d["t0"] + d["n"]) / st["fs"]
            elif d["type"] == "result":
                st["vals"] = d["val"]
            elif d["type"] == "event":
                peaks.append(d["t"])
                if ev_wr:
                    ev_wr.writerow([d["t"], f"{d['t'] / st['fs']:.4f}", d["code"], d["val"]])
        if tt:
            t = list(tt)
            l0.set_data(t, list(ch[0])); l1.set_data(t, list(ch[1]))
            t0 = t[0]
            pts = [(n / st["fs"]) for n in peaks if n / st["fs"] >= t0]
            idx = {round(x * st["fs"]): i for i, x in enumerate(t)}
            pk.set_data(pts, [ch[0][idx[round(p * st["fs"])]] if round(p * st["fs"]) in idx else 3.2 for p in pts])
            a0.set_xlim(max(0, st["t_last"] - WINDOW_S), max(WINDOW_S, st["t_last"]))
        s = rd.parser.stats
        res = " ".join(f"{n}={v}" for n, v in zip(st["names"], st["vals"]))
        if "bpm_x10" in st["names"] and st["vals"]:
            res = f"{st['vals'][0] / 10:.1f} bpm  " + res
        fig.suptitle(f"{title}{st['algo']}: {res}\nframes {s.frames}  crc_err {s.crc_errors}  lost {s.lost}  junk {s.junk} B",
                     fontsize=10)
        return l0, l1, pk

    try:
        if args.snapshot:                                                 # 창 없이: 직접 갱신하고 저장
            t_end = time.time() + (args.seconds or 5)
            while time.time() < t_end:
                update(0); time.sleep(0.05)
            update(0)
            fig.savefig(args.snapshot, dpi=100)
        else:
            ani = FuncAnimation(fig, update, interval=50, cache_frame_data=False)  # noqa: F841 (참조 유지)
            if args.seconds:
                timer = fig.canvas.new_timer(interval=int(args.seconds * 1000))
                timer.add_callback(plt.close, fig)
                timer.start()
            plt.show()
    finally:
        rd.running = False
        for c in (stop_cmds or []):
            src.write((c + "\r").encode()); time.sleep(0.05)
        src.close()
        if wr:
            f_raw.close(); f_ev.close()
        s = rd.parser.stats
        print(f"frames {s.frames} crc_err {s.crc_errors} lost {s.lost} junk {s.junk} B by type {s.by_type}")


if __name__ == "__main__":
    sys.exit(main())
