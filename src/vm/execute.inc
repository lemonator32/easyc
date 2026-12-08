/*
 * execute.inc - the interpreter loop, included twice by vm/vm.c:
 *   EXEC_NAME     the function's name
 *   EXEC_DEBUG    1: report debug events (easyc.h, "Debugging") before every
 *                 instruction; 0: no debug checks at all
 *   EXEC_THREADED 1: threaded dispatch (GNU C label addresses)
 * Keeping the debug checks out of the fast copy keeps them from costing
 * anything when no hook is set: even an unused extra dispatch target slows
 * the threaded loop.
 */

#if EXEC_THREADED
/* Label addresses (&&label, goto *) and the table's overriding designated
 * initializers are GNU C. */
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wpedantic"
#  if defined(__clang__)
#    pragma GCC diagnostic ignored "-Winitializer-overrides"
#  else
#    pragma GCC diagnostic ignored "-Woverride-init"
#  endif
#endif

/* Run from the top frame's saved pc until the frame at entry_depth returns. */
static ec_Status EXEC_NAME(ec_State *S, size_t entry_depth, ec_Value *results,
                           uint32_t nresults) {
    ErrInfo E;
    ec_Frame *fr = &S->frames[S->nframes - 1];
    const int32_t *code = fr->fn->code;
    ec_Value *R = S->stack + fr->base;
    ec_Value errv[3];
    const char *ofile = "?";
    uint32_t oline = 0, ocol = 0;
    uint32_t pc = fr->pc;
    const int nested = entry_depth > 0; /* started by a native function */
    int gc_tried = 0;
    int errcode = -1; /* code of the next runtime error (natives choose theirs) */
    int map_rc = 0;   /* map_exec's result, when it is not MAP_OK */

    E.status = EC_OK;
    E.msg[0] = '\0';

#define A(i) code[pc + 1 + (i)]
#define REG(i) R[A(i)]
#define FAIL() goto fail
/* The budget is shared by nested runs and stays at 0 once exhausted. */
#define TICK()                                                                              \
    do {                                                                                    \
        if (S->interrupted) {                                                               \
            if (!nested) S->interrupted = 0;                                                \
            set_err(&E, EC_ERR_LIMIT, "execution interrupted");                             \
            FAIL();                                                                         \
        }                                                                                   \
        if (S->instruction_limit && (S->budget == 0 || --S->budget == 0)) goto limit;       \
    } while (0)
/* A function of a file in an import cycle may run before that file's
 * initializers have started (spec 9): its globals cannot be used yet. */
#define GLOBALS_READY()                                                                     \
    do {                                                                                    \
        if (fr->mod->init_state < EC_INIT_RUNNING) {                                        \
            set_err(&E, EC_ERR_RUNTIME,                                                     \
                    "a global of '%s' is used before that file is initialized (circular "   \
                    "imports)",                                                             \
                    fr->mod->file);                                                         \
            FAIL();                                                                         \
        }                                                                                   \
    } while (0)
#define GC_CHECK()                                                                          \
    do {                                                                                    \
        gc_tried = 0;                                                                       \
        if (EC_GC_DUE(S)) {                                                                 \
            gc_tried = S->gc_force;                                                         \
            ec_gc_collect(S);                                                               \
        }                                                                                   \
    } while (0)

#if EXEC_THREADED
    static const void *const hot[OP__COUNT] = {
        [0 ... OP__COUNT - 1] = &&dispatch_switch,
        [OP_MOV] = &&op_mov, [OP_LOADI] = &&op_loadi, [OP_LDF] = &&op_ldf,
        [OP_STF] = &&op_stf, [OP_LDH] = &&op_ldh_sth, [OP_STH] = &&op_ldh_sth,
        [OP_IDX] = &&op_idx, [OP_DIDX] = &&op_didx, [OP_SIDXS] = &&op_sidxs,
        [OP_ADD] = &&op_arith, [OP_SUB] = &&op_arith, [OP_MUL] = &&op_arith,
        [OP_ADDI] = &&op_addi, [OP_SUBI] = &&op_addi,
        [OP_JCMP] = &&op_jcmp, [OP_JCMPI] = &&op_jcmp, [OP_JMP] = &&op_jmp,
        [OP_JT] = &&op_jt_jf, [OP_JF] = &&op_jt_jf, [OP_CONV] = &&op_conv,
        [OP_CALL] = &&op_call, [OP_CALLI] = &&op_call, [OP_RET] = &&op_ret,
        [OP_EQ] = &&op_cmp, [OP_NE] = &&op_cmp, [OP_LT] = &&op_cmp,
        [OP_LE] = &&op_cmp, [OP_GT] = &&op_cmp, [OP_GE] = &&op_cmp,
    };
#  define DISPATCH()                                                                        \
        do {                                                                                \
            op = code[pc];                                                                  \
            goto *hot[op];                                                                  \
        } while (0)
#  define HOT(label) label:
#else
#  define DISPATCH() continue
#  define HOT(label)
#endif
/* End the handler of instruction `name`: go to the next instruction. A
 * plain block, not do-while: without threading, DISPATCH's `continue` must
 * reach the loop. (So never use it as the body of an unbraced if/else.) */
#define NEXT(name)                                                                          \
    {                                                                                       \
        pc += 1u + EC_NARGS_##name;                                                         \
        DISPATCH();                                                                         \
    }

    for (;;) {
        int32_t op;
    next_instr:
        op = code[pc];
#if EXEC_DEBUG
        if (S->debug_hook) {
            ec_DebugAction act = debug_line(S, fr, pc);
            if (act == EC_DEBUG_STOP) {
                set_err(&E, EC_ERR_LIMIT, "stopped by the debugger");
                FAIL();
            }
            if (act == EC_DEBUG_PAUSE && !nested) {
                fr->pc = pc;
                S->debug_resume = 1;
                return EC_YIELD;
            }
        }
#endif
#if EXEC_THREADED
    dispatch_switch:
#endif
        switch (op) {
        case OP_NOP:
            break;
        case OP_MOV: HOT(op_mov)
            REG(0) = REG(1);
            NEXT(MOV);
        case OP_MOVN:
            memmove(&R[A(0)], &R[A(1)], (size_t)A(2) * sizeof *R);
            break;
        case OP_LOADI: HOT(op_loadi)
            REG(0).u = (uint64_t)(uint32_t)A(1) | ((uint64_t)(uint32_t)A(2) << 32);
            NEXT(LOADI);
        case OP_LOADS:
            REG(0).ref = fr->mod->strings[A(1)];
            break;
        case OP_ZERO:
            memset(&R[A(0)], 0, (size_t)A(1) * sizeof *R);
            break;
        case OP_ZINIT: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            int zrc;
            GC_CHECK();
            memset(&REG(0), 0, L->nslots * sizeof *R);
            zrc = zinit(S, fr->mod, L, &REG(0));
            if (zrc == -2) FAIL();
            if (zrc) goto oom;
            break;
        }
        case OP_DEFSET: { /* a struct member default is computed (spec 3.8.1) */
            ec_Module *m = (ec_Module *)fr->mod;
            memcpy(&m->globals[A(0)], &R[A(1)], (size_t)A(2) * sizeof *R);
            m->def_ready = (uint32_t)(A(0) + A(2));
            break;
        }
        case OP_LDDEF: { /* Type.member: a default computed by its file */
            const ec_Module *m = A(1) < 0 ? fr->mod : fr->mod->gmods[A(1)];
            if ((uint32_t)A(2) >= m->def_ready) {
                const ec_String *name = fr->mod->strings[A(4)];
                set_err(&E, EC_ERR_RUNTIME,
                        "the default value of '%.*s' is used before it is computed (top-level "
                        "code of '%s' runs in order)",
                        (int)ec_str_len(name), ec_str_data(name), m->file);
                FAIL();
            }
            memcpy(&REG(0), &m->globals[A(2)], (size_t)A(3) * sizeof *R);
            break;
        }
        case OP_GLD:
            GLOBALS_READY();
            memcpy(&R[A(0)], &fr->mod->globals[A(1)], (size_t)A(2) * sizeof *R);
            break;
        case OP_GST:
            GLOBALS_READY();
            memcpy(&fr->mod->globals[A(0)], &R[A(1)], (size_t)A(2) * sizeof *R);
            break;
        case OP_LDGOBJ: {
            const ec_Module *m = fr->mod->gmods[A(1)];
            if (m->init_state < EC_INIT_RUNNING) {
                const ec_String *name = fr->mod->strings[A(2)];
                set_err(&E, EC_ERR_RUNTIME,
                        "global '%.*s' of '%s' is used before that file is initialized "
                        "(circular imports)",
                        (int)ec_str_len(name), ec_str_data(name), m->file);
                FAIL();
            }
            REG(0).ref = m->gobj;
            break;
        }
        case OP_INIT:
            ((ec_Module *)fr->mod)->init_state = EC_INIT_RUNNING;
            break;
        case OP_LDF: HOT(op_ldf)
            if (A(3) == 1) R[A(0)] = R[A(1) + REG(2).i];
            else memmove(&R[A(0)], &R[A(1) + REG(2).i], (size_t)A(3) * sizeof *R);
            NEXT(LDF);
        case OP_STF: HOT(op_stf)
            if (A(3) == 1) R[A(0) + REG(1).i] = R[A(2)];
            else memmove(&R[A(0) + REG(1).i], &R[A(2)], (size_t)A(3) * sizeof *R);
            NEXT(STF);
        case OP_LDG:
            GLOBALS_READY();
            memcpy(&R[A(0)], &fr->mod->globals[A(1) + REG(2).i], (size_t)A(3) * sizeof *R);
            break;
        case OP_STG:
            GLOBALS_READY();
            memcpy(&fr->mod->globals[A(0) + REG(1).i], &R[A(2)], (size_t)A(3) * sizeof *R);
            break;
        case OP_LDH: case OP_STH: HOT(op_ldh_sth) {
            int ld = op == OP_LDH;
            ec_Dyn *d = (ec_Dyn *)(ld ? REG(1) : REG(0)).ref;
            int32_t cofs = ld ? A(2) : A(1), offr = ld ? A(3) : A(2), n = A(4);
            uint64_t off = (uint64_t)cofs + (offr >= 0 ? (uint64_t)R[offr].i : 0);
            if (!d) {
                set_err(&E, EC_ERR_RUNTIME, "null pointer dereference");
                FAIL();
            }
            if (off + (uint64_t)n > (uint64_t)d->len * d->esz) {
                set_err(&E, EC_ERR_RUNTIME, "%s", d->obj.chunk == EC_CHUNK_DEAD
                                                      ? EC_ARENA_GONE
                                                      : stale_message(d));
                FAIL();
            }
            if (n == 1) {
                if (ld) REG(0) = d->data[off];
                else d->data[off] = REG(3);
            } else if (ld) {
                memmove(&REG(0), &d->data[off], (size_t)n * sizeof *R);
            } else {
                memmove(&d->data[off], &REG(3), (size_t)n * sizeof *R);
            }
            NEXT(LDH); /* LDH and STH have the same operand count */
        }
        case OP_IDX: HOT(op_idx) {
            int64_t i;
            if (check_index(REG(1), A(4), (uint64_t)A(2), &i, &E, "an array") != 0) FAIL();
            i *= A(3);
            REG(0).i = A(5) ? REG(0).i + i : i;
            NEXT(IDX);
        }
        case OP_DIDX: HOT(op_didx) {
            const ec_Dyn *d = (const ec_Dyn *)REG(1).ref;
            int64_t i;
            if (check_index(REG(2), A(4), d ? d->len : 0, &i, &E, "a dynamic array") != 0)
                FAIL();
            REG(0).i = i * A(3);
            NEXT(DIDX);
        }
        case OP_SIDXS: HOT(op_sidxs) {
            const ec_Value *sv = &REG(1);
            int64_t i;
            if (check_index(REG(2), A(4), (uint64_t)sv[2].i, &i, &E, "a slice") != 0) FAIL();
            REG(0).i = sv[1].i + i * A(3);
            NEXT(SIDXS);
        }
        case OP_ADD: case OP_SUB: case OP_MUL: HOT(op_arith) {
            /* Fast paths for the common kinds; arith() handles the rest and
             * reports overflow. */
            int k = A(3);
            if (k == K_I32) {
                /* int32 operands are kept sign-extended: the exact result
                 * fits in 64 bits. */
                int64_t x = REG(1).i, y = REG(2).i;
                int64_t r = op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y;
                if (r >= INT32_MIN && r <= INT32_MAX) {
                    REG(0).i = r;
                    NEXT(ADD);
                }
            } else if (k == K_I64) {
                int64_t r;
                int ovf = op == OP_ADD   ? ec_ckd_add_i64(&r, REG(1).i, REG(2).i)
                          : op == OP_SUB ? ec_ckd_sub_i64(&r, REG(1).i, REG(2).i)
                                         : ec_ckd_mul_i64(&r, REG(1).i, REG(2).i);
                if (!ovf) {
                    REG(0).i = r;
                    NEXT(ADD);
                }
            } else if (k == K_F64) {
                double x = REG(1).f64, y = REG(2).f64;
                REG(0).f64 = op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y;
                NEXT(ADD);
            }
        }
        /* fallthrough */
        case OP_DIV: case OP_MOD: {
            ec_Value r;
            if (arith(op, A(3), REG(1), REG(2), &r, &E) != 0) FAIL();
            REG(0) = r;
            break;
        }
        case OP_WADD: case OP_WSUB: case OP_WMUL: {
            ec_Value r;
            wrapping(op, A(3), REG(1), REG(2), &r);
            REG(0) = r;
            break;
        }
        case OP_BAND: REG(0).u = REG(1).u & REG(2).u; break;
        case OP_BOR: REG(0).u = REG(1).u | REG(2).u; break;
        case OP_BXOR: REG(0).u = REG(1).u ^ REG(2).u; break;
        case OP_SHL: case OP_SHR: {
            ec_Value r;
            if (shift(op, A(3), A(4), REG(1), REG(2), &r, &E) != 0) FAIL();
            REG(0) = r;
            break;
        }
        case OP_NEG: {
            int k = A(2);
            ec_Value a = REG(1), r;
            if (k == K_F64) r.f64 = -a.f64;
            else if (k == K_F32) {
                r.u = 0;
                r.f32 = -a.f32;
            } else {
                if (a.i == INT64_MIN || !fits_signed(k, -a.i)) {
                    char sa[32];
                    val_str(a, k, sa, sizeof sa);
                    set_err(&E, EC_ERR_RUNTIME, "integer overflow: -(%s) does not fit in '%s'",
                            sa, ec_kind_name(k));
                    FAIL();
                }
                r.i = -a.i;
            }
            REG(0) = r;
            break;
        }
        case OP_ABS: {
            int k = A(2);
            ec_Value a = REG(1), r;
            if (k == K_F64) r.f64 = fabs(a.f64);
            else if (k == K_F32) {
                r.u = 0;
                r.f32 = fabsf(a.f32);
            } else if (!ec_kind_is_signed(k) || a.i >= 0) {
                r = a;
            } else {
                if (a.i == INT64_MIN || !fits_signed(k, -a.i)) {
                    char sa[32];
                    val_str(a, k, sa, sizeof sa);
                    set_err(&E, EC_ERR_RUNTIME, "integer overflow: abs(%s) does not fit in '%s'",
                            sa, ec_kind_name(k));
                    FAIL();
                }
                r.i = -a.i;
            }
            REG(0) = r;
            break;
        }
        case OP_MIN: case OP_MAX: {
            int c = compare(A(3), REG(1), REG(2));
            ec_Value r = op == OP_MIN ? (c == 1 ? REG(2) : REG(1)) : (c == -1 ? REG(2) : REG(1));
            REG(0) = r;
            break;
        }
        case OP_BNOT:
            REG(0).u = wrap_bits(A(2), ~REG(1).u);
            break;
        case OP_NOT:
            REG(0).u = !REG(1).u;
            break;
        case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: HOT(op_cmp)
            REG(0).u = (uint64_t)compare_holds(op, A(3), REG(1), REG(2));
            NEXT(EQ);
        case OP_JCMP: case OP_JCMPI: HOT(op_jcmp) {
            ec_Value b;
            if (op == OP_JCMPI) b.i = A(2); /* sign-extended; never negative for unsigned k */
            else b = REG(2);
            if (compare_holds(A(0), A(3), REG(1), b) != A(4)) {
                if ((uint32_t)A(5) <= pc) TICK();
                pc = (uint32_t)A(5);
                DISPATCH();
            }
            NEXT(JCMP);
        }
        case OP_ADDI: case OP_SUBI: HOT(op_addi) {
            int k = A(3);
            int64_t x = REG(1).i, y = A(2), r;
            if (k == K_I32) {
                r = op == OP_ADDI ? x + y : x - y;
                if (r >= INT32_MIN && r <= INT32_MAX) {
                    REG(0).i = r;
                    NEXT(ADDI);
                }
            } else if (!(op == OP_ADDI ? ec_ckd_add_i64(&r, x, y) : ec_ckd_sub_i64(&r, x, y))) {
                REG(0).i = r;
                NEXT(ADDI);
            }
            {
                ec_Value a = REG(1), bv, rv;
                bv.i = y;
                /* Overflow: the same message as ADD and SUB. */
                if (arith(op == OP_ADDI ? OP_ADD : OP_SUB, k, a, bv, &rv, &E) != 0) FAIL();
                REG(0) = rv;
            }
            NEXT(ADDI);
        }
        case OP_EQN: case OP_NEN: {
            const ec_Layout *L = &fr->mod->layouts[A(3)];
            const ec_Value *a = &REG(1), *b = &REG(2);
            uint32_t i;
            int eq = 1;
            for (i = 0; i < L->nslots && eq; i++) {
                switch (L->slots[i].kind) {
                case LK_F32: eq = a[i].f32 == b[i].f32; break;
                case LK_F64: eq = a[i].f64 == b[i].f64; break;
                case LK_STR: eq = ec_str_eq((const ec_String *)a[i].ref,
                                            (const ec_String *)b[i].ref);
                    break;
                default: eq = a[i].u == b[i].u; break;
                }
            }
            REG(0).u = op == OP_EQN ? eq : !eq;
            break;
        }
        case OP_CONV: HOT(op_conv) {
            ec_Value r;
            if (convert(A(2), A(3), REG(1), &r, &E) != 0) FAIL();
            REG(0) = r;
            NEXT(CONV);
        }
        case OP_TOENUM: {
            const ec_EnumInfo *en = &fr->mod->enums[A(2)];
            int64_t v = REG(1).i;
            uint32_t i;
            for (i = 0; i < en->count; i++)
                if (en->values[i] == v) break;
            if (i == en->count) {
                set_err(&E, EC_ERR_RUNTIME, "%lld is not a value of enum '%s'", (long long)v,
                        en->name);
                FAIL();
            }
            REG(0).i = v;
            break;
        }
        case OP_JMP: HOT(op_jmp)
            if ((uint32_t)A(0) <= pc) TICK();
            pc = (uint32_t)A(0);
            DISPATCH();
        case OP_JT: case OP_JF: HOT(op_jt_jf)
            if ((REG(0).u != 0) == (op == OP_JT)) {
                if ((uint32_t)A(1) <= pc) TICK();
                pc = (uint32_t)A(1);
                DISPATCH();
            }
            NEXT(JT);
        case OP_CALL: case OP_CALLI: HOT(op_call) {
            const ec_Func *callee;
            size_t nbase = fr->base + (size_t)A(1);
            if (op == OP_CALL) {
                callee = fr->mod->fref[A(0)];
            } else {
                callee = (const ec_Func *)REG(0).ref;
                if (!callee) {
                    set_err(&E, EC_ERR_RUNTIME, "call through a NULL function pointer");
                    FAIL();
                }
            }
            TICK();
            GC_CHECK();
            if (S->nframes - entry_depth >= MAX_FRAMES) {
                set_err(&E, EC_ERR_RUNTIME, "stack overflow (recursion is too deep)");
                FAIL();
            }
            if (ensure_stack(S, nbase + callee->frame_size + 1) != 0) goto oom;
            fr->pc = pc + 3;
            fr = push_frame(S);
            if (!fr) {
                fr = &S->frames[S->nframes - 1];
                goto oom;
            }
            fr->mod = callee->mod;
            fr->fn = callee;
            fr->pc = 0;
#if EXEC_DEBUG
            fr->dline = 0;
#endif
            fr->base = nbase;
            code = callee->code;
            R = S->stack + nbase;
            pc = 0;
            DISPATCH();
        }
        case OP_RET: HOT(op_ret) {
            int32_t n = A(1);
            if (n) memmove(&R[0], &R[A(0)], (size_t)n * sizeof *R);
            if (fr->fn == &fr->mod->funcs[fr->mod->init_index])
                ((ec_Module *)fr->mod)->init_state = EC_INIT_DONE;
            S->nframes--;
            if (S->nframes == entry_depth) {
                if (results && nresults) memcpy(results, R, nresults * sizeof *R);
                if (!nested) S->has_error = 0; /* errors that natives handled */
                return EC_OK;
            }
            fr = &S->frames[S->nframes - 1];
            code = fr->fn->code;
            R = S->stack + fr->base;
            pc = fr->pc;
            DISPATCH();
        }
        case OP_TRAP: {
            const ec_String *s = fr->mod->strings[A(0)];
            set_err(&E, EC_ERR_RUNTIME, "%.*s", (int)ec_str_len(s), ec_str_data(s));
            FAIL();
        }
        case OP_CONCAT: {
            int too_long;
            ec_String *s;
            GC_CHECK();
            s = ec_str_concat(S, (const ec_String *)REG(1).ref, (const ec_String *)REG(2).ref,
                              &too_long);
            if (!s && too_long) {
                set_err(&E, EC_ERR_RUNTIME, "string is too long");
                FAIL();
            }
            if (!s && (REG(1).ref || REG(2).ref)) goto oom;
            REG(0).ref = s;
            break;
        }
        case OP_SLEN:
            REG(0).i = ec_str_len((const ec_String *)REG(1).ref);
            break;
        case OP_SIDX: {
            const ec_String *s = (const ec_String *)REG(1).ref;
            int64_t i;
            if (check_index(REG(2), A(3) & 1, ec_str_len(s), &i, &E,
                            A(3) & 2 ? "Bytes" : "a string") != 0)
                FAIL();
            REG(0).u = (unsigned char)ec_str_data(s)[i];
            break;
        }
        case OP_SUBSTR: {
            const ec_String *s = (const ec_String *)REG(1).ref;
            int64_t lo = REG(2).i, hi = REG(3).i, len = ec_str_len(s);
            ec_String *r;
            GC_CHECK();
            if (lo < 0 || hi < lo || hi > len) {
                set_err(&E, EC_ERR_RUNTIME, "slice [%lld:%lld] is out of range for %s of "
                                            "length %lld",
                        (long long)lo, (long long)hi, A(4) ? "Bytes" : "a string",
                        (long long)len);
                FAIL();
            }
            if (lo == 0 && hi == len) {
                REG(0).ref = (void *)s;
                break;
            }
            r = hi > lo ? ec_str_new(S, ec_str_data(s) + lo, (size_t)(hi - lo)) : NULL;
            if (hi > lo && !r) goto oom;
            REG(0).ref = r;
            break;
        }
        case OP_SNEXT: {
            const ec_String *s = (const ec_String *)REG(1).ref;
            int64_t p = REG(2).i;
            uint32_t cp;
            TICK(); /* before any register changes: a yield re-runs this instruction */
            size_t n;
            if (p >= (int64_t)ec_str_len(s)) {
                pc = (uint32_t)A(3);
                continue;
            }
            n = ec_utf8_decode((const unsigned char *)ec_str_data(s) + p,
                               (size_t)(ec_str_len(s) - p), &cp);
            REG(0).u = cp;
            REG(2).i = p + (int64_t)n;
            break;
        }
        case OP_NEWDYN: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            ec_Dyn *d;
            GC_CHECK();
            d = ec_dyn_new(S, L->nslots, L);
            if (!d) goto oom;
            REG(0).ref = d;
            break;
        }
        case OP_DLEN: {
            const ec_Dyn *d = (const ec_Dyn *)REG(1).ref;
            REG(0).i = d ? d->len : 0;
            break;
        }
        case OP_APUSH: {
            ec_Dyn *d = (ec_Dyn *)REG(0).ref;
            int rc;
            GC_CHECK();
            rc = ec_dyn_reserve(S, d, 1);
            if (rc == -2) {
                set_err(&E, EC_ERR_RUNTIME, "dynamic array is too long");
                FAIL();
            }
            if (rc) goto oom;
            memcpy(&d->data[(size_t)d->len * d->esz], &REG(1), d->esz * sizeof *R);
            d->len++;
            break;
        }
        case OP_APOP: {
            ec_Dyn *d = (ec_Dyn *)REG(1).ref;
            if (d->len == 0) {
                set_err(&E, EC_ERR_RUNTIME, "array_pop on an empty dynamic array");
                FAIL();
            }
            d->len--;
            memmove(&REG(0), &d->data[(size_t)d->len * d->esz], d->esz * sizeof *R);
            break;
        }
        case OP_AINS: {
            ec_Dyn *d = (ec_Dyn *)REG(0).ref;
            int64_t i;
            int rc;
            GC_CHECK();
            /* inserting at index len (the end) is allowed */
            if (check_index(REG(1), A(2), (uint64_t)d->len + 1, &i, &E, "array_insert") != 0) {
                char sv[32];
                if (A(2)) snprintf(sv, sizeof sv, "%lld", (long long)REG(1).i);
                else snprintf(sv, sizeof sv, "%llu", (unsigned long long)REG(1).u);
                set_err(&E, EC_ERR_RUNTIME,
                        "index %s is out of range for array_insert on an array of length %llu "
                        "(positions 0 to %llu are allowed)",
                        sv, (unsigned long long)d->len, (unsigned long long)d->len);
                FAIL();
            }
            rc = ec_dyn_reserve(S, d, 1);
            if (rc == -2) {
                set_err(&E, EC_ERR_RUNTIME, "dynamic array is too long");
                FAIL();
            }
            if (rc) goto oom;
            memmove(&d->data[(size_t)(i + 1) * d->esz], &d->data[(size_t)i * d->esz],
                    (size_t)(d->len - i) * d->esz * sizeof *R);
            memcpy(&d->data[(size_t)i * d->esz], &REG(3), d->esz * sizeof *R);
            d->len++;
            break;
        }
        case OP_AREM: {
            ec_Dyn *d = (ec_Dyn *)REG(0).ref;
            int64_t i;
            if (check_index(REG(1), A(2), d->len, &i, &E, "array_remove on an array") != 0) FAIL();
            memmove(&d->data[(size_t)i * d->esz], &d->data[(size_t)(i + 1) * d->esz],
                    (size_t)(d->len - i - 1) * d->esz * sizeof *R);
            d->len--;
            break;
        }
        case OP_ACLR:
            ((ec_Dyn *)REG(0).ref)->len = 0;
            break;
        /* Maps run out of line (vm.c, map_exec), with their rare outcomes
         * handled after the loop: even a few more lines here slowed down
         * unrelated instructions. */
        case OP_MLEN: case OP_MREF: case OP_MPUT: case OP_MHAS: case OP_MGET:
        case OP_MREM: case OP_MCLR: case OP_MITER: case OP_MNEXT:
            map_rc = map_exec(S, op, R, &code[pc + 1], &E, &gc_tried);
            if (map_rc != MAP_OK) goto map_done;
            break;
        case OP_PRINT: {
            const ec_Fmt *f = &fr->mod->fmts[A(0)];
            GC_CHECK();
            S->scratch.count = 0;
            if (ec_format_print(S, f, &REG(1)) != 0) goto oom;
            if (scratch_add(S, "\n", 1) != 0) goto oom;
            if (S->out) S->out(S->io_ud, S->scratch.items, S->scratch.count);
            break;
        }
        case OP_FMT: {
            const ec_Fmt *f = &fr->mod->fmts[A(1)];
            ec_String *s;
            GC_CHECK();
            S->scratch.count = 0;
            if (ec_format_print(S, f, &REG(2)) != 0) goto oom;
            s = S->scratch.count ? ec_str_new(S, S->scratch.items, S->scratch.count) : NULL;
            if (S->scratch.count && !s) goto oom;
            REG(0).ref = s;
            break;
        }
        case OP_SBFMT: {
            const ec_Fmt *f = &fr->mod->fmts[A(1)];
            ec_Value *slot;
            ec_Buf *b;
            int rc;
            GC_CHECK();
            slot = deref(&REG(0), 1, &E);
            if (!slot) FAIL();
            S->scratch.count = 0;
            if (ec_format_print(S, f, &REG(2)) != 0) goto oom;
            b = (ec_Buf *)slot->ref;
            if (!b) {
                b = ec_buf_new(S);
                if (!b) goto oom;
            }
            rc = ec_buf_reserve(S, b, S->scratch.count);
            if (rc == -2) {
                set_err(&E, EC_ERR_RUNTIME, "StringBuilder text is too long");
                FAIL();
            }
            if (rc) goto oom;
            memcpy(b->data + b->len, S->scratch.items, S->scratch.count);
            b->len += (uint32_t)S->scratch.count;
            slot->ref = b;
            break;
        }
        case OP_TOSTR: {
            ec_String *s;
            GC_CHECK();
            S->scratch.count = 0;
            if (A(2) == K_STR) {
                REG(0) = REG(1);
                break;
            }
            if (ec_format_value(S, REG(1), A(2)) != 0) goto oom;
            s = ec_str_new(S, S->scratch.items, S->scratch.count);
            if (!s) goto oom;
            REG(0).ref = s;
            break;
        }
        case OP_SHOW: {
            ec_String *s;
            GC_CHECK();
            S->scratch.count = 0;
            if (ec_show_value(S, ec_str_data(fr->mod->strings[A(2)]), &REG(1)) != 0) goto oom;
            s = ec_str_new(S, S->scratch.items, S->scratch.count);
            if (!s) goto oom;
            REG(0).ref = s;
            break;
        }
        case OP_ASSERT:
            if (!REG(0).u) {
                if (A(2)) {
                    const ec_String *m = (const ec_String *)REG(1).ref;
                    set_err(&E, EC_ERR_RUNTIME, "assertion failed: %.*s", (int)ec_str_len(m),
                            ec_str_data(m));
                } else {
                    set_err(&E, EC_ERR_RUNTIME, "assertion failed");
                }
                FAIL();
            }
            break;
        case OP_MKPTR: {
            int32_t objr = A(1), offr = A(3);
            void *obj;
            if (objr < 0) GLOBALS_READY();
            obj = objr < 0 ? (void *)fr->mod->gobj : R[objr].ref;
            int64_t off = (int64_t)A(2) + (offr >= 0 ? R[offr].i : 0);
            if (!obj) {
                set_err(&E, EC_ERR_RUNTIME, "null pointer dereference");
                FAIL();
            }
            REG(0).ref = obj;
            R[A(0) + 1].i = off;
            break;
        }
        case OP_NEWBOX: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            ec_Dyn *b;
            int too_big;
            GC_CHECK();
            b = ec_dyn_new_len(S, L->nslots, L, 1, &too_big);
            if (!b) goto oom;
            if (L->needs_init) {
                int zrc = zinit(S, fr->mod, L, b->data);
                if (zrc == -2) FAIL();
                if (zrc) goto oom;
            }
            REG(0).ref = b;
            break;
        }
        case OP_NEWARR: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            ec_Value nv = REG(2);
            ec_Dyn *b;
            int too_big;
            uint32_t i;
            GC_CHECK();
            if (A(3) && nv.i < 0) {
                set_err(&E, EC_ERR_RUNTIME, "new: element count %lld is negative",
                        (long long)nv.i);
                FAIL();
            }
            b = ec_dyn_new_len(S, L->nslots, L, nv.u, &too_big);
            if (!b && too_big) {
                set_err(&E, EC_ERR_RUNTIME, "new: %llu elements is too many",
                        (unsigned long long)nv.u);
                FAIL();
            }
            if (!b) goto oom;
            if (L->needs_init) {
                for (i = 0; i < b->len; i++) {
                    int zrc = zinit(S, fr->mod, L, b->data + (size_t)i * b->esz);
                    if (zrc == -2) FAIL();
                    if (zrc) goto oom;
                }
            }
            REG(0).ref = b;
            R[A(0) + 1].i = 0;
            R[A(0) + 2].i = (int64_t)b->len;
            break;
        }
        case OP_SUBSL: {
            ec_Value *sv = &REG(0);
            int64_t len = sv[2].i;
            int64_t lo = A(1) >= 0 ? R[A(1)].i : 0;
            int64_t hi = A(2) >= 0 ? R[A(2)].i : len;
            if (lo < 0 || hi < lo || hi > len) {
                set_err(&E, EC_ERR_RUNTIME, "slice [%lld:%lld] is out of range for length %lld",
                        (long long)lo, (long long)hi, (long long)len);
                FAIL();
            }
            sv[1].i += lo * A(3);
            sv[2].i = hi - lo;
            break;
        }
        case OP_TOBYTES: {
            const ec_CImage *img = &fr->mod->cimages[A(2)];
            const ec_Value *v = &REG(1);
            ec_String *bs;
            unsigned char *p;
            uint32_t i;
            GC_CHECK();
            if (img->size == 0) {
                REG(0).ref = NULL;
                break;
            }
            bs = ec_str_new(S, NULL, img->size);
            if (!bs) goto oom;
            p = (unsigned char *)EC_STR_DATA(bs);
            memset(p, 0, img->size); /* padding */
            for (i = 0; i < img->nfields; i++) {
                const ec_CImageField *f = &img->fields[i];
                ec_cimage_put(f->k, v[f->slot], p + f->off);
            }
            REG(0).ref = bs;
            break;
        }
        case OP_FROMBYTES: {
            const ec_CImage *img = &fr->mod->cimages[A(3)];
            const ec_String *bs = (const ec_String *)REG(1).ref;
            const unsigned char *p = (const unsigned char *)ec_str_data(bs);
            ec_Value *out;
            uint32_t i;
            if (ec_str_len(bs) != img->size) {
                set_err(&E, EC_ERR_RUNTIME, "from_bytes: the data has %u bytes, but the value "
                                            "needs %u",
                        (unsigned)ec_str_len(bs), (unsigned)img->size);
                FAIL();
            }
            out = deref(&REG(2), img->nslots ? img->nslots : 1, &E);
            if (!out) FAIL();
            /* Validate every field before storing any. */
            for (i = 0; i < img->nfields; i++) {
                const ec_CImageField *f = &img->fields[i];
                ec_Value x = ec_cimage_get(f->k, p + f->off);
                if (!ec_cimage_valid(f->k, x, f->k == 'e' ? &fr->mod->enums[f->en] : NULL))
                    break;
            }
            REG(0).u = i == img->nfields;
            if (i < img->nfields) break;
            for (i = 0; i < img->nfields; i++) {
                const ec_CImageField *f = &img->fields[i];
                out[f->slot] = ec_cimage_get(f->k, p + f->off);
            }
            break;
        }
        case OP_ANEW: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            ec_ArenaObj *ar;
            ec_Dyn *chunk;
            uint64_t n = 1, i;
            int64_t off = 0;
            int too_big;
            GC_CHECK();
            ar = (ec_ArenaObj *)REG(2).ref;
            if (!ar || ar->destroyed) {
                set_err(&E, EC_ERR_RUNTIME, "new: the arena %s", ar ? "was destroyed" : "is NULL");
                FAIL();
            }
            if (A(3) >= 0) {
                ec_Value nv = REG(3);
                if (A(4) && nv.i < 0) {
                    set_err(&E, EC_ERR_RUNTIME, "new: element count %lld is negative",
                            (long long)nv.i);
                    FAIL();
                }
                n = nv.u;
                if (n == 0) { /* an empty slice needs no memory */
                    REG(0).ref = NULL;
                    R[A(0) + 1].i = 0;
                    R[A(0) + 2].i = 0;
                    break;
                }
            }
            chunk = ec_arena_obj_alloc(S, ar, L, n, &off, &too_big);
            if (!chunk && too_big) {
                set_err(&E, EC_ERR_RUNTIME, "new: %llu elements is too many",
                        (unsigned long long)n);
                FAIL();
            }
            if (!chunk) goto oom;
            /* A failure here wastes the elements; the retry allocates others. */
            if (L->needs_init)
                for (i = 0; i < n; i++) {
                    int zrc = zinit(S, fr->mod, L, chunk->data + off + i * chunk->esz);
                    if (zrc == -2) FAIL();
                    if (zrc) goto oom;
                }
            REG(0).ref = chunk;
            R[A(0) + 1].i = off;
            if (A(3) >= 0) R[A(0) + 2].i = (int64_t)n;
            break;
        }
        case OP_DSLICE: {
            ec_Dyn *d = (ec_Dyn *)REG(1).ref;
            REG(0).ref = d;
            R[A(0) + 1].i = 0;
            R[A(0) + 2].i = d ? (int64_t)d->len : 0;
            break;
        }
        case OP_LOADF:
            REG(0).ref = (void *)fr->mod->fref[A(1)];
            break;
        case OP_COPY: {
            const ec_Value *dv = &REG(0), *sv = &REG(1);
            int64_t n = sv[2].i, esz = A(2);
            ec_Dyn *dd = (ec_Dyn *)dv[0].ref, *sd = (ec_Dyn *)sv[0].ref;
            if (n > dv[2].i) {
                set_err(&E, EC_ERR_RUNTIME, "copy: the destination has %lld elements but the "
                                            "source has %lld",
                        (long long)dv[2].i, (long long)n);
                FAIL();
            }
            if (n == 0) break;
            if ((uint64_t)(dv[1].i + n * esz) > (uint64_t)dd->len * dd->esz ||
                (uint64_t)(sv[1].i + n * esz) > (uint64_t)sd->len * sd->esz) {
                const ec_Dyn *gone = (uint64_t)(dv[1].i + n * esz) > (uint64_t)dd->len * dd->esz
                                         ? dd : sd;
                if (gone->obj.chunk == EC_CHUNK_DEAD)
                    set_err(&E, EC_ERR_RUNTIME, "copy: %s", EC_ARENA_GONE);
                else
                    set_err(&E, EC_ERR_RUNTIME, "copy: element no longer exists (the dynamic "
                                                "array changed size)");
                FAIL();
            }
            memmove(&dd->data[dv[1].i], &sd->data[sv[1].i], (size_t)(n * esz) * sizeof *R);
            break;
        }
        case OP_NATIVE: {
            char msg[sizeof E.msg];
            ec_Value dummy;
            int rc;
            GC_CHECK();
            msg[0] = '\0';
            rc = ec_natives[A(0)].fn(S, &REG(1), A(2) >= 0 ? &REG(2) : &dummy, msg, sizeof msg);
            if (rc == EC_NATIVE_OOM) goto oom;
            if (rc != 0) {
                set_err(&E, EC_ERR_RUNTIME, "%s", msg);
                FAIL();
            }
            break;
        }
        case OP_HCALL: {
            const ec_HostFunc *hf = &S->hostfns.items[A(0)];
            size_t np = hf->nparams, i, hbase0 = S->hbase, base;
            size_t saved_pushes = S->native_pushes;
            int saved_thrown = S->native_thrown, saved_code = S->native_code;
            uint32_t off = (uint32_t)A(1);
            ec_Status st;
            char why[160], tn[160];
            int err = 0, bad = 0;
            /* Natives allocate (strings they push, struct copies), so this is
             * an allocation point; a collection can also run inside a
             * native, in a script function it calls. */
            GC_CHECK();
            EC_VEC_RESERVE(&S->alloc, &S->hstack, S->hstack.count + np + 1, &err);
            if (err) goto oom;
            base = S->hstack.count;
            for (i = 0; i < np; i++) {
                const ec_XType *xt = &hf->params[i];
                if (xt->k == 'H' && R[off].ref && ((const ec_Handle *)R[off].ref)->closed) {
                    S->hstack.count = base;
                    set_err(&E, EC_ERR_RUNTIME,
                            "'%s' was used after it was closed (argument %u of '%s')",
                            S->hosttypes.items[xt->tid].name, (unsigned)(i + 1), hf->name);
                    FAIL();
                }
                if (ec_slots_to_host(S, xt, &R[off], &S->hstack.items[base + i]) != 0) {
                    S->hstack.count = base;
                    goto oom;
                }
                S->hstack.count = base + i + 1;
                off += ec_xtype_slots(S, xt);
            }
            /* the resume point, as for OP_CALL (traces show pc - 1) */
            fr->pc = pc + 1u + EC_NARGS_HCALL;
            S->hbase = base;
            S->in_native++;
            S->native_thrown = 0;
            S->native_pushes = 0;
            st = hf->fn(S, hf->ud);
            S->in_native--;
            /* A script function the native called may have moved the stacks. */
            fr = &S->frames[S->nframes - 1];
            R = S->stack + fr->base;
            if (st == EC_OK && hf->ret.k != 'v') {
                if (S->native_pushes == 0 || S->hstack.count <= base) {
                    set_err(&E, EC_ERR_RUNTIME, "native function '%s' did not push a result",
                            hf->name);
                    bad = 1;
                } else {
                    int rc = ec_host_to_slots(S, &S->hstack.items[S->hstack.count - 1], &hf->ret,
                                              &REG(2), why, sizeof why);
                    if (rc != 0) ec_xtype_name(S, &hf->ret, tn, sizeof tn);
                    if (rc == -2)
                        set_err(&E, EC_ERR_RUNTIME, "native function '%s' returned %s, which "
                                                    "does not fit in its result type '%s'",
                                hf->name, why, tn);
                    else if (rc != 0)
                        set_err(&E, EC_ERR_RUNTIME, "native function '%s' returned %s, but it "
                                                    "is declared to return '%s'",
                                hf->name, why, tn);
                    bad = rc != 0;
                }
            }
            S->hstack.count = base;
            S->hbase = hbase0;
            S->native_pushes = saved_pushes;
            if (st == EC_OK) {
                S->native_thrown = saved_thrown;
                S->native_code = saved_code;
                S->nested_err = 0;
                if (bad) FAIL();
                break;
            }
            if (st == EC_ERR_MEMORY) {
                set_err(&E, EC_ERR_MEMORY, "out of memory (memory limit exceeded)");
            } else if (st == EC_ERR_LIMIT && S->nested_status == EC_ERR_LIMIT) {
                /* a script function the native called ran out of budget */
                set_err(&E, EC_ERR_LIMIT, "%s",
                        S->has_error && S->last_error.status == EC_ERR_LIMIT
                            ? S->last_error.message
                            : "instruction limit exceeded");
            } else if (st == EC_ERR_RUNTIME && S->native_thrown) {
                set_err(&E, EC_ERR_RUNTIME, "%s", S->native_msg);
                errcode = S->native_code;
            } else if (st == EC_ERR_RUNTIME && S->nested_err) {
                /* An error of a script function the native called: it
                 * continues here, with its own message, code and trace. */
                errv[0] = S->nested_errv[0];
                errv[1] = S->nested_errv[1];
                errv[2] = S->nested_errv[2];
                S->nested_err = 0;
                S->native_thrown = saved_thrown;
                S->native_code = saved_code;
                goto unwind;
            } else {
                set_err(&E, EC_ERR_RUNTIME, "native function '%s' failed (%s)", hf->name,
                        ec_status_name(st));
            }
            S->native_thrown = saved_thrown;
            S->native_code = saved_code;
            S->nested_err = 0;
            FAIL();
        }
        case OP_THROW: {
            const ec_Value *ev = &REG(0);
            GC_CHECK();
            errv[0] = ev[0];
            errv[1] = ev[1];
            errv[2] = ev[2];
            frame_pos(fr, pc, &oline, &ocol);
            ofile = fr->mod->file;
            if (!ec_str_len((const ec_String *)errv[2].ref)) {
                ec_String *t;
                S->scratch.count = 0;
                if (build_trace(S, pc) != 0) goto oom;
                t = ec_str_new(S, S->scratch.items, S->scratch.count);
                if (!t) goto oom;
                errv[2].ref = t;
            }
            goto unwind;
        }
        default:
            set_err(&E, EC_ERR_RUNTIME, "internal error: bad opcode %d", (int)op);
            FAIL();
        }
        pc += 1u + ec_op_nargs[op];
#if EXEC_THREADED
        DISPATCH();
#endif
    }

limit:
    if (S->limit_mode == EC_LIMIT_YIELD && !nested) {
        /* Suspend; ec_vm_resume re-runs this instruction. */
        fr->pc = pc;
        return EC_YIELD;
    }
    set_err(&E, EC_ERR_LIMIT, "%s",
            S->limit_mode == EC_LIMIT_YIELD
                ? "instruction limit exceeded (a script called from a native function cannot "
                  "yield)"
                : "instruction limit exceeded");
    goto fail;

map_done:
    if (map_rc == MAP_JUMP) {
        pc = (uint32_t)A(3);
        goto next_instr;
    }
    if (map_rc == MAP_FAIL) goto fail;
oom:
    if (!gc_tried) {
        /* Collect everything collectable, then retry the instruction. */
        S->gc_force = 1;
        goto next_instr;
    }
    set_err(&E, EC_ERR_MEMORY, "out of memory (memory limit exceeded)");
fail:
    frame_pos(fr, pc, &oline, &ocol);
    ofile = fr->mod->file;
    if (E.status == EC_ERR_RUNTIME) {
        /* A catchable error: build its value (message, code -1, trace). */
        ec_String *msg = ec_str_new(S, E.msg, strlen(E.msg)), *tr = NULL;
        if (msg) {
            errv[0].ref = msg; /* in case building the trace collects nothing; no GC here */
            S->scratch.count = 0;
            if (build_trace(S, pc) == 0) tr = ec_str_new(S, S->scratch.items, S->scratch.count);
        }
        if (!msg || !tr) {
            set_err(&E, EC_ERR_MEMORY, "out of memory (memory limit exceeded)");
            goto uncatchable;
        }
        errv[0].ref = msg;
        errv[1].i = errcode;
        errv[2].ref = tr;
        errcode = -1;
        goto unwind;
    }
uncatchable:
    S->scratch.count = 0;
    if (build_trace(S, pc) != 0) S->scratch.count = 0;
    if (nested) {
        /* The native that started this run decides what happens next. */
        ec_set_last_error(S, E.status, ofile, oline, ocol, E.msg, strlen(E.msg), -1,
                          S->scratch.items, S->scratch.count);
        S->nested_status = E.status;
    } else {
        report(S, E.status, -1, ofile, oline, ocol, E.msg, strlen(E.msg), S->scratch.items,
               S->scratch.count);
        if (E.status == EC_ERR_LIMIT) S->interrupted = 0;
    }
    S->nframes = entry_depth;
    return E.status;

unwind : {
    uint32_t spc = pc;
    int raising = 1;
#if EXEC_DEBUG
    if (S->debug_hook && debug_error(S, fr, pc, errv) == EC_DEBUG_STOP) {
        set_err(&E, EC_ERR_LIMIT, "stopped by the debugger");
        goto fail;
    }
#endif
    for (;;) {
        /* A caller whose pc is 0 has not started (initializers run above it). */
        const ec_Handler *h = raising || fr->pc ? find_handler(fr->fn, spc) : NULL;
        raising = 0;
        if (h) {
            R = S->stack + fr->base;
            R[h->slot] = errv[0];
            R[h->slot + 1] = errv[1];
            R[h->slot + 2] = errv[2];
            code = fr->fn->code;
            pc = h->target;
            goto next_instr;
        }
        if (S->nframes - 1 == entry_depth) break;
        S->nframes--;
        fr = &S->frames[S->nframes - 1];
        spc = fr->pc ? fr->pc - 1 : 0;
    }
    {
        const ec_String *m = (const ec_String *)errv[0].ref;
        const ec_String *t = (const ec_String *)errv[2].ref;
        char tfile[260];
        if (trace_origin(ec_str_data(t), ec_str_len(t), tfile, sizeof tfile, &oline, &ocol))
            ofile = tfile;
        if (nested) {
            /* Returned to the native; rethrown if the native returns it. */
            ec_set_last_error(S, EC_ERR_RUNTIME, ofile, oline, ocol, ec_str_data(m),
                              ec_str_len(m), (int)errv[1].i, ec_str_data(t), ec_str_len(t));
            S->nested_err = 1;
            S->nested_errv[0] = errv[0];
            S->nested_errv[1] = errv[1];
            S->nested_errv[2] = errv[2];
        } else {
            report(S, EC_ERR_RUNTIME, (int)errv[1].i, ofile, oline, ocol, ec_str_data(m),
                   ec_str_len(m), ec_str_data(t), ec_str_len(t));
        }
    }
    S->nframes = entry_depth;
    return EC_ERR_RUNTIME;
}

#if EXEC_THREADED
#  pragma GCC diagnostic pop
#endif
#undef A
#undef REG
#undef FAIL
#undef TICK
#undef GC_CHECK
#undef GLOBALS_READY
#undef DISPATCH
#undef HOT
#undef NEXT
}
