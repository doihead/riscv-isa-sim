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
// history (most recent outcome in bit 0; 32 bits deep unless spike is run
// with --branch-predictor-history-bits).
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

// Predictors written against the CBP2025 simulator's interface
// (github.com/ramisheikh/cbp2025: get_cond_dir_prediction, spec_update,
// notify_instr_decode, notify_agen_complete, notify_instr_execute_resolve,
// notify_instr_commit), driven by a BOOM-like pipeline, plus one call CBP2025
// does not have (cbp_squash).  Such a predictor sees every counted
// instruction, in program order at fetch, then at each later stage:
//   cbp_fetch        as it is fetched (seq, pc);
//   cbp_predict      conditional branches, right after their fetch;
//   cbp_spec_update  every branch, right after its fetch, with the PREDICTED
//                    outcome: conditional branches the predicted direction
//                    and next pc, unconditional ones taken and their
//                    target (Spike: the real one; a cycle-level model: the
//                    predicted one, corrected by a squash if wrong);
//                    (Spike's --branch-predictor-cbp-oracle-spec gives the
//                    real outcome instead, as CBP2025 does, and then never
//                    squashes);
//   cbp_decode       class, destination and source registers;
//   cbp_agen         loads and stores: virtual address and size;
//   cbp_squash       instructions fetched after some point are thrown away;
//                    the predictor walks its speculative state (histories)
//                    back to that point and forgets everything younger.
//                    Two kinds:
//                      CBP_SQUASH_MISPREDICT  i is a branch whose direction
//                        or target was mispredicted; i itself stays, now with
//                        its real outcome and next pc.  Comes just before the
//                        branch's cbp_execute.
//                      CBP_SQUASH_FLUSH  i and everything younger are thrown
//                        away (exceptions, fences, frontend kills); only
//                        i.seq is meaningful.  It may name an instruction
//                        that has already executed (not committed).
//                    The predictor must keep whatever it needs for this
//                    itself (e.g. a checkpoint per branch, freed at commit).
//                    Spike only issues mispredicts of conditional branches;
//                    a cycle-level model (the MegaBoom surrogate) issues all.
//   cbp_execute      once executed: branches' real outcome and next pc,
//                    destination register value, address of loads/stores;
//                    conditional branches train here;
//   cbp_commit       in program order, after its execute.
// In Spike, each stage is reached a fixed number of counted instructions after the
// instruction's fetch (bp_options_t::cbp, estimated for MegaBoom), so the
// stages of different instructions interleave and executes of different
// classes arrive out of order.  A mispredicted branch stops fetch until it
// resolves: before the next instruction is fetched, the branch and every
// older instruction have been decoded and executed (address generation
// included), then the branch is squashed.  Spike simulates only the correct
// path, so nothing younger than a squashed branch has been fetched.
// A model may also fetch an instruction again after a squash: it then gets
// a new sequence number.
// Fields not known yet at a stage are zero (taken, next_pc, dst_value,
// mem_va, mem_sz before execute or agen; registers before decode).
// Sequence numbers are the counted positions of the instructions.
enum cbp_inst_class_t : uint8_t {  // same values as CBP2025's InstClass
  CBP_ALU = 0, CBP_LOAD = 1, CBP_STORE = 2, CBP_COND_BRANCH = 3,
  CBP_UNCOND_DIRECT = 4, CBP_UNCOND_INDIRECT = 5, CBP_FP = 6, CBP_SLOW_ALU = 7,
  CBP_UNDEF = 8, CBP_CALL_DIRECT = 9, CBP_CALL_INDIRECT = 10, CBP_RETURN = 11,
};

enum cbp_squash_kind_t : uint8_t { CBP_SQUASH_MISPREDICT = 0, CBP_SQUASH_FLUSH = 1 };

inline bool cbp_is_branch(uint8_t cls)
{
  return cls == CBP_COND_BRANCH || cls == CBP_UNCOND_DIRECT || cls == CBP_UNCOND_INDIRECT ||
         cls == CBP_CALL_DIRECT || cls == CBP_CALL_INDIRECT || cls == CBP_RETURN;
}

struct cbp_insn_t {
  uint64_t seq, pc;
  uint64_t next_pc;     // the next pc (spec_update: predicted; execute on: real)
  uint64_t target;      // branches: the taken target (cond. branches: even if not taken)
  uint8_t cls;          // cbp_inst_class_t
  uint8_t len;          // 2 or 4 bytes
  bool taken;           // branches (spec_update: predicted; execute on: real)
  int8_t dst_reg;       // -1: none; 0-31 x0-x31, 32-63 f0-f31
  int8_t src_reg[3];    // same numbering, -1: none
  uint8_t mem_sz;       // loads/stores: bytes accessed
  uint64_t dst_value;   // the value written
  uint64_t mem_va;      // loads/stores: virtual address
};

class branch_predictor_cbp_t : public branch_predictor_t
{
 public:
  virtual bool cbp_predict(uint64_t seq, uint64_t pc) = 0;
  virtual void cbp_fetch(const cbp_insn_t& i) {}
  virtual void cbp_spec_update(const cbp_insn_t& i, bool pred_dir) {}
  virtual void cbp_decode(const cbp_insn_t& i) {}
  virtual void cbp_agen(const cbp_insn_t& i) {}
  virtual void cbp_squash(const cbp_insn_t& i, cbp_squash_kind_t kind) = 0;
  virtual void cbp_execute(const cbp_insn_t& i, bool pred_dir) {}
  virtual void cbp_commit(const cbp_insn_t& i, bool pred_dir) {}
  virtual void cbp_terminate() {}
  // The history-based interface is not used for these predictors.
  void predict_branch(unsigned long long ip, unsigned long long, unsigned char* pred) override
  {
    *pred = cbp_predict(0, ip);
  }
  void update_branch(unsigned long long, unsigned long long, unsigned char) override {}
};

void register_branch_predictor_cbp(const char* name, branch_predictor_factory_t f);
bool branch_predictor_is_cbp(const char* name);

#define REGISTER_BRANCH_PREDICTOR(name, constructor) \
  class register_branch_predictor_##name { \
    public: register_branch_predictor_##name() { \
      register_branch_predictor(#name, constructor); \
    } \
  }; static register_branch_predictor_##name dummy_branch_predictor_##name;

#endif
