#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ANSI color codes for console output */
#define RED    "\033[31m"
#define GREEN  "\033[32m"
#define YELLOW "\033[33m"
#define BLUE   "\033[34m"
#define CYAN   "\033[36m"
#define RESET  "\033[0m"

#define MAX_NAME 50
#define MAX_SERVICE 40
#define MAX_HISTORY 1000
#define DATA_FILE "customers.txt"
#define SERVICE_FILE "service_history.txt"
#define REPORT_FILE "daily_report.txt"
#define SERVER_STATE_FILE "server_state.txt"
#define MAX_SERVICE_SECONDS (2 * 60)  /* 2 minutes */

/* Customer: one dynamically allocated record; next links it into the queue. */
typedef struct Customer {
    int id;
    char name[MAX_NAME];
    char service[MAX_SERVICE];
    time_t arrival;
    time_t start;
    time_t completion;
    int serviceSeconds;
    int waitSeconds;
    struct Customer *next;
} Customer;

/* Queue: front is served first; rear is where new arrivals are attached. */
typedef struct Queue {
    Customer *front;
    Customer *rear;
    int size;
} Queue;

/* HistoryNode stores a completed service record for the server's stack. */
typedef struct HistoryNode {
    int customerId;
    char customerName[MAX_NAME];
    char service[MAX_SERVICE];
    time_t start;
    time_t completion;
    int serviceSeconds;
    struct HistoryNode *next;
} HistoryNode;

/* Stack: top always points to the most recently completed customer. */
typedef struct Stack {
    HistoryNode *top;
    int size;
} Stack;

/* Server holds the active customer and the server's completed-service history. */
typedef struct Server {
    int id;
    int busy;
    Customer *current;
    Stack history;
    long totalServiceSeconds;
    int customersServed;
} Server;

typedef struct Statistics {
    int totalArrivals;
    int totalServed;
    long totalWaitSeconds;
    long totalServiceSeconds;
    int maxQueueLength;
} Statistics;

/* ---------- Global state ---------- */

Queue queue;               /* single unified queue, strict first-come-first-served */

Server server;              /* single service counter */
int nextCustomerId = 101;

Statistics stats;

/* IDs of customers who already completed service in a *previous* run,
   read back from SERVICE_FILE at startup so they are not re-enqueued
   when customers.txt (an append-only arrival log) is reloaded. */
int completedIds[MAX_HISTORY];
int completedCount = 0;

/* Forward declarations for helpers used before their definitions appear. */
void pushHistoryRaw(Stack *s, int id, const char *name, const char *service,
                     time_t start, time_t completion, int serviceSeconds);
long parseDuration(const char *buffer);

/* ---------- Utility ---------- */

void clearInput(void) {
    int c;
    while ((c = getchar()) != '\n' && c != EOF) {}
}

/* Clears the console. Uses "cls" for Windows/Code::Blocks (the target
   toolchain per the project requirements); on a non-Windows terminal
   this command simply does nothing visible. */
void clearScreen(void) {
    system("cls");
}

/* Pauses output so the user can read a screen before it's cleared by the
   next menu draw. Assumes stdin has already been drained of any leftover
   newline (every scanf() in this program is followed by clearInput(), and
   readLine() consumes its own newline via fgets), so a single getchar()
   here waits for a fresh Enter press. */
void wait(void) {
    printf("\nPress Enter to continue...");
    getchar();
}

void readLine(char *buffer, int size) {
    if (fgets(buffer, size, stdin)) {
        buffer[strcspn(buffer, "\n")] = '\0';
    }
}

void formatTime(time_t t, char *buffer, size_t size) {
    if (t == 0) {
        snprintf(buffer, size, "-");
        return;
    }

    struct tm *tmInfo = localtime(&t);
    if (tmInfo)
        strftime(buffer, size, "%Y-%m-%d %I:%M:%S %p", tmInfo);
    else
        snprintf(buffer, size, "-");
}

/* Formats a duration given in seconds as MM:SS (e.g. 125 -> "02:05").
   Minutes are not capped at 59, so durations over an hour just show a
   larger minute count (e.g. 3661 sec -> "61:01"). */
void formatDuration(long seconds, char *buffer, size_t size) {
    if (seconds < 0)
        seconds = 0;

    long m = seconds / 60;
    long s = seconds % 60;

    snprintf(buffer, size, "%02ld:%02ld", m, s);
}

/* Parses a duration string written by formatDuration() ("MM:SS", minutes
   not capped at 59) back into a whole number of seconds. Used when
   rebuilding stats/history from service_history.txt after a restart. */
long parseDuration(const char *buffer) {
    long minutes = 0, seconds = 0;

    if (sscanf(buffer, "%ld:%ld", &minutes, &seconds) != 2)
        return 0;

    return minutes * 60 + seconds;
}

void printLine(void) {
    printf("-------------------------------------------------------------------------------\n");
}

/* Strips leading/trailing spaces in place (used when re-parsing customers.txt) */
void trimSpaces(char *s) {
    int len = (int)strlen(s);

    while (len > 0 && s[len - 1] == ' ') {
        s[--len] = '\0';
    }

    int start = 0;
    while (s[start] == ' ') start++;

    if (start > 0)
        memmove(s, s + start, len - start + 1);
}

/* Parses a timestamp written by formatTime() ("%Y-%m-%d %I:%M:%S %p") back into
 * time_t. Implemented manually with sscanf (rather than strptime) because
 * strptime is POSIX-only and is not available on Windows/MinGW toolchains
 * such as Code::Blocks' default compiler. */
time_t parseArrivalTime(const char *buffer) {
    if (strcmp(buffer, "-") == 0)
        return 0;

    int year, month, day, hour, minute, second;
    char ampm[4] = {0};

    int fields = sscanf(buffer, "%d-%d-%d %d:%d:%d %3s",
                         &year, &month, &day, &hour, &minute, &second, ampm);

    if (fields != 7)
        return 0;

    if ((ampm[0] == 'P' || ampm[0] == 'p') && hour != 12)
        hour += 12;
    else if ((ampm[0] == 'A' || ampm[0] == 'a') && hour == 12)
        hour = 0;

    struct tm tmInfo;
    memset(&tmInfo, 0, sizeof(tmInfo));

    tmInfo.tm_year = year - 1900;
    tmInfo.tm_mon = month - 1;
    tmInfo.tm_mday = day;
    tmInfo.tm_hour = hour;
    tmInfo.tm_min = minute;
    tmInfo.tm_sec = second;
    tmInfo.tm_isdst = -1;

    return mktime(&tmInfo);
}

/* Returns 1 if the given customer ID already completed service
   (found in service_history.txt), 0 otherwise. */
int isAlreadyCompleted(int id) {
    for (int i = 0; i < completedCount; i++) {
        if (completedIds[i] == id)
            return 1;
    }
    return 0;
}

/* ---------- Queue ---------- */

void initQueue(Queue *q) {
    q->front = q->rear = NULL;
    q->size = 0;
}

int isQueueEmpty(Queue *q) {
    return q->front == NULL;
}

/* Remove the front node; the caller becomes responsible for that node. */
Customer *dequeue(Queue *q) {
    if (q->front == NULL)
        return NULL;

    Customer *customer = q->front;
    q->front = q->front->next;

    if (q->front == NULL)
        q->rear = NULL;

    customer->next = NULL;
    q->size--;
    return customer;
}

/* Removes and returns the customer with the given id from the queue,
   wherever it sits in the list. Used when restoring a customer who was
   already mid-service (and therefore already dequeued) from the previous
   run's server_state.txt, since loadCustomersFromFile() re-enqueues every
   non-completed arrival, including that one. */
Customer *removeFromQueueById(Queue *q, int id) {
    Customer *prev = NULL;
    Customer *current = q->front;

    while (current) {
        if (current->id == id) {
            if (prev)
                prev->next = current->next;
            else
                q->front = current->next;

            if (current == q->rear)
                q->rear = prev;

            current->next = NULL;
            q->size--;
            return current;
        }
        prev = current;
        current = current->next;
    }

    return NULL;
}

/*
 * Single-queue FIFO insertion. Everybody stands in the same line, in
 * strict arrival order -- whoever joins the back of the queue is always
 * served last among those currently waiting.
 */
/* Add at the rear so customers keep first-come-first-served order. */
void queueInsert(Queue *q, Customer *customer) {
    customer->next = NULL;

    if (q->front == NULL) {
        q->front = q->rear = customer;
    } else {
        q->rear->next = customer;
        q->rear = customer;
    }

    q->size++;
}

/*
 * Serving simply pulls whoever is at the front of the line (strict FIFO).
 */
Customer *getNextCustomer(void) {
    return dequeue(&queue);
}

/* ---------- Stack ---------- */

void initStack(Stack *s) {
    s->top = NULL;
    s->size = 0;
}

/* Builds a HistoryNode from raw fields and pushes it onto the stack.
   Shared by pushHistory() (for a customer who just finished service in
   this run) and loadServiceHistory() (for customers restored from
   service_history.txt), so both paths build/link nodes identically. */
void pushHistoryRaw(Stack *s, int id, const char *name, const char *service,
                     time_t start, time_t completion, int serviceSeconds) {
    HistoryNode *node = (HistoryNode *)malloc(sizeof(HistoryNode));

    if (!node) {
        printf(RED "Memory allocation failed.\n" RESET);
        return;
    }

    node->customerId = id;
    strncpy(node->customerName, name, MAX_NAME - 1);
    node->customerName[MAX_NAME - 1] = '\0';
    strncpy(node->service, service, MAX_SERVICE - 1);
    node->service[MAX_SERVICE - 1] = '\0';
    node->start = start;
    node->completion = completion;
    node->serviceSeconds = serviceSeconds;

    node->next = s->top;
    s->top = node;
    s->size++;
}

void pushHistory(Stack *s, Customer *c) {
    pushHistoryRaw(s, c->id, c->name, c->service, c->start, c->completion, c->serviceSeconds);
}

/* ---------- Server ---------- */

void initServer(void) {
    server.id = 1;
    server.busy = 0;
    server.current = NULL;
    server.totalServiceSeconds = 0;
    server.customersServed = 0;
    initStack(&server.history);
}

int waitingCount(void) {
    return queue.size;
}

/* ---------- File Handling ---------- */

void saveArrivalToFile(Customer *c) {
    FILE *fp = fopen(DATA_FILE, "a");
    if (!fp) {
        printf(RED "Warning: could not open %s\n" RESET, DATA_FILE);
        return;
    }

    char arrival[40];
    formatTime(c->arrival, arrival, sizeof(arrival));

    fprintf(fp,
            "ID=%d | Name=%s | Service=%s | Arrival=%s\n",
            c->id,
            c->name,
            c->service,
            arrival);

    fclose(fp);
}

/*
 * Reads SERVICE_FILE (service_history.txt) at startup and:
 *   - records every previously-completed customer ID into completedIds[],
 *     so loadCustomersFromFile() knows not to re-enqueue them;
 *   - rebuilds server.history (the stack behind Option 6) so previously
 *     completed customers show up together with ones completed in the
 *     current run, most-recently-completed on top, with no duplicates
 *     (the function only ever runs once, at startup, before anything
 *     else can push onto the stack);
 *   - folds each previously completed customer's wait/service time into
 *     stats and the server's running totals, so Option 5's numbers stay
 *     consistent with what's already on disk instead of resetting to
 *     zero on every restart.
 *
 * Must be called exactly once, before loadCustomersFromFile() (which
 * needs completedIds[] populated) and before any customer can complete
 * service in the current run.
 *
 * The file is append-only in chronological order, and pushing onto a
 * stack always lands on top of whatever was already there -- so reading
 * top-to-bottom and pushing in that same order naturally leaves the most
 * recently completed customer on top, exactly matching what pushHistory()
 * already does for completions during a live run.
 */
/* Restore completed records before loading arrivals, to avoid serving them twice. */
void loadServiceHistory(void) {
    completedCount = 0;

    FILE *fp = fopen(SERVICE_FILE, "r");
    if (!fp)
        return;   /* no service history yet -- nobody has completed */

    char line[300];

    while (fgets(line, sizeof(line), fp)) {
        int id;
        char name[MAX_NAME] = {0};
        char service[MAX_SERVICE] = {0};
        char arrivalStr[40] = {0};
        char startStr[40] = {0};
        char waitStr[16] = {0};
        char durationStr[16] = {0};
        char completionStr[40] = {0};

        int fields = sscanf(line,
                             "Customer=%d | Name=%49[^|] | Service=%39[^|] | Arrival=%39[^|] | "
                             "Start=%39[^|] | Wait=%15[^|] | Duration=%15[^|] | Completion=%39[^\n]",
                             &id, name, service, arrivalStr, startStr, waitStr, durationStr, completionStr);

        if (fields != 8) {
            /* Fall back to the older on-disk format (no Service-type field,
               with the duration itself labeled "Service="), so history
               written before this fix can still be read back instead of
               being silently dropped. */
            service[0] = '\0';

            fields = sscanf(line,
                             "Customer=%d | Name=%49[^|] | Arrival=%39[^|] | Start=%39[^|] | "
                             "Wait=%15[^|] | Service=%15[^|] | Completion=%39[^\n]",
                             &id, name, arrivalStr, startStr, waitStr, durationStr, completionStr);

            if (fields != 7)
                continue;   /* skip malformed / unrelated lines */

            strcpy(service, "N/A");
        }

        trimSpaces(name);
        trimSpaces(service);
        trimSpaces(startStr);
        trimSpaces(waitStr);
        trimSpaces(durationStr);
        trimSpaces(completionStr);

        if (completedCount < MAX_HISTORY)
            completedIds[completedCount++] = id;

        long waitSeconds = parseDuration(waitStr);
        long serviceSeconds = parseDuration(durationStr);

        time_t start = parseArrivalTime(startStr);
        time_t completion = parseArrivalTime(completionStr);

        pushHistoryRaw(&server.history, id, name, service, start, completion, (int)serviceSeconds);

        stats.totalServed++;
        stats.totalWaitSeconds += waitSeconds;
        stats.totalServiceSeconds += serviceSeconds;

        server.customersServed++;
        server.totalServiceSeconds += serviceSeconds;
    }

    fclose(fp);
}

/*
 * Loads every customer ever logged in customers.txt and re-enqueues them,
 * so the program picks up where the last run left off. Every arrival is
 * reloaded regardless of whether it was previously served, abandoned, or
 * still waiting -- customers.txt is treated as the single source of truth.
 */
int loadCustomersFromFile(void) {
    /* completedIds[] is populated by loadServiceHistory(), which main()
       calls before this function, so isAlreadyCompleted() already knows
       who finished in a previous run. */

    FILE *fp = fopen(DATA_FILE, "r");
    if (!fp)
        return 0;   /* no prior file yet -- first run */

    char line[300];
    int loaded = 0;

    while (fgets(line, sizeof(line), fp)) {
        int id;
        char name[MAX_NAME] = {0};
        char service[MAX_SERVICE] = {0};
        char arrivalStr[40] = {0};

        int fields = sscanf(line,
                             "ID=%d | Name=%49[^|] | Service=%39[^|] | Arrival=%39[^\n]",
                             &id, name, service, arrivalStr);

        if (fields != 4)
            continue;   /* skip malformed / unrelated lines */

        trimSpaces(name);
        trimSpaces(service);
        trimSpaces(arrivalStr);

        if (id >= nextCustomerId)
            nextCustomerId = id + 1;

        /* Every line here is a real arrival, whether or not that customer
           has since completed service, so it always counts toward
           totalArrivals -- previously this only happened for customers
           re-enqueued below, which silently dropped every already-completed
           customer from the arrival count after a restart. */
        stats.totalArrivals++;

        /* Skip customers who already completed service in a previous run --
           customers.txt is an append-only arrival log, so without this check
           every finished customer (e.g. #1001) would be re-enqueued and asked
           to start service again on every restart. */
        if (isAlreadyCompleted(id))
            continue;

        Customer *c = (Customer *)malloc(sizeof(Customer));
        if (!c) {
            printf(RED "Memory allocation failed while loading customers.\n" RESET);
            break;
        }

        memset(c, 0, sizeof(Customer));

        c->id = id;
        strncpy(c->name, name, MAX_NAME - 1);
        strncpy(c->service, service, MAX_SERVICE - 1);
        c->arrival = parseArrivalTime(arrivalStr);

        queueInsert(&queue, c);

        loaded++;
    }

    fclose(fp);

    if (waitingCount() > stats.maxQueueLength)
        stats.maxQueueLength = waitingCount();

    return loaded;
}

void saveServiceToFile(Customer *c) {
    FILE *fp = fopen(SERVICE_FILE, "a");
    if (!fp) {
        printf(RED "Warning: could not open %s\n" RESET, SERVICE_FILE);
        return;
    }

    char arrival[40], start[40], completion[40];
    formatTime(c->arrival, arrival, sizeof(arrival));
    formatTime(c->start, start, sizeof(start));
    formatTime(c->completion, completion, sizeof(completion));

    char wait[16], duration[16];
    formatDuration(c->waitSeconds, wait, sizeof(wait));
    formatDuration(c->serviceSeconds, duration, sizeof(duration));

    fprintf(fp,
            "Customer=%d | Name=%s | Service=%s | Arrival=%s | Start=%s | "
            "Wait=%s | Duration=%s | Completion=%s\n",
            c->id, c->name, c->service, arrival, start,
            wait, duration, completion);

    fclose(fp);
}

/* ---------- In-progress service persistence ---------- */

/* Records which customer is currently being served and the REAL wall-clock
   time their service started. Called every time a service starts, and
   overwritten (not appended) so the file always reflects the one customer
   who can be in service at a time. This is what lets service time keep
   counting correctly even if the program is closed and reopened mid-service:
   because start is a real time_t, comparing it to time(NULL) on the next
   run naturally includes all the time that passed while the program was
   not running. */
void saveServerState(Customer *c) {
    FILE *fp = fopen(SERVER_STATE_FILE, "w");
    if (!fp) {
        printf(RED "Warning: could not open %s\n" RESET, SERVER_STATE_FILE);
        return;
    }

    char start[40];
    formatTime(c->start, start, sizeof(start));

    fprintf(fp, "ServingID=%d | Start=%s\n", c->id, start);
    fclose(fp);
}

/* Deletes the in-progress state file. Called once a service finishes
   (manually or automatically), since no one is being served anymore. */
void clearServerState(void) {
    remove(SERVER_STATE_FILE);
}

/* Reads server_state.txt (if present) and restores whichever customer was
   mid-service when the program last closed, using their ORIGINAL real
   start time. Must be called after loadCustomersFromFile(), because that
   function re-enqueues this same customer from customers.txt (it was never
   written to service_history.txt, so it doesn't look "completed") -- this
   function pulls that duplicate back out of the queue and puts it on the
   server instead, with its true start time intact. If that start time
   already exceeds the 10-minute maximum, checkMaxServiceTime() (called at
   the top of the very first menu cycle in main()) will auto-complete the
   customer immediately, so the overrun is still handled correctly. */
/* Reattach the saved in-progress customer to the single server after restart. */
void restoreServerState(void) {
    FILE *fp = fopen(SERVER_STATE_FILE, "r");
    if (!fp)
        return;   /* nobody was mid-service when the program last closed */

    char line[300];
    int id = 0;
    char startStr[40] = {0};

    if (fgets(line, sizeof(line), fp)) {
        sscanf(line, "ServingID=%d | Start=%39[^\n]", &id, startStr);
    }
    fclose(fp);

    if (id <= 0)
        return;

    Customer *c = removeFromQueueById(&queue, id);
    if (!c) {
        /* Customer no longer traceable (e.g. manually removed from
           customers.txt) -- drop the stale state file and move on. */
        clearServerState();
        return;
    }

    c->start = parseArrivalTime(startStr);
    c->waitSeconds = (int)difftime(c->start, c->arrival);

    server.current = c;
    server.busy = 1;

    long elapsed = (long)difftime(time(NULL), c->start);
    char elapsedStr[16];
    formatDuration(elapsed, elapsedStr, sizeof(elapsedStr));

    printf(CYAN "\n[EVENT] Restored in-progress service for Customer #%d (%s).\n" RESET,
           c->id, c->name);
    printf("        Elapsed service time so far: %s (mm:ss)\n", elapsedStr);
}

void writeDailyReport(void) {
    FILE *fp = fopen(REPORT_FILE, "a");
    if (!fp) {
        printf(RED "Could not create daily report.\n" RESET);
        return;
    }

    time_t now = time(NULL);
    char current[40];
    formatTime(now, current, sizeof(current));

    long avgWait = stats.totalServed
                       ? stats.totalWaitSeconds / stats.totalServed
                       : 0;

    long avgService = stats.totalServed
                           ? stats.totalServiceSeconds / stats.totalServed
                           : 0;

    char avgWaitStr[16], avgServiceStr[16], serverServiceStr[16];
    formatDuration(avgWait, avgWaitStr, sizeof(avgWaitStr));
    formatDuration(avgService, avgServiceStr, sizeof(avgServiceStr));
    formatDuration(server.totalServiceSeconds, serverServiceStr, sizeof(serverServiceStr));

    fprintf(fp, "\n================ DAILY REPORT ================\n");
    fprintf(fp, "Generated: %s\n", current);
    fprintf(fp, "Total Arrivals : %d\n", stats.totalArrivals);
    fprintf(fp, "Total Served   : %d\n", stats.totalServed);
    fprintf(fp, "Average Wait   : %s (mm:ss)\n", avgWaitStr);
    fprintf(fp, "Average Service: %s (mm:ss)\n", avgServiceStr);
    fprintf(fp, "Maximum Queue  : %d\n", stats.maxQueueLength);
    fprintf(fp, "Server         : %d\n", server.id);
    fprintf(fp,
            "Server %d: Served=%d | Service=%s (mm:ss)\n",
            server.id,
            server.customersServed,
            serverServiceStr);

    fprintf(fp, "===============================================\n");
    fclose(fp);

    printf("\nDaily report saved to %s\n", REPORT_FILE);
}

/* ---------- Customer creation ---------- */

Customer *createCustomer(void) {
    Customer *c = (Customer *)malloc(sizeof(Customer));

    if (!c)
        return NULL;

    memset(c, 0, sizeof(Customer));

    c->id = nextCustomerId++;

    printf("Customer name: ");
    readLine(c->name, MAX_NAME);

    if (strlen(c->name) == 0)
        strcpy(c->name, "Guest");

    printf("Service type (e.g. Billing/Grocery/Return): ");
    readLine(c->service, MAX_SERVICE);

    if (strlen(c->service) == 0)
        strcpy(c->service, "General");

    c->arrival = time(NULL);

    stats.totalArrivals++;

    saveArrivalToFile(c);

    return c;
}

void addCustomer(void) {
    clearScreen();
    printf(CYAN "ADD CUSTOMER\n" RESET);
    printLine();

    Customer *c = createCustomer();

    if (!c) {
        printf(RED "Error: Could not add customer (memory allocation failed).\n" RESET);
        wait();
        return;
    }

    queueInsert(&queue, c);

    int qSize = waitingCount();

    if (qSize > stats.maxQueueLength)
        stats.maxQueueLength = qSize;

    printf(GREEN "\nCustomer #%d added successfully.\n" RESET, c->id);
    printf("Arrival recorded using system time.\n");
    printf("Current waiting queue: %d\n", qSize);

    wait();
}

/* ---------- Service processing ---------- */

/* Move exactly one waiting customer from the queue to the idle server. */
void startService(void) {
    if (server.busy) {
        printf(RED "Server is already busy.\n" RESET);
        return;
    }

    Customer *c = getNextCustomer();

    if (!c) {
        printf(RED "Queue is empty. No one to serve.\n" RESET);
        return;
    }

    c->start = time(NULL);
    c->waitSeconds = (int)difftime(c->start, c->arrival);

    server.current = c;
    server.busy = 1;

    saveServerState(c);

    printf(CYAN "\n[EVENT] Service STARTED\n" RESET);
    printf("Customer     : #%d (%s)\n", c->id, c->name);

    char waitStr[16];
    formatDuration(c->waitSeconds, waitStr, sizeof(waitStr));
    printf("Wait time    : %s (mm:ss)\n", waitStr);
}

/* Shared completion logic used by both a manual "Complete Service" and an
   automatic completion triggered by hitting MAX_SERVICE_SECONDS. */
/* Shared end-of-service steps keep manual and timed completion consistent. */
void finalizeService(Customer *c, int autoCompleted) {

    server.customersServed++;
    server.totalServiceSeconds += c->serviceSeconds;

    stats.totalServed++;
    stats.totalWaitSeconds += c->waitSeconds;
    stats.totalServiceSeconds += c->serviceSeconds;

    pushHistory(&server.history, c);
    saveServiceToFile(c);

    char arrival[40], start[40], completion[40];
    formatTime(c->arrival, arrival, sizeof(arrival));
    formatTime(c->start, start, sizeof(start));
    formatTime(c->completion, completion, sizeof(completion));

    printLine();
    if (autoCompleted)
        printf(YELLOW "CUSTOMER AUTO-COMPLETED\n" RESET);
    else
        printf(GREEN "CUSTOMER COMPLETED\n" RESET);
    printLine();
    printf("Customer ID       : %d\n", c->id);
    printf("Name              : %s\n", c->name);
    printf("Arrival Time      : %s\n", arrival);
    printf("Start Time        : %s\n", start);

    char waitStr[16], serviceStr[16];
    formatDuration(c->waitSeconds, waitStr, sizeof(waitStr));
    formatDuration(c->serviceSeconds, serviceStr, sizeof(serviceStr));
    printf("Wait Time         : %s (mm:ss)\n", waitStr);
    printf("Service Time      : %s (mm:ss)\n", serviceStr);
    printf("Completion Time   : %s\n", completion);
    printf("Customers Waiting : %d\n", waitingCount());

    if (autoCompleted) {
        printf(YELLOW "\n*** Maximum service time of %d minutes reached. "
               "Service was completed automatically. ***\n" RESET,
               MAX_SERVICE_SECONDS / 60);
    }

    printLine();

    clearServerState();

    free(c);
    server.current = NULL;
    server.busy = 0;

    /* Automatically pull the next waiting customer (if any) into service,
       so the server doesn't sit idle waiting for a manual "Start Service". */
    if (!isQueueEmpty(&queue)) {
        printf(CYAN "\n[EVENT] Auto-starting next customer in queue...\n" RESET);
        startService();
    }
}

void completeService(void) {
    clearScreen();
    printf(CYAN "COMPLETE SERVICE\n" RESET);
    printLine();

    if (!server.busy || !server.current) {
        printf(RED "Server has no active customer.\n" RESET);
        wait();
        return;
    }

    Customer *c = server.current;

    c->completion = time(NULL);
    c->serviceSeconds = (int)difftime(c->completion, c->start);

    if (c->serviceSeconds < 0)
        c->serviceSeconds = 0;

    finalizeService(c, 0);

    wait();
}

/* Checks whether the customer currently being served has exceeded the
   maximum allowed service time (MAX_SERVICE_SECONDS). If so, the service
   is completed automatically and a notice is shown. This is checked once
   per menu cycle since the program has no background timer/thread. */
/* This check runs during the menu loop; it is not a background timer. */
void checkMaxServiceTime(void) {
    if (!server.busy || !server.current)
        return;

    time_t now = time(NULL);
    long elapsed = (long)difftime(now, server.current->start);

    if (elapsed < MAX_SERVICE_SECONDS)
        return;

    Customer *c = server.current;

    c->completion = c->start + MAX_SERVICE_SECONDS;
    c->serviceSeconds = MAX_SERVICE_SECONDS;

    printf(RED "\n[ALERT] Maximum service time of %d minutes reached for "
           "Customer #%d (%s).\n" RESET,
           MAX_SERVICE_SECONDS / 60, c->id, c->name);

    finalizeService(c, 1);

    /* This runs at the top of the main loop, before printMenu() clears the
       screen -- without pausing here, the alert above would be wiped out
       before the user ever gets to read it. */
    wait();
}

/* ---------- Display ---------- */

void displayQueue(void) {
    printf(CYAN "\nQUEUE\n" RESET);
    printLine();

    if (isQueueEmpty(&queue)) {
        printf(YELLOW "Empty\n" RESET);
        return;
    }

    Customer *current = queue.front;

    while (current) {
        printf("#%-5d %-20s %-18s\n",
               current->id,
               current->name,
               current->service);

        current = current->next;
    }
}

void displaySystemStatus(void) {
    clearScreen();
    printLine();
    printf(CYAN " QUEUE - LIVE STATUS\n" RESET);
    printLine();

    printf("Waiting customers : %d\n", waitingCount());

    printf(CYAN "\nSERVER\n" RESET);
    printLine();

    if (server.busy && server.current) {
        printf(YELLOW "Server %d : BUSY" RESET " | Customer #%d | %s\n",
               server.id, server.current->id, server.current->name);
    } else {
        printf(GREEN "Server %d : AVAILABLE\n" RESET, server.id);
    }

    displayQueue();

    wait();
}

void displayStatistics(void) {
    clearScreen();

    long avgWait = stats.totalServed
                       ? stats.totalWaitSeconds / stats.totalServed
                       : 0;

    long avgService = stats.totalServed
                           ? stats.totalServiceSeconds / stats.totalServed
                           : 0;

    char avgWaitStr[16], avgServiceStr[16], serverServiceStr[16];
    formatDuration(avgWait, avgWaitStr, sizeof(avgWaitStr));
    formatDuration(avgService, avgServiceStr, sizeof(avgServiceStr));
    formatDuration(server.totalServiceSeconds, serverServiceStr, sizeof(serverServiceStr));

    printLine();
    printf(CYAN "DAILY STATISTICS\n" RESET);
    printLine();

    printf("Total arrivals       : %d\n", stats.totalArrivals);
    printf("Total served         : %d\n", stats.totalServed);
    printf("Average wait time    : %s (mm:ss)\n", avgWaitStr);
    printf("Average service time : %s (mm:ss)\n", avgServiceStr);
    printf("Maximum queue length : %d\n", stats.maxQueueLength);

    printf(CYAN "\nSERVER PERFORMANCE\n" RESET);
    printLine();

    printf("Server %d | Served: %d | Service: %s (mm:ss)\n",
           server.id, server.customersServed, serverServiceStr);

    printLine();

    wait();
}

/* ---------- Stack history ---------- */

void displayServerHistory(void) {
    clearScreen();
    printf(CYAN "\nSERVICE HISTORY - SERVER %d (%d completed)\n" RESET,
           server.id, server.history.size);
    printLine();

    if (!server.history.top) {
        printf(YELLOW "No completed service yet.\n" RESET);
        wait();
        return;
    }

    HistoryNode *node = server.history.top;
    int count = 1;

    while (node) {
        char start[40], completion[40];

        formatTime(node->start, start, sizeof(start));
        formatTime(node->completion, completion, sizeof(completion));

        char serviceStr[16];
        formatDuration(node->serviceSeconds, serviceStr, sizeof(serviceStr));

        printf("%d. Customer #%d - %s | %s | Start:%s | End:%s | %s (mm:ss)\n",
               count++,
               node->customerId,
               node->customerName,
               node->service,
               start,
               completion,
               serviceStr);

        node = node->next;
    }

    wait();
}

/* ---------- Menu ---------- */

void printMenu(void) {
    clearScreen();
    printf("\n");
    printLine();
    printf(CYAN "      SUPERSHOP QUEUE MANAGEMENT SYSTEM\n" RESET);
    printf(CYAN "      (Single Server / Single Queue)\n" RESET);
    printLine();

    printf(GREEN "1.  Add Customer\n" RESET);
    printf(GREEN "2.  Start Service\n" RESET);
    printf(GREEN "3.  Complete Service\n" RESET);
    printf(GREEN "4.  View Live Queue & Server\n" RESET);
    printf(GREEN "5.  View Daily Statistics\n" RESET);
    printf(GREEN "6.  View Server Stack History\n" RESET);
    printf(GREEN "7.  Exit\n" RESET);

    printLine();
    printf("Choose: ");
}

void cleanup(void) {
    Customer *c;

    while ((c = dequeue(&queue)) != NULL)
        free(c);

    if (server.current) {
        free(server.current);
        server.current = NULL;
    }

    HistoryNode *node = server.history.top;

    while (node) {
        HistoryNode *next = node->next;
        free(node);
        node = next;
    }

    server.history.top = NULL;
}

/* ---------- Main ---------- */

/* Startup restores saved data; the loop then handles one menu choice at a time. */
int main(void) {
    initQueue(&queue);
    initServer();

    clearScreen();
    printf(GREEN "===============================================\n" RESET);
    printf(GREEN "  Welcome to SUPERSHOP Queue Management System \n" RESET);
    printf(GREEN "===============================================\n" RESET);
    printf("System time is recorded using the C time.h library.\n");

    /* Rebuild completed-customer tracking, the server history stack, and
       persistent statistics from service_history.txt BEFORE touching
       customers.txt, so loadCustomersFromFile() knows who to skip and the
       numbers Option 5/6 show already include every customer served in a
       previous run. */
    loadServiceHistory();

    int loaded = loadCustomersFromFile();
    if (loaded > 0)
        printf(CYAN "Loaded %d customer(s) from %s.\n" RESET, loaded, DATA_FILE);

    /* Restore whoever was mid-service when the program last closed, using
       their real (wall-clock) start time, so elapsed service time keeps
       counting through the downtime instead of resetting. */
    restoreServerState();

    /* If customers were reloaded into the queue but the server is idle,
       automatically start serving the first one instead of leaving the
       server sitting empty until a manual "Start Service". */
    if (!server.busy && !isQueueEmpty(&queue)) {
        printf(CYAN "\n[EVENT] Auto-starting next customer in queue...\n" RESET);
        startService();
    }

    /* Pause here so all of the startup messages above stay on screen until
       the user is ready -- otherwise the first printMenu() call clears the
       console before anyone gets to read them. */
    wait();

    int choice;

    do {
        checkMaxServiceTime();
        printMenu();

        if (scanf("%d", &choice) != 1) {
            clearInput();
            printf(RED "Invalid choice.\n" RESET);
            wait();
            continue;
        }
        clearInput();

        switch (choice) {
            case 1:
                addCustomer();
                break;

            case 2:
                clearScreen();
                printf(CYAN "START SERVICE\n" RESET);
                printLine();
                startService();
                wait();
                break;

            case 3:
                completeService();
                break;

            case 4:
                displaySystemStatus();
                break;

            case 5:
                displayStatistics();
                break;

            case 6:
                displayServerHistory();
                break;

            case 7:
                writeDailyReport();
                cleanup();
                printf(CYAN "Thank you. Goodbye!\n" RESET);
                break;

            default:
                printf(RED "Invalid choice. Try again.\n" RESET);
                wait();
        }

    } while (choice != 7);

    return 0;
}
