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
