#ifndef MEMORY_H
#define MEMORY_H

#include "headers.h"

// Address-ordered memory segment node (DLL + intrusive AVL node for free holes)
typedef struct MemSegment
{
    int start;
    int size;
    bool is_free;
    int pid;
    PCB *owner;
    struct MemSegment *prev;
    struct MemSegment *next;
    struct MemSegment *avl_left;
    struct MemSegment *avl_right;
    int avl_height;
    int subtree_max_size;
} MemSegment;

// Core memory manager interface (used by scheduler.c)
void memInit(int policy, int bonus_mode, FILE *memory_log, FILE *bonus_log);
bool memAllocate(PCB *p, int now);
void memFree(PCB *p, int now);
bool memSwapInAllocate(PCB *p);
void memSwapOutFree(PCB *p);

int memTotalFree(void);
int memLargestFree(void);
int memInternalFrag(void);
int memExternalFrag(void);
bool memIsAllFree(void);
void memWriteStats(FILE *f, int now, int in_memory, int waiting);
void memGetCompactionStats(int *compactions, int *blocks_moved, int *bytes_moved, bool *is_full);
int memPickSwapVictims(int req_size, PCB *candidates[], int count, int now, PCB *chosen[]);
void memDestroy(void);

// Contiguous policies (mem_contiguous.c)
void contigInit(int policy);
bool contigAllocate(int policy, PCB *p);
void contigFree(PCB *p);
int contigTotalFree(void);
int contigLargestFree(void);
bool contigIsAllFree(void);
void contigDestroy(void);
MemSegment *contigGetHead(void);
void contigSetHead(MemSegment *new_head);
void contigInsertHole(MemSegment *hole);
void contigRemoveHole(MemSegment *hole);
MemSegment *contigMergeHole(MemSegment *hole);

// Buddy system (mem_buddy.c)
void buddyInit(void);
bool buddyAllocate(PCB *p);
void buddyFree(PCB *p);
int buddyTotalFree(void);
int buddyLargestFree(void);
int buddyInternalFrag(void);
bool buddyIsAllFree(void);
void buddyDestroy(void);
bool buddyCanFitWithVictims(PCB *victims[], int victim_count, int req_size);

// Bonus mechanisms: Compaction & Swapping helpers (mem_bonus.c)
void bonusCompactInit(bool full_mode, FILE *bonus_log);
bool bonusCompact(int req_size, int now);
void bonusCompactGetStats(int *compactions, int *blocks_moved, int *bytes_moved, bool *is_full);
int bonusPickSwapVictims(int policy, int req_size, PCB *candidates[], int count, int now, PCB *chosen[]);

#endif
