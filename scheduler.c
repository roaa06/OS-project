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

typedef struct QueueNode
{
    PCB *pcb;
    struct QueueNode *next;
} QueueNode;

QueueNode *ready_head = NULL;
QueueNode *ready_tail = NULL;
int ready_count = 0;

// Memory wait queue (FIFO by arrival_time, then id)
QueueNode *mem_wait_head = NULL;
QueueNode *mem_wait_tail = NULL;
int mem_wait_count = 0;

// Swapped-out list (kept sorted by arrival_time, then id)
QueueNode *swapped_head = NULL;
QueueNode *swapped_tail = NULL;
int swapped_count = 0;

// Bonus metrics tracking
int failed_allocations = 0;
int max_mem_wait_len = 0;
int total_mem_wait_time = 0;
int max_mem_wait_time = 0;
int wait_admissions = 0;
int total_swaps = 0;
int total_bytes_swapped = 0;
long long ext_frag_sum = 0;
int ext_frag_samples = 0;

PCB *blocked_queue[MAX_PROCESSES];
int blocked_count = 0;

PCB *running_pcb = NULL;
PCB *switching_to_pcb = NULL;
int cs_remaining = 0;
int quantum_remaining = 0;
bool cpu_was_idle = true;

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

bool beforeInArrivalOrder(const PCB *a, const PCB *b)
{
    if (a->data.arrival_time != b->data.arrival_time)
    {
        return a->data.arrival_time < b->data.arrival_time;
    }
    return a->data.id < b->data.id;
}

PCB *createPCB(const ProcessData *data)
{
    if (all_pcb_count >= MAX_PROCESSES)
    {
        fatalError("Process table capacity exceeded (MAX_PROCESSES).");
    }

    PCB *p = &all_pcbs[all_pcb_count++];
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

    p->mem_start = -1;
    p->mem_block_size = 0;
    p->mem_entry_time = -1;
    p->swapped_out = false;
    p->mem_seg = NULL;
    return p;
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

void memWaitQueuePush(PCB *p)
{
    QueueNode *node = (QueueNode *)malloc(sizeof(QueueNode));
    node->pcb = p;
    node->next = NULL;
    p->state = STATE_WAITING_MEMORY;

    if (mem_wait_tail == NULL)
    {
        mem_wait_head = mem_wait_tail = node;
    }
    else
    {
        mem_wait_tail->next = node;
        mem_wait_tail = node;
    }
    mem_wait_count++;

    if (mem_wait_count > max_mem_wait_len)
    {
        max_mem_wait_len = mem_wait_count;
    }
}

void swappedListInsertSorted(PCB *p)
{
    QueueNode *node = (QueueNode *)malloc(sizeof(QueueNode));
    node->pcb = p;
    node->next = NULL;
    p->state = STATE_SWAPPED_OUT;
    p->swapped_out = true;

    QueueNode *curr = swapped_head;
    QueueNode *prev = NULL;
    while (curr != NULL && !beforeInArrivalOrder(p, curr->pcb))
    {
        prev = curr;
        curr = curr->next;
    }

    node->next = curr;
    if (prev == NULL)
    {
        swapped_head = node;
    }
    else
    {
        prev->next = node;
    }
    if (curr == NULL)
    {
        swapped_tail = node;
    }
    swapped_count++;
}

void recordWaitAdmission(const PCB *p, int sim_time)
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
    wait_admissions++;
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
    else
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
        kill(p->pid, SIGCONT);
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
    double avg_mem_wait_queued = (wait_admissions > 0)
                                     ? (double)total_mem_wait_time / wait_admissions
                                     : 0.0;
    double avg_ext_frag = (ext_frag_samples > 0)
                              ? (double)ext_frag_sum / ext_frag_samples
                              : 0.0;

    if (bonus_mode == BONUS_COMPACT || bonus_mode == BONUS_COMPACT_FULL)
    {
        int compactions = 0, blocks_moved = 0, bytes_moved = 0;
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
    fprintf(pf, "Queued processes = %d\n", wait_admissions);
    fprintf(pf, "Avg mem wait (all) = %.2f\n", avg_mem_wait_all);
    fprintf(pf, "Avg mem wait (queued) = %.2f\n", avg_mem_wait_queued);
    fprintf(pf, "Max mem wait = %d\n", max_mem_wait_time);
    fprintf(pf, "Max wait queue length = %d\n", max_mem_wait_len);
    fprintf(pf, "CPU utilization = %d%%\n", m.cpu_utilization);
    fprintf(pf, "Avg WTA = %.2f\n", m.avg_wta);
    fprintf(pf, "Avg Waiting = %d\n", m.avg_waiting);
    fprintf(pf, "Std WTA = %.2f\n", m.std_wta);

    fclose(pf);
}

/* ========================================================
 * Modular Phase Handlers
 * ======================================================== */

// Phase 1: Tick accounting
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

// Phase 2: HPF resource handling
void handleResources(int sim_time)
{
    if (chosen_algo < ALGO_HPF || running_pcb == NULL || cs_remaining > 0)
    {
        return;
    }

    PCB *curr = running_pcb;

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

// Phase 3: Process finish handling (frees memory for RR)
void handleFinish(int sim_time, int *last_finish_time,
                  bool *memory_freed, bool *mem_event)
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
            *memory_freed = true;
            *mem_event = true;
        }

        running_pcb = NULL;
    }
}

// Try allocating a waiting process; remove from wait queue on success
static void tryAdmitWaiter(QueueNode *w_curr, QueueNode **w_prev, int sim_time, bool *mem_event)
{
    PCB *p = w_curr->pcb;
    if (memAllocate(p, sim_time))
    {
        unlinkQueueNode(&mem_wait_head, &mem_wait_tail, &mem_wait_count, *w_prev, w_curr);
        p->mem_entry_time = sim_time;
        recordWaitAdmission(p, sim_time);
        readyQueuePush(p);
        *mem_event = true;
    }
    else
    {
        failed_allocations++;
        *w_prev = w_curr;
    }
}

// Scan waiting (and swapped-out in swap mode) processes once after memory is freed
void scanMemoryWaitQueue(int sim_time, bool *mem_event)
{
    QueueNode *w_curr = mem_wait_head;
    QueueNode *w_prev = NULL;

    if (bonus_mode != BONUS_SWAP)
    {
        while (w_curr != NULL)
        {
            QueueNode *next = w_curr->next;
            tryAdmitWaiter(w_curr, &w_prev, sim_time, mem_event);
            w_curr = next;
        }
        return;
    }

    QueueNode *s_curr = swapped_head;
    QueueNode *s_prev = NULL;

    while (w_curr != NULL || s_curr != NULL)
    {
        bool pick_wait = (s_curr == NULL) ||
                         (w_curr != NULL && beforeInArrivalOrder(w_curr->pcb, s_curr->pcb));

        if (pick_wait)
        {
            QueueNode *next = w_curr->next;
            tryAdmitWaiter(w_curr, &w_prev, sim_time, mem_event);
            w_curr = next;
        }
        else
        {
            QueueNode *next = s_curr->next;
            PCB *p = s_curr->pcb;

            if (memSwapInAllocate(p))
            {
                unlinkQueueNode(&swapped_head, &swapped_tail, &swapped_count, s_prev, s_curr);
                p->swapped_out = false;
                p->mem_entry_time = sim_time;
                if (bonus_log_file != NULL)
                {
                    fprintf(bonus_log_file, "At time %d swapped in %d bytes of process %d from %d to %d\n",
                            sim_time, p->data.memsize, p->data.id,
                            p->mem_start, p->mem_start + p->mem_block_size - 1);
                    fflush(bonus_log_file);
                }
                readyQueuePush(p);
                *mem_event = true;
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

static void handleSingleArrival(const ProcessData *data, int sim_time, bool *mem_event)
{
    PCB *p = createPCB(data);

    if (chosen_algo == ALGO_RR)
    {
        if (memAllocate(p, sim_time))
        {
            p->mem_entry_time = sim_time;
            readyQueuePush(p);
            *mem_event = true;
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

// Phase 4: Receive arriving processes from IPC message queue
void receiveArrivals(int sim_time, bool *mem_event)
{
    if (has_pending_arrival)
    {
        if (pending_arrival_msg.process.arrival_time <= sim_time)
        {
            handleSingleArrival(&pending_arrival_msg.process, sim_time, mem_event);
            has_pending_arrival = false;
        }
        else
        {
            return;
        }
    }

    ProcessMessage msg;
    while (msgrcv(msg_queue_id, &msg, sizeof(ProcessData), 1, IPC_NOWAIT) != -1)
    {
        if (msg.process.arrival_time > sim_time)
        {
            pending_arrival_msg = msg;
            has_pending_arrival = true;
            break;
        }
        handleSingleArrival(&msg.process, sim_time, mem_event);
    }
}

// Swap out one ready-queue victim to disk
static void swapOutVictim(PCB *victim, int sim_time)
{
    int old_start = victim->mem_start;
    int old_end = victim->mem_start + victim->mem_block_size - 1;

    readyQueueRemove(victim);
    memSwapOutFree(victim);

    if (bonus_log_file != NULL)
    {
        fprintf(bonus_log_file, "At time %d swapped out %d bytes of process %d from %d to %d\n",
                sim_time, victim->data.memsize, victim->data.id, old_start, old_end);
        fflush(bonus_log_file);
    }

    swappedListInsertSorted(victim);
    total_swaps++;
    total_bytes_swapped += victim->data.memsize;
}

// In swap mode, check if a process waiting >= quantum can enter memory by swapping ready victims
void swapCheck(int sim_time, bool *mem_event)
{
    if (mem_wait_head == NULL || ready_count == 0)
    {
        return;
    }

    // Build ready-queue candidates ordered tail-to-head (runs furthest in the future first)
    PCB *candidates[MAX_PROCESSES];
    int cand_count = 0;
    for (QueueNode *node = ready_head; node != NULL; node = node->next)
    {
        candidates[cand_count++] = node->pcb;
    }
    for (int i = 0; i < cand_count / 2; i++)
    {
        PCB *tmp = candidates[i];
        candidates[i] = candidates[cand_count - 1 - i];
        candidates[cand_count - 1 - i] = tmp;
    }

    int threshold = quantum;
    QueueNode *w_curr = mem_wait_head;
    QueueNode *w_prev = NULL;

    while (w_curr != NULL)
    {
        PCB *waiter = w_curr->pcb;
        if (sim_time - waiter->data.arrival_time < threshold)
        {
            break;
        }

        PCB *chosen[2] = { NULL, NULL };
        int n = memPickSwapVictims(waiter->data.memsize, candidates, cand_count, sim_time, chosen);
        if (n > 0)
        {
            for (int i = 0; i < n; i++)
            {
                swapOutVictim(chosen[i], sim_time);
            }
            *mem_event = true;

            if (memAllocate(waiter, sim_time))
            {
                unlinkQueueNode(&mem_wait_head, &mem_wait_tail, &mem_wait_count, w_prev, w_curr);
                waiter->mem_entry_time = sim_time;
                recordWaitAdmission(waiter, sim_time);
                readyQueuePush(waiter);
            }
            else
            {
                failed_allocations++;
            }
            break; // Max one swap action per second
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
    else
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
    if (argc >= 5)
    {
        chosen_algo = atoi(argv[1]);
        total_processes = atoi(argv[2]);
        quantum = atoi(argv[3]);
        context_switch_time = atoi(argv[4]);
    }

    if (chosen_algo == ALGO_RR && argc >= 6)
    {
        mem_policy = atoi(argv[5]);
        for (int i = 6; i < argc; i++)
        {
            if (strcmp(argv[i], "compact") == 0)
            {
                bonus_mode = BONUS_COMPACT;
            }
            else if (strcmp(argv[i], "compact_full") == 0)
            {
                bonus_mode = BONUS_COMPACT_FULL;
            }
            else if (strcmp(argv[i], "swap") == 0)
            {
                bonus_mode = BONUS_SWAP;
            }
            else if (strcmp(argv[i], "stats") == 0)
            {
                enable_stats = true;
            }
        }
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
            if (stats_file)
            {
                fprintf(stats_file, "time,policy,free_bytes,largest_free,internal_frag,external_frag,in_memory,waiting\n");
                fflush(stats_file);
            }
        }

        if (bonus_mode != BONUS_NONE)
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

        memInit(mem_policy, bonus_mode, memory_log_file, bonus_log_file);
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
            bool mem_event = false;

            tickAccounting(sim_time);
            handleResources(sim_time);
            handleFinish(sim_time, &last_finish_time, &memory_freed, &mem_event);
            if (chosen_algo == ALGO_RR && memory_freed)
            {
                scanMemoryWaitQueue(sim_time, &mem_event);
            }
            receiveArrivals(sim_time, &mem_event);
            if (chosen_algo == ALGO_RR && bonus_mode == BONUS_SWAP)
            {
                swapCheck(sim_time, &mem_event);
            }
            scheduleProcesses(sim_time);

            if (chosen_algo == ALGO_RR && bonus_mode != BONUS_NONE)
            {
                ext_frag_sum += memExternalFrag();
                ext_frag_samples++;
            }

            if (chosen_algo == ALGO_RR && enable_stats && mem_event)
            {
                memWriteStats(stats_file, sim_time, countInMemoryProcesses(), mem_wait_count);
            }
        }
    }

    if (termination_signals_received < total_processes)
    {
        usleep(10000);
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
