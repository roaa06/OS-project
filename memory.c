#include "memory_internal.h"

static int active_policy = MEM_WORST_FIT;
static int active_bonus = BONUS_NONE;
static FILE *mem_log_file = NULL;

static void writeMemoryLogAlloc(int now, const PCB *p)
{
    if (mem_log_file == NULL || p == NULL)
    {
        return;
    }
    fprintf(mem_log_file, "At time %d allocated %d bytes for process %d from %d to %d\n",
            now, p->data.memsize, p->data.id,
            p->mem_start, p->mem_start + p->mem_block_size - 1);
    fflush(mem_log_file);
}

static void writeMemoryLogFree(int now, const PCB *p)
{
    if (mem_log_file == NULL || p == NULL)
    {
        return;
    }
    fprintf(mem_log_file, "At time %d freed %d bytes from process %d from %d to %d\n",
            now, p->data.memsize, p->data.id,
            p->mem_start, p->mem_start + p->mem_block_size - 1);
    fflush(mem_log_file);
}

static bool allocateNoLog(PCB *p)
{
    if (p == NULL)
    {
        return false;
    }
    if (active_policy == MEM_BUDDY)
    {
        return buddyAllocate(p);
    }
    return contigAllocate(active_policy, p);
}

static void freeNoLog(PCB *p)
{
    if (p == NULL || p->mem_start == -1)
    {
        return;
    }
    if (active_policy == MEM_BUDDY)
    {
        buddyFree(p);
    }
    else
    {
        contigFree(p);
    }
}

static bool isCompactionMode(int bonus_mode)
{
    return bonus_mode == BONUS_COMPACT || bonus_mode == BONUS_COMPACT_FULL;
}

static const char *getPolicyName(int policy)
{
    switch (policy)
    {
    case MEM_WORST_FIT:
        return "Worst Fit";
    case MEM_NEXT_FIT:
        return "Next Fit";
    case MEM_BUDDY:
        return "Buddy";
    case MEM_BEST_FIT:
        return "Best Fit";
    default:
        return "Unknown";
    }
}

void memInit(int policy, int bonus_mode, FILE *memory_log)
{
    active_policy = policy;
    active_bonus = bonus_mode;
    mem_log_file = memory_log;

    if (policy == MEM_BUDDY)
    {
        buddyInit();
    }
    else
    {
        contigInit();
    }

    if (isCompactionMode(bonus_mode))
    {
        if (policy == MEM_BUDDY)
        {
            fprintf(stderr, "Error: compaction is not supported with Buddy allocation.\n");
            active_bonus = BONUS_NONE;
        }
        else
        {
            bonusCompactInit(bonus_mode == BONUS_COMPACT_FULL);
        }
    }
}

bool memAllocate(PCB *p, int now)
{
    if (p == NULL)
    {
        return false;
    }

    bool ok = allocateNoLog(p);

    /* Lazy compaction trigger: only when allocation failed due to external fragmentation */
    if (!ok && isCompactionMode(active_bonus) && active_policy != MEM_BUDDY &&
        contigTotalFree() >= p->data.memsize)
    {
        if (bonusCompact(p->data.memsize, now))
        {
            ok = allocateNoLog(p);
        }
    }

    if (ok)
    {
        writeMemoryLogAlloc(now, p);
    }
    return ok;
}

void memFree(PCB *p, int now)
{
    if (p == NULL || p->mem_start == -1)
    {
        return;
    }
    /* Log the process's allocated range before merging with adjacent holes/buddies */
    writeMemoryLogFree(now, p);
    freeNoLog(p);
}

int memTotalFree(void)
{
    if (active_policy == MEM_BUDDY)
    {
        return buddyTotalFree();
    }
    return contigTotalFree();
}

int memLargestFree(void)
{
    if (active_policy == MEM_BUDDY)
    {
        return buddyLargestFree();
    }
    return contigLargestFree();
}

int memInternalFrag(void)
{
    if (active_policy == MEM_BUDDY)
    {
        return buddyInternalFrag();
    }
    /* Contiguous policies allocate exact memsize bytes, so internal fragmentation is 0 */
    return 0;
}

int memExternalFrag(void)
{
    int total_free = memTotalFree();
    if (total_free <= 0)
    {
        return 0;
    }
    return total_free - memLargestFree();
}

bool memIsAllFree(void)
{
    if (active_policy == MEM_BUDDY)
    {
        return buddyIsAllFree();
    }
    return contigIsAllFree();
}

void memWriteStats(FILE *f, int now, int in_memory, int waiting)
{
    if (f == NULL)
    {
        return;
    }
    fprintf(f, "%d,%s,%d,%d,%d,%d,%d,%d\n",
            now,
            getPolicyName(active_policy),
            memTotalFree(),
            memLargestFree(),
            memInternalFrag(),
            memExternalFrag(),
            in_memory,
            waiting);
    fflush(f);
}

void memGetCompactionStats(int *compactions, int *blocks_moved, int *bytes_moved, bool *is_full)
{
    bonusCompactGetStats(compactions, blocks_moved, bytes_moved, is_full);
}

void memDestroy(void)
{
    if (isCompactionMode(active_bonus))
    {
        bonusCompactDestroy();
    }
    if (active_policy == MEM_BUDDY)
    {
        buddyDestroy();
    }
    else
    {
        contigDestroy();
    }
    mem_log_file = NULL;
    active_bonus = BONUS_NONE;
}

bool memCanFitAfterSwap(PCB *const *victims, int victim_count, int req_memsize)
{
    return swapCanFitAfterSwap(active_policy, victims, victim_count, req_memsize);
}

int memSelectSwapVictims(const PCB *target,
                         PCB *const *candidates,
                         const int *last_mem_entry_times,
                         int candidate_count,
                         int now,
                         int *out_indices,
                         int max_out)
{
    return swapSelectVictims(active_policy, target, candidates, last_mem_entry_times,
                             candidate_count, now, out_indices, max_out);
}

bool memSwapInAllocate(PCB *p, int now)
{
    (void)now;
    return allocateNoLog(p);
}

void memSwapOutFree(PCB *p, int now)
{
    (void)now;
    freeNoLog(p);
}
