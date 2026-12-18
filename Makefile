build:
	gcc process_generator.c -o process_generator.out
	gcc clk.c -o clk.out
	gcc scheduler.c memory.c mem_contiguous.c mem_buddy.c mem_bonus.c mem_swap.c -o scheduler.out -lm
	gcc process.c -o process.out
	gcc test_generator.c -o test_generator.out
	gcc test_memory.c memory.c mem_contiguous.c mem_buddy.c mem_bonus.c mem_swap.c -o test_memory.out

clean:
	rm -f *.out scheduler.log scheduler.perf memory.log bonus.log bonus.perf memory_stats.csv

all: clean build

run:
	./process_generator.out

test-sjf: build
	./run_tests.sh sjf

test-rr: build
	./run_tests.sh rr

test-hpf: build
	./run_tests.sh hpf

test-bonus: build
	./run_tests.sh bonus

test-memory: build
	./run_tests.sh memory

test-phase2: build
	./run_tests.sh phase2

test-bonus-mem: build
	./run_tests.sh bonus-mem

test-all: build
	./run_tests.sh all
