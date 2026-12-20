#include "memory.h"
#include <limits.h>

#define SWAP_MIN_STAY 5

static FILE *bonus_log_file = NULL;
static bool full_compaction = false;
static int compaction_count = 0;
static int blocks_moved_count = 0;
static int bytes_moved_total = 0;

void bonusCompactInit(bool full_mode, FILE *bonus_log)
{
    full_compaction = full_mode;
    bonus_log_file = bonus_log;
    compaction_count = 0;
    blocks_moved_count = 0;
    bytes_moved_total = 0;
}

static void logMove(int now, MemSegment *seg, int new_start)
{
    if (bonus_log_file != NULL)
    {
        fprintf(bonus_log_file, "At time %d moved %d bytes of process %d from %d to %d to %d to %d\n",
                now, seg->size, seg->pid,
                seg->start, seg->start + seg->size - 1,
                new_start, new_start + seg->size - 1);
        fflush(bonus_log_file);
    }
    blocks_moved_count++;
    bytes_moved_total += seg->size;
}

// Slide allocated blocks in [win_left..win_right] down and collect free space into one hole
static bool compactRange(MemSegment *win_left, MemSegment *win_right, int now)
{
    MemSegment *before_win = win_left->prev;
    MemSegment *after_win = win_right->next;
    int win_end = win_right->start + win_right->size;
    int cursor = win_left->start;
    MemSegment *last_kept = NULL;
    bool moved_any = false;

    MemSegment *curr = win_left;
    while (curr != after_win)
    {
        MemSegment *next = curr->next;
        if (curr->is_free)
        {
            contigRemoveHole(curr);
            if (curr->prev != NULL)
            {
                curr->prev->next = curr->next;
            }
            else
            {
                contigSetHead(curr->next);
            }
            if (curr->next != NULL)
            {
                curr->next->prev = curr->prev;
            }
            free(curr);
        }
        else
        {
            if (curr->start != cursor)
            {
                logMove(now, curr, cursor);
                curr->start = cursor;
                curr->owner->mem_start = cursor;
                moved_any = true;
            }
            cursor += curr->size;
            last_kept = curr;
        }
        curr = next;
    }

    MemSegment *new_hole = (MemSegment *)malloc(sizeof(MemSegment));
    new_hole->start = cursor;
    new_hole->size = win_end - cursor;
    new_hole->is_free = true;
    new_hole->pid = -1;
    new_hole->owner = NULL;
    new_hole->avl_left = NULL;
    new_hole->avl_right = NULL;
    new_hole->avl_height = 0;
    new_hole->subtree_max_size = 0;

    MemSegment *left_anchor = (last_kept != NULL) ? last_kept : before_win;
    new_hole->prev = left_anchor;
    new_hole->next = after_win;

    if (left_anchor != NULL)
    {
        left_anchor->next = new_hole;
    }
    else
    {
        contigSetHead(new_hole);
    }
    if (after_win != NULL)
    {
        after_win->prev = new_hole;
    }

    contigInsertHole(new_hole);
    contigMergeHole(new_hole);

    if (moved_any)
    {
        compaction_count++;
    }
    return true;
}

static bool compactFull(int now)
{
    MemSegment *head = contigGetHead();
    MemSegment *tail = head;
    while (tail != NULL && tail->next != NULL)
    {
        tail = tail->next;
    }
    if (head == NULL)
    {
        return false;
    }
    return compactRange(head, tail, now);
}

static bool compactWindow(int req_size, int now)
{
    MemSegment *left = contigGetHead();
    MemSegment *right = left;
    MemSegment *best_left = NULL;
    MemSegment *best_right = NULL;
    int best_used = INT_MAX;
    int free_in_win = 0;
    int used_in_win = 0;

    while (right != NULL)
    {
        if (right->is_free)
        {
            free_in_win += right->size;
        }
        else
        {
            used_in_win += right->size;
        }

        while (left != NULL && free_in_win >= req_size)
        {
            if (used_in_win < best_used)
            {
                best_used = used_in_win;
                best_left = left;
                best_right = right;
            }

            if (left->is_free)
            {
                free_in_win -= left->size;
            }
            else
            {
                used_in_win -= left->size;
            }

            if (left == right)
            {
                left = left->next;
                break;
            }
            left = left->next;
        }

        right = right->next;
    }

    if (best_left == NULL)
    {
        return false;
    }
    return compactRange(best_left, best_right, now);
}

bool bonusCompact(int req_size, int now)
{
    if (full_compaction)
    {
        return compactFull(now);
    }
    return compactWindow(req_size, now);
}

void bonusCompactGetStats(int *compactions, int *blocks_moved, int *bytes_moved, bool *is_full)
{
    if (compactions != NULL) *compactions = compaction_count;
    if (blocks_moved != NULL) *blocks_moved = blocks_moved_count;
    if (bytes_moved != NULL) *bytes_moved = bytes_moved_total;
    if (is_full != NULL) *is_full = full_compaction;
}

static bool isVictim(PCB *p, PCB *victims[], int victim_count)
{
    for (int i = 0; i < victim_count; i++)
    {
        if (victims[i] == p)
        {
            return true;
        }
    }
    return false;
}

static bool canFitWithVictims(int policy, PCB *victims[], int victim_count, int req_size)
{
    if (policy == MEM_BUDDY)
    {
        return buddyCanFitWithVictims(victims, victim_count, req_size);
    }

    int free_run = 0;
    for (MemSegment *curr = contigGetHead(); curr != NULL; curr = curr->next)
    {
        if (curr->is_free || isVictim(curr->owner, victims, victim_count))
        {
            free_run += curr->size;
            if (free_run >= req_size)
            {
                return true;
            }
        }
        else
        {
            free_run = 0;
        }
    }
    return false;
}

static bool canSwapOut(PCB *cand, int now)
{
    if (cand->mem_start < 0 || cand->mem_block_size <= 0)
    {
        return false;
    }
    if (cand->mem_entry_time != -1 && (now - cand->mem_entry_time) < SWAP_MIN_STAY)
    {
        return false;
    }
    return true;
}

// Candidates arrive ordered from ready-queue tail toward head (runs furthest in the future).
// Pick the smallest single victim that fits the request, or smallest pair if no single fits.
int bonusPickSwapVictims(int policy, int req_size, PCB *candidates[], int count, int now, PCB *chosen[])
{
    PCB *best = NULL;
    int best_size = INT_MAX;

    for (int i = 0; i < count; i++)
    {
        if (!canSwapOut(candidates[i], now) || candidates[i]->mem_block_size >= best_size)
        {
            continue;
        }
        if (canFitWithVictims(policy, &candidates[i], 1, req_size))
        {
            best_size = candidates[i]->mem_block_size;
            best = candidates[i];
        }
    }
    if (best != NULL)
    {
        chosen[0] = best;
        return 1;
    }

    int best_pair_size = INT_MAX;
    PCB *best_a = NULL;
    PCB *best_b = NULL;
    for (int i = 0; i < count; i++)
    {
        if (!canSwapOut(candidates[i], now))
        {
            continue;
        }
        for (int j = i + 1; j < count; j++)
        {
            if (!canSwapOut(candidates[j], now))
            {
                continue;
            }
            int pair_size = candidates[i]->mem_block_size + candidates[j]->mem_block_size;
            if (pair_size >= best_pair_size)
            {
                continue;
            }
            PCB *pair[2] = { candidates[i], candidates[j] };
            if (canFitWithVictims(policy, pair, 2, req_size))
            {
                best_pair_size = pair_size;
                best_a = candidates[i];
                best_b = candidates[j];
            }
        }
    }
    if (best_a != NULL)
    {
        chosen[0] = best_a;
        chosen[1] = best_b;
        return 2;
    }

    return 0;
}
