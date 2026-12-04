/*
 * warehouse_host.c - an application whose business rules are scripts.
 *
 * It shows three things the robot example does not:
 *   - handles: scripts refer to the application's own records (`Item *`)
 *     without seeing or forging pointers, and resources (`Report *`) that
 *     have a lifetime, with a finalizer that catches reports a script forgot
 *     to close;
 *   - hot reload: a newer version of the rules is loaded while the
 *     application runs, and later calls use it;
 *   - an in-application console (ec_Session) that evaluates EasyC typed by
 *     an operator, with the same natives and the loaded rules in scope.
 *
 *   warehouse_host rules_v1.ec rules_v2.ec < console.txt
 */
#include <easyc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the application's data ---- */

typedef struct Item {
    const char *name;
    int         price; /* cents */
    int         stock;
} Item;

static Item items[] = {
    {"bolt", 25, 4},
    {"nut", 10, 120},
    {"washer", 5, 60},
};
#define NITEMS ((int)(sizeof items / sizeof items[0]))

typedef struct Report {
    char  title[64];
    char *text;
    size_t len;
} Report;

static int reports_leaked;
static int in_console; /* uncaught errors are printed by the runtime only there */

/* ---- natives ---- */

static Item *item_arg(ec_State *S, int index) {
    return (Item *)ec_to_handle(S, index, "Item");
}

/* Item *find_item(string name) */
static ec_Status nat_find_item(ec_State *S, void *ud) {
    const char *name = ec_to_string(S, 0, NULL);
    int i;
    (void)ud;
    for (i = 0; i < NITEMS; i++)
        if (strcmp(items[i].name, name) == 0) return ec_push_handle(S, "Item", &items[i]);
    return ec_push_handle(S, "Item", NULL);
}

/* int item_count() */
static ec_Status nat_item_count(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_int(S, NITEMS);
}

/* Item *item_at(int i) */
static ec_Status nat_item_at(ec_State *S, void *ud) {
    int64_t i = ec_to_int(S, 0);
    (void)ud;
    if (i < 0 || i >= NITEMS) return ec_throw(S, 1, "no item %lld", (long long)i);
    return ec_push_handle(S, "Item", &items[i]);
}

/* string item_name(Item *it), int item_price(Item *it), int item_stock(Item *it) */
static ec_Status nat_item_field(ec_State *S, void *ud) {
    Item *it = item_arg(S, 0);
    const char *field = (const char *)ud;
    if (!it) return ec_throw(S, 1, "%s of a NULL item", field);
    if (strcmp(field, "item_name") == 0) return ec_push_cstring(S, it->name);
    if (strcmp(field, "item_price") == 0) return ec_push_int(S, it->price);
    return ec_push_int(S, it->stock);
}

/* void restock(Item *it, int count) */
static ec_Status nat_restock(ec_State *S, void *ud) {
    Item *it = item_arg(S, 0);
    int64_t n = ec_to_int(S, 1);
    (void)ud;
    if (!it) return ec_throw(S, 1, "restock of a NULL item");
    if (n <= 0 || n > 100000) return ec_throw(S, 2, "cannot restock %lld units", (long long)n);
    it->stock += (int)n;
    return EC_OK;
}

/* Report *report_open(string title) */
static ec_Status nat_report_open(ec_State *S, void *ud) {
    Report *r = (Report *)calloc(1, sizeof *r);
    (void)ud;
    if (!r) return ec_throw(S, 1, "out of memory");
    snprintf(r->title, sizeof r->title, "%s", ec_to_string(S, 0, NULL));
    return ec_push_handle(S, "Report", r);
}

/* void report_line(Report *r, string line) */
static ec_Status nat_report_line(ec_State *S, void *ud) {
    Report *r = (Report *)ec_to_handle(S, 0, "Report");
    size_t n = 0;
    const char *line = ec_to_string(S, 1, &n);
    char *grown;
    (void)ud;
    if (!r) return ec_throw(S, 1, "report_line on a NULL report");
    grown = (char *)realloc(r->text, r->len + n + 2);
    if (!grown) return ec_throw(S, 2, "out of memory");
    r->text = grown;
    memcpy(r->text + r->len, line, n);
    r->len += n;
    r->text[r->len++] = '\n';
    r->text[r->len] = '\0';
    return EC_OK;
}

static void report_free(Report *r) {
    free(r->text);
    free(r);
}

/* void report_close(Report *r): prints the report. Using it afterwards is an
 * error the runtime raises (closed resources never reach a native). */
static ec_Status nat_report_close(ec_State *S, void *ud) {
    Report *r = (Report *)ec_close_handle(S, 0);
    (void)ud;
    if (!r) return ec_throw(S, 1, "report_close on a NULL report");
    printf("+-- %s\n", r->title);
    if (r->text) {
        const char *p = r->text, *nl;
        while ((nl = strchr(p, '\n')) != NULL) {
            printf("| %.*s\n", (int)(nl - p), p);
            p = nl + 1;
        }
    }
    printf("+--\n");
    report_free(r);
    return EC_OK;
}

/* A report the script never closed, freed by the garbage collector (or by
 * ec_free). It must not call the API. */
static void report_finalize(void *ud, void *ptr) {
    Report *r = (Report *)ptr;
    (void)ud;
    printf("warning: report '%s' was never closed\n", r->title);
    reports_leaked++;
    report_free(r);
}

/* ---- set-up ---- */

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

static void write_out(void *ud, const char *s, size_t n) {
    (void)ud;
    fwrite(s, 1, n, stdout);
}

/* Uncaught errors: the message and trace, as the runtime writes them. The
 * application's own calls report errors from ec_last_error() instead. */
static void write_err(void *ud, const char *s, size_t n) {
    (void)ud;
    if (in_console) fwrite(s, 1, n, stdout); /* stdout keeps the transcript in order */
}

static void print_diagnostics(ec_State *S, const char *src, size_t len) {
    size_t n = 0, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    for (i = 0; i < n; i++) {
        char buf[1024];
        size_t k = ec_diagnostic_format(&d[i], src, len, src ? 0 : EC_FORMAT_NO_SNIPPET, buf,
                                        sizeof buf);
        printf("%s%s", buf, k && k < sizeof buf && buf[k - 1] == '\n' ? "" : "\n");
    }
    ec_clear_diagnostics(S);
}

static int setup(ec_State *S) {
    static const ec_TypeDesc item_type = {EC_KIND_HANDLE, "Item", NULL, 0, NULL, NULL};
    static const ec_TypeDesc report_type = {EC_KIND_RESOURCE, "Report", NULL, 0,
                                            report_finalize, NULL};
    if (ec_register_type(S, &item_type) != EC_OK || ec_register_type(S, &report_type) != EC_OK ||
        ec_register_native(S, "Item *find_item(string name)", nat_find_item, NULL) != EC_OK ||
        ec_register_native(S, "int item_count()", nat_item_count, NULL) != EC_OK ||
        ec_register_native(S, "Item *item_at(int i)", nat_item_at, NULL) != EC_OK ||
        ec_register_native(S, "string item_name(Item *it)", nat_item_field, "item_name") != EC_OK ||
        ec_register_native(S, "int item_price(Item *it)", nat_item_field, "item_price") != EC_OK ||
        ec_register_native(S, "int item_stock(Item *it)", nat_item_field, "item_stock") != EC_OK ||
        ec_register_native(S, "void restock(Item *it, int count)", nat_restock, NULL) != EC_OK ||
        ec_register_native(S, "Report *report_open(string title)", nat_report_open, NULL) != EC_OK ||
        ec_register_native(S, "void report_line(Report *r, string line)", nat_report_line, NULL) !=
            EC_OK ||
        ec_register_native(S, "void report_close(Report *r)", nat_report_close, NULL) != EC_OK) {
        print_diagnostics(S, NULL, 0);
        return -1;
    }
    return 0;
}

/* ---- calling the rules ---- */

static void quote(ec_State *S, ec_Module *rules, const char *item, int qty) {
    ec_Status st;
    int i;
    for (i = 0; i < NITEMS && strcmp(items[i].name, item) != 0; i++) {
    }
    ec_push_handle(S, "Item", i < NITEMS ? &items[i] : NULL);
    ec_push_int(S, qty);
    st = ec_call(S, rules, "quote", 2);
    if (st == EC_OK) {
        long long cents = (long long)ec_to_int(S, -1);
        printf("quote %d %s: %lld.%02lld\n", qty, item, cents / 100, cents % 100);
        ec_pop(S, 1);
    } else {
        const ec_ErrorInfo *e = ec_last_error(S);
        printf("quote %d %s refused: %s (code %d)\n", qty, item,
               e ? e->message : ec_status_name(st), e ? e->code : 0);
    }
}

static void call_void(ec_State *S, ec_Module *rules, const char *fn) {
    ec_Status st = ec_call(S, rules, fn, 0);
    if (st != EC_OK) printf("%s failed: %s\n", fn, ec_status_name(st));
}

/* ---- the console ---- */

static void console(ec_State *S, const char *rules_path) {
    ec_Session *sess = ec_session_new(S);
    char line[1024], input[8192];
    size_t inlen = 0;
    if (!sess) return;
    /* The current rules' declarations are visible in the console too. */
    if (ec_session_load(sess, rules_path) != EC_OK) print_diagnostics(S, NULL, 0);
    printf("console (rules from %s):\n", rules_path);
    in_console = 1;
    while (fgets(line, sizeof line, stdin)) {
        size_t n = strlen(line);
        ec_EvalResult r;
        ec_Status st;
        if (inlen + n >= sizeof input) inlen = 0; /* too long: start over */
        memcpy(input + inlen, line, n);
        inlen += n;
        printf("%s %s", inlen == n ? ">" : "...", line);
        if (n && line[n - 1] != '\n') printf("\n");
        st = ec_session_eval(sess, input, inlen, &r);
        if (st == EC_INCOMPLETE) continue;
        if (st == EC_OK && r.has_value) printf("%.*s : %s\n", (int)r.value_len, r.value, r.type);
        else if (st == EC_ERR_LOAD) print_diagnostics(S, input, inlen);
        else ec_clear_diagnostics(S); /* runtime errors went to write_err */
        inlen = 0;
    }
    in_console = 0;
    ec_session_free(sess);
}

int main(int argc, char **argv) {
    ec_Config cfg;
    ec_State *S;
    ec_Module *rules = NULL;

    if (argc != 3) {
        fprintf(stderr, "usage: warehouse_host rules_v1.ec rules_v2.ec < console.txt\n");
        return 2;
    }
    ec_config_init(&cfg);
    cfg.memory_limit = 32u << 20;
    cfg.instruction_limit = 10000000;
    cfg.out = write_out;
    cfg.err = write_err;
    cfg.read_file = read_file;
    cfg.free_file = free_file;
    S = ec_new(&cfg);
    if (!S || setup(S) != 0) return 1;

    if (ec_load_file(S, argv[1], &rules) != EC_OK) {
        print_diagnostics(S, NULL, 0);
        ec_free(S);
        return 1;
    }
    printf("== rules from %s\n", argv[1]);
    quote(S, rules, "bolt", 3);
    quote(S, rules, "nut", 20);
    quote(S, rules, "bolt", 9);
    call_void(S, rules, "stock_report");

    /* Hot reload: load the new version and switch to it. The old module
     * stays loaded (calls already running in it could finish), but the
     * application calls the new one from now on. */
    {
        ec_Module *next = NULL;
        if (ec_load_file(S, argv[2], &next) != EC_OK) {
            printf("reload failed, keeping the old rules:\n");
            print_diagnostics(S, NULL, 0);
        } else {
            rules = next;
            printf("== reloaded rules from %s\n", argv[2]);
        }
    }
    quote(S, rules, "nut", 20);
    quote(S, rules, "sprocket", 1);
    call_void(S, rules, "stock_report");

    /* A script that leaks a resource: the finalizer reports it. */
    call_void(S, rules, "leaky_report");
    ec_collect_garbage(S);

    console(S, argv[2]);

    ec_free(S);
    printf("reports never closed: %d\n", reports_leaked);
    return 0;
}
