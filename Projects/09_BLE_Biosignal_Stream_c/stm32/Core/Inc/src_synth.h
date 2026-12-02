/**
 * src_synth.h  —  [계층: 없음 (순수 C)]  합성 ECG 신호원 (전극이나 신호 발생기 없이 알고리즘 시험)
 */
#ifndef SRC_SYNTH_H
#define SRC_SYNTH_H

#include <stdint.h>

void synth_config(uint32_t fs, uint32_t bpm);   /* bpm 30~100 */
void synth_reset(void);
void synth_fill(int16_t *blk, uint32_t n, uint32_t nch);   /* n 스캔 x nch 채널, Q15 인터리브 */

#endif /* SRC_SYNTH_H */
