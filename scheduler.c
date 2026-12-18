#include <errno.h>
#include <stdarg.h>
#include "headers.h"
#include "memory.h"

int chosen_algo = 1;
int total_processes = 0;
int completed_processes = 0;
int quantum = 3;
int context_switch_time = 1;
int mem_policy = MEM_WORST_FIT;
int bonus_mode = BONUS_NONE;
bool enable_stats = false;
bool mem_initialized = false;
int msg_queue_id = -1;

FILE *log_file = NULL;
FILE *memory_log_file = NULL;
FILE *stats_file = NULL;
FILE *bonus_log_file = NULL;

PCB all_pcbs[MAX_PROCESSES];
int all_pcb_count = 0;
/* Simulation time each process last entered memory (arrival, scan, swap admission, or swap-in) */
int last_mem_entry_time[MAX_PROCESSES];

typedef struct QueueNode
{
    PCB *pcb;
    struct QueueNode *next;
} QueueNode;

QueueNode *ready_head = NULL;
QueueNode *ready_tail = NULL;
int ready_count = 0;

/* Memory wait queue (Phase 2, RR only): kept in (arrival_time, id) order */
QueueNode *mem_wait_head = NULL;
QueueNode *mem_wait_tail = NULL;
int mem_wait_count = 0;

/* Swapped-out list (Bonus 2 swapping, RR only): kept in (arrival_time, id) order */
QueueNode *swapped_head = NULL;
QueueNode *swapped_tail = NULL;
int swapped_count = 0;

/* Memory and swap diagnostics (for bonus.perf and evaluation) */
int failed_allocations = 0;
int max_mem_wait_queue_len = 0;
int total_mem_wait_time = 0;
int max_mem_wait_time = 0;
int queued_admissions_count = 0;
int total_swaps = 0;
int total_bytes_swapped = 0;
long long external_frag_sum = 0;
int external_frag_samples = 0;

PCB *blocked_queue[MAX_PROCESSES];
int blocked_count = 0;

PCB *running_pcb = NULL;
PCB *switching_to_pcb = NULL;
int cs_remaining = 0;
int quantum_remaining = 0;
bool cpu_was_idle = true;

// Signal notification counter for child termination sanity check
volatile sig_atomic_t termination_signals_received = 0;

void handleChildTermination(int sig)
{
    (void)sig;
    termination_signals_received++;
}

void clearQueueList(QueueNode **head, QueueNode **tail, int *count)
{
    while (*head != NULL)
    {
        QueueNode *temp = *head;
        *head = (*head)->next;
        free(temp);
    }
    *tail = NULL;
    *count = 0;
}

void clearReadyQueue(void)
{
    clearQueueList(&ready_head, &ready_tail, &ready_count);
}

void clearMemWaitQueue(void)
{
    clearQueueList(&mem_wait_head, &mem_wait_tail, &mem_wait_count);
}

void clearSwappedList(void)
{
    clearQueueList(&swapped_head, &swapped_tail, &swapped_count);
}

void closeAllResources(void)
{
    if (mem_initialized)
    {
        memDestroy();
        mem_initialized = false;
    }
    if (memory_log_file != NULL)
    {
        fclose(memory_log_file);
        memory_log_file = NULL;
    }
    if (stats_file != NULL)
    {
        fclose(stats_file);
        stats_file = NULL;
    }
    if (bonus_log_file != NULL)
    {
        fclose(bonus_log_file);
        bonus_log_file = NULL;
    }
    if (log_file != NULL)
    {
        fclose(log_file);
        log_file = NULL;
    }
}

void fatalError(const char *msg)
{
    fprintf(stderr, "Fatal Error: %s\n", msg);
    clearReadyQueue();
    clearMemWaitQueue();
    clearSwappedList();
    closeAllResources();
    if (shmaddr != NULL)
    {
        destroyClk(true);
    }
    exit(1);
}

int pcbIndex(const PCB *p)
{
    if (p < all_pcbs || p >= all_pcbs + all_pcb_count)
    {
        fatalError("Invalid PCB pointer passed to pcbIndex.");
    }
    return (int)(p - all_pcbs);
}

bool comesBeforeInMemOrder(const PCB *a, const PCB *b)
{
    if (a->data.arrival_time != b->data.arrival_time)
    {
        return a->data.arrival_time < b->data.arrival_time;
    }
    return a->data.id < b->data.id;
}

int compareProcessData(const void *a, const void *b)
{
    const ProcessData *p1 = (const ProcessData *)a;
    const ProcessData *p2 = (const ProcessData *)b;
    if (p1->arrival_time != p2->arrival_time)
    {
        return p1->arrival_time - p2->arrival_time;
    }
    return p1->id - p2->id;
}

void logBonusEvent(const char *fmt, ...)
{
    if (bonus_log_file == NULL)
    {
        return;
    }
    va_list args;
    va_start(args, fmt);
    vfprintf(bonus_log_file, fmt, args);
    va_end(args);
    fflush(bonus_log_file);
}

bool parseStrictInt(const char *s, int *out)
{
    if (s == NULL || s[0] == '\0')
    {
        return false;
    }
    char *end = NULL;
    errno = 0;
    long val = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0')
    {
        return false;
    }
    *out = (int)val;
    return true;
}

PCB *createPCB(const ProcessData *data)
{
    if (all_pcb_count >= MAX_PROCESSES)
    {
        fatalError("Process table capacity exceeded (MAX_PROCESSES).");
    }

    int idx = all_pcb_count++;
    PCB *p = &all_pcbs[idx];
    memset(p, 0, sizeof(PCB));

    p->data = *data;
    p->pid = -1;
    p->state = STATE_READY;
    p->remaining_time = data->runtime;
    p->execution_time = 0;
    p->wait_time = 0;
    p->start_time = -1;
    p->finish_time = -1;
    p->original_priority = data->priority;
    p->inherited_priority = -1;
    p->effective_priority = data->priority;
    p->consecutive_ready_time = 0;
    p->current_resource_idx = 0;
    p->holds_resource = false;
    p->held_resource_id[0] = '\0';

    /* Phase 2 memory management fields */
    p->mem_start = -1;
    p->mem_block_size = 0;
    p->mem_segment = NULL;
    p->swapped_out = false;

    last_mem_entry_time[idx] = -1;
    return p;
}

void sortedQueueInsert(QueueNode **head, QueueNode **tail, int *count, PCB *p)
{
    QueueNode *node = (QueueNode *)malloc(sizeof(QueueNode));
    if (!node)
    {
        fatalError("Memory allocation failed for sortedQueueInsert.");
    }
    node->pcb = p;
    node->next = NULL;

    /* Fast path: append to tail when already in (arrival_time, id) order */
    if (*tail == NULL)
    {
        *head = *tail = node;
    }
    else if (!comesBeforeInMemOrder(p, (*tail)->pcb))
    {
        (*tail)->next = node;
        *tail = node;
    }
    else
    {
        QueueNode *curr = *head;
        QueueNode *prev = NULL;
        while (curr != NULL && !comesBeforeInMemOrder(p, curr->pcb))
        {
            prev = curr;
            curr = curr->next;
        }
        node->next = curr;
        if (prev == NULL)
        {
            *head = node;
        }
        else
        {
            prev->next = node;
        }
        if (curr == NULL)
        {
            *tail = node;
        }
    }
    (*count)++;
}

void memWaitQueuePush(PCB *p)
{
    p->state = STATE_WAITING_MEMORY;
    sortedQueueInsert(&mem_wait_head, &mem_wait_tail, &mem_wait_count, p);
    if (mem_wait_count > max_mem_wait_queue_len)
    {
        max_mem_wait_queue_len = mem_wait_count;
    }
}

void swappedListInsertSorted(PCB *p)
{
    p->state = STATE_SWAPPED_OUT;
    p->swapped_out = true;
    sortedQueueInsert(&swapped_head, &swapped_tail, &swapped_count, p);
}

void unlinkQueueNode(QueueNode **head, QueueNode **tail, int *count,
                     QueueNode *prev, QueueNode *node)
{
    if (prev == NULL)
    {
        *head = node->next;
    }
    else
    {
        prev->next = node->next;
    }
    if (node == *tail)
    {
        *tail = prev;
    }
    free(node);
    (*count)--;
}

void recordWaitQueueAdmission(const PCB *p, int sim_time)
{
    int waited = sim_time - p->data.arrival_time;
    if (waited < 0)
    {
        waited = 0;
    }
    total_mem_wait_time += waited;
    if (waited > max_mem_wait_time)
    {
        max_mem_wait_time = waited;
    }
    queued_admissions_count++;
}

int countInMemoryProcesses(void)
{
    int count = 0;
    for (int i = 0; i < all_pcb_count; i++)
    {
        if (all_pcbs[i].mem_start != -1 &&
            all_pcbs[i].state != STATE_FINISHED &&
            !all_pcbs[i].swapped_out)
        {
            count++;
        }
    }
    return count;
}

typedef struct
{
    char id[MAX_RESOURCE_NAME_LEN];
    bool is_held;
    int holder_id;
} SysResource;

SysResource system_resources[MAX_PROCESSES * MAX_RESOURCES_PER_PROCESS];
int system_resource_count = 0;

SysResource *getOrCreateResource(const char *res_id)
{
    if (!res_id || res_id[0] == '\0')
    {
        return NULL;
    }
    for (int i = 0; i < system_resource_count; i++)
    {
        if (strcmp(system_resources[i].id, res_id) == 0)
        {
            return &system_resources[i];
        }
    }
    if (system_resource_count >= MAX_PROCESSES * MAX_RESOURCES_PER_PROCESS)
    {
        fatalError("system_resources capacity exceeded.");
    }
    SysResource *r = &system_resources[system_resource_count++];
    strncpy(r->id, res_id, MAX_RESOURCE_NAME_LEN - 1);
    r->id[MAX_RESOURCE_NAME_LEN - 1] = '\0';
    r->is_held = false;
    r->holder_id = -1;
    return r;
}

int getEffectivePriority(PCB *p)
{
    if (chosen_algo == ALGO_HPF_DEMOTION)
    {
        int waiting_time = p->consecutive_ready_time;
        int bonus = 0;
        if (waiting_time >= 20)
        {
            bonus = ((waiting_time - 20) / 5) + 1;
        }
        int effective_priority = p->original_priority - bonus;
        if (effective_priority < 0)
        {
            effective_priority = 0;
        }
        return effective_priority;
    }
    return p->original_priority;
}

int getActivePriority(PCB *p)
{
    int base_priority;
    if (chosen_algo == ALGO_HPF_DEMOTION)
    {
        base_priority = getEffectivePriority(p);
    }
    else
    {
        base_priority = p->original_priority;
    }
    p->effective_priority = base_priority;

    if (p->holds_resource && p->inherited_priority != -1)
    {
        if (p->inherited_priority < base_priority)
        {
            return p->inherited_priority;
        }
    }
    return base_priority;
}

void updateInheritedPriority(PCB *holder)
{
    if (!holder || !holder->holds_resource)
    {
        return;
    }

    int best_inherited = -1;
    for (int i = 0; i < blocked_count; i++)
    {
        PCB *b = blocked_queue[i];
        int resource_index = b->current_resource_idx;
        if (resource_index < b->data.resource_count &&
            strcmp(b->data.resources[resource_index].resource_id, holder->held_resource_id) == 0)
        {
            int priority = b->original_priority;
            if (best_inherited == -1 || priority < best_inherited)
            {
                best_inherited = priority;
            }
        }
    }
    holder->inherited_priority = best_inherited;
}

void readyQueuePush(PCB *p)
{
    QueueNode *node = (QueueNode *)malloc(sizeof(QueueNode));
    if (!node)
    {
        fatalError("Memory allocation failed for readyQueuePush.");
    }
    node->pcb = p;
    node->next = NULL;
    p->state = STATE_READY;

    if (ready_tail == NULL)
    {
        ready_head = ready_tail = node;
    }
    else
    {
        ready_tail->next = node;
        ready_tail = node;
    }
    ready_count++;
}

bool readyQueueRemove(PCB *target)
{
    QueueNode *curr = ready_head;
    QueueNode *prev = NULL;

    while (curr != NULL)
    {
        if (curr->pcb == target)
        {
            unlinkQueueNode(&ready_head, &ready_tail, &ready_count, prev, curr);
            return true;
        }
        prev = curr;
        curr = curr->next;
    }
    return false;
}

bool isBetterProcess(PCB *candidate, PCB *current_best)
{
    if (chosen_algo == ALGO_SJF)
    {
        if (candidate->data.runtime < current_best->data.runtime)
        {
            return true;
        }
        if (candidate->data.runtime == current_best->data.runtime)
        {
            if (candidate->data.arrival_time < current_best->data.arrival_time)
            {
                return true;
            }
            if (candidate->data.arrival_time == current_best->data.arrival_time &&
                candidate->data.id < current_best->data.id)
            {
                return true;
            }
        }
        return false;
    }
    else // HPF or HPF Demotion
    {
        int candidate_priority = getActivePriority(candidate);
        int best_priority = getActivePriority(current_best);

        if (candidate_priority < best_priority)
        {
            return true;
        }
        if (candidate_priority == best_priority)
        {
            if (candidate->data.id < current_best->data.id)
            {
                return true;
            }
        }
        return false;
    }
}

PCB *readyQueuePeekBest(void)
{
    if (ready_head == NULL)
    {
        return NULL;
    }
    if (chosen_algo == ALGO_RR)
    {
        return ready_head->pcb;
    }

    QueueNode *best_node = ready_head;
    QueueNode *curr = ready_head->next;

    while (curr != NULL)
    {
        if (isBetterProcess(curr->pcb, best_node->pcb))
        {
            best_node = curr;
        }
        curr = curr->next;
    }
    return best_node->pcb;
}

PCB *readyQueuePopBest(void)
{
    if (ready_head == NULL)
    {
        return NULL;
    }

    if (chosen_algo == ALGO_RR)
    {
        QueueNode *temp = ready_head;
        PCB *p = temp->pcb;
        ready_head = ready_head->next;
        if (ready_head == NULL)
        {
            ready_tail = NULL;
        }
        free(temp);
        ready_count--;
        return p;
    }

    QueueNode *best_node = ready_head;
    QueueNode *best_prev = NULL;
    QueueNode *curr = ready_head->next;
    QueueNode *prev = ready_head;

    while (curr != NULL)
    {
        if (isBetterProcess(curr->pcb, best_node->pcb))
        {
            best_node = curr;
            best_prev = prev;
        }

        prev = curr;
        curr = curr->next;
    }

    if (best_prev == NULL)
    {
        ready_head = best_node->next;
    }
    else
    {
        best_prev->next = best_node->next;
    }

    if (best_node == ready_tail)
    {
        ready_tail = best_prev;
    }

    PCB *p = best_node->pcb;
    free(best_node);
    ready_count--;
    return p;
}

void logProcessEvent(int current_time, PCB *p, const char *event_type)
{
    int wait = current_time - p->data.arrival_time - p->execution_time;
    p->wait_time = wait;

    if (strcmp(event_type, "finished") == 0)
    {
        int ta = current_time - p->data.arrival_time;
        double wta = (double)ta / p->data.runtime;
        fprintf(log_file, "At time %d process %d %s arr %d total %d remain %d wait %d TA %d WTA %.2f\n",
                current_time, p->data.id, event_type, p->data.arrival_time,
                p->data.runtime, p->remaining_time, wait, ta, wta);
    }
    else
    {
        fprintf(log_file, "At time %d process %d %s arr %d total %d remain %d wait %d\n",
                current_time, p->data.id, event_type, p->data.arrival_time,
                p->data.runtime, p->remaining_time, wait);
    }
    fflush(log_file);
}

void dispatchProcess(PCB *p, int current_time)
{
    p->consecutive_ready_time = 0;
    p->state = STATE_RUNNING;
    running_pcb = p;

    if (chosen_algo == ALGO_RR)
    {
        quantum_remaining = quantum;
    }

    if (p->pid == -1)
    {
        p->start_time = current_time;
        logProcessEvent(current_time, p, "started");

        pid_t pid = fork();
        if (pid == 0)
        {
            char runtime_str[16];
            sprintf(runtime_str, "%d", p->data.runtime);
            execl("./process.out", "process.out", runtime_str, NULL);
            perror("Error executing process.out");
            exit(-1);
        }
        p->pid = pid;
    }
    else
    {
        logProcessEvent(current_time, p, "resumed");
        if (p->pid != -1)
        {
            kill(p->pid, SIGCONT);
        }
    }
}

void stopProcess(PCB *p, int current_time)
{
    if (p && p->state == STATE_RUNNING)
    {
        p->state = STATE_STOPPED;
        logProcessEvent(current_time, p, "stopped");
        if (p->pid != -1)
        {
            kill(p->pid, SIGSTOP);
        }
    }
}

void scheduleNext(PCB *next, int current_time)
{
    if (context_switch_time == 0 || cpu_was_idle)
    {
        dispatchProcess(next, current_time);
        cpu_was_idle = false;
    }
    else
    {
        switching_to_pcb = next;
        cs_remaining = context_switch_time;
    }
}

typedef struct
{
    int cpu_utilization;
    double avg_wta;
    int avg_waiting;
    double std_wta;
} PerfMetrics;

void computePerfMetrics(int finish_time, PerfMetrics *out)
{
    int total_runtime = 0;
    double sum_wta = 0.0;
    int sum_wait = 0;

    for (int i = 0; i < all_pcb_count; i++)
    {
        PCB *p = &all_pcbs[i];
        total_runtime += p->data.runtime;

        int turnaround_time = p->finish_time - p->data.arrival_time;
        sum_wta += (double)turnaround_time / p->data.runtime;
        sum_wait += turnaround_time - p->data.runtime;
    }

    out->cpu_utilization = (finish_time > 0) ? (total_runtime * 100) / finish_time : 0;
    out->avg_wta = (all_pcb_count > 0) ? sum_wta / all_pcb_count : 0.0;
    out->avg_waiting = (all_pcb_count > 0) ? sum_wait / all_pcb_count : 0;

    double variance = 0.0;
    for (int i = 0; i < all_pcb_count; i++)
    {
        PCB *p = &all_pcbs[i];
        int turnaround_time = p->finish_time - p->data.arrival_time;
        double wta = (double)turnaround_time / p->data.runtime;
        variance += (wta - out->avg_wta) * (wta - out->avg_wta);
    }
    if (all_pcb_count > 0)
    {
        variance /= all_pcb_count;
    }
    out->std_wta = sqrt(variance);
}

void generatePerfReport(int finish_time)
{
    FILE *perf_file = fopen("scheduler.perf", "w");
    if (!perf_file)
    {
        perror("Error creating scheduler.perf");
        return;
    }

    PerfMetrics m;
    computePerfMetrics(finish_time, &m);

    fprintf(perf_file, "CPU utilization = %d%%\n", m.cpu_utilization);
    fprintf(perf_file, "Avg WTA = %.2f\n", m.avg_wta);
    fprintf(perf_file, "Avg Waiting = %d\n", m.avg_waiting);
    fprintf(perf_file, "Std WTA = %.2f\n", m.std_wta);

    fclose(perf_file);
}

void generateBonusPerf(int finish_time)
{
    FILE *pf = fopen("bonus.perf", "w");
    if (!pf)
    {
        perror("Error creating bonus.perf");
        return;
    }

    PerfMetrics m;
    computePerfMetrics(finish_time, &m);

    double avg_mem_wait_all = (all_pcb_count > 0) ? (double)total_mem_wait_time / all_pcb_count : 0.0;
    double avg_mem_wait_queued = (queued_admissions_count > 0)
                                     ? (double)total_mem_wait_time / queued_admissions_count
                                     : 0.0;
    double avg_ext_frag = (external_frag_samples > 0)
                              ? (double)external_frag_sum / external_frag_samples
                              : 0.0;

    if (bonus_mode == BONUS_COMPACT || bonus_mode == BONUS_COMPACT_FULL)
    {
        int compactions = 0;
        int blocks_moved = 0;
        int bytes_moved = 0;
        bool is_full = false;
        memGetCompactionStats(&compactions, &blocks_moved, &bytes_moved, &is_full);

        fprintf(pf, "Compaction mode = %s\n", is_full ? "full" : "window");
        fprintf(pf, "Compactions = %d\n", compactions);
        fprintf(pf, "Blocks moved = %d\n", blocks_moved);
        fprintf(pf, "Bytes moved = %d\n", bytes_moved);
    }
    else if (bonus_mode == BONUS_SWAP)
    {
        fprintf(pf, "Swaps = %d\n", total_swaps);
        fprintf(pf, "Bytes swapped = %d\n", total_bytes_swapped);
    }

    fprintf(pf, "Avg external frag = %.2f\n", avg_ext_frag);
    fprintf(pf, "Failed allocations = %d\n", failed_allocations);
    fprintf(pf, "Queued processes = %d\n", queued_admissions_count);
    fprintf(pf, "Avg mem wait (all) = %.2f\n", avg_mem_wait_all);
    fprintf(pf, "Avg mem wait (queued) = %.2f\n", avg_mem_wait_queued);
    fprintf(pf, "Max mem wait = %d\n", max_mem_wait_time);
    fprintf(pf, "Max wait queue length = %d\n", max_mem_wait_queue_len);
    fprintf(pf, "CPU utilization = %d%%\n", m.cpu_utilization);
    fprintf(pf, "Avg WTA = %.2f\n", m.avg_wta);
    fprintf(pf, "Avg Waiting = %d\n", m.avg_waiting);
    fprintf(pf, "Std WTA = %.2f\n", m.std_wta);

    fclose(pf);
}

/* ========================================================
 * Modular Phase Handlers
 * ======================================================== */

// Phase 1: Tick accounting (advances execution, quantum, and aging)
void tickAccounting(int sim_time)
{
    if (cs_remaining > 0)
    {
        cs_remaining--;
        if (cs_remaining == 0 && switching_to_pcb != NULL)
        {
            PCB *next = switching_to_pcb;
            switching_to_pcb = NULL;
            dispatchProcess(next, sim_time);
        }
    }
    else if (running_pcb != NULL)
    {
        running_pcb->execution_time++;
        running_pcb->remaining_time--;
        if (chosen_algo == ALGO_RR)
        {
            quantum_remaining--;
        }
    }

    // Consolidated single loop: advance waiting aging for all processes in ready queue
    for (QueueNode *curr = ready_head; curr != NULL; curr = curr->next)
    {
        curr->pcb->consecutive_ready_time++;
    }
}

void releaseHeldResource(PCB *curr)
{
    if (!curr || !curr->holds_resource)
    {
        return;
    }

    SysResource *res = getOrCreateResource(curr->held_resource_id);
    if (res)
    {
        res->is_held = false;
        res->holder_id = -1;
    }

    curr->holds_resource = false;
    curr->held_resource_id[0] = '\0';
    curr->inherited_priority = -1;

    int best_blocked_idx = -1;
    for (int i = 0; i < blocked_count; i++)
    {
        PCB *b = blocked_queue[i];
        int br_idx = b->current_resource_idx;
        if (br_idx < b->data.resource_count && res &&
            strcmp(b->data.resources[br_idx].resource_id, res->id) == 0)
        {
            if (best_blocked_idx == -1)
            {
                best_blocked_idx = i;
            }
            else
            {
                int p1 = b->original_priority;
                int p2 = blocked_queue[best_blocked_idx]->original_priority;
                if (p1 < p2 || (p1 == p2 && b->data.id < blocked_queue[best_blocked_idx]->data.id))
                {
                    best_blocked_idx = i;
                }
            }
        }
    }

    if (best_blocked_idx != -1)
    {
        PCB *unblocked = blocked_queue[best_blocked_idx];

        for (int i = best_blocked_idx; i < blocked_count - 1; i++)
        {
            blocked_queue[i] = blocked_queue[i + 1];
        }
        blocked_count--;
        blocked_queue[blocked_count] = NULL;

        if (res)
        {
            res->is_held = true;
            res->holder_id = unblocked->data.id;
            unblocked->holds_resource = true;
            strncpy(unblocked->held_resource_id, res->id, MAX_RESOURCE_NAME_LEN - 1);
            unblocked->held_resource_id[MAX_RESOURCE_NAME_LEN - 1] = '\0';
            updateInheritedPriority(unblocked);
        }

        readyQueuePush(unblocked);
    }
}

// Phase 2: HPF resource release & capture handling
void handleResources(int sim_time)
{
    if (chosen_algo < ALGO_HPF || running_pcb == NULL || cs_remaining > 0)
    {
        return;
    }

    PCB *curr = running_pcb;

    // Resource release
    if (curr->holds_resource)
    {
        int r_idx = curr->current_resource_idx;
        if (r_idx < curr->data.resource_count &&
            curr->execution_time == curr->data.resources[r_idx].release_time)
        {
            releaseHeldResource(curr);
            curr->current_resource_idx++;
        }
    }

    // Resource capture
    if (!curr->holds_resource && curr->current_resource_idx < curr->data.resource_count)
    {
        int r_idx = curr->current_resource_idx;
        if (curr->execution_time == curr->data.resources[r_idx].capture_time)
        {
            SysResource *res = getOrCreateResource(curr->data.resources[r_idx].resource_id);
            if (res && !res->is_held)
            {
                res->is_held = true;
                res->holder_id = curr->data.id;
                curr->holds_resource = true;
                strncpy(curr->held_resource_id, res->id, MAX_RESOURCE_NAME_LEN - 1);
                curr->held_resource_id[MAX_RESOURCE_NAME_LEN - 1] = '\0';
                updateInheritedPriority(curr);
            }
            else if (res)
            {
                stopProcess(curr, sim_time);
                curr->state = STATE_BLOCKED;
                if (blocked_count >= MAX_PROCESSES)
                {
                    fatalError("Blocked queue capacity exceeded (MAX_PROCESSES).");
                }
                blocked_queue[blocked_count++] = curr;
                running_pcb = NULL;

                for (int i = 0; i < all_pcb_count; i++)
                {
                    if (all_pcbs[i].data.id == res->holder_id)
                    {
                        updateInheritedPriority(&all_pcbs[i]);
                        break;
                    }
                }
            }
        }
    }
}

// Phase 3: Process finish handling (and memory free for RR)
void handleFinish(int sim_time, int *last_finish_time,
                  bool *memory_freed, bool *memory_event_occurred)
{
    if (running_pcb == NULL || cs_remaining > 0)
    {
        return;
    }

    PCB *curr = running_pcb;
    if (curr->remaining_time == 0)
    {
        int status;
        waitpid(curr->pid, &status, 0);

        curr->state = STATE_FINISHED;
        curr->finish_time = sim_time;
        *last_finish_time = sim_time;
        logProcessEvent(sim_time, curr, "finished");
        completed_processes++;

        if (chosen_algo >= ALGO_HPF && curr->holds_resource)
        {
            releaseHeldResource(curr);
        }
        else if (chosen_algo == ALGO_RR)
        {
            memFree(curr, sim_time);
            curr->mem_start = -1;
            curr->mem_block_size = 0;
            curr->mem_segment = NULL;
            *memory_freed = true;
            *memory_event_occurred = true;
        }

        running_pcb = NULL;
    }
}

// Phase 3.5: Scan memory wait queue once after memory is freed (RR only).
// In swap mode, performs a single combined scan with swapped-out processes,
// ordered by (original arrival_time, ascending id).
void scanMemoryWaitQueue(int sim_time, bool *memory_event_occurred)
{
    if (chosen_algo != ALGO_RR)
    {
        return;
    }

    QueueNode *w_curr = mem_wait_head;
    QueueNode *w_prev = NULL;

    if (bonus_mode != BONUS_SWAP)
    {
        while (w_curr != NULL)
        {
            QueueNode *next = w_curr->next;
            PCB *p = w_curr->pcb;

            if (memAllocate(p, sim_time))
            {
                unlinkQueueNode(&mem_wait_head, &mem_wait_tail, &mem_wait_count, w_prev, w_curr);
                last_mem_entry_time[pcbIndex(p)] = sim_time;
                recordWaitQueueAdmission(p, sim_time);
                readyQueuePush(p);
                *memory_event_occurred = true;
            }
            else
            {
                failed_allocations++;
                w_prev = w_curr;
            }
            w_curr = next;
        }
        return;
    }

    QueueNode *s_curr = swapped_head;
    QueueNode *s_prev = NULL;

    while (w_curr != NULL || s_curr != NULL)
    {
        bool pick_wait;
        if (s_curr == NULL)
        {
            pick_wait = true;
        }
        else if (w_curr == NULL)
        {
            pick_wait = false;
        }
        else
        {
            pick_wait = comesBeforeInMemOrder(w_curr->pcb, s_curr->pcb);
        }

        if (pick_wait)
        {
            QueueNode *next = w_curr->next;
            PCB *p = w_curr->pcb;

            if (memAllocate(p, sim_time))
            {
                unlinkQueueNode(&mem_wait_head, &mem_wait_tail, &mem_wait_count, w_prev, w_curr);
                last_mem_entry_time[pcbIndex(p)] = sim_time;
                recordWaitQueueAdmission(p, sim_time);
                readyQueuePush(p);
                *memory_event_occurred = true;
            }
            else
            {
                failed_allocations++;
                w_prev = w_curr;
            }
            w_curr = next;
        }
        else
        {
            QueueNode *next = s_curr->next;
            PCB *p = s_curr->pcb;

            if (memSwapInAllocate(p, sim_time))
            {
                unlinkQueueNode(&swapped_head, &swapped_tail, &swapped_count, s_prev, s_curr);
                p->swapped_out = false;
                last_mem_entry_time[pcbIndex(p)] = sim_time;
                logBonusEvent("At time %d swapped in %d bytes of process %d from %d to %d\n",
                              sim_time, p->data.memsize, p->data.id,
                              p->mem_start, p->mem_start + p->mem_block_size - 1);
                readyQueuePush(p);
                *memory_event_occurred = true;
            }
            else
            {
                failed_allocations++;
                s_prev = s_curr;
            }
            s_curr = next;
        }
    }
}

static bool has_pending_arrival = false;
static ProcessMessage pending_arrival_msg;
static ProcessData arrival_batch[MAX_PROCESSES];

// Phase 4: Receive arriving processes from IPC message queue (guarding against early clock arrivals)
void receiveArrivals(int sim_time, bool *memory_event_occurred)
{
    int batch_count = 0;

    if (has_pending_arrival)
    {
        if (pending_arrival_msg.process.arrival_time <= sim_time)
        {
            if (batch_count >= MAX_PROCESSES)
            {
                fatalError("Arrival batch capacity exceeded (MAX_PROCESSES).");
            }
            arrival_batch[batch_count++] = pending_arrival_msg.process;
            has_pending_arrival = false;
        }
        else
        {
            return;
        }
    }

    ProcessMessage msg;
    while (1)
    {
        ssize_t res = msgrcv(msg_queue_id, &msg, sizeof(ProcessData), 1, IPC_NOWAIT);
        if (res == -1)
        {
            if (errno == EINTR)
            {
                continue;
            }
            break;
        }

        if (msg.process.arrival_time > sim_time)
        {
            pending_arrival_msg = msg;
            has_pending_arrival = true;
            break;
        }

        if (batch_count >= MAX_PROCESSES)
        {
            fatalError("Arrival batch capacity exceeded (MAX_PROCESSES).");
        }
        arrival_batch[batch_count++] = msg.process;
    }

    if (batch_count > 1)
    {
        qsort(arrival_batch, batch_count, sizeof(ProcessData), compareProcessData);
    }

    for (int i = 0; i < batch_count; i++)
    {
        PCB *p = createPCB(&arrival_batch[i]);

        if (chosen_algo == ALGO_RR)
        {
            if (p->data.memsize < 1 || p->data.memsize > MEMORY_SIZE)
            {
                fatalError("Process memsize is out of valid range (1..1024).");
            }

            if (memAllocate(p, sim_time))
            {
                last_mem_entry_time[pcbIndex(p)] = sim_time;
                readyQueuePush(p);
                *memory_event_occurred = true;
            }
            else
            {
                failed_allocations++;
                memWaitQueuePush(p);
            }
        }
        else
        {
            readyQueuePush(p);
        }
    }
}

/* Build candidate array ordered from ready queue tail toward head
 * (furthest future run first). Running and switching processes are not
 * in the ready queue; guard defensively against them as well. */
int buildSwapCandidates(PCB *candidates[], int cand_mem_entry_times[])
{
    int cand_count = 0;
    for (QueueNode *node = ready_head; node != NULL; node = node->next)
    {
        if (node->pcb == running_pcb || node->pcb == switching_to_pcb)
        {
            continue;
        }
        if (cand_count >= MAX_PROCESSES)
        {
            fatalError("Swap candidate buffer exceeded (MAX_PROCESSES).");
        }
        candidates[cand_count++] = node->pcb;
    }

    /* Reverse so index 0 is ready_tail and index cand_count-1 is ready_head */
    for (int i = 0; i < cand_count / 2; i++)
    {
        PCB *tmp = candidates[i];
        candidates[i] = candidates[cand_count - 1 - i];
        candidates[cand_count - 1 - i] = tmp;
    }
    for (int i = 0; i < cand_count; i++)
    {
        cand_mem_entry_times[i] = last_mem_entry_time[pcbIndex(candidates[i])];
    }
    return cand_count;
}

/* Swap out one ready-queue victim without sending any signal or logging to memory.log. */
void swapOutVictim(PCB *victim, int sim_time)
{
    int old_start = victim->mem_start;
    int old_end = victim->mem_start + victim->mem_block_size - 1;

    if (!readyQueueRemove(victim))
    {
        fprintf(stderr, "Warning: failed to remove victim process %d from ready queue at time %d.\n",
                victim->data.id, sim_time);
        return;
    }

    memSwapOutFree(victim, sim_time);
    victim->mem_start = -1;
    victim->mem_block_size = 0;
    victim->mem_segment = NULL;

    logBonusEvent("At time %d swapped out %d bytes of process %d from %d to %d\n",
                  sim_time, victim->data.memsize, victim->data.id, old_start, old_end);
    swappedListInsertSorted(victim);

    total_swaps++;
    total_bytes_swapped += victim->data.memsize;
}

/* Validate victim choice before mutating any queue/memory state; swap out and admit waiter if valid. */
bool trySwapForWaiter(QueueNode *w_prev, QueueNode *w_curr,
                      PCB *const *candidates, const int *cand_mem_entry_times,
                      int cand_count, int sim_time, bool *memory_event_occurred)
{
    static int victim_indices[MAX_PROCESSES];
    static PCB *chosen_victims[MAX_PROCESSES];
    static bool seen_index[MAX_PROCESSES];

    PCB *waiter = w_curr->pcb;
    int num_victims = memSelectSwapVictims(waiter, candidates, cand_mem_entry_times,
                                           cand_count, sim_time,
                                           victim_indices, MAX_PROCESSES);
    if (num_victims <= 0)
    {
        return false;
    }

    /* Validate bounds and uniqueness before touching memory or queues */
    memset(seen_index, 0, (size_t)cand_count * sizeof(bool));
    for (int i = 0; i < num_victims; i++)
    {
        int vi = victim_indices[i];
        if (vi < 0 || vi >= cand_count || seen_index[vi])
        {
            fprintf(stderr, "Warning: memSelectSwapVictims returned invalid or duplicate index for process %d at time %d; skipping.\n",
                    waiter->data.id, sim_time);
            return false;
        }
        seen_index[vi] = true;
        chosen_victims[i] = candidates[vi];
    }

    /* Verify non-destructively that freeing the chosen victims lets waiter fit */
    if (!memCanFitAfterSwap(chosen_victims, num_victims, waiter->data.memsize))
    {
        fprintf(stderr, "Warning: chosen victim(s) cannot fit process %d (%d bytes) at time %d; skipping waiter.\n",
                waiter->data.id, waiter->data.memsize, sim_time);
        return false;
    }

    for (int i = 0; i < num_victims; i++)
    {
        swapOutVictim(chosen_victims[i], sim_time);
    }
    *memory_event_occurred = true;

    /* Admit waiter (its first allocation: written to memory.log). Never crash if allocation fails. */
    if (!memAllocate(waiter, sim_time))
    {
        fprintf(stderr, "Warning: waiter process %d still failed allocation after swap-out at time %d; keeping in wait queue.\n",
                waiter->data.id, sim_time);
        failed_allocations++;
        return true;
    }

    unlinkQueueNode(&mem_wait_head, &mem_wait_tail, &mem_wait_count, w_prev, w_curr);
    last_mem_entry_time[pcbIndex(waiter)] = sim_time;
    recordWaitQueueAdmission(waiter, sim_time);
    readyQueuePush(waiter);
    return true;
}

// Phase 4.5 (Bonus 2, swapping mode only): check if a long-waiting process in
// mem_wait (wait >= T, default T = quantum) can be admitted by swapping out
// ready-queue victim(s). At most one swap action per second.
void swapCheck(int sim_time, bool *memory_event_occurred)
{
    if (chosen_algo != ALGO_RR || bonus_mode != BONUS_SWAP)
    {
        return;
    }
    if (mem_wait_head == NULL || ready_count == 0)
    {
        return;
    }

    static PCB *candidates[MAX_PROCESSES];
    static int cand_mem_entry_times[MAX_PROCESSES];
    int cand_count = buildSwapCandidates(candidates, cand_mem_entry_times);
    if (cand_count == 0)
    {
        return;
    }

    int threshold_T = quantum;
    QueueNode *w_curr = mem_wait_head;
    QueueNode *w_prev = NULL;

    while (w_curr != NULL)
    {
        if (sim_time - w_curr->pcb->data.arrival_time < threshold_T)
        {
            /* Wait queue is ordered by arrival_time, so later nodes waited <= this value */
            break;
        }
        if (trySwapForWaiter(w_prev, w_curr, candidates, cand_mem_entry_times,
                             cand_count, sim_time, memory_event_occurred))
        {
            break;
        }
        w_prev = w_curr;
        w_curr = w_curr->next;
    }
}

// Phase 5: Algorithm scheduling dispatch and preemption
void scheduleProcesses(int sim_time)
{
    if (cs_remaining > 0)
    {
        return;
    }

    if (chosen_algo == ALGO_SJF)
    {
        if (running_pcb == NULL && ready_count > 0)
        {
            PCB *next = readyQueuePopBest();
            scheduleNext(next, sim_time);
        }
        else if (running_pcb == NULL && ready_count == 0)
        {
            cpu_was_idle = true;
        }
    }
    else if (chosen_algo == ALGO_RR)
    {
        if (running_pcb != NULL)
        {
            if (quantum_remaining <= 0)
            {
                if (ready_count > 0)
                {
                    PCB *preempted = running_pcb;
                    stopProcess(preempted, sim_time);
                    readyQueuePush(preempted);
                    running_pcb = NULL;

                    PCB *next = readyQueuePopBest();
                    scheduleNext(next, sim_time);
                }
                else
                {
                    quantum_remaining = quantum;
                }
            }
        }
        else if (ready_count > 0)
        {
            PCB *next = readyQueuePopBest();
            scheduleNext(next, sim_time);
        }
        else
        {
            cpu_was_idle = true;
        }
    }
    else // HPF or HPF Bonus Demotion
    {
        if (running_pcb != NULL)
        {
            if (ready_count > 0)
            {
                PCB *best_ready = readyQueuePeekBest();

                int ready_priority = getActivePriority(best_ready);
                int running_priority = getActivePriority(running_pcb);

                if (ready_priority < running_priority)
                {
                    PCB *preempted = running_pcb;
                    stopProcess(preempted, sim_time);
                    readyQueuePush(preempted);
                    running_pcb = NULL;

                    PCB *next = readyQueuePopBest();
                    scheduleNext(next, sim_time);
                }
            }
        }
        else if (ready_count > 0)
        {
            PCB *next = readyQueuePopBest();
            scheduleNext(next, sim_time);
        }
        else
        {
            cpu_was_idle = true;
        }
    }
}

int main(int argc, char *argv[])
{
    if (argc < 5)
    {
        fprintf(stderr, "Usage: %s <algo> <count> <quantum> <context_switch> [mem_policy] [compact|swap|stats ...]\n",
                argv[0]);
        return 1;
    }

    if (!parseStrictInt(argv[1], &chosen_algo) || chosen_algo < ALGO_SJF || chosen_algo > ALGO_HPF_DEMOTION)
    {
        fprintf(stderr, "Error: invalid scheduling algorithm '%s' (expected 1..4).\n", argv[1]);
        return 1;
    }
    if (!parseStrictInt(argv[2], &total_processes) || total_processes < 0)
    {
        fprintf(stderr, "Error: invalid total process count '%s'.\n", argv[2]);
        return 1;
    }
    if (!parseStrictInt(argv[3], &quantum) || (chosen_algo == ALGO_RR && quantum <= 0))
    {
        fprintf(stderr, "Error: invalid quantum '%s'.\n", argv[3]);
        return 1;
    }
    if (!parseStrictInt(argv[4], &context_switch_time) || context_switch_time < 0)
    {
        fprintf(stderr, "Error: invalid context switch time '%s'.\n", argv[4]);
        return 1;
    }

    if (chosen_algo == ALGO_RR)
    {
        if (argc < 6)
        {
            fprintf(stderr, "Error: Round Robin requires memory policy in argv[5] (1=Worst, 2=Next, 3=Buddy, 4=Best).\n");
            return 1;
        }
        if (!parseStrictInt(argv[5], &mem_policy) || mem_policy < MEM_WORST_FIT || mem_policy > MEM_BEST_FIT)
        {
            fprintf(stderr, "Error: invalid memory policy '%s' (expected 1=Worst, 2=Next, 3=Buddy, 4=Best).\n", argv[5]);
            return 1;
        }

        bool saw_compact = false;
        bool saw_compact_full = false;
        bool saw_swap = false;
        for (int i = 6; i < argc; i++)
        {
            if (strcmp(argv[i], "compact") == 0)
            {
                saw_compact = true;
            }
            else if (strcmp(argv[i], "compact_full") == 0)
            {
                saw_compact_full = true;
            }
            else if (strcmp(argv[i], "swap") == 0)
            {
                saw_swap = true;
            }
            else if (strcmp(argv[i], "stats") == 0)
            {
                enable_stats = true;
            }
            else
            {
                fprintf(stderr, "Error: unknown optional argument '%s' (expected compact, compact_full, swap, or stats).\n", argv[i]);
                return 1;
            }
        }

        if (saw_compact && saw_compact_full)
        {
            fprintf(stderr, "Error: 'compact' and 'compact_full' cannot be used together.\n");
            return 1;
        }
        if ((saw_compact || saw_compact_full) && saw_swap)
        {
            fprintf(stderr, "Error: compaction and 'swap' cannot be used together in the same simulation run.\n");
            return 1;
        }
        if ((saw_compact || saw_compact_full) && mem_policy == MEM_BUDDY)
        {
            fprintf(stderr, "Error: compaction is not supported with Buddy memory allocation.\n");
            return 1;
        }

        if (saw_compact_full)
        {
            bonus_mode = BONUS_COMPACT_FULL;
        }
        else if (saw_compact)
        {
            bonus_mode = BONUS_COMPACT;
        }
        else if (saw_swap)
        {
            bonus_mode = BONUS_SWAP;
        }
        else
        {
            bonus_mode = BONUS_NONE;
        }
    }
    else
    {
        /* SJF, HPF, and HPF Demotion do not use memory management */
        for (int i = 5; i < argc; i++)
        {
            if (strcmp(argv[i], "compact") == 0 ||
                strcmp(argv[i], "compact_full") == 0 ||
                strcmp(argv[i], "swap") == 0 ||
                strcmp(argv[i], "stats") == 0)
            {
                fprintf(stderr, "Warning: optional argument '%s' is ignored for SJF/HPF algorithms.\n", argv[i]);
            }
        }
    }

    for (int i = 0; i < MAX_PROCESSES; i++)
    {
        last_mem_entry_time[i] = -1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handleChildTermination;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, NULL);

    initClk();

    msg_queue_id = msgget(PROCESS_MSG_KEY, 0666);
    if (msg_queue_id == -1)
    {
        perror("Error attaching to message queue in scheduler");
        destroyClk(false);
        return 1;
    }

    log_file = fopen("scheduler.log", "w");
    if (!log_file)
    {
        perror("Error creating scheduler.log");
        destroyClk(false);
        return 1;
    }

    if (chosen_algo == ALGO_RR)
    {
        memory_log_file = fopen("memory.log", "w");
        if (!memory_log_file)
        {
            perror("Error creating memory.log");
            closeAllResources();
            destroyClk(false);
            return 1;
        }

        if (enable_stats)
        {
            stats_file = fopen("memory_stats.csv", "w");
            if (!stats_file)
            {
                perror("Error creating memory_stats.csv");
                closeAllResources();
                destroyClk(false);
                return 1;
            }
            fprintf(stats_file, "time,policy,free_bytes,largest_free,internal_frag,external_frag,in_memory,waiting\n");
            fflush(stats_file);
        }

        if (bonus_mode == BONUS_SWAP)
        {
            bonus_log_file = fopen("bonus.log", "w");
            if (!bonus_log_file)
            {
                perror("Error creating bonus.log");
                closeAllResources();
                destroyClk(false);
                return 1;
            }
        }

        memInit(mem_policy, bonus_mode, memory_log_file);
        mem_initialized = true;
    }

    int sim_time = 0;
    int last_finish_time = 0;

    while (completed_processes < total_processes)
    {
        int current_time = getClk();
        if (current_time <= sim_time)
        {
            usleep(20000);
            continue;
        }

        while (sim_time < current_time && completed_processes < total_processes)
        {
            sim_time++;
            usleep(30000);

            bool memory_freed = false;
            bool memory_event_occurred = false;

            tickAccounting(sim_time);
            handleResources(sim_time);
            handleFinish(sim_time, &last_finish_time, &memory_freed, &memory_event_occurred);
            if (chosen_algo == ALGO_RR && memory_freed)
            {
                scanMemoryWaitQueue(sim_time, &memory_event_occurred);
            }
            receiveArrivals(sim_time, &memory_event_occurred);
            if (chosen_algo == ALGO_RR && bonus_mode == BONUS_SWAP)
            {
                swapCheck(sim_time, &memory_event_occurred);
            }
            scheduleProcesses(sim_time);

            if (chosen_algo == ALGO_RR && bonus_mode != BONUS_NONE)
            {
                external_frag_sum += memExternalFrag();
                external_frag_samples++;
            }

            if (chosen_algo == ALGO_RR && enable_stats && memory_event_occurred)
            {
                memWriteStats(stats_file, sim_time, countInMemoryProcesses(), mem_wait_count);
            }
        }
    }

    if (termination_signals_received < total_processes)
    {
        usleep(10000);
    }

    /* End-of-simulation sanity checks (Phase 2, RR only) */
    if (chosen_algo == ALGO_RR)
    {
        if (ready_count != 0)
        {
            fprintf(stderr, "Warning: ready queue not empty at end of simulation (%d remaining).\n", ready_count);
        }
        if (mem_wait_count != 0)
        {
            fprintf(stderr, "Warning: memory wait queue not empty at end of simulation (%d remaining).\n", mem_wait_count);
        }
        if (swapped_count != 0)
        {
            fprintf(stderr, "Warning: swapped-out list not empty at end of simulation (%d remaining).\n", swapped_count);
        }
        if (!memIsAllFree())
        {
            fprintf(stderr, "Warning: memory not restored to one free block of %d bytes at end of simulation (free=%d, largest=%d).\n",
                    MEMORY_SIZE, memTotalFree(), memLargestFree());
        }
    }

    if (chosen_algo == ALGO_RR && bonus_mode != BONUS_NONE)
    {
        generateBonusPerf(last_finish_time);
    }

    generatePerfReport(last_finish_time);
    clearReadyQueue();
    clearMemWaitQueue();
    clearSwappedList();
    closeAllResources();
    destroyClk(false);
    return 0;
}
