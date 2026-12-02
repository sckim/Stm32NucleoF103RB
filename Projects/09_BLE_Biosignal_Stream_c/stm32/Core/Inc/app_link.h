/**
 * app_link.h  —  [계층: HAL (UART 인터럽트 API) + CMSIS(PRIMASK)]  Feather nRF52840과의 USART1 링크
 *
 * 방향
 *   STM32 -> Feather : 06과 같은 이진 프레임 (PA9 TX -> 실드 JP1 2-3 -> Feather RX). Feather가 BLE NUS로 중계한다.
 *   Feather -> STM32 : 스마트폰·PC가 BLE로 보낸 셸 명령 텍스트 한 줄 (Feather TX -> JP2 2-3 -> PA10 RX).
 *                      셸(app_cli)과 같은 파서(cli_exec_line)로 실행한다. 응답 텍스트는 USART2(ST-Link 가상 COM)로 나간다.
 *   BLE 연결 상태    : Feather pin 9 -> 실드 /DIO9 -> PC7 (High = 연결되고 알림 구독됨)
 *   Feather 리셋     : PD2 (오픈 드레인) -> 실드 JP3 2-3 -> Feather RESET
 *
 * 송신·수신 링은 02 app_cli.c와 같은 규칙이다(생산자·소비자 하나씩, 송신 시작만 PRIMASK).
 * 이 파일은 CubeMX가 만들지 않는 사용자 모듈이라 재생성해도 남는다.
 */
#ifndef APP_LINK_H
#define APP_LINK_H

#include <stdint.h>
#include "stm32f1xx_hal.h"

#define LINK_TX_SIZE 2048U   /* 2의 거듭제곱. 가득 찬 상태를 비우는 데 2048 x 87 us = 약 178 ms */
#define LINK_RX_SIZE  128U
#define LINK_LINE_MAX  80U

typedef struct
{
    uint32_t tx_bytes, tx_wait, tx_drop;
    uint32_t rx_bytes, rx_drop, rx_err, lines;
} link_stats_t;

void link_init(UART_HandleTypeDef *huart);
void link_putc(char c);                /* app_frame의 출력 대상 (frame_set_sink) */
void link_poll(void);                  /* 작업 함수: 받은 글자 -> 줄 -> cli_exec_line() */
uint8_t link_ble_connected(void);      /* PC7 */
void link_reset_feather(void);         /* PD2 Low 펄스 10 ms */
const link_stats_t *link_get_stats(void);

#endif /* APP_LINK_H */
