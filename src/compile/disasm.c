/*
 * disasm.c - human-readable listing of compiled bytecode (ec_disassemble).
 *
 * A development aid: one line per instruction with its offset, source
 * position, opcode and operands, annotated with the strings, functions and
 * jump targets the operands refer to.
 */
#include "api/state.h"
#include "compile/opcodes.h"
#include "core/fmt.h"
#include "vm/stdlib.h"

#include <stdio.h>
#include <string.h>

typedef struct Dis {
    ec_State  *S;
    ec_WriteFn out;
    void      *ud;
} Dis;

static void emit(Dis *D, const char *fmt, ...) EC_PRINTF_LIKE(2, 3);
static void emit(Dis *D, const char *fmt, ...) {
    char buf[600];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof buf) n = (int)sizeof buf - 1;
    if (D->out) D->out(D->ud, buf, (size_t)n);
}

/* A constant string as a quoted, escaped, possibly shortened literal. */
static void quote(const char *p, size_t len, size_t max, char *buf, size_t n) {
    size_t i, o = 0;
    if (n < 8) return;
    buf[o++] = '"';
    for (i = 0; i < len && o + 6 < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (i == max) {
            memcpy(buf + o, "...", 3);
            o += 3;
            break;
        }
        if (c == '\n') o += (size_t)snprintf(buf + o, n - o, "\\n");
        else if (c == '"' || c == '\\') o += (size_t)snprintf(buf + o, n - o, "\\%c", c);
        else if (c < 0x20 || c == 0x7F) o += (size_t)snprintf(buf + o, n - o, "\\x%02x", c);
        else buf[o++] = (char)c;
    }
    buf[o++] = '"';
    buf[o] = '\0';
}

/* A format as text again: literal pieces and %[width][.prec]conv. */
static void quote_fmt(const ec_Fmt *f, char *buf, size_t n) {
    char text[200];
    size_t o = 0;
    uint32_t i;
    for (i = 0; i < f->count && o + 24 < sizeof text; i++) {
        const ec_FmtPiece *p = &f->pieces[i];
        if (!p->is_arg) {
            size_t k;
            for (k = 0; k < p->len && o + 24 < sizeof text; k++) {
                text[o++] = p->text[k];
                if (p->text[k] == '%') text[o++] = '%';
            }
            continue;
        }
        text[o++] = '%';
        if (p->flags & EC_FMT_MINUS) text[o++] = '-';
        if (p->flags & EC_FMT_PLUS) text[o++] = '+';
        if (p->flags & EC_FMT_SPACE) text[o++] = ' ';
        if (p->flags & EC_FMT_ZERO) text[o++] = '0';
        if (p->flags & EC_FMT_HASH) text[o++] = '#';
        if (p->width >= 0) o += (size_t)snprintf(text + o, sizeof text - o, "%d", (int)p->width);
        if (p->prec >= 0) o += (size_t)snprintf(text + o, sizeof text - o, ".%d", (int)p->prec);
        text[o++] = p->conv;
    }
    quote(text, o, 40, buf, n);
}

/* The comment for an instruction's operands, or "". */
static void annotate(Dis *D, const ec_Module *m, int32_t op, const int32_t *a, char *buf,
                     size_t n) {
    const ec_State *S = D->S;
    buf[0] = '\0';
    switch (op) {
    case OP_LOADI: {
        uint64_t v = (uint64_t)(uint32_t)a[1] | ((uint64_t)(uint32_t)a[2] << 32);
        int64_t iv = (int64_t)v;
        unsigned exp = (unsigned)(v >> 52) & 0x7FFu;
        /* The slot type isn't recorded: a large value whose bits make a
         * normal double is most likely a double constant. */
        if ((iv > INT32_MAX || iv < INT32_MIN) && exp != 0 && exp != 0x7FF) {
            double d;
            memcpy(&d, &v, sizeof d);
            snprintf(buf, n, "%lld or %.17g", (long long)iv, d);
        } else {
            snprintf(buf, n, "%lld", (long long)iv);
        }
        break;
    }
    case OP_LOADS: case OP_TRAP: case OP_LDGOBJ: {
        int32_t si = op == OP_TRAP ? a[0] : op == OP_LOADS ? a[1] : a[2];
        if (si >= 0 && (uint32_t)si < m->nstrings) quote(ec_str_data(m->strings[si]), ec_str_len(m->strings[si]), 40, buf, n);
        if (op == OP_LDGOBJ && a[1] >= 0 && (uint32_t)a[1] < m->ngmods) {
            size_t k = strlen(buf);
            snprintf(buf + k, n - k, " of %s", m->gmods[a[1]]->file);
        }
        break;
    }
    case OP_PRINT: case OP_FMT: case OP_SBFMT: {
        int32_t fi = op == OP_PRINT ? a[0] : a[1];
        if (fi >= 0 && (uint32_t)fi < m->nfmts) quote_fmt(&m->fmts[fi], buf, n);
        break;
    }
    case OP_SHOW:
        if (a[2] >= 0 && (uint32_t)a[2] < m->nstrings) {
            const char *d = ec_str_data(m->strings[a[2]]);
            const char *nl = strchr(d, '\n');
            snprintf(buf, n, "%.*s", nl ? (int)(nl - d) : (int)strlen(d), d);
        }
        break;
    case OP_CALL: case OP_LOADF: {
        int32_t fi = op == OP_CALL ? a[0] : a[1];
        if (fi >= 0 && (uint32_t)fi < m->nfref) {
            const ec_Func *f = m->fref[fi];
            if (f->mod == m) snprintf(buf, n, "%s", f->name);
            else snprintf(buf, n, "%s (%s)", f->name, f->mod->file);
        }
        break;
    }
    case OP_NATIVE:
        if (a[0] >= 0 && (unsigned)a[0] < ec_nnatives) snprintf(buf, n, "%s", ec_natives[a[0]].name);
        break;
    case OP_HCALL:
        if (a[0] >= 0 && (size_t)a[0] < S->hostfns.count)
            snprintf(buf, n, "%s (native)", S->hostfns.items[a[0]].name);
        break;
    case OP_JMP: snprintf(buf, n, "-> %d", a[0]); break;
    case OP_JT: case OP_JF: snprintf(buf, n, "-> %d", a[1]); break;
    case OP_JCMP: case OP_JCMPI:
        snprintf(buf, n, "%s%s -> %d", a[4] ? "not " : "",
                 a[0] >= 0 && a[0] < OP__COUNT ? ec_op_names[a[0]] : "?", a[5]);
        break;
    case OP_SNEXT: case OP_MNEXT: snprintf(buf, n, "done -> %d", a[3]); break;
    default: break;
    }
}

static void dis_func(Dis *D, const ec_Module *m, const ec_Func *f) {
    uint32_t pc = 0, i;
    emit(D, "function %s%s (%u parameter slots, %u result slots, frame %u) - %s\n", f->name,
         f->is_export ? " [export]" : "", (unsigned)f->param_slots, (unsigned)f->ret_slots,
         (unsigned)f->frame_size, m->file);
    while (pc < f->ncode) {
        int32_t op = f->code[pc];
        unsigned nargs, k;
        char line[64], ops[160], note[300];
        size_t o = 0;
        if (op < 0 || op >= OP__COUNT) {
            emit(D, "  %5u  <bad opcode %d>\n", (unsigned)pc, (int)op);
            break;
        }
        nargs = ec_op_nargs[op];
        if (pc + nargs >= f->ncode) {
            emit(D, "  %5u  <truncated %s>\n", (unsigned)pc, ec_op_names[op]);
            break;
        }
        snprintf(line, sizeof line, "%u:%u", f->lines ? (unsigned)f->lines[pc] : 0u,
                 f->cols ? (unsigned)f->cols[pc] : 0u);
        ops[0] = '\0';
        for (k = 0; k < nargs && o + 16 < sizeof ops; k++)
            o += (size_t)snprintf(ops + o, sizeof ops - o, "%s%d", k ? " " : "",
                                  (int)f->code[pc + 1 + k]);
        annotate(D, m, op, f->code + pc + 1, note, sizeof note);
        if (note[0])
            emit(D, "  %5u  %-8s %-8s %-24s ; %s\n", (unsigned)pc, line, ec_op_names[op], ops,
                 note);
        else
            emit(D, "  %5u  %-8s %-8s %s\n", (unsigned)pc, line, ec_op_names[op], ops);
        pc += 1 + nargs;
    }
    for (i = 0; i < f->nhandlers; i++) {
        const ec_Handler *h = &f->handlers[i];
        emit(D, "  handler [%u, %u) -> %u (error in slot %u, depth %u)\n", (unsigned)h->start,
             (unsigned)h->end, (unsigned)h->target, (unsigned)h->slot, (unsigned)h->depth);
    }
}

ec_Status ec_disassemble(ec_State *S, const ec_Module *m, const char *func, ec_WriteFn out,
                         void *ud) {
    Dis D;
    uint32_t i;
    int found = 0;
    if (!S || !m) return EC_ERR_ARG;
    D.S = S;
    D.out = out;
    D.ud = ud;
    for (i = 0; i < m->nfuncs; i++) {
        const ec_Func *f = &m->funcs[i];
        if (func && strcmp(f->name, func) != 0) continue;
        if (found) emit(&D, "\n");
        dis_func(&D, m, f);
        found = 1;
    }
    if (!found && func) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, m->file, 0, 0, 0, 0, "no function '%s' in '%s'",
                    func, m->file);
        return EC_ERR_ARG;
    }
    return EC_OK;
}
