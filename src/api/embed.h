/*
 * embed.h - internals shared by the embedding API (api/embed.c) and the VM.
 */
#ifndef EC_API_EMBED_H
#define EC_API_EMBED_H

#include "api/state.h"

#include <stddef.h>

/* Convert a host value to a VM slot of the type with signature letter
 * `letter` (vm/stdlib.h). Returns 0; -1 if the value has the wrong type
 * (`why` describes it: "a string"); or -2 if an integer is out of range
 * (`why` holds the value). */
int ec_host_to_slot(const ec_HostVal *hv, char letter, ec_Value *out, char *why, size_t whyn);

/* Convert a VM slot of type `letter` to a host value. */
void ec_slot_to_host(char letter, ec_Value v, ec_HostVal *out);

/* EasyC name of the type with signature letter `letter`. */
const char *ec_letter_type_name(char letter);

/* Record the uncaught error that ended a run (ec_last_error). */
void ec_set_last_error(ec_State *S, ec_Status st, const char *file, uint32_t line, uint32_t col,
                       const char *msg, size_t msglen, int code, const char *trace,
                       size_t tracelen);

/* Run the module's global initializers if they have not run yet. */
ec_Status ec_ensure_init(ec_State *S, ec_Module *m);

/* Free what the embedding API owns (called by ec_free). */
void ec_embed_free(ec_State *S);

#endif /* EC_API_EMBED_H */
