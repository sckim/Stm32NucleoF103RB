/**
 * proc_table.c  —  [계층: 없음 (순수 C)]  사용할 수 있는 분석 알고리즘 목록
 *
 * 새 알고리즘을 더하는 법
 *   1) proc_stats.c를 복사해 proc_xxx.c를 만들고 이름·id·결과 이름·process()를 바꾼다.
 *   2) 아래에 extern 선언과 표 한 줄을 더한다. id는 표의 순서와 같게 둔다(프레임과 셸이 이 번호를 쓴다).
 *   3) 빌드하면 셸 "algo"에 나타나고 "set algo <번호>"로 실행 중에 바꿀 수 있다.
 *   기본 알고리즘은 main.c의 PROC_DEFAULT(컴파일 때)로 고른다.
 */
#include "proc.h"

extern const proc_ops_t proc_raw;
extern const proc_ops_t proc_stats;
extern const proc_ops_t proc_hr_ecg;

const proc_ops_t *const proc_table[] = {
    &proc_raw,      /* 0 */
    &proc_stats,    /* 1 */
    &proc_hr_ecg,   /* 2 */
};
const uint32_t proc_count = sizeof proc_table / sizeof proc_table[0];
