#include "headers.h"

int msg_queue_id = -1;
pid_t clk_pid = -1;
pid_t scheduler_pid = -1;

void clearResources(int signum)
{
    signal(SIGINT, SIG_IGN);
    (void)signum;
    if (msg_queue_id != -1)
    {
        msgctl(msg_queue_id, IPC_RMID, NULL);
        msg_queue_id = -1;
    }
    if (shmaddr != NULL)
    {
        destroyClk(true);
    }
    exit(0);
}

int compareProcesses(const void *a, const void *b)
{
    ProcessData *p1 = (ProcessData *)a;
    ProcessData *p2 = (ProcessData *)b;
    if (p1->arrival_time != p2->arrival_time)
    {
        return p1->arrival_time - p2->arrival_time;
    }
    return p1->id - p2->id;
}

int readProcesses(const char *filename, ProcessData processes[])
{
    FILE *file = fopen(filename, "r");
    if (file == NULL)
    {
        printf("Error: Could not open %s\n", filename);
        return 0;
    }

    char line[256];
    int count = 0;

    while (fgets(line, sizeof(line), file))
    {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
        {
            continue;
        }

        int id, arrival, runtime, priority, memsize = 0;
        int parsed = sscanf(line, "%d %d %d %d %d", &id, &arrival, &runtime, &priority, &memsize);
        if (parsed >= 4)
        {
            if (count >= MAX_PROCESSES)
            {
                fprintf(stderr, "Warning: Maximum processes (%d) reached in readProcesses\n", MAX_PROCESSES);
                break;
            }
            memset(&processes[count], 0, sizeof(ProcessData));
            processes[count].id = id;
            processes[count].arrival_time = arrival;
            processes[count].runtime = runtime;
            processes[count].priority = priority;
            processes[count].memsize = (parsed == 5) ? memsize : 0;
            processes[count].resource_count = 0;
            count++;
        }
    }

    fclose(file);

    qsort(processes, count, sizeof(ProcessData), compareProcesses);
    return count;
}

void readResources(const char *filename, ProcessData processes[], int count)
{
    FILE *file = fopen(filename, "r");
    if (file == NULL)
    {
        return;
    }

    char line[256];
    while (fgets(line, sizeof(line), file))
    {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
        {
            continue;
        }

        int pid, capture, release;
        char resource_id[MAX_RESOURCE_NAME_LEN];

        if (sscanf(line, "%d %31s %d %d", &pid, resource_id, &capture, &release) == 4)
        {
            for (int i = 0; i < count; i++)
            {
                if (processes[i].id == pid)
                {
                    int resource_index = processes[i].resource_count;
                    if (resource_index < MAX_RESOURCES_PER_PROCESS)
                    {
                        strncpy(processes[i].resources[resource_index].resource_id, resource_id, MAX_RESOURCE_NAME_LEN - 1);
                        processes[i].resources[resource_index].resource_id[MAX_RESOURCE_NAME_LEN - 1] = '\0';
                        processes[i].resources[resource_index].capture_time = capture;
                        processes[i].resources[resource_index].release_time = release;
                        processes[i].resource_count++;
                    }
                    break;
                }
            }
        }
    }

    fclose(file);

    // Sort each process's resource requests chronologically by capture_time
    for (int i = 0; i < count; i++)
    {
        for (int j = 0; j < processes[i].resource_count - 1; j++)
        {
            for (int k = j + 1; k < processes[i].resource_count; k++)
            {
                if (processes[i].resources[j].capture_time > processes[i].resources[k].capture_time)
                {
                    ResourceReq temp = processes[i].resources[j];
                    processes[i].resources[j] = processes[i].resources[k];
                    processes[i].resources[k] = temp;
                }
            }
        }
    }
}

int main(int argc, char *argv[])
{
    signal(SIGINT, clearResources);

    const char *proc_filename = "processes.txt";
    if (argc > 1)
    {
        proc_filename = argv[1];
    }

    const char *res_filename = "resources.txt";
    if (argc > 2)
    {
        res_filename = argv[2];
    }

    ProcessData processes[MAX_PROCESSES];
    int total_processes = readProcesses(proc_filename, processes);
    if (total_processes <= 0)
    {
        printf("No processes found in %s!\n", proc_filename);
        return 1;
    }

    printf("Successfully loaded %d processes.\n", total_processes);

    int chosen_algo = 1;
    int quantum = 3;
    int context_switch_time = 1;
    int mem_policy = MEM_WORST_FIT;

    /* Parse optional trailing words (after processes.txt and resources.txt) */
    bool saw_compact = false;
    bool saw_compact_full = false;
    bool saw_swap = false;
    const char *extra_args[32];
    int extra_count = 0;

    for (int i = 3; i < argc; i++)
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
            /* Valid optional word */
        }
        else
        {
            fprintf(stderr, "Error: unknown optional argument '%s' (expected compact, compact_full, swap, or stats).\n", argv[i]);
            return 1;
        }
        if (extra_count < 32)
        {
            extra_args[extra_count++] = argv[i];
        }
    }

    printf("\n=========================================\n");
    printf("Select Scheduling Algorithm:\n");
    printf("  1. Shortest Job First (SJF)\n");
    printf("  2. Round Robin (RR)\n");
    printf("  3. Preemptive HPF with Priority Inheritance\n");
    printf("  4. (Bonus) Preemptive HPF with Priority Demotion\n");
    printf("=========================================\n");
    printf("Enter choice [1-4]: ");
    if (scanf("%d", &chosen_algo) != 1 || chosen_algo < 1 || chosen_algo > 4)
    {
        chosen_algo = 1;
        printf("Invalid input. Defaulting to 1 (SJF).\n");
    }

    if (chosen_algo >= ALGO_HPF)
    {
        readResources(res_filename, processes, total_processes);
    }

    if (chosen_algo == ALGO_RR)
    {
        printf("Enter Round Robin Quantum (e.g. 3): ");
        if (scanf("%d", &quantum) != 1 || quantum <= 0)
        {
            quantum = 3;
            printf("Invalid quantum. Defaulting to 3.\n");
        }

        printf("Enter Context Switch Time (default 1): ");
        if (scanf("%d", &context_switch_time) != 1 || context_switch_time < 0)
        {
            context_switch_time = 1;
            printf("Invalid context switch time. Defaulting to 1.\n");
        }

        /* Phase 2: ask for memory policy AFTER quantum and context-switch time */
        printf("Enter Memory Policy (1=Worst Fit, 2=Next Fit, 3=Buddy, 4=Best Fit): ");
        if (scanf("%d", &mem_policy) != 1 || mem_policy < MEM_WORST_FIT || mem_policy > MEM_BEST_FIT)
        {
            mem_policy = MEM_WORST_FIT;
            printf("Invalid memory policy. Defaulting to 1 (Worst Fit).\n");
        }

        /* Validate memsize field before creating IPC resources */
        for (int i = 0; i < total_processes; i++)
        {
            if (processes[i].memsize < 1 || processes[i].memsize > MEMORY_SIZE)
            {
                fprintf(stderr, "Error: process %d has invalid memsize %d for Round Robin (expected 1..%d; spec max is %d).\n",
                        processes[i].id, processes[i].memsize, MEMORY_SIZE, MAX_MEM_REQUEST);
                return 1;
            }
            if (processes[i].memsize > MAX_MEM_REQUEST)
            {
                fprintf(stderr, "Warning: process %d requested %d bytes (spec max is %d).\n",
                        processes[i].id, processes[i].memsize, MAX_MEM_REQUEST);
            }
        }

        /* Validate optional bonus arguments before creating any process or IPC */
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
    }
    else
    {
        context_switch_time = 1;
        for (int i = 0; i < extra_count; i++)
        {
            fprintf(stderr, "Warning: optional argument '%s' is ignored for SJF/HPF algorithms.\n", extra_args[i]);
        }
        extra_count = 0;
    }

    int existing_qid = msgget(PROCESS_MSG_KEY, 0666);
    if (existing_qid != -1)
    {
        msgctl(existing_qid, IPC_RMID, NULL);
    }

    int existing_shmid = shmget(SHKEY, 4, 0666);
    if (existing_shmid != -1)
    {
        shmctl(existing_shmid, IPC_RMID, NULL);
    }

    msg_queue_id = msgget(PROCESS_MSG_KEY, IPC_CREAT | 0666);
    if (msg_queue_id == -1)
    {
        perror("Error creating message queue in process_generator");
        exit(-1);
    }

    clk_pid = fork();
    if (clk_pid == 0)
    {
        execl("./clk.out", "clk.out", NULL);
        perror("Error executing clk.out");
        exit(-1);
    }

    initClk();

    scheduler_pid = fork();
    if (scheduler_pid == 0)
    {
        char algo_str[16], count_str[16], quantum_str[16], cs_str[16], policy_str[16];
        sprintf(algo_str, "%d", chosen_algo);
        sprintf(count_str, "%d", total_processes);
        sprintf(quantum_str, "%d", quantum);
        sprintf(cs_str, "%d", context_switch_time);
        sprintf(policy_str, "%d", mem_policy);

        char *sched_argv[40];
        int k = 0;
        sched_argv[k++] = "./scheduler.out";
        sched_argv[k++] = algo_str;
        sched_argv[k++] = count_str;
        sched_argv[k++] = quantum_str;
        sched_argv[k++] = cs_str;
        if (chosen_algo == ALGO_RR)
        {
            sched_argv[k++] = policy_str;
            for (int i = 0; i < extra_count && k < 39; i++)
            {
                sched_argv[k++] = (char *)extra_args[i];
            }
        }
        sched_argv[k] = NULL;

        execv("./scheduler.out", sched_argv);
        perror("Error executing scheduler.out");
        exit(-1);
    }

    int sent_count = 0;
    while (sent_count < total_processes)
    {
        int current_time = getClk();

        while (sent_count < total_processes && processes[sent_count].arrival_time <= current_time)
        {
            ProcessMessage msg;
            msg.mtype = 1;
            msg.process = processes[sent_count];

            if (msgsnd(msg_queue_id, &msg, sizeof(ProcessData), 0) == -1)
            {
                perror("Error sending process via msgsnd");
            }
            sent_count++;
        }

        usleep(2000);
    }

    int status;
    waitpid(scheduler_pid, &status, 0);

    clearResources(0);
    return 0;
}
