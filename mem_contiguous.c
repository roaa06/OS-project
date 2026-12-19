#include "memory.h"

static MemSegment *seg_head = NULL;
static int next_search_start = 0;

void contigInit(void)
{
    contigDestroy();

    MemSegment *initial = (MemSegment *)malloc(sizeof(MemSegment));
    initial->start = 0;
    initial->size = MEMORY_SIZE;
    initial->is_free = true;
    initial->pid = -1;
    initial->owner = NULL;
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
    // Pass 1: check holes starting at or after next_search_start
    for (MemSegment *curr = seg_head; curr != NULL; curr = curr->next)
    {
        if (curr->is_free && curr->start >= next_search_start && curr->size >= req_size)
        {
            return curr;
        }
    }

    // Pass 2: wrap around to address 0 and check holes before next_search_start
    for (MemSegment *curr = seg_head; curr != NULL && curr->start < next_search_start; curr = curr->next)
    {
        if (curr->is_free && curr->size >= req_size)
        {
            return curr;
        }
    }

    return NULL;
}

bool contigAllocate(int policy, PCB *p)
{
    int req = p->data.memsize;
    MemSegment *hole = NULL;

    if (policy == MEM_BEST_FIT)
    {
        hole = findBestFit(req);
    }
    else if (policy == MEM_WORST_FIT)
    {
        hole = findWorstFit(req);
    }
    else if (policy == MEM_NEXT_FIT)
    {
        hole = findNextFit(req);
    }

    if (hole == NULL)
    {
        return false;
    }

    if (hole->size > req)
    {
        MemSegment *rest = (MemSegment *)malloc(sizeof(MemSegment));
        rest->start = hole->start + req;
        rest->size = hole->size - req;
        rest->is_free = true;
        rest->pid = -1;
        rest->owner = NULL;
        rest->prev = hole;
        rest->next = hole->next;

        if (hole->next != NULL)
        {
            hole->next->prev = rest;
        }
        hole->next = rest;
        hole->size = req;
    }

    hole->is_free = false;
    hole->pid = p->data.id;
    hole->owner = p;

    p->mem_start = hole->start;
    p->mem_block_size = req;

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

// Merges a hole with free adjacent neighbors so holes always stay maximal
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
    for (MemSegment *curr = seg_head; curr != NULL; curr = curr->next)
    {
        if (!curr->is_free && curr->pid == p->data.id)
        {
            curr->is_free = true;
            curr->pid = -1;
            curr->owner = NULL;
            contigMergeHole(curr);
            break;
        }
    }

    p->mem_start = -1;
    p->mem_block_size = 0;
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
