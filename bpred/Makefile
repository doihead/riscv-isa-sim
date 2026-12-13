# Builds each C branch predictor in preds/ as its own shared library,
# separately from spike's configure/make build:
#
#   preds/<name>_predictor.c or .cc  ->  $(BUILD_DIR)/lib<name>.so
#
# Each library contains the predictor and a copy of c_bp_wrapper.cc compiled
# with -DBPRED_NAME=<name>, which registers it with spike.  <name> must be a
# valid C identifier.  Run it with
#
#   LD_LIBRARY_PATH=$(BUILD_DIR) spike --branch-predictor=<name> ...
#
# or load it by path with --extlib=$(BUILD_DIR)/lib<name>.so.
#
# Variables:
#   SPIKE_INC  directory containing branch_predictor.h (default: ../riscv;
#              for an installed spike use $(prefix)/include/riscv)
#   BUILD_DIR  output directory (default: ./build)
#   PREDS_DIR  directory holding the predictor sources (default: ./preds)

HERE := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))

SPIKE_INC ?= $(HERE)/../riscv
BUILD_DIR ?= $(HERE)/build
PREDS_DIR ?= $(HERE)/preds

CFLAGS   ?= -O2 -g -Wall
CXXFLAGS ?= -O2 -g -Wall

# Hidden visibility keeps the predictor's globals and its fixed C function
# names private to its library, so libraries loaded together cannot clash.
PRED_FLAGS := -fPIC -fvisibility=hidden -I$(HERE)
WRAP_FLAGS := -fPIC -I$(SPIKE_INC)

C_SRCS  := $(wildcard $(PREDS_DIR)/*_predictor.c)
CC_SRCS := $(wildcard $(PREDS_DIR)/*_predictor.cc)
NAMES   := $(sort $(patsubst %_predictor.c,%,$(notdir $(C_SRCS))) \
                  $(patsubst %_predictor.cc,%,$(notdir $(CC_SRCS))))
LIBS    := $(patsubst %,$(BUILD_DIR)/lib%.so,$(NAMES))

# CBP2025 predictors: each directory cbp/<name>/ holds a submission for the
# CBP2025 simulator (its cond_branch_predictor_interface.cc and other .cc/.h
# files, unchanged but for a notify_squash hook, see cbp_wrapper.cc); an
# optional cbp/<name>/cxxflags adds compiler flags
# (e.g. -O3 -DUSE_LOG_RBIAS).  cbp_wrapper.cc adapts it to spike, and
# cbp_compat/ supplies the simulator's lib/sim_common_structs.h.
CBP_DIR   ?= $(HERE)/cbp
CBP_NAMES := $(sort $(notdir $(patsubst %/,%,$(wildcard $(CBP_DIR)/*/))))
CBP_LIBS  := $(patsubst %,$(BUILD_DIR)/lib%.so,$(CBP_NAMES))

all: $(LIBS) $(CBP_LIBS)

# A predictor with preds/<name>_digest.c takes register-file digests
# (bpred_digest.h): its library also holds the digest functions, and the
# wrapper is built with -DBPRED_RD.
.SECONDEXPANSION:
# A target whose recipe fails is discarded (the digest purity check below).
.DELETE_ON_ERROR:

# register_branch_predictor is left undefined: it is resolved from spike when
# the library is loaded.
$(BUILD_DIR)/lib%.so: $(BUILD_DIR)/%_predictor.o $(BUILD_DIR)/c_bp_wrapper.%.o \
                      $$(if $$(wildcard $(PREDS_DIR)/$$*_digest.c),$(BUILD_DIR)/$$*_digest.o)
	$(CXX) -shared $(LDFLAGS) -o $@ $^

# The digest functions must be pure: no global or static state (which could
# hand register values to the predictor) and no calls, except the compiler's
# bit-counting helpers.
$(BUILD_DIR)/%_digest.o: $(PREDS_DIR)/%_digest.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(PRED_FLAGS) -MMD -MP -c $< -o $@
	@bad=$$(nm $@ | awk '$$2 ~ /^[bBdDgGsSvV]$$/ {print "  state: " $$3} \
	    $$1 == "U" && $$2 !~ /^__(popcount|clz|ctz|parity|ffs)[sdt]i2$$/ {print "  call: " $$2}'); \
	if [ -n "$$bad" ]; then echo "$<: digest code must be pure (no global/static state, no calls):"; \
	  echo "$$bad"; exit 1; fi

$(BUILD_DIR)/%_predictor.o: $(PREDS_DIR)/%_predictor.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(PRED_FLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%_predictor.o: $(PREDS_DIR)/%_predictor.cc | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(PRED_FLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/c_bp_wrapper.%.o: $(HERE)/c_bp_wrapper.cc $$(wildcard $(PREDS_DIR)/$$*_digest.c) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(WRAP_FLAGS) -DBPRED_NAME=$* \
	  $(if $(wildcard $(PREDS_DIR)/$*_digest.c),-DBPRED_RD) -MMD -MP -c $< -o $@

$(CBP_LIBS): $(BUILD_DIR)/lib%.so: $$(wildcard $(CBP_DIR)/$$*/*.cc $(CBP_DIR)/$$*/*.h $(CBP_DIR)/$$*/cxxflags) \
                                     $(HERE)/cbp_wrapper.cc $(SPIKE_INC)/branch_predictor.h | $(BUILD_DIR)
	$(CXX) -std=c++17 $(CXXFLAGS) -fPIC -fvisibility=hidden $(shell cat $(CBP_DIR)/$*/cxxflags 2>/dev/null) \
	  -I$(CBP_DIR)/$* -I$(HERE)/cbp_compat -I$(SPIKE_INC) -DBPRED_NAME=$* -shared -o $@ \
	  $(wildcard $(CBP_DIR)/$*/*.cc) $(HERE)/cbp_wrapper.cc

$(BUILD_DIR):
	mkdir -p $@

# Remove only what this Makefile produces, in case BUILD_DIR is shared.
clean:
	rm -f $(LIBS) $(CBP_LIBS) $(BUILD_DIR)/*_predictor.o $(BUILD_DIR)/*_predictor.d \
	      $(BUILD_DIR)/c_bp_wrapper.*.o $(BUILD_DIR)/c_bp_wrapper.*.d

# Keep the objects, which make would otherwise delete as intermediates.
.SECONDARY:

.PHONY: all clean

# The empty rule stops make from trying to rebuild the dependency files with
# its built-in rules (which would match the wrapper rule above).
DEPS := $(wildcard $(BUILD_DIR)/*.d)
$(DEPS): ;
-include $(DEPS)
