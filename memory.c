#include "memory.h"

static int active_policy = MEM_WORST_FIT;
static int active_bonus = BONUS_NONE;
static FILE *mem_log_file = NULL;

static bool allocateBlock(PCB *p)
{
    if (active_policy == MEM_BUDDY)
    {
        return buddyAllocate(p);
    }
    return contigAllocate(active_policy, p);
}

static void freeBlock(PCB *p)
{
    if (p->mem_start == -1)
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

static const char *policyName(int policy)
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

void memInit(int policy, int bonus_mode, FILE *memory_log, FILE *bonus_log)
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
        contigInit(policy);
    }

    if (bonus_mode == BONUS_COMPACT || bonus_mode == BONUS_COMPACT_FULL)
    {
        bonusCompactInit(bonus_mode == BONUS_COMPACT_FULL, bonus_log);
    }
}

bool memAllocate(PCB *p, int now)
{
    bool ok = allocateBlock(p);

    // Trigger compaction only when there is enough total free space to satisfy the request
    if (!ok && (active_bonus == BONUS_COMPACT || active_bonus == BONUS_COMPACT_FULL) &&
        contigTotalFree() >= p->data.memsize)
    {
        if (bonusCompact(p->data.memsize, now))
        {
            ok = allocateBlock(p);
        }
    }

    if (ok && mem_log_file != NULL)
    {
        fprintf(mem_log_file, "At time %d allocated %d bytes for process %d from %d to %d\n",
                now, p->data.memsize, p->data.id,
                p->mem_start, p->mem_start + p->mem_block_size - 1);
        fflush(mem_log_file);
    }
    return ok;
}

void memFree(PCB *p, int now)
{
    if (p->mem_start == -1)
    {
        return;
    }
    if (mem_log_file != NULL)
    {
        fprintf(mem_log_file, "At time %d freed %d bytes from process %d from %d to %d\n",
                now, p->data.memsize, p->data.id,
                p->mem_start, p->mem_start + p->mem_block_size - 1);
        fflush(mem_log_file);
    }
    freeBlock(p);
}

bool memSwapInAllocate(PCB *p)
{
    return allocateBlock(p);
}

void memSwapOutFree(PCB *p)
{
    freeBlock(p);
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
            policyName(active_policy),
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

int memPickSwapVictims(int req_size, PCB *candidates[], int count, int now, PCB *chosen[])
{
    return bonusPickSwapVictims(active_policy, req_size, candidates, count, now, chosen);
}

void memDestroy(void)
{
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
