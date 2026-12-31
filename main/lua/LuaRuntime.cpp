#include "LuaRuntime.h"

extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

#include "esp_log.h"
#include "esp_random.h"
#include <esp_app_desc.h>
#include "esp_heap_caps.h"

static const char* TAG = "LuaRuntime";
static constexpr size_t MEMORY_LIMIT = 512 * 1024;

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

LuaRuntime::~LuaRuntime() {
    shutdown();
}

/**
 * Custom memory allocator with MEMORY_LIMIT cap.
 * 
 * ud - user data: LuaRuntime instance passed to lua_newstate(alloc, this, ...)
 * ptr - memory address
 * osize - currently allocated memory size
 * nsize - requested size for (re-)allocation, 0 means release memory at ptr
 */
void* LuaRuntime::alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    // user data arg contains LuaRuntime instance, because we specified luaL_newstate(.., this, ..)
    // we can access private fields of `self` inside `alloc`, because it belongs to the same class
    auto* self = static_cast<LuaRuntime*>(ud);  // see luaL_newstate(.., this, ..)
    const size_t old = ptr ? osize : 0;  // without ptr, osize is a type tag

    if (nsize == 0) {  // new size = 0 means release memory
        heap_caps_free(ptr);
        self->used_ -= old;  // update total memory size allocated by LuaRuntime
        return nullptr;
    }
    // total allocated memory per each LuaRuntime cannot exceed MEMORY_LIMIT
    // (check using subtraction because size_t can overflow if nsize is enormous)
    if (nsize > old && (nsize - old) > (MEMORY_LIMIT - self->used_))
        return nullptr;  // Lua will run gc, and try again

    // (re-)allocate in PSRAM only (not SRAM), access memory with 1 byte granularity
    void* p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)  // on success update total memory size allocated by LuaRuntime
        self->used_ = self->used_ - old + nsize;
    return p;
}

// Panic handler reports the error, but does not recover from it, so Lua will abort after panic.
// This is the same as the default panic handler used by luaL_newstate wrapper.
static int panic(lua_State* L) {
    const char* msg = lua_type(L, -1) == LUA_TSTRING
        ? lua_tostring(L, -1) : "error object is not a string";
    ESP_LOGE(TAG, "PANIC: unprotected error in call to Lua API (%s)", msg);
    return 0; /* return to Lua to abort */
}

// Warnings handler
static void warning(void* ud, const char* msg, int tocont) {
    static std::string buffer;
    if (buffer.empty() && !tocont && msg[0] == '@')
        return;  // ignore @on/off control messages, warnings are forcefully on
    buffer += msg;
    if (!tocont) {
        ESP_LOGW(TAG, "%s", buffer.c_str());
        buffer.clear();
    }
}

bool LuaRuntime::initialize() {
    if (L_)
        return true;
    /* Create new Lua VM instance. Arguments compared to the luaL_newstate() call:
    - custom memory allocator `alloc` instead of `luaL_alloc`,
    - reference to LuaRuntime instance will be passed as user data argument to `alloc`
    - seed from true random number generator (TRNG) instead of pseudo-random luaL_makeseed(NULL) */
    L_ = lua_newstate(alloc, this, esp_random());
    if (!L_) {
        ESP_LOGE(TAG, "Failed to create Lua state");
        return false;
    }
    lua_atpanic(L_, panic);
    lua_setwarnf(L_, warning, nullptr);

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

void LuaRuntime::shutdown() {
    if (L_) {
        lua_close(L_);
        L_ = nullptr;
    }
}

bool LuaRuntime::execute_file(const std::string& path) {
    if (!L_)
        return false;

    if (luaL_loadfile(L_, path.c_str()) != LUA_OK)
        return report_error("load file");

    if (lua_pcall(L_, 0, 0, 0) != LUA_OK)
        return report_error("execute file");

    return true;
}

bool LuaRuntime::execute_string(const std::string& code) {
    if (!L_)
        return false;

    if (luaL_loadstring(L_, code.c_str()) != LUA_OK)
        return report_error("load string");

    if (lua_pcall(L_, 0, 0, 0) != LUA_OK)
        return report_error("execute string");

    return true;
}

bool LuaRuntime::report_error(const char* operation) {
    const char* error = lua_tostring(L_, -1);

    ESP_LOGE(TAG, "%s failed: %s",
             operation,
             error ? error : "unknown error");

    lua_pop(L_, 1);
    return false;
}

bool LuaRuntime::is_initialized() const {
    return L_ != nullptr;
}
