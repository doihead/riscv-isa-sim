// See LICENSE for license details.

#ifndef _RISCV_BRANCH_PREDICTOR_H
#define _RISCV_BRANCH_PREDICTOR_H

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Interface for branch predictors that can be selected with
// --branch-predictor=<name> (repeatable) and/or listed in a file given with
// --branch-predictor-list=<file>.  Up to MAX_BRANCH_PREDICTORS predictors
// are simulated side by side on the same branch stream; one instance of each
// is created per hart.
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

#define MAX_BRANCH_PREDICTORS 32

void register_branch_predictor(const char* name, branch_predictor_factory_t f);
// Exits with an error message if the predictor cannot be found.  If
// search_dir is given, <search_dir>/lib<name>.so is tried first.
branch_predictor_factory_t find_branch_predictor(const char* name,
                                                 const char* search_dir = nullptr);
// Reads a predictor list file: one predictor name per line, '#' starts a
// comment, blank lines are ignored.  Exits with an error message if the file
// cannot be read.
std::vector<std::string> read_branch_predictor_list(const char* path);

// Predictors that also see register-file digests (RUNLTS-style).  The
// predictor defines a pure function from one register value to a digest of
// digest_bits() bits, and which integer registers it digests; spike computes
// the digests of the registers whose values would be available to a real
// frontend at prediction time (see bp_options_t::digest_delay) and passes
// them, masked to digest_bits() bits, to predict and update.  The predictor
// never sees a register value.  A separate class (and registry) keeps
// branch_predictor_t's layout, so libraries built without digests still load.
struct reg_digests_t {
  uint64_t valid;     // bit r: d[r] holds x_r's digest
  uint16_t d[64];     // x0-x31 (f0-f31 reserved)
};

class branch_predictor_rd_t : public branch_predictor_t
{
 public:
  virtual unsigned digest_bits() const = 0;            // 1..16
  virtual uint64_t digest_registers() const = 0;       // bit r = x_r (r = 1..31)
  virtual uint32_t digest_value(uint64_t value, unsigned reg) const = 0;
  virtual void predict_branch_rd(unsigned long long ip, unsigned long long hist,
                                 const reg_digests_t* rd, unsigned char* pred) = 0;
  virtual void update_branch_rd(unsigned long long ip, unsigned long long hist,
                                const reg_digests_t* rd, unsigned char taken) = 0;
  // Without digests (all invalid).
  void predict_branch(unsigned long long ip, unsigned long long hist,
                      unsigned char* pred) override
  {
    reg_digests_t none = {};
    predict_branch_rd(ip, hist, &none, pred);
  }
  void update_branch(unsigned long long ip, unsigned long long hist,
                     unsigned char taken) override
  {
    reg_digests_t none = {};
    update_branch_rd(ip, hist, &none, taken);
  }
};

// Register a predictor whose factory returns a branch_predictor_rd_t.
void register_branch_predictor_rd(const char* name, branch_predictor_factory_t f);
// True if the predictor called name was registered as one with digests.
bool branch_predictor_has_digests(const char* name);

#define REGISTER_BRANCH_PREDICTOR(name, constructor) \
  class register_branch_predictor_##name { \
    public: register_branch_predictor_##name() { \
      register_branch_predictor(#name, constructor); \
    } \
  }; static register_branch_predictor_##name dummy_branch_predictor_##name;

#endif
