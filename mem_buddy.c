#include "memory.h"

#define MAX_BUDDY_ORDER 30
#define NUM_BUDDY_ORDERS (MAX_BUDDY_ORDER + 1)

typedef struct BuddyNode
{
    int start;
    int height;
    struct BuddyNode *left;
    struct BuddyNode *right;
} BuddyNode;

static BuddyNode *free_trees[NUM_BUDDY_ORDERS];
static unsigned long long nonempty_orders = 0;
static int free_block_count = 0;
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

static inline int bHeight(const BuddyNode *n)
{
    if (n != NULL)
    {
        return n->height;
    }
    return 0;
}

static void bUpdate(BuddyNode *n)
{
    int lh = bHeight(n->left);
    int rh = bHeight(n->right);
    if (lh > rh)
    {
        n->height = lh + 1;
    }
    else
    {
        n->height = rh + 1;
    }
}

static BuddyNode *bRotateRight(BuddyNode *y)
{
    BuddyNode *x = y->left;
    y->left = x->right;
    x->right = y;
    bUpdate(y);
    bUpdate(x);
    return x;
}

static BuddyNode *bRotateLeft(BuddyNode *x)
{
    BuddyNode *y = x->right;
    x->right = y->left;
    y->left = x;
    bUpdate(x);
    bUpdate(y);
    return y;
}

static BuddyNode *bBalance(BuddyNode *n)
{
    bUpdate(n);
    int bf = bHeight(n->left) - bHeight(n->right);
    if (bf > 1)
    {
        if (bHeight(n->left->left) < bHeight(n->left->right))
        {
            n->left = bRotateLeft(n->left);
        }
        return bRotateRight(n);
    }
    if (bf < -1)
    {
        if (bHeight(n->right->right) < bHeight(n->right->left))
        {
            n->right = bRotateRight(n->right);
        }
        return bRotateLeft(n);
    }
    return n;
}

static BuddyNode *bInsertNode(BuddyNode *root, int start)
{
    if (root == NULL)
    {
        BuddyNode *node = (BuddyNode *)malloc(sizeof(BuddyNode));
        node->start = start;
        node->height = 1;
        node->left = NULL;
        node->right = NULL;
        return node;
    }

    if (start < root->start)
    {
        root->left = bInsertNode(root->left, start);
    }
    else
    {
        root->right = bInsertNode(root->right, start);
    }
    return bBalance(root);
}

static BuddyNode *bRemoveMin(BuddyNode *root, int *out_start)
{
    if (root->left == NULL)
    {
        *out_start = root->start;
        BuddyNode *right = root->right;
        free(root);
        return right;
    }
    root->left = bRemoveMin(root->left, out_start);
    return bBalance(root);
}

static BuddyNode *bRemoveNode(BuddyNode *root, int start, bool *removed)
{
    if (root == NULL)
    {
        return NULL;
    }

    if (start < root->start)
    {
        root->left = bRemoveNode(root->left, start, removed);
        if (*removed)
        {
            return bBalance(root);
        }
        return root;
    }
    if (start > root->start)
    {
        root->right = bRemoveNode(root->right, start, removed);
        if (*removed)
        {
            return bBalance(root);
        }
        return root;
    }

    *removed = true;
    if (root->left == NULL || root->right == NULL)
    {
        BuddyNode *child = root->right;
        if (root->left != NULL)
        {
            child = root->left;
        }
        free(root);
        return child;
    }

    int succ_start = 0;
    root->right = bRemoveMin(root->right, &succ_start);
    root->start = succ_start;
    return bBalance(root);
}

static void insertFreeBlock(int order, int start)
{
    free_trees[order] = bInsertNode(free_trees[order], start);
    nonempty_orders |= (1ULL << order);
    free_block_count++;
}

static int popLowestFreeBlock(int order)
{
    if (free_trees[order] == NULL)
    {
        return -1;
    }
    int start = 0;
    free_trees[order] = bRemoveMin(free_trees[order], &start);
    if (free_trees[order] == NULL)
    {
        nonempty_orders &= ~(1ULL << order);
    }
    free_block_count--;
    return start;
}

static bool removeFreeBlock(int order, int start)
{
    bool removed = false;
    free_trees[order] = bRemoveNode(free_trees[order], start, &removed);
    if (removed)
    {
        if (free_trees[order] == NULL)
        {
            nonempty_orders &= ~(1ULL << order);
        }
        free_block_count--;
    }
    return removed;
}

void buddyInit(void)
{
    buddyDestroy();

    // Supports any MEMORY_SIZE (power of 2 or arbitrary) by decomposing into maximal aligned blocks
    int addr = 0;
    int remaining = MEMORY_SIZE;
    for (int k = MAX_BUDDY_ORDER; k >= 0; k--)
    {
        int blk = 1 << k;
        if (remaining >= blk)
        {
            insertFreeBlock(k, addr);
            addr += blk;
            remaining -= blk;
        }
    }
    total_free_bytes = MEMORY_SIZE;
    internal_frag_bytes = 0;
}

bool buddyAllocate(PCB *p)
{
    int needed_order = orderForSize(p->data.memsize);
    unsigned long long avail_mask = nonempty_orders & (~0ULL << needed_order);
    if (avail_mask == 0)
    {
        return false;
    }

    int found_order = __builtin_ctzll(avail_mask);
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

    // Merge only with an adjacent free block that is the exact buddy within memory bounds
    while (order < MAX_BUDDY_ORDER)
    {
        int size = 1 << order;
        int buddy_start = start ^ size;
        if (buddy_start + size > MEMORY_SIZE || !removeFreeBlock(order, buddy_start))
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
    if (nonempty_orders == 0)
    {
        return 0;
    }
    int top_order = 63 - __builtin_clzll(nonempty_orders);
    return 1 << top_order;
}

int buddyInternalFrag(void)
{
    return internal_frag_bytes;
}

bool buddyIsAllFree(void)
{
    return total_free_bytes == MEMORY_SIZE;
}

static void bFreeTree(BuddyNode *node)
{
    if (node == NULL)
    {
        return;
    }
    bFreeTree(node->left);
    bFreeTree(node->right);
    free(node);
}

void buddyDestroy(void)
{
    for (int k = 0; k < NUM_BUDDY_ORDERS; k++)
    {
        bFreeTree(free_trees[k]);
        free_trees[k] = NULL;
    }
    nonempty_orders = 0;
    free_block_count = 0;
    total_free_bytes = 0;
    internal_frag_bytes = 0;
}

static void collectTreeBlocks(const BuddyNode *node, int order, int starts[], int orders[], int *idx)
{
    if (node == NULL)
    {
        return;
    }
    collectTreeBlocks(node->left, order, starts, orders, idx);
    starts[*idx] = node->start;
    orders[*idx] = order;
    (*idx)++;
    collectTreeBlocks(node->right, order, starts, orders, idx);
}

// Simulate freeing victims + merging buddies without changing the real free trees
bool buddyCanFitWithVictims(PCB *victims[], int victim_count, int req_size)
{
    int cap = free_block_count + victim_count;
    if (cap <= 0)
    {
        return false;
    }

    int *starts = (int *)malloc((size_t)cap * sizeof(int));
    int *orders = (int *)malloc((size_t)cap * sizeof(int));
    int n = 0;

    unsigned long long mask = nonempty_orders;
    while (mask != 0)
    {
        int k = __builtin_ctzll(mask);
        collectTreeBlocks(free_trees[k], k, starts, orders, &n);
        mask &= (mask - 1);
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
    bool fits = false;
    for (int i = 0; i < n; i++)
    {
        if (orders[i] >= needed_order)
        {
            fits = true;
            break;
        }
    }

    free(starts);
    free(orders);
    return fits;
}
