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
SIM_BP = $(BP)/sim_branch_predict

TOMASULO = src/tomasulo
SIM_TOMASULO = $(TOMASULO)/sim_tomasulo

.PHONY: all build gen run clean build-bp run-bp build-tomasulo run-tomasulo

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

build-bp: $(GEN_CALLS) $(GEN_LOOPS) $(SIM_BP)

$(GEN_CALLS): $(BP)/gen_trace_calls.c $(SHARED)/latencies.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(GEN_CALLS) $(BP)/gen_trace_calls.c

$(GEN_LOOPS): $(BP)/gen_trace_loops.c $(SHARED)/latencies.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(GEN_LOOPS) $(BP)/gen_trace_loops.c

$(SIM_BP): $(BP)/sim_branch_predict.c $(BP)/predictors.h $(SHARED)/latencies.h $(SHARED)/branch_resolve.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(SIM_BP) $(BP)/sim_branch_predict.c

run-bp: build-bp gen
	mkdir -p $(TRACES)
	$(GEN_LOOPS) 200 20 $(TRACES)/trace_loops.txt $(SEED)
	$(GEN_CALLS) 10 10 30 $(TRACES)/trace_calls.txt $(SEED)
	@echo "--- loop-periodic (primary direction-predictor benchmark) ---"
	$(SIM_BP) $(TRACES)/trace_loops.txt
	@echo "--- call/return (RAS benchmark) ---"
	$(SIM_BP) $(TRACES)/trace_calls.txt
	@echo "--- plain dependency-density traces (for reference; branches unaffected by dep_percent) ---"
	$(SIM_BP) $(TRACES)/trace_dep10.txt
	$(SIM_BP) $(TRACES)/trace_dep90.txt

build-tomasulo: $(SIM_TOMASULO)

$(SIM_TOMASULO): $(TOMASULO)/sim_tomasulo.c $(TOMASULO)/reservation_station.h $(SHARED)/latencies.h
	$(CC) $(CFLAGS) -I$(SHARED) -o $(SIM_TOMASULO) $(TOMASULO)/sim_tomasulo.c

run-tomasulo: build-tomasulo
	$(SIM_TOMASULO) $(TOMASULO)/tomasulo_demo.txt

clean:
	rm -f $(GEN) $(SIM) $(GEN_CALLS) $(GEN_LOOPS) $(SIM_BP) $(SIM_TOMASULO)
	rm -rf $(TRACES)
