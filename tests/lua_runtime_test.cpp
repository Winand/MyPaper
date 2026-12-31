#include "lua/LuaRuntime.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdlib>

// ---- Tests ----
int main() {
    // 1. initialize + execute_string
    LuaRuntime lua;
    assert(!lua.is_initialized());
    assert(lua.initialize());
    assert(lua.is_initialized());

    assert(lua.execute_string("print('hello from lua')"));
    assert(lua.execute_string("x = 40 + 2"));

    // 2. execute_file with a temp .lua file
    FILE* fp = std::fopen("tmp_lua_test.lua", "w");
    std::fputs("print('from file')\nreturn 7 * 6\n", fp);
    std::fclose(fp);
    assert(lua.execute_file("tmp_lua_test.lua"));
    std::remove("tmp_lua_test.lua");

    // 3. shutdown + reinitialize
    lua.shutdown();
    assert(!lua.is_initialized());
    assert(lua.initialize());
    assert(lua.execute_string("print('after restart')"));

    assert(lua.execute_string("warn('hello ', 'warning. What is ', 42, '?')"));

    lua.shutdown();
    std::puts("LuaRuntime host tests passed");
    return 0;
}
