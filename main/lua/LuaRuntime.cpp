#include "LuaRuntime.h"

extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

#include "esp_log.h"
#include <esp_app_desc.h>
#include "esp_heap_caps.h"

static const char* TAG = "LuaRuntime";

static int lua_log_info(lua_State* L) {
    const char* message = luaL_checkstring(L, 1);
    ESP_LOGI(TAG, "%s", message);
    return 0;  // returns nothing
}

static int lua_log_warn(lua_State* L) {
    const char* message = luaL_checkstring(L, 1);
    ESP_LOGW(TAG, "%s", message);
    return 0;
}

static int lua_log_error(lua_State* L) {
    const char* message = luaL_checkstring(L, 1);
    ESP_LOGE(TAG, "%s", message);
    return 0;
}

static int lua_system_version(lua_State* L) {
    const auto* app_descr = esp_app_get_description();
    lua_pushstring(L, app_descr->version);
    return 1;  // returns 1 value
}

static int lua_system_free_heap(lua_State* L) {
    const size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    // cast to a signed integer (lua_Integer) which is enough for ESP32 heap size
    lua_pushinteger(L, static_cast<lua_Integer>(free_heap));
    return 1;
}

LuaRuntime::LuaRuntime() = default;

LuaRuntime::~LuaRuntime()
{
    shutdown();
}

bool LuaRuntime::initialize()
{
    if (L_)
        return true;

    L_ = luaL_newstate();

    if (!L_) {
        ESP_LOGE(TAG, "Failed to create Lua state");
        return false;
    }

    // Start with a restricted set of libraries.
    luaL_requiref(L_, "_G", luaopen_base, 1);
    lua_pop(L_, 1);

    luaL_requiref(L_, LUA_TABLIBNAME, luaopen_table, 1);
    lua_pop(L_, 1);

    luaL_requiref(L_, LUA_STRLIBNAME, luaopen_string, 1);
    lua_pop(L_, 1);

    luaL_requiref(L_, LUA_MATHLIBNAME, luaopen_math, 1);
    lua_pop(L_, 1);

    // Custom functions
    lua_newtable(L_);
    lua_pushcfunction(L_, lua_log_info);
    lua_setfield(L_, -2, "info");
    lua_pushcfunction(L_, lua_log_warn);
    lua_setfield(L_, -2, "warn");
    lua_pushcfunction(L_, lua_log_error);
    lua_setfield(L_, -2, "error");
    lua_setglobal(L_, "log");

    lua_newtable(L_);
    lua_pushcfunction(L_, lua_system_version);
    lua_setfield(L_, -2, "version");
    lua_pushcfunction(L_, lua_system_free_heap);
    lua_setfield(L_, -2, "free_heap");
    lua_setglobal(L_, "system");

    return true;
}

void LuaRuntime::shutdown()
{
    if (L_) {
        lua_close(L_);
        L_ = nullptr;
    }
}

bool LuaRuntime::execute_file(const std::string& path)
{
    if (!L_)
        return false;

    if (luaL_loadfile(L_, path.c_str()) != LUA_OK)
        return report_error("load file");

    if (lua_pcall(L_, 0, 0, 0) != LUA_OK)
        return report_error("execute file");

    return true;
}

bool LuaRuntime::execute_string(const std::string& code)
{
    if (!L_)
        return false;

    if (luaL_loadstring(L_, code.c_str()) != LUA_OK)
        return report_error("load string");

    if (lua_pcall(L_, 0, 0, 0) != LUA_OK)
        return report_error("execute string");

    return true;
}

bool LuaRuntime::report_error(const char* operation)
{
    const char* error = lua_tostring(L_, -1);

    ESP_LOGE(TAG, "%s failed: %s",
             operation,
             error ? error : "unknown error");

    lua_pop(L_, 1);
    return false;
}

bool LuaRuntime::is_initialized() const
{
    return L_ != nullptr;
}
