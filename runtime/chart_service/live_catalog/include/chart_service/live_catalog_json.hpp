#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ark::runtime {

/**
 * Defensive JSON normalizers for native SongDatabase::parseSonglist (0x009AAE78) and
 * SongDatabase::parsePacklist (0x00CFCD90) (Build-ID 74c3213a).
 *
 * Native RapidJSON readers invoke `operator[]` followed directly by `strlen(val.GetString())`
 * without `HasMember` / `IsString` guards on fields such as `chartDesigner`, `jacketDesigner`,
 * `purchase`, `bg`, `artist`, `bpm`, `set`, `title_localized`, etc. Missing or null fields
 * otherwise cause an immediate SIGSEGV (`strlen(nullptr)` at 0x009AF270).
 */
std::optional<std::string> normalize_live_song_json(std::string_view raw_json,
                                                    std::string_view expected_song_id,
                                                    std::string_view expected_pack_id,
                                                    std::string* out_error = nullptr);

std::optional<std::string> normalize_live_pack_json(std::string_view raw_json,
                                                    std::string_view expected_pack_id,
                                                    std::string* out_error = nullptr);

std::optional<std::string> rewrite_live_song_pack_json(std::string_view raw_json,
                                                       std::string_view expected_song_id,
                                                       std::string_view new_pack_id,
                                                       std::string* out_error = nullptr);

} // namespace ark::runtime
