#include "memory_internal.h"

/*
 * Address-ordered doubly linked segment list covering [0, MEMORY_SIZE - 1].
 * Used by Best Fit, Worst Fit, and Next Fit.
 *
 * Invariants:
 *   - Segments partition [0, MEMORY_SIZE - 1] with no gaps and no overlaps.
 *   - Adjacent free holes are always merged (maximal holes).
 *   - next_search_start is an integer offset in [0, MEMORY_SIZE - 1] (never a
 *     dangling pointer), updated only on successful Next Fit allocations.
 */

static MemSegment *seg_head = NULL;
static int next_search_start = 0;

void contigInit(void)
{
    contigDestroy();

    MemSegment *initial = (MemSegment *)malloc(sizeof(MemSegment));
    if (initial == NULL)
    {
        fprintf(stderr, "Fatal Error: failed to allocate initial memory segment.\n");
        return;
    }

    initial->start = 0;
    initial->size = MEMORY_SIZE;
    initial->is_free = true;
    initial->owner_id = -1;
    initial->owner_pcb = NULL;
    initial->prev = NULL;
    initial->next = NULL;

    seg_head = initial;
    next_search_start = 0;
}

static MemSegment *findBestFit(int req_size)
{
    MemSegment *best = NULL;
    for (MemSegment *curr = seg_head; curr != NULL; curr = curr->next)
    {
        if (curr->is_free && curr->size >= req_size)
        {
            /* Strict '<' keeps the lowest-address hole on equal-size ties */
            if (best == NULL || curr->size < best->size)
            {
                best = curr;
            }
        }
    }
    return best;
}

static MemSegment *findWorstFit(int req_size)
{
    MemSegment *best = NULL;
    for (MemSegment *curr = seg_head; curr != NULL; curr = curr->next)
    {
        if (curr->is_free && curr->size >= req_size)
        {
            /* Strict '>' keeps the lowest-address hole on equal-size ties */
            if (best == NULL || curr->size > best->size)
            {
                best = curr;
            }
        }
    }
    return best;
}

static MemSegment *findNextFit(int req_size)
{
    /* Pass 1: examine only holes whose start address is >= next_search_start */
    for (MemSegment *curr = seg_head; curr != NULL; curr = curr->next)
    {
        if (curr->is_free && curr->start >= next_search_start && curr->size >= req_size)
        {
            return curr;
        }
    }

    /* Pass 2 (wrap-around): examine holes starting < next_search_start using full size */
    for (MemSegment *curr = seg_head; curr != NULL && curr->start < next_search_start; curr = curr->next)
    {
        if (curr->is_free && curr->size >= req_size)
        {
            return curr;
        }
    }

    return NULL;
}

static MemSegment *findHole(int policy, int req_size)
{
    switch (policy)
    {
    case MEM_BEST_FIT:
        return findBestFit(req_size);
    case MEM_WORST_FIT:
        return findWorstFit(req_size);
    case MEM_NEXT_FIT:
        return findNextFit(req_size);
    default:
        return NULL;
    }
}

bool contigAllocate(int policy, PCB *p)
{
    if (p == NULL || p->data.memsize < 1 || p->data.memsize > MEMORY_SIZE)
    {
        return false;
    }

    int req = p->data.memsize;
    MemSegment *hole = findHole(policy, req);
    if (hole == NULL)
    {
        return false;
    }

    if (hole->size > req)
    {
        MemSegment *remainder = (MemSegment *)malloc(sizeof(MemSegment));
        if (remainder == NULL)
        {
            fprintf(stderr, "Error: failed to allocate split segment node.\n");
            return false;
        }
        remainder->start = hole->start + req;
        remainder->size = hole->size - req;
        remainder->is_free = true;
        remainder->owner_id = -1;
        remainder->owner_pcb = NULL;
        remainder->prev = hole;
        remainder->next = hole->next;

        if (hole->next != NULL)
        {
            hole->next->prev = remainder;
        }
        hole->next = remainder;
        hole->size = req;
    }

    hole->is_free = false;
    hole->owner_id = p->data.id;
    hole->owner_pcb = p;

    p->mem_start = hole->start;
    p->mem_block_size = req;
    p->mem_segment = hole;

    if (policy == MEM_NEXT_FIT)
    {
        next_search_start = hole->start + req;
        if (next_search_start >= MEMORY_SIZE)
        {
            next_search_start = 0;
        }
    }

    return true;
}

/* Shared merge helper used by both contigFree and compaction (mem_bonus.c).
 * Merges `hole` with adjacent free `next` and `prev` segments so holes stay maximal.
 * Returns the surviving merged free segment. */
MemSegment *contigMergeHole(MemSegment *hole)
{
    if (hole == NULL || !hole->is_free)
    {
        return hole;
    }

    if (hole->next != NULL && hole->next->is_free)
    {
        MemSegment *nxt = hole->next;
        hole->size += nxt->size;
        hole->next = nxt->next;
        if (nxt->next != NULL)
        {
            nxt->next->prev = hole;
        }
        free(nxt);
    }

    if (hole->prev != NULL && hole->prev->is_free)
    {
        MemSegment *prv = hole->prev;
        prv->size += hole->size;
        prv->next = hole->next;
        if (hole->next != NULL)
        {
            hole->next->prev = prv;
        }
        free(hole);
        hole = prv;
    }

    return hole;
}

void contigFree(PCB *p)
{
    if (p == NULL || p->mem_segment == NULL)
    {
        return;
    }

    MemSegment *seg = (MemSegment *)p->mem_segment;
    if (seg->is_free || seg->owner_pcb != p)
    {
        fprintf(stderr, "Warning: contigFree segment mismatch for process %d.\n", p->data.id);
        return;
    }

    seg->is_free = true;
    seg->owner_id = -1;
    seg->owner_pcb = NULL;

    /* Freeing does NOT change next_search_start (Next Fit rule) */
    contigMergeHole(seg);

    p->mem_start = -1;
    p->mem_block_size = 0;
    p->mem_segment = NULL;
}

int contigTotalFree(void)
{
    int total = 0;
    for (MemSegment *curr = seg_head; curr != NULL; curr = curr->next)
    {
        if (curr->is_free)
        {
            total += curr->size;
        }
    }
    return total;
}

int contigLargestFree(void)
{
    int largest = 0;
    for (MemSegment *curr = seg_head; curr != NULL; curr = curr->next)
    {
        if (curr->is_free && curr->size > largest)
        {
            largest = curr->size;
        }
    }
    return largest;
}

bool contigIsAllFree(void)
{
    return (seg_head != NULL &&
            seg_head->next == NULL &&
            seg_head->is_free &&
            seg_head->start == 0 &&
            seg_head->size == MEMORY_SIZE);
}

void contigDestroy(void)
{
    MemSegment *curr = seg_head;
    while (curr != NULL)
    {
        MemSegment *next = curr->next;
        free(curr);
        curr = next;
    }
    seg_head = NULL;
    next_search_start = 0;
}

MemSegment *contigGetHead(void)
{
    return seg_head;
}

void contigSetHead(MemSegment *new_head)
{
    seg_head = new_head;
}

int contigGetNextSearchStart(void)
{
    return next_search_start;
}
