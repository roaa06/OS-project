#include "memory_internal.h"

/*
 * Bonus 2: Swapping memory-side helpers (Member 3).
 *
 * Kept separate from mem_bonus.c (Member 2's compaction) to avoid merge
 * conflicts. Provides non-mutating fit checks and victim selection:
 *   - Anti-thrashing guard R: a process must stay in memory for at least
 *     SWAP_MIN_RESIDENCY_R seconds since its last entry into memory before it
 *     can be selected as a victim.
 *   - Candidates arrive ordered from ready queue tail toward head (furthest
 *     future run first).
 *   - Pass 1 prefers the smallest single eligible victim that makes the waiter
 *     fit (ties keep the tail-most candidate).
 *   - Pass 2 (stretch goal): if no single victim suffices and max_out >= 2,
 *     checks pairs of eligible victims that together make the waiter fit,
 *     preferring the smallest total bytes swapped (ties keep tail-most).
 */

#define SWAP_MIN_RESIDENCY_R 5

static bool isInVictimList(const PCB *pcb, PCB *const *victims, int victim_count)
{
    if (pcb == NULL)
    {
        return false;
    }
    for (int i = 0; i < victim_count; i++)
    {
        if (victims[i] == pcb)
        {
            return true;
        }
    }
    return false;
}

static bool contigCanFitAfterFree(PCB *const *victims, int victim_count, int req_memsize)
{
    int run_free = 0;
    for (MemSegment *curr = contigGetHead(); curr != NULL; curr = curr->next)
    {
        bool treated_free = curr->is_free || isInVictimList(curr->owner_pcb, victims, victim_count);
        if (treated_free)
        {
            run_free += curr->size;
            if (run_free >= req_memsize)
            {
                return true;
            }
        }
        else
        {
            run_free = 0;
        }
    }
    return false;
}

static bool isEligibleVictim(const PCB *cand, int last_entry_time, int now)
{
    if (cand == NULL || cand->mem_start < 0 || cand->mem_block_size <= 0)
    {
        return false;
    }
    if (last_entry_time != -1 && (now - last_entry_time) < SWAP_MIN_RESIDENCY_R)
    {
        return false;
    }
    return true;
}

bool swapCanFitAfterSwap(int policy, PCB *const *victims, int victim_count, int req_memsize)
{
    if (req_memsize < 1 || req_memsize > MEMORY_SIZE)
    {
        return false;
    }
    if (policy == MEM_BUDDY)
    {
        return buddyCanFitAfterFree(victims, victim_count, req_memsize);
    }
    return contigCanFitAfterFree(victims, victim_count, req_memsize);
}

static int findBestSingleVictim(int policy,
                                int req_memsize,
                                PCB *const *candidates,
                                const int *last_mem_entry_times,
                                int candidate_count,
                                int now)
{
    int best_idx = -1;
    int best_size = MEMORY_SIZE + 1;

    for (int i = 0; i < candidate_count; i++)
    {
        if (!isEligibleVictim(candidates[i], last_mem_entry_times[i], now))
        {
            continue;
        }
        PCB *cand = candidates[i];
        /* Skip if this victim cannot possibly beat the current best size */
        if (cand->mem_block_size >= best_size)
        {
            continue;
        }
        if (swapCanFitAfterSwap(policy, &cand, 1, req_memsize))
        {
            /* Strict '<' above breaks equal-size ties in favor of the tail-most victim */
            best_size = cand->mem_block_size;
            best_idx = i;
        }
    }
    return best_idx;
}

static bool findBestVictimPair(int policy,
                               int req_memsize,
                               PCB *const *candidates,
                               const int *last_mem_entry_times,
                               int candidate_count,
                               int now,
                               int *out_i,
                               int *out_j)
{
    /* Guard quadratic pair search if a synthetic test has hundreds of tiny blocks */
    int limit = (candidate_count < 64) ? candidate_count : 64;
    int best_total = MEMORY_SIZE + 1;
    int best_i = -1;
    int best_j = -1;

    for (int i = 0; i < limit; i++)
    {
        if (!isEligibleVictim(candidates[i], last_mem_entry_times[i], now))
        {
            continue;
        }
        for (int j = i + 1; j < limit; j++)
        {
            if (!isEligibleVictim(candidates[j], last_mem_entry_times[j], now))
            {
                continue;
            }
            int pair_size = candidates[i]->mem_block_size + candidates[j]->mem_block_size;
            if (pair_size >= best_total)
            {
                continue;
            }
            PCB *pair[2] = { candidates[i], candidates[j] };
            if (swapCanFitAfterSwap(policy, pair, 2, req_memsize))
            {
                best_total = pair_size;
                best_i = i;
                best_j = j;
            }
        }
    }

    if (best_i == -1)
    {
        return false;
    }
    *out_i = best_i;
    *out_j = best_j;
    return true;
}

int swapSelectVictims(int policy,
                      const PCB *target,
                      PCB *const *candidates,
                      const int *last_mem_entry_times,
                      int candidate_count,
                      int now,
                      int *out_indices,
                      int max_out)
{
    if (target == NULL || candidates == NULL || last_mem_entry_times == NULL ||
        out_indices == NULL || max_out < 1 || candidate_count <= 0)
    {
        return 0;
    }

    int req = target->data.memsize;
    if (req < 1 || req > MEMORY_SIZE)
    {
        return 0;
    }

    int single_idx = findBestSingleVictim(policy, req, candidates, last_mem_entry_times,
                                          candidate_count, now);
    if (single_idx != -1)
    {
        out_indices[0] = single_idx;
        return 1;
    }

    if (max_out >= 2)
    {
        int i = -1;
        int j = -1;
        if (findBestVictimPair(policy, req, candidates, last_mem_entry_times,
                               candidate_count, now, &i, &j))
        {
            out_indices[0] = i;
            out_indices[1] = j;
            return 2;
        }
    }

    return 0;
}
