/*
 * robot_host.c - a small application that embeds EasyC.
 *
 * The robot lives in C. The script decides how it behaves: the host
 * declares a struct and constants the script can use, registers native
 * functions that read and move the robot, loads the script, calls the
 * script's exported functions, and calls back a function the script gave
 * it.
 *
 *   robot_host robot.ec
 */
#include <easyc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Shared with the script by layout: `struct Status { int x; int energy; }`. */
typedef struct Status {
    int x;
    int energy;
} Status;

typedef struct Robot {
    Status  st;
    int     low;    /* call `alert` when energy drops below this */
    ec_Ref *alert;  /* a script function, kept alive by the reference */
} Robot;

/* ---- native functions: arguments at stack indices 0..n-1 ---- */

static ec_Status robot_status(ec_State *S, void *ud) {
    return ec_push_struct(S, "Status", &((Robot *)ud)->st);
}

static ec_Status robot_move(ec_State *S, void *ud) {
    Robot *r = (Robot *)ud;
    int dx = (int)ec_to_int(S, 0);
    int cost = dx < 0 ? -dx : dx;
    if (cost > r->st.energy) return ec_throw(S, 1, "needs %d energy, has %d", cost, r->st.energy);
    r->st.x += dx;
    r->st.energy -= cost;
    return EC_OK;
}

/* void when_low(int below, AlertFn f): remember the callback. */
static ec_Status when_low(ec_State *S, void *ud) {
    Robot *r = (Robot *)ud;
    if (r->alert) ec_ref_release(S, r->alert);
    r->low = (int)ec_to_int(S, 0);
    r->alert = ec_ref_new(S, 1);
    return r->alert ? EC_OK : EC_ERR_MEMORY;
}

static ec_Status say(ec_State *S, void *ud) {
    (void)ud;
    printf("  [robot] %s\n", ec_to_string(S, 0, NULL));
    return EC_OK;
}

/* ---- loading the script from disk ---- */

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

static void write_err(void *ud, const char *data, size_t len) {
    (void)ud;
    (void)data;
    (void)len; /* errors are reported below from ec_last_error() instead */
}

/* ---- error reporting ---- */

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

static void report(ec_State *S, const char *what, ec_Status st) {
    const ec_ErrorInfo *e = ec_last_error(S);
    if (st == EC_ERR_RUNTIME && e) {
        printf("%s failed: %s (code %d) at line %u\n", what, e->message, e->code,
               (unsigned)e->line);
    } else {
        printf("%s failed: %s\n", what, ec_status_name(st));
        print_diagnostics(S);
    }
}

/* Call the script's alert function (if it set one) when energy runs low. */
static void check_battery(ec_State *S, Robot *r) {
    ec_Status st;
    if (!r->alert || r->st.energy >= r->low) return;
    ec_push_ref(S, r->alert);
    ec_push_int(S, r->st.energy);
    if ((st = ec_call_value(S, -2, 1)) != EC_OK) report(S, "alert", st);
    ec_pop(S, 1); /* the function */
    ec_ref_release(S, r->alert); /* alert once */
    r->alert = NULL;
}

int main(int argc, char **argv) {
    static const ec_TypeDesc status_type = {EC_KIND_STRUCT, "Status", "int x; int energy;",
                                            sizeof(Status), NULL, NULL};
    Robot robot = {{0, 7}, 0, NULL};
    ec_Config cfg;
    ec_State *S;
    ec_Module *m;
    ec_Status st;
    int tick;

    if (argc != 2) {
        fprintf(stderr, "usage: robot_host <script.ec>\n");
        return 2;
    }

    ec_config_init(&cfg);
    cfg.memory_limit = 16u << 20;
    cfg.instruction_limit = 1000000;
    cfg.read_file = read_file;
    cfg.free_file = free_file;
    cfg.err = write_err;
    S = ec_new(&cfg);
    if (!S) return 1;

    /* Types and constants first: native prototypes and scripts can use them. */
    if (ec_register_type(S, &status_type) != EC_OK ||
        ec_declare(S, "const int MAX_ENERGY = 7;\n"
                      "typedef void (*AlertFn)(int energy);\n") != EC_OK ||
        ec_register_native(S, "Status robot_status()", robot_status, &robot) != EC_OK ||
        ec_register_native(S, "void robot_move(int dx)", robot_move, &robot) != EC_OK ||
        ec_register_native(S, "void say(string text)", say, NULL) != EC_OK ||
        ec_register_native(S, "void when_low(int below, AlertFn f)", when_low, &robot) != EC_OK) {
        print_diagnostics(S);
        ec_free(S);
        return 1;
    }

    if (ec_load_file(S, argv[1], &m) != EC_OK) {
        print_diagnostics(S);
        ec_free(S);
        return 1;
    }

    /* string robot_name() */
    if ((st = ec_call(S, m, "robot_name", 0)) != EC_OK) {
        report(S, "robot_name", st);
    } else {
        printf("script robot: %s\n", ec_to_string(S, -1, NULL));
        ec_pop(S, 1);
    }

    /* void setup() */
    if ((st = ec_call(S, m, "setup", 0)) != EC_OK) report(S, "setup", st);

    /* void on_tick(int tick, int target) */
    for (tick = 1; tick <= 6; tick++) {
        ec_push_int(S, tick);
        ec_push_int(S, 8);
        if ((st = ec_call(S, m, "on_tick", 2)) != EC_OK) report(S, "on_tick", st);
        check_battery(S, &robot);
    }
    printf("robot at x=%d with energy %d\n", robot.st.x, robot.st.energy);

    /* int score(int hits, double seconds), once fine and once with bad input */
    ec_push_int(S, 3);
    ec_push_double(S, 4.5);
    if ((st = ec_call(S, m, "score", 2)) == EC_OK) {
        printf("score: %lld\n", (long long)ec_to_int(S, -1));
        ec_pop(S, 1);
    } else {
        report(S, "score", st);
    }
    ec_push_int(S, 3);
    ec_push_double(S, 0.0);
    if ((st = ec_call(S, m, "score", 2)) != EC_OK) report(S, "score", st);

    ec_free(S);
    return 0;
}
