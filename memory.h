#ifndef MEMORY_H
#define MEMORY_H

#include "headers.h"

/*
 * memory.h : Common memory manager interface for all policies (Phase 2).
 *
 * policy values match the process_generator menu:
 *   1 = Worst Fit (MEM_WORST_FIT)
 *   2 = Next Fit  (MEM_NEXT_FIT)
 *   3 = Buddy     (MEM_BUDDY)
 *   4 = Best Fit  (MEM_BEST_FIT)
 *
 * bonus_mode values:
 *   0 = none              (BONUS_NONE)
 *   1 = window compaction (BONUS_COMPACT)      - optimized default
 *   2 = swapping          (BONUS_SWAP)         - coordinated with scheduler.c
 *   3 = full compaction   (BONUS_COMPACT_FULL) - baseline
 *
 * Logging ownership in bonus modes:
 *   - memory.log receives ONLY first allocations (memAllocate) and final frees (memFree).
 *   - bonus.log for compaction is opened/written by mem_bonus.c (move lines).
 *   - bonus.log for BONUS_SWAP is opened/written by scheduler.c (swap out/in lines).
 *   - bonus.perf is written by scheduler.c for both compaction and swapping so both
 *     bonuses report the same comparable metrics.
 */

/* Core interface (Section 3 of architecture plan) */
void memInit(int policy, int bonus_mode, FILE *memory_log);
bool memAllocate(PCB *p, int now);    /* true: sets p->mem_start, p->mem_block_size, writes memory.log */
void memFree(PCB *p, int now);        /* writes memory.log, merges holes or buddies */
int  memTotalFree(void);
int  memLargestFree(void);            /* Buddy: largest single free block, non-buddies stay apart */
int  memInternalFrag(void);
int  memExternalFrag(void);
bool memIsAllFree(void);              /* end check: one free block of 1024 bytes */
void memWriteStats(FILE *f, int now, int in_memory, int waiting); /* single 8-column CSV writer */
void memGetCompactionStats(int *compactions, int *blocks_moved, int *bytes_moved, bool *is_full);
void memDestroy(void);

/*
 * Bonus 2 (Swapping) memory-side helpers (Member 1 <-> Member 3).
 * Only called by scheduler.c when bonus_mode == BONUS_SWAP.
 */

/* Check without mutating memory whether freeing victims[0..victim_count-1]
 * would allow a request of req_memsize bytes to fit under the active policy. */
bool memCanFitAfterSwap(PCB *const *victims, int victim_count, int req_memsize);

/* Choose victim(s) for waiter `target` from `candidates[0..candidate_count-1]`,
 * ordered from ready queue tail toward head (furthest in future first).
 * `last_mem_entry_times[i]` is the simulation time candidates[i] most recently
 * entered memory (arrival allocation, wait-queue scan admission, swap admission,
 * or swap-in; -1 if never entered).
 * Writes chosen candidate indices into out_indices[0..max_out-1] and returns count (0 if none). */
int memSelectSwapVictims(const PCB *target,
                         PCB *const *candidates,
                         const int *last_mem_entry_times,
                         int candidate_count,
                         int now,
                         int *out_indices,
                         int max_out);

/* Allocate/free without writing to memory.log so memory.log stays pure during swaps. */
bool memSwapInAllocate(PCB *p, int now);
void memSwapOutFree(PCB *p, int now);

#endif
