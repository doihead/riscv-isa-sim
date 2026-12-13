// See LICENSE for license details.

#ifndef _RISCV_BP_MODEL_H
#define _RISCV_BP_MODEL_H

#include "branch_predictor.h"
#include <cstdint>
#include <istream>
#include <ostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

// How the predictors are driven.  The defaults reproduce the original
// behavior: one history bit per conditional branch, predict then update at
// once.  The other settings model how BOOM's frontend drives a predictor
// (see the CS152 SwBranchPredictorBank and GlobalHistory):
//   packet_history  the global history shifts at most one bit per fetch
//                   packet: 1 if the packet ends in a taken conditional
//                   branch, else 0 if it holds a not-taken one; every branch
//                   in a packet is predicted and updated with the history
//                   from the start of its packet.
//   slot_predicts   every halfword slot of a packet is predicted once, with
//                   the packet's history, including slots that hold no
//                   branch; a branch uses its slot's prediction.  Predictors
//                   that change state in predict_branch() pay for it here,
//                   as they would in RTL.
//   update_lag      updates are applied this many branches late, at the
//                   start of a later packet (or branch), since in hardware
//                   younger branches are predicted before older ones commit.
//                   With update_lag_insns, the lag counts instructions
//                   instead: a branch's update is applied before the first
//                   prediction of a packet that starts at least update_lag
//                   counted instructions after the branch, so how many
//                   branches are still pending varies with branch density.
//   history_bits    width of the global history handed to the predictors
//                   (BOOM's globalHistoryLength; 64 at most).
// Sampling: instead of the whole run, predictors can see a list of windows,
// placed by position in the counted (ROI) instruction stream.  A window first
// warms the predictors for `warm` instructions (predict and update, nothing
// counted), then measures for `measure` instructions.  Outside the windows no
// predictor is called, but the global history and fetch packets are still
// tracked, and predictor state is kept from one window to the next.  After
// the last window spike goes back to its fast path.
struct bp_window_t {
  uint64_t start, warm, measure;
};

// CBP2025-style predictors (branch_predictor_cbp_t): how many counted
// instructions after an instruction's fetch it reaches each later stage
// (at least 1; see branch_predictor.h).  An instruction's stage is due when
// the instruction that many positions younger is fetched.  The defaults are
// rough estimates for MegaBoom: about 24 instructions between fetch and
// decode (F1-F4 plus a fetch buffer of up to 32), about 8 more to issue and
// execute a simple op, loads and FP ops a few cycles later, and commit near
// the in-flight instruction count (ROB 128).  Cache misses are not modeled.
struct bp_cbp_delays_t {
  unsigned decode = 24, agen = 32, alu = 32, branch = 32, load = 40, fp = 40, commit = 80;
};

struct bp_options_t {
  bool roi_only = false;
  bool roi_all_modes = false;       // with roi_only: count U, S and M mode, not only U
  bool windowed = false;            // false: measure the whole run
  std::vector<bp_window_t> windows; // sorted, not overlapping; empty: count only
  bool packet_history = false;
  bool slot_predicts = false;
  unsigned fetch_bytes = 8;  // BOOM fetchWidth (halfwords) * 2
  unsigned update_lag = 0;
  bool update_lag_insns = false;   // update_lag counts instructions, not branches
  unsigned history_bits = 32;
  // Bounded report printed at exit, per predictor:
  unsigned report_sites = 32;      // its worst branch sites
  unsigned report_snapshots = 8;   // sampled mispredictions, with context
  unsigned report_depth = 32;      // branches of context per snapshot
  uint64_t progress = 0;           // print a progress line every this many counted instructions
  // Checkpoints: positions in the counted stream at which spike saves its
  // state (taken at the next point where all harts are between slices).
  std::vector<uint64_t> checkpoints;
  bool exit_after_windows = false; // stop the simulation once the last window ends
  // Register digests (branch_predictor_rd_t): a register's digest is valid at
  // a prediction if its last producer is at least digest_delay counted
  // instructions older than the branch (it has executed by the time the
  // frontend predicts), or older than this predictor's last misprediction
  // (everything older than a mispredicted branch has executed when fetch
  // restarts); and, if digest_stale is non-zero, at most digest_stale
  // instructions old (RUNLTS invalidates digests after 256 instructions).
  unsigned digest_delay = 32;
  unsigned digest_stale = 256;
  // Basic block vectors for SimPoint (--bbv=<file>@<interval>): every
  // bbv_interval counted instructions, one line in SimPoint's .bb format
  // ("T:<block id>:<instructions> :<id>:<n> ..."); a block is a run of
  // counted instructions that ends at a conditional branch, a jump, or any
  // other break in sequential flow, and is identified by its first pc.
  std::string bbv_path;
  uint64_t bbv_interval = 0;
  bp_cbp_delays_t cbp;
  // CBP2025's own semantics: spec_update gets the real outcome (Spike knows
  // it at fetch), so mispredicts are never squashed.  Fetch still stops until
  // a mispredicted branch resolves.
  bool cbp_oracle_spec = false;
};

// Runs a hart's predictors over its committed branch stream and keeps the
// statistics reported at exit.
class bp_model_t
{
 public:
  // Takes ownership of the predictors and initializes them.
  void configure(const bp_options_t& opts, const std::vector<branch_predictor_t*>& bps);
  bool enabled() const { return !preds.empty(); }
  // False once the last window is over: spike can take its fast path.
  bool active() const { return !preds.empty() && phase != DONE; }
  // A hart that ran past its windows without measuring anything (e.g. one
  // restored beyond them, or never in the ROI) does not end the run.
  bool exit_requested() const { return opts.exit_after_windows && phase == DONE && insns > 0; }
  // Checkpoints: due once the counted stream reaches the next position.
  bool checkpoint_due() const { return ckpt_due; }
  size_t checkpoints_taken() const { return ckpt_next; }
  bool checkpoints_finished() const { return ckpt_next >= opts.checkpoints.size(); }
  void checkpoint_taken();
  uint64_t position() const { return roi_pos; }
  // The model's own state at a checkpoint: stream position, history and
  // fetch packet (predictor tables are not saved; windows warm them up).
  void save(std::ostream& o) const;
  void restore(std::istream& in);
  const bp_options_t& options() const { return opts; }
  std::vector<std::string> names() const;

  // Call for every counted instruction (after it executes), then also
  // on_branch() if it was a conditional branch.
  void on_insn(uint64_t pc, unsigned len)
  {
    uint64_t i = roi_pos++;
    while (i >= next_boundary)
      advance_phase();
    if (roi_pos == next_progress)
      print_progress();
    if (roi_pos == next_ckpt_pos)
      ckpt_due = true;
    if (phase == MEASURE)
      insns++;
    if (track_packets && (!packet_open || pc != next_pc || pc / opts.fetch_bytes != block))
      open_packet(pc);
    next_pc = pc + len;
  }
  // xregs: x0-x31 after the branch executed; needed only if tracks_registers().
  void on_branch(uint64_t pc, bool taken, const uint64_t* xregs = nullptr);
  // Digest predictors need each counted instruction's integer register writes.
  bool tracks_registers() const { return has_digests || has_cbp; }
  // CBP2025-style predictors (branch_predictor_cbp_t) see every counted
  // instruction: call on_insn_cbp() after on_insn() and before on_branch().
  bool has_cbp_predictors() const { return has_cbp; }
  void on_insn_cbp(const cbp_insn_t& in);
  void on_reg_write(unsigned r) { if (r > 0 && r < 32) prod[r] = roi_pos - 1; }
  // Basic block vectors: call after on_insn() for every counted instruction;
  // next_pc is where execution continues, cond_branch says it was one.
  bool records_bbv() const { return bbv_file != nullptr; }
  void on_bbv(uint64_t pc, unsigned len, uint64_t next_pc, bool cond_branch)
  {
    if (bbv_len && pc != bbv_next_pc)
      bbv_end_block();
    if (!bbv_len)
      bbv_start = pc;
    bbv_len++;
    bbv_next_pc = next_pc;
    if (cond_branch || next_pc != pc + len)
      bbv_end_block();
    if (roi_pos % opts.bbv_interval == 0)
      bbv_end_interval();
  }
  bp_model_t() = default;
  bp_model_t(const bp_model_t&) = delete;  // owns the BBV file
  bp_model_t& operator=(const bp_model_t&) = delete;
  ~bp_model_t();

  // The original one-line summary, then the bpred-* report lines.
  void print(const char* name, uint32_t core) const;
  void print_config() const;

 private:
  struct update_t { uint64_t pc, hist, pos; unsigned char taken; };
  struct ring_entry_t { uint64_t pc; uint32_t miss_mask; unsigned char taken; };
  struct snapshot_t {
    uint64_t pc, branch;   // site and index of the mispredicted branch
    uint32_t lhist;        // the site's own last outcomes, newest in bit 0
    unsigned lhist_len;
    std::vector<ring_entry_t> trace;  // oldest first; the last one is this branch
  };
  struct site_t {
    uint64_t count = 0, taken = 0;
    uint32_t lhist = 0;
    std::vector<uint64_t> missed;  // per predictor
  };
  struct pred_t {
    std::unique_ptr<branch_predictor_t> bp;
    branch_predictor_rd_t* rd = nullptr;  // set if it takes register digests
    uint64_t digest_regs = 0;             // x1-x31 it digests
    uint32_t digest_mask = 0;
    uint64_t last_mispredict = 0;         // counted position of its last misprediction
    branch_predictor_cbp_t* cbp = nullptr;  // set if it is a CBP2025-style predictor
    uint64_t cbp_cur[7] = {};             // per CBP stage: index into cbp_events of its next event
    uint64_t cbp_forced = 0;              // stages up to execute of instructions before this position are due
    uint64_t cbp_squash = UINT64_MAX;     // position of the mispredicted branch to squash, if any
    reg_digests_t snap = {};              // its view at the current prediction point
    uint64_t missed = 0;
    std::vector<snapshot_t> snapshots;
  };

  enum phase_t { SKIP, WARM, MEASURE, DONE };
  void advance_phase();
  void print_progress();
  void open_packet(uint64_t pc);
  void update_history(bool taken);
  void drain_updates(size_t keep);
  void drain_updates_before(uint64_t pos);  // updates of branches at or before pos
  void take_snapshot(size_t p, uint64_t pc, const site_t& site);
  // Deliver predictor pr's CBP stage events that are due when the instruction
  // at position now is fetched (all: every one, at the end of a window).
  void cbp_deliver(pred_t& pr, uint64_t now, bool all);
  unsigned cbp_delay[7] = {};  // per stage, from opts.cbp

  // CBP2025-style predictors: instructions that entered the frontend but
  // have not executed for every such predictor, oldest first.
  struct cbp_event_t { cbp_insn_t in; uint32_t pred_taken; };  // bit p: predictor p said taken
  std::vector<cbp_event_t> cbp_events;
  uint64_t cbp_base = 0;  // index of cbp_events[0]
  bool has_cbp = false;
  void cbp_flush();

  bp_options_t opts;
  std::vector<pred_t> preds;
  bool track_packets = false;
  uint64_t HIST_MASK = 0xffffffffull;  // history_bits ones

  // Position in the counted instruction stream, and the sampling phase.
  uint64_t roi_pos = 0, roi_branches = 0;
  phase_t phase = MEASURE;
  uint64_t next_boundary = UINT64_MAX;
  size_t window = 0;  // the next (or current) window
  size_t windows_measured = 0;
  uint64_t next_progress = UINT64_MAX;
  size_t ckpt_next = 0;
  uint64_t next_ckpt_pos = UINT64_MAX;
  bool ckpt_due = false;
  double start_time = 0, last_time = 0;
  uint64_t last_progress_pos = 0;

  uint64_t insns = 0, branches = 0;  // measured
  uint64_t hist = 0;  // global history, newest outcome in bit 0

  // Current fetch packet.
  bool packet_open = false;
  bool packet_predicted = false;
  bool packet_saw_not_taken = false;
  uint64_t block = 0, next_pc = 0, packet_hist = 0;
  uint64_t packet_pos = 0;  // counted position of the packet's first instruction
  std::vector<unsigned char> slot_preds;  // [predictor][slot]

  std::vector<update_t> pending;  // oldest first
  std::vector<reg_digests_t> pending_snaps;  // per pending update, one per digest predictor
  size_t digest_preds = 0;
  bool has_digests = false;
  static const uint64_t NEVER = UINT64_MAX;
  uint64_t prod[32];  // counted position of each x register's last producer
  void take_snapshots(uint64_t i, const uint64_t* xregs);
  size_t pending_head = 0;

  std::unordered_map<uint64_t, site_t> sites;
  std::vector<ring_entry_t> ring;  // last report_depth branches
  uint64_t ring_count = 0;
  uint64_t rng = 0x9e3779b97f4a7c15ull;

  // Basic block vectors.
  FILE* bbv_file = nullptr;
  std::unordered_map<uint64_t, uint32_t> bbv_ids;  // block start pc -> id (1, 2, ...)
  std::vector<uint64_t> bbv_counts;                // per id, this interval
  std::vector<uint32_t> bbv_touched;               // ids counted this interval
  uint64_t bbv_start = 0, bbv_len = 0, bbv_next_pc = 0, bbv_intervals = 0;
  void bbv_end_block();
  void bbv_end_interval();
};

#endif
