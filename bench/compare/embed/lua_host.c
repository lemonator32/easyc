/*
 * lua_host.c - the embedding comparison task, with Lua.
 *
 * Register two native functions, load a script, call a script function
 * (once successfully, once so that it raises an error), then time a million
 * calls from C into the script and a million from the script into C.
 */
#include "common.h"

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

static int log_line(lua_State *L) {
    printf("[script] %s\n", luaL_checkstring(L, 1));
    return 0;
}

static int host_add(lua_State *L) {
    lua_pushinteger(L, luaL_checkinteger(L, 1) + luaL_checkinteger(L, 2));
    return 1;
}

static int fail(lua_State *L) {
    fprintf(stderr, "error: %s\n", lua_tostring(L, -1));
    lua_close(L);
    return 1;
}

int main(int argc, char **argv) {
    lua_State *L;
    lua_Integer x = 0, total;
    uint64_t t0, setup, to_script, to_c;
    int i;

    if (argc != 2) return 2;

    t0 = now_ns();
    L = luaL_newstate();
    if (!L) return 1;
    luaL_openlibs(L);
    lua_register(L, "log_line", log_line);
    lua_register(L, "host_add", host_add);
    if (luaL_dofile(L, argv[1]) != LUA_OK) return fail(L);
    setup = now_ns() - t0;

    /* score("Ada", 30) succeeds; score("Bob", 0) raises an error. */
    lua_getglobal(L, "score");
    lua_pushstring(L, "Ada");
    lua_pushinteger(L, 30);
    if (lua_pcall(L, 2, 1, 0) != LUA_OK) return fail(L);
    printf("score: %lld\n", (long long)lua_tointeger(L, -1));
    lua_pop(L, 1);
    lua_getglobal(L, "score");
    lua_pushstring(L, "Bob");
    lua_pushinteger(L, 0);
    if (lua_pcall(L, 2, 1, 0) != LUA_ERRRUN) return fail(L);
    printf("error: %s\n", lua_tostring(L, -1));
    lua_pop(L, 1);

    t0 = now_ns();
    for (i = 0; i < CALLS; i++) {
        lua_getglobal(L, "inc");
        lua_pushinteger(L, x);
        if (lua_pcall(L, 1, 1, 0) != LUA_OK) return fail(L);
        x = lua_tointeger(L, -1);
        lua_pop(L, 1);
    }
    to_script = now_ns() - t0;

    t0 = now_ns();
    lua_getglobal(L, "sum_native");
    lua_pushinteger(L, CALLS);
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) return fail(L);
    total = lua_tointeger(L, -1);
    lua_pop(L, 1);
    to_c = now_ns() - t0;

    printf("calls: %lld %lld\n", (long long)x, (long long)total);
    report_times(setup, to_script, to_c);
    lua_close(L);
    return 0;
}
