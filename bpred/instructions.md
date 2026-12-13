1. Write the predictor as bpred/preds/<name>_predictor.c or bpred/preds/<name>_predictor.cc, using the same three functions as the original bimodal:
void initialize_branch_predictor(void);
void predict_branch(unsigned long long ip, unsigned long long hist, unsigned char *pred);
void update_branch(unsigned long long ip, unsigned long long hist, unsigned char taken);
In a .cc file, mark each one extern "C", as bimodal_predictor.cc does. <name> must be a valid C identifier, for example preds/gshare_predictor.c gives the predictor name gshare.

2. Build it
make -C bpred          # builds bpred/build/lib<name>.so; only new or changed files recompile

3. Run it
LD_LIBRARY_PATH=bpred/build:build build/spike --isa=rv32imac --branch-predictor=<name> prog.riscv
# or by path:
build/spike --isa=rv32imac --extlib=bpred/build/lib<name>.so --branch-predictor=<name> prog.riscv
The sodor benchmarks here are RV32, hence --isa=rv32imac. When spike exits it prints a line like this:
branch predictor 'gshare': core   0: 63211 branches, 9876 mispredicted, accuracy 84.3761%

4. Iterate: edit the file, rerun make -C bpred, and rerun spike.
5. Compare several predictors in one run
List the predictor names, one per line, in a file (see bpred/predictors.list; '#' starts a comment) and pass it with --branch-predictor-list. Names are loaded from build/lib<name>.so next to the list file, so no LD_LIBRARY_PATH is needed:
build/spike --isa=rv32imac --branch-predictor-list=bpred/predictors.list prog.riscv
--branch-predictor=<name> may also be given several times, alone or together with a list. All predictors see the same branches and the same global history, and at exit spike prints one line per predictor per core, grouped by predictor in the order they were given (--branch-predictor flags first, then the list file), then by core. At most 32 predictors can be used at once, and each name may be listed only once (a C predictor keeps its state in globals, so a second copy would share its tables).

6. Count only the benchmark
Add --branch-predictor-roi to make the predictors see only user-mode branches between the FireSim start and end triggers. Boot, the kernel (including syscalls and interrupts during the run) and everything outside the triggers are skipped, and the global history only contains those branches. In the guest, run firesim-start-trigger right before the code to measure and firesim-end-trigger right after it (br-base ships both in /usr/bin); they execute addi x0,x1,0 and addi x0,x2,0. Without this flag every branch counts, as before. The trigger state is kept per hart, so use one hart (-p1) when the measured program could otherwise move between harts.
--branch-predictor-roi-all-modes counts every instruction between the triggers instead, in U, S and M mode (the kernel's work for the benchmark, interrupts, OpenSBI, other processes), as minstret would; boot is still skipped. Use it with one hart.

7. Drive the predictors the way BOOM does
By default every conditional branch adds one bit to the 32-bit global history, and each branch is predicted and then updated at once. BOOM's frontend (CS152 SwBranchPredictorBank) differs, and its accuracy differs with it:
--branch-predictor-history=packet     the history shifts at most one bit per fetch packet: 1 if the packet ends in a taken conditional branch, else 0 if it holds a not-taken one. Every branch in a packet is predicted and updated with the history from the start of its packet.
--branch-predictor-fetch-bytes=<n>    fetch packet size (default 8, BOOM fetchWidth=4).
--branch-predictor-slot-predicts      predict_branch() is called once for every halfword slot of a packet, with the packet's history, also for slots that hold no branch; a branch uses its slot's prediction. A predictor that changes state in predict_branch() is penalized as it would be in RTL.
--branch-predictor-update-lag=<n>     updates are applied <n> branches late, at the start of a later packet, since younger branches are predicted before older ones commit.
--branch-predictor-boom               all of the above with the calibrated defaults: packet history, slot predicts, update lag 2.
Without these flags the results are as before. With --branch-predictor-boom the results match bp-chia's replay_hw.cc exactly on the same branch stream (checked on the 7 CS152 lab 3 benchmarks, for a bimodal and a TAGE-SC predictor, per site).

8. Report
After each predictor's accuracy line, spike prints machine-readable lines (to stderr; FireMarshal puts them in runOutput/<launch>/<job>/uartlog):
bpred-config  history=packet fetch_bytes=8 update_lag=2 slot_predicts=1 roi=1 predictors=N     (once)
bpred-summary name=P core=C insns=I branches=B mispredicted=M mpki=X accuracy=A
bpred-site    name=P core=C rank=R pc=0x.. count=N taken=T mispredicted=M                      (its worst sites)
bpred-snap    name=P core=C k=K pc=0x.. branch=I lhist=TNT.. trace=pc:T,pc:N!,..               (sampled mispredictions)
insns counts the instructions that were in the ROI (all, without --branch-predictor-roi), so mpki is per kilo-instruction of the benchmark. A snapshot is one of the predictor's mispredictions, sampled uniformly over the run (so most come from its worst sites): lhist is that site's own previous outcomes, oldest first; trace is the branches before it, oldest first, ending with the mispredicted branch, each pc:T|N with ! where this predictor mispredicted. The report is bounded: --branch-predictor-report-sites=<n> (default 32), --branch-predictor-report-snapshots=<n> (default 8) and --branch-predictor-report-depth=<n> branches per snapshot (default 32) per predictor; 0 turns a part off.

9. Sample instead of measuring the whole run
--branch-predictor-windows=<warm>:<measure>@<start>[,<start>...]   (k/M/G suffixes allowed, e.g. 20M:50M@1G,4G,7G)
Positions count the instructions the predictors would see (with --branch-predictor-roi, user-mode instructions inside the ROI). At each <start> the predictors are warmed for <warm> instructions (predicted and updated, nothing counted), then measured for <measure> instructions. Between windows no predictor is called, but the global history and fetch packets are still tracked, and predictor tables keep their state from one window to the next. After the last window spike returns to its fast path. bpred-summary then reports insns/branches for the measured instructions only, roi_insns/roi_branches up to the end of the last window, and windows=<done>/<total> (a window cut short by the end of the run counts as done).
--branch-predictor-windows=count calls no predictor and only counts: roi_insns and roi_branches are then the whole ROI. Use it once per workload to place the windows. In FireMarshal, a job may set its own "spike-args" (it replaces the workload's), so each benchmark can get windows placed by its own length.

10. Follow a long run
--branch-predictor-progress=<n> (k/M/G suffixes allowed) prints a line to stderr every <n> counted instructions, so a run's length and speed can be followed in its log before it finishes:
bpred-progress roi_insns=I roi_branches=B phase=skip|warm|measure|done window=k/K elapsed_s=S mips=M
mips is the counted-instruction rate since the previous line. With windows, the lines stop after the last window, when spike returns to its fast path; in count mode they continue to the end.

11. Checkpoints
--checkpoint=<dir>@<pos>[,<pos>...] saves the whole simulated system to <dir>/ckpt0, ckpt1, ... when hart 0's counted instructions reach each <pos> (k/M/G suffixes), then stops after the last one. It needs a branch predictor to count (e.g. --branch-predictor-windows=count with --branch-predictor-roi). A checkpoint is taken at the start of the next round of hart slices (at most one 5000-instruction slice per hart later); the bpred-checkpoint line and the checkpoint record the exact position.
--restore=<dir> starts from such a checkpoint instead of booting; run it with the same binary, --isa, -p, -m and devices. Pass windows by absolute position (the checkpoint's position or later) and --branch-predictor-exit-after-windows to stop after the last window, e.g.
  spike ... --branch-predictor-windows=20M:50M@<ckpt pos> --branch-predictor-exit-after-windows --restore=<dir>/ckpt3 <bin>
A checkpoint is <dir>/ckptK/state.txt (every hart's registers and CSRs, the predictor model's position, history and fetch packet, the CLINT, PLIC, NS16550 UARTs, SiFive UARTs (sifive,uart0 in the device tree: txctrl, rxctrl, div and ie; received characters still waiting are not saved, and a warning says so) and the CLINT tick remainder) plus mem<i>.bin.zst (non-zero pages; gzip if zstd is not on PATH). Predictor tables are not saved: windows warm them up. Block devices are not saved, so use disk-less images (FireMarshal's -bin-nodisk).
A restored run continues exactly as the original would have: on the lab benchmarks (bare metal) and on a SPEC xz Linux run with 4 harts, a window measured after --restore gives the same report, line for line and for every hart, as the same window in an uninterrupted run.
Also checked with one hart, --branch-predictor-roi-all-modes, the SiFive UART and --insns-per-rtc-tick=1000 on SPEC gcc (test input): the restored window matches line for line, and a restored run reaches the same end (instruction count and power-down time).
Debugging: SPIKE_CHECKPOINT_RESAVE=<dir> saves again right after restoring (the two state.txt must be identical); SPIKE_CHECKPOINT_DEBUG=1 prints the HTIF tohost/fromhost words after restoring.

12. Register-file digests (RUNLTS-style)
A predictor may also see digests of integer register values. It is two files in preds/:
  <name>_digest.c     unsigned digest_bits(void);                      bits per digest, 1..16
                      unsigned long long digest_registers(void);       bit r = digest x_r (r = 1..31)
                      unsigned digest_value(unsigned long long value, unsigned reg);
  <name>_predictor.c  initialize_branch_predictor, predict_branch_rd(ip, hist, const reg_digests_t *rd, pred),
                      update_branch_rd(ip, hist, const reg_digests_t *rd, taken)
#include "bpred_digest.h" for the declarations and reg_digests_t { valid bit mask; d[64] }. make -C bpred builds such a predictor when <name>_digest.c exists, and rejects the digest object if it has any global or static state or calls anything (except the compiler's bit-counting helpers): it can only compute a digest from the one value it is given, so the predictor never sees a register value. Spike masks every digest to digest_bits() bits; update gets the same digests the prediction saw. bpred/examples/dig_* is a small example (RUNLTS's integer digest: leading/trailing run lengths and the low bits, 12 bits; a perceptron over (branch, register, digest)).
Which digests are valid at a prediction models what a frontend could have: register r's digest is valid if its last producer (counted instruction) is at least --branch-predictor-digest-delay=K instructions older than the branch (default 32), or older than this predictor's last misprediction (everything older than a mispredicted branch has executed when fetch restarts; RUNLTS's main effect), and, unless --branch-predictor-digest-stale=0, at most S instructions old (default 256, as RUNLTS invalidates digests). Only the correct path is simulated, so the post-misprediction rule is slightly optimistic. bpred-summary reports digest_bits = bits per digest x registers digested: the register-file bandwidth the predictor uses. Checkpoints save the producer positions, so restored windows stay exact. Only integer registers are supported for now.

13. Basic block vectors for SimPoint
--bbv=<file>@<n> (k/M/G suffixes) writes one line per <n> counted instructions of hart 0 to <file>, in SimPoint's .bb format: T:<id>:<instructions> :<id>:<instructions> ... A block is a run of counted instructions that ends at a conditional branch, a jump or any other break in sequential flow (a trap, an interrupt), identified by its first pc; ids are numbered in order of first appearance. A block that spans an interval boundary is split between the two intervals, so every line sums to exactly <n>. The last, partial interval is not written; the bpred-bbv line at exit gives the number of intervals, blocks and unwritten instructions. It counts what the predictors count (use --branch-predictor-roi or --branch-predictor-roi-all-modes, and --branch-predictor-windows=count for a profile run), and it is meant for profile runs only.

14. Matching a hardware target (e.g. BOOM in megaboom)
--insns-per-rtc-tick=<n> advances the CLINT's mtime once per <n> instructions per hart (default 100: 10 MHz for a 1 BIPS core). Set the device tree's timebase-frequency to match: megaboom ticks mtime every 1000 cycles (500 kHz at 500 MHz), so --insns-per-rtc-tick=1000 with timebase-frequency = <500000> gives the same timer interrupt rate per instruction at IPC 1.
--no-time-csr removes only the time (and timeh) CSR, keeping cycle and instret, as on cores without one (BOOM): reading time then traps, and OpenSBI emulates it. It needs Zicntr in the ISA.
With --dtb, spike takes each hart's ISA, PMP count and granularity, and MMU type from the device tree's cpu nodes (riscv,isa, riscv,pmpregions, riscv,pmpgranularity, mmu-type), not from --isa or --pmpregions. Keep zicntr in riscv,isa: without it spike has no cycle, time or instret CSRs at all, and Linux panics on its first time read. --triggers=0 removes the debug triggers (BOOM has none).
