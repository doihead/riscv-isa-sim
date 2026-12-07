// See LICENSE for license details.

// Wraps a predictor written against the plain C interface
// (initialize_branch_predictor / predict_branch / update_branch) as a
// branch_predictor_t and registers it under BPRED_NAME.
//
// The C predictor keeps its state in globals, so every hart's wrapper
// shares one predictor.  The C function names are fixed, so each shared
// library can hold only one C predictor: bpred/Makefile builds one
// lib<name>.so per <name>_predictor.c[c], compiling this file with
// -DBPRED_NAME=<name>.

#include "branch_predictor.h"

#ifndef BPRED_NAME
#define BPRED_NAME bimodal
#endif

#define BPRED_STR2(x) #x
#define BPRED_STR(x) BPRED_STR2(x)

#ifndef BPRED_RD
extern "C" void initialize_branch_predictor();
extern "C" void predict_branch(unsigned long long ip, unsigned long long hist,
                               unsigned char *pred);
extern "C" void update_branch(unsigned long long ip, unsigned long long hist,
                              unsigned char taken);

// Anonymous namespace: every library built from this file defines this
// class, so it must not be exported, or a second library loaded with
// --extlib would end up using the first library's methods.
namespace {

class c_branch_predictor_t : public branch_predictor_t
{
 public:
  const char* name() const override { return BPRED_STR(BPRED_NAME); }

  // The calls are qualified with :: so they reach the C functions rather
  // than these methods of the same name.
  void initialize_branch_predictor() override
  {
    ::initialize_branch_predictor();
  }

  void predict_branch(unsigned long long ip, unsigned long long hist,
                      unsigned char *pred) override
  {
    ::predict_branch(ip, hist, pred);
  }

  void update_branch(unsigned long long ip, unsigned long long hist,
                     unsigned char taken) override
  {
    ::update_branch(ip, hist, taken);
  }
};

} // namespace

// Expand BPRED_NAME before REGISTER_BRANCH_PREDICTOR stringizes it.
#define REGISTER_C_BRANCH_PREDICTOR(name) \
  REGISTER_BRANCH_PREDICTOR(name, []() { return new c_branch_predictor_t; })

REGISTER_C_BRANCH_PREDICTOR(BPRED_NAME)

#else
// Built with -DBPRED_RD when preds/<name>_digest.c exists: the predictor
// takes register-file digests (bpred_digest.h).
#include "bpred_digest.h"

namespace {

class c_branch_predictor_rd_t : public branch_predictor_rd_t
{
 public:
  const char* name() const override { return BPRED_STR(BPRED_NAME); }
  void initialize_branch_predictor() override { ::initialize_branch_predictor(); }
  unsigned digest_bits() const override { return ::digest_bits(); }
  uint64_t digest_registers() const override { return ::digest_registers(); }
  uint32_t digest_value(uint64_t value, unsigned reg) const override
  {
    return ::digest_value(value, reg);
  }
  void predict_branch_rd(unsigned long long ip, unsigned long long hist,
                         const ::reg_digests_t* rd, unsigned char* pred) override
  {
    ::predict_branch_rd(ip, hist, (const ::reg_digests_t*)rd, pred);
  }
  void update_branch_rd(unsigned long long ip, unsigned long long hist,
                        const ::reg_digests_t* rd, unsigned char taken) override
  {
    ::update_branch_rd(ip, hist, (const ::reg_digests_t*)rd, taken);
  }
};

struct register_rd_t {
  register_rd_t()
  {
    register_branch_predictor_rd(BPRED_STR(BPRED_NAME),
                                 []() { return (branch_predictor_t*)new c_branch_predictor_rd_t; });
  }
} register_rd;

} // namespace
#endif
