// See LICENSE for license details.

#include "config.h"
#include "processor.h"
#include "mmu.h"
#include "disasm.h"
#include "decode_macros.h"
#include <cassert>

static void commit_log_reset(processor_t* p)
{
  p->get_state()->log_reg_write.clear();
  p->get_state()->log_mem_read.clear();
  p->get_state()->log_mem_write.clear();
}

static void commit_log_stash_privilege(processor_t* p)
{
  state_t* state = p->get_state();
  state->last_inst_priv = state->prv;
  state->last_inst_xlen = p->get_xlen();
  state->last_inst_flen = p->get_flen();
}

static void commit_log_print_value(FILE *log_file, int width, const void *data)
{
  assert(log_file);

  switch (width) {
    case 8:
      fprintf(log_file, "0x%02" PRIx8, *(const uint8_t *)data);
      break;
    case 16:
      fprintf(log_file, "0x%04" PRIx16, *(const uint16_t *)data);
      break;
    case 32:
      fprintf(log_file, "0x%08" PRIx32, *(const uint32_t *)data);
      break;
    case 64:
      fprintf(log_file, "0x%016" PRIx64, *(const uint64_t *)data);
      break;
    default:
      if (width % 8 == 0) {
        const uint8_t *arr = (const uint8_t *)data;

        fprintf(log_file, "0x");
        for (int idx = width / 8 - 1; idx >= 0; --idx) {
          fprintf(log_file, "%02" PRIx8, arr[idx]);
        }
      } else {
        abort();
      }
      break;
  }
}

static void commit_log_print_value(FILE *log_file, int width, uint64_t val)
{
  commit_log_print_value(log_file, width, &val);
}

static void commit_log_print_insn(processor_t *p, reg_t pc, insn_t insn)
{
  FILE *log_file = p->get_log_file();

  auto& reg = p->get_state()->log_reg_write;
  auto& load = p->get_state()->log_mem_read;
  auto& store = p->get_state()->log_mem_write;
  int priv = p->get_state()->last_inst_priv;
  int xlen = p->get_state()->last_inst_xlen;
  int flen = p->get_state()->last_inst_flen;

  // print core id on all lines so it is easy to grep
  fprintf(log_file, "core%4" PRId32 ": ", p->get_id());

  fprintf(log_file, "%1d ", priv);
  commit_log_print_value(log_file, xlen, pc);
  fprintf(log_file, " (");
  commit_log_print_value(log_file, insn.length() * 8, insn.bits());
  fprintf(log_file, ")");
  bool show_vec = false;

  for (auto item : reg) {
    if (item.first == 0)
      continue;

    char prefix = ' ';
    int size;
    int rd = item.first >> 4;
    bool is_vec = false;
    bool is_vreg = false;
    switch (item.first & 0xf) {
    case 0:
      size = xlen;
      prefix = 'x';
      break;
    case 1:
      size = flen;
      prefix = 'f';
      break;
    case 2:
      size = p->VU.VLEN;
      prefix = 'v';
      is_vreg = true;
      break;
    case 3:
      is_vec = true;
      break;
    case 4:
      size = xlen;
      prefix = 'c';
      break;
    default:
      assert("can't been here" && 0);
      break;
    }

    if (!show_vec && (is_vreg || is_vec)) {
        fprintf(log_file, " e%ld %s%ld l%ld",
                (long)p->VU.vsew,
                p->VU.vflmul < 1 ? "mf" : "m",
                p->VU.vflmul < 1 ? (long)(1 / p->VU.vflmul) : (long)p->VU.vflmul,
                (long)p->VU.vl->read());
        show_vec = true;
    }

    if (!is_vec) {
      if (prefix == 'c')
        fprintf(log_file, " c%d_%s ", rd, csr_name(rd));
      else
        fprintf(log_file, " %c%-2d ", prefix, rd);
      if (is_vreg)
        commit_log_print_value(log_file, size, &p->VU.elt<uint8_t>(rd, 0));
      else
        commit_log_print_value(log_file, size, item.second.v);
    }
  }

  for (auto item : load) {
    fprintf(log_file, " mem ");
    commit_log_print_value(log_file, xlen, std::get<0>(item));
  }

  for (auto item : store) {
    fprintf(log_file, " mem ");
    commit_log_print_value(log_file, xlen, std::get<0>(item));
    fprintf(log_file, " ");
    commit_log_print_value(log_file, std::get<2>(item) << 3, std::get<1>(item));
  }
  fprintf(log_file, "\n");
}

inline void processor_t::update_histogram(reg_t pc)
{
  if (histogram_enabled)
    pc_histogram[pc]++;
}


// CBP2025-style predictors: the registers an instruction reads (x: 0-31,
// f: 32-63; x0 left out) and, for loads, stores and AMOs, the base register,
// offset and access size.  RV64GC only.
struct cbp_regs_t {
  int8_t src[3] = {-1, -1, -1};
  int base = -1;          // memory access: base x register
  int64_t off = 0;
  uint8_t size = 0;
  bool load = false, store = false;
};

static cbp_regs_t cbp_decode_regs(insn_t insn)
{
  cbp_regs_t d;
  int n = 0;
  auto x = [&](uint64_t r) { if (r != 0 && n < 3) d.src[n++] = (int8_t)r; };
  auto f = [&](uint64_t r) { if (n < 3) d.src[n++] = (int8_t)(32 + r); };
  auto mem = [&](uint64_t base, int64_t off, unsigned size, bool load) {
    d.base = (int)base; d.off = off; d.size = size; d.load = load; d.store = !load;
  };
  const uint64_t bits = insn.bits();
  if (insn.length() == 4) {
    const unsigned opc = bits & 0x7f, f3 = (bits >> 12) & 7, f7 = (bits >> 25) & 0x7f;
    switch (opc) {
      case 0x03: x(insn.rs1()); mem(insn.rs1(), insn.i_imm(), 1u << (f3 & 3), true); break;
      case 0x07: x(insn.rs1()); mem(insn.rs1(), insn.i_imm(), f3 == 4 ? 16 : 1u << (f3 & 3), true); break;
      case 0x23: x(insn.rs1()); x(insn.rs2()); mem(insn.rs1(), insn.s_imm(), 1u << (f3 & 3), false); break;
      case 0x27: x(insn.rs1()); f(insn.rs2()); mem(insn.rs1(), insn.s_imm(), f3 == 4 ? 16 : 1u << (f3 & 3), false); break;
      case 0x2f: x(insn.rs1()); x(insn.rs2()); mem(insn.rs1(), 0, 1u << (f3 & 3), true); break;
      case 0x13: case 0x1b: case 0x67: x(insn.rs1()); break;
      case 0x33: case 0x3b: case 0x63: x(insn.rs1()); x(insn.rs2()); break;
      case 0x43: case 0x47: case 0x4b: case 0x4f: f(insn.rs1()); f(insn.rs2()); f(insn.rs3()); break;
      case 0x53: {
        const unsigned g = f7 >> 2;  // operation, without the format bits
        if (g == 0x1a || g == 0x1e)  // fcvt.*.w/l, fmv.*.x: integer source
          x(insn.rs1());
        else {
          f(insn.rs1());
          if (g <= 5 || g == 0x14)  // add, sub, mul, div, sgnj, min/max, compare
            f(insn.rs2());
        }
        break;
      }
      case 0x73: if (f3 >= 1 && f3 <= 3) x(insn.rs1()); break;
      default: break;  // lui, auipc, jal, fence: no register sources
    }
    return d;
  }
  const unsigned q = bits & 3, f3 = (bits >> 13) & 7;
  if (q == 0) {
    switch (f3) {
      case 0: x(2); break;  // c.addi4spn
      case 1: x(insn.rvc_rs1s()); mem(insn.rvc_rs1s(), insn.rvc_ld_imm(), 8, true); break;   // c.fld
      case 2: x(insn.rvc_rs1s()); mem(insn.rvc_rs1s(), insn.rvc_lw_imm(), 4, true); break;   // c.lw
      case 3: x(insn.rvc_rs1s()); mem(insn.rvc_rs1s(), insn.rvc_ld_imm(), 8, true); break;   // c.ld
      case 5: x(insn.rvc_rs1s()); f(insn.rvc_rs2s()); mem(insn.rvc_rs1s(), insn.rvc_ld_imm(), 8, false); break;  // c.fsd
      case 6: x(insn.rvc_rs1s()); x(insn.rvc_rs2s()); mem(insn.rvc_rs1s(), insn.rvc_lw_imm(), 4, false); break;  // c.sw
      case 7: x(insn.rvc_rs1s()); x(insn.rvc_rs2s()); mem(insn.rvc_rs1s(), insn.rvc_ld_imm(), 8, false); break;  // c.sd
    }
  } else if (q == 1) {
    switch (f3) {
      case 0: case 1: x(insn.rvc_rs1()); break;          // c.addi, c.addiw
      case 3: if (insn.rvc_rs1() == 2) x(2); break;      // c.addi16sp (c.lui: none)
      case 4:
        x(insn.rvc_rs1s());
        if (((bits >> 10) & 3) == 3) x(insn.rvc_rs2s());  // c.sub ... c.addw
        break;
      case 6: case 7: x(insn.rvc_rs1s()); break;         // c.beqz, c.bnez
    }
  } else if (q == 2) {
    switch (f3) {
      case 0: x(insn.rvc_rs1()); break;                  // c.slli
      case 1: x(2); mem(2, insn.rvc_ldsp_imm(), 8, true); break;   // c.fldsp
      case 2: x(2); mem(2, insn.rvc_lwsp_imm(), 4, true); break;   // c.lwsp
      case 3: x(2); mem(2, insn.rvc_ldsp_imm(), 8, true); break;   // c.ldsp
      case 4:
        if (insn.rvc_rs2() == 0) x(insn.rvc_rs1());      // c.jr, c.jalr (c.ebreak: none)
        else {
          if ((bits >> 12) & 1) x(insn.rvc_rs1());       // c.add
          x(insn.rvc_rs2());                             // c.mv, c.add
        }
        break;
      case 5: x(2); f(insn.rvc_rs2()); mem(2, insn.rvc_sdsp_imm(), 8, false); break;   // c.fsdsp
      case 6: x(2); x(insn.rvc_rs2()); mem(2, insn.rvc_swsp_imm(), 4, false); break;   // c.swsp
      case 7: x(2); x(insn.rvc_rs2()); mem(2, insn.rvc_sdsp_imm(), 8, false); break;   // c.sdsp
    }
  }
  return d;
}

inline void processor_t::update_branch_predictor(reg_t pc, insn_t insn, reg_t npc)
{
  if (!bpred.active())
    return;

  const int xlen = state.last_inst_xlen;
  const uint64_t bits = insn.bits();

  // With --branch-predictor-roi, only user-mode branches between the FireSim
  // start trigger (addi x0, x1, 0) and end trigger (addi x0, x2, 0) count;
  // with --branch-predictor-roi-all-modes, every instruction between them.
  if (bpred.options().roi_only) {
    if (bits == 0x00008013) {
      branch_predictor_in_roi = true;
      return;
    }
    if (bits == 0x00010013) {
      branch_predictor_in_roi = false;
      return;
    }
    if (!branch_predictor_in_roi || (state.prv != PRV_U && !bpred.options().roi_all_modes))
      return;
  }

  bpred.on_insn(pc, insn.length());
  if (bpred.tracks_registers())
    for (auto& w : state.log_reg_write)
      if ((w.first & 0xf) == 0)  // an x register
        bpred.on_reg_write(w.first >> 4);

  // Conditional branches don't write registers, so the source operands still
  // hold the values the branch condition was evaluated with.
  auto xreg = [&](uint64_t r) -> reg_t { return state.XPR[r]; };
  auto sx = [&](uint64_t r) -> sreg_t {
    reg_t v = xreg(r);
    return xlen == 32 ? (sreg_t)(int32_t)v : (sreg_t)v;
  };

  bool is_branch = false;
  bool was_taken = false;
  int64_t branch_imm = 0;

  auto branch = [&](int64_t imm, bool taken) {
    is_branch = true;
    was_taken = taken;
    branch_imm = imm;
  };

  #define CF_IS(name) ((bits & MASK_##name) == MATCH_##name)
  if (insn.length() == 4) {
    if (CF_IS(BEQ))       branch(insn.sb_imm(), xreg(insn.rs1()) == xreg(insn.rs2()));
    else if (CF_IS(BNE))  branch(insn.sb_imm(), xreg(insn.rs1()) != xreg(insn.rs2()));
    else if (CF_IS(BLT))  branch(insn.sb_imm(), sx(insn.rs1()) < sx(insn.rs2()));
    else if (CF_IS(BGE))  branch(insn.sb_imm(), sx(insn.rs1()) >= sx(insn.rs2()));
    else if (CF_IS(BLTU)) branch(insn.sb_imm(), xreg(insn.rs1()) < xreg(insn.rs2()));
    else if (CF_IS(BGEU)) branch(insn.sb_imm(), xreg(insn.rs1()) >= xreg(insn.rs2()));
  } else if (insn.length() == 2) {
    if (CF_IS(C_BEQZ))      branch(insn.rvc_b_imm(), xreg(insn.rvc_rs1s()) == 0);
    else if (CF_IS(C_BNEZ)) branch(insn.rvc_b_imm(), xreg(insn.rvc_rs1s()) != 0);
  }

  // CBP2025-style predictors see every instruction: its class, registers,
  // destination value, memory access, and for branches outcome and targets.
  if (bpred.has_cbp_predictors()) {
    cbp_insn_t in = {};
    in.seq = bpred.position() - 1;
    in.pc = pc;
    in.len = insn.length();
    // npc is the real next pc, except for the odd PC_SERIALIZE_* markers.
    in.next_pc = (npc & 1) ? pc + insn.length() : npc;
    in.dst_reg = -1;
    for (auto& w : state.log_reg_write) {
      const unsigned r = w.first >> 4, type = w.first & 0xf;
      if (type == 0 && r > 0 && r < 32) { in.dst_reg = r; in.dst_value = w.second.v[0]; break; }
      if (type == 1 && r < 32) { in.dst_reg = 32 + r; in.dst_value = w.second.v[0]; break; }
    }
    const cbp_regs_t regs = cbp_decode_regs(insn);
    for (int k = 0; k < 3; k++)
      in.src_reg[k] = regs.src[k];
    if (regs.base >= 0) {
      // The base register as it was before the instruction (a load may overwrite it).
      in.mem_va = cbp_mem_base + regs.off;
      if (xlen == 32)
        in.mem_va = (uint32_t)in.mem_va;
      in.mem_sz = regs.size;
    }
    const auto link = [](uint64_t r) { return r == 1 || r == 5; };
    // A jalr: return if it reads a link register (and does not write a
    // different one), call if it writes one (RISC-V's RAS hints).
    const auto jalr_class = [&](uint64_t rd, uint64_t rs1) -> uint8_t {
      if (link(rs1) && (!link(rd) || rd == rs1)) return CBP_RETURN;
      return link(rd) ? CBP_CALL_INDIRECT : CBP_UNCOND_INDIRECT;
    };
    const unsigned opc = bits & 0x7f;
    if (is_branch) {
      in.cls = CBP_COND_BRANCH;
      in.taken = was_taken;
      in.target = pc + branch_imm;
    } else if (insn.length() == 4 && CF_IS(JAL)) {
      in.cls = link(insn.rd()) ? CBP_CALL_DIRECT : CBP_UNCOND_DIRECT;
    } else if (insn.length() == 4 && CF_IS(JALR)) {
      in.cls = jalr_class(insn.rd(), insn.rs1());
    } else if (insn.length() == 2 && CF_IS(C_J)) {
      in.cls = CBP_UNCOND_DIRECT;
    } else if (insn.length() == 2 && xlen == 32 && CF_IS(C_JAL)) {
      in.cls = CBP_CALL_DIRECT;
    } else if (insn.length() == 2 && CF_IS(C_JR) && insn.rvc_rs1() != 0) {
      in.cls = jalr_class(0, insn.rvc_rs1());
    } else if (insn.length() == 2 && CF_IS(C_JALR) && insn.rvc_rs1() != 0) {
      in.cls = jalr_class(1, insn.rvc_rs1());
    } else if (regs.load) {
      in.cls = CBP_LOAD;   // loads, AMOs
    } else if (regs.store) {
      in.cls = CBP_STORE;
    } else if (insn.length() == 4 && (opc == 0x53 || (opc >= 0x43 && opc <= 0x4f))) {
      in.cls = CBP_FP;
    } else {
      in.cls = CBP_ALU;
    }
    if (cbp_is_branch(in.cls) && !is_branch) {
      in.taken = true;
      in.target = in.next_pc;
    }
    bpred.on_insn_cbp(in);
  }
  #undef CF_IS

  if (bpred.records_bbv())
    bpred.on_bbv(pc, insn.length(), (npc & 1) ? pc + insn.length() : npc, is_branch);

  if (!is_branch)
    return;

  // Every predictor sees the same branch and the same outcome history.
  if (bpred.tracks_registers()) {
    uint64_t xregs[NXPR];
    for (int r = 0; r < NXPR; r++)
      xregs[r] = state.XPR[r];
    bpred.on_branch(pc, was_taken, xregs);
  } else {
    bpred.on_branch(pc, was_taken);
  }
}

// These two functions are expected to be inlined by the compiler separately in
// the processor_t::step() loop. The logged variant is used in the slow path
static inline reg_t execute_insn_fast(processor_t* p, reg_t pc, insn_fetch_t fetch) {
  return fetch.func(p, fetch.insn, pc);
}
static inline reg_t execute_insn_logged(processor_t* p, reg_t pc, insn_fetch_t fetch)
{
  if (p->get_log_commits_enabled()) {
    commit_log_reset(p);
    commit_log_stash_privilege(p);
  } else if (p->branch_predictor_model().tracks_registers()) {
    // Register digests: log_reg_write then lists this instruction's writes.
    p->get_state()->log_reg_write.clear();
  }
  if (unlikely(p->branch_predictor_model().has_cbp_predictors())) {
    // CBP predictors get load/store addresses: keep the base register's value.
    const int base = cbp_decode_regs(fetch.insn).base;
    if (base >= 0)
      p->cbp_mem_base = p->get_state()->XPR[base];
  }

  reg_t npc;

  try {
    npc = fetch.func(p, fetch.insn, pc);
    if (npc != PC_SERIALIZE_BEFORE) {
      if (p->get_log_commits_enabled()) {
        commit_log_print_insn(p, pc, fetch.insn);
      }
     }
  } catch (wait_for_interrupt_t &t) {
      if (p->get_log_commits_enabled()) {
        commit_log_print_insn(p, pc, fetch.insn);
      }
      throw;
  } catch(mem_trap_t& t) {
      //handle segfault in midlle of vector load/store
      if (p->get_log_commits_enabled()) {
        for (auto item : p->get_state()->log_reg_write) {
          if ((item.first & 3) == 3) {
            commit_log_print_insn(p, pc, fetch.insn);
            break;
          }
        }
      }
      throw;
  } catch(...) {
    throw;
  }
  p->update_histogram(pc);
  p->update_branch_predictor(pc, fetch.insn, npc);

  return npc;
}

bool processor_t::slow_path() const
{
  return debug || state.single_step != state.STEP_NONE || state.debug_mode || bpred.active() ||
         log_commits_enabled || histogram_enabled || in_wfi || check_triggers_icount;
}

// fetch/decode/execute loop
void processor_t::step(size_t n)
{
  mmu_t* _mmu = mmu;

  if (!state.debug_mode) {
    if (halt_request == HR_REGULAR) {
      enter_debug_mode(DCSR_CAUSE_DEBUGINT, 0);
    } else if (halt_request == HR_GROUP) {
      enter_debug_mode(DCSR_CAUSE_GROUP, 0);
    } else if (halt_on_reset) {
      halt_on_reset = false;
      enter_debug_mode(DCSR_CAUSE_HALT, 0);
    }
  }

  if (extension_enabled(EXT_ZICCID)) {
    // Ziccid requires stores eventually become visible to instruction fetch,
    // so periodically flush the I$
    if (ziccid_flush_count-- == 0) {
      ziccid_flush_count += ZICCID_FLUSH_PERIOD;
      _mmu->flush_icache();
    }
  }

  while (n > 0) {
    size_t instret = 0;
    reg_t pc = state.pc;
    state.prv_changed = false;
    state.v_changed = false;

    #define advance_pc() \
      if (unlikely(invalid_pc(pc))) { \
        switch (pc) { \
          case PC_SERIALIZE_BEFORE: state.serialized = true; break; \
          case PC_SERIALIZE_AFTER: ++instret; break; \
          default: abort(); \
        } \
        pc = state.pc; \
        break; \
      } else { \
        state.pc = pc; \
        instret++; \
      }

    try
    {
      take_pending_interrupt();

      check_if_lpad_required();

      if (unlikely(slow_path()))
      {
        // Main simulation loop, slow path.
        while (instret < n)
        {
          if (unlikely(!state.serialized && state.single_step == state.STEP_STEPPED)) {
            state.single_step = state.STEP_NONE;
            if (!state.debug_mode) {
              enter_debug_mode(DCSR_CAUSE_STEP, 0);
              // enter_debug_mode changed state.pc, so we can't just continue.
              break;
            }
          }

          if (unlikely(state.single_step == state.STEP_STEPPING)) {
            state.single_step = state.STEP_STEPPED;
          }

          if (!state.serialized && check_triggers_icount) {
            auto match = TM.detect_icount_match();
            if (match.has_value()) {
              assert(match->timing == triggers::TIMING_BEFORE);
              throw triggers::matched_t((triggers::operation_t)0, 0, match->action, state.v);
            }
          }

          // debug mode wfis must nop
          if (unlikely(in_wfi && !state.debug_mode)) {
            throw wait_for_interrupt_t();
          }

          in_wfi = false;
          insn_fetch_t fetch = mmu->load_insn(pc);
          if (debug && !state.serialized)
            disasm(fetch.insn);
          pc = execute_insn_logged(this, pc, fetch);
          advance_pc();

          // Resume from debug mode in critical error
          if (state.critical_error && !state.debug_mode) {
            if (state.dcsr->read() & DCSR_CETRIG) {
              enter_debug_mode(DCSR_CAUSE_EXTCAUSE, DCSR_EXTCAUSE_CRITERR);
            } else {
              // Handling of critical error is implementation defined
              // For now just enter debug mode
              enter_debug_mode(DCSR_CAUSE_HALT, 0);
            }
          }
        }
      }
      else while (instret < n)
      {
        // Main simulation loop, fast path.
        for (auto ic_entry = _mmu->access_icache(pc); ; ) {
          auto fetch = ic_entry->data;
          pc = execute_insn_fast(this, pc, fetch);
          ic_entry = ic_entry->next;
          if (unlikely(ic_entry->tag != pc))
            break;
          if (unlikely(instret + 1 == n))
            break;
          instret++;
          state.pc = pc;
        }

        advance_pc();
      }
    }
    catch(trap_t& t)
    {
      take_trap(t, pc);
      n = instret;

      // If critical error then enter debug mode critical error trigger enabled
      if (state.critical_error) {
        if (state.dcsr->read() & DCSR_CETRIG) {
          enter_debug_mode(DCSR_CAUSE_EXTCAUSE, DCSR_EXTCAUSE_CRITERR);
        } else {
          // Handling of critical error is implementation defined
          // For now just enter debug mode
          enter_debug_mode(DCSR_CAUSE_HALT, 0);
        }
      }
      // Trigger action takes priority over single step
      auto match = TM.detect_trap_match(t);
      if (match.has_value())
        take_trigger_action(match->action, 0, state.pc, 0);
      else if (unlikely(state.single_step == state.STEP_STEPPED)) {
        state.single_step = state.STEP_NONE;
        enter_debug_mode(DCSR_CAUSE_STEP, 0);
      }
    }
    catch (triggers::matched_t& t)
    {
      take_trigger_action(t.action, t.address, pc, t.gva);
    }
    catch(trap_debug_mode&)
    {
      enter_debug_mode(DCSR_CAUSE_SWBP, 0);
    }
    catch (wait_for_interrupt_t &t)
    {
      // Return to the outer simulation loop, which gives other devices/harts a
      // chance to generate interrupts.
      //
      // In the debug ROM this prevents us from wasting time looping, but also
      // allows us to switch to other threads only once per idle loop in case
      // there is activity.
      n = ++instret;
      in_wfi = true;
    }

    state.minstret->bump((state.mcountinhibit->read() & MCOUNTINHIBIT_IR) ? 0 : instret);

    // Model a hart whose CPI is 1.
    state.mcycle->bump((state.mcountinhibit->read() & MCOUNTINHIBIT_CY) ? 0 : instret);

    n -= instret;
  }
}
