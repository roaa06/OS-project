#include "memory_internal.h"

/*
 * Bonus 1: Memory Compaction (Member 2).
 *
 * Supports two algorithms over the contiguous segment list (Best, Worst, Next Fit):
 *   - Window compaction (default, `compact`): finds the contiguous window of
 *     segments containing >= req_memsize free bytes with the fewest allocated
 *     bytes inside (ties broken by lowest address) and slides only those blocks.
 *   - Full compaction (baseline, `compact_full`): slides all allocated blocks
 *     down to address 0, leaving one free hole at the top.
 *
 * Both versions share compactSegmentRange() and reuse contigMergeHole() so holes
 * remain maximal. Dynamic relocation updates MemSegment.start and PCB.mem_start
 * while preserving every PCB.mem_segment pointer. Next Fit's next_search_start
 * is intentionally unchanged because a move is not an allocation.
 *
 * Note: Member 3's memory-side swapping helpers live in a separate file
 * (mem_swap.c) to avoid merge conflicts.
 */

static FILE *compact_log_file = NULL;
static bool use_full_compaction = false;
static int compaction_count = 0;
static int blocks_moved_count = 0;
static int bytes_moved_total = 0;

static void logBlockMove(int now, const MemSegment *seg, int new_start)
{
    int old_start = seg->start;
    int old_end = old_start + seg->size - 1;
    int new_end = new_start + seg->size - 1;

    if (compact_log_file != NULL)
    {
        fprintf(compact_log_file, "At time %d moved %d bytes of process %d from %d to %d to %d to %d\n",
                now, seg->size, seg->owner_id, old_start, old_end, new_start, new_end);
        fflush(compact_log_file);
    }

    blocks_moved_count++;
    bytes_moved_total += seg->size;
}

void bonusCompactInit(bool use_full_mode)
{
    bonusCompactDestroy();
    use_full_compaction = use_full_mode;
    compaction_count = 0;
    blocks_moved_count = 0;
    bytes_moved_total = 0;

    compact_log_file = fopen("bonus.log", "w");
    if (compact_log_file == NULL)
    {
        perror("Error creating bonus.log");
    }
}

void bonusCompactSetMode(bool use_full_mode)
{
    use_full_compaction = use_full_mode;
}

/* Slide all allocated segments in [win_left, win_right] (inclusive) down to
 * win_left->start, collect their free space into one hole at the right end of
 * the window, and pass the new hole through contigMergeHole(). */
static bool compactSegmentRange(MemSegment *win_left, MemSegment *win_right, int now)
{
    if (win_left == NULL || win_right == NULL)
    {
        return false;
    }

    /* Allocate the new hole node before modifying the list so OOM cannot corrupt it */
    MemSegment *new_hole = (MemSegment *)malloc(sizeof(MemSegment));
    if (new_hole == NULL)
    {
        fprintf(stderr, "Error: failed to allocate hole node during compaction.\n");
        return false;
    }

    MemSegment *before_win = win_left->prev;
    MemSegment *after_win = win_right->next;
    int win_start = win_left->start;
    int win_end_excl = win_right->start + win_right->size;
    int cursor = win_start;

    MemSegment *alloc_head = NULL;
    MemSegment *alloc_tail = NULL;
    bool moved_any = false;

    MemSegment *curr = win_left;
    while (curr != after_win)
    {
        MemSegment *next = curr->next;
        if (curr->is_free)
        {
            free(curr);
        }
        else
        {
            if (curr->start != cursor)
            {
                logBlockMove(now, curr, cursor);
                curr->start = cursor;
                if (curr->owner_pcb != NULL)
                {
                    curr->owner_pcb->mem_start = cursor;
                }
                moved_any = true;
            }
            cursor += curr->size;

            curr->prev = alloc_tail;
            curr->next = NULL;
            if (alloc_tail == NULL)
            {
                alloc_head = curr;
            }
            else
            {
                alloc_tail->next = curr;
            }
            alloc_tail = curr;
        }
        curr = next;
    }

    int new_hole_size = win_end_excl - cursor;
    new_hole->start = cursor;
    new_hole->size = new_hole_size;
    new_hole->is_free = true;
    new_hole->owner_id = -1;
    new_hole->owner_pcb = NULL;

    if (alloc_head != NULL)
    {
        alloc_head->prev = before_win;
        if (before_win != NULL)
        {
            before_win->next = alloc_head;
        }
        else
        {
            contigSetHead(alloc_head);
        }
        alloc_tail->next = new_hole;
        new_hole->prev = alloc_tail;
    }
    else
    {
        new_hole->prev = before_win;
        if (before_win != NULL)
        {
            before_win->next = new_hole;
        }
        else
        {
            contigSetHead(new_hole);
        }
    }

    new_hole->next = after_win;
    if (after_win != NULL)
    {
        after_win->prev = new_hole;
    }

    /* Reuse memFree's merge helper so adjacent holes remain maximal */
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
    if (head == NULL)
    {
        return false;
    }
    MemSegment *tail = head;
    while (tail->next != NULL)
    {
        tail = tail->next;
    }
    return compactSegmentRange(head, tail, now);
}

static bool compactWindow(int req_memsize, int now)
{
    MemSegment *left = contigGetHead();
    MemSegment *right = left;
    MemSegment *best_left = NULL;
    MemSegment *best_right = NULL;
    int best_used = MEMORY_SIZE + 1;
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

        while (left != NULL && free_in_win >= req_memsize)
        {
            /* Strict '<' breaks equal-cost ties in favor of the lower address */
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

    if (best_left == NULL || best_right == NULL)
    {
        return false;
    }
    return compactSegmentRange(best_left, best_right, now);
}

bool bonusCompact(int req_memsize, int now)
{
    if (req_memsize < 1 || contigTotalFree() < req_memsize)
    {
        return false;
    }
    if (use_full_compaction)
    {
        return compactFull(now);
    }
    return compactWindow(req_memsize, now);
}

void bonusCompactGetStats(int *compactions, int *blocks_moved, int *bytes_moved, bool *is_full)
{
    if (compactions != NULL)
    {
        *compactions = compaction_count;
    }
    if (blocks_moved != NULL)
    {
        *blocks_moved = blocks_moved_count;
    }
    if (bytes_moved != NULL)
    {
        *bytes_moved = bytes_moved_total;
    }
    if (is_full != NULL)
    {
        *is_full = use_full_compaction;
    }
}

void bonusCompactDestroy(void)
{
    if (compact_log_file != NULL)
    {
        fclose(compact_log_file);
        compact_log_file = NULL;
    }
}
