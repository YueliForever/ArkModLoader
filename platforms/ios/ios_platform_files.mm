#if defined(__APPLE__) && defined(__MACH__)

#include "ios_platform_internal.hpp"

#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/json.hpp"

namespace ark::ios {
namespace {

using runtime::PlatformBridgeService;

void parse_rgba_hex(const std::string& hex, CGFloat out[4],
                    CGFloat def_r, CGFloat def_g, CGFloat def_b, CGFloat def_a) {
    out[0] = def_r;
    out[1] = def_g;
    out[2] = def_b;
    out[3] = def_a;
    std::string s = hex;
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    if (s.size() != 6 && s.size() != 8) return;
    auto hex_byte = [&](size_t idx) -> int {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
        };
        const int hi = nibble(s[idx]);
        const int lo = nibble(s[idx + 1]);
        return (hi >= 0 && lo >= 0) ? ((hi << 4) | lo) : -1;
    };
    const int r = hex_byte(0);
    const int g = hex_byte(2);
    const int b = hex_byte(4);
    const int a = (s.size() == 8) ? hex_byte(6) : 255;
    if (r < 0 || g < 0 || b < 0 || a < 0) return;
    out[0] = static_cast<CGFloat>(r) / 255.0;
    out[1] = static_cast<CGFloat>(g) / 255.0;
    out[2] = static_cast<CGFloat>(b) / 255.0;
    out[3] = static_cast<CGFloat>(a) / 255.0;
}

runtime::ImageProcessResult process_image_ios_impl(const std::string& spec_json) {
    runtime::ImageProcessResult res{};
    @autoreleasepool {
        auto parsed = core::json::parse(spec_json);
        if (!parsed || !parsed->is_obj()) {
            res.error = "Invalid process_image JSON payload";
            return res;
        }
        const auto& obj = *parsed;
        const std::string src_path = json_get_string(obj, "src_path");
        const std::string dst_path = json_get_string(obj, "dst_path");
        const int32_t width = std::clamp(static_cast<int32_t>(json_get_number(obj, "width", 512)), 16, 4096);
        const int32_t height = std::clamp(static_cast<int32_t>(json_get_number(obj, "height", 512)), 16, 4096);
        const std::string fit = json_get_string(obj, "fit", "cover_crop");
        std::string format = json_get_string(obj, "format");
        const int32_t quality = std::clamp(static_cast<int32_t>(json_get_number(obj, "quality", 92)), 1, 100);
        const std::string bg_color = json_get_string(obj, "bg_color", "#000000FF");
        const uint64_t max_px = std::clamp<uint64_t>(
            static_cast<uint64_t>(json_get_number(obj, "max_input_pixels", 33554432.0)),
            256ull, 67108864ull);

        if (src_path.empty() || dst_path.empty()) {
            res.error = "src_path and dst_path are required";
            return res;
        }

        NSURL* srcUrl = [NSURL fileURLWithPath:to_ns(src_path)];
        CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)srcUrl, nil);
        if (!src) {
            res.error = "Failed to open source image";
            return res;
        }
        CFDictionaryRef props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil);
        uint64_t src_w = 0, src_h = 0;
        if (props) {
            NSNumber* wn = (__bridge NSNumber*)CFDictionaryGetValue(props, kCGImagePropertyPixelWidth);
            NSNumber* hn = (__bridge NSNumber*)CFDictionaryGetValue(props, kCGImagePropertyPixelHeight);
            src_w = wn ? wn.unsignedLongLongValue : 0;
            src_h = hn ? hn.unsignedLongLongValue : 0;
            CFRelease(props);
        }
        if (src_w == 0 || src_h == 0 || (src_w * src_h) > max_px) {
            CFRelease(src);
            res.error = "Source image dimensions invalid or exceed max_input_pixels";
            return res;
        }

        uint64_t thumb_max = static_cast<uint64_t>(std::max(width, height));
        if (fit != "contain" && fit != "stretch") {
            const double scale = std::max(static_cast<double>(width) / static_cast<double>(src_w),
                                          static_cast<double>(height) / static_cast<double>(src_h));
            thumb_max = static_cast<uint64_t>(std::ceil(static_cast<double>(std::max(src_w, src_h)) * scale));
        }
        thumb_max = std::clamp<uint64_t>(thumb_max, 16ull, std::min<uint64_t>(4096ull, std::max(src_w, src_h)));
        NSDictionary* thumbOpts = @{
            (__bridge NSString*)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
            (__bridge NSString*)kCGImageSourceCreateThumbnailWithTransform: @YES,
            (__bridge NSString*)kCGImageSourceShouldCacheImmediately: @YES,
            (__bridge NSString*)kCGImageSourceThumbnailMaxPixelSize: @(thumb_max),
        };
        CGImageRef cgImg = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)thumbOpts);
        if (!cgImg) {
            cgImg = CGImageSourceCreateImageAtIndex(src, 0, nil);
        }
        CFRelease(src);
        if (!cgImg) {
            res.error = "Failed to decode source image";
            return res;
        }

        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(
            nullptr, static_cast<size_t>(width), static_cast<size_t>(height), 8,
            static_cast<size_t>(width) * 4u, cs,
            static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) |
                static_cast<uint32_t>(kCGBitmapByteOrder32Big));
        CGColorSpaceRelease(cs);
        if (!ctx) {
            CGImageRelease(cgImg);
            res.error = "Failed to allocate CoreGraphics bitmap context";
            return res;
        }

        CGFloat bg[4];
        parse_rgba_hex(bg_color, bg, 0.0, 0.0, 0.0, 1.0);
        CGContextSetRGBFillColor(ctx, bg[0], bg[1], bg[2], bg[3]);
        CGContextFillRect(ctx, CGRectMake(0, 0, width, height));
        CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);

        const CGFloat sw = static_cast<CGFloat>(CGImageGetWidth(cgImg));
        const CGFloat sh = static_cast<CGFloat>(CGImageGetHeight(cgImg));
        const CGFloat dw = static_cast<CGFloat>(width);
        const CGFloat dh = static_cast<CGFloat>(height);
        CGRect draw_rect = CGRectMake(0, 0, dw, dh);
        if (fit == "contain") {
            const CGFloat scale = std::min(dw / sw, dh / sh);
            const CGFloat rw = sw * scale;
            const CGFloat rh = sh * scale;
            draw_rect = CGRectMake((dw - rw) * 0.5, (dh - rh) * 0.5, rw, rh);
        } else if (fit != "stretch") {
            // cover_crop
            const CGFloat scale = std::max(dw / sw, dh / sh);
            const CGFloat rw = sw * scale;
            const CGFloat rh = sh * scale;
            draw_rect = CGRectMake((dw - rw) * 0.5, (dh - rh) * 0.5, rw, rh);
        }
        CGContextDrawImage(ctx, draw_rect, cgImg);
        CGImageRelease(cgImg);

        CGImageRef outCg = CGBitmapContextCreateImage(ctx);
        CGContextRelease(ctx);
        if (!outCg) {
            res.error = "Failed to snapshot resized CGImage";
            return res;
        }

        if (format.empty()) {
            const auto ext = std::filesystem::path(dst_path).extension().string();
            if (ext == ".jpg" || ext == ".JPG" || ext == ".jpeg" || ext == ".JPEG") {
                format = "jpeg";
            } else {
                format = "png";
            }
        }
        UIImage* outUi = [UIImage imageWithCGImage:outCg];
        CGImageRelease(outCg);
        NSData* encoded = (format == "jpeg" || format == "jpg")
                              ? UIImageJPEGRepresentation(outUi, static_cast<CGFloat>(quality) / 100.0)
                              : UIImagePNGRepresentation(outUi);
        if (!encoded) {
            res.error = "Failed to encode output image";
            return res;
        }

        std::error_code ec;
        std::filesystem::path dst(dst_path);
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), ec);
        }
        NSError* writeErr = nil;
        if (![encoded writeToFile:to_ns(dst_path) options:NSDataWritingAtomic error:&writeErr]) {
            res.error = writeErr ? from_ns(writeErr.localizedDescription) : "Failed writing output image";
            return res;
        }

        res.ok = true;
        res.width = width;
        res.height = height;
        res.bytes = static_cast<uint64_t>(encoded.length);
        return res;
    }
}

runtime::ImageProcessResult render_placeholder_cover_ios_impl(const std::string& spec_json) {
    runtime::ImageProcessResult res{};
    @autoreleasepool {
        auto parsed = core::json::parse(spec_json);
        if (!parsed || !parsed->is_obj()) {
            res.error = "Invalid render_placeholder_cover JSON payload";
            return res;
        }
        const auto& obj = *parsed;
        const std::string dst_path = json_get_string(obj, "dst_path");
        const std::string title = json_get_string(obj, "title");
        const std::string subtitle = json_get_string(obj, "subtitle");
        const int32_t width = std::clamp(static_cast<int32_t>(json_get_number(obj, "width", 272)), 16, 4096);
        const int32_t height = std::clamp(static_cast<int32_t>(json_get_number(obj, "height", 360)), 16, 4096);
        const std::string top_hex = json_get_string(obj, "bg_top_color", "#2A2440");
        const std::string bot_hex = json_get_string(obj, "bg_bottom_color", "#141124");
        const std::string acc_hex = json_get_string(obj, "accent_color", "#9A7CFF");

        if (dst_path.empty()) {
            res.error = "dst_path is required";
            return res;
        }

        CGSize sz = CGSizeMake(width, height);
        UIGraphicsBeginImageContextWithOptions(sz, YES, 1.0);
        CGContextRef ctx = UIGraphicsGetCurrentContext();
        if (!ctx) {
            UIGraphicsEndImageContext();
            res.error = "Failed to create CoreGraphics image context";
            return res;
        }

        CGFloat topC[4], botC[4], accC[4];
        parse_rgba_hex(top_hex, topC, 0.16, 0.14, 0.25, 1.0);
        parse_rgba_hex(bot_hex, botC, 0.08, 0.07, 0.14, 1.0);
        parse_rgba_hex(acc_hex, accC, 0.60, 0.49, 1.0, 1.0);

        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGFloat comps[8] = {topC[0], topC[1], topC[2], topC[3], botC[0], botC[1], botC[2], botC[3]};
        CGFloat locs[2] = {0.0, 1.0};
        CGGradientRef grad = CGGradientCreateWithColorComponents(cs, comps, locs, 2);
        CGContextDrawLinearGradient(ctx, grad, CGPointMake(0, 0), CGPointMake(0, height), 0);
        CGGradientRelease(grad);
        CGColorSpaceRelease(cs);

        // Accent border & top stripe
        CGContextSetRGBFillColor(ctx, accC[0], accC[1], accC[2], 0.85);
        CGContextFillRect(ctx, CGRectMake(0, 0, width, std::max<CGFloat>(4.0, height * 0.02)));
        CGContextSetRGBStrokeColor(ctx, accC[0], accC[1], accC[2], 0.45);
        CGContextSetLineWidth(ctx, 2.0);
        CGContextStrokeRect(ctx, CGRectMake(6, 6, width - 12, height - 12));

        NSMutableParagraphStyle* para = [[NSMutableParagraphStyle alloc] init];
        para.alignment = NSTextAlignmentCenter;
        para.lineBreakMode = NSLineBreakByWordWrapping;

        const CGFloat titleSize = std::max<CGFloat>(14.0, std::min<CGFloat>(width, height) * 0.10);
        NSDictionary* titleAttrs = @{
            NSFontAttributeName: [UIFont boldSystemFontOfSize:titleSize],
            NSForegroundColorAttributeName: [UIColor whiteColor],
            NSParagraphStyleAttributeName: para,
        };
        [to_ns(title) drawInRect:CGRectMake(16, height * 0.36, width - 32, height * 0.32)
                  withAttributes:titleAttrs];

        if (!subtitle.empty()) {
            const CGFloat subSize = std::max<CGFloat>(11.0, titleSize * 0.62);
            NSDictionary* subAttrs = @{
                NSFontAttributeName: [UIFont systemFontOfSize:subSize],
                NSForegroundColorAttributeName: [UIColor colorWithWhite:0.84 alpha:1.0],
                NSParagraphStyleAttributeName: para,
            };
            [to_ns(subtitle) drawInRect:CGRectMake(16, height * 0.68, width - 32, height * 0.22)
                         withAttributes:subAttrs];
        }

        UIImage* img = UIGraphicsGetImageFromCurrentImageContext();
        UIGraphicsEndImageContext();
        NSData* png = img ? UIImagePNGRepresentation(img) : nil;
        if (!png) {
            res.error = "Failed to render placeholder cover PNG";
            return res;
        }
        std::error_code ec;
        std::filesystem::path dst(dst_path);
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), ec);
        }
        NSError* writeErr = nil;
        if (![png writeToFile:to_ns(dst_path) options:NSDataWritingAtomic error:&writeErr]) {
            res.error = writeErr ? from_ns(writeErr.localizedDescription) : "Failed writing placeholder cover";
            return res;
        }

        res.ok = true;
        res.width = width;
        res.height = height;
        res.bytes = static_cast<uint64_t>(png.length);
        return res;
    }
}

constexpr size_t kMaxPickedDepth = 10;
constexpr size_t kMaxPickedEntries = 4096;
constexpr uint64_t kMaxPickedTotalBytes = 1024ull * 1024ull * 1024ull;

bool copy_directory_confined_no_symlinks(const std::filesystem::path& src_root,
                                         const std::filesystem::path& dst_root,
                                         size_t depth,
                                         size_t& entry_count,
                                         uint64_t& total_bytes,
                                         std::string& error) {
    namespace fs = std::filesystem;
    if (depth > kMaxPickedDepth) {
        error = "Selected directory exceeds max depth limit";
        return false;
    }
    std::error_code ec;
    for (fs::directory_iterator it(src_root, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (++entry_count > kMaxPickedEntries) {
            error = "Selected directory exceeds entry count limit";
            return false;
        }
        const fs::path entry_path = it->path();
        const fs::file_status st = fs::symlink_status(entry_path, ec);
        if (ec || fs::is_symlink(st)) {
            error = "Blocked symlink inside selected directory";
            return false;
        }
        const std::string name = entry_path.filename().string();
        if (name.empty() || name == "." || name == ".." ||
            name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
            name.find('\0') != std::string::npos) {
            error = "Unsafe filename inside selected directory";
            return false;
        }
        const fs::path target = dst_root / name;
        if (fs::is_directory(st)) {
            fs::create_directory(target, ec);
            if (ec) {
                error = "Failed creating staged subdirectory: " + ec.message();
                return false;
            }
            if (!copy_directory_confined_no_symlinks(entry_path, target, depth + 1,
                                                     entry_count, total_bytes, error)) {
                return false;
            }
        } else if (fs::is_regular_file(st)) {
            const uint64_t sz = fs::file_size(entry_path, ec);
            if (ec || sz > kMaxPickedTotalBytes - total_bytes) {
                error = "Selected directory exceeds 1 GiB size safety limit";
                return false;
            }
            total_bytes += sz;
            fs::copy_file(entry_path, target, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                error = "Failed copying selected file: " + ec.message();
                return false;
            }
        }
    }
    if (ec) {
        error = "Failed traversing selected directory: " + ec.message();
        return false;
    }
    return true;
}

void copy_picked_item_to_staging(uint64_t req_id, BOOL directory_mode, NSURL* url) {
    auto st = shared_bridge_state();
    struct BusyReset {
        std::shared_ptr<IosBridgeState> state;
        ~BusyReset() {
            if (!state) return;
            std::lock_guard lock(state->mutex);
            state->picker_busy = false;
        }
    } busy_reset{st};

    std::string staging_root;
    {
        std::lock_guard lock(st->mutex);
        staging_root = st->staging_root;
    }
    if (!url) {
        if (auto target = PlatformBridgeService::acquire_callback_target())
            target->post_picker_result(req_id, false, "", "Cancelled");
        return;
    }

    const bool accessed = [url startAccessingSecurityScopedResource];
    std::string staged_path;
    std::string error;
    bool ok = false;

    @autoreleasepool {
        namespace fs = std::filesystem;
        const std::string src = from_ns(url.path);
        const fs::path src_path(src);
        const std::string leaf = src_path.filename().string();
        fs::path stage_dir =
            fs::path(staging_root) / ("tmp_pick_" + std::to_string(req_id));
        std::error_code ec;
        const fs::file_status src_st = fs::symlink_status(src_path, ec);
        if (ec || fs::is_symlink(src_st)) {
            error = "Selected item is unavailable or is a symlink";
        } else {
            fs::remove_all(stage_dir, ec);
            ec.clear();
            fs::create_directories(stage_dir, ec);
            if (ec) {
                error = "Failed to create staging directory: " + ec.message();
            } else if (directory_mode) {
                if (!fs::is_directory(src_st)) {
                    error = "Selected item is not a directory";
                } else {
                    size_t entry_count = 0;
                    uint64_t total_bytes = 0;
                    if (copy_directory_confined_no_symlinks(src_path, stage_dir, 0,
                                                            entry_count, total_bytes, error)) {
                        staged_path = stage_dir.string();
                        ok = true;
                    } else {
                        std::error_code rm_ec;
                        fs::remove_all(stage_dir, rm_ec);
                    }
                }
            } else {
                if (!fs::is_regular_file(src_st)) {
                    error = "Selected item is not a regular file";
                } else {
                    const uint64_t sz = fs::file_size(src_path, ec);
                    if (ec || sz > kMaxPickedTotalBytes) {
                        error = "Selected file exceeds 1 GiB size safety limit";
                    } else {
                        const fs::path dst = stage_dir / (leaf.empty() ? "picked.bin" : leaf);
                        fs::copy_file(src_path, dst, fs::copy_options::overwrite_existing, ec);
                        if (ec) {
                            error = "Failed copying selected file: " + ec.message();
                        } else {
                            staged_path = dst.string();
                            ok = true;
                        }
                    }
                }
            }
        }
    }

    if (accessed) {
        [url stopAccessingSecurityScopedResource];
    }
    if (auto target = PlatformBridgeService::acquire_callback_target()) {
        target->post_picker_result(req_id, ok, std::move(staged_path), std::move(error));
    }
}

} // namespace
} // namespace ark::ios

@implementation ArkIosDocumentPickerDelegate

- (void)cleanupTempExportDir {
    if (self.tempExportDirPath && self.tempExportDirPath.length > 0) {
        std::error_code ec;
        std::filesystem::remove_all(ark::ios::from_ns(self.tempExportDirPath), ec);
        self.tempExportDirPath = nil;
    }
}

- (void)documentPicker:(UIDocumentPickerViewController*)controller
didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    (void)controller;
    NSURL* first = urls.firstObject;
    const uint64_t reqId = self.requestId;
    const BOOL dirMode = self.directoryMode;
    const BOOL isExport = self.exportMode;
    void (^customDone)(BOOL, NSString*, NSString*) = self.customExportCompletion;
    self.customExportCompletion = nil;
    if (isExport) {
        [self cleanupTempExportDir];
        NSString* destStr = (first && first.path.length > 0)
                                ? first.path
                                : (first ? first.absoluteString : @"");
        if (customDone) {
            customDone(YES, destStr ?: @"", @"");
        } else if (auto target = ark::runtime::PlatformBridgeService::acquire_callback_target()) {
            target->post_picker_result(reqId, true, ark::ios::from_ns(destStr ?: @""), "");
        }
    } else {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            ark::ios::copy_picked_item_to_staging(reqId, dirMode, first);
        });
    }
    auto st = ark::ios::shared_bridge_state();
    if (st) {
        std::lock_guard lock(st->mutex);
        if (st->active_picker_delegate == self) st->active_picker_delegate = nil;
        if (isExport) st->picker_busy = false;
    }
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
    (void)controller;
    auto st = ark::ios::shared_bridge_state();
    void (^customDone)(BOOL, NSString*, NSString*) = self.customExportCompletion;
    self.customExportCompletion = nil;
    if (self.exportMode) {
        [self cleanupTempExportDir];
        if (customDone) {
            customDone(NO, @"", @"Cancelled");
        } else if (auto target = ark::runtime::PlatformBridgeService::acquire_callback_target()) {
            target->post_picker_result(self.requestId, false, "", "Cancelled");
        }
    } else if (auto target = ark::runtime::PlatformBridgeService::acquire_callback_target()) {
        target->post_picker_result(self.requestId, false, "", "Cancelled");
    }
    if (st) {
        std::lock_guard lock(st->mutex);
        if (st->active_picker_delegate == self) st->active_picker_delegate = nil;
        st->picker_busy = false;
    }
}

@end


namespace ark::ios {

using runtime::PlatformBridgeService;

void present_ios_export_file_picker(uint64_t req_id,
                                    const std::string& src_path,
                                    const std::string& suggested_name,
                                    void (^custom_completion)(BOOL ok, NSString* exportedPath, NSString* error)) {
    auto report_err = [req_id, custom_completion](const std::string& msg) {
        if (custom_completion) {
            dispatch_async(dispatch_get_main_queue(), ^{
                custom_completion(NO, @"", to_ns(msg));
            });
        } else if (auto target = PlatformBridgeService::acquire_callback_target()) {
            target->post_picker_result(req_id, false, "", msg);
        }
    };

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path src_fs(src_path);
    if (src_path.empty() || !fs::is_regular_file(src_fs, ec) || ec) {
        report_err("Source file to export does not exist");
        return;
    }

    auto st = shared_bridge_state();
    std::string staging_root;
    {
        std::lock_guard lock(st->mutex);
        if (st->picker_busy) {
            report_err("Another document picker is already active");
            return;
        }
        st->picker_busy = true;
        staging_root = st->staging_root;
        if (staging_root.empty() && !st->base_dir.empty()) {
            staging_root = (fs::path(st->base_dir) / "platform_staging").string();
        }
    }

    std::string export_path = src_path;
    std::string temp_dir_str;
    std::string clean_name = suggested_name;
    for (char& c : clean_name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\r' || c == '\n' || c == '\t' || c == '\0') {
            c = '_';
        }
    }
    if (!clean_name.empty() && clean_name != "." && clean_name != ".." &&
        clean_name != src_fs.filename().string() && !staging_root.empty()) {
        static std::atomic<uint64_t> s_export_seq{1};
        const fs::path tmp_dir =
            fs::path(staging_root) / ("tmp_export_" + std::to_string(s_export_seq.fetch_add(1)));
        fs::create_directories(tmp_dir, ec);
        if (!ec) {
            const fs::path renamed = tmp_dir / clean_name;
            fs::copy_file(src_fs, renamed, fs::copy_options::overwrite_existing, ec);
            if (!ec) {
                export_path = renamed.string();
                temp_dir_str = tmp_dir.string();
            } else {
                std::error_code rm_ec;
                fs::remove_all(tmp_dir, rm_ec);
            }
        }
    }

    dispatch_async(dispatch_get_main_queue(), ^{
        UIViewController* vc = top_view_controller();
        if (!vc) {
            {
                std::lock_guard lock(st->mutex);
                st->picker_busy = false;
            }
            if (!temp_dir_str.empty()) {
                std::error_code rm_ec;
                fs::remove_all(temp_dir_str, rm_ec);
            }
            report_err("No active UIViewController");
            return;
        }
        NSURL* fileUrl = [NSURL fileURLWithPath:to_ns(export_path)];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wunguarded-availability-new"
        UIDocumentPickerViewController* picker = nil;
        if ([UIDocumentPickerViewController instancesRespondToSelector:@selector(initForExportingURLs:asCopy:)]) {
            picker = [[UIDocumentPickerViewController alloc] initForExportingURLs:@[fileUrl] asCopy:YES];
        } else {
            picker = [[UIDocumentPickerViewController alloc] initWithURL:fileUrl
                                                                  inMode:UIDocumentPickerModeExportToService];
        }
#pragma clang diagnostic pop
        ArkIosDocumentPickerDelegate* del = [[ArkIosDocumentPickerDelegate alloc] init];
        del.requestId = req_id;
        del.directoryMode = NO;
        del.exportMode = YES;
        del.tempExportDirPath = temp_dir_str.empty() ? nil : to_ns(temp_dir_str);
        del.customExportCompletion = custom_completion;
        {
            std::lock_guard lock(st->mutex);
            st->active_picker_delegate = del;
        }
        picker.delegate = del;
        if (picker.popoverPresentationController) {
            picker.popoverPresentationController.sourceView = vc.view;
            picker.popoverPresentationController.sourceRect =
                CGRectMake(vc.view.bounds.size.width * 0.5, vc.view.bounds.size.height * 0.5, 1, 1);
        }
        [vc presentViewController:picker animated:YES completion:nil];
    });
}

void bind_ios_files_and_media_dispatch(runtime::PlatformBridgeService::JniDispatch& dispatch,
                                       const std::shared_ptr<IosBridgeState>& st) {
    dispatch.pick_directory = [st](uint64_t req_id) {
        {
            std::lock_guard lock(st->mutex);
            if (st->picker_busy) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_picker_result(req_id, false, "", "Another document picker is already active");
                }
                return;
            }
            st->picker_busy = true;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                {
                    std::lock_guard lock(st->mutex);
                    st->picker_busy = false;
                }
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_picker_result(req_id, false, "", "No active UIViewController");
                }
                return;
            }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            UIDocumentPickerViewController* picker =
                [[UIDocumentPickerViewController alloc] initWithDocumentTypes:@[@"public.folder"]
                                                                       inMode:UIDocumentPickerModeOpen];
#pragma clang diagnostic pop
            ArkIosDocumentPickerDelegate* del = [[ArkIosDocumentPickerDelegate alloc] init];
            del.requestId = req_id;
            del.directoryMode = YES;
            {
                std::lock_guard lock(st->mutex);
                st->active_picker_delegate = del;
            }
            picker.delegate = del;
            picker.allowsMultipleSelection = NO;
            if (picker.popoverPresentationController) {
                picker.popoverPresentationController.sourceView = vc.view;
                picker.popoverPresentationController.sourceRect =
                    CGRectMake(vc.view.bounds.size.width * 0.5, vc.view.bounds.size.height * 0.5, 1, 1);
            }
            [vc presentViewController:picker animated:YES completion:nil];
        });
    };

    dispatch.pick_file = [st](uint64_t req_id, const std::string& /*mime_type*/) {
        {
            std::lock_guard lock(st->mutex);
            if (st->picker_busy) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_picker_result(req_id, false, "", "Another document picker is already active");
                }
                return;
            }
            st->picker_busy = true;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                {
                    std::lock_guard lock(st->mutex);
                    st->picker_busy = false;
                }
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_picker_result(req_id, false, "", "No active UIViewController");
                }
                return;
            }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            UIDocumentPickerViewController* picker =
                [[UIDocumentPickerViewController alloc] initWithDocumentTypes:@[@"public.item", @"public.data"]
                                                                       inMode:UIDocumentPickerModeImport];
#pragma clang diagnostic pop
            ArkIosDocumentPickerDelegate* del = [[ArkIosDocumentPickerDelegate alloc] init];
            del.requestId = req_id;
            del.directoryMode = NO;
            {
                std::lock_guard lock(st->mutex);
                st->active_picker_delegate = del;
            }
            picker.delegate = del;
            picker.allowsMultipleSelection = NO;
            if (picker.popoverPresentationController) {
                picker.popoverPresentationController.sourceView = vc.view;
                picker.popoverPresentationController.sourceRect =
                    CGRectMake(vc.view.bounds.size.width * 0.5, vc.view.bounds.size.height * 0.5, 1, 1);
            }
            [vc presentViewController:picker animated:YES completion:nil];
        });
    };

    dispatch.export_file_to_directory = [](uint64_t req_id, const std::string& src_path,
                                           const std::string& suggested_name, const std::string& /*mime_type*/) {
        present_ios_export_file_picker(req_id, src_path, suggested_name, nil);
    };


    dispatch.process_image = [](uint64_t req_id, const std::string& spec_json) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            auto result = process_image_ios_impl(spec_json);
            if (auto target = PlatformBridgeService::acquire_callback_target()) {
                target->post_image_result(req_id, std::move(result));
            }
        });
    };

    dispatch.render_placeholder_cover = [](uint64_t req_id, const std::string& spec_json) {
        // UIKit text/image drawing (UIGraphicsBeginImageContextWithOptions / NSString drawInRect)
        // must run on the main thread.
        dispatch_async(dispatch_get_main_queue(), ^{
            auto result = render_placeholder_cover_ios_impl(spec_json);
            if (auto target = PlatformBridgeService::acquire_callback_target()) {
                target->post_image_result(req_id, std::move(result));
            }
        });
    };


}

core::VfsApkAssetLister make_ios_bundle_asset_lister() {
    return [](std::string_view prefix, bool recursive,
              const std::function<bool(std::string_view)>& emit) {
        if (!emit) return;
        @autoreleasepool {
            std::vector<std::filesystem::path> roots;
            roots.reserve(5);
            NSArray<NSString*>* appSupPaths =
                NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
            if (appSupPaths.firstObject && appSupPaths.firstObject.UTF8String) {
                const std::filesystem::path appSup(appSupPaths.firstObject.UTF8String);
                roots.push_back(appSup / "cb" / "active");
                roots.push_back(appSup / "cb");
            }
            NSArray<NSString*>* docPaths =
                NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
            if (docPaths.firstObject && docPaths.firstObject.UTF8String) {
                const std::filesystem::path docs(docPaths.firstObject.UTF8String);
                roots.push_back(docs / "cb" / "active");
            }
            NSString* resRoot = NSBundle.mainBundle.resourcePath;
            if (resRoot && resRoot.UTF8String) {
                roots.push_back(std::filesystem::path(resRoot.UTF8String));
            }
            if (roots.empty()) return;

            if (prefix.find('\0') != std::string_view::npos ||
                prefix.find('\\') != std::string_view::npos ||
                prefix.find(':') != std::string_view::npos) {
                return;
            }
            std::filesystem::path rel_prefix;
            if (!prefix.empty()) {
                std::string pstr(prefix);
                while (!pstr.empty() && pstr.front() == '/') pstr.erase(pstr.begin());
                for (const auto& part : std::filesystem::path(pstr)) {
                    if (part == "..") return;
                    if (part == "." || part.empty()) continue;
                    rel_prefix /= part;
                }
            }

            constexpr size_t kMaxAssetDepth = 10;
            constexpr size_t kMaxAssetCount = 8192;
            std::vector<std::string> results;
            for (const auto& root : roots) {
                if (results.size() >= kMaxAssetCount) break;
                std::error_code ec;
                const std::filesystem::path canon_root = std::filesystem::weakly_canonical(root, ec);
                if (ec || canon_root.empty() || !std::filesystem::is_directory(canon_root, ec)) {
                    continue;
                }
                const std::filesystem::path start_dir =
                    rel_prefix.empty() ? canon_root : std::filesystem::weakly_canonical(canon_root / rel_prefix, ec);
                if (ec || !std::filesystem::is_directory(start_dir, ec)) {
                    continue;
                }
                auto rit = canon_root.begin();
                auto sit = start_dir.begin();
                bool confined = true;
                for (; rit != canon_root.end(); ++rit, ++sit) {
                    if (sit == start_dir.end() || *sit != *rit) {
                        confined = false;
                        break;
                    }
                }
                if (!confined) continue;

                std::vector<std::pair<std::filesystem::path, size_t>> stack;
                stack.emplace_back(start_dir, 0);
                while (!stack.empty() && results.size() < kMaxAssetCount) {
                    auto [cur_dir, depth] = std::move(stack.back());
                    stack.pop_back();
                    std::error_code dir_ec;
                    for (std::filesystem::directory_iterator it(cur_dir, dir_ec);
                         !dir_ec && it != std::filesystem::directory_iterator();
                         it.increment(dir_ec)) {
                        if (results.size() >= kMaxAssetCount) break;
                        std::error_code st_ec;
                        const auto st = std::filesystem::symlink_status(it->path(), st_ec);
                        if (st_ec || std::filesystem::is_symlink(st)) continue;
                        if (std::filesystem::is_directory(st)) {
                            if (recursive && depth < kMaxAssetDepth) {
                                stack.emplace_back(it->path(), depth + 1);
                            }
                        } else if (std::filesystem::is_regular_file(st)) {
                            const std::string rel =
                                std::filesystem::relative(it->path(), canon_root, st_ec).generic_string();
                            if (!st_ec && !rel.empty() && rel[0] != '.') {
                                results.push_back(rel);
                            }
                        }
                    }
                }
            }
            std::sort(results.begin(), results.end());
            results.erase(std::unique(results.begin(), results.end()), results.end());
            for (const auto& rel : results) {
                if (!emit(rel)) break;
            }
        }
    };
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
