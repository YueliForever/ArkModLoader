#pragma once

#include "host/owned_domain_c_abi.hpp"
#include "ark_song_select_api.h"

namespace ark::runtime {

class SongSelectService;
using SongSelectDomain = OwnedDomainApi<SongSelectService, ARK_SONG_SELECT_UNAVAILABLE, ARK_SONG_SELECT_WRONG_THREAD,
                                    ARK_SONG_SELECT_UNAUTHORIZED, ARK_SONG_SELECT_DENIED>;
const ArkSongSelectAPI& song_select_api();

} // namespace ark::runtime
