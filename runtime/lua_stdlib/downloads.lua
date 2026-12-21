-- Poll once per frame, or from a timer. No callbacks or hidden frame hooks.
local M = {}

function M.format_bar(p, width)
    width = math.max(1, math.min(100, math.floor(width or 20)))
    local f, rate = p.fraction or -1, p.bytes_per_second or 0
    local label = string.format("%.2f MiB/s", rate / 1048576)
    if f < 0 then
        return string.format("[?] %.2f MiB  %s", (p.bytes_received or 0) / 1048576, label)
    end
    f = math.min(1, f)
    local count = math.floor(width * f)
    return string.format("[%s%s] %d%%  %s", string.rep("=", count), string.rep("-", width-count),
                         math.floor(100*f), label)
end

-- Specs are ordinary ark.net.download options. The mod sets its own concurrency.
function M.batch(specs, parallel)
    if type(specs) ~= "table" or (parallel ~= nil and (type(parallel) ~= "number"
        or parallel < 1 or parallel % 1 ~= 0)) then return nil, "invalid batch or parallelism" end
    parallel = parallel or #specs
    local entries, paths = {}, {}
    for i, spec in ipairs(specs) do
        if type(spec) ~= "table" then return nil, "invalid download spec" end
        local path = spec.download_path or spec.dest_path
        if type(path) ~= "string" or path == "" or paths[path] then
            return nil, "missing or repeated destination"
        end
        paths[path] = true
        entries[i] = {state="queued", spec=spec}
    end

    local batch = {items=entries}
    local next_index, running = 1, 0
    local function finish(item, state, response)
        if item.id then running = running - 1 end
        item.state, item.response, item.id, item.progress = state, response, nil, nil
    end

    function batch:cancel(index)
        local count = 0
        for i, item in ipairs(entries) do
            if index == nil or i == index then
                if item.state == "queued" or (item.id and ark.net.cancel(item.id)) then
                    finish(item, "cancelled", {status=0, error="cancelled"})
                    count = count + 1
                end
            end
        end
        return count
    end

    function batch:update()
        for _, item in ipairs(entries) do
            if item.id then
                local resp, err = ark.net.poll(item.id)
                if resp then
                    local ok = not resp.error and resp.status >= 200 and resp.status < 300 and resp.downloaded_path
                    finish(item, ok and "completed" or "failed", resp)
                elseif err ~= "pending" then
                    finish(item, "failed", {status=0, error=err or "unknown_request"})
                end
            end
        end
        while running < parallel and next_index <= #entries do
            local item = entries[next_index]
            if item.state == "queued" then
                local id, err = ark.net.download(item.spec)
                if id then
                    running = running + 1
                    item.state, item.id = "running", id
                elseif err == "network request limit reached" or err == "Network completion capacity reached" then
                    break -- The dispatcher is full. Keep the rest queued for the next update.
                else
                    finish(item, "failed", {status=0, error=err or "submit_failed"})
                end
            end
            next_index = next_index + 1
        end

        local p = {files=#entries, completed=0, failed=0, cancelled=0, running=running, queued=0,
                   total_bytes=0, bytes_received=0, bytes_per_second=0, fraction=-1}
        local known = true
        for _, item in ipairs(entries) do
            local expected = item.spec.expected_bytes
            local received = 0
            if item.id then
                item.progress = ark.net.progress(item.id)
                local v = item.progress
                if v then
                    if v.total_bytes > 0 then expected = v.total_bytes end
                    received = v.bytes_received
                    p.bytes_per_second = p.bytes_per_second + v.bytes_per_second
                end
            else
                p[item.state] = p[item.state] + 1
                if item.state == "completed" then
                    received = item.response.bytes_received
                    expected = received
                end
            end
            if expected and expected > 0 then p.total_bytes = p.total_bytes + expected
            else known = false end
            p.bytes_received = p.bytes_received + received
        end
        p.done = p.queued + p.running == 0
        p.ok = p.done and p.completed == p.files
        if not known then p.total_bytes = -1 end
        if p.ok then p.fraction = 1
        elseif p.total_bytes > 0 then p.fraction = math.min(1, p.bytes_received / p.total_bytes) end
        return p
    end
    return batch
end

return M
