/* Bias per branch plus one weight per (branch, register, digest) for every
   valid digest, summed as a perceptron (a RUNLTS-like register corrector on
   its own). */
#include "bpred_digest.h"
#include <string.h>
#define NB 4096
#define NW 65536
static signed char bias[NB], w[NW];
static unsigned idx(unsigned long long ip, unsigned r, unsigned d)
{
  unsigned long long h = (ip >> 1) * 0x9e3779b97f4a7c15ull ^ (unsigned long long)r * 0xbf58476d1ce4e5b9ull ^ d * 0x94d049bb133111ebull;
  return (unsigned)(h >> 48) & (NW - 1);
}
static int sum(unsigned long long ip, const reg_digests_t *rd)
{
  int s = bias[(ip >> 1) & (NB - 1)] * 4;
  for (unsigned r = 1; r < 32; r++)
    if (rd->valid >> r & 1) s += w[idx(ip, r, rd->d[r])];
  return s;
}
void initialize_branch_predictor(void) { memset(bias, 0, sizeof bias); memset(w, 0, sizeof w); }
void predict_branch_rd(unsigned long long ip, unsigned long long hist, const reg_digests_t *rd, unsigned char *pred)
{ (void)hist; *pred = sum(ip, rd) >= 0; }
static void sat(signed char *x, int up, int lim) { if (up) { if (*x < lim) (*x)++; } else if (*x > -lim) (*x)--; }
void update_branch_rd(unsigned long long ip, unsigned long long hist, const reg_digests_t *rd, unsigned char taken)
{
  (void)hist;
  int s = sum(ip, rd);
  if ((s >= 0) != (taken != 0) || (s < 24 && s > -24)) {
    sat(&bias[(ip >> 1) & (NB - 1)], taken, 31);
    for (unsigned r = 1; r < 32; r++)
      if (rd->valid >> r & 1) sat(&w[idx(ip, r, rd->d[r])], taken, 31);
  }
}
