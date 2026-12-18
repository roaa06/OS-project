## headers.h contains clk functions, it should be included anywhere the clock functions are used.

## To get time call:

getClk();

## You can use Makefile to build and run your project

# To compile your project, use the command:
make

# To run your project, use the command:
make run

# If you added a file to your project add it to the build section in the Makefile

# Always start the line with a tab in Makefile, it is its syntax

## Phase 2 optional words (Round Robin only)

Run the generator with optional words after the two input file names, for example:

```
./process_generator.out processes.txt resources.txt compact
./process_generator.out processes.txt resources.txt compact stats
```

Available optional words (in any order):

- `compact` — enable optimized window compaction (Best, Worst, or Next Fit only)
- `compact_full` — enable baseline full compaction (Best, Worst, or Next Fit only)
- `swap` — enable swapping bonus (cannot be combined with `compact` or `compact_full`)
- `stats` — write `memory_stats.csv` after each second with a memory change

Both compaction and swapping write comparable metrics (including wait-queue time,
average external fragmentation, and CPU/WTA metrics) to `bonus.perf`, and keep
`memory.log` restricted to first allocations and final frees.

Test targets: `make test-memory`, `make test-phase2`, `make test-bonus-mem`, `make test-all`.
Validate any memory log with: `python3 check_memory_log.py memory.log <worst|next|buddy|best> [--bonus bonus.log]`.
