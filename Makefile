CC = gcc
CFLAGS = -Wall -Wextra -O2 -std=c11
SHARED = shared
INORDER = src/inorder
TRACES = traces

GEN = $(INORDER)/gen_trace
SIM = $(INORDER)/sim_inorder

NUM_INSTR ?= 5000
SEED ?= 42

.PHONY: all build gen run clean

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

clean:
	rm -f $(GEN) $(SIM)
	rm -rf $(TRACES)
