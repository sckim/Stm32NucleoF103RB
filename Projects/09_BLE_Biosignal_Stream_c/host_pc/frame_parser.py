"""06_Biosignal_Sampler 이진 프레임 파서 (전송 계층과 무관: 시리얼, BLE 모두 바이트만 넣으면 된다).

프레임 (펌웨어 app_frame.h와 같다, 정수는 little-endian)
    0xA5 0x5A | type(1) | seq(1) | len(2) | payload(len) | crc(2)
    crc = CRC-16/CCITT-FALSE(type..payload) = binascii.crc_hqx(data, 0xFFFF)

    META   0x04: u16 fs, u8 nch, u8 algo_id, u8 blk, text "algo_name;val_names"
    RAW    0x01: u32 t0, u8 nch, u8 n, i16 x[n*nch]   (Q15, 인터리브)
    RESULT 0x02: u32 t0, u8 algo_id, u8 nval, i32 val[nval]
    EVENT  0x03: u32 t, u8 code, i32 val               (code 1 = R 피크, val = RR [ms])

같은 선로에 셸의 텍스트(에코, 프롬프트)가 섞여 들어와도 동기 바이트와 CRC로 걸러낸다.
09 템플릿의 BLE 수신기는 이 파일을 그대로 복사해 쓴다.
"""
import binascii
import struct
from dataclasses import dataclass, field

SYNC = b"\xA5\x5A"
RAW, RESULT, EVENT, META = 0x01, 0x02, 0x03, 0x04
MAX_LEN = 1024
EV_RPEAK = 1


def crc16(data: bytes) -> int:
    return binascii.crc_hqx(data, 0xFFFF)


def encode(ftype: int, seq: int, payload: bytes) -> bytes:
    """펌웨어 frame_send()와 같은 바이트를 만든다 (시험·모의 송신용)."""
    head = struct.pack("<BBH", ftype, seq & 0xFF, len(payload))
    return SYNC + head + payload + struct.pack("<H", crc16(head + payload))


@dataclass
class Frame:
    type: int
    seq: int
    payload: bytes


@dataclass
class Stats:
    frames: int = 0
    crc_errors: int = 0
    lost: int = 0          # seq 건너뜀으로 추정한 잃은 프레임 수
    junk: int = 0          # 프레임이 아닌 바이트 (셸 텍스트 등)
    by_type: dict = field(default_factory=dict)


class FrameParser:
    def __init__(self):
        self.buf = bytearray()
        self.stats = Stats()
        self._last_seq = None

    def feed(self, data: bytes):
        """바이트를 넣고, 완성된 프레임 목록을 돌려준다."""
        self.buf += data
        out = []
        while True:
            i = self.buf.find(SYNC)
            if i < 0:
                keep = 1 if self.buf.endswith(b"\xA5") else 0     # 동기 첫 바이트만 왔을 수 있다
                self.stats.junk += len(self.buf) - keep
                del self.buf[: len(self.buf) - keep]
                break
            if i:
                self.stats.junk += i
                del self.buf[:i]
            if len(self.buf) < 6:
                break
            ftype, seq, ln = struct.unpack_from("<BBH", self.buf, 2)
            if ln > MAX_LEN:                    # 길이가 말이 안 되면 가짜 동기: 한 바이트 버리고 다시 찾는다
                self.stats.junk += 1
                del self.buf[:1]
                continue
            total = 6 + ln + 2
            if len(self.buf) < total:
                break
            body = bytes(self.buf[2: 6 + ln])
            (crc,) = struct.unpack_from("<H", self.buf, 6 + ln)
            if crc16(body) != crc:
                self.stats.crc_errors += 1
                self.stats.junk += 1
                del self.buf[:1]                # 프레임 안에 진짜 동기가 숨어 있을 수 있으므로 한 바이트만 버린다
                continue
            del self.buf[:total]
            if self._last_seq is not None:
                self.stats.lost += (seq - self._last_seq - 1) & 0xFF
            self._last_seq = seq
            self.stats.frames += 1
            self.stats.by_type[ftype] = self.stats.by_type.get(ftype, 0) + 1
            out.append(Frame(ftype, seq, body[4:]))
        return out


def decode(f: Frame) -> dict:
    p = f.payload
    if f.type == META:
        fs, nch, algo, blk = struct.unpack_from("<HBBB", p)
        name, _, names = p[5:].decode("ascii", "replace").partition(";")
        return {"type": "meta", "fs": fs, "nch": nch, "algo": algo, "blk": blk,
                "algo_name": name, "val_names": [s for s in names.split(",") if s]}
    if f.type == RAW:
        t0, nch, n = struct.unpack_from("<IBB", p)
        x = struct.unpack_from("<%dh" % (n * nch), p, 6)
        return {"type": "raw", "t0": t0, "nch": nch, "n": n,
                "ch": [list(x[c::nch]) for c in range(nch)]}
    if f.type == RESULT:
        t0, algo, nval = struct.unpack_from("<IBB", p)
        return {"type": "result", "t0": t0, "algo": algo, "val": list(struct.unpack_from("<%di" % nval, p, 6))}
    if f.type == EVENT:
        t, code, val = struct.unpack_from("<IBi", p)
        return {"type": "event", "t": t, "code": code, "val": val}
    return {"type": "unknown", "id": f.type}


def q15_to_volt(q: int, vref: float = 3.3) -> float:
    """Q15(= (adc - 2048) * 16) -> 핀 전압 [V]."""
    return (q / 16 + 2048) * vref / 4096
