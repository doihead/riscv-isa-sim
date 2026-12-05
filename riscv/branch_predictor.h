// See LICENSE for license details.

#ifndef _RISCV_BRANCH_PREDICTOR_H
#define _RISCV_BRANCH_PREDICTOR_H

#include <functional>

// Interface for branch predictors that can be selected with
// --branch-predictor=<name>.  One instance is created per hart.
//
// Predictors can live in a shared library: register them with
// REGISTER_BRANCH_PREDICTOR(name, constructor) and spike will find them
// either through --extlib=<path> or by loading lib<name>.so (falling back to
// libbpred.so).  A library may register any number of predictors.
//
// ip is the address of the conditional branch, hist the global outcome
// history (most recent branch in bit 0, 32 branches deep).
//
// Keep this class header-only: its methods must not need any symbol that
// spike does not export to dynamically loaded libraries.
class branch_predictor_t
{
 public:
  virtual const char* name() const = 0;
  // Called once before simulation starts.
  virtual void initialize_branch_predictor() {}
  // Set *pred to nonzero if the branch is predicted taken.
  virtual void predict_branch(unsigned long long ip, unsigned long long hist,
                              unsigned char *pred) = 0;
  // Called with the actual outcome (0 or 1) after every predict_branch().
  virtual void update_branch(unsigned long long ip, unsigned long long hist,
                             unsigned char taken) = 0;
  virtual ~branch_predictor_t() = default;
};

typedef std::function<branch_predictor_t*()> branch_predictor_factory_t;

void register_branch_predictor(const char* name, branch_predictor_factory_t f);
// Exits with an error message if the predictor cannot be found.
branch_predictor_factory_t find_branch_predictor(const char* name);

#define REGISTER_BRANCH_PREDICTOR(name, constructor) \
  class register_branch_predictor_##name { \
    public: register_branch_predictor_##name() { \
      register_branch_predictor(#name, constructor); \
    } \
  }; static register_branch_predictor_##name dummy_branch_predictor_##name;

#endif
