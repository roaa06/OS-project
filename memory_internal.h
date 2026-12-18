#ifndef MEMORY_INTERNAL_H
#define MEMORY_INTERNAL_H

#include "memory.h"

/*
 * Internal interface shared across memory.c, mem_contiguous.c, mem_buddy.c,
 * mem_bonus.c, and mem_swap.c. scheduler.c must only include memory.h.
 */

/* Doubly linked, address-ordered segment covering [0, MEMORY_SIZE - 1]
 * (used by Best Fit, Worst Fit, Next Fit, and Compaction). */
typedef struct MemSegment
{
    int start;
    int size;
    bool is_free;
    int owner_id;
    PCB *owner_pcb;
    struct MemSegment *prev;
    struct MemSegment *next;
} MemSegment;

/* --- Contiguous allocator (mem_contiguous.c, Member 2) --- */
void contigInit(void);
bool contigAllocate(int policy, PCB *p);
void contigFree(PCB *p);
int  contigTotalFree(void);
int  contigLargestFree(void);
bool contigIsAllFree(void);
void contigDestroy(void);

/* Helpers shared with compaction (mem_bonus.c) and swap checks */
MemSegment *contigGetHead(void);
void        contigSetHead(MemSegment *new_head);
MemSegment *contigMergeHole(MemSegment *hole);
int         contigGetNextSearchStart(void);

/* --- Buddy allocator (mem_buddy.c, Member 3) --- */
void buddyInit(void);
bool buddyAllocate(PCB *p);
void buddyFree(PCB *p);
int  buddyTotalFree(void);
int  buddyLargestFree(void);
int  buddyInternalFrag(void);
bool buddyIsAllFree(void);
void buddyDestroy(void);
bool buddyCanFitAfterFree(PCB *const *victims, int victim_count, int req_memsize);

/* --- Bonus 1: Compaction (mem_bonus.c, Member 2) --- */
void bonusCompactInit(bool use_full_mode);
bool bonusCompact(int req_memsize, int now);
void bonusCompactSetMode(bool use_full_mode);
void bonusCompactGetStats(int *compactions, int *blocks_moved, int *bytes_moved, bool *is_full);
void bonusCompactDestroy(void);

/* --- Bonus 2: Swapping memory-side helpers (mem_swap.c, Member 3) ---
 * Kept in a separate file from mem_bonus.c to avoid merge conflicts with Member 2. */
bool swapCanFitAfterSwap(int policy, PCB *const *victims, int victim_count, int req_memsize);
int  swapSelectVictims(int policy,
                       const PCB *target,
                       PCB *const *candidates,
                       const int *last_mem_entry_times,
                       int candidate_count,
                       int now,
                       int *out_indices,
                       int max_out);

#endif
