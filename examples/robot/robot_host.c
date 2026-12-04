/*
 * robot_host.c - a small application that embeds EasyC.
 *
 * The robot lives in C. The script decides how it behaves: the host
 * registers native functions that read and move the robot, loads the
 * script, and calls the script's exported functions.
 *
 *   robot_host robot.ec
 */
#include <easyc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Robot {
    int x;
    int energy;
} Robot;

/* ---- native functions: arguments at stack indices 0..n-1 ---- */

static ec_Status robot_x(ec_State *S, void *ud) {
    return ec_push_int(S, ((Robot *)ud)->x);
}

static ec_Status robot_energy(ec_State *S, void *ud) {
    return ec_push_int(S, ((Robot *)ud)->energy);
}

static ec_Status robot_move(ec_State *S, void *ud) {
    Robot *r = (Robot *)ud;
    int dx = (int)ec_to_int(S, 0);
    int cost = dx < 0 ? -dx : dx;
    if (cost > r->energy) return ec_throw(S, 1, "needs %d energy, has %d", cost, r->energy);
    r->x += dx;
    r->energy -= cost;
    return EC_OK;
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

int main(int argc, char **argv) {
    Robot robot = {0, 7};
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

    ec_register_native(S, "int robot_x()", robot_x, &robot);
    ec_register_native(S, "int robot_energy()", robot_energy, &robot);
    ec_register_native(S, "void robot_move(int dx)", robot_move, &robot);
    ec_register_native(S, "void say(string text)", say, NULL);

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

    /* void on_tick(int tick, int target) */
    for (tick = 1; tick <= 6; tick++) {
        ec_push_int(S, tick);
        ec_push_int(S, 8);
        if ((st = ec_call(S, m, "on_tick", 2)) != EC_OK) report(S, "on_tick", st);
    }
    printf("robot at x=%d with energy %d\n", robot.x, robot.energy);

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
