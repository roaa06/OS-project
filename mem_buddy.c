#include "memory.h"

#define MAX_BUDDY_ORDER 10
#define NUM_BUDDY_ORDERS (MAX_BUDDY_ORDER + 1)

typedef struct BuddyNode
{
    int start;
    struct BuddyNode *next;
} BuddyNode;

static BuddyNode *free_lists[NUM_BUDDY_ORDERS];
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

static void insertFreeBlock(int order, int start)
{
    BuddyNode *node = (BuddyNode *)malloc(sizeof(BuddyNode));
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
}

static int popLowestFreeBlock(int order)
{
    BuddyNode *node = free_lists[order];
    if (node == NULL)
    {
        return -1;
    }
    int start = node->start;
    free_lists[order] = node->next;
    free(node);
    return start;
}

static bool removeFreeBlock(int order, int start)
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
    insertFreeBlock(MAX_BUDDY_ORDER, 0);
    total_free_bytes = MEMORY_SIZE;
    internal_frag_bytes = 0;
}

bool buddyAllocate(PCB *p)
{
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

    int start = popLowestFreeBlock(found_order);
    int cur_order = found_order;
    while (cur_order > needed_order)
    {
        cur_order--;
        insertFreeBlock(cur_order, start + (1 << cur_order));
    }

    int block_size = 1 << needed_order;
    p->mem_start = start;
    p->mem_block_size = block_size;

    total_free_bytes -= block_size;
    internal_frag_bytes += (block_size - p->data.memsize);
    return true;
}

void buddyFree(PCB *p)
{
    if (p->mem_start < 0 || p->mem_block_size < 1)
    {
        return;
    }

    int start = p->mem_start;
    int block_size = p->mem_block_size;
    int order = orderForSize(block_size);

    total_free_bytes += block_size;
    internal_frag_bytes -= (block_size - p->data.memsize);

    // Merge only with an adjacent free block that is the exact buddy at this order
    while (order < MAX_BUDDY_ORDER)
    {
        int buddy_start = start ^ (1 << order);
        if (!removeFreeBlock(order, buddy_start))
        {
            break;
        }
        if (buddy_start < start)
        {
            start = buddy_start;
        }
        order++;
    }

    insertFreeBlock(order, start);

    p->mem_start = -1;
    p->mem_block_size = 0;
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
    total_free_bytes = 0;
    internal_frag_bytes = 0;
}

// Simulate freeing victims + merging buddies without changing the real free lists
bool buddyCanFitWithVictims(PCB *victims[], int victim_count, int req_size)
{
    int starts[MEMORY_SIZE];
    int orders[MEMORY_SIZE];
    int n = 0;

    for (int k = 0; k <= MAX_BUDDY_ORDER; k++)
    {
        for (BuddyNode *curr = free_lists[k]; curr != NULL; curr = curr->next)
        {
            starts[n] = curr->start;
            orders[n] = k;
            n++;
        }
    }

    for (int i = 0; i < victim_count; i++)
    {
        starts[n] = victims[i]->mem_start;
        orders[n] = orderForSize(victims[i]->mem_block_size);
        n++;
    }

    // Merge matching buddy pairs bottom-up by order
    for (int k = 0; k < MAX_BUDDY_ORDER; k++)
    {
        for (int i = 0; i < n; i++)
        {
            if (orders[i] != k)
            {
                continue;
            }
            int buddy_start = starts[i] ^ (1 << k);
            for (int j = i + 1; j < n; j++)
            {
                if (orders[j] == k && starts[j] == buddy_start)
                {
                    if (buddy_start < starts[i])
                    {
                        starts[i] = buddy_start;
                    }
                    orders[i] = k + 1;
                    orders[j] = -1;
                    break;
                }
            }
        }
    }

    int needed_order = orderForSize(req_size);
    for (int i = 0; i < n; i++)
    {
        if (orders[i] >= needed_order)
        {
            return true;
        }
    }
    return false;
}
