#pragma once

#include <string>

struct lua_State;

class LuaRuntime {
public:
    LuaRuntime();
    ~LuaRuntime();

    LuaRuntime(const LuaRuntime&) = delete;
    LuaRuntime& operator=(const LuaRuntime&) = delete;

    bool initialize();
    void shutdown();

    bool execute_file(const std::string& path);
    bool execute_string(const std::string& code);

    bool is_initialized() const;

private:
    lua_State* L_ = nullptr;
    size_t used_ = 0;  // total memory allocated by this Lua VM instance

    static void* alloc(void* ud, void* ptr, size_t osize, size_t nsize);
    bool report_error(const char* operation);
};
