/**
 * app_cli.h  —  [계층: HAL (UART 인터럽트 API) + CMSIS(PRIMASK)]  UART 명령줄 셸
 *
 * 구성 (모두 CubeMX가 만들지 않는 사용자 모듈이라 재생성해도 남는다)
 *   1) 수신 링 버퍼  : HAL_UART_Receive_IT()로 1바이트씩 받고, HAL_UART_RxCpltCallback(ISR 문맥)이 링에 넣는다.
 *   2) 송신 링 버퍼  : printf/cli_putc는 링에 넣기만 하고 바로 돌아온다. 링에서 연속 구간을 잘라
 *                      HAL_UART_Transmit_IT()로 보내고, HAL_UART_TxCpltCallback(ISR 문맥)이 다음 구간을 시작한다.
 *   3) 줄 편집기     : cli_poll()(main 루프의 작업)이 수신 링에서 글자를 꺼내 에코·백스페이스·Ctrl-C를 처리한다.
 *   4) 명령 파서     : Enter에서 줄을 공백으로 나눠 argv[]를 만들고, 내장 명령(help/get/set) 또는
 *                      사용자 명령 표(main.c)에서 이름을 찾아 핸들러를 부른다.
 *   5) 변수 표       : get/set이 다루는 이름-값 표(main.c). 범위 검사 후 값을 바꾸고 changed()를 부른다.
 */
#ifndef APP_CLI_H
#define APP_CLI_H

#include <stdint.h>
#include "stm32f1xx_hal.h"

#define CLI_RX_SIZE    256U   /* 2의 거듭제곱. 115200 bps = 11.5 B/ms, cli 작업 5 ms 주기면 한 번에 최대 약 58 B 쌓인다 */
#define CLI_TX_SIZE   1024U   /* 2의 거듭제곱. 가득 찬 상태에서 모두 비우는 데 1024 x 87 us = 약 89 ms */
#define CLI_LINE_MAX    80U   /* 한 줄 최대 길이 (NUL 포함) */
#define CLI_MAX_ARGS     8U

/* 사용자 명령: argv[0]은 명령 이름 */
typedef void (*cli_fn_t)(int argc, char **argv);
typedef struct
{
    const char *name;
    cli_fn_t    fn;
    const char *help;
} cli_cmd_t;

/* get/set 변수: *p를 [min, max]로 제한한다. changed가 있으면 값이 바뀐 뒤 부른다 */
typedef struct
{
    const char *name;
    uint32_t   *p;
    uint32_t    min, max;
    void      (*changed)(void);
    const char *help;
} cli_var_t;

/* 통계 (stat 명령으로 확인) */
typedef struct
{
    uint32_t rx_bytes;   /* 받은 바이트 */
    uint32_t rx_drop;    /* 수신 링이 가득 차 버린 바이트 */
    uint32_t rx_err;     /* ORE/FE/NE/PE 오류 콜백 횟수 */
    uint32_t tx_bytes;   /* 보낸 바이트 */
    uint32_t tx_wait;    /* 송신 링이 가득 차 스레드 모드에서 기다린 횟수 */
    uint32_t tx_drop;    /* 송신 링이 가득 차 ISR 문맥에서 버린 바이트 */
    uint32_t tx_peak;    /* 송신 링 최대 사용량 [B] */
} cli_stats_t;

void cli_init(UART_HandleTypeDef *huart,
              const cli_cmd_t *cmds, uint32_t ncmd,
              const cli_var_t *vars, uint32_t nvar);
void cli_poll(void);                 /* 작업 함수: 수신 링을 비우며 줄 편집·명령 실행 */
void cli_putc(char c);               /* 송신 링에 1바이트 (스레드 모드: 자리가 날 때까지 기다림) */
void cli_puts(const char *s);
void cli_flush(void);                /* 송신 링이 비고 마지막 바이트가 나갈 때까지 기다린다 (리셋 전) */
void cli_prompt(void);               /* "> " 출력 */
const cli_stats_t *cli_get_stats(void);
uint32_t cli_tx_used(void);          /* 현재 송신 링 사용량 [B] */
void cli_exec_line(char *line);      /* 09: 다른 입력원(BLE -> USART1)에서 받은 한 줄을 같은 파서로 실행 (main 문맥에서만) */

#endif /* APP_CLI_H */
