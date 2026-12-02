/**
 * app_frame.c  —  [계층: 없음 (출력은 app_cli의 송신 링)]  이진 프레임 만들기와 CRC-16/CCITT-FALSE
 *
 * CRC를 디지털논리로 보면: 16비트 시프트 레지스터 + 다항식 0x1021(x^16 + x^12 + x^5 + 1) 위치의 XOR 되먹임(LFSR).
 *   입력 비트를 MSB부터 하나씩 넣고, 밀려 나가는 최상위 비트가 1이면 0x1021을 XOR 한다. 아래 코드는 그 동작을
 *   바이트마다 8번 반복한다(표를 쓰지 않는 비트 단위 구현, 바이트당 약 수십 사이클).
 *
 * 출력: 프레임 바이트는 cli_putc()로 02의 송신 링에 바로 넣는다. printf(__io_putchar)를 거치면 0x0A 앞에
 *   0x0D가 끼어들어 이진 데이터가 망가지므로 쓰지 않는다.
 */
#include "app_frame.h"
#include "app_cli.h"

static uint8_t  s_seq;
static frame_sink_t s_sink = cli_putc;

void frame_set_sink(frame_sink_t sink) { s_sink = sink ? sink : cli_putc; }
static uint32_t s_cnt;

uint16_t crc16_ccitt(uint16_t crc, const uint8_t *p, uint32_t n)
{
    while (n--)
    {
        crc ^= (uint16_t)(*p++ << 8);
        for (uint32_t b = 0; b < 8U; b++)
            crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
    }
    return crc;
}

uint32_t frame_count(void) { return s_cnt; }

void frame_send(uint8_t type, const uint8_t *payload, uint16_t len)
{
    uint8_t h[4] = { type, s_seq++, (uint8_t)len, (uint8_t)(len >> 8) };
    uint16_t crc = crc16_ccitt(0xFFFFU, h, 4);
    crc = crc16_ccitt(crc, payload, len);

    s_sink((char)0xA5); s_sink((char)0x5A);
    for (uint32_t i = 0; i < 4U; i++) s_sink((char)h[i]);
    for (uint32_t i = 0; i < len; i++) s_sink((char)payload[i]);
    s_sink((char)(crc & 0xFFU)); s_sink((char)(crc >> 8));
    s_cnt++;
}
