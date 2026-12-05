# Builds each C branch predictor in this directory as its own shared library,
# separately from spike's configure/make build:
#
#   <name>_predictor.c or <name>_predictor.cc  ->  $(BUILD_DIR)/lib<name>.so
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

HERE := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))

SPIKE_INC ?= $(HERE)/../riscv
BUILD_DIR ?= $(HERE)/build

CFLAGS   ?= -O2 -g -Wall
CXXFLAGS ?= -O2 -g -Wall

# Hidden visibility keeps the predictor's globals and its fixed C function
# names private to its library, so libraries loaded together cannot clash.
PRED_FLAGS := -fPIC -fvisibility=hidden
WRAP_FLAGS := -fPIC -I$(SPIKE_INC)

C_SRCS  := $(wildcard $(HERE)/*_predictor.c)
CC_SRCS := $(wildcard $(HERE)/*_predictor.cc)
NAMES   := $(sort $(patsubst %_predictor.c,%,$(notdir $(C_SRCS))) \
                  $(patsubst %_predictor.cc,%,$(notdir $(CC_SRCS))))
LIBS    := $(patsubst %,$(BUILD_DIR)/lib%.so,$(NAMES))

all: $(LIBS)

# register_branch_predictor is left undefined: it is resolved from spike when
# the library is loaded.
$(BUILD_DIR)/lib%.so: $(BUILD_DIR)/%_predictor.o $(BUILD_DIR)/c_bp_wrapper.%.o
	$(CXX) -shared $(LDFLAGS) -o $@ $^

$(BUILD_DIR)/%_predictor.o: $(HERE)/%_predictor.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(PRED_FLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%_predictor.o: $(HERE)/%_predictor.cc | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(PRED_FLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/c_bp_wrapper.%.o: $(HERE)/c_bp_wrapper.cc | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(WRAP_FLAGS) -DBPRED_NAME=$* -MMD -MP -c $< -o $@

$(BUILD_DIR):
	mkdir -p $@

# Remove only what this Makefile produces, in case BUILD_DIR is shared.
clean:
	rm -f $(LIBS) $(BUILD_DIR)/*_predictor.o $(BUILD_DIR)/*_predictor.d \
	      $(BUILD_DIR)/c_bp_wrapper.*.o $(BUILD_DIR)/c_bp_wrapper.*.d

# Keep the objects, which make would otherwise delete as intermediates.
.SECONDARY:

.PHONY: all clean

# The empty rule stops make from trying to rebuild the dependency files with
# its built-in rules (which would match the wrapper rule above).
DEPS := $(wildcard $(BUILD_DIR)/*.d)
$(DEPS): ;
-include $(DEPS)
