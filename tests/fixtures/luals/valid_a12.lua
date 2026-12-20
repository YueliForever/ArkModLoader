-- Run by the projection test under an experimental_apis=true mod with no domain services.
local c, v, p = ark.catalog, ark.vfs, ark.platform

local resolved = c.resolve_song("demo_song", 2)
if resolved then
    assert(type(resolved.found) == "boolean" and type(resolved.catalog_revision) == "number")
    assert(type(resolved.asset_revision) == "string" and type(resolved.native_state) == "string")
    assert(type(resolved.playable) == "boolean" and type(resolved.assets) == "table")
end

local resolved_ref = c.resolve_song({ song_id = "demo_song", provider_mod_id = "test.mod", difficulty = 2 })
assert(resolved_ref == nil)

local receipt = c.publish_batch({
    {
        song_id = "demo_song",
        pack_id = "demo_pack",
        directory = "/tmp/demo_song",
        asset_revision = "rev1",
        song_json = "{}",
    },
}, {
    atomic = true,
    verify_assets = true,
    stage_files = false,
    expected_catalog_revision = 0,
})
assert(receipt.ok == false and receipt.diagnostic_code == "unavailable" and type(receipt.items) == "table")

local st = c.publish_status(1)
if st then
    assert(type(st.receipt_id) == "number" and type(st.native_state) == "string")
end

local sub = c.on_revision_changed(function(ev)
    assert(type(ev.revision) == "number" and type(ev.song_ids) == "table")
    assert(type(ev.song_asset_revisions) == "table")
end)
assert(sub == 0 and c.off_revision_changed(1) == false)

local pin_h, pin_snap = c.pin_song("demo_song", 2)
assert(pin_h == nil and pin_snap == nil)
assert(c.release_song_pin(1) == false)

local reclaim = c.reclaim_retired()
assert(type(reclaim.reclaimed_snapshots) == "number" and type(reclaim.reclaimed_index_bytes) == "number")

local del_ok, del_err = c.delete_song("demo_song", { delete_assets = false })
assert(del_ok == false and type(del_err) == "string")

local tx_val = c.validate_changes({
    ops = {
        { op = "insert", target = "song", id = "demo_song", spec = { song_id = "demo_song" } },
    },
})
assert(tx_val.ok == false and type(tx_val.issues) == "table")

local unlocks = c.get_difficulty_unlocks("demo_song")
assert(type(unlocks.valid) == "boolean" and type(unlocks.song_unlocked) == "boolean")

local policy = c.get_custom_score_policy()
assert(type(policy) == "string")

local iso = c.get_score_isolation_status()
assert(type(iso.policy) == "string" and type(iso.native_isolated_scores_hooked) == "boolean")

local coll = c.check_official_collisions()
assert(type(coll.collided) == "table" and type(coll.summary) == "string")

local vfs_assets = v.list_assets("")
assert(type(vfs_assets) == "table")

local store_items = p.store_list("charts")
assert(type(store_items) == "table")
