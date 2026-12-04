/*
 * scheduler_host.c - run several untrusted scripts side by side.
 *
 * Each script ("agent") gets its own interpreter state, with its own memory
 * limit, so agents share nothing and one cannot read or break another. The
 * host runs them in turns on one thread: in EC_LIMIT_YIELD mode a run
 * returns EC_YIELD when its slice of instructions is used up, and
 * ec_resume() continues it on its next turn. Agents talk only through
 * messages the host copies between states.
 *
 * Every way an agent can misbehave is contained:
 *   - an endless loop uses up its CPU allowance and is cancelled,
 *   - allocating without end hits its memory limit,
 *   - an uncaught error ends that agent with a report,
 * and the other agents carry on.
 *
 *   scheduler_host agents/producer.ec agents/consumer.ec ...
 */
#include <easyc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_AGENTS    16
#define INBOX_SIZE    32
#define SLICE         1000      /* instructions per turn */
#define MAX_SLICES    300       /* CPU allowance: turns an agent may use */
#define MEMORY_LIMIT  (1u << 20) /* bytes per agent */

typedef enum { READY, RUNNING, FINISHED, STOPPED } AgentState;

typedef struct Agent {
    char        name[64];  /* the file name without directory and .ec */
    ec_State   *S;
    ec_Module  *m;
    AgentState  state;
    int         exit_code;
    int         slices;
    char       *inbox[INBOX_SIZE]; /* a ring of messages (copies, owned by the host) */
    int         head, count;
    int         line_start;        /* the next output starts a line: prefix it */
} Agent;

static Agent agents[MAX_AGENTS];
static int nagents;

static Agent *find_agent(const char *name) {
    int i;
    for (i = 0; i < nagents; i++)
        if (strcmp(agents[i].name, name) == 0) return &agents[i];
    return NULL;
}

/* ---- natives: the only way an agent reaches outside its state ---- */

/* void send(string to, string msg) */
static ec_Status nat_send(ec_State *S, void *ud) {
    Agent *from = (Agent *)ud;
    const char *to_name = ec_to_string(S, 0, NULL);
    size_t len = 0;
    const char *msg = ec_to_string(S, 1, &len);
    Agent *to = find_agent(to_name);
    char *copy;
    (void)from;
    if (!to) return ec_throw(S, 1, "no agent named '%s'", to_name);
    if (to->state == FINISHED || to->state == STOPPED)
        return ec_throw(S, 2, "agent '%s' is not running", to_name);
    if (to->count == INBOX_SIZE) return ec_throw(S, 3, "the inbox of '%s' is full", to_name);
    copy = (char *)malloc(len + 1);
    if (!copy) return ec_throw(S, 4, "out of memory");
    memcpy(copy, msg, len);
    copy[len] = '\0';
    to->inbox[(to->head + to->count) % INBOX_SIZE] = copy;
    to->count++;
    return EC_OK;
}

/* int inbox_size() */
static ec_Status nat_inbox_size(ec_State *S, void *ud) {
    return ec_push_int(S, ((Agent *)ud)->count);
}

/* string receive(): the oldest message; throws if there is none */
static ec_Status nat_receive(ec_State *S, void *ud) {
    Agent *a = (Agent *)ud;
    char *msg;
    ec_Status st;
    if (a->count == 0) return ec_throw(S, 1, "the inbox is empty");
    msg = a->inbox[a->head];
    a->head = (a->head + 1) % INBOX_SIZE;
    a->count--;
    st = ec_push_cstring(S, msg); /* the state copies it */
    free(msg);
    return st;
}

/* print output: every line prefixed with the agent's name */
static void agent_out(void *ud, const char *s, size_t n) {
    Agent *a = (Agent *)ud;
    size_t i;
    for (i = 0; i < n; i++) {
        if (a->line_start) printf("%-9s| ", a->name);
        putchar(s[i]);
        a->line_start = s[i] == '\n';
    }
}

/* Uncaught errors are reported from ec_last_error() instead. */
static void agent_err(void *ud, const char *s, size_t n) {
    (void)ud;
    (void)s;
    (void)n;
}

/* ---- loading ---- */

static int read_file(void *ud, const char *path, char **data, size_t *len) {
    FILE *f = fopen(path, "rb");
    long n;
    (void)ud;
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    *data = (char *)malloc((size_t)n + 1);
    if (!*data || fread(*data, 1, (size_t)n, f) != (size_t)n) {
        free(*data);
        fclose(f);
        return -1;
    }
    fclose(f);
    *len = (size_t)n;
    return 0;
}

static void free_file(void *ud, char *data, size_t len) {
    (void)ud;
    (void)len;
    free(data);
}

static void agent_name(const char *path, char *out, size_t size) {
    const char *base = path, *p, *dot;
    size_t n;
    for (p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    dot = strrchr(base, '.');
    n = dot && dot > base ? (size_t)(dot - base) : strlen(base);
    if (n >= size) n = size - 1;
    memcpy(out, base, n);
    out[n] = '\0';
}

static void print_diagnostics(ec_State *S) {
    size_t n = 0, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    for (i = 0; i < n; i++) {
        char buf[512];
        ec_diagnostic_format(&d[i], NULL, 0, EC_FORMAT_NO_SNIPPET, buf, sizeof buf);
        fprintf(stderr, "%s\n", buf);
    }
    ec_clear_diagnostics(S);
}

static int load_agent(Agent *a, const char *path) {
    ec_Config cfg;
    ec_config_init(&cfg);
    cfg.memory_limit = MEMORY_LIMIT;
    cfg.instruction_limit = SLICE;
    cfg.limit_mode = EC_LIMIT_YIELD;
    cfg.out = agent_out;
    cfg.err = agent_err;
    cfg.io_ud = a;
    cfg.read_file = read_file;
    cfg.free_file = free_file;
    agent_name(path, a->name, sizeof a->name);
    a->line_start = 1;
    a->S = ec_new(&cfg);
    if (!a->S) return -1;
    if (ec_register_native(a->S, "void send(string to, string msg)", nat_send, a) != EC_OK ||
        ec_register_native(a->S, "int inbox_size()", nat_inbox_size, a) != EC_OK ||
        ec_register_native(a->S, "string receive()", nat_receive, a) != EC_OK ||
        ec_load_file(a->S, path, &a->m) != EC_OK) {
        print_diagnostics(a->S);
        return -1;
    }
    return 0;
}

/* ---- scheduling ---- */

/* Give agent a one turn. Returns 1 while it still has work to do. */
static int run_turn(Agent *a) {
    ec_Status st;
    const ec_ErrorInfo *e;
    if (a->state == READY) {
        a->state = RUNNING;
        st = ec_run_main(a->S, a->m, &a->exit_code);
    } else {
        st = ec_resume(a->S);
    }
    a->slices++;
    if (st == EC_YIELD) {
        if (a->slices < MAX_SLICES) return 1;
        ec_cancel(a->S);
        printf("%-9s* stopped: used its CPU allowance (%d x %d instructions)\n", a->name,
               MAX_SLICES, SLICE);
        a->state = STOPPED;
        return 0;
    }
    if (!a->line_start) agent_out(a, "\n", 1);
    switch (st) {
    case EC_OK:
        printf("%-9s* finished with exit code %d after %d turn%s\n", a->name, a->exit_code,
               a->slices, a->slices == 1 ? "" : "s");
        a->state = FINISHED;
        return 0;
    case EC_ERR_MEMORY:
        printf("%-9s* stopped: memory limit (%u KiB) exceeded\n", a->name, MEMORY_LIMIT >> 10);
        break;
    case EC_ERR_RUNTIME:
        e = ec_last_error(a->S);
        printf("%-9s* failed: %s (line %u)\n", a->name, e ? e->message : "?",
               e ? (unsigned)e->line : 0u);
        if (e && e->trace) printf("%s", e->trace);
        break;
    default:
        printf("%-9s* stopped: %s\n", a->name, ec_status_name(st));
        print_diagnostics(a->S);
        break;
    }
    a->state = STOPPED;
    return 0;
}

int main(int argc, char **argv) {
    int i, active, round = 0;
    if (argc < 2) {
        fprintf(stderr, "usage: scheduler_host <agent.ec>...\n");
        return 2;
    }
    if (argc - 1 > MAX_AGENTS) {
        fprintf(stderr, "scheduler_host: at most %d agents\n", MAX_AGENTS);
        return 2;
    }
    for (i = 1; i < argc; i++) {
        Agent *a = &agents[nagents++];
        if (load_agent(a, argv[i]) != 0) {
            fprintf(stderr, "scheduler_host: cannot load '%s'\n", argv[i]);
            a->state = STOPPED;
        }
    }

    /* Round robin until every agent has finished or been stopped. */
    do {
        active = 0;
        round++;
        for (i = 0; i < nagents; i++)
            if (agents[i].state == READY || agents[i].state == RUNNING)
                active += run_turn(&agents[i]);
    } while (active);
    printf("all agents done after %d rounds\n", round);

    for (i = 0; i < nagents; i++) {
        Agent *a = &agents[i];
        while (a->count) {
            free(a->inbox[a->head]);
            a->head = (a->head + 1) % INBOX_SIZE;
            a->count--;
        }
        ec_free(a->S);
    }
    return 0;
}
