#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::tests {

class OfflineElf64Image final : public ark::core::IBinaryImage {
public:
    static constexpr uintptr_t kFakePureVirtual = 0xDEADBEEFCAFEBABEull;

    bool load(const std::string& path) {
        std::ifstream ifs(path, std::ios::binary | std::ios::ate);
        if (!ifs) return false;
        const auto sz = ifs.tellg();
        if (sz <= 64) return false;
        data_.resize(static_cast<size_t>(sz));
        ifs.seekg(0);
        ifs.read(reinterpret_cast<char*>(data_.data()), sz);
        if (std::memcmp(data_.data(), "\x7f""ELF", 4) != 0 || data_[4] != 2) return false;

        uint64_t e_shoff = read_u64(40);
        uint16_t e_shentsize = read_u16(58);
        uint16_t e_shnum = read_u16(60);
        uint16_t e_shstrndx = read_u16(62);

        struct Sec { uint64_t addr, off, size; };
        auto read_sec = [&](uint16_t idx) -> Sec {
            const size_t base = static_cast<size_t>(e_shoff) + static_cast<size_t>(idx) * e_shentsize;
            return {read_u64(base + 16), read_u64(base + 24), read_u64(base + 32)};
        };

        Sec shstr = read_sec(e_shstrndx);
        std::unordered_map<std::string, Sec> secs;
        for (uint16_t i = 0; i < e_shnum; ++i) {
            const size_t base = static_cast<size_t>(e_shoff) + static_cast<size_t>(i) * e_shentsize;
            uint32_t name_off = read_u32(base);
            const char* name_ptr = reinterpret_cast<const char*>(data_.data() + shstr.off + name_off);
            secs.emplace(std::string(name_ptr), read_sec(i));
        }

        if (!secs.count(".rodata") || !secs.count(".text") || !secs.count(".data.rel.ro") || !secs.count(".rela.dyn")) {
            return false;
        }

        const Sec& ro = secs[".rodata"];
        const Sec& tx = secs[".text"];
        const Sec& dr = secs[".data.rel.ro"];
        rodata_ = {".rodata", static_cast<uintptr_t>(ro.addr), data_.data() + ro.off, static_cast<size_t>(ro.size)};
        text_   = {".text", static_cast<uintptr_t>(tx.addr), data_.data() + tx.off, static_cast<size_t>(tx.size)};
        relro_  = {".data.rel.ro", static_cast<uintptr_t>(dr.addr), data_.data() + dr.off, static_cast<size_t>(dr.size)};
        if (secs.count(".plt")) {
            const Sec& pl = secs[".plt"];
            plt_ = {".plt", static_cast<uintptr_t>(pl.addr), data_.data() + pl.off, static_cast<size_t>(pl.size)};
        }

        // Parse Build-ID
        if (secs.count(".note.gnu.build-id")) {
            const Sec& nb = secs[".note.gnu.build-id"];
            uint32_t namesz = read_u32(static_cast<size_t>(nb.off));
            uint32_t descsz = read_u32(static_cast<size_t>(nb.off + 4));
            size_t desc_off = static_cast<size_t>(nb.off) + 12 + ((namesz + 3u) & ~3u);
            static constexpr char kHex[] = "0123456789abcdef";
            build_id_.clear();
            for (uint32_t i = 0; i < descsz; ++i) {
                uint8_t b = data_[desc_off + i];
                build_id_.push_back(kHex[(b >> 4) & 0xF]);
                build_id_.push_back(kHex[b & 0xF]);
            }
        }

        // Synthesize relocated relro pointers from .rela.dyn
        const Sec& rela = secs[".rela.dyn"];
        const Sec& dynsym = secs[".dynsym"];
        const Sec& dynstr = secs[".dynstr"];
        for (uint64_t off = rela.off; off + 24 <= rela.off + rela.size; off += 24) {
            uint64_t r_offset = read_u64(static_cast<size_t>(off));
            uint64_t r_info = read_u64(static_cast<size_t>(off + 8));
            int64_t r_addend = static_cast<int64_t>(read_u64(static_cast<size_t>(off + 16)));
            if (!relro_.contains_vaddr(static_cast<uintptr_t>(r_offset))) continue;

            uint32_t r_type = static_cast<uint32_t>(r_info & 0xFFFFFFFFull);
            if (r_type == 1027) { // R_AARCH64_RELATIVE
                relro_ptrs_[static_cast<uintptr_t>(r_offset)] = static_cast<uintptr_t>(r_addend);
            } else if (r_type == 257) { // R_AARCH64_ABS64
                uint64_t sym_idx = r_info >> 32;
                if (sym_idx > 0) {
                    uint32_t st_name = read_u32(static_cast<size_t>(dynsym.off + sym_idx * 24));
                    const char* sname = reinterpret_cast<const char*>(data_.data() + dynstr.off + st_name);
                    if (std::strcmp(sname, "__cxa_pure_virtual") == 0) {
                        relro_ptrs_[static_cast<uintptr_t>(r_offset)] = kFakePureVirtual;
                    }
                }
            }
        }
        return true;
    }

    std::string image_name() const override { return "libcocos2dcpp.so (offline)"; }
    std::string build_id() const override { return build_id_; }
    uintptr_t base_address() const override { return 0; }
    std::optional<ark::core::SectionView> text_section() const override { return text_; }
    std::optional<ark::core::SectionView> plt_section() const override {
        return plt_.valid() ? std::optional<ark::core::SectionView>(plt_) : std::nullopt;
    }
    std::optional<ark::core::SectionView> rodata_section() const override { return rodata_; }
    std::optional<ark::core::SectionView> relro_section() const override { return relro_; }
    void* find_exported_symbol(std::string_view sym) const override {
        if (sym == "__cxa_pure_virtual") return reinterpret_cast<void*>(kFakePureVirtual);
        return nullptr;
    }
    std::optional<uintptr_t> read_relro_pointer(uintptr_t slot_vaddr) const override {
        auto it = relro_ptrs_.find(slot_vaddr);
        if (it == relro_ptrs_.end()) return std::nullopt;
        return it->second;
    }

private:
    uint16_t read_u16(size_t o) const { uint16_t v; std::memcpy(&v, data_.data() + o, 2); return v; }
    uint32_t read_u32(size_t o) const { uint32_t v; std::memcpy(&v, data_.data() + o, 4); return v; }
    uint64_t read_u64(size_t o) const { uint64_t v; std::memcpy(&v, data_.data() + o, 8); return v; }

    std::vector<uint8_t> data_;
    std::string build_id_;
    ark::core::SectionView rodata_, text_, plt_, relro_;
    std::unordered_map<uintptr_t, uintptr_t> relro_ptrs_;
};

} // namespace ark::tests
