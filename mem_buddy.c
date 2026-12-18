#include "memory_internal.h"

/*
 * Buddy System allocator covering [0, MEMORY_SIZE - 1] (Member 3).
 *
 * Maintains 11 singly linked free lists, one per order k = 0..10 (block sizes
 * 2^0 = 1 byte up to 2^10 = 1024 bytes). Each list is kept sorted by ascending
 * start address so the head is always the lowest-address block of that size.
 * No minimum block size is enforced (a 1-byte request uses a 1-byte block).
 *
 * A companion flag table is_free_block[order][start >> order] gives O(1) buddy
 * availability checks during XOR coalescing (buddy_start = start XOR 2^k).
 */

#define MAX_BUDDY_ORDER 10
#define NUM_BUDDY_ORDERS (MAX_BUDDY_ORDER + 1)

typedef struct BuddyNode
{
    int start;
    struct BuddyNode *next;
} BuddyNode;

static BuddyNode *free_lists[NUM_BUDDY_ORDERS];
static bool is_free_block[NUM_BUDDY_ORDERS][MEMORY_SIZE];
static int total_free_bytes = 0;
static int internal_frag_bytes = 0;

static int orderForSize(int size)
{
    int order = 0;
    int block_size = 1;
    while (block_size < size && order < MAX_BUDDY_ORDER)
    {
        block_size <<= 1;
        order++;
    }
    return order;
}

static bool freeListInsertSorted(int order, int start)
{
    BuddyNode *node = (BuddyNode *)malloc(sizeof(BuddyNode));
    if (node == NULL)
    {
        fprintf(stderr, "Error: failed to allocate BuddyNode.\n");
        return false;
    }
    node->start = start;

    BuddyNode *curr = free_lists[order];
    BuddyNode *prev = NULL;
    while (curr != NULL && curr->start < start)
    {
        prev = curr;
        curr = curr->next;
    }
    node->next = curr;
    if (prev == NULL)
    {
        free_lists[order] = node;
    }
    else
    {
        prev->next = node;
    }

    is_free_block[order][start >> order] = true;
    return true;
}

static int freeListPopHead(int order)
{
    BuddyNode *node = free_lists[order];
    if (node == NULL)
    {
        return -1;
    }
    int start = node->start;
    free_lists[order] = node->next;
    free(node);
    is_free_block[order][start >> order] = false;
    return start;
}

static bool freeListRemove(int order, int start)
{
    BuddyNode *curr = free_lists[order];
    BuddyNode *prev = NULL;
    while (curr != NULL)
    {
        if (curr->start == start)
        {
            if (prev == NULL)
            {
                free_lists[order] = curr->next;
            }
            else
            {
                prev->next = curr->next;
            }
            free(curr);
            is_free_block[order][start >> order] = false;
            return true;
        }
        if (curr->start > start)
        {
            return false;
        }
        prev = curr;
        curr = curr->next;
    }
    return false;
}

void buddyInit(void)
{
    buddyDestroy();
    if (!freeListInsertSorted(MAX_BUDDY_ORDER, 0))
    {
        fprintf(stderr, "Fatal Error: failed to initialize Buddy free list.\n");
        return;
    }
    total_free_bytes = MEMORY_SIZE;
    internal_frag_bytes = 0;
}

bool buddyAllocate(PCB *p)
{
    if (p == NULL || p->data.memsize < 1 || p->data.memsize > MEMORY_SIZE)
    {
        return false;
    }

    int needed_order = orderForSize(p->data.memsize);
    int found_order = -1;
    for (int j = needed_order; j <= MAX_BUDDY_ORDER; j++)
    {
        if (free_lists[j] != NULL)
        {
            found_order = j;
            break;
        }
    }
    if (found_order == -1)
    {
        return false;
    }

    int start = freeListPopHead(found_order);
    int cur_order = found_order;
    while (cur_order > needed_order)
    {
        cur_order--;
        int upper_start = start + (1 << cur_order);
        if (!freeListInsertSorted(cur_order, upper_start))
        {
            /* Roll back prior splits on OOM so memory state stays consistent */
            while (cur_order < found_order - 1)
            {
                cur_order++;
                freeListRemove(cur_order, start + (1 << cur_order));
            }
            freeListInsertSorted(found_order, start);
            return false;
        }
    }

    int block_size = 1 << needed_order;
    p->mem_start = start;
    p->mem_block_size = block_size;
    p->mem_segment = NULL;

    total_free_bytes -= block_size;
    internal_frag_bytes += (block_size - p->data.memsize);
    return true;
}

void buddyFree(PCB *p)
{
    if (p == NULL || p->mem_start < 0 || p->mem_block_size < 1)
    {
        return;
    }

    int start = p->mem_start;
    int block_size = p->mem_block_size;
    int k = orderForSize(block_size);

    if ((1 << k) != block_size || (start & (block_size - 1)) != 0 ||
        start + block_size > MEMORY_SIZE)
    {
        fprintf(stderr, "Warning: buddyFree received invalid block (%d, %d) for process %d.\n",
                start, block_size, p->data.id);
        return;
    }

    total_free_bytes += block_size;
    internal_frag_bytes -= (block_size - p->data.memsize);

    /* Merge repeatedly only with a free buddy of the exact same order */
    while (k < MAX_BUDDY_ORDER)
    {
        int buddy_start = start ^ (1 << k);
        if (!is_free_block[k][buddy_start >> k])
        {
            break;
        }
        if (!freeListRemove(k, buddy_start))
        {
            break;
        }
        if (buddy_start < start)
        {
            start = buddy_start;
        }
        k++;
    }

    if (!freeListInsertSorted(k, start))
    {
        fprintf(stderr, "Error: failed to re-insert freed buddy block (%d, order %d).\n", start, k);
    }

    p->mem_start = -1;
    p->mem_block_size = 0;
    p->mem_segment = NULL;
}

int buddyTotalFree(void)
{
    return total_free_bytes;
}

int buddyLargestFree(void)
{
    for (int k = MAX_BUDDY_ORDER; k >= 0; k--)
    {
        if (free_lists[k] != NULL)
        {
            return 1 << k;
        }
    }
    return 0;
}

int buddyInternalFrag(void)
{
    return internal_frag_bytes;
}

bool buddyIsAllFree(void)
{
    return (total_free_bytes == MEMORY_SIZE &&
            is_free_block[MAX_BUDDY_ORDER][0] &&
            free_lists[MAX_BUDDY_ORDER] != NULL &&
            free_lists[MAX_BUDDY_ORDER]->start == 0 &&
            free_lists[MAX_BUDDY_ORDER]->next == NULL);
}

void buddyDestroy(void)
{
    for (int k = 0; k < NUM_BUDDY_ORDERS; k++)
    {
        BuddyNode *curr = free_lists[k];
        while (curr != NULL)
        {
            BuddyNode *next = curr->next;
            free(curr);
            curr = next;
        }
        free_lists[k] = NULL;
    }
    memset(is_free_block, 0, sizeof(is_free_block));
    total_free_bytes = 0;
    internal_frag_bytes = 0;
}

/* Non-mutating check used by mem_swap.c: simulates freeing victims[0..victim_count-1]
 * and running XOR buddy coalescing on a temporary copy of is_free_block. */
bool buddyCanFitAfterFree(PCB *const *victims, int victim_count, int req_memsize)
{
    if (req_memsize < 1 || req_memsize > MEMORY_SIZE)
    {
        return false;
    }

    static bool tmp_free[NUM_BUDDY_ORDERS][MEMORY_SIZE];
    memcpy(tmp_free, is_free_block, sizeof(is_free_block));

    for (int i = 0; i < victim_count; i++)
    {
        const PCB *v = victims[i];
        if (v == NULL || v->mem_start < 0 || v->mem_block_size < 1)
        {
            continue;
        }

        int start = v->mem_start;
        int block_size = v->mem_block_size;
        int k = orderForSize(block_size);
        if ((1 << k) != block_size || (start & (block_size - 1)) != 0 ||
            start + block_size > MEMORY_SIZE)
        {
            continue;
        }

        /* Skip duplicate victim entries */
        bool is_dup = false;
        for (int prev = 0; prev < i; prev++)
        {
            if (victims[prev] == v)
            {
                is_dup = true;
                break;
            }
        }
        if (is_dup || tmp_free[k][start >> k])
        {
            continue;
        }

        while (k < MAX_BUDDY_ORDER)
        {
            int buddy_start = start ^ (1 << k);
            if (!tmp_free[k][buddy_start >> k])
            {
                break;
            }
            tmp_free[k][buddy_start >> k] = false;
            if (buddy_start < start)
            {
                start = buddy_start;
            }
            k++;
        }
        tmp_free[k][start >> k] = true;
    }

    int needed_order = orderForSize(req_memsize);
    for (int j = needed_order; j <= MAX_BUDDY_ORDER; j++)
    {
        int count = MEMORY_SIZE >> j;
        for (int idx = 0; idx < count; idx++)
        {
            if (tmp_free[j][idx])
            {
                return true;
            }
        }
    }
    return false;
}
