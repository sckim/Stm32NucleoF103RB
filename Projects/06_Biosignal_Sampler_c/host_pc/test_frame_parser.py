"""frame_parser 단위 시험: 보드 없이 실행한다.  python test_frame_parser.py

확인하는 것
  1) CRC-16/CCITT-FALSE의 표준 검사값: "123456789" -> 0x29B1
  2) 펌웨어와 같은 형식의 프레임을 셸 텍스트 사이에 섞고, 임의 크기로 잘라 넣어도 모두 복원되는가
  3) 바이트 하나가 깨진 프레임은 CRC로 버려지고 다음 프레임은 살아남는가
  4) 프레임을 하나 빼면 seq로 잃은 수를 정확히 세는가
"""
import random
import struct
import sys

import frame_parser as fp


def make_stream(nblocks=50, seed=1):
    rnd = random.Random(seed)
    frames, seq = [], 0
    meta = struct.pack("<HBBB", 250, 2, 2, 32) + b"hr_ecg;bpm_x10,rr_ms,beats,spki"
    frames.append(fp.encode(fp.META, seq, meta)); seq += 1
    for b in range(nblocks):
        t0 = b * 32
        x = [rnd.randint(-32768, 32767) for _ in range(64)]
        frames.append(fp.encode(fp.RAW, seq, struct.pack("<IBB64h", t0, 2, 32, *x))); seq += 1
        frames.append(fp.encode(fp.RESULT, seq, struct.pack("<IBB4i", t0, 2, 4, 721, 832, b, 12345))); seq += 1
        if b % 3 == 0:
            frames.append(fp.encode(fp.EVENT, seq, struct.pack("<IBi", t0 + 5, 1, 833))); seq += 1
    return frames


def chunks(data, rnd):
    i = 0
    while i < len(data):
        n = rnd.randint(1, 200)
        yield data[i:i + n]
        i += n


def main():
    ok = True
    def check(cond, msg):
        nonlocal ok
        print(("PASS " if cond else "FAIL ") + msg)
        ok &= cond

    check(fp.crc16(b"123456789") == 0x29B1, "CRC-16/CCITT-FALSE check value 0x29B1")

    rnd = random.Random(7)
    frames = make_stream()
    stream = bytearray()
    for f in frames:
        stream += f
        if rnd.random() < 0.3:
            stream += b"\r\n> set out 1\r\n  out = 1 \xA5 junk"      # 셸 텍스트와 가짜 동기 바이트
    p = fp.FrameParser()
    got = []
    for c in chunks(bytes(stream), rnd):
        got += p.feed(c)
    check(len(got) == len(frames) and p.stats.crc_errors == 0 and p.stats.lost == 0,
          f"mixed text + random chunking: {len(got)}/{len(frames)} frames, crc_err {p.stats.crc_errors}, lost {p.stats.lost}")
    d = [fp.decode(g) for g in got]
    check(d[0]["type"] == "meta" and d[0]["fs"] == 250 and d[0]["val_names"][0] == "bpm_x10", "META decoded")
    check(d[1]["type"] == "raw" and len(d[1]["ch"][0]) == 32, "RAW decoded (2 x 32)")
    check(d[2]["type"] == "result" and d[2]["val"][:2] == [721, 832], "RESULT decoded")

    bad = bytearray(b"".join(frames[:5]))
    bad[len(frames[0]) + 20] ^= 0x01                                  # 두 번째 프레임 안의 한 비트
    p = fp.FrameParser(); got = p.feed(bytes(bad))
    check(len(got) == 4 and p.stats.crc_errors >= 1 and p.stats.lost == 1,
          f"1-bit error: {len(got)} of 5 kept, crc_err {p.stats.crc_errors}, lost {p.stats.lost}")

    p = fp.FrameParser(); got = p.feed(b"".join(frames[:3] + frames[5:10]))
    check(p.stats.lost == 2, f"two frames dropped -> lost {p.stats.lost}")

    print("ALL PASS" if ok else "SOME FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
