/* Independent C11 consumer. Only public SDK headers may be included here. */
#include "ark_host_json_api.h"
#include "ark_replay_api.h"

_Static_assert(sizeof(void*) != 8 || sizeof(ArkHostAPI) == 152, "bootstrap layout changed");

bool ark_test_c_integer(const ArkHostAPI* host, const char* bytes, size_t len, int64_t* value) {
    ArkModApiExport exp = {0};
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) || !host->import_mod_api ||
        !host->import_mod_api(ARK_HOST_JSON_API_MOD_ID, ARK_HOST_JSON_API_NAME, ARK_HOST_JSON_API_VERSION, &exp) ||
        !exp.api_table || exp.struct_size < sizeof(ArkHostJsonAPI)) return false;
    const ArkHostJsonAPI* json = (const ArkHostJsonAPI*)exp.api_table;
    if (json->api_version != exp.api_version || json->api_version != ARK_HOST_JSON_API_VERSION ||
        json->struct_size > exp.struct_size || !ARK_API_HAS_FIELD(json, ArkHostJsonAPI, as_i64) ||
        !json->parse || !json->destroy || !json->root || !json->as_i64) return false;
    ArkJsonDoc* doc = json->parse(bytes, len, NULL, 0);
    if (!doc) return false;
    const bool ok = json->as_i64(doc, json->root(doc), value);
    json->destroy(doc);
    return ok;
}

bool ark_test_c_replay_ready(const ArkHostAPI* host) {
    ArkModApiExport exp = {0};
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) || !host->import_mod_api ||
        !host->import_mod_api(ARK_REPLAY_API_MOD_ID, ARK_REPLAY_API_NAME, ARK_REPLAY_API_VERSION, &exp) ||
        !exp.api_table || exp.struct_size < offsetof(ArkReplayAPI, set_auto_record)) return false;
    const ArkReplayAPI* api = (const ArkReplayAPI*)exp.api_table;
    return api->api_version == exp.api_version && api->api_version == ARK_REPLAY_API_VERSION &&
           api->struct_size <= exp.struct_size && ARK_API_HAS_FIELD(api, ArkReplayAPI, is_ready) &&
           api->is_ready && api->is_ready();
}
