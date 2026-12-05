1. Write the predictor as bpred/<name>_predictor.c or bpred/<name>_predictor.cc, using the same three functions as the original bimodal:
void initialize_branch_predictor(void);
void predict_branch(unsigned long long ip, unsigned long long hist, unsigned char *pred);
void update_branch(unsigned long long ip, unsigned long long hist, unsigned char taken);
In a .cc file, mark each one extern "C", as bimodal_predictor.cc does. <name> must be a valid C identifier, for example gshare_predictor.c gives the predictor name gshare.

2. Build it
make -C bpred          # builds bpred/build/lib<name>.so; only new or changed files recompile

3. Run it
LD_LIBRARY_PATH=bpred/build:build build/spike --isa=rv32imac --branch-predictor=<name> prog.riscv
# or by path:
build/spike --isa=rv32imac --extlib=bpred/build/lib<name>.so --branch-predictor=<name> prog.riscv
The sodor benchmarks here are RV32, hence --isa=rv32imac. When spike exits it prints a line like this:
core   0: branch predictor 'gshare': 63211 branches, 9876 mispredicted, accuracy 84.3761%

4. Iterate: edit the file, rerun make -C bpred, and rerun spike.