#pragma once
// Lua is built as C++ (third_party\lua compiled with /TP), so its headers are included as they are.
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

struct App;

void OpenLuaUi(lua_State* L, App* app);   // the global "ui" table
void LuaUiBegin();                        // before a script draws
void LuaUiEnd();                          // after, also when it failed: closes what it left open
