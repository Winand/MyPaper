$luaFiles = Get-ChildItem managed_components/espressif__lua/lua/*.c |                
    Where-Object { $_.Name -notin @('lua.c', 'onelua.c') } |                                
    ForEach-Object { $_.FullName }

zig c++ -I main -I main/lua -I managed_components/espressif__lua/lua -I tests/stubs `
    tests/lua_runtime_test.cpp main/lua/LuaRuntime.cpp tests/stubs/esp_stubs.cpp $luaFiles `
    -DLUA_32BITS=1 -o lua_runtime_test.exe
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

& .\lua_runtime_test.exe
