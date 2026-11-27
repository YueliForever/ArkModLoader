#include "android_hal.hpp"

#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "ark/core/arm64_trampoline.hpp"
#include "ark/core/trace_marker.hpp"

namespace ark::android {

namespace {

std::string bytes_to_hex(const uint8_t* bytes, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(bytes[i] >> 4) & 0xF]);
        out.push_back(kHex[bytes[i] & 0xF]);
    }
    return out;
}

std::string parse_gnu_build_id(const uint8_t* note_base, size_t note_size) {
    size_t off = 0;
    while (off + sizeof(Elf64_Nhdr) <= note_size) {
        Elf64_Nhdr nhdr{};
        std::memcpy(&nhdr, note_base + off, sizeof(nhdr));
        off += sizeof(Elf64_Nhdr);
        const size_t name_aligned = (nhdr.n_namesz + 3u) & ~3u;
        const size_t desc_aligned = (nhdr.n_descsz + 3u) & ~3u;
        if (off + name_aligned + desc_aligned > note_size) break;

        const char* name_ptr = reinterpret_cast<const char*>(note_base + off);
        const uint8_t* desc_ptr = note_base + off + name_aligned;
        if (nhdr.n_type == NT_GNU_BUILD_ID && nhdr.n_namesz >= 4 &&
            std::memcmp(name_ptr, "GNU", 3) == 0) {
            return bytes_to_hex(desc_ptr, nhdr.n_descsz);
        }
        off += name_aligned + desc_aligned;
    }
    return {};
}

class AndroidElfBinaryImage final : public core::IBinaryImage {
public:
    explicit AndroidElfBinaryImage(std::string target_soname)
        : target_soname_(std::move(target_soname)) {
        discover();
    }

    ~AndroidElfBinaryImage() override {
        if (dl_handle_) {
            dlclose(dl_handle_);
        }
    }

    std::string image_name() const override { return resolved_name_.empty() ? target_soname_ : resolved_name_; }
    std::string build_id() const override { return build_id_; }
    uintptr_t base_address() const override { return base_addr_; }
    bool supports_native_game_abi() const noexcept override { return base_addr_ != 0; }

    std::optional<core::SectionView> text_section() const override {
        return text_.valid() ? std::optional<core::SectionView>(text_) : std::nullopt;
    }

    std::optional<core::SectionView> rodata_section() const override {
        return rodata_.valid() ? std::optional<core::SectionView>(rodata_) : std::nullopt;
    }

    std::optional<core::SectionView> relro_section() const override {
        return relro_.valid() ? std::optional<core::SectionView>(relro_) : std::nullopt;
    }

    void* find_exported_symbol(std::string_view symbol_name) const override {
        std::string sym(symbol_name);
        if (dl_handle_) {
            if (void* p = dlsym(dl_handle_, sym.c_str())) return p;
        }
        return dlsym(RTLD_DEFAULT, sym.c_str());
    }

    uintptr_t find_module_base(std::string_view module_name) const override {
        if (module_name.empty() || image_name().find(module_name) != std::string::npos) {
            return base_addr_;
        }
        struct BaseQuery {
            std::string_view needle;
            uintptr_t base = 0;
        } q{module_name, 0};
        dl_iterate_phdr(
            [](struct dl_phdr_info* info, size_t /*size*/, void* data) -> int {
                auto* bq = static_cast<BaseQuery*>(data);
                if (!info || !info->dlpi_name) return 0;
                if (std::string_view(info->dlpi_name).find(bq->needle) != std::string_view::npos) {
                    bq->base = static_cast<uintptr_t>(info->dlpi_addr);
                    return 1;
                }
                return 0;
            },
            &q);
        return q.base;
    }

    void* find_module_symbol(std::string_view module_name,
                             std::string_view symbol_name) const override {
        if (symbol_name.empty()) return nullptr;
        if (module_name.empty() || image_name().find(module_name) != std::string::npos) {
            return find_exported_symbol(symbol_name);
        }
        std::string mod(module_name);
        std::string sym(symbol_name);
        void* handle = dlopen(mod.c_str(), RTLD_NOLOAD | RTLD_NOW);
        if (!handle) {
            // Try matching full path from already-loaded phdrs
            struct PathQuery {
                std::string_view needle;
                std::string full_name;
            } pq{module_name, {}};
            dl_iterate_phdr(
                [](struct dl_phdr_info* info, size_t /*size*/, void* data) -> int {
                    auto* q = static_cast<PathQuery*>(data);
                    if (!info || !info->dlpi_name) return 0;
                    if (std::string_view(info->dlpi_name).find(q->needle) != std::string_view::npos) {
                        q->full_name = info->dlpi_name;
                        return 1;
                    }
                    return 0;
                },
                &pq);
            if (!pq.full_name.empty()) {
                handle = dlopen(pq.full_name.c_str(), RTLD_NOLOAD | RTLD_NOW);
            }
        }
        if (!handle) return nullptr;
        void* sym_ptr = dlsym(handle, sym.c_str());
        dlclose(handle);
        return sym_ptr;
    }

    std::optional<uintptr_t> read_relro_pointer(uintptr_t slot_vaddr) const override {
        if (!relro_.contains_vaddr(slot_vaddr) ||
            (slot_vaddr + sizeof(uintptr_t)) > (relro_.vaddr + relro_.size)) {
            return std::nullopt;
        }
        uintptr_t val = 0;
        std::memcpy(&val, reinterpret_cast<const void*>(slot_vaddr), sizeof(val));
        return val;
    }

private:
    struct PhdrQuery {
        std::string_view needle;
        bool found = false;
        std::string full_name;
        uintptr_t base = 0;
        uintptr_t rx_start = 0, rx_end = 0;
        uintptr_t ro_start = 0, ro_end = 0;
        uintptr_t eh_start = 0, eh_end = 0;
        uintptr_t relro_start = 0, relro_end = 0;
        std::string build_id;
    };

    static int phdr_callback(struct dl_phdr_info* info, size_t /*size*/, void* data) {
        auto* q = static_cast<PhdrQuery*>(data);
        if (!info || !info->dlpi_name) return 0;

        std::string_view name(info->dlpi_name);
        if (name.find(q->needle) == std::string_view::npos) return 0;

        q->found = true;
        q->full_name = std::string(name);
        q->base = static_cast<uintptr_t>(info->dlpi_addr);

        for (Elf64_Half i = 0; i < info->dlpi_phnum; ++i) {
            const auto& ph = info->dlpi_phdr[i];
            const uintptr_t seg_start = q->base + static_cast<uintptr_t>(ph.p_vaddr);
            const uintptr_t seg_end = seg_start + static_cast<uintptr_t>(ph.p_memsz);

            if (ph.p_type == PT_LOAD) {
                if ((ph.p_flags & PF_X) != 0) {
                    q->rx_start = seg_start;
                    q->rx_end = seg_end;
                } else if ((ph.p_flags & PF_W) == 0 && (ph.p_flags & PF_R) != 0) {
                    q->ro_start = seg_start;
                    q->ro_end = seg_end;
                }
            } else if (ph.p_type == PT_GNU_RELRO) {
                q->relro_start = seg_start;
                q->relro_end = seg_end;
            } else if (ph.p_type == PT_GNU_EH_FRAME) {
                q->eh_start = seg_start;
                q->eh_end = seg_end;
            } else if (ph.p_type == PT_NOTE && q->build_id.empty()) {
                q->build_id = parse_gnu_build_id(
                    reinterpret_cast<const uint8_t*>(seg_start),
                    static_cast<size_t>(ph.p_memsz));
            }
        }
        return 1; // Stop iteration
    }

    void discover() {
        PhdrQuery q;
        q.needle = target_soname_;
        dl_iterate_phdr(&AndroidElfBinaryImage::phdr_callback, &q);
        if (!q.found) return;

        resolved_name_ = q.full_name;
        base_addr_ = q.base;
        build_id_ = q.build_id;
        dl_handle_ = dlopen(resolved_name_.c_str(), RTLD_NOLOAD | RTLD_NOW);

        // Handle LLD single-RX segment layout (where .rodata precedes .eh_frame_hdr and .text follows it)
        if (q.ro_start != 0 && q.ro_end > q.ro_start) {
            rodata_ = core::SectionView{
                ".rodata", q.ro_start,
                reinterpret_cast<const uint8_t*>(q.ro_start),
                static_cast<size_t>(q.ro_end - q.ro_start)};
            text_ = core::SectionView{
                ".text", q.rx_start,
                reinterpret_cast<const uint8_t*>(q.rx_start),
                static_cast<size_t>(q.rx_end - q.rx_start)};
        } else if (q.rx_start != 0 && q.eh_start > q.rx_start && q.eh_end < q.rx_end) {
            rodata_ = core::SectionView{
                ".rodata", q.rx_start,
                reinterpret_cast<const uint8_t*>(q.rx_start),
                static_cast<size_t>(q.eh_start - q.rx_start)};
            text_ = core::SectionView{
                ".text", q.eh_end,
                reinterpret_cast<const uint8_t*>(q.eh_end),
                static_cast<size_t>(q.rx_end - q.eh_end)};
        } else if (q.rx_start != 0 && q.rx_end > q.rx_start) {
            rodata_ = core::SectionView{
                ".rodata", q.rx_start,
                reinterpret_cast<const uint8_t*>(q.rx_start),
                static_cast<size_t>(q.rx_end - q.rx_start)};
            text_ = rodata_;
        }

        if (q.relro_start != 0 && q.relro_end > q.relro_start) {
            relro_ = core::SectionView{
                ".data.rel.ro", q.relro_start,
                reinterpret_cast<const uint8_t*>(q.relro_start),
                static_cast<size_t>(q.relro_end - q.relro_start)};
        }
    }

    std::string target_soname_;
    std::string resolved_name_;
    std::string build_id_;
    uintptr_t base_addr_ = 0;
    void* dl_handle_ = nullptr;
    core::SectionView rodata_;
    core::SectionView text_;
    core::SectionView relro_;
};

class AndroidHookBackend final : public core::IHookBackend {
public:
    ~AndroidHookBackend() override {
        for (void* page : trampoline_pages_) {
            if (page && page != MAP_FAILED) {
                munmap(page, page_size_);
            }
        }
    }

    bool supports_strategy(core::HookStrategy strategy) const noexcept override {
        return strategy == core::HookStrategy::ShadowVTable ||
               strategy == core::HookStrategy::VTableSlot ||
               strategy == core::HookStrategy::GotPlt ||
               strategy == core::HookStrategy::InlineCode;
    }

    core::HookHandle hook_vtable_slot(void** vtable_slot_addr, void* replacement_fn) override {
        if (!vtable_slot_addr || !replacement_fn) return {};
        std::lock_guard lock(mutex_);

        void* original = *vtable_slot_addr;
        if (!write_vtable_slot_locked(vtable_slot_addr, replacement_fn)) {
            return {};
        }

        const uint64_t id = next_id_++;
        HookRecord rec;
        rec.strategy = core::HookStrategy::VTableSlot;
        rec.slot = vtable_slot_addr;
        rec.original = original;
        records_.emplace(id, rec);
        return core::HookHandle{id, core::HookStrategy::VTableSlot, original};
    }

    bool patch_vtable_slot_value(void** vtable_slot_addr, void* new_fn) override {
        if (!vtable_slot_addr || !new_fn) return false;
        std::lock_guard lock(mutex_);
        return write_vtable_slot_locked(vtable_slot_addr, new_fn);
    }

    bool replace_code_words(std::span<const core::CodeWordChange> changes) override {
        if (changes.empty() || !page_size_) return false;
        std::lock_guard lock(mutex_);
        std::vector<uintptr_t> pages;
        pages.reserve(changes.size());
        for (const auto& change : changes) {
            const uintptr_t page = change.address & ~(static_cast<uintptr_t>(page_size_) - 1u);
            if (std::find(pages.begin(), pages.end(), page) == pages.end()) pages.push_back(page);
        }

        size_t writable = 0;
        for (const uintptr_t page : pages) {
            if (mprotect(reinterpret_cast<void*>(page), page_size_, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
            ++writable;
        }
        const bool ready = writable == pages.size();
        if (ready) {
            for (const auto& change : changes) {
                *reinterpret_cast<volatile uint32_t*>(change.address) = change.replacement;
                auto* first = reinterpret_cast<char*>(change.address);
                __builtin___clear_cache(first, first + sizeof(uint32_t));
            }
        }
        for (size_t i = 0; i < writable; ++i) {
            (void)mprotect(reinterpret_cast<void*>(pages[i]), page_size_, PROT_READ | PROT_EXEC);
        }
        return ready;
    }

    core::HookHandle hook_inline_indirect(void* target_fn, std::atomic<void*>* head_slot) override {
        if (!target_fn || !head_slot) return {};
        const uintptr_t target_addr = reinterpret_cast<uintptr_t>(target_fn);
        if ((target_addr & 3u) != 0) return {};

        std::lock_guard lock(mutex_);

        uint8_t orig_bytes[core::Arm64TrampolineBuilder::kPatchBytes]{};
        std::memcpy(orig_bytes, target_fn, sizeof(orig_bytes));

        void* tramp_mem = alloc_trampoline_slot_locked();
        if (!tramp_mem) return {};

        const auto built = core::Arm64TrampolineBuilder::build(
            static_cast<uint64_t>(target_addr),
            orig_bytes,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tramp_mem)));
        if (!built.ok || built.trampoline_code.empty()) {
            return {};
        }

        if (!patch_code_bytes(tramp_mem, built.trampoline_code.data(), built.trampoline_code.size())) {
            return {};
        }

        void* stub_mem = alloc_trampoline_slot_locked();
        if (!stub_mem) return {};

        uint8_t stub[core::Arm64TrampolineBuilder::kIndirectDispatchBytes]{};
        core::Arm64TrampolineBuilder::encode_indirect_dispatch(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(head_slot)), stub);
        if (!patch_code_bytes(stub_mem, stub, sizeof(stub))) {
            return {};
        }

        // Publish the original trampoline BEFORE patching target_fn so concurrent callers are race-free.
        head_slot->store(tramp_mem, std::memory_order_release);

        uint8_t patch[core::Arm64TrampolineBuilder::kPatchBytes]{};
        core::Arm64TrampolineBuilder::encode_abs_jump(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(stub_mem)), patch);

        if (!patch_code_bytes(target_fn, patch, sizeof(patch))) {
            return {};
        }

        const uint64_t id = next_id_++;
        HookRecord rec;
        rec.strategy = core::HookStrategy::InlineCode;
        rec.inline_target = target_fn;
        rec.trampoline = tramp_mem;
        std::memcpy(rec.saved_bytes.data(), orig_bytes, sizeof(orig_bytes));
        records_.emplace(id, rec);
        return core::HookHandle{id, core::HookStrategy::InlineCode, tramp_mem};
    }

    core::HookHandle hook_inline(void* target_fn, void* replacement_fn) override {
        if (!target_fn || !replacement_fn) return {};
        const uintptr_t target_addr = reinterpret_cast<uintptr_t>(target_fn);
        if ((target_addr & 3u) != 0) return {};

        std::lock_guard lock(mutex_);

        uint8_t orig_bytes[core::Arm64TrampolineBuilder::kPatchBytes]{};
        std::memcpy(orig_bytes, target_fn, sizeof(orig_bytes));

        void* tramp_mem = alloc_trampoline_slot_locked();
        if (!tramp_mem) return {};

        const auto built = core::Arm64TrampolineBuilder::build(
            static_cast<uint64_t>(target_addr),
            orig_bytes,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tramp_mem)));
        if (!built.ok || built.trampoline_code.empty()) {
            return {};
        }

        if (!patch_code_bytes(tramp_mem, built.trampoline_code.data(), built.trampoline_code.size())) {
            return {};
        }

        uint8_t patch[core::Arm64TrampolineBuilder::kPatchBytes]{};
        core::Arm64TrampolineBuilder::encode_abs_jump(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(replacement_fn)), patch);

        if (!patch_code_bytes(target_fn, patch, sizeof(patch))) {
            return {};
        }

        const uint64_t id = next_id_++;
        HookRecord rec;
        rec.strategy = core::HookStrategy::InlineCode;
        rec.inline_target = target_fn;
        rec.trampoline = tramp_mem;
        std::memcpy(rec.saved_bytes.data(), orig_bytes, sizeof(orig_bytes));
        records_.emplace(id, rec);
        return core::HookHandle{id, core::HookStrategy::InlineCode, tramp_mem};
    }

    bool unhook(const core::HookHandle& handle) override {
        std::lock_guard lock(mutex_);
        auto it = records_.find(handle.id);
        if (it == records_.end()) return false;

        if (it->second.strategy == core::HookStrategy::VTableSlot) {
            const size_t ps = page_size();
            const uintptr_t addr = reinterpret_cast<uintptr_t>(it->second.slot);
            const uintptr_t page_start = addr & ~(static_cast<uintptr_t>(ps) - 1u);
            if (mprotect(reinterpret_cast<void*>(page_start), ps, PROT_READ | PROT_WRITE) == 0) {
                *(it->second.slot) = it->second.original;
                mprotect(reinterpret_cast<void*>(page_start), ps, PROT_READ);
            }
        } else if (it->second.strategy == core::HookStrategy::InlineCode) {
            patch_code_bytes(it->second.inline_target,
                             it->second.saved_bytes.data(),
                             it->second.saved_bytes.size());
        }
        records_.erase(it);
        return true;
    }

private:
    bool write_vtable_slot_locked(void** vtable_slot_addr, void* value) const noexcept {
        const size_t ps = page_size();
        const uintptr_t addr = reinterpret_cast<uintptr_t>(vtable_slot_addr);
        const uintptr_t page_start = addr & ~(static_cast<uintptr_t>(ps) - 1u);
        if (mprotect(reinterpret_cast<void*>(page_start), ps, PROT_READ | PROT_WRITE) != 0) {
            return false;
        }
        *vtable_slot_addr = value;
        mprotect(reinterpret_cast<void*>(page_start), ps, PROT_READ);
        return true;
    }

    size_t page_size() const noexcept {
        return page_size_;
    }

    bool patch_code_bytes(void* target, const uint8_t* bytes, size_t len) const noexcept {
        const size_t ps = page_size();
        const uintptr_t start = reinterpret_cast<uintptr_t>(target);
        const uintptr_t page_begin = start & ~(static_cast<uintptr_t>(ps) - 1u);
        const uintptr_t page_end = (start + len + ps - 1u) & ~(static_cast<uintptr_t>(ps) - 1u);
        const size_t span = static_cast<size_t>(page_end - page_begin);

        if (mprotect(reinterpret_cast<void*>(page_begin), span,
                     PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
            return false;
        }
        std::memcpy(target, bytes, len);
        mprotect(reinterpret_cast<void*>(page_begin), span, PROT_READ | PROT_EXEC);
        __builtin___clear_cache(static_cast<char*>(target), static_cast<char*>(target) + len);
        return true;
    }

    void* alloc_trampoline_slot_locked() {
        constexpr size_t kSlotSize = core::Arm64TrampolineBuilder::kMaxTrampolineBytes;
        if (trampoline_pages_.empty() || (next_slot_offset_ + kSlotSize) > page_size_) {
            void* mem = mmap(nullptr, page_size_,
                             PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) return nullptr;
            trampoline_pages_.push_back(mem);
            next_slot_offset_ = 0;
        }
        uint8_t* base = static_cast<uint8_t*>(trampoline_pages_.back());
        void* slot = base + next_slot_offset_;
        next_slot_offset_ += kSlotSize;
        return slot;
    }

    struct HookRecord {
        core::HookStrategy strategy = core::HookStrategy::VTableSlot;
        void** slot = nullptr;
        void* original = nullptr;
        void* inline_target = nullptr;
        void* trampoline = nullptr;
        std::array<uint8_t, core::Arm64TrampolineBuilder::kPatchBytes> saved_bytes{};
    };

    size_t page_size_ = static_cast<size_t>(sysconf(_SC_PAGESIZE) > 0 ? sysconf(_SC_PAGESIZE) : 4096);
    std::mutex mutex_;
    std::unordered_map<uint64_t, HookRecord> records_;
    std::vector<void*> trampoline_pages_;
    size_t next_slot_offset_ = 0;
    uint64_t next_id_ = 1;
};

class AndroidLogger final : public core::ILogger {
public:
    void log(ArkLogLevel level, std::string_view tag, std::string_view message) override {
        int prio = ANDROID_LOG_INFO;
        switch (level) {
            case ARK_LOG_TRACE: prio = ANDROID_LOG_VERBOSE; break;
            case ARK_LOG_DEBUG: prio = ANDROID_LOG_DEBUG; break;
            case ARK_LOG_INFO:  prio = ANDROID_LOG_INFO; break;
            case ARK_LOG_WARN:  prio = ANDROID_LOG_WARN; break;
            case ARK_LOG_ERROR: prio = ANDROID_LOG_ERROR; break;
        }
        std::string full_tag = "ArkModLoader/";
        full_tag.append(tag);
        std::string msg(message);
        __android_log_write(prio, full_tag.c_str(), msg.c_str());
    }
};

class AndroidStorageProvider final : public core::IStorageProvider {
public:
    explicit AndroidStorageProvider(std::string base_dir) : base_dir_(std::move(base_dir)) {}

    std::string mods_root_dir() const override { return base_dir_ + "/mods"; }
    std::string cache_dir() const override { return base_dir_ + "/cache"; }
    std::string logs_dir() const override { return base_dir_ + "/logs"; }

    bool file_exists(std::string_view host_path) const override {
        std::string p(host_path);
        struct stat st{};
        return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

private:
    std::string base_dir_;
};

class AndroidATraceSink final : public core::ITraceSink {
public:
    AndroidATraceSink() {
        void* handle = dlopen("libandroid.so", RTLD_NOW | RTLD_NOLOAD);
        if (!handle) {
            handle = dlopen("libandroid.so", RTLD_NOW);
        }
        if (!handle) return;
        is_enabled_fn_ = reinterpret_cast<IsEnabledFn>(dlsym(handle, "ATrace_isEnabled"));
        begin_fn_ = reinterpret_cast<BeginSectionFn>(dlsym(handle, "ATrace_beginSection"));
        end_fn_ = reinterpret_cast<EndSectionFn>(dlsym(handle, "ATrace_endSection"));
        available_ = (is_enabled_fn_ != nullptr && begin_fn_ != nullptr && end_fn_ != nullptr);
    }

    bool is_enabled() const noexcept override {
        return available_ && is_enabled_fn_();
    }

    void begin_section(const char* name) noexcept override {
        if (available_ && name) {
            begin_fn_(name);
        }
    }

    void end_section() noexcept override {
        if (available_) {
            end_fn_();
        }
    }

private:
    using IsEnabledFn = bool (*)();
    using BeginSectionFn = void (*)(const char*);
    using EndSectionFn = void (*)();

    IsEnabledFn is_enabled_fn_ = nullptr;
    BeginSectionFn begin_fn_ = nullptr;
    EndSectionFn end_fn_ = nullptr;
    bool available_ = false;
};

} // namespace

std::unique_ptr<core::IBinaryImage> create_elf_binary_image(std::string target_soname) {
    return std::make_unique<AndroidElfBinaryImage>(std::move(target_soname));
}

std::unique_ptr<core::IHookBackend> create_android_hook_backend() {
    return std::make_unique<AndroidHookBackend>();
}

std::unique_ptr<core::ILogger> create_android_logger() {
    return std::make_unique<AndroidLogger>();
}

std::unique_ptr<core::IStorageProvider> create_android_storage(std::string base_files_dir) {
    return std::make_unique<AndroidStorageProvider>(std::move(base_files_dir));
}

void install_android_atrace_sink() {
    static AndroidATraceSink s_sink;
    core::TraceMarker::set_sink(&s_sink);
}

} // namespace ark::android
