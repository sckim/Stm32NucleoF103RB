/**
 * app_frame.h  —  [계층: 없음 (출력은 app_cli의 cli_putc)]  이진 프레임: 동기 + 종류 + 순번 + 길이 + 내용 + CRC-16
 *
 * 프레임 형식 (모든 정수는 little-endian)
 *   0xA5 0x5A | type(1) | seq(1) | len(2) | payload(len) | crc(2)
 *   crc = CRC-16/CCITT-FALSE (다항식 0x1021, 초기값 0xFFFF, 반사 없음, 최종 XOR 없음)를 type부터 payload 끝까지 계산.
 *         Python: binascii.crc_hqx(data, 0xFFFF) 와 같다.
 *   seq  = 프레임마다 1 증가 (0~255). 수신 측이 빠진 프레임 수를 센다.
 *
 * 종류와 내용
 *   META   0x04: u16 fs, u8 nch, u8 algo_id, u8 blk, char text[] ("algo_name;val_names")      <- start 때 한 번
 *   RAW    0x01: u32 t0, u8 nch, u8 n, i16 x[n * nch] (Q15, 인터리브)                         <- 블록마다 (raw 1일 때)
 *   RESULT 0x02: u32 t0, u8 algo_id, u8 nval, i32 val[nval]                                   <- 블록마다
 *   EVENT  0x03: u32 t, u8 code, i32 val                                                      <- 사건마다
 *
 * 왜 하드웨어 CRC를 안 쓰나: F103의 CRC 장치는 32비트 워드 단위 CRC-32 하나뿐이고 입력·출력 반사나 초기값을
 *   바꿀 수 없어 PC의 표준 CRC 함수와 결과가 다르다. 수신 쪽(Python, 09의 nRF52)을 단순하게 하려고 소프트웨어 CRC-16을 쓴다.
 */
#ifndef APP_FRAME_H
#define APP_FRAME_H

#include <stdint.h>

#define FRAME_RAW    0x01U
#define FRAME_RESULT 0x02U
#define FRAME_EVENT  0x03U
#define FRAME_META   0x04U

uint16_t crc16_ccitt(uint16_t crc, const uint8_t *p, uint32_t n);
void frame_send(uint8_t type, const uint8_t *payload, uint16_t len);   /* 송신 링으로 바로 (printf를 거치지 않는다) */
typedef void (*frame_sink_t)(char c);
void frame_set_sink(frame_sink_t sink);  /* 09: 프레임을 보낼 곳. 기본 cli_putc(USART2), BLE는 link_putc(USART1) */
uint32_t frame_count(void);

/* 내용 조립 도우미 (little-endian) */
static inline uint8_t *put_u8 (uint8_t *p, uint8_t v)  { *p++ = v; return p; }
static inline uint8_t *put_u16(uint8_t *p, uint16_t v) { *p++ = (uint8_t)v; *p++ = (uint8_t)(v >> 8); return p; }
static inline uint8_t *put_u32(uint8_t *p, uint32_t v) { p = put_u16(p, (uint16_t)v); return put_u16(p, (uint16_t)(v >> 16)); }

#endif /* APP_FRAME_H */
