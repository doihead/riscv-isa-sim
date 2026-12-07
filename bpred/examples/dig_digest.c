/* RUNLTS-style 12-bit digest of an integer register: the length of the
   leading run of 0s/1s, the length of the trailing run, and the low 6 bits,
   folded together. */
#include "bpred_digest.h"
unsigned digest_bits(void) { return 12; }
unsigned long long digest_registers(void) { return 0xfffffffeull; } /* x1-x31 */
unsigned digest_value(unsigned long long v, unsigned reg)
{
  (void)reg;
  unsigned lead = (v >> 63) ? (~v ? __builtin_clzll(~v) : 64) : (v ? __builtin_clzll(v) : 64);
  unsigned trail = (v & 1) ? (~v ? __builtin_ctzll(~v) : 64) : (v ? __builtin_ctzll(v) : 64);
  return ((lead & 0x3f) << 6) ^ ((trail & 0x3f) << 3) ^ (unsigned)(v & 0x3f);
}
