/*
 * embed.h - internals shared by the embedding API (api/embed.c) and the VM.
 */
#ifndef EC_API_EMBED_H
#define EC_API_EMBED_H

#include "api/state.h"
#include "core/arena.h"
#include "front/ast.h"
#include "front/intern.h"
#include "vm/module.h"

#include <stddef.h>

/* Convert a host value to the VM slots of exchange type xt (compile/xsig.h;
 * ec_xtype_slots slots). Returns 0; -1 if the value has the wrong type
 * (`why` describes it: "a string"); or -2 if an integer is out of range
 * (`why` holds the value). */
int ec_host_to_slots(const ec_State *S, const ec_HostVal *hv, const ec_XType *xt, ec_Value *out,
                     char *why, size_t whyn);

/* Convert VM slots of exchange type xt to a host value. Returns 0, or -1
 * on out of memory (a struct value is copied to a new object; no collection
 * runs). */
int ec_slots_to_host(ec_State *S, const ec_XType *xt, const ec_Value *in, ec_HostVal *out);

/* Number of VM slots of an exchange type, and its EasyC name. */
uint32_t ec_xtype_slots(const ec_State *S, const ec_XType *xt);
void     ec_xtype_name(const ec_State *S, const ec_XType *xt, char *buf, size_t n);

/* EasyC name of the type with signature letter `letter`. */
const char *ec_letter_type_name(char letter);

/* Parse the host's declarations (types, constants, native prototypes) into
 * `out`, marked is_host. Returns 0, or -1 on errors (reported). */
int ec_parse_host_decls(ec_State *S, ec_Arena *arena, ec_Interns *interns, ec_Ast *out);

/* If a run is suspended (and we are not inside a native), report that
 * `what` cannot be used now and return 1. */
int ec_suspended_check(ec_State *S, const char *file, const char *what);

/* Record the uncaught error that ended a run (ec_last_error). */
void ec_set_last_error(ec_State *S, ec_Status st, const char *file, uint32_t line, uint32_t col,
                       const char *msg, size_t msglen, int code, const char *trace,
                       size_t tracelen);

/* ec_load with options (api/load.c): EC_LOAD_LAYER loads src as a REPL
 * layer (front/ast.h); EC_LOAD_CHECK_ONLY checks without compiling and puts
 * the type __repl_typeof found in type_buf (api/session.c); EC_LOAD_LINE0
 * numbers src's lines from 0 (a generated first line); EC_LOAD_DECLS_ONLY
 * rejects top-level statements in src (the REPL tries them separately).
 * *syntax_error
 * (may be NULL) is set if src itself did not parse. */
enum { EC_LOAD_LAYER = 1, EC_LOAD_CHECK_ONLY = 2, EC_LOAD_LINE0 = 4, EC_LOAD_DECLS_ONLY = 8 };
ec_Status ec_load_ex(ec_State *S, const char *name, const char *src, size_t len, int flags,
                     ec_Module **out, int *syntax_error, char *type_buf, size_t type_n);

/* A script function that C can call (ec_Function in easyc.h): the function
 * with its exchange signature parsed. One for each function that has a
 * signature (ec_Func.sig), made when its module is loaded, in the module's
 * arena, so it lives exactly as long as the function. */
struct ec_Function {
    const ec_Func *func;
    ec_Module     *mod;
    ec_XType       ret;
    ec_XType      *params;
    uint32_t       nparams;
    uint32_t       arg_slots; /* VM slots of all parameters */
    uint32_t       ret_slots;
};

/* Make the ec_Function of each function of a newly compiled module.
 * Returns 0, or -1 when out of memory. */
int ec_make_functions(ec_State *S, ec_Module *m);

/* Free what the embedding API owns (called by ec_free). */
void ec_embed_free(ec_State *S);

#endif /* EC_API_EMBED_H */
