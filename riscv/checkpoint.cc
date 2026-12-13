// See LICENSE for license details.

// Checkpoints of the whole simulated system, so that sampled branch
// predictor windows can start from a saved point instead of fast-forwarding.
//
// A checkpoint is a directory:
//   state.txt          sections ("== name") of "key value" lines: every hart
//                      (pc, privilege, x/f registers, CSRs, counters, mip,
//                      vector unit), each hart's branch-predictor model
//                      position/history, the CLINT, PLIC and UARTs (NS16550
//                      and SiFive), and the CLINT tick remainder
//   mem<i>.bin.zst     memory region i: (page number, 4 KiB) records for its
//                      non-zero pages, compressed with zstd (or .gz, gzip)
// It is taken at the start of a round of hart slices (sim_t::idle with
// current_proc == 0), where every hart is between slices and the devices have
// just ticked, and restored at the same point, so a restored run continues
// exactly as the original would have.
//
// Not saved: devices other than the CLINT, PLIC, UARTs and memories (e.g.
// block devices from --device; use a disk-less image), debug-mode and
// trigger state, and predictor tables (windows warm them up).  SiFive UARTs
// (sifive,uart0 in the device tree; a plugin device spike cannot see into)
// are saved through their registers: txctrl, rxctrl, div and ie; characters
// waiting in their receive FIFO are not (a warning says if there are any).

#include "sim.h"
#include "devices.h"
#include "processor.h"
#include "mmu.h"
#include "dts.h"
#include "libfdt.h"
#include <cinttypes>
#include <cstring>
#include <chrono>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>

namespace {

const int CHECKPOINT_VERSION = 1;

// CSRs restored by other means, or not at all.
bool skip_csr(reg_t a)
{
  return a == CSR_SEED            // reading it consumes entropy
      || a == CSR_MISA            // fixed by the configuration
      || a == CSR_MIP || a == CSR_SIP || a == 0x244 /* vsip */ || a == 0x644 /* hip */ || a == 0x645 /* hvip */
      || (a >= 0xB00 && a <= 0xBFF)  // machine counters: restored raw
      || (a >= 0xC00 && a <= 0xCFF)  // user counters, time, vl/vtype/vlenb
      || (a >= 0x7A0 && a <= 0x7BF)  // triggers, debug mode
      || (a >= 0xF00 && a <= 0xFFF); // read-only machine information
}

std::string compressor()
{
  static std::string c = system("command -v zstd >/dev/null 2>&1") == 0 ? "zstd" : "gzip";
  return c;
}

bool exists(const std::string& p)
{
  struct stat st;
  return stat(p.c_str(), &st) == 0;
}

FILE* open_compressed_write(const std::string& base, std::string& path)
{
  std::string cmd;
  if (compressor() == "zstd") {
    path = base + ".zst";
    cmd = "zstd -q -1 -T0 -f -o '" + path + "'";
  } else {
    path = base + ".gz";
    cmd = "gzip -1 > '" + path + "'";
  }
  FILE* f = popen(cmd.c_str(), "w");
  if (!f)
    throw std::runtime_error("checkpoint: cannot run " + cmd);
  return f;
}

FILE* open_compressed_read(const std::string& base)
{
  std::string cmd;
  if (exists(base + ".zst"))
    cmd = "zstd -dcq '" + base + ".zst'";
  else if (exists(base + ".gz"))
    cmd = "gzip -dc '" + base + ".gz'";
  else
    throw std::runtime_error("checkpoint: missing " + base + ".zst or .gz");
  FILE* f = popen(cmd.c_str(), "r");
  if (!f)
    throw std::runtime_error("checkpoint: cannot run " + cmd);
  return f;
}

void close_pipe(FILE* f, const std::string& what)
{
  if (pclose(f) != 0)
    throw std::runtime_error("checkpoint: " + what + " failed");
}

std::map<std::string, std::string> read_sections(const std::string& path)
{
  std::ifstream in(path);
  if (!in)
    throw std::runtime_error("checkpoint: cannot read " + path);
  std::map<std::string, std::string> sections;
  std::string line, name;
  while (std::getline(in, line)) {
    if (line.rfind("== ", 0) == 0)
      name = line.substr(3);
    else
      sections[name] += line + "\n";
  }
  return sections;
}

std::string hex_bytes(const uint8_t* p, size_t n)
{
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

void unhex_bytes(const std::string& s, uint8_t* p, size_t n)
{
  if (s.size() != 2 * n)
    throw std::runtime_error("checkpoint: vector register file size mismatch");
  for (size_t i = 0; i < n; i++)
    p[i] = std::stoi(s.substr(2 * i, 2), nullptr, 16);
}

void save_hart(processor_t* p, std::ostream& o)
{
  state_t& s = *p->get_state();
  o << "pc " << s.pc << "\nprv " << s.prv << "\nv " << s.v << "\nwfi " << p->is_waiting_for_interrupt()
    << "\ndebug_mode " << s.debug_mode << "\n";
  for (int i = 1; i < NXPR; i++)
    o << "x " << i << " " << s.XPR[i] << "\n";
  for (int i = 0; i < NFPR; i++)
    o << "f " << i << " " << s.FPR[i].v[0] << " " << s.FPR[i].v[1] << "\n";
  std::map<reg_t, csr_t_p> sorted(s.csrmap.begin(), s.csrmap.end());
  for (auto& kv : sorted)
    if (!skip_csr(kv.first))
      o << "csr " << kv.first << " " << kv.second->read() << "\n";
  o << "mcycle " << s.mcycle->read() << "\nminstret " << s.minstret->read() << "\nmip " << s.mip->read() << "\n";
  if (p->VU.reg_file) {
    vectorUnit_t& vu = p->VU;
    uint32_t flmul;
    memcpy(&flmul, &vu.vflmul, sizeof flmul);
    o << "vu " << vu.vl->read() << " " << vu.vtype->read() << " " << vu.vlmax << " " << vu.vsew << " "
      << flmul << " " << vu.vma << " " << vu.vta << " " << vu.vill << " " << vu.altfmt << " "
      << vu.vstart_alu << " " << vu.setvl_count << "\n";
    o << "vregs " << hex_bytes((const uint8_t*)vu.reg_file, NVPR * vu.vlenb) << "\n";
  }
}

void restore_hart(processor_t* p, std::istream& in, reg_t mtime)
{
  state_t& s = *p->get_state();
  std::vector<std::pair<reg_t, reg_t>> csrs;
  reg_t pc = 0, prv = PRV_M, mcycle = 0, minstret = 0, mip = 0;
  bool v = false, wfi = false;
  std::string key;
  while (in >> key) {
    reg_t a, b, c;
    if (key == "pc") in >> pc;
    else if (key == "prv") in >> prv;
    else if (key == "v") in >> v;
    else if (key == "wfi") in >> wfi;
    else if (key == "debug_mode") in >> s.debug_mode;
    else if (key == "x") { in >> a >> b; s.XPR.write(a, b); }
    else if (key == "f") { in >> a >> b >> c; freg_t f; f.v[0] = b; f.v[1] = c; s.FPR.write(a, f); }
    else if (key == "csr") { in >> a >> b; csrs.push_back({a, b}); }
    else if (key == "mcycle") in >> mcycle;
    else if (key == "minstret") in >> minstret;
    else if (key == "mip") in >> mip;
    else if (key == "vu") {
      vectorUnit_t& vu = p->VU;
      reg_t vl, vtype;
      uint32_t flmul;
      in >> vl >> vtype >> vu.vlmax >> vu.vsew >> flmul >> vu.vma >> vu.vta >> vu.vill >> vu.altfmt
         >> vu.vstart_alu >> vu.setvl_count;
      memcpy(&vu.vflmul, &flmul, sizeof flmul);
      vu.vl->write_raw(vl);
      vu.vtype->write_raw(vtype);
    } else if (key == "vregs") {
      std::string h;
      in >> h;
      unhex_bytes(h, (uint8_t*)p->VU.reg_file, NVPR * p->VU.vlenb);
    }
  }
  auto write_csr = [&](reg_t addr, reg_t val) {
    auto it = s.csrmap.find(addr);
    if (it == s.csrmap.end())
      throw std::runtime_error("checkpoint: CSR " + std::to_string(addr) + " does not exist here");
    it->second->write(val);
  };
  // Writing an FP or vector CSR marks mstatus.FS/VS dirty, which spike
  // aborts on while they are Off: write those with FS/VS on, then mstatus
  // as saved.
  auto fp_or_vector = [](reg_t a) {
    return a == CSR_FFLAGS || a == CSR_FRM || a == CSR_FCSR || a == CSR_VSTART || a == CSR_VXSAT
        || a == CSR_VXRM || a == CSR_VCSR;
  };
  reg_t saved_mstatus = 0;
  for (auto& kv : csrs)
    if (kv.first == CSR_MSTATUS)
      saved_mstatus = kv.second;
  // The others twice, in address order, so that CSRs whose legal values
  // depend on others (and proxies of them) settle on the saved values.
  for (int pass = 0; pass < 2; pass++)
    for (auto& kv : csrs)
      if (!fp_or_vector(kv.first))
        write_csr(kv.first, kv.second);
  write_csr(CSR_MSTATUS, saved_mstatus | MSTATUS_FS | MSTATUS_VS);
  for (auto& kv : csrs)
    if (fp_or_vector(kv.first))
      write_csr(kv.first, kv.second);
  write_csr(CSR_MSTATUS, saved_mstatus);
  s.mcycle->restore(mcycle);
  s.minstret->restore(minstret);
  p->set_privilege(prv, v);
  s.prev_prv = s.prv;
  s.prev_v = s.v;
  s.prv_changed = s.v_changed = false;
  s.pc = pc;
  s.last_inst_priv = s.prv;
  s.last_inst_xlen = p->get_xlen();
  p->set_waiting_for_interrupt(wfi);
  s.time->sync(mtime);
  s.mip->backdoor_write_with_mask(~reg_t(0), mip);
  p->get_mmu()->flush_tlb();
  p->get_mmu()->flush_icache();
  p->get_mmu()->yield_load_reservation();
}

std::string tagged(const std::string& kind, size_t i)
{
  return kind + " " + std::to_string(i);
}

// SiFive UART registers saved, in restore order (ie last: writing it drives
// the interrupt line, which the PLIC's own restore then supersedes).
const reg_t SIFIVE_UART_TXCTRL = 0x08, SIFIVE_UART_RXCTRL = 0x0c, SIFIVE_UART_IE = 0x10,
            SIFIVE_UART_IP = 0x14, SIFIVE_UART_DIV = 0x18;
const reg_t sifive_uart_regs[] = {SIFIVE_UART_TXCTRL, SIFIVE_UART_RXCTRL, SIFIVE_UART_DIV, SIFIVE_UART_IE};

// Base addresses of the device tree's SiFive UARTs.
std::vector<reg_t> sifive_uarts(const std::string& dtb)
{
  std::vector<reg_t> bases;
  const void* fdt = dtb.data();
  if (dtb.empty() || fdt_check_header(fdt) != 0)
    return bases;
  for (int node = fdt_node_offset_by_compatible(fdt, -1, "sifive,uart0"); node >= 0;
       node = fdt_node_offset_by_compatible(fdt, node, "sifive,uart0")) {
    reg_t base;
    if (fdt_get_node_addr_size(fdt, node, &base, nullptr, "reg") == 0)
      bases.push_back(base);
  }
  return bases;
}

} // namespace

void sim_t::save_checkpoint(const std::string& dir)
{
  auto t0 = std::chrono::steady_clock::now();
  if (system(("mkdir -p '" + dir + "'").c_str()) != 0)
    throw std::runtime_error("checkpoint: cannot create " + dir);
  std::ofstream o(dir + "/state.txt");
  o << "== meta\nversion " << CHECKPOINT_VERSION << "\nharts " << procs.size() << "\nmems " << mems.size() << "\n";
  o << "time_csr " << (cfg->time_csr ? 1 : 0) << "\n";
  o << "asid " << (cfg->asid ? 1 : 0) << "\n";
  // HTIF of the program that was booted, for loaders that restore the memory image without the ELF (0: none)
  o << "tohost " << (uint64_t)get_tohost_addr() << "\nfromhost " << (uint64_t)get_fromhost_addr() << "\n";
  for (size_t i = 0; i < mems.size(); i++)
    o << "mem " << i << " " << mems[i].first << " " << mems[i].second->size() << "\n";
  for (size_t i = 0; i < procs.size(); i++) {
    o << "== " << tagged("hart", i) << "\n";
    save_hart(procs[i], o);
    o << "== " << tagged("bpred", i) << "\nin_roi " << procs[i]->get_branch_predictor_in_roi() << "\n";
    procs[i]->branch_predictor_model().save(o);
  }
  size_t uarts = 0;
  for (auto& dev : devices) {
    if (auto c = dynamic_cast<clint_t*>(dev.get())) { o << "== clint\n"; c->save(o); }
    else if (auto pl = dynamic_cast<plic_t*>(dev.get())) { o << "== plic\n"; pl->save(o); }
    else if (auto u = dynamic_cast<ns16550_t*>(dev.get())) { o << "== " << tagged("uart", uarts++) << "\n"; u->save(o); }
  }
  auto sbases = sifive_uarts(dtb);
  for (size_t i = 0; i < sbases.size(); i++) {
    uint32_t v[4], ip = 0;
    bool ok = bus.load(sbases[i] + SIFIVE_UART_IP, 4, (uint8_t*)&ip);
    for (size_t r = 0; ok && r < 4; r++)
      ok = bus.load(sbases[i] + sifive_uart_regs[r], 4, (uint8_t*)&v[r]);
    if (!ok)
      continue;  // in the device tree, but no such device (no --device sifive_uart)
    o << "== " << tagged("sifive_uart", i) << "\nbase " << sbases[i];
    for (size_t r = 0; r < 4; r++)
      o << "\nreg " << sifive_uart_regs[r] << " " << v[r];
    o << "\n";
    // ip.rxwm with rxctrl's watermark at 0: the receive FIFO is not empty.
    if ((ip & 2) && ((v[1] >> 16) & 7) == 0)
      fprintf(stderr, "bpred-checkpoint warning: SiFive UART at 0x%" PRIx64 " has received characters, which are not saved\n",
              (uint64_t)sbases[i]);
  }
  o << "== rtc\nresidue " << rtc_insn_residue << "\ninsns_per_tick " << cfg->insns_per_rtc_tick << "\n";
  o.close();

  for (size_t i = 0; i < mems.size(); i++) {
    auto m = dynamic_cast<mem_t*>(mems[i].second);
    if (!m)
      throw std::runtime_error("checkpoint: memory region " + std::to_string(i) + " cannot be saved");
    std::string path;
    FILE* f = open_compressed_write(dir + "/mem" + std::to_string(i) + ".bin", path);
    m->save_pages(f);
    close_pipe(f, "writing " + path);
  }
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  fprintf(stderr, "bpred-checkpoint saved dir=%s roi_insns=%" PRIu64 " seconds=%.1f\n", dir.c_str(),
          procs[0]->branch_predictor_model().position(), secs);
}

void sim_t::restore_checkpoint(const std::string& dir)
{
  auto t0 = std::chrono::steady_clock::now();
  auto sections = read_sections(dir + "/state.txt");
  {
    std::istringstream meta(sections["meta"]);
    std::string key;
    size_t n;
    bool time_csr_seen = false;   // checkpoints from before --no-time-csr were taken with the time CSR
    bool asid_seen = false;       // likewise, from before --no-asid, with ASIDs
    while (meta >> key) {
      if (key == "version") { meta >> n; if (n != CHECKPOINT_VERSION) throw std::runtime_error("checkpoint: unknown version"); }
      else if (key == "harts") { meta >> n; if (n != procs.size()) throw std::runtime_error("checkpoint: was taken with " + std::to_string(n) + " harts"); }
      else if (key == "mems") { meta >> n; if (n != mems.size()) throw std::runtime_error("checkpoint: memory regions differ"); }
      else if (key == "time_csr") {
        meta >> n;
        time_csr_seen = true;
        if ((n != 0) != cfg->time_csr)
          throw std::runtime_error(std::string("checkpoint: was taken ") + (n ? "with" : "without")
                                   + " the time CSR: restore it " + (n ? "without" : "with") + " --no-time-csr");
      }
      else if (key == "tohost" || key == "fromhost") {
        reg_t a;
        meta >> a;
        const reg_t cur = key == "tohost" ? get_tohost_addr() : get_fromhost_addr();
        if (a && cur && a != cur)
          throw std::runtime_error("checkpoint: was taken with another program (" + key + " differs): restore it with the same ELF");
      }
      else if (key == "asid") {
        meta >> n;
        asid_seen = true;
        if ((n != 0) != cfg->asid)
          throw std::runtime_error(std::string("checkpoint: was taken ") + (n ? "with" : "without")
                                   + " ASIDs: restore it " + (n ? "without" : "with") + " --no-asid");
      }
      else if (key == "mem") {
        reg_t i, base, size;
        meta >> i >> base >> size;
        if (i >= mems.size() || mems[i].first != base || mems[i].second->size() != size)
          throw std::runtime_error("checkpoint: memory region " + std::to_string(i) + " differs (use the same -m)");
      }
    }
    if (!time_csr_seen && !cfg->time_csr)
      throw std::runtime_error("checkpoint: was taken with the time CSR: restore it without --no-time-csr");
    if (!asid_seen && !cfg->asid)
      throw std::runtime_error("checkpoint: was taken with ASIDs: restore it without --no-asid");
  }

  for (size_t i = 0; i < mems.size(); i++) {
    auto m = dynamic_cast<mem_t*>(mems[i].second);
    if (!m)
      throw std::runtime_error("checkpoint: memory region " + std::to_string(i) + " cannot be restored");
    FILE* f = open_compressed_read(dir + "/mem" + std::to_string(i) + ".bin");
    m->restore_pages(f);
    close_pipe(f, "reading memory region " + std::to_string(i));
  }

  if (debug_mmu)
    debug_mmu->flush_tlb();

  // SiFive UARTs first: writing ie sets their interrupt line, and the PLIC's
  // restore below must have the last word on what is pending.
  auto sbases = sifive_uarts(dtb);
  for (size_t i = 0; i < sbases.size(); i++) {
    auto it = sections.find(tagged("sifive_uart", i));
    if (it == sections.end())
      continue;
    std::istringstream in(it->second);
    std::string key;
    while (in >> key) {
      reg_t a, v;
      if (key == "base") {
        in >> a;
        if (a != sbases[i])
          throw std::runtime_error("checkpoint: SiFive UART " + std::to_string(i) + " was at another address");
      } else if (key == "reg") {
        in >> a >> v;
        uint32_t w = v;
        if (!bus.store(sbases[i] + a, 4, (const uint8_t*)&w))
          throw std::runtime_error("checkpoint: no SiFive UART device to restore (add --device sifive_uart)");
      }
    }
  }
  {
    std::istringstream in(sections["rtc"]);
    std::string key;
    while (in >> key) {
      reg_t v;
      in >> v;
      if (key == "residue") rtc_insn_residue = v;
      else if (key == "insns_per_tick" && v != cfg->insns_per_rtc_tick)
        fprintf(stderr, "bpred-checkpoint warning: saved with --insns-per-rtc-tick=%" PRIu64 ", restored with %" PRIu64 "\n",
                (uint64_t)v, (uint64_t)cfg->insns_per_rtc_tick);
    }
  }

  size_t uarts = 0;
  reg_t mtime = 0;
  for (auto& dev : devices) {
    if (auto c = dynamic_cast<clint_t*>(dev.get())) { std::istringstream in(sections["clint"]); c->restore(in); mtime = c->get_mtime(); }
    else if (auto pl = dynamic_cast<plic_t*>(dev.get())) { std::istringstream in(sections["plic"]); pl->restore(in); }
    else if (auto u = dynamic_cast<ns16550_t*>(dev.get())) { std::istringstream in(sections[tagged("uart", uarts++)]); u->restore(in); }
  }

  for (size_t i = 0; i < procs.size(); i++) {
    std::istringstream hart(sections[tagged("hart", i)]);
    restore_hart(procs[i], hart, mtime);
    std::istringstream bp(sections[tagged("bpred", i)]);
    std::string key;
    bool in_roi = false;
    if (bp >> key && key == "in_roi")
      bp >> in_roi;
    procs[i]->set_branch_predictor_in_roi(in_roi);
    procs[i]->branch_predictor_model().restore(bp);
  }
  current_step = 0;
  current_proc = 0;
  if (getenv("SPIKE_CHECKPOINT_DEBUG")) {
    uint64_t th = 0, fh = 0;
    if (char* t = addr_to_mem(get_tohost_addr())) memcpy(&th, t, 8);
    if (char* f = addr_to_mem(get_fromhost_addr())) memcpy(&fh, f, 8);
    fprintf(stderr, "bpred-checkpoint debug tohost_addr=0x%" PRIx64 " tohost=0x%" PRIx64 " fromhost_addr=0x%" PRIx64 " fromhost=0x%" PRIx64 "\n",
            (uint64_t)get_tohost_addr(), th, (uint64_t)get_fromhost_addr(), fh);
  }
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  fprintf(stderr, "bpred-checkpoint restored dir=%s roi_insns=%" PRIu64 " seconds=%.1f\n", dir.c_str(),
          procs[0]->branch_predictor_model().position(), secs);
}
