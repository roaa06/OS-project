/*
 * Standalone allocator test driver (no clock, no IPC).
 * Builds with:
 *   gcc test_memory.c memory.c mem_contiguous.c mem_buddy.c mem_bonus.c mem_swap.c -o test_memory.out
 */

#include "memory.h"
#include <assert.h>

static PCB makePCB(int id, int memsize)
{
    PCB p;
    memset(&p, 0, sizeof(PCB));
    p.data.id = id;
    p.data.memsize = memsize;
    p.mem_start = -1;
    p.mem_block_size = 0;
    p.mem_segment = NULL;
    return p;
}

static void checkContigHolesAndTies(void)
{
    int policies[3] = { MEM_BEST_FIT, MEM_WORST_FIT, MEM_NEXT_FIT };
    int expected[3] = { 250, 550, 0 };
    int expected_ext[3] = { 170, 250, 170 };

    for (int i = 0; i < 3; i++)
    {
        memInit(policies[i], BONUS_NONE, NULL);
        PCB p1 = makePCB(1, 150), p2 = makePCB(2, 100), p3 = makePCB(3, 100);
        PCB p4 = makePCB(4, 200), p5 = makePCB(5, 250), p6 = makePCB(6, 224);
        assert(memAllocate(&p1, 1) && memAllocate(&p2, 1) && memAllocate(&p3, 1));
        assert(memAllocate(&p4, 1) && memAllocate(&p5, 1) && memAllocate(&p6, 1));
        memFree(&p1, 2);
        memFree(&p3, 3);
        memFree(&p5, 4);

        PCB p7 = makePCB(7, 80);
        assert(memAllocate(&p7, 5) && p7.mem_start == expected[i]);
        assert(memInternalFrag() == 0);
        assert(memExternalFrag() == expected_ext[i]);

        memFree(&p7, 6);
        memFree(&p2, 6);
        memFree(&p4, 6);
        memFree(&p6, 6);
        assert(memIsAllFree());
        memDestroy();
    }

    /* Equal-size tie-break -> lowest address */
    int tie_policies[2] = { MEM_BEST_FIT, MEM_WORST_FIT };
    for (int i = 0; i < 2; i++)
    {
        memInit(tie_policies[i], BONUS_NONE, NULL);
        PCB a = makePCB(1, 200), b = makePCB(2, 200), c = makePCB(3, 200);
        PCB d = makePCB(4, 200), e = makePCB(5, 224);
        assert(memAllocate(&a, 1) && memAllocate(&b, 1) && memAllocate(&c, 1));
        assert(memAllocate(&d, 1) && memAllocate(&e, 1));
        memFree(&c, 2);
        memFree(&a, 3);
        PCB f = makePCB(6, 100);
        assert(memAllocate(&f, 4) && f.mem_start == 0);
        memDestroy();
    }
    printf("[PASS] Contiguous hole selection (Best=250, Worst=550, Next=0) & tie-break\n");
}

static void checkBuddyRules(void)
{
    memInit(MEM_BUDDY, BONUS_NONE, NULL);
    PCB a = makePCB(1, 200), b = makePCB(2, 170);
    assert(memAllocate(&a, 1) && a.mem_start == 0 && a.mem_block_size == 256);
    assert(memAllocate(&b, 3) && b.mem_start == 256 && b.mem_block_size == 256);
    assert(memInternalFrag() == 142);
    memFree(&a, 7);
    memFree(&b, 11);
    assert(memIsAllFree());

    /* Sizes 1, 64, 129, 256 */
    PCB s1 = makePCB(1, 1), s2 = makePCB(2, 64), s3 = makePCB(3, 129), s4 = makePCB(4, 256);
    assert(memAllocate(&s1, 1) && s1.mem_start == 0 && s1.mem_block_size == 1);
    assert(memAllocate(&s2, 1) && s2.mem_start == 64 && s2.mem_block_size == 64);
    assert(memAllocate(&s3, 1) && s3.mem_start == 256 && s3.mem_block_size == 256);
    assert(memAllocate(&s4, 1) && s4.mem_start == 512 && s4.mem_block_size == 256);
    assert(memInternalFrag() == 127);
    memFree(&s1, 2);
    memFree(&s2, 2);
    memFree(&s3, 2);
    memFree(&s4, 2);
    assert(memIsAllFree());

    /* Non-buddy adjacent blocks stay apart */
    PCB q1 = makePCB(1, 256), q2 = makePCB(2, 256), q3 = makePCB(3, 256), q4 = makePCB(4, 256);
    assert(memAllocate(&q1, 1) && memAllocate(&q2, 1) && memAllocate(&q3, 1) && memAllocate(&q4, 1));
    memFree(&q2, 2);
    memFree(&q3, 2);
    assert(memTotalFree() == 512 && memLargestFree() == 256 && memExternalFrag() == 256);
    memDestroy();
    printf("[PASS] Buddy rounding, split chain, non-buddy isolation & merge\n");
}

static void checkCompactionAndSwap(void)
{
    /* Window (200 B) vs Full (624 B) compaction */
    for (int mode = 0; mode < 2; mode++)
    {
        int bmode = (mode == 0) ? BONUS_COMPACT : BONUS_COMPACT_FULL;
        memInit(MEM_WORST_FIT, bmode, NULL);
        PCB p1 = makePCB(1, 200), p2 = makePCB(2, 200), p3 = makePCB(3, 200);
        PCB p4 = makePCB(4, 200), p5 = makePCB(5, 224), p6 = makePCB(6, 250);
        assert(memAllocate(&p1, 1) && memAllocate(&p2, 1) && memAllocate(&p3, 1));
        assert(memAllocate(&p4, 1) && memAllocate(&p5, 1));
        memFree(&p1, 2);
        memFree(&p3, 3);
        assert(memAllocate(&p6, 4));
        int comp = 0, blk = 0, bytes = 0;
        bool full = false;
        memGetCompactionStats(&comp, &blk, &bytes, &full);
        assert(comp == 1 && bytes == (mode == 0 ? 200 : 624));
        assert(blk == (mode == 0 ? 1 : 3) && full == (mode == 1));
        memDestroy();
        remove("bonus.log");
    }

    /* Swapping anti-thrashing guard and pair selection */
    memInit(MEM_BUDDY, BONUS_SWAP, NULL);
    PCB b1 = makePCB(1, 256), b2 = makePCB(2, 256), b3 = makePCB(3, 256), b4 = makePCB(4, 256);
    assert(memAllocate(&b1, 1) && memAllocate(&b2, 1) && memAllocate(&b3, 1) && memAllocate(&b4, 1));
    PCB waiter = makePCB(5, 256);
    PCB *cands[4] = { &b4, &b3, &b2, &b1 };
    int entries[4] = { 1, 1, 1, 1 };
    int out[2];
    assert(memSelectSwapVictims(&waiter, cands, entries, 4, 4, out, 2) == 0);
    assert(memSelectSwapVictims(&waiter, cands, entries, 4, 6, out, 2) == 1 && out[0] == 0);
    memDestroy();
    printf("[PASS] Compaction (window 200 B vs full 624 B) & swapping guard\n");
}

int main(void)
{
    checkContigHolesAndTies();
    checkBuddyRules();
    checkCompactionAndSwap();
    printf("ALL STANDALONE test_memory CHECKS PASSED!\n");
    return 0;
}
