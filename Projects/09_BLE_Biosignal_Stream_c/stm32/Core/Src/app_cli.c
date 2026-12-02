/**
 * app_cli.c  —  [계층: HAL (UART 인터럽트 API) + CMSIS(PRIMASK, IPSR)]  UART 명령줄 셸 구현
 *
 * 데이터 흐름
 *   수신: USART2 RXNE -> USART2_IRQHandler(ISR) -> HAL_UART_IRQHandler -> HAL_UART_RxCpltCallback(이 파일)
 *         -> 수신 링 s_rx[] -> cli_poll()(main 루프의 작업) -> 줄 버퍼 -> 명령 실행
 *   송신: printf -> _write(syscalls.c) -> __io_putchar(main.c) -> cli_putc() -> 송신 링 s_tx[]
 *         -> tx_kick()이 연속 구간을 HAL_UART_Transmit_IT()로 넘김 -> TXE 인터럽트마다 HAL이 DR에 1바이트
 *         -> 마지막 바이트의 TC 인터럽트 -> HAL_UART_TxCpltCallback(이 파일) -> 꼬리 전진 + 다음 구간 tx_kick()
 *
 * 링 버퍼 규칙 (생산자 1, 소비자 1)
 *   수신 링: head는 ISR만 쓰고, tail은 main만 쓴다 -> 잠금 없이 안전
 *   송신 링: head는 main만 쓰고, tail은 ISR(TxCplt)만 쓴다 -> 잠금 없이 안전
 *   단, "송신 중인가(s_tx_busy) 확인 -> 전송 시작"은 main과 ISR이 모두 하므로 PRIMASK로 묶는다(tx_kick).
 *   크기가 2의 거듭제곱이라 (i + 1) & (SIZE - 1)로 감는다. 한 칸은 비워 두어 head == tail을 "비었음"으로 쓴다.
 *
 * 사용 레지스터 (RM0008 27장 USART, PM0056)
 *   USART2->SR : RXNE(bit5), TC(bit6), TXE(bit7), ORE(bit3), NE(bit2), FE(bit1), PE(bit0)
 *   USART2->CR1: RXNEIE(bit5), TCIE(bit6), TXEIE(bit7)  — HAL_UART_*_IT()가 켜고 끈다
 *   PRIMASK    : __disable_irq()/__set_PRIMASK() — 짧은 임계 구역
 *   IPSR       : __get_IPSR() != 0 이면 ISR(핸들러 모드)에서 불린 것
 *
 * ISR vs 콜백
 *   진짜 ISR은 USART2_IRQHandler(stm32f1xx_it.c)이다. 아래 HAL_UART_*Callback 세 개는 HAL이 그 ISR 안에서
 *   부르는 콜백이므로 ISR 문맥이다. 콜백에서는 링에 넣고/빼고 다음 전송을 시작하는 일만 하고 바로 끝낸다.
 *   다른 UART를 추가하면 콜백 안의 huart 검사에 분기를 더한다(콜백은 모든 UART가 공유하는 weak 함수이다).
 */
#include "app_cli.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define RX_MASK (CLI_RX_SIZE - 1U)
#define TX_MASK (CLI_TX_SIZE - 1U)
#define CLI_POLL_MAX 64U    /* cli_poll() 한 번에 처리할 최대 글자 수 (실행 시간 상한) */

static UART_HandleTypeDef *s_huart;

static uint8_t           s_rx[CLI_RX_SIZE];
static volatile uint32_t s_rx_head, s_rx_tail;
static uint8_t           s_rx_byte;           /* HAL_UART_Receive_IT()가 1바이트를 받는 곳 */

static uint8_t           s_tx[CLI_TX_SIZE];
static volatile uint32_t s_tx_head, s_tx_tail;
static volatile uint32_t s_tx_inflight;       /* 지금 HAL이 보내고 있는 구간 길이 */
static volatile uint8_t  s_tx_busy;

static volatile cli_stats_t s_st;

static const cli_cmd_t *s_cmds; static uint32_t s_ncmd;
static const cli_var_t *s_vars; static uint32_t s_nvar;

static char     s_line[CLI_LINE_MAX];
static uint32_t s_len;
static uint8_t  s_last;    /* 직전 글자: CR LF가 연달아 오면 한 번만 실행 */
static uint8_t  s_esc;     /* ESC 시퀀스(화살표 키 등) 무시용 상태: 0 평상, 1 ESC 받음, 2 CSI 진행 중 */

/* ------------------------------------------------------------------------- */
/* 송신                                                                      */
/* ------------------------------------------------------------------------- */
/* 송신 중이 아니고 보낼 것이 있으면, 꼬리부터 버퍼 끝(또는 머리)까지의 연속 구간을 전송 시작한다.
 * main과 TxCplt 콜백(ISR) 양쪽에서 불리므로 확인과 시작을 PRIMASK로 묶는다. 임계 구역은 수 us 이하이다. */
static void tx_kick(void)
{
    uint32_t pm = __get_PRIMASK();
    __disable_irq();                                   /* PRIMASK = 1 */
    if (!s_tx_busy && s_tx_head != s_tx_tail)
    {
        uint32_t t = s_tx_tail, h = s_tx_head;
        uint32_t n = (h > t) ? (h - t) : (CLI_TX_SIZE - t);  /* 감긴 경우 버퍼 끝까지만 보낸다 */
        s_tx_inflight = n;
        s_tx_busy = 1;
        if (HAL_UART_Transmit_IT(s_huart, &s_tx[t], (uint16_t)n) != HAL_OK)
            s_tx_busy = 0;                             /* gState가 READY가 아니면 다음 kick에서 다시 */
    }
    __set_PRIMASK(pm);
}

void cli_putc(char c)
{
    if (s_huart == NULL) return;
    uint32_t next = (s_tx_head + 1U) & TX_MASK;
    if (next == s_tx_tail)                             /* 링이 가득 찼다 */
    {
        if (__get_IPSR() != 0U || __get_PRIMASK() != 0U)
        {   /* ISR 안이거나 인터럽트가 막혀 있으면 기다려도 비워지지 않는다 -> 버리고 센다 */
            s_st.tx_drop++;
            return;
        }
        s_st.tx_wait++;
        tx_kick();
        while (next == s_tx_tail) { }                  /* TxCplt 콜백이 꼬리를 옮길 때까지 (최대 약 89 ms) */
    }
    s_tx[s_tx_head] = (uint8_t)c;
    s_tx_head = next;

    uint32_t used = (s_tx_head - s_tx_tail) & TX_MASK;
    if (used > s_st.tx_peak) s_st.tx_peak = used;
    if (!s_tx_busy) tx_kick();
}

void cli_puts(const char *s) { while (*s) cli_putc(*s++); }

void cli_prompt(void) { cli_puts("> "); }

void cli_flush(void)
{
    while (s_tx_busy || s_tx_head != s_tx_tail) { tx_kick(); }
}

uint32_t cli_tx_used(void) { return (s_tx_head - s_tx_tail) & TX_MASK; }

const cli_stats_t *cli_get_stats(void) { return (const cli_stats_t *)&s_st; }

/* 다른 UART(09: USART1 = Feather 링크)의 콜백을 받을 곳. HAL 콜백은 모든 UART가 공유하는 함수 하나라서,
 * 이 파일의 콜백이 huart를 보고 셸(USART2)이 아니면 아래 함수로 넘긴다. app_link.c가 진짜 내용을 정의한다(weak 대체). */
__attribute__((weak)) void link_uart_rx_cplt(UART_HandleTypeDef *huart) { (void)huart; }
__attribute__((weak)) void link_uart_tx_cplt(UART_HandleTypeDef *huart) { (void)huart; }
__attribute__((weak)) void link_uart_error(UART_HandleTypeDef *huart)   { (void)huart; }

/* ------------------------------------------------------------------------- */
/* HAL 콜백 (ISR 문맥) — USARTx_IRQHandler -> HAL_UART_IRQHandler 안에서 불린다       */
/* ------------------------------------------------------------------------- */
/* [콜백] 1바이트 수신 완료 (RXNE). 링에 넣고 다음 1바이트 수신을 다시 건다. */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart != s_huart) { link_uart_rx_cplt(huart); return; }
    uint32_t next = (s_rx_head + 1U) & RX_MASK;
    if (next != s_rx_tail) { s_rx[s_rx_head] = s_rx_byte; s_rx_head = next; }
    else                   { s_st.rx_drop++; }          /* main이 제때 비우지 못했다 */
    s_st.rx_bytes++;
    HAL_UART_Receive_IT(huart, &s_rx_byte, 1);
}

/* [콜백] 구간 송신 완료 (마지막 바이트의 TC). HAL이 gState를 READY로 되돌린 뒤 부르므로 여기서 다음 전송을 시작할 수 있다. */
void HAL_UART_TxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart != s_huart) { link_uart_tx_cplt(huart); return; }
    s_tx_tail = (s_tx_tail + s_tx_inflight) & TX_MASK;
    s_st.tx_bytes += s_tx_inflight;
    s_tx_busy = 0;
    tx_kick();
}

/* [콜백] 수신 오류. ORE(오버런)이면 HAL이 수신을 중단(RxState = READY)하므로 다시 건다.
 * FE/NE/PE는 바이트를 받은 뒤 오류만 알리므로 수신은 이미 다시 걸려 있다(Receive_IT가 HAL_BUSY를 돌려줄 뿐). */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    if (huart != s_huart) { link_uart_error(huart); return; }
    s_st.rx_err++;
    if (huart->RxState == HAL_UART_STATE_READY)
        HAL_UART_Receive_IT(huart, &s_rx_byte, 1);
}

/* ------------------------------------------------------------------------- */
/* 명령 파서                                                                  */
/* ------------------------------------------------------------------------- */
static const cli_var_t *find_var(const char *name)
{
    for (uint32_t i = 0; i < s_nvar; i++)
        if (!strcmp(name, s_vars[i].name)) return &s_vars[i];
    return NULL;
}

static void builtin_help(void)
{
    printf("  %-8s %s\n", "help", "this list");
    printf("  %-8s %s\n", "get", "get [name]   show variable(s)");
    printf("  %-8s %s\n", "set", "set <name> <value>");
    for (uint32_t i = 0; i < s_ncmd; i++)
        printf("  %-8s %s\n", s_cmds[i].name, s_cmds[i].help);
    printf("variables:");
    for (uint32_t i = 0; i < s_nvar; i++) printf(" %s", s_vars[i].name);
    printf("\n");
}

static void print_var(const cli_var_t *v)
{
    printf("  %-8s = %lu  [%lu..%lu]  %s\n", v->name, (unsigned long)*v->p,
           (unsigned long)v->min, (unsigned long)v->max, v->help);
}

static void builtin_get(int argc, char **argv)
{
    if (argc < 2) { for (uint32_t i = 0; i < s_nvar; i++) print_var(&s_vars[i]); return; }
    const cli_var_t *v = find_var(argv[1]);
    if (!v) { printf("error: no variable '%s'\n", argv[1]); return; }
    print_var(v);
}

static void builtin_set(int argc, char **argv)
{
    if (argc < 3) { printf("usage: set <name> <value>\n"); return; }
    const cli_var_t *v = find_var(argv[1]);
    if (!v) { printf("error: no variable '%s'\n", argv[1]); return; }

    char *end;
    unsigned long x = strtoul(argv[2], &end, 0);       /* 0: 10진, 0x 접두어면 16진 */
    if (*end != '\0' || argv[2][0] == '-') { printf("error: '%s' is not a number\n", argv[2]); return; }
    if (x < v->min || x > v->max)
    {
        printf("error: %s must be %lu..%lu\n", v->name, (unsigned long)v->min, (unsigned long)v->max);
        return;
    }
    *v->p = (uint32_t)x;
    if (v->changed) v->changed();
    print_var(v);
}

static void execute(char *line);
void cli_exec_line(char *line) { execute(line); }   /* 아래 정의. 다른 입력원(BLE)이 한 줄을 실행할 때 */

static void execute(char *line)
{
    char *argv[CLI_MAX_ARGS];
    int argc = 0;
    for (char *t = strtok(line, " \t"); t && argc < (int)CLI_MAX_ARGS; t = strtok(NULL, " \t"))
        argv[argc++] = t;
    if (argc == 0) return;

    if (!strcmp(argv[0], "help")) { builtin_help(); return; }
    if (!strcmp(argv[0], "get"))  { builtin_get(argc, argv); return; }
    if (!strcmp(argv[0], "set"))  { builtin_set(argc, argv); return; }
    for (uint32_t i = 0; i < s_ncmd; i++)
        if (!strcmp(argv[0], s_cmds[i].name)) { s_cmds[i].fn(argc, argv); return; }
    printf("unknown command '%s' (type 'help')\n", argv[0]);
}

/* ------------------------------------------------------------------------- */
/* 공개 함수                                                                  */
/* ------------------------------------------------------------------------- */
void cli_init(UART_HandleTypeDef *huart,
              const cli_cmd_t *cmds, uint32_t ncmd,
              const cli_var_t *vars, uint32_t nvar)
{
    s_huart = huart;
    s_cmds = cmds; s_ncmd = ncmd;
    s_vars = vars; s_nvar = nvar;
    HAL_UART_Receive_IT(huart, &s_rx_byte, 1);         /* USART2->CR1.RXNEIE = 1 */
}

/* 작업 함수 (main 루프, 스레드 모드). 한 번에 최대 CLI_POLL_MAX 글자를 처리한다. */
void cli_poll(void)
{
    for (uint32_t k = 0; k < CLI_POLL_MAX && s_rx_tail != s_rx_head; k++)
    {
        uint8_t c = s_rx[s_rx_tail];
        s_rx_tail = (s_rx_tail + 1U) & RX_MASK;

        /* ESC [ ... 최종문자(0x40~0x7E): 화살표 키 등은 줄에 넣지 않고 버린다 */
        if (s_esc == 1) { s_esc = (c == '[') ? 2 : 0; continue; }
        if (s_esc == 2) { if (c >= 0x40 && c <= 0x7E) s_esc = 0; continue; }
        if (c == 0x1B)  { s_esc = 1; continue; }

        if (c == '\r' || c == '\n')
        {
            uint8_t crlf = (c == '\n' && s_last == '\r');  /* CR 다음 LF는 이미 처리했다 */
            s_last = c;
            if (crlf) continue;
            cli_puts("\r\n");
            s_line[s_len] = '\0';
            execute(s_line);
            s_len = 0;
            cli_prompt();
            continue;
        }
        s_last = c;

        if (c == 0x08 || c == 0x7F)                    /* Backspace / DEL: 화면에서 "\b \b"로 한 글자 지움 */
        {
            if (s_len > 0) { s_len--; cli_puts("\b \b"); }
        }
        else if (c == 0x03)                            /* Ctrl-C: 줄 버림 */
        {
            s_len = 0;
            cli_puts("^C\r\n");
            cli_prompt();
        }
        else if (c >= 0x20 && c < 0x7F)                /* 출력 가능한 글자 */
        {
            if (s_len < CLI_LINE_MAX - 1U) { s_line[s_len++] = (char)c; cli_putc((char)c); }
            else cli_putc('\a');                       /* 줄이 가득 참: 벨 */
        }
        /* 그 밖의 제어 문자는 무시 */
    }
}
