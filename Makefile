CC = gcc
CFLAGS = -Wall -Wextra -O2 -std=c11
SHARED = shared
INORDER = src/inorder
TRACES = traces

GEN = $(INORDER)/gen_trace
SIM = $(INORDER)/sim_inorder

NUM_INSTR ?= 5000
SEED ?= 42

BP = src/branch_predict
GEN_CALLS = $(BP)/gen_trace_calls
GEN_LOOPS = $(BP)/gen_trace_loops
GEN_CORRELATED = $(BP)/gen_trace_correlated
SIM_BP = $(BP)/sim_branch_predict
TEST_PREDICTORS = $(BP)/test_predictors

TOMASULO = src/tomasulo
SIM_TOMASULO = $(TOMASULO)/sim_tomasulo

ROB = src/rob_spec
SIM_ROB = $(ROB)/sim_rob

.PHONY: all build gen run clean build-bp run-bp build-tomasulo run-tomasulo build-rob run-rob compare check plot

all: build

build: $(GEN) $(SIM)

$(GEN): $(INORDER)/gen_trace.c $(SHARED)/latencies.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(GEN) $(INORDER)/gen_trace.c

$(SIM): $(INORDER)/sim_inorder.c $(SHARED)/latencies.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(SIM) $(INORDER)/sim_inorder.c

gen: build
	mkdir -p $(TRACES)
	$(GEN) $(NUM_INSTR) 10 $(TRACES)/trace_dep10.txt $(SEED)
	$(GEN) $(NUM_INSTR) 30 $(TRACES)/trace_dep30.txt $(SEED)
	$(GEN) $(NUM_INSTR) 50 $(TRACES)/trace_dep50.txt $(SEED)
	$(GEN) $(NUM_INSTR) 70 $(TRACES)/trace_dep70.txt $(SEED)
	$(GEN) $(NUM_INSTR) 90 $(TRACES)/trace_dep90.txt $(SEED)

run: gen
	@echo "--- dep_percent=10 ---"
	$(SIM) $(TRACES)/trace_dep10.txt
	@echo "--- dep_percent=30 ---"
	$(SIM) $(TRACES)/trace_dep30.txt
	@echo "--- dep_percent=50 ---"
	$(SIM) $(TRACES)/trace_dep50.txt
	@echo "--- dep_percent=70 ---"
	$(SIM) $(TRACES)/trace_dep70.txt
	@echo "--- dep_percent=90 ---"
	$(SIM) $(TRACES)/trace_dep90.txt

build-bp: $(GEN_CALLS) $(GEN_LOOPS) $(GEN_CORRELATED) $(SIM_BP) $(TEST_PREDICTORS)

$(GEN_CALLS): $(BP)/gen_trace_calls.c $(SHARED)/latencies.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(GEN_CALLS) $(BP)/gen_trace_calls.c

$(GEN_LOOPS): $(BP)/gen_trace_loops.c $(SHARED)/latencies.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(GEN_LOOPS) $(BP)/gen_trace_loops.c

$(GEN_CORRELATED): $(BP)/gen_trace_correlated.c $(SHARED)/latencies.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(GEN_CORRELATED) $(BP)/gen_trace_correlated.c

$(SIM_BP): $(BP)/sim_branch_predict.c $(BP)/predictors.h $(SHARED)/latencies.h $(SHARED)/branch_resolve.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(SIM_BP) $(BP)/sim_branch_predict.c

$(TEST_PREDICTORS): $(BP)/test_predictors.c $(BP)/predictors.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(TEST_PREDICTORS) $(BP)/test_predictors.c

run-bp: build-bp gen
	mkdir -p $(TRACES)
	$(GEN_LOOPS) 200 20 $(TRACES)/trace_loops.txt $(SEED)
	$(GEN_CORRELATED) 200 3 15 $(TRACES)/trace_correlated.txt $(SEED)
	$(GEN_CALLS) 10 10 30 $(TRACES)/trace_calls.txt $(SEED)
	@echo "--- loop-periodic (per-branch pattern; no cross-branch correlation) ---"
	$(SIM_BP) $(TRACES)/trace_loops.txt
	@echo "--- correlated (global-history pattern; the benchmark gshare exists for) ---"
	$(SIM_BP) $(TRACES)/trace_correlated.txt
	@echo "--- call/return (RAS benchmark) ---"
	$(SIM_BP) $(TRACES)/trace_calls.txt
	@echo "--- plain dependency-density traces (for reference; branches unaffected by dep_percent) ---"
	$(SIM_BP) $(TRACES)/trace_dep10.txt
	$(SIM_BP) $(TRACES)/trace_dep90.txt

build-tomasulo: $(SIM_TOMASULO)

$(SIM_TOMASULO): $(TOMASULO)/sim_tomasulo.c $(TOMASULO)/reservation_station.h $(SHARED)/latencies.h $(SHARED)/branch_resolve.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(SIM_TOMASULO) $(TOMASULO)/sim_tomasulo.c

run-tomasulo: build-tomasulo
	$(SIM_TOMASULO) $(TOMASULO)/tomasulo_demo.txt

build-rob: $(SIM_ROB)

$(SIM_ROB): $(ROB)/sim_rob.c $(ROB)/rob.h $(TOMASULO)/reservation_station.h $(BP)/predictors.h $(SHARED)/latencies.h $(SHARED)/branch_resolve.h
	$(CC) $(CFLAGS) -I$(SHARED) -I$(TOMASULO) -I$(BP) -o $(SIM_ROB) $(ROB)/sim_rob.c

run-rob: build-rob
	$(SIM_ROB) $(TOMASULO)/tomasulo_demo.txt

compare: build-tomasulo build-rob build gen
	@echo "--- IPC: sim_inorder vs sim_tomasulo vs sim_rob (default 1-wide config) ---"
	@for d in 10 30 50 70 90; do \
		echo "dep$$d:"; \
		echo -n "  in-order:  "; $(SIM) $(TRACES)/trace_dep$$d.txt | grep '^IPC'; \
		echo -n "  tomasulo:  "; $(SIM_TOMASULO) $(TRACES)/trace_dep$$d.txt | grep '^IPC'; \
		echo -n "  rob:       "; $(SIM_ROB) $(TRACES)/trace_dep$$d.txt | grep '^IPC'; \
	done

plot: build build-tomasulo build-rob gen
	python3 tools/plot_ipc.py

check: build-bp build-tomasulo build-rob gen
	@echo "--- predictor self-check (local/global qualitative behavior) ---"
	$(TEST_PREDICTORS)
	@echo "--- tomasulo demo regression (must match hand-verified golden output) ---"
	$(SIM_TOMASULO) $(TOMASULO)/tomasulo_demo.txt > /tmp/tomasulo_demo.actual
	diff -u $(TOMASULO)/tomasulo_demo.expected /tmp/tomasulo_demo.actual && echo "OK: demo output matches golden file"
	@echo "--- rob demo regression (no branches: must match tomasulo's Issue/ExecSt/ExecCp/WriteB + IPC) ---"
	$(SIM_ROB) $(TOMASULO)/tomasulo_demo.txt
	@echo "--- lsq demo (forwards from the younger of two in-flight stores; load waits on an unknown store address) ---"
	$(SIM_ROB) $(ROB)/lsq_demo.txt 1 1 1 16 1
	@$(SIM_ROB) $(ROB)/lsq_demo.txt 1 1 1 16 0 > /dev/null && echo "OK: lsq demo also correct with disambiguation off"
	@echo "--- rob speculation + memory-ordering check (asserts committed stream == in-order ground truth, and every load's value == architectural memory at commit) ---"
	@for cfg in "1 1 1 4 0" "1 1 1 4 1" "1 1 1 16 1" "2 2 2 32 0" "4 4 4 64 0" "4 4 4 64 1"; do \
		echo "  config $$cfg"; \
		$(SIM_ROB) $(TRACES)/trace_dep50.txt $$cfg > /dev/null || exit 1; \
	done
	@echo "OK: rob commits the non-speculative stream, with correct load values, under every config"

clean:
	rm -f $(GEN) $(SIM) $(GEN_CALLS) $(GEN_LOOPS) $(GEN_CORRELATED) $(SIM_BP) $(TEST_PREDICTORS) $(SIM_TOMASULO) $(SIM_ROB)
	rm -rf $(TRACES)
