/* Register-file digests for C branch predictors (see instructions.md, 12).
 *
 * A predictor that uses digests is two files:
 *   preds/<name>_digest.c     digest_bits, digest_registers, digest_value:
 *                             pure functions, no global or static state
 *                             (the build rejects any) and no calls
 *   preds/<name>_predictor.c  initialize_branch_predictor, predict_branch_rd,
 *                             update_branch_rd (predict_branch/update_branch
 *                             are not needed)
 * spike calls digest_value on the registers the predictor named, when their
 * values would be available to a real frontend at prediction time, masks the
 * results to digest_bits() bits, and passes them to predict_branch_rd; update
 * gets the same digests the prediction saw. The predictor never sees a
 * register value. */
#ifndef BPRED_DIGEST_H
#define BPRED_DIGEST_H

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _RISCV_BRANCH_PREDICTOR_H  /* spike's C++ header defines the same layout */
typedef struct {
  unsigned long long valid;  /* bit r: d[r] holds x_r's digest */
  unsigned short d[64];      /* x0-x31 (f0-f31 reserved) */
} reg_digests_t;
#endif

/* <name>_digest.c */
unsigned digest_bits(void);                       /* bits per digest, 1..16 */
unsigned long long digest_registers(void);        /* bit r = digest x_r, r = 1..31 */
unsigned digest_value(unsigned long long value, unsigned reg);

/* <name>_predictor.c */
void initialize_branch_predictor(void);
void predict_branch_rd(unsigned long long ip, unsigned long long hist,
                       const reg_digests_t *rd, unsigned char *pred);
void update_branch_rd(unsigned long long ip, unsigned long long hist,
                      const reg_digests_t *rd, unsigned char taken);

#ifdef __cplusplus
}
#endif
#endif
