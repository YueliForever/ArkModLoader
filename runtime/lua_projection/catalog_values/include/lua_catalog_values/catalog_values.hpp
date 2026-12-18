#pragma once

#include <string>
#include <vector>

struct lua_State;

namespace ark::runtime {

struct AffDocument;
struct AffSourceMap;
struct AffEvent;
struct CatalogPack;
struct CatalogSong;

namespace lua_bind {

void push_string_list(lua_State* L, const std::vector<std::string>& items);
void push_pack_table(lua_State* L, const CatalogPack& pack);
void push_song_table(lua_State* L, const CatalogSong& song);
void push_aff_document(lua_State* L, const AffDocument& doc, const AffSourceMap* source = nullptr);
AffEvent parse_aff_event(lua_State* L, int idx);

} // namespace lua_bind
} // namespace ark::runtime
