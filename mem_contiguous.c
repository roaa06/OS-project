#include "memory.h"

static MemSegment *seg_head = NULL;
static MemSegment *hole_root = NULL;
static int hole_policy = MEM_BEST_FIT;
static int total_free_bytes = 0;
static int next_search_start = 0;

static inline int avlHeight(const MemSegment *n)
{
    if (n != NULL)
    {
        return n->avl_height;
    }
    return 0;
}

static inline int avlMaxSize(const MemSegment *n)
{
    if (n != NULL)
    {
        return n->subtree_max_size;
    }
    return 0;
}

static void avlUpdate(MemSegment *n)
{
    int lh = avlHeight(n->avl_left);
    int rh = avlHeight(n->avl_right);
    if (lh > rh)
    {
        n->avl_height = lh + 1;
    }
    else
    {
        n->avl_height = rh + 1;
    }

    int max_sz = n->size;
    if (avlMaxSize(n->avl_left) > max_sz)
    {
        max_sz = avlMaxSize(n->avl_left);
    }
    if (avlMaxSize(n->avl_right) > max_sz)
    {
        max_sz = avlMaxSize(n->avl_right);
    }
    n->subtree_max_size = max_sz;
}

static MemSegment *rotateRight(MemSegment *y)
{
    MemSegment *x = y->avl_left;
    y->avl_left = x->avl_right;
    x->avl_right = y;
    avlUpdate(y);
    avlUpdate(x);
    return x;
}

static MemSegment *rotateLeft(MemSegment *x)
{
    MemSegment *y = x->avl_right;
    x->avl_right = y->avl_left;
    y->avl_left = x;
    avlUpdate(x);
    avlUpdate(y);
    return y;
}

static MemSegment *avlBalance(MemSegment *n)
{
    avlUpdate(n);
    int bf = avlHeight(n->avl_left) - avlHeight(n->avl_right);

    if (bf > 1)
    {
        if (avlHeight(n->avl_left->avl_left) < avlHeight(n->avl_left->avl_right))
        {
            n->avl_left = rotateLeft(n->avl_left);
        }
        return rotateRight(n);
    }
    if (bf < -1)
    {
        if (avlHeight(n->avl_right->avl_right) < avlHeight(n->avl_right->avl_left))
        {
            n->avl_right = rotateRight(n->avl_right);
        }
        return rotateLeft(n);
    }
    return n;
}

// Strict total order on free holes tailored to the active contiguous policy
static bool holeLess(const MemSegment *a, const MemSegment *b)
{
    if (hole_policy == MEM_BEST_FIT)
    {
        if (a->size != b->size)
        {
            return a->size < b->size;
        }
        return a->start < b->start;
    }
    if (hole_policy == MEM_WORST_FIT)
    {
        if (a->size != b->size)
        {
            return a->size > b->size;
        }
        return a->start < b->start;
    }
    // MEM_NEXT_FIT: ordered strictly by start address
    return a->start < b->start;
}

static MemSegment *avlInsertNode(MemSegment *root, MemSegment *node)
{
    if (root == NULL)
    {
        node->avl_left = NULL;
        node->avl_right = NULL;
        node->avl_height = 1;
        node->subtree_max_size = node->size;
        return node;
    }

    if (holeLess(node, root))
    {
        root->avl_left = avlInsertNode(root->avl_left, node);
    }
    else
    {
        root->avl_right = avlInsertNode(root->avl_right, node);
    }
    return avlBalance(root);
}

static MemSegment *avlRemoveNode(MemSegment *root, MemSegment *target)
{
    if (root == NULL)
    {
        return NULL;
    }

    if (target != root)
    {
        if (holeLess(target, root))
        {
            root->avl_left = avlRemoveNode(root->avl_left, target);
        }
        else
        {
            root->avl_right = avlRemoveNode(root->avl_right, target);
        }
        return avlBalance(root);
    }

    if (root->avl_left == NULL || root->avl_right == NULL)
    {
        MemSegment *child = root->avl_right;
        if (root->avl_left != NULL)
        {
            child = root->avl_left;
        }
        root->avl_left = NULL;
        root->avl_right = NULL;
        root->avl_height = 0;
        root->subtree_max_size = 0;
        return child;
    }

    // Intrusive deletion: swap with inorder successor rather than copying fields
    MemSegment *succ = root->avl_right;
    while (succ->avl_left != NULL)
    {
        succ = succ->avl_left;
    }

    MemSegment *new_right = avlRemoveNode(root->avl_right, succ);
    succ->avl_left = root->avl_left;
    succ->avl_right = new_right;

    root->avl_left = NULL;
    root->avl_right = NULL;
    root->avl_height = 0;
    root->subtree_max_size = 0;

    return avlBalance(succ);
}

void contigInsertHole(MemSegment *hole)
{
    if (hole != NULL && hole->is_free)
    {
        hole_root = avlInsertNode(hole_root, hole);
    }
}

void contigRemoveHole(MemSegment *hole)
{
    if (hole != NULL && hole->is_free)
    {
        hole_root = avlRemoveNode(hole_root, hole);
    }
}

void contigInit(int policy)
{
    contigDestroy();
    hole_policy = policy;

    MemSegment *initial = (MemSegment *)malloc(sizeof(MemSegment));
    initial->start = 0;
    initial->size = MEMORY_SIZE;
    initial->is_free = true;
    initial->pid = -1;
    initial->owner = NULL;
    initial->prev = NULL;
    initial->next = NULL;
    initial->avl_left = NULL;
    initial->avl_right = NULL;
    initial->avl_height = 1;
    initial->subtree_max_size = MEMORY_SIZE;

    seg_head = initial;
    hole_root = initial;
    total_free_bytes = MEMORY_SIZE;
    next_search_start = 0;
}

static MemSegment *findBestFit(int req_size)
{
    MemSegment *curr = hole_root;
    MemSegment *best = NULL;

    while (curr != NULL)
    {
        if (curr->size >= req_size)
        {
            best = curr;
            curr = curr->avl_left;
        }
        else
        {
            curr = curr->avl_right;
        }
    }
    return best;
}

static MemSegment *findWorstFit(int req_size)
{
    MemSegment *curr = hole_root;
    if (curr == NULL)
    {
        return NULL;
    }
    while (curr->avl_left != NULL)
    {
        curr = curr->avl_left;
    }
    if (curr->size >= req_size)
    {
        return curr;
    }
    return NULL;
}

static MemSegment *findFirstAtOrAfter(MemSegment *node, int cursor, int req_size)
{
    if (node == NULL || node->subtree_max_size < req_size)
    {
        return NULL;
    }

    if (node->start >= cursor)
    {
        MemSegment *left_res = findFirstAtOrAfter(node->avl_left, cursor, req_size);
        if (left_res != NULL)
        {
            return left_res;
        }
        if (node->size >= req_size)
        {
            return node;
        }
    }
    return findFirstAtOrAfter(node->avl_right, cursor, req_size);
}

static MemSegment *findFirstFromZero(MemSegment *node, int req_size)
{
    if (node == NULL || node->subtree_max_size < req_size)
    {
        return NULL;
    }

    MemSegment *left_res = findFirstFromZero(node->avl_left, req_size);
    if (left_res != NULL)
    {
        return left_res;
    }
    if (node->size >= req_size)
    {
        return node;
    }
    return findFirstFromZero(node->avl_right, req_size);
}

static MemSegment *findNextFit(int req_size)
{
    MemSegment *hole = findFirstAtOrAfter(hole_root, next_search_start, req_size);
    if (hole != NULL)
    {
        return hole;
    }
    return findFirstFromZero(hole_root, req_size);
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

    contigRemoveHole(hole);
    total_free_bytes -= req;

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
        rest->avl_left = NULL;
        rest->avl_right = NULL;
        rest->avl_height = 0;
        rest->subtree_max_size = 0;

        if (hole->next != NULL)
        {
            hole->next->prev = rest;
        }
        hole->next = rest;
        hole->size = req;

        contigInsertHole(rest);
    }

    hole->is_free = false;
    hole->pid = p->data.id;
    hole->owner = p;

    p->mem_start = hole->start;
    p->mem_block_size = req;
    p->mem_seg = hole;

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

// Merges a hole (already in the AVL tree) with free adjacent neighbors so holes always stay maximal
MemSegment *contigMergeHole(MemSegment *hole)
{
    if (hole == NULL || !hole->is_free)
    {
        return hole;
    }

    if (hole->next != NULL && hole->next->is_free)
    {
        MemSegment *nxt = hole->next;
        contigRemoveHole(hole);
        contigRemoveHole(nxt);

        hole->size += nxt->size;
        hole->next = nxt->next;
        if (nxt->next != NULL)
        {
            nxt->next->prev = hole;
        }
        free(nxt);
        contigInsertHole(hole);
    }

    if (hole->prev != NULL && hole->prev->is_free)
    {
        MemSegment *prv = hole->prev;
        contigRemoveHole(prv);
        contigRemoveHole(hole);

        prv->size += hole->size;
        prv->next = hole->next;
        if (hole->next != NULL)
        {
            hole->next->prev = prv;
        }
        free(hole);
        hole = prv;
        contigInsertHole(hole);
    }

    return hole;
}

void contigFree(PCB *p)
{
    MemSegment *target = (MemSegment *)p->mem_seg;
    if (target == NULL)
    {
        for (MemSegment *curr = seg_head; curr != NULL; curr = curr->next)
        {
            if (!curr->is_free && curr->pid == p->data.id)
            {
                target = curr;
                break;
            }
        }
    }

    if (target != NULL && !target->is_free)
    {
        total_free_bytes += target->size;
        target->is_free = true;
        target->pid = -1;
        target->owner = NULL;
        contigInsertHole(target);
        contigMergeHole(target);
    }

    p->mem_seg = NULL;
    p->mem_start = -1;
    p->mem_block_size = 0;
}

int contigTotalFree(void)
{
    return total_free_bytes;
}

int contigLargestFree(void)
{
    if (hole_root != NULL)
    {
        return hole_root->subtree_max_size;
    }
    return 0;
}

bool contigIsAllFree(void)
{
    return (seg_head != NULL && seg_head->next == NULL && seg_head->is_free && seg_head->start == 0 && seg_head->size == MEMORY_SIZE);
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
    hole_root = NULL;
    total_free_bytes = 0;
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
