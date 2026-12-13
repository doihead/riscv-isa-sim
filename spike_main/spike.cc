// See LICENSE for license details.

#include "config.h"
#include "cfg.h"
#include "sim.h"
#include "mmu.h"
#include "arith.h"
#include "remote_bitbang.h"
#include "cachesim.h"
#include "extension.h"
#include "branch_predictor.h"
#include <dlfcn.h>
#include <fesvr/option_parser.h>
#include <stdexcept>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include <string>
#include <memory>
#include <fstream>
#include <limits>
#include <cinttypes>
#include <sstream>
#include "../VERSION"

static void help(int exit_code = 1)
{
  fprintf(stderr, "Spike RISC-V ISA Simulator " SPIKE_VERSION "\n\n");
  fprintf(stderr, "usage: spike [host options] <target program> [target options]\n");
  fprintf(stderr, "Host Options:\n");
  fprintf(stderr, "  -p<n>                 Simulate <n> processors [default 1]\n");
  fprintf(stderr, "  -m<n>                 Provide <n> MiB of target memory [default 2048]\n");
  fprintf(stderr, "  -m<a:m,b:n,...>       Provide memory regions of size m and n bytes\n");
  fprintf(stderr, "                          at base addresses a and b (with 4 KiB alignment)\n");
  fprintf(stderr, "  -d                    Interactive debug mode\n");
  fprintf(stderr, "  -g                    Track histogram of PCs\n");
  fprintf(stderr, "  -l                    Generate a log of execution\n");
#ifdef HAVE_BOOST_ASIO
  fprintf(stderr, "  -s                    Command I/O via socket (use with -d)\n");
#endif
  fprintf(stderr, "  -h, --help            Print this help message\n");
  fprintf(stderr, "  --halted              Start halted, allowing a debugger to connect\n");
  fprintf(stderr, "  --log=<name>          File name for option -l\n");
  fprintf(stderr, "  --debug-cmd=<name>    Read commands from file (use with -d)\n");
  fprintf(stderr, "  --isa=<name>          RISC-V ISA string [default %s]\n", DEFAULT_ISA);
  fprintf(stderr, "  --pmpregions=<n>      Number of PMP regions [default 16]\n");
  fprintf(stderr, "  --pmpgranularity=<n>  PMP Granularity in bytes [default 4]\n");
  fprintf(stderr, "  --priv=<m|mu|msu>     RISC-V privilege modes supported [default %s]\n", DEFAULT_PRIV);
  fprintf(stderr, "  --pc=<address>        Override ELF entry point\n");
  fprintf(stderr, "  --hartids=<a,b,...>   Explicitly specify hartids, default is 0,1,...\n");
  fprintf(stderr, "  --ic=<S>:<W>:<B>      Instantiate a cache model with S sets,\n");
  fprintf(stderr, "  --dc=<S>:<W>:<B>        W ways, and B-byte blocks (with S and\n");
  fprintf(stderr, "  --l2=<S>:<W>:<B>        B both powers of 2).\n");
  fprintf(stderr, "  --big-endian          Use a big-endian memory system.\n");
  fprintf(stderr, "  --misaligned          Support misaligned memory accesses\n");
  fprintf(stderr, "  --no-time-csr         Zicntr without the time CSR: reads of time trap as illegal\n");
  fprintf(stderr, "                          instructions (as on Rocket/BOOM), so OpenSBI emulates it\n");
  fprintf(stderr, "  --no-asid             satp.ASID is read-only zero (no ASIDs, as on Rocket/BOOM), so\n");
  fprintf(stderr, "                          Linux flushes the TLB when it switches address spaces\n");
  fprintf(stderr, "  --device=<name>       Attach MMIO plugin device from an --extlib library,\n");
  fprintf(stderr, "                          specify --device=<name>,<args> to pass down extra args.\n");
  fprintf(stderr, "  --log-cache-miss      Generate a log of cache miss\n");
  fprintf(stderr, "  --log-commits         Generate a log of commits info\n");
  fprintf(stderr, "  --extension=<name>    Specify RoCC Extension\n");
  fprintf(stderr, "                          This flag can be used multiple times.\n");
  fprintf(stderr, "  --extlib=<name>       Shared library to load\n");
  fprintf(stderr, "                        This flag can be used multiple times.\n");
  fprintf(stderr, "  --branch-predictor=<name>\n");
  fprintf(stderr, "                        Simulate branch predictor <name> and report its\n");
  fprintf(stderr, "                          accuracy at exit. <name> is registered by an\n");
  fprintf(stderr, "                          --extlib library, lib<name>.so or libbpred.so.\n");
  fprintf(stderr, "                          This flag can be used multiple times.\n");
  fprintf(stderr, "  --branch-predictor-list=<file>\n");
  fprintf(stderr, "                        Also simulate the predictors named in <file>, one\n");
  fprintf(stderr, "                          per line ('#' comments); each is also looked for\n");
  fprintf(stderr, "                          as <dir of file>/build/lib<name>.so. At most %d\n", MAX_BRANCH_PREDICTORS);
  fprintf(stderr, "                          predictors in total.\n");
  fprintf(stderr, "  --branch-predictor-roi  Only predict user-mode branches between the FireSim\n");
  fprintf(stderr, "                          start and end triggers (addi x0,x1,0 / addi x0,x2,0,\n");
  fprintf(stderr, "                          run by firesim-start-trigger / firesim-end-trigger).\n");
  fprintf(stderr, "  --branch-predictor-roi-all-modes\n");
  fprintf(stderr, "                        Same, but count every privilege mode (U, S and M)\n");
  fprintf(stderr, "                          between the triggers, as minstret does\n");
  fprintf(stderr, "  --branch-predictor-history=branch|packet\n");
  fprintf(stderr, "                        Global history: one bit per conditional branch\n");
  fprintf(stderr, "                          [default], or at most one bit per fetch packet, as\n");
  fprintf(stderr, "                          BOOM keeps it (branches use their packet's history)\n");
  fprintf(stderr, "  --branch-predictor-fetch-bytes=<n>\n");
  fprintf(stderr, "                        Fetch packet size in bytes, a power of 2 [default 8]\n");
  fprintf(stderr, "  --branch-predictor-slot-predicts\n");
  fprintf(stderr, "                        Predict every halfword slot of a packet once, as BOOM's\n");
  fprintf(stderr, "                          frontend does; a branch uses its slot's prediction\n");
  fprintf(stderr, "  --branch-predictor-boom Same as --branch-predictor-history=packet\n");
  fprintf(stderr, "                          --branch-predictor-slot-predicts\n");
  fprintf(stderr, "                          --branch-predictor-update-lag=2\n");
  fprintf(stderr, "  --branch-predictor-windows=<warm>:<measure>@<start>[,<start>...] | count\n");
  fprintf(stderr, "                        Sample instead of measuring the whole run: at each\n");
  fprintf(stderr, "                          <start>, warm the predictors for <warm>, then measure\n");
  fprintf(stderr, "                          for <measure> instructions, counted in the ROI (k/M/G\n");
  fprintf(stderr, "                          suffixes allowed). 'count' never calls a predictor and\n");
  fprintf(stderr, "                          only reports the ROI's instruction and branch counts\n");
  fprintf(stderr, "  --branch-predictor-update-lag=<n>[i]\n");
  fprintf(stderr, "                        Apply updates <n> branches late, or with an 'i' suffix,\n");
  fprintf(stderr, "                          once the predicting packet starts <n> counted\n");
  fprintf(stderr, "                          instructions after the branch [default 0]\n");
  fprintf(stderr, "  --branch-predictor-history-bits=<n>\n");
  fprintf(stderr, "                        Global history width given to predictors, 1-64 [32]\n");
  fprintf(stderr, "  --branch-predictor-digest-delay=<n>\n");
  fprintf(stderr, "                        Register digests: a register's digest is visible to a\n");
  fprintf(stderr, "                          prediction once its producer is <n> counted\n");
  fprintf(stderr, "                          instructions older, or older than the predictor's last\n");
  fprintf(stderr, "                          misprediction [default 32]\n");
  fprintf(stderr, "  --branch-predictor-digest-stale=<n>\n");
  fprintf(stderr, "                        ... and at most <n> instructions old, 0 = no limit\n");
  fprintf(stderr, "                          [default 256]\n");
  fprintf(stderr, "  --branch-predictor-cbp-delays=<stage>=<n>[,...]\n");
  fprintf(stderr, "                        CBP2025-style predictors: counted instructions after\n");
  fprintf(stderr, "                          fetch at which each stage is reached; stages decode,\n");
  fprintf(stderr, "                          agen, alu, branch, load, fp, commit\n");
  fprintf(stderr, "                          [24,32,32,32,40,40,80, MegaBoom estimates]\n");
  fprintf(stderr, "  --branch-predictor-cbp-oracle-spec\n");
  fprintf(stderr, "                        CBP2025-style predictors: spec_update gets the real\n");
  fprintf(stderr, "                          outcome (as in CBP2025), no squashes\n");
  fprintf(stderr, "  --branch-predictor-exit-after-windows\n");
  fprintf(stderr, "                        Stop the simulation when the last window ends\n");
  fprintf(stderr, "  --checkpoint=<dir>@<pos>[,<pos>...]\n");
  fprintf(stderr, "                        Save the whole system to <dir>/ckpt<k> when the counted\n");
  fprintf(stderr, "                          instructions reach each <pos> (k/M/G suffixes), then\n");
  fprintf(stderr, "                          stop after the last one. Needs a branch predictor\n");
  fprintf(stderr, "                          (e.g. --branch-predictor-windows=count)\n");
  fprintf(stderr, "  --bbv=<file>@<n>      Write SimPoint basic block vectors to <file>: one line\n");
  fprintf(stderr, "                          per <n> counted instructions of hart 0 (k/M/G\n");
  fprintf(stderr, "                          suffixes). Needs a branch predictor (e.g.\n");
  fprintf(stderr, "                          --branch-predictor-windows=count)\n");
  fprintf(stderr, "  --restore=<dir>       Start from checkpoint <dir> (same binary, -p, -m, --isa\n");
  fprintf(stderr, "                          and devices as when it was saved)\n");
  fprintf(stderr, "  --branch-predictor-progress=<n>\n");
  fprintf(stderr, "                        Print a bpred-progress line every <n> counted\n");
  fprintf(stderr, "                          instructions (k/M/G suffixes allowed)\n");
  fprintf(stderr, "  --branch-predictor-report-sites=<n>\n");
  fprintf(stderr, "                        Per predictor, report its <n> worst sites [default 32]\n");
  fprintf(stderr, "  --branch-predictor-report-snapshots=<n>\n");
  fprintf(stderr, "                        Per predictor, report <n> sampled mispredictions with\n");
  fprintf(stderr, "                          the branches before them [default 8]\n");
  fprintf(stderr, "  --branch-predictor-report-depth=<n>\n");
  fprintf(stderr, "                        Branches of context per snapshot [default 32]\n");
  fprintf(stderr, "  --rbb-port=<port>     Listen on <port> for remote bitbang connection\n");
  fprintf(stderr, "  --dump-dts            Print device tree string and exit\n");
  fprintf(stderr, "  --dtb=<path>          Use specified device tree blob [default: auto-generate]\n");
  fprintf(stderr, "  --disable-dtb         Don't write the device tree blob into memory\n");
  fprintf(stderr, "  --kernel=<path>       Load kernel flat image into memory\n");
  fprintf(stderr, "  --initrd=<path>       Load kernel initrd into memory\n");
  fprintf(stderr, "  --bootargs=<args>     Provide custom bootargs for kernel [default: %s]\n",
          DEFAULT_KERNEL_BOOTARGS);
  fprintf(stderr, "  --real-time-clint     Increment clint time at real-time rate\n");
  fprintf(stderr, "  --insns-per-rtc-tick=<n>\n");
  fprintf(stderr, "                        Instructions per hart per CLINT mtime tick [default 100]\n");
  fprintf(stderr, "  --no-time-csr         No time/timeh CSRs, even with Zicntr (reading time traps,\n");
  fprintf(stderr, "                          as on cores without one, e.g. BOOM); cycle and instret\n");
  fprintf(stderr, "                          stay\n");
  fprintf(stderr, "  --triggers=<n>        Number of supported triggers [default 4]\n");
  fprintf(stderr, "  --dm-progsize=<words> Progsize for the debug module [default 2]\n");
  fprintf(stderr, "  --dm-sba=<bits>       Debug system bus access supports up to "
      "<bits> wide accesses [default 0]\n");
  fprintf(stderr, "  --dm-auth             Debug module requires debugger to authenticate\n");
  fprintf(stderr, "  --dmi-rti=<n>         Number of Run-Test/Idle cycles "
      "required for a DMI access [default 0]\n");
  fprintf(stderr, "  --dm-abstract-rti=<n> Number of Run-Test/Idle cycles "
      "required for an abstract command to execute [default 0]\n");
  fprintf(stderr, "  --dm-no-hasel         Debug module won't support hasel\n");
  fprintf(stderr, "  --dm-no-abstract-csr  Debug module won't support abstract CSR access\n");
  fprintf(stderr, "  --dm-no-abstract-fpr  Debug module won't support abstract FPR access\n");
  fprintf(stderr, "  --dm-no-halt-groups   Debug module won't support halt groups\n");
  fprintf(stderr, "  --dm-no-impebreak     Debug module won't support implicit ebreak in program buffer\n");
  fprintf(stderr, "  --blocksz=<size>      Cache block size (B) for CMO operations(powers of 2) [default 64]\n");
  fprintf(stderr, "  --instructions=<n>    Stop after n instructions\n");

  exit(exit_code);
}

static void suggest_help()
{
  fprintf(stderr, "Try 'spike --help' for more information.\n");
  exit(1);
}

static bool check_file_exists(const char *fileName)
{
  std::ifstream infile(fileName);
  return infile.good();
}

static std::ifstream::pos_type get_file_size(const char *filename)
{
  std::ifstream in(filename, std::ios::ate | std::ios::binary);
  return in.tellg();
}

static void read_file_bytes(const char *filename,size_t fileoff,
                            abstract_mem_t* mem, size_t memoff, size_t read_sz)
{
  std::ifstream in(filename, std::ios::in | std::ios::binary);
  in.seekg(fileoff, std::ios::beg);

  std::vector<char> read_buf(read_sz, 0);
  in.read(&read_buf[0], read_sz);
  mem->store(memoff, read_sz, (uint8_t*)&read_buf[0]);
}

bool sort_mem_region(const mem_cfg_t &a, const mem_cfg_t &b)
{
  if (a.get_base() == b.get_base())
    return (a.get_size() < b.get_size());
  else
    return (a.get_base() < b.get_base());
}

static bool check_mem_overlap(const mem_cfg_t& L, const mem_cfg_t& R)
{
  return std::max(L.get_base(), R.get_base()) <= std::min(L.get_inclusive_end(), R.get_inclusive_end());
}

static bool check_if_merge_covers_64bit_space(const mem_cfg_t& L,
                                              const mem_cfg_t& R)
{
  if (!check_mem_overlap(L, R))
    return false;

  auto start = std::min(L.get_base(), R.get_base());
  auto end = std::max(L.get_inclusive_end(), R.get_inclusive_end());

  return (start == 0ull) && (end == std::numeric_limits<uint64_t>::max());
}

static mem_cfg_t merge_mem_regions(const mem_cfg_t& L, const mem_cfg_t& R)
{
  // one can merge only intersecting regions
  assert(check_mem_overlap(L, R));

  const auto merged_base = std::min(L.get_base(), R.get_base());
  const auto merged_end_incl = std::max(L.get_inclusive_end(), R.get_inclusive_end());
  const auto merged_size = merged_end_incl - merged_base + 1;

  return mem_cfg_t(merged_base, merged_size);
}

// check the user specified memory regions and merge the overlapping or
// eliminate the containing parts
static std::vector<mem_cfg_t>
merge_overlapping_memory_regions(std::vector<mem_cfg_t> mems)
{
  if (mems.empty())
    return {};

  std::sort(mems.begin(), mems.end(), sort_mem_region);

  std::vector<mem_cfg_t> merged_mem;
  merged_mem.push_back(mems.front());

  for (auto mem_it = std::next(mems.begin()); mem_it != mems.end(); ++mem_it) {
    const auto& mem_int = *mem_it;
    if (!check_mem_overlap(merged_mem.back(), mem_int)) {
      merged_mem.push_back(mem_int);
      continue;
    }
    // there is a weird corner case preventing two memory regions from being
    // merged: if the resulting size of a region is 2^64 bytes - currently,
    // such regions are not representable by mem_cfg_t class (because the
    // actual size field is effectively a 64 bit value)
    // so we create two smaller memory regions that total for 2^64 bytes as
    // a workaround
    if (check_if_merge_covers_64bit_space(merged_mem.back(), mem_int)) {
      merged_mem.clear();
      merged_mem.push_back(mem_cfg_t(0ull, 0ull - PGSIZE));
      merged_mem.push_back(mem_cfg_t(0ull - PGSIZE, PGSIZE));
      break;
    }
    merged_mem.back() = merge_mem_regions(merged_mem.back(), mem_int);
  }

  return merged_mem;
}

static mem_cfg_t create_mem_region(unsigned long long base, unsigned long long size)
{
  // page-align base and size
  auto base0 = base, size0 = size;
  size += base0 % PGSIZE;
  base -= base0 % PGSIZE;
  if (size % PGSIZE != 0)
    size += PGSIZE - size % PGSIZE;

  if (size != size0) {
    fprintf(stderr, "Warning: the memory at [0x%llX, 0x%llX] has been realigned\n"
                    "to the %ld KiB page size: [0x%llX, 0x%llX]\n",
            base0, base0 + size0 - 1, long(PGSIZE / 1024), base, base + size - 1);
  }

  if (!mem_cfg_t::check_if_supported(base, size)) {
    fprintf(stderr, "Unsupported memory region "
                    "{base = 0x%llX, size = 0x%llX} specified\n",
            base, size);
    exit(EXIT_FAILURE);
  }

  return mem_cfg_t(base, size);
}

static std::vector<mem_cfg_t> parse_mem_layout(const char* arg)
{
  std::vector<mem_cfg_t> res;

  // handle legacy mem argument
  char* p;
  auto mb = strtoull(arg, &p, 0);
  if (*p == 0) {
    reg_t size = reg_t(mb) << 20;
    if ((size >> 20) != mb)
      throw std::runtime_error("Memory size too large");
    res.push_back(create_mem_region(DRAM_BASE, size));
    return res;
  }

  // handle base/size tuples
  while (true) {
    auto base = strtoull(arg, &p, 0);
    if (!*p || *p != ':')
      help();
    auto size = strtoull(p + 1, &p, 0);

    res.push_back(create_mem_region(base, size));

    if (!*p)
      break;
    if (*p != ',')
      help();
    arg = p + 1;
  }

  auto merged_mem = merge_overlapping_memory_regions(res);

  assert(!merged_mem.empty());
  return merged_mem;
}

static std::vector<std::pair<reg_t, abstract_mem_t*>> make_mems(const std::vector<mem_cfg_t> &layout)
{
  std::vector<std::pair<reg_t, abstract_mem_t*>> mems;
  mems.reserve(layout.size());
  for (const auto &cfg : layout) {
    mems.push_back(std::make_pair(cfg.get_base(), new mem_t(cfg.get_size())));
  }
  return mems;
}

static unsigned long atoul_safe(const char* s)
{
  char* e;
  auto res = strtoul(s, &e, 10);
  if (*e)
    help();
  return res;
}

static unsigned long atoul_nonzero_safe(const char* s)
{
  auto res = atoul_safe(s);
  if (!res)
    help();
  return res;
}

static std::vector<size_t> parse_hartids(const char *s)
{
  std::string const str(s);
  std::stringstream stream(str);
  std::vector<size_t> hartids;

  int n;
  while (stream >> n) {
    if (n < 0) {
      fprintf(stderr, "Negative hart ID %d is unsupported\n", n);
      exit(-1);
    }

    hartids.push_back(n);
    if (stream.peek() == ',') stream.ignore();
  }

  if (hartids.empty()) {
    fprintf(stderr, "No hart IDs specified\n");
    exit(-1);
  }

  std::sort(hartids.begin(), hartids.end());

  const auto dup = std::adjacent_find(hartids.begin(), hartids.end());
  if (dup != hartids.end()) {
    fprintf(stderr, "Duplicate hart ID %zu\n", *dup);
    exit(-1);
  }

  return hartids;
}

int main(int argc, char** argv)
{
  bool debug = false;
  bool halted = false;
  bool histogram = false;
  std::vector<std::string> branch_predictor_names;
  const char* branch_predictor_list = nullptr;
  bp_options_t bp_opts;
  std::string checkpoint_dir, restore_dir;
  bool log = false;
  bool UNUSED socket = false;  // command line option -s
  bool dump_dts = false;
  bool dtb_enabled = true;
  const char* kernel = NULL;
  reg_t kernel_offset, kernel_size;
  std::vector<device_factory_sargs_t> plugin_device_factories;
  std::unique_ptr<icache_sim_t> ic;
  std::unique_ptr<dcache_sim_t> dc;
  std::unique_ptr<cache_sim_t> l2;
  bool log_cache = false;
  bool log_commits = false;
  const char *log_path = nullptr;
  std::vector<std::function<extension_t*()>> extensions;
  const char* initrd = NULL;
  const char* dtb_file = NULL;
  uint16_t rbb_port = 0;
  bool use_rbb = false;
  unsigned dmi_rti = 0;
  reg_t blocksz = 64;
  std::optional<unsigned long long> instructions;
  debug_module_config_t dm_config;
  cfg_arg_t<size_t> nprocs(1);

  cfg_t cfg;

  auto const device_parser = [&plugin_device_factories](const char *s) {
    const std::string device_args(s);
    std::vector<std::string> parsed_args;
    std::stringstream sstr(device_args);
    while (sstr.good()) {
      std::string substr;
      getline(sstr, substr, ',');
      parsed_args.push_back(substr);
    }
    if (parsed_args.empty()) throw std::runtime_error("Plugin argument is empty.");

    const std::string name = parsed_args[0];
    if (name.empty()) throw std::runtime_error("Plugin name is empty.");

    auto it = mmio_device_map().find(name);
    if (it == mmio_device_map().end()) throw std::runtime_error("Plugin \"" + name + "\" not found in loaded extlibs.");

    parsed_args.erase(parsed_args.begin());
    plugin_device_factories.push_back(std::make_pair(it->second, parsed_args));
  };

  option_parser_t parser;
  parser.help(&suggest_help);
  parser.option('h', "help", 0, [&](const char UNUSED *s){help(0);});
  parser.option('d', 0, 0, [&](const char UNUSED *s){debug = true;});
  parser.option('g', 0, 0, [&](const char UNUSED *s){histogram = true;});
  parser.option('l', 0, 0, [&](const char UNUSED *s){log = true;});
#ifdef HAVE_BOOST_ASIO
  parser.option('s', 0, 0, [&](const char UNUSED *s){socket = true;});
#endif
  parser.option('p', 0, 1, [&](const char* s){nprocs = atoul_nonzero_safe(s);});
  parser.option('m', 0, 1, [&](const char* s){cfg.mem_layout = parse_mem_layout(s);});
  parser.option(0, "halted", 0, [&](const char UNUSED *s){halted = true;});
  parser.option(0, "rbb-port", 1, [&](const char* s){use_rbb = true; rbb_port = atoul_safe(s);});
  parser.option(0, "pc", 1, [&](const char* s){cfg.start_pc = strtoull(s, 0, 0);});
  parser.option(0, "hartids", 1, [&](const char* s){
    cfg.hartids = parse_hartids(s);
    cfg.explicit_hartids = true;
  });
  parser.option(0, "ic", 1, [&](const char* s){ic.reset(new icache_sim_t(s));});
  parser.option(0, "dc", 1, [&](const char* s){dc.reset(new dcache_sim_t(s));});
  parser.option(0, "l2", 1, [&](const char* s){l2.reset(cache_sim_t::construct(s, "L2$"));});
  parser.option(0, "big-endian", 0, [&](const char UNUSED *s){cfg.endianness = endianness_big;});
  parser.option(0, "misaligned", 0, [&](const char UNUSED *s){cfg.misaligned = true;});
  parser.option(0, "no-time-csr", 0, [&](const char UNUSED *s){cfg.time_csr = false;});
  parser.option(0, "no-asid", 0, [&](const char UNUSED *s){cfg.asid = false;});
  parser.option(0, "log-cache-miss", 0, [&](const char UNUSED *s){log_cache = true;});
  parser.option(0, "isa", 1, [&](const char* s){cfg.isa = s;});
  parser.option(0, "pmpregions", 1, [&](const char* s){cfg.pmpregions = atoul_safe(s);});
  parser.option(0, "pmpgranularity", 1, [&](const char* s){cfg.pmpgranularity = atoul_safe(s);});
  parser.option(0, "priv", 1, [&](const char* s){cfg.priv = s;});
  parser.option(0, "device", 1, device_parser);
  parser.option(0, "extension", 1, [&](const char* s){extensions.push_back(find_extension(s));});
  parser.option(0, "dump-dts", 0, [&](const char UNUSED *s){dump_dts = true;});
  parser.option(0, "disable-dtb", 0, [&](const char UNUSED *s){dtb_enabled = false;});
  parser.option(0, "dtb", 1, [&](const char *s){dtb_file = s;});
  parser.option(0, "kernel", 1, [&](const char* s){kernel = s;});
  parser.option(0, "initrd", 1, [&](const char* s){initrd = s;});
  parser.option(0, "bootargs", 1, [&](const char* s){cfg.bootargs = s;});
  parser.option(0, "real-time-clint", 0, [&](const char UNUSED *s){cfg.real_time_clint = true;});
  parser.option(0, "insns-per-rtc-tick", 1, [&](const char *s){
    cfg.insns_per_rtc_tick = atoul_nonzero_safe(s);
  });
  parser.option(0, "no-time-csr", 0, [&](const char UNUSED *s){cfg.time_csr = false;});
  parser.option(0, "triggers", 1, [&](const char *s){cfg.trigger_count = atoul_safe(s);});
  parser.option(0, "extlib", 1, [&](const char *s){
    void *lib = dlopen(s, RTLD_NOW | RTLD_GLOBAL);
    if (lib == NULL) {
      fprintf(stderr, "Unable to load extlib '%s': %s\n", s, dlerror());
      exit(-1);
    }
  });
  parser.option(0, "dm-progsize", 1,
      [&](const char* s){dm_config.progbufsize = atoul_safe(s);});
  parser.option(0, "dm-no-impebreak", 0,
      [&](const char UNUSED *s){dm_config.support_impebreak = false;});
  parser.option(0, "dm-sba", 1,
      [&](const char* s){dm_config.max_sba_data_width = atoul_safe(s);});
  parser.option(0, "dm-auth", 0,
      [&](const char UNUSED *s){dm_config.require_authentication = true;});
  parser.option(0, "dmi-rti", 1,
      [&](const char* s){dmi_rti = atoul_safe(s);});
  parser.option(0, "dm-abstract-rti", 1,
      [&](const char* s){dm_config.abstract_rti = atoul_safe(s);});
  parser.option(0, "dm-no-hasel", 0,
      [&](const char UNUSED *s){dm_config.support_hasel = false;});
  parser.option(0, "dm-no-abstract-csr", 0,
      [&](const char UNUSED *s){dm_config.support_abstract_csr_access = false;});
  parser.option(0, "dm-no-abstract-fpr", 0,
      [&](const char UNUSED *s){dm_config.support_abstract_fpr_access = false;});
  parser.option(0, "dm-no-halt-groups", 0,
      [&](const char UNUSED *s){dm_config.support_haltgroups = false;});
  parser.option(0, "log-commits", 0,
                [&](const char UNUSED *s){log_commits = true;});
  parser.option(0, "log", 1,
                [&](const char* s){log_path = s;});
  FILE *cmd_file = NULL;
  parser.option(0, "debug-cmd", 1, [&](const char* s){
     if ((cmd_file = fopen(s, "r"))==NULL) {
        fprintf(stderr, "Unable to open command file '%s'\n", s);
        exit(-1);
     }
  });
  parser.option(0, "blocksz", 1, [&](const char* s){
    blocksz = strtoull(s, 0, 0);
    const unsigned min_blocksz = 16;
    const unsigned max_blocksz = PGSIZE;
    if (blocksz < min_blocksz || blocksz > max_blocksz || ((blocksz & (blocksz - 1))) != 0) {
      fprintf(stderr, "--blocksz must be a power of 2 between %u and %u\n",
        min_blocksz, max_blocksz);
      exit(-1);
    }
    cfg.cache_blocksz = blocksz;
  });
  parser.option(0, "instructions", 1, [&](const char* s){
    instructions = strtoull(s, 0, 0);
  });
  parser.option(0, "branch-predictor", 1,
                [&](const char* s){branch_predictor_names.push_back(s);});
  parser.option(0, "branch-predictor-list", 1,
                [&](const char* s){branch_predictor_list = s;});
  parser.option(0, "branch-predictor-roi", 0,
                [&](const char UNUSED *s){bp_opts.roi_only = true;});
  parser.option(0, "branch-predictor-roi-all-modes", 0,
                [&](const char UNUSED *s){bp_opts.roi_only = true; bp_opts.roi_all_modes = true;});
  parser.option(0, "branch-predictor-history", 1, [&](const char* s){
    if (!strcmp(s, "packet"))
      bp_opts.packet_history = true;
    else if (!strcmp(s, "branch"))
      bp_opts.packet_history = false;
    else {
      fprintf(stderr, "--branch-predictor-history must be branch or packet\n");
      exit(-1);
    }
  });
  parser.option(0, "branch-predictor-fetch-bytes", 1, [&](const char* s){
    unsigned long n = strtoul(s, 0, 0);
    if (n < 2 || n > 64 || (n & (n - 1))) {
      fprintf(stderr, "--branch-predictor-fetch-bytes must be a power of 2 from 2 to 64\n");
      exit(-1);
    }
    bp_opts.fetch_bytes = n;
  });
  parser.option(0, "branch-predictor-slot-predicts", 0,
                [&](const char UNUSED *s){bp_opts.slot_predicts = true;});
  parser.option(0, "branch-predictor-update-lag", 1, [&](const char* s){
    char* end;
    bp_opts.update_lag = strtoul(s, &end, 0);
    bp_opts.update_lag_insns = *end == 'i';
    if (*end && strcmp(end, "i")) {
      fprintf(stderr, "--branch-predictor-update-lag must be <n> (branches) or <n>i (instructions)\n");
      exit(-1);
    }
  });
  parser.option(0, "branch-predictor-history-bits", 1, [&](const char* s){
    unsigned long n = strtoul(s, 0, 0);
    if (n < 1 || n > 64) {
      fprintf(stderr, "--branch-predictor-history-bits must be 1 to 64\n");
      exit(-1);
    }
    bp_opts.history_bits = n;
  });
  parser.option(0, "branch-predictor-boom", 0, [&](const char UNUSED *s){
    bp_opts.packet_history = true;
    bp_opts.slot_predicts = true;
    bp_opts.update_lag = 2;
  });
  parser.option(0, "branch-predictor-windows", 1, [&](const char* s){
    bp_opts.windowed = true;
    bp_opts.windows.clear();
    if (!strcmp(s, "count"))
      return;
    auto bad = [&](){
      fprintf(stderr, "--branch-predictor-windows: expected <warm>:<measure>@<start>[,<start>...] "
              "with increasing, non-overlapping windows, or 'count'; got '%s'\n", s);
      exit(-1);
    };
    auto num = [&](const char*& p) -> uint64_t {
      char* end;
      uint64_t v = strtoull(p, &end, 10);
      if (end == p) bad();
      if (*end == 'k') { v *= 1000ull; end++; }
      else if (*end == 'M') { v *= 1000000ull; end++; }
      else if (*end == 'G') { v *= 1000000000ull; end++; }
      p = end;
      return v;
    };
    const char* p = s;
    uint64_t warm = num(p);
    if (*p++ != ':') bad();
    uint64_t measure = num(p);
    if (*p++ != '@' || measure == 0) bad();
    while (true) {
      uint64_t start = num(p);
      if (!bp_opts.windows.empty()) {
        const bp_window_t& w = bp_opts.windows.back();
        if (start < w.start + w.warm + w.measure) bad();
      }
      bp_opts.windows.push_back({start, warm, measure});
      if (*p == 0) break;
      if (*p++ != ',') bad();
    }
  });
  parser.option(0, "branch-predictor-digest-delay", 1,
                [&](const char* s){bp_opts.digest_delay = strtoul(s, 0, 0);});
  parser.option(0, "branch-predictor-digest-stale", 1,
                [&](const char* s){bp_opts.digest_stale = strtoul(s, 0, 0);});
  parser.option(0, "branch-predictor-cbp-delays", 1, [&](const char* s){
    std::string all(s);
    size_t pos = 0;
    while (pos < all.size()) {
      size_t comma = all.find(',', pos);
      std::string item = all.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
      size_t eq = item.find('=');
      unsigned* f = nullptr;
      std::string k = eq == std::string::npos ? item : item.substr(0, eq);
      bp_cbp_delays_t& d = bp_opts.cbp;
      if (k == "decode") f = &d.decode;
      else if (k == "agen") f = &d.agen;
      else if (k == "alu") f = &d.alu;
      else if (k == "branch") f = &d.branch;
      else if (k == "load") f = &d.load;
      else if (k == "fp") f = &d.fp;
      else if (k == "commit") f = &d.commit;
      if (!f || eq == std::string::npos) {
        fprintf(stderr, "--branch-predictor-cbp-delays: expected <stage>=<n>, stages decode, agen, alu, branch, load, fp, commit\n");
        exit(-1);
      }
      *f = strtoul(item.c_str() + eq + 1, 0, 0);
      if (comma == std::string::npos) break;
      pos = comma + 1;
    }
  });
  parser.option(0, "branch-predictor-cbp-oracle-spec", 0,
                [&](const char UNUSED *s){bp_opts.cbp_oracle_spec = true;});
  parser.option(0, "branch-predictor-exit-after-windows", 0,
                [&](const char UNUSED *s){bp_opts.exit_after_windows = true;});
  parser.option(0, "checkpoint", 1, [&](const char* s){
    const char* at = strchr(s, '@');
    if (!at || at == s) {
      fprintf(stderr, "--checkpoint: expected <dir>@<pos>[,<pos>...]\n");
      exit(-1);
    }
    checkpoint_dir.assign(s, at - s);
    bp_opts.checkpoints.clear();
    for (const char* p = at + 1; *p; ) {
      char* end;
      uint64_t v = strtoull(p, &end, 10);
      if (end == p) { fprintf(stderr, "--checkpoint: bad position in '%s'\n", s); exit(-1); }
      if (*end == 'k') { v *= 1000ull; end++; }
      else if (*end == 'M') { v *= 1000000ull; end++; }
      else if (*end == 'G') { v *= 1000000000ull; end++; }
      if (!bp_opts.checkpoints.empty() && v <= bp_opts.checkpoints.back()) {
        fprintf(stderr, "--checkpoint: positions must increase\n");
        exit(-1);
      }
      bp_opts.checkpoints.push_back(v);
      p = *end == ',' ? end + 1 : end;
      if (*end && *end != ',') { fprintf(stderr, "--checkpoint: bad position in '%s'\n", s); exit(-1); }
    }
  });
  parser.option(0, "restore", 1, [&](const char* s){restore_dir = s;});
  parser.option(0, "bbv", 1, [&](const char* s){
    const char* at = strrchr(s, '@');
    char* end = nullptr;
    uint64_t v = at ? strtoull(at + 1, &end, 10) : 0;
    if (at && *end == 'k') { v *= 1000ull; end++; }
    else if (at && *end == 'M') { v *= 1000000ull; end++; }
    else if (at && *end == 'G') { v *= 1000000000ull; end++; }
    if (!at || at == s || end == at + 1 || *end || !v) {
      fprintf(stderr, "--bbv: expected <file>@<interval>, got '%s'\n", s);
      exit(-1);
    }
    bp_opts.bbv_path.assign(s, at - s);
    bp_opts.bbv_interval = v;
  });
  parser.option(0, "branch-predictor-progress", 1, [&](const char* s){
    char* end;
    uint64_t v = strtoull(s, &end, 10);
    if (*end == 'k') v *= 1000ull;
    else if (*end == 'M') v *= 1000000ull;
    else if (*end == 'G') v *= 1000000000ull;
    else if (*end) { fprintf(stderr, "--branch-predictor-progress: bad count '%s'\n", s); exit(-1); }
    bp_opts.progress = v;
  });
  parser.option(0, "branch-predictor-report-sites", 1,
                [&](const char* s){bp_opts.report_sites = strtoul(s, 0, 0);});
  parser.option(0, "branch-predictor-report-snapshots", 1,
                [&](const char* s){bp_opts.report_snapshots = strtoul(s, 0, 0);});
  parser.option(0, "branch-predictor-report-depth", 1,
                [&](const char* s){bp_opts.report_depth = strtoul(s, 0, 0);});

  auto argv1 = parser.parse(argv);
  std::vector<std::string> htif_args(argv1, (const char*const*)argv + argc);

  if (!*argv1)
    help();

  // Resolve after parsing so --extlib may come before or after --branch-predictor.
  // Names from a list file are also looked up in the build/ directory next
  // to it, where bpred/Makefile puts lib<name>.so.
  std::vector<std::pair<std::string, std::string>> branch_predictor_requests;
  for (auto& name : branch_predictor_names)
    branch_predictor_requests.push_back({name, ""});
  if (branch_predictor_list) {
    std::string list_path(branch_predictor_list);
    size_t slash = list_path.rfind('/');
    std::string build_dir =
        (slash == std::string::npos ? std::string(".") : list_path.substr(0, slash)) + "/build";
    for (auto& name : read_branch_predictor_list(branch_predictor_list))
      branch_predictor_requests.push_back({name, build_dir});
  }
  if (branch_predictor_requests.size() > MAX_BRANCH_PREDICTORS) {
    fprintf(stderr, "Too many branch predictors (%zu); at most %d are supported\n",
            branch_predictor_requests.size(), MAX_BRANCH_PREDICTORS);
    exit(-1);
  }
  std::vector<branch_predictor_factory_t> branch_predictor_factories;
  for (size_t i = 0; i < branch_predictor_requests.size(); i++) {
    const auto& req = branch_predictor_requests[i];
    // A predictor written against the C interface keeps its state in
    // globals, so a second instance of it would share (and corrupt) the
    // first one's tables.
    for (size_t j = 0; j < i; j++) {
      if (branch_predictor_requests[j].first == req.first) {
        fprintf(stderr, "Branch predictor '%s' is listed more than once\n",
                req.first.c_str());
        exit(-1);
      }
    }
    branch_predictor_factories.push_back(find_branch_predictor(
        req.first.c_str(), req.second.empty() ? nullptr : req.second.c_str()));
  }

  std::vector<std::pair<reg_t, abstract_mem_t*>> mems =
      make_mems(cfg.mem_layout);

  if (kernel && check_file_exists(kernel)) {
    const char *isa = cfg.isa;
    kernel_size = get_file_size(kernel);
    if (isa[2] == '6' && isa[3] == '4')
      kernel_offset = 0x200000;
    else
      kernel_offset = 0x400000;
    for (auto& m : mems) {
      if (kernel_size && (kernel_offset + kernel_size) < m.second->size()) {
         read_file_bytes(kernel, 0, m.second, kernel_offset, kernel_size);
         break;
      }
    }
  }

  if (initrd && check_file_exists(initrd)) {
    size_t initrd_size = get_file_size(initrd);
    for (auto& m : mems) {
      if (initrd_size && (initrd_size + 0x1000) < m.second->size()) {
         reg_t initrd_end = m.first + m.second->size() - 0x1000;
         reg_t initrd_start = initrd_end - initrd_size;
         cfg.initrd_bounds = std::make_pair(initrd_start, initrd_end);
         read_file_bytes(initrd, 0, m.second, initrd_start - m.first, initrd_size);
         break;
      }
    }
  }

  if (cfg.explicit_hartids) {
    if (nprocs.overridden() && (nprocs() != cfg.nprocs())) {
      std::cerr << "Number of specified hartids ("
                << cfg.nprocs()
                << ") doesn't match specified number of processors ("
                << nprocs() << ").\n";
      exit(1);
    }
  } else {
    // Set default set of hartids based on nprocs, but don't set the
    // explicit_hartids flag (which means that downstream code can know that
    // we've only set the number of harts, not explicitly chosen their IDs).
    std::vector<size_t> default_hartids;
    default_hartids.reserve(nprocs());
    for (size_t i = 0; i < nprocs(); ++i) {
      default_hartids.push_back(i);
    }
    cfg.hartids = default_hartids;
  }

  sim_t s(&cfg, halted,
      mems, plugin_device_factories, htif_args, dm_config, log_path, dtb_enabled, dtb_file,
      socket,
      cmd_file,
      instructions);
  std::unique_ptr<remote_bitbang_t> remote_bitbang((remote_bitbang_t *) NULL);
  std::unique_ptr<jtag_dtm_t> jtag_dtm(
      new jtag_dtm_t(&s.debug_module, dmi_rti));
  if (use_rbb) {
    remote_bitbang.reset(new remote_bitbang_t(rbb_port, &(*jtag_dtm)));
    s.set_remote_bitbang(&(*remote_bitbang));
  }

  if (dump_dts) {
    printf("%s", s.get_dts());
    return 0;
  }

  if (ic && l2) ic->set_miss_handler(&*l2);
  if (dc && l2) dc->set_miss_handler(&*l2);
  if (ic) ic->set_log(log_cache);
  if (dc) dc->set_log(log_cache);
  for (size_t i = 0; i < cfg.nprocs(); i++)
  {
    if (ic) s.get_core(i)->get_mmu()->register_memtracer(&*ic);
    if (dc) s.get_core(i)->get_mmu()->register_memtracer(&*dc);
    for (auto e : extensions)
      s.get_core(i)->register_extension(e());
  }

  s.set_debug(debug);
  s.configure_log(log, log_commits);
  s.set_histogram(histogram);
  if ((!checkpoint_dir.empty() || !restore_dir.empty()) && branch_predictor_factories.empty()) {
    fprintf(stderr, "--checkpoint/--restore need a branch predictor (it counts the instructions)\n");
    exit(-1);
  }
  s.set_branch_predictors(branch_predictor_factories, bp_opts);
  s.set_checkpoint_dir(checkpoint_dir);
  s.set_restore_dir(restore_dir);

  auto return_code = s.run();
  s.print_branch_predictor_stats();

  for (auto& mem : mems)
    delete mem.second;

  return return_code;
}
