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
