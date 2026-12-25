#if defined(__APPLE__) && defined(__MACH__)

#include "ios_platform_internal.hpp"

#import <objc/runtime.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/json.hpp"
#include "data/atomic_document_store.hpp"
#include "host/runtime_host.hpp"

namespace ark::ios {

using runtime::PlatformBridgeService;

void bind_ios_dialogs_and_ui_dispatch(runtime::PlatformBridgeService::JniDispatch& dispatch,
                                      const std::shared_ptr<IosBridgeState>& st) {
    dispatch.show_alert = [](uint64_t req_id, const std::string& title,
                               const std::string& message, const std::string& ok_label) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_dialog_result(req_id, false, "No active UIViewController");
                }
                return;
            }
            UIAlertController* ac = [UIAlertController alertControllerWithTitle:to_ns(title)
                                                                        message:to_ns(message)
                                                                 preferredStyle:UIAlertControllerStyleAlert];
            NSString* okTitle = ok_label.empty() ? @"OK" : to_ns(ok_label);
            [ac addAction:[UIAlertAction actionWithTitle:okTitle
                                                   style:UIAlertActionStyleDefault
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, true, "");
                                                     }
                                                 }]];
            [vc presentViewController:ac animated:YES completion:nil];
        });
    };

    dispatch.show_confirm = [](uint64_t req_id, const std::string& title, const std::string& message,
                                 const std::string& ok_label, const std::string& cancel_label) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_dialog_result(req_id, false, "No active UIViewController");
                }
                return;
            }
            UIAlertController* ac = [UIAlertController alertControllerWithTitle:to_ns(title)
                                                                        message:to_ns(message)
                                                                 preferredStyle:UIAlertControllerStyleAlert];
            NSString* cancelTitle = cancel_label.empty() ? @"Cancel" : to_ns(cancel_label);
            NSString* okTitle = ok_label.empty() ? @"OK" : to_ns(ok_label);
            [ac addAction:[UIAlertAction actionWithTitle:cancelTitle
                                                   style:UIAlertActionStyleCancel
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, false, "");
                                                     }
                                                 }]];
            [ac addAction:[UIAlertAction actionWithTitle:okTitle
                                                   style:UIAlertActionStyleDefault
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, true, "");
                                                     }
                                                 }]];
            [vc presentViewController:ac animated:YES completion:nil];
        });
    };

    dispatch.show_text_input = [](uint64_t req_id, const std::string& title, const std::string& hint,
                                    const std::string& initial_text, const std::string& ok_label,
                                    const std::string& cancel_label) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_dialog_result(req_id, false, "");
                }
                return;
            }
            UIAlertController* ac = [UIAlertController alertControllerWithTitle:to_ns(title)
                                                                        message:nil
                                                                 preferredStyle:UIAlertControllerStyleAlert];
            [ac addTextFieldWithConfigurationHandler:^(UITextField* tf) {
                tf.placeholder = to_ns(hint);
                tf.text = to_ns(initial_text);
            }];
            NSString* cancelTitle = cancel_label.empty() ? @"Cancel" : to_ns(cancel_label);
            NSString* okTitle = ok_label.empty() ? @"OK" : to_ns(ok_label);
            [ac addAction:[UIAlertAction actionWithTitle:cancelTitle
                                                   style:UIAlertActionStyleCancel
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, false, "");
                                                     }
                                                 }]];
            __weak UIAlertController* weakAc = ac;
            [ac addAction:[UIAlertAction actionWithTitle:okTitle
                                                   style:UIAlertActionStyleDefault
                                                 handler:^(UIAlertAction*) {
                                                     UIAlertController* strongAc = weakAc;
                                                     UITextField* tf = strongAc ? strongAc.textFields.firstObject : nil;
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, true, from_ns(tf.text));
                                                     }
                                                 }]];
            [vc presentViewController:ac animated:YES completion:nil];
        });
    };

    dispatch.show_form = [](uint64_t req_id, const std::string& title, const std::string& message,
                              const std::string& fields_json, const std::string& ok_label,
                              const std::string& cancel_label) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_dialog_result(req_id, false, "");
                }
                return;
            }
            auto parsed = core::json::parse(fields_json);
            std::vector<std::string> keys;
            UIAlertController* ac = [UIAlertController alertControllerWithTitle:to_ns(title)
                                                                        message:message.empty() ? nil : to_ns(message)
                                                                 preferredStyle:UIAlertControllerStyleAlert];
            if (parsed && parsed->is_arr()) {
                for (const auto& item : *parsed->as_arr()) {
                    if (!item.is_obj()) continue;
                    const std::string key = json_get_string(item, "key");
                    const std::string label = json_get_string(item, "label");
                    const std::string hint = json_get_string(item, "hint");
                    const std::string initial = json_get_string(item, "initial");
                    bool is_pw = false;
                    if (const auto* pv = item.find("password")) {
                        is_pw = pv->as_bool(false);
                    }
                    keys.push_back(key);
                    const std::string ph = !label.empty() ? (hint.empty() ? label : (label + " — " + hint)) : hint;
                    [ac addTextFieldWithConfigurationHandler:^(UITextField* tf) {
                        tf.placeholder = to_ns(ph);
                        tf.text = to_ns(initial);
                        tf.secureTextEntry = is_pw ? YES : NO;
                    }];
                }
            }

            NSString* cancelTitle = cancel_label.empty() ? @"Cancel" : to_ns(cancel_label);
            NSString* okTitle = ok_label.empty() ? @"OK" : to_ns(ok_label);
            [ac addAction:[UIAlertAction actionWithTitle:cancelTitle
                                                   style:UIAlertActionStyleCancel
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, false, "");
                                                     }
                                                 }]];
            __weak UIAlertController* weakAc = ac;
            [ac addAction:[UIAlertAction actionWithTitle:okTitle
                                                   style:UIAlertActionStyleDefault
                                                 handler:^(UIAlertAction*) {
                                                     UIAlertController* strongAc = weakAc;
                                                     core::json::JsonObject out;
                                                     NSArray<UITextField*>* tfs = strongAc ? strongAc.textFields : @[];
                                                     for (size_t i = 0; i < keys.size() && i < tfs.count; ++i) {
                                                         out.emplace_back(keys[i], core::json::JsonVal{from_ns(tfs[i].text)});
                                                     }
                                                     const std::string payload =
                                                         core::json::serialize(core::json::JsonVal{std::move(out)});
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, true, payload);
                                                     }
                                                 }]];
            [vc presentViewController:ac animated:YES completion:nil];
        });
    };

    dispatch.show_toast = [](const std::string& message, bool long_duration) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIWindow* win = find_key_window();
            if (!win) return;
            UILabel* lbl = [[UILabel alloc] init];
            lbl.text = to_ns(message);
            lbl.textColor = [UIColor whiteColor];
            lbl.backgroundColor = [UIColor colorWithWhite:0.08 alpha:0.84];
            lbl.font = [UIFont systemFontOfSize:14.0 weight:UIFontWeightMedium];
            lbl.textAlignment = NSTextAlignmentCenter;
            lbl.numberOfLines = 0;
            lbl.layer.cornerRadius = 10.0;
            lbl.layer.masksToBounds = YES;
            lbl.alpha = 0.0;

            const CGFloat maxW = std::max<CGFloat>(160.0, win.bounds.size.width - 64.0);
            CGSize fit = [lbl sizeThatFits:CGSizeMake(maxW - 28.0, 200.0)];
            const CGFloat w = std::min(maxW, fit.width + 28.0);
            const CGFloat h = fit.height + 16.0;
            lbl.frame = CGRectMake((win.bounds.size.width - w) * 0.5,
                                   win.bounds.size.height - h - 56.0, w, h);
            [win addSubview:lbl];

            const NSTimeInterval hold = long_duration ? 3.2 : 1.8;
            [UIView animateWithDuration:0.20 animations:^{
                lbl.alpha = 1.0;
            } completion:^(BOOL) {
                [UIView animateWithDuration:0.25 delay:hold options:UIViewAnimationOptionCurveEaseIn animations:^{
                    lbl.alpha = 0.0;
                } completion:^(BOOL) {
                    [lbl removeFromSuperview];
                }];
            }];
        });
    };


    dispatch.set_window_input_block = [st](bool block_touch, bool /*block_back*/, bool /*block_kb*/) {
        dispatch_async(dispatch_get_main_queue(), ^{
            std::lock_guard lock(st->mutex);
            if (block_touch) {
                if (!st->input_blocker) {
                    UIWindow* win = find_key_window();
                    if (!win) return;
                    UIView* blocker = [[UIView alloc] initWithFrame:win.bounds];
                    blocker.backgroundColor = [UIColor clearColor];
                    blocker.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
                    blocker.userInteractionEnabled = YES;
                    [win addSubview:blocker];
                    st->input_blocker = blocker;
                }
            } else if (st->input_blocker) {
                [st->input_blocker removeFromSuperview];
                st->input_blocker = nil;
            }
        });
    };

    // iOS does not expose Android-style hardware keycode forwarding; leave unset so
    // PlatformBridgeService::capabilities() honestly reports key_forwarding = false.

    dispatch.copy_text_to_clipboard = [](const std::string& text, std::string& err) -> bool {
        @autoreleasepool {
            NSData* bytes = [NSData dataWithBytes:text.data() length:text.size()];
            __block BOOL ok = NO;
            const bool finished = run_on_main_sync_bounded(5 * NSEC_PER_SEC, ^{
                @try {
                    [[UIPasteboard generalPasteboard] setData:bytes forPasteboardType:@"public.utf8-plain-text"];
                    ok = YES;
                } @catch (NSException* exception) {
                    (void)exception;
                }
            });
            if (!finished || !ok) {
                err = "iOS pasteboard write timed out or failed";
                return false;
            }
            return true;
        }
    };

    dispatch.share_file = [](const std::string& file_path, const std::string& /*mime*/,
                             const std::string& /*title*/, std::string& err) -> bool {
        @autoreleasepool {
            if (file_path.empty() || !std::filesystem::exists(file_path)) {
                err = "File to share does not exist";
                return false;
            }
            NSURL* fileUrl = [NSURL fileURLWithPath:to_ns(file_path)];
            dispatch_async(dispatch_get_main_queue(), ^{
                UIViewController* vc = top_view_controller();
                if (!vc) return;
                UIActivityViewController* avc =
                    [[UIActivityViewController alloc] initWithActivityItems:@[fileUrl] applicationActivities:nil];
                if (avc.popoverPresentationController) {
                    avc.popoverPresentationController.sourceView = vc.view;
                    avc.popoverPresentationController.sourceRect =
                        CGRectMake(vc.view.bounds.size.width * 0.5, vc.view.bounds.size.height * 0.5, 1, 1);
                }
                [vc presentViewController:avc animated:YES completion:nil];
            });
            return true;
        }
    };

    dispatch.open_url = [](const std::string& url_str, std::string& err) -> bool {
        @autoreleasepool {
            NSURL* nsUrl = [NSURL URLWithString:to_ns(url_str)];
            if (!nsUrl) {
                err = "Invalid URL";
                return false;
            }
            if ([NSThread isMainThread]) {
                __block BOOL completed = NO;
                __block BOOL opened = NO;
                [[UIApplication sharedApplication] openURL:nsUrl options:@{} completionHandler:^(BOOL success) {
                    opened = success;
                    completed = YES;
                }];
                NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:2.0];
                while (!completed && [deadline timeIntervalSinceNow] > 0) {
                    [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                                             beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
                }
                if (!completed || !opened) {
                    err = "Failed opening URL (target app may not be installed)";
                    return false;
                }
                return true;
            }
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            __block BOOL opened = NO;
            dispatch_async(dispatch_get_main_queue(), ^{
                [[UIApplication sharedApplication] openURL:nsUrl options:@{} completionHandler:^(BOOL success) {
                    opened = success;
                    dispatch_semaphore_signal(done);
                }];
            });
            if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC)) || !opened) {
                err = "Failed opening URL (target app may not be installed)";
                return false;
            }
            return true;
        }
    };

    dispatch.get_safe_area_insets_normalized = [st](runtime::SafeAreaInsets& out_norm) -> bool {
        auto read_on_main = [&]() -> runtime::SafeAreaInsets {
            UIWindow* win = find_key_window();
            if (!win) return {};
            const CGSize sz = win.bounds.size;
            if (sz.width <= 1.0 || sz.height <= 1.0) return {};
            const UIEdgeInsets ins = win.safeAreaInsets;
            return runtime::SafeAreaInsets{
                static_cast<float>(std::max<CGFloat>(0.0, ins.top) / sz.height),
                static_cast<float>(std::max<CGFloat>(0.0, ins.bottom) / sz.height),
                static_cast<float>(std::max<CGFloat>(0.0, ins.left) / sz.width),
                static_cast<float>(std::max<CGFloat>(0.0, ins.right) / sz.width),
            };
        };
        if ([NSThread isMainThread]) {
            const auto cur = read_on_main();
            std::lock_guard lock(st->mutex);
            st->cached_safe_area_norm = cur;
            out_norm = cur;
            return true;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            UIWindow* win = find_key_window();
            if (!win) return;
            const CGSize sz = win.bounds.size;
            if (sz.width <= 1.0 || sz.height <= 1.0) return;
            const UIEdgeInsets ins = win.safeAreaInsets;
            runtime::SafeAreaInsets fresh{
                static_cast<float>(std::max<CGFloat>(0.0, ins.top) / sz.height),
                static_cast<float>(std::max<CGFloat>(0.0, ins.bottom) / sz.height),
                static_cast<float>(std::max<CGFloat>(0.0, ins.left) / sz.width),
                static_cast<float>(std::max<CGFloat>(0.0, ins.right) / sz.width),
            };
            std::lock_guard lock(st->mutex);
            st->cached_safe_area_norm = fresh;
        });
        std::lock_guard lock(st->mutex);
        out_norm = st->cached_safe_area_norm;
        return true;
    };

}

namespace {

bool is_supported_mod_archive_name(std::string_view name) {
    std::string lower(name);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.ends_with(".amod") || lower.ends_with(".zip");
}

void write_plain_recovery_flag(const std::string& base_dir, const char* filename, const char* reason) {
    if (base_dir.empty()) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path cache_dir = fs::path(base_dir) / "cache";
    fs::create_directories(cache_dir, ec);
    const fs::path flag_path = cache_dir / filename;
    std::ofstream ofs(flag_path, std::ios::binary | std::ios::trunc);
    if (ofs) {
        ofs << (reason ? reason : "escape_hatch") << "\n";
        ofs.flush();
    }
}

void present_ios_escape_hatch_share_sheet(const std::string& zip_copy) {
    UIViewController* curVc = top_view_controller();
    if (!curVc) return;
    NSURL* fileUrl = [NSURL fileURLWithPath:to_ns(zip_copy)];
    UIActivityViewController* avc = [[UIActivityViewController alloc]
        initWithActivityItems:@[fileUrl]
        applicationActivities:nil];
    if (avc.popoverPresentationController) {
        avc.popoverPresentationController.sourceView = curVc.view;
        avc.popoverPresentationController.sourceRect = CGRectMake(
            curVc.view.bounds.size.width * 0.5,
            curVc.view.bounds.size.height * 0.5, 1, 1);
    }
    [curVc presentViewController:avc animated:YES completion:nil];
}

void present_ios_escape_hatch_export_flow(const std::string& zip_copy) {
    const std::string fname = std::filesystem::path(zip_copy).filename().string();
    present_ios_export_file_picker(
        0, zip_copy, fname,
        ^(BOOL ok, NSString* exportedPath, NSString* error) {
            UIViewController* curVc = top_view_controller();
            if (!curVc) return;
            const BOOL cancelled = [error isEqualToString:@"Cancelled"];
            NSString* title = ok
                ? @"诊断日志已导出"
                : (cancelled ? @"未选择导出目录" : @"自选目录导出失败");
            NSString* msg = ok
                ? [NSString stringWithFormat:@"已导出至自选目录:\n%@\n\n应用内路径:\n%s",
                                             exportedPath, zip_copy.c_str()]
                : [NSString stringWithFormat:@"%@\n\n应用内路径:\n%s",
                                             cancelled
                                                 ? @"已取消选择导出目录，可重新选择或使用系统分享面板。"
                                                 : (error ?: @"导出失败"),
                                             zip_copy.c_str()];
            UIAlertController* done = [UIAlertController
                alertControllerWithTitle:title
                                 message:msg
                          preferredStyle:UIAlertControllerStyleAlert];
            [done addAction:[UIAlertAction
                                actionWithTitle:ok ? @"导出到其他目录" : @"重新选择目录"
                                          style:UIAlertActionStyleDefault
                                        handler:^(UIAlertAction*) {
                                            present_ios_escape_hatch_export_flow(zip_copy);
                                        }]];
            [done addAction:[UIAlertAction
                                actionWithTitle:@"系统分享面板"
                                          style:UIAlertActionStyleDefault
                                        handler:^(UIAlertAction*) {
                                            present_ios_escape_hatch_share_sheet(zip_copy);
                                        }]];
            [done addAction:[UIAlertAction actionWithTitle:@"确定"
                                                     style:UIAlertActionStyleCancel
                                                   handler:nil]];
            [curVc presentViewController:done animated:YES completion:nil];
        });
}

void remove_inbox_copy(const std::filesystem::path& file, core::ILogger* logger) {
    std::error_code ec;
    const bool removed = std::filesystem::remove(file, ec);
    if (!logger) return;
    if (ec) logger->log(ARK_LOG_WARN, "FileHandoff",
        "Cannot remove Inbox copy '" + file.filename().string() + "': " + ec.message() +
        " (" + std::to_string(ec.value()) + ")");
    else if (removed) logger->log(ARK_LOG_INFO, "FileHandoff", "Removed Inbox copy: " + file.filename().string());
}

// Old builds copied the same Inbox ZIP into groups such as Bundle_1, Bundle_2.
// Only retire an older copy matching the last successful grouped ZIP install.
// Never use this maintenance pass to submit a package.
void clean_previous_handoffs(const std::filesystem::path& base, NSURL* launching, core::ILogger* logger) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto staging = base / "import";
    if (fs::is_directory(fs::symlink_status(staging, ec))) {
        for (fs::directory_iterator it(staging, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const auto& dir = it->path();
            if (!dir.filename().string().starts_with(".ark_handoff_") ||
                !fs::is_directory(it->symlink_status(ec))) continue;
            // After process termination these private temporary directories
            // may still hold a partial copy. Leave any unrelated files alone.
            std::error_code inner;
            for (fs::directory_iterator f(dir, inner); !inner && f != fs::directory_iterator(); f.increment(inner)) {
                if (fs::is_regular_file(f->symlink_status(inner)) &&
                    is_supported_mod_archive_name(f->path().filename().string()))
                    remove_inbox_copy(f->path(), logger);
            }
            fs::remove(dir, inner);
        }
    }
    const auto inbox = base.parent_path() / "Inbox";
    if (!fs::is_directory(fs::symlink_status(inbox, ec))) return;
    const auto receipt = base / "mods" / ".ark_last_install.dat";
    struct stat installed{};
    if (::lstat(receipt.c_str(), &installed) || !S_ISREG(installed.st_mode)) return;
    const auto doc = runtime::data::load_versioned_document(receipt, "mod_install_tx", 3);
    const auto field = [&](const char* name) {
        const auto* value = doc.payload.find(name);
        return value ? value->as_str() : std::string{};
    };
    if (!doc.ok() || field("operation") != "install" || field("source") != "zip" ||
        field("state") != "applied") return;
    const auto* entries = doc.payload.find("entries");
    if (!entries || !entries->as_arr() || entries->as_arr()->empty()) return;
    const auto* dst = entries->as_arr()->front().find("dst_dir");
    if (!dst) return;
    const auto group = fs::path(dst->as_str()).parent_path();
    if (!fs::equivalent(group.parent_path(), base / "mods", ec)) return;
    const auto name = group.filename().string();
    for (fs::directory_iterator it(inbox, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const auto& src = it->path();
        const auto stem = src.stem().string();
        if (src.extension() != ".zip" || stem.empty() || stem == from_ns(launching.lastPathComponent.stringByDeletingPathExtension))
            continue;
        if (name != stem && !(name.starts_with(stem + "_") && name.size() > stem.size() + 1 &&
            name.find_first_not_of("0123456789", stem.size() + 1) == std::string::npos)) continue;
        struct stat source{};
        if (::lstat(src.c_str(), &source) == 0 && S_ISREG(source.st_mode) &&
            source.st_ctime < installed.st_mtime) remove_inbox_copy(src, logger);
    }
}

void stage_ios_incoming_url(NSURL* url) {
    if (!url || !url.isFileURL) return;
    auto st = shared_bridge_state();
    std::string base_dir;
    core::ILogger* logger = nullptr;
    {
        std::lock_guard lock(st->mutex);
        base_dir = st->base_dir;
        logger = st->logger;
    }
    if (base_dir.empty()) return;

    const bool accessed = [url startAccessingSecurityScopedResource];
    std::string staged_path;
    @autoreleasepool {
        const std::string src_str = from_ns(url.path);
        const std::filesystem::path src(src_str);
        const std::string fname = src.filename().string();
        if (!fname.empty() && is_supported_mod_archive_name(fname)) {
            std::error_code ec;
            const std::filesystem::path import_dir = std::filesystem::path(base_dir) / "import";
            std::filesystem::create_directories(import_dir, ec);
            const auto dir = import_dir / (".ark_handoff_" + from_ns(NSUUID.UUID.UUIDString));
            if (!ec && std::filesystem::create_directory(dir, ec)) {
                const auto dst = dir / fname;
                std::filesystem::copy_file(src, dst, ec);
                if (!ec) {
                    staged_path = dst.generic_string();
                    const auto inbox = std::filesystem::path(base_dir).parent_path() / "Inbox";
                    if (std::filesystem::is_directory(std::filesystem::symlink_status(inbox, ec)) &&
                        std::filesystem::equivalent(src.parent_path(), inbox, ec))
                        remove_inbox_copy(src, logger);
                } else {
                    std::error_code cleanup_ec;
                    std::filesystem::remove(dst, cleanup_ec);
                    std::filesystem::remove(dir, cleanup_ec);
                }
            }
            if (staged_path.empty() && ec && logger)
                logger->log(ARK_LOG_ERROR, "FileHandoff", "Cannot stage '" + fname + "': " + ec.message());
        }
    }
    if (accessed) {
        [url stopAccessingSecurityScopedResource];
    }
    if (!staged_path.empty()) {
        if (auto* host = runtime::RuntimeHost::active_instance()) {
            host->notify_external_archive_dropped(staged_path);
        }
    }
}

// UIKit can report one cold Open-In via both launch options and openURL.
// Keep the URL only until openURL or the first activation consumes it. Never
// infer an Open-In from files left in Documents/Inbox by an earlier session.
NSURL* pending_launch_archive = nil; // Main thread only.

bool is_archive_url(NSURL* url) {
    return url.isFileURL && is_supported_mod_archive_name(from_ns(url.lastPathComponent));
}

void receive_archive(NSURL* url) {
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        stage_ios_incoming_url(url);
    });
}

void refresh_ios_safe_area_cache() {
    auto st = shared_bridge_state();
    UIWindow* win = find_key_window();
    if (!win) return;
    const CGSize sz = win.bounds.size;
    if (sz.width <= 1.0 || sz.height <= 1.0) return;
    const UIEdgeInsets ins = win.safeAreaInsets;
    runtime::SafeAreaInsets fresh{
        static_cast<float>(std::max<CGFloat>(0.0, ins.top) / sz.height),
        static_cast<float>(std::max<CGFloat>(0.0, ins.bottom) / sz.height),
        static_cast<float>(std::max<CGFloat>(0.0, ins.left) / sz.width),
        static_cast<float>(std::max<CGFloat>(0.0, ins.right) / sz.width),
    };
    std::lock_guard lock(st->mutex);
    st->cached_safe_area_norm = fresh;
}

typedef BOOL (*ArkIosOpenUrlImp)(id, SEL, UIApplication*, NSURL*, NSDictionary*);
ArkIosOpenUrlImp g_orig_open_url_imp = nullptr;

BOOL ark_swizzled_app_open_url(id self, SEL _cmd, UIApplication* app, NSURL* url, NSDictionary* options) {
    if (is_archive_url(url)) {
        if ([pending_launch_archive.URLByStandardizingPath isEqual:url.URLByStandardizingPath])
            pending_launch_archive = nil;
        receive_archive(url);
        return YES;
    }
    if (g_orig_open_url_imp) {
        return g_orig_open_url_imp(self, _cmd, app, url, options);
    }
    return NO;
}

void install_ios_open_url_swizzle() {
    auto st = shared_bridge_state();
    {
        std::lock_guard lock(st->mutex);
        if (st->open_url_swizzled) return;
    }
    id<UIApplicationDelegate> del = [UIApplication sharedApplication].delegate;
    if (!del) return;
    Class cls = object_getClass(del);
    if (!cls) return;
    SEL sel = @selector(application:openURL:options:);
    Method orig = class_getInstanceMethod(cls, sel);
    if (orig) {
        g_orig_open_url_imp = reinterpret_cast<ArkIosOpenUrlImp>(method_getImplementation(orig));
        const char* types = method_getTypeEncoding(orig) ?: "B@:@@@";
        // Prefer adding directly on the delegate subclass so we never mutate an inherited superclass Method.
        if (!class_addMethod(cls, sel, reinterpret_cast<IMP>(&ark_swizzled_app_open_url), types)) {
            method_setImplementation(orig, reinterpret_cast<IMP>(&ark_swizzled_app_open_url));
        }
    } else {
        class_addMethod(cls, sel, reinterpret_cast<IMP>(&ark_swizzled_app_open_url), "B@:@@@");
    }
    std::lock_guard lock(st->mutex);
    st->open_url_swizzled = true;
}

} // namespace
} // namespace ark::ios

@interface ArkIosEscapeHatchCoordinator : NSObject <UIGestureRecognizerDelegate>
@property (nonatomic, weak) UIWindow* attachedWindow;
@property (nonatomic, strong) UILongPressGestureRecognizer* threeFingerPress;
@property (nonatomic, strong) UITapGestureRecognizer* cornerTap;
@property (nonatomic, assign) NSInteger cornerTapCount;
@property (nonatomic, assign) NSTimeInterval lastCornerTapTime;
@property (nonatomic, assign) BOOL armed;
@end

@implementation ArkIosEscapeHatchCoordinator

- (BOOL)gestureRecognizer:(UIGestureRecognizer*)gestureRecognizer
    shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer*)otherGestureRecognizer {
    (void)gestureRecognizer;
    (void)otherGestureRecognizer;
    return YES;
}

- (void)armOnKeyWindowWithRetry:(NSInteger)attemptsLeft {
    UIWindow* win = ark::ios::find_key_window();
    if (!win) {
        if (attemptsLeft > 0) {
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.15 * NSEC_PER_SEC)),
                           dispatch_get_main_queue(), ^{
                               [self armOnKeyWindowWithRetry:attemptsLeft - 1];
                           });
        }
        return;
    }

    ark::ios::refresh_ios_safe_area_cache();
    ark::ios::install_ios_open_url_swizzle();

    if (self.attachedWindow == win && self.armed) return;
    self.attachedWindow = win;
    self.armed = YES;
    self.cornerTapCount = 0;
    self.lastCornerTapTime = 0;

    UILongPressGestureRecognizer* lp =
        [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(handleThreeFingerPress:)];
    lp.numberOfTouchesRequired = 3;
    lp.minimumPressDuration = 1.2;
    lp.cancelsTouchesInView = NO;
    lp.delaysTouchesBegan = NO;
    lp.delegate = self;
    [win addGestureRecognizer:lp];
    self.threeFingerPress = lp;

    UITapGestureRecognizer* tap =
        [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleCornerTap:)];
    tap.numberOfTapsRequired = 1;
    tap.cancelsTouchesInView = NO;
    tap.delaysTouchesBegan = NO;
    tap.delegate = self;
    [win addGestureRecognizer:tap];
    self.cornerTap = tap;

    // Auto-disarm after the 3-second startup window so gameplay touches are completely untouched.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(3.0 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                       [self disarm];
                   });
}

- (void)disarm {
    self.armed = NO;
    if (self.threeFingerPress && self.threeFingerPress.view) {
        [self.threeFingerPress.view removeGestureRecognizer:self.threeFingerPress];
    }
    if (self.cornerTap && self.cornerTap.view) {
        [self.cornerTap.view removeGestureRecognizer:self.cornerTap];
    }
    self.threeFingerPress = nil;
    self.cornerTap = nil;
}

- (void)handleThreeFingerPress:(UILongPressGestureRecognizer*)gr {
    if (!self.armed || gr.state != UIGestureRecognizerStateBegan) return;
    [self triggerEscapeHatch];
}

- (void)handleCornerTap:(UITapGestureRecognizer*)gr {
    if (!self.armed || gr.state != UIGestureRecognizerStateEnded) return;
    UIWindow* win = self.attachedWindow;
    if (!win) return;
    const CGPoint pt = [gr locationInView:win];
    const UIEdgeInsets ins = win.safeAreaInsets;
    const CGFloat x0 = ins.left;
    const CGFloat y0 = ins.top;
    if (pt.x < x0 || pt.x > x0 + 120.0 || pt.y < y0 || pt.y > y0 + 120.0) {
        self.cornerTapCount = 0;
        return;
    }
    const NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    if (self.lastCornerTapTime > 0 && (now - self.lastCornerTapTime) > 1.8) {
        self.cornerTapCount = 0;
    }
    self.lastCornerTapTime = now;
    self.cornerTapCount += 1;
    if (self.cornerTapCount >= 5) {
        self.cornerTapCount = 0;
        [self triggerEscapeHatch];
    }
}

- (void)triggerEscapeHatch {
    auto st = ark::ios::shared_bridge_state();
    std::string base_dir;
    {
        std::lock_guard lock(st->mutex);
        if (st->escape_hatch_triggered) return;
        st->escape_hatch_triggered = true;
        base_dir = st->base_dir;
    }
    [self disarm];

    UIViewController* vc = ark::ios::top_view_controller();
    if (!vc) return;

    UIAlertController* ac = [UIAlertController
        alertControllerWithTitle:@"ArkModLoader 安全恢复面板"
                         message:@"已触发启动期主动恢复（不依赖游戏引擎与 Lua）。请选择恢复操作："
                  preferredStyle:UIAlertControllerStyleAlert];

    auto schedule_exit = ^(NSString* msg) {
        UIAlertController* done = [UIAlertController alertControllerWithTitle:@"恢复操作已就绪"
                                                                      message:msg
                                                               preferredStyle:UIAlertControllerStyleAlert];
        [done addAction:[UIAlertAction actionWithTitle:@"立即关闭应用"
                                                 style:UIAlertActionStyleDestructive
                                               handler:^(UIAlertAction*) {
                                                   _exit(0);
                                               }]];
        [vc presentViewController:done animated:YES completion:nil];
    };

    [ac addAction:[UIAlertAction
                      actionWithTitle:@"本次以安全模式重启"
                                style:UIAlertActionStyleDefault
                              handler:^(UIAlertAction*) {
                                  bool ok = false;
                                  if (auto* host = ark::runtime::RuntimeHost::active_instance()) {
                                      ok = host->execute_escape_hatch_action(
                                                   ark::runtime::EscapeHatchAction::SafeModeRestart)
                                               .ok;
                                  }
                                  if (!ok) {
                                      ark::ios::write_plain_recovery_flag(
                                          base_dir, "force_safe_mode.flag", "iOS UIKit escape hatch");
                                  }
                                  schedule_exit(@"已写入一次性安全模式标志。关闭后请重新打开游戏，本次将跳过全部用户 Mod。");
                              }]];

    [ac addAction:[UIAlertAction
                      actionWithTitle:@"禁用最近安装/修改的 Mod 并重启"
                                style:UIAlertActionStyleDefault
                              handler:^(UIAlertAction*) {
                                  std::string detail = "已预约禁用最近修改的 Mod";
                                  bool ok = false;
                                  if (auto* host = ark::runtime::RuntimeHost::active_instance()) {
                                      auto res = host->execute_escape_hatch_action(
                                          ark::runtime::EscapeHatchAction::DisableRecentModAndRestart);
                                      ok = res.ok;
                                      if (!res.detail.empty()) detail = res.detail;
                                  }
                                  if (!ok) {
                                      ark::ios::write_plain_recovery_flag(
                                          base_dir, "disable_recent_mod.flag", "iOS UIKit escape hatch");
                                  }
                                  schedule_exit([NSString stringWithFormat:@"%s。关闭后请重新打开游戏。", detail.c_str()]);
                              }]];

    [ac addAction:[UIAlertAction
                      actionWithTitle:@"导出崩溃与启动日志"
                                style:UIAlertActionStyleDefault
                              handler:^(UIAlertAction*) {
                                  std::string zip_path;
                                  std::string detail = "无法导出日志（运行时未就绪）";
                                  if (auto* host = ark::runtime::RuntimeHost::active_instance()) {
                                      auto res = host->execute_escape_hatch_action(
                                          ark::runtime::EscapeHatchAction::ExportLogs);
                                      if (res.ok) {
                                          zip_path = res.artifact_path;
                                          detail = res.detail;
                                      } else if (!res.detail.empty()) {
                                          detail = res.detail;
                                      }
                                  }
                                  if (!zip_path.empty()) {
                                      ark::ios::present_ios_escape_hatch_export_flow(zip_path);
                                  } else {
                                      UIAlertController* err = [UIAlertController
                                          alertControllerWithTitle:@"日志导出"
                                                           message:ark::ios::to_ns(detail)
                                                    preferredStyle:UIAlertControllerStyleAlert];
                                      [err addAction:[UIAlertAction actionWithTitle:@"好"
                                                                              style:UIAlertActionStyleCancel
                                                                            handler:nil]];
                                      [vc presentViewController:err animated:YES completion:nil];
                                  }
                              }]];

    [ac addAction:[UIAlertAction actionWithTitle:@"取消"
                                           style:UIAlertActionStyleCancel
                                         handler:^(UIAlertAction*) {
                                             std::lock_guard lock(st->mutex);
                                             st->escape_hatch_triggered = false;
                                         }]];

    [vc presentViewController:ac animated:YES completion:nil];
}

@end

namespace ark::ios {

void install_ios_startup_escape_hatch_and_handoff(const std::string& base_dir) {
    auto st = shared_bridge_state();
    {
        std::lock_guard lock(st->mutex);
        st->base_dir = base_dir;
        if (st->escape_hatch_installed) return;
        st->escape_hatch_installed = true;
    }
    static ArkIosEscapeHatchCoordinator* s_coordinator = nil;
    // Register before the first main-queue turn, even if no window exists yet.
    [[NSNotificationCenter defaultCenter]
        addObserverForName:UIApplicationDidFinishLaunchingNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification* note) {
                    NSURL* url = note.userInfo[UIApplicationLaunchOptionsURLKey];
                    core::ILogger* logger = nullptr;
                    {
                        std::lock_guard lock(st->mutex);
                        logger = st->logger;
                    }
                    clean_previous_handoffs(st->base_dir, url, logger);
                    install_ios_open_url_swizzle();
                    if (is_archive_url(url)) pending_launch_archive = url;
                }];
    [[NSNotificationCenter defaultCenter]
        addObserverForName:UIApplicationDidBecomeActiveNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification*) {
                    refresh_ios_safe_area_cache();
                    install_ios_open_url_swizzle();
                    NSURL* url = pending_launch_archive;
                    pending_launch_archive = nil;
                    if (url) receive_archive(url);
                }];
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!s_coordinator) {
            s_coordinator = [[ArkIosEscapeHatchCoordinator alloc] init];
        }
        [s_coordinator armOnKeyWindowWithRetry:40];
        [[NSNotificationCenter defaultCenter]
            addObserverForName:UIDeviceOrientationDidChangeNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification*) {
                        refresh_ios_safe_area_cache();
                    }];
    });
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
