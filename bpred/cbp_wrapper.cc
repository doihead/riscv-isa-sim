// See LICENSE for license details.

// Wraps a predictor written for the CBP2025 simulator
// (github.com/ramisheikh/cbp2025) as a branch_predictor_cbp_t and registers
// it under BPRED_NAME.  The submission's cond_branch_predictor_interface.cc
// (with its other sources) is compiled unchanged into the same library; its
// hook functions are called here as spike reports each counted instruction
// (see branch_predictor_cbp_t).  Cycle arguments are the instruction's
// counted position; piece is always 0; the agen and fetch hooks are called
// for completeness only (no addresses are passed).
//
// The submission keeps its state in globals, so each library holds one CBP
// predictor, and its symbols stay private to it (-fvisibility=hidden).

#include "branch_predictor.h"
#include "lib/sim_common_structs.h"

#ifndef BPRED_NAME
#error BPRED_NAME must be defined
#endif
#define BPRED_STR2(x) #x
#define BPRED_STR(x) BPRED_STR2(x)

void beginCondDirPredictor();
void notify_instr_fetch(uint64_t seq_no, uint8_t piece, uint64_t pc, const uint64_t fetch_cycle);
bool get_cond_dir_prediction(uint64_t seq_no, uint8_t piece, uint64_t pc, const uint64_t pred_cycle);
void spec_update(uint64_t seq_no, uint8_t piece, uint64_t pc, InstClass inst_class,
                 const bool resolve_dir, const bool pred_dir, const uint64_t next_pc);
void notify_instr_decode(uint64_t seq_no, uint8_t piece, uint64_t pc, const DecodeInfo& decode_info,
                         const uint64_t decode_cycle);
void notify_instr_execute_resolve(uint64_t seq_no, uint8_t piece, uint64_t pc, const bool pred_dir,
                                  const ExecuteInfo& exec_info, const uint64_t execute_cycle);
void notify_instr_commit(uint64_t seq_no, uint8_t piece, uint64_t pc, const bool pred_dir,
                         const ExecuteInfo& exec_info, const uint64_t commit_cycle);
void endCondDirPredictor();

namespace {

DecodeInfo decode_info(const cbp_insn_t& in)
{
  DecodeInfo d;
  d.insn_class = static_cast<InstClass>(in.cls);
  if (in.dst_reg >= 0)
    d.dst_reg_info = static_cast<uint64_t>(in.dst_reg);
  return d;
}

class cbp_branch_predictor_t : public branch_predictor_cbp_t
{
 public:
  const char* name() const override { return BPRED_STR(BPRED_NAME); }
  void initialize_branch_predictor() override { ::beginCondDirPredictor(); }

  bool cbp_predict(uint64_t seq, uint64_t pc) override
  {
    return ::get_cond_dir_prediction(seq, 0, pc, seq);
  }
  void cbp_spec_update(const cbp_insn_t& in, bool pred_dir) override
  {
    ::spec_update(in.seq, 0, in.pc, static_cast<InstClass>(in.cls), in.taken, pred_dir, in.next_pc);
  }
  void cbp_decode(const cbp_insn_t& in) override
  {
    ::notify_instr_fetch(in.seq, 0, in.pc, in.seq);
    ::notify_instr_decode(in.seq, 0, in.pc, decode_info(in), in.seq);
  }
  void cbp_execute(const cbp_insn_t& in, bool pred_dir) override
  {
    ExecuteInfo e;
    e.dec_info = decode_info(in);
    if (is_br(e.dec_info.insn_class)) {
      e.taken = in.taken;
      if (in.taken)
        e.taken_target = in.next_pc;
    }
    e.next_pc = in.next_pc;
    if (in.dst_reg >= 0)
      e.dst_reg_value = in.dst_value;
    // A non-conditional instruction is "predicted" taken iff it is a branch.
    const bool pd = in.cls == CBP_COND_BRANCH ? pred_dir : is_br(e.dec_info.insn_class);
    ::notify_instr_execute_resolve(in.seq, 0, in.pc, pd, e, in.seq);
    ::notify_instr_commit(in.seq, 0, in.pc, pd, e, in.seq);
  }
  void cbp_terminate() override { ::endCondDirPredictor(); }
};

} // namespace

#define REGISTER_CBP_BRANCH_PREDICTOR(name) \
  class register_cbp_branch_predictor_##name { \
    public: register_cbp_branch_predictor_##name() { \
      register_branch_predictor_cbp(#name, []() -> branch_predictor_t* { return new cbp_branch_predictor_t; }); \
    } \
  }; static register_cbp_branch_predictor_##name dummy_cbp_branch_predictor_##name;
#define REGISTER_CBP_BRANCH_PREDICTOR2(name) REGISTER_CBP_BRANCH_PREDICTOR(name)
REGISTER_CBP_BRANCH_PREDICTOR2(BPRED_NAME)
