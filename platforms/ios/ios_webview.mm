#if defined(__APPLE__) && defined(__MACH__)

#include "ios_webview.hpp"
#include "ios_platform_internal.hpp"

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <WebKit/WebKit.h>
#include <objc/message.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "webview_service/webview_service.hpp"

@interface ArkIosWebViewDelegate : NSObject <WKURLSchemeHandler, WKNavigationDelegate, WKScriptMessageHandler>
@property (nonatomic, assign) uint64_t handle;
@property (nonatomic, weak) UIView* scrimView;
@property (nonatomic, weak) WKWebView* webView;
@property (nonatomic, assign) BOOL revealed;
@property (nonatomic, assign) BOOL revealedEventSent;
@property (nonatomic, assign) BOOL desiredVisible;
@property (nonatomic, assign) BOOL consumeTouches;
@property (nonatomic, assign) BOOL paused;
@property (nonatomic, assign) BOOL backdropDismiss;
@property (nonatomic, assign) BOOL transparent;
@property (nonatomic, copy) void (^onTerminateCleanup)(uint64_t handle);
- (void)emitRevealedOnce;
- (void)revealIfNeeded;
- (void)handleBackdropTap:(UITapGestureRecognizer*)gr;
@end

namespace ark::ios {
namespace {
void ensure_ios_audio_session_mixable();
void push_ios_safe_area_to_webview(WKWebView* wv, UIView* refView);
} // namespace
} // namespace ark::ios

@implementation ArkIosWebViewDelegate

- (void)emitRevealedOnce {
    if (self.revealedEventSent || !self.revealed || !self.desiredVisible || !self.webView) return;
    self.revealedEventSent = YES;
    WKWebView* wv = self.webView;
    ark::ios::push_ios_safe_area_to_webview(wv, self.scrimView ?: wv);
    ark::ios::ensure_ios_audio_session_mixable();
    NSString* revealJs = @"window.__arkWebReceive && window.__arkWebReceive({type:'event',event:'ark:revealed',payload:{}});";
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.055 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                       if (self.webView) {
                           ark::ios::push_ios_safe_area_to_webview(self.webView, self.scrimView ?: self.webView);
                           [self.webView evaluateJavaScript:revealJs completionHandler:nil];
                       }
                   });
}

- (void)revealIfNeeded {
    if (self.revealed || !self.webView) return;
    self.revealed = YES;
    WKWebView* wv = self.webView;
    UIView* scrim = self.scrimView;
    wv.alpha = 1.0;
    ark::ios::push_ios_safe_area_to_webview(wv, scrim ?: wv);
    ark::ios::ensure_ios_audio_session_mixable();
    if (!self.desiredVisible) {
        if (scrim) {
            scrim.alpha = 0.0;
            scrim.userInteractionEnabled = NO;
        }
        return;
    }
    if (scrim) {
        scrim.userInteractionEnabled = (!self.paused && self.consumeTouches) ? YES : NO;
        if (self.transparent) {
            scrim.alpha = 1.0;
            [self emitRevealedOnce];
        } else {
            [UIView animateWithDuration:0.14 animations:^{
                scrim.alpha = 1.0;
            } completion:^(BOOL) {
                [self emitRevealedOnce];
            }];
        }
    } else {
        [self emitRevealedOnce];
    }
}

- (void)handleBackdropTap:(UITapGestureRecognizer*)gr {
    if (!self.backdropDismiss || !self.scrimView || !self.webView) return;
    CGPoint pt = [gr locationInView:self.scrimView];
    UIView* card = self.webView.superview;
    if (card && card != self.scrimView && CGRectContainsPoint(card.frame, pt)) {
        return;
    }
    const uint64_t h = self.handle;
    if (auto svc = ark::runtime::WebViewService::acquire_callback_target()) {
        svc->post_closed(h, "backdrop_dismiss");
    }
}

- (void)webView:(WKWebView*)webView startURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask {
    (void)webView;
    NSURL* url = urlSchemeTask.request.URL;
    const std::string urlStr = ark::ios::from_ns(url.absoluteString ?: @"");

    ark::runtime::WebViewAssetResponse resp;
    if (auto svc = ark::runtime::WebViewService::acquire_callback_target()) {
        resp = svc->resolve_asset(self.handle, urlStr);
    } else {
        resp.status_code = 503;
        resp.mime_type = "text/plain; charset=utf-8";
        resp.csp_header = ark::runtime::WebViewService::strict_csp_header();
        resp.body = "WebViewService unavailable";
    }

    NSMutableDictionary<NSString*, NSString*>* headers = [NSMutableDictionary dictionary];
    headers[@"Content-Type"] = ark::ios::to_ns(resp.mime_type);
    if (!resp.csp_header.empty()) {
        headers[@"Content-Security-Policy"] = ark::ios::to_ns(resp.csp_header);
    }
    headers[@"Cache-Control"] = @"no-store";
    headers[@"X-Content-Type-Options"] = @"nosniff";
    headers[@"X-Frame-Options"] = @"DENY";

    NSHTTPURLResponse* httpResp =
        [[NSHTTPURLResponse alloc] initWithURL:url
                                    statusCode:resp.status_code
                                   HTTPVersion:@"HTTP/1.1"
                                  headerFields:headers];
    NSData* data = [NSData dataWithBytes:resp.body.data() length:resp.body.size()];
    @try {
        [urlSchemeTask didReceiveResponse:httpResp];
        [urlSchemeTask didReceiveData:data];
        [urlSchemeTask didFinish];
    } @catch (NSException*) {
    }
}

- (void)webView:(WKWebView*)webView stopURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask {
    (void)webView;
    (void)urlSchemeTask;
}

- (void)webView:(WKWebView*)webView
decidePolicyForNavigationAction:(WKNavigationAction*)navigationAction
decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
    (void)webView;
    NSURL* url = navigationAction.request.URL;
    NSString* scheme = url.scheme.lowercaseString ?: @"";
    if ([scheme isEqualToString:@"ark-mod"] || [url.absoluteString isEqualToString:@"about:blank"]) {
        decisionHandler(WKNavigationActionPolicyAllow);
    } else {
        decisionHandler(WKNavigationActionPolicyCancel);
    }
}

- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation {
    (void)webView;
    (void)navigation;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.30 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                       [self revealIfNeeded];
                   });
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView*)webView {
    const uint64_t h = self.handle;
    if (webView) {
        [webView stopLoading];
        [webView.configuration.userContentController removeScriptMessageHandlerForName:@"arkNativeBridge"];
        webView.navigationDelegate = nil;
        [webView removeFromSuperview];
    }
    if (self.scrimView) {
        [self.scrimView removeFromSuperview];
    }
    if (self.onTerminateCleanup) {
        self.onTerminateCleanup(h);
    }
    if (auto svc = ark::runtime::WebViewService::acquire_callback_target()) {
        svc->post_render_process_gone(h, true);
    }
}

- (void)userContentController:(WKUserContentController*)userContentController
      didReceiveScriptMessage:(WKScriptMessage*)message {
    (void)userContentController;
    if (![message.body isKindOfClass:[NSString class]]) return;
    NSString* body = (NSString*)message.body;
    NSData* data = [body dataUsingEncoding:NSUTF8StringEncoding];
    if (data) {
        id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
        if ([parsed isKindOfClass:[NSDictionary class]]) {
            id typeVal = [(NSDictionary*)parsed objectForKey:@"type"];
            if ([typeVal isKindOfClass:[NSString class]] && [(NSString*)typeVal isEqualToString:@"ready"]) {
                [self revealIfNeeded];
            }
        }
    }
    const std::string raw = ark::ios::from_ns(body);
    if (auto svc = ark::runtime::WebViewService::acquire_callback_target()) {
        svc->post_js_message(self.handle, raw);
    }
}

@end

namespace ark::ios {

namespace {

struct IosWebViewSlot {
    UIView* scrim = nil;
    WKWebView* webView = nil;
    ArkIosWebViewDelegate* delegate = nil;
    NSString* entryUrl = nil;
};

struct IosWebViewManagerState {
    std::mutex mutex;
    std::unordered_map<uint64_t, IosWebViewSlot> slots;
    std::unordered_set<uint64_t> closed_before_open;
    WKContentRuleList* offlineRuleList = nil;
    bool ruleCompileStarted = false;
    bool ruleCompileDone = false;
    std::vector<std::function<void(WKContentRuleList*)>> pendingRuleWaiters;
};

void compile_offline_content_rules_once(const std::shared_ptr<IosWebViewManagerState>& st) {
    {
        std::lock_guard lock(st->mutex);
        if (st->ruleCompileStarted) return;
        st->ruleCompileStarted = true;
    }
    auto finish_compile = [st](WKContentRuleList* list) {
        std::vector<std::function<void(WKContentRuleList*)>> waiters;
        {
            std::lock_guard lock(st->mutex);
            st->offlineRuleList = list;
            st->ruleCompileDone = true;
            waiters.swap(st->pendingRuleWaiters);
        }
        if (!waiters.empty()) {
            dispatch_async(dispatch_get_main_queue(), ^{
                for (auto& fn : waiters) {
                    if (fn) fn(list);
                }
            });
        }
    };
    Class storeCls = NSClassFromString(@"WKContentRuleListStore");
    if (!storeCls) {
        finish_compile(nil);
        return;
    }
    WKContentRuleListStore* store = [storeCls defaultStore];
    if (!store) {
        finish_compile(nil);
        return;
    }

    NSString* rulesJson =
        @"[{\"trigger\":{\"url-filter\":\"^(http|https|ws|wss)://\"},\"action\":{\"type\":\"block\"}}]";
    [store compileContentRuleListForIdentifier:@"ark.webview.offline.block"
                        encodedContentRuleList:rulesJson
                             completionHandler:^(WKContentRuleList* list, NSError* error) {
                                 (void)error;
                                 finish_compile(list);
                             }];
}

std::mutex g_ios_safe_area_mutex;
runtime::WebViewSafeAreaInsets g_ios_cached_safe_area{};
std::atomic<bool> g_ios_audio_observer_installed{false};

// Dynamically configure AVAudioSession via Objective-C runtime (adds ZERO extra LC_LOAD_DYLIB
// dependencies!) with Playback + MixWithOthers so WKWebView WebAudio NEVER interrupts/suspends
// Arcaea's FMOD CoreAudio output and iPhone Ring/Silent switch does not silence game audio.
void ensure_ios_audio_session_mixable() {
    @autoreleasepool {
        Class cls = NSClassFromString(@"AVAudioSession");
        if (!cls) return;
        SEL sharedSel = NSSelectorFromString(@"sharedInstance");
        if (![cls respondsToSelector:sharedSel]) return;
        id session = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(cls, sharedSel);
        if (!session) return;

        // AVAudioSessionCategoryPlayback = @"AVAudioSessionCategoryPlayback"
        // AVAudioSessionCategoryOptionMixWithOthers = (1 << 0) = 1
        SEL setCatOptsSel = NSSelectorFromString(@"setCategory:withOptions:error:");
        if ([session respondsToSelector:setCatOptsSel]) {
            NSError* err = nil;
            reinterpret_cast<BOOL (*)(id, SEL, NSString*, NSUInteger, NSError**)>(objc_msgSend)(
                session, setCatOptsSel, @"AVAudioSessionCategoryPlayback", static_cast<NSUInteger>(1), &err);
        }
        SEL setActiveSel = NSSelectorFromString(@"setActive:error:");
        if ([session respondsToSelector:setActiveSel]) {
            NSError* err = nil;
            reinterpret_cast<BOOL (*)(id, SEL, BOOL, NSError**)>(objc_msgSend)(
                session, setActiveSel, YES, &err);
        }
    }
}

void install_ios_audio_interruption_observer_once() {
    bool expected = false;
    if (!g_ios_audio_observer_installed.compare_exchange_strong(expected, true)) return;
    ensure_ios_audio_session_mixable();
    [NSNotificationCenter.defaultCenter
        addObserverForName:@"AVAudioSessionInterruptionNotification"
                    object:nil
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification* note) {
                    NSNumber* typeVal = note.userInfo[@"AVAudioSessionInterruptionTypeKey"];
                    // AVAudioSessionInterruptionTypeEnded == 0
                    if (typeVal && typeVal.unsignedIntegerValue == 0) {
                        ensure_ios_audio_session_mixable();
                    }
                }];
}

runtime::WebViewSafeAreaInsets sample_and_cache_safe_area_main(UIView* refView) {
    runtime::WebViewSafeAreaInsets out{};
    UIWindow* win = refView ? refView.window : nil;
    if (!win) win = find_key_window();
    UIView* basis = win ? static_cast<UIView*>(win) : refView;
    if (!basis) return out;
    const CGSize sz = basis.bounds.size;
    if (sz.width <= 1.0 || sz.height <= 1.0) return out;
    const UIEdgeInsets ins = basis.safeAreaInsets;
    out.top = static_cast<float>(std::clamp(static_cast<double>(std::max<CGFloat>(0.0, ins.top) / sz.height), 0.0, 0.45));
    out.bottom = static_cast<float>(std::clamp(static_cast<double>(std::max<CGFloat>(0.0, ins.bottom) / sz.height), 0.0, 0.45));
    out.left = static_cast<float>(std::clamp(static_cast<double>(std::max<CGFloat>(0.0, ins.left) / sz.width), 0.0, 0.45));
    out.right = static_cast<float>(std::clamp(static_cast<double>(std::max<CGFloat>(0.0, ins.right) / sz.width), 0.0, 0.45));
    {
        std::lock_guard lock(g_ios_safe_area_mutex);
        g_ios_cached_safe_area = out;
    }
    return out;
}

void push_ios_safe_area_to_webview(WKWebView* wv, UIView* refView) {
    if (!wv) return;
    UIWindow* win = (refView && refView.window) ? refView.window : (wv.window ?: find_key_window());
    UIView* basis = win ? static_cast<UIView*>(win) : (refView ?: wv);
    if (!basis) return;
    (void)sample_and_cache_safe_area_main(basis);
    const UIEdgeInsets ins = basis.safeAreaInsets;
    char js[320]{};
    std::snprintf(js, sizeof(js),
                  "(function(){var st=document.documentElement&&document.documentElement.style;if(!st)return;"
                  "st.setProperty('--ark-safe-top','%.1fpx');"
                  "st.setProperty('--ark-safe-bottom','%.1fpx');"
                  "st.setProperty('--ark-safe-left','%.1fpx');"
                  "st.setProperty('--ark-safe-right','%.1fpx');})();",
                  static_cast<double>(std::max<CGFloat>(0.0, ins.top)),
                  static_cast<double>(std::max<CGFloat>(0.0, ins.bottom)),
                  static_cast<double>(std::max<CGFloat>(0.0, ins.left)),
                  static_cast<double>(std::max<CGFloat>(0.0, ins.right)));
    [wv evaluateJavaScript:to_ns(js) completionHandler:nil];
}

bool read_confined_ios_media_from_root(const std::filesystem::path& root_dir,
                                       std::string_view rel_path,
                                       std::string& out_bytes) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path base = fs::weakly_canonical(root_dir, ec);
    if (ec || base.empty() || !fs::is_directory(base, ec)) return false;
    const fs::path candidate = fs::canonical(base / fs::path(std::string(rel_path)), ec);
    if (ec || !fs::is_regular_file(candidate, ec)) return false;

    auto bit = base.begin();
    auto cit = candidate.begin();
    for (; bit != base.end(); ++bit, ++cit) {
        if (cit == candidate.end() || *cit != *bit) return false;
    }
    const auto sz = fs::file_size(candidate, ec);
    if (ec || sz > runtime::WebViewService::kMaxVfsMediaBytes) return false;
    std::ifstream ifs(candidate, std::ios::binary);
    if (!ifs) return false;
    out_bytes.resize(static_cast<size_t>(sz));
    if (sz > 0 && !ifs.read(out_bytes.data(), static_cast<std::streamsize>(sz))) {
        out_bytes.clear();
        return false;
    }
    return true;
}

bool read_ios_bundle_media_asset(std::string_view rel_path, std::string& out_bytes) {
    @autoreleasepool {
        namespace fs = std::filesystem;
        std::vector<fs::path> roots;
        roots.reserve(6);

        // Arcaea 7.x on iOS extracts its active Content Bundle (all official pack covers, song jackets,
        // charts, and audio) into `Library/Application Support/cb/active/`. Check those container roots
        // BEFORE `NSBundle.mainBundle.resourcePath` so WebView covers & jackets load 100% on iOS!
        NSArray<NSString*>* appSupPaths =
            NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
        if (appSupPaths.firstObject && appSupPaths.firstObject.UTF8String) {
            const fs::path appSup(appSupPaths.firstObject.UTF8String);
            roots.push_back(appSup / "cb" / "active");
            roots.push_back(appSup / "cb");
        }
        NSArray<NSString*>* docPaths =
            NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        if (docPaths.firstObject && docPaths.firstObject.UTF8String) {
            const fs::path docs(docPaths.firstObject.UTF8String);
            roots.push_back(docs / "cb" / "active");
        }
        // Never scan bare Documents or Caches roots so /_ark/vfs/ stays confined to bundle assets.
        NSString* resPath = NSBundle.mainBundle.resourcePath;
        if (resPath && resPath.UTF8String) {
            roots.push_back(fs::path(resPath.UTF8String));
        }

        for (const auto& root : roots) {
            if (read_confined_ios_media_from_root(root, rel_path, out_bytes)) {
                return true;
            }
        }
        return false;
    }
}

} // namespace

void bind_ios_webview_backend(runtime::WebViewService& service, core::ILogger* logger) {
    if (!NSClassFromString(@"WKWebView") || !NSClassFromString(@"WKWebViewConfiguration")) {
        if (logger) {
            logger->log(ARK_LOG_WARN, "WebView", "WebKit.framework unavailable at runtime; WebView disabled");
        }
        return;
    }

    auto st = std::make_shared<IosWebViewManagerState>();
    dispatch_async(dispatch_get_main_queue(), ^{
        compile_offline_content_rules_once(st);
        install_ios_audio_interruption_observer_once();
        (void)sample_and_cache_safe_area_main(nil);
    });

    runtime::WebViewBackend backend;

    backend.open = [st](const runtime::WebViewBackendOpenRequest& req, std::string& out_error) -> bool {
        (void)out_error;
        const auto copy = req;
        dispatch_async(dispatch_get_main_queue(), ^{
            {
                std::lock_guard lock(st->mutex);
                if (st->closed_before_open.erase(copy.handle) > 0) {
                    return;
                }
            }
            UIViewController* vc = top_view_controller();
            UIView* hostView = vc ? vc.view : find_key_window();
            if (!hostView) {
                if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                    svc->post_closed(copy.handle, "no_host_view");
                }
                return;
            }

            ArkIosWebViewDelegate* del = [[ArkIosWebViewDelegate alloc] init];
            del.handle = copy.handle;
            del.backdropDismiss = copy.backdrop_dismiss ? YES : NO;
            del.transparent = copy.transparent ? YES : NO;
            del.desiredVisible = copy.initially_hidden ? NO : YES;
            const bool isCard = (copy.mode == runtime::WebViewMode::Modal ||
                                 copy.mode == runtime::WebViewMode::Panel);
            del.consumeTouches = (isCard || copy.mode == runtime::WebViewMode::Fullscreen ||
                                  copy.mode == runtime::WebViewMode::Scene || !copy.transparent) ? YES : NO;
            del.onTerminateCleanup = ^(uint64_t h) {
                std::lock_guard lock(st->mutex);
                st->slots.erase(h);
                st->closed_before_open.erase(h);
            };

            WKWebViewConfiguration* cfg = [[WKWebViewConfiguration alloc] init];
            cfg.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
            cfg.allowsInlineMediaPlayback = YES;
            [cfg setURLSchemeHandler:del forURLScheme:@"ark-mod"];

            WKUserContentController* ucc = [[WKUserContentController alloc] init];
            WKUserScript* bootScript =
                [[WKUserScript alloc] initWithSource:to_ns(copy.bootstrap_js)
                                       injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                    forMainFrameOnly:YES];
            [ucc addUserScript:bootScript];
            [ucc addScriptMessageHandler:del name:@"arkNativeBridge"];
            {
                std::lock_guard lock(st->mutex);
                if (st->offlineRuleList) {
                    [ucc addContentRuleList:st->offlineRuleList];
                }
            }
            cfg.userContentController = ucc;

            UIView* scrim = [[UIView alloc] initWithFrame:hostView.bounds];
            scrim.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
            if (copy.transparent && !isCard) {
                scrim.backgroundColor = [UIColor clearColor];
            } else if (isCard) {
                scrim.backgroundColor = [UIColor colorWithRed:0.04 green:0.03 blue:0.08 alpha:0.62];
            } else {
                scrim.backgroundColor = [UIColor colorWithRed:0.055 green:0.047 blue:0.094 alpha:1.0];
            }
            // Keep scrim unhidden so WebKit lays out and renders offscreen; drive visibility via alpha + touch.
            scrim.hidden = NO;
            scrim.alpha = 0.0;
            scrim.userInteractionEnabled = (!copy.initially_hidden && del.consumeTouches) ? YES : NO;

            if (copy.backdrop_dismiss && isCard) {
                UITapGestureRecognizer* tap =
                    [[UITapGestureRecognizer alloc] initWithTarget:del action:@selector(handleBackdropTap:)];
                tap.cancelsTouchesInView = NO;
                [scrim addGestureRecognizer:tap];
            }

            CGRect wvFrame = scrim.bounds;
            UIView* parentForWebView = scrim;
            if (isCard) {
                const CGFloat w = std::max<CGFloat>(240.0, scrim.bounds.size.width * std::clamp(copy.width_ratio, 0.25f, 1.0f));
                const CGFloat h = std::max<CGFloat>(180.0, scrim.bounds.size.height * std::clamp(copy.height_ratio, 0.25f, 1.0f));
                CGRect cardRect = CGRectMake((scrim.bounds.size.width - w) * 0.5,
                                             (scrim.bounds.size.height - h) * 0.5, w, h);
                UIView* card = [[UIView alloc] initWithFrame:cardRect];
                card.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                        UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
                card.layer.cornerRadius = 14.0;
                card.layer.masksToBounds = YES;
                card.backgroundColor = copy.transparent
                                           ? [UIColor clearColor]
                                           : [UIColor colorWithRed:0.07 green:0.06 blue:0.12 alpha:0.96];
                if (!copy.transparent) {
                    card.layer.borderWidth = 1.0;
                    card.layer.borderColor = [UIColor colorWithRed:0.66 green:0.58 blue:1.0 alpha:0.38].CGColor;
                }
                [scrim addSubview:card];
                parentForWebView = card;
                wvFrame = card.bounds;
            }

            WKWebView* webView = [[WKWebView alloc] initWithFrame:wvFrame configuration:cfg];
            webView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
            webView.navigationDelegate = del;
            webView.opaque = copy.transparent ? NO : YES;
            webView.backgroundColor = copy.transparent
                                          ? [UIColor clearColor]
                                          : [UIColor colorWithRed:0.07 green:0.06 blue:0.12 alpha:1.0];
            webView.scrollView.backgroundColor = webView.backgroundColor;
            webView.scrollView.bounces = NO;
            if (@available(iOS 11.0, *)) {
                webView.scrollView.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
            }
            // Scrim owns overall surface alpha so offscreen WKWebView snapshots render opaque content.
            webView.alpha = 1.0;

            del.scrimView = scrim;
            del.webView = webView;

            [parentForWebView addSubview:webView];
            [hostView addSubview:scrim];
            (void)sample_and_cache_safe_area_main(hostView);
            ensure_ios_audio_session_mixable();

            NSString* entryUrl = to_ns(copy.entry_url);
            bool rules_ready = false;
            WKContentRuleList* ready_rules = nil;
            {
                std::lock_guard lock(st->mutex);
                st->slots[copy.handle] = IosWebViewSlot{scrim, webView, del, entryUrl};
                rules_ready = st->ruleCompileDone;
                ready_rules = st->offlineRuleList;
            }

            auto start_load = [st, handle = copy.handle, entryUrl](WKContentRuleList* compiledRules) {
                WKWebView* wv = nil;
                ArkIosWebViewDelegate* d = nil;
                {
                    std::lock_guard lock(st->mutex);
                    const auto it = st->slots.find(handle);
                    if (it == st->slots.end()) return;
                    wv = it->second.webView;
                    d = it->second.delegate;
                }
                if (!wv) return;
                if (compiledRules) {
                    [wv.configuration.userContentController addContentRuleList:compiledRules];
                }
                NSURL* nsUrl = [NSURL URLWithString:entryUrl];
                if (nsUrl) {
                    [wv loadRequest:[NSURLRequest requestWithURL:nsUrl]];
                }
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.50 * NSEC_PER_SEC)),
                               dispatch_get_main_queue(), ^{
                                   [d revealIfNeeded];
                               });
            };

            if (rules_ready) {
                start_load(ready_rules);
            } else {
                bool run_now = false;
                WKContentRuleList* fallback_rules = nil;
                {
                    std::lock_guard lock(st->mutex);
                    if (st->ruleCompileDone) {
                        run_now = true;
                        fallback_rules = st->offlineRuleList;
                    } else {
                        st->pendingRuleWaiters.push_back(start_load);
                    }
                }
                if (run_now) {
                    start_load(fallback_rules);
                } else {
                    compile_offline_content_rules_once(st);
                }
            }
        });
        return true;
    };

    backend.close = [st](uint64_t handle) {
        {
            std::lock_guard lock(st->mutex);
            if (st->slots.find(handle) == st->slots.end()) {
                st->closed_before_open.insert(handle);
            }
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            IosWebViewSlot slot{};
            {
                std::lock_guard lock(st->mutex);
                st->closed_before_open.erase(handle);
                const auto it = st->slots.find(handle);
                if (it == st->slots.end()) return;
                slot = it->second;
                st->slots.erase(it);
            }
            if (slot.webView) {
                [slot.webView stopLoading];
                [slot.webView.configuration.userContentController removeScriptMessageHandlerForName:@"arkNativeBridge"];
                slot.webView.navigationDelegate = nil;
                [slot.webView removeFromSuperview];
            }
            if (slot.scrim) {
                [slot.scrim removeFromSuperview];
            }
            ensure_ios_audio_session_mixable();
        });
    };

    backend.set_visible = [st](uint64_t handle, bool visible) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIView* scrim = nil;
            ArkIosWebViewDelegate* del = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) {
                    scrim = it->second.scrim;
                    del = it->second.delegate;
                }
            }
            if (del) {
                del.desiredVisible = visible ? YES : NO;
            }
            if (scrim) {
                // Non-destructive toggle: keep hidden=NO so WebKit retains layout & snapshot capability.
                scrim.hidden = NO;
                const bool interactive = visible && (!del || (!del.paused && del.consumeTouches));
                scrim.userInteractionEnabled = interactive ? YES : NO;
                scrim.alpha = (visible && (!del || del.revealed)) ? 1.0 : 0.0;
                if (!visible) {
                    [scrim endEditing:YES];
                }
            }
            if (visible && del && del.revealed) {
                [del emitRevealedOnce];
            }
        });
    };

    backend.set_paused = [st](uint64_t handle, bool paused) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIView* scrim = nil;
            ArkIosWebViewDelegate* del = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) {
                    scrim = it->second.scrim;
                    del = it->second.delegate;
                }
            }
            if (del) {
                del.paused = paused ? YES : NO;
            }
            if (scrim) {
                const bool interactive = !paused && (!del || (del.desiredVisible && del.consumeTouches));
                scrim.userInteractionEnabled = interactive ? YES : NO;
            }
        });
    };

    backend.eval_js = [st](uint64_t handle, const std::string& js_code) {
        NSString* code = to_ns(js_code);
        dispatch_async(dispatch_get_main_queue(), ^{
            WKWebView* wv = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) wv = it->second.webView;
            }
            if (wv && code.length > 0) {
                [wv evaluateJavaScript:code completionHandler:nil];
            }
        });
    };

    backend.reload = [st](uint64_t handle) {
        dispatch_async(dispatch_get_main_queue(), ^{
            WKWebView* wv = nil;
            NSString* entryUrl = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) {
                    wv = it->second.webView;
                    entryUrl = it->second.entryUrl;
                }
            }
            if (wv && entryUrl) {
                NSURL* url = [NSURL URLWithString:entryUrl];
                if (url) [wv loadRequest:[NSURLRequest requestWithURL:url]];
            }
        });
    };

    backend.get_safe_area = []() -> runtime::WebViewSafeAreaInsets {
        if ([NSThread isMainThread]) {
            return sample_and_cache_safe_area_main(nil);
        }
        std::lock_guard lock(g_ios_safe_area_mutex);
        return g_ios_cached_safe_area;
    };

    backend.read_host_bundle_asset = &read_ios_bundle_media_asset;

    backend.capture_snapshot = [st](uint64_t handle,
                                    uint64_t req_id,
                                    const runtime::WebViewCaptureOptions& opts,
                                    std::string& out_error) -> bool {
        (void)out_error;
        const std::string fmt = (opts.format == "png") ? "png" : "jpg";
        const int32_t quality = std::clamp(opts.quality, 1, 100);
        const float scale = std::clamp(opts.scale, 0.25f, 1.0f);

        dispatch_async(dispatch_get_main_queue(), ^{
            WKWebView* wv = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) wv = it->second.webView;
            }
            if (!wv) {
                if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                    svc->post_snapshot_captured(handle, req_id, false, "webview_closed", 0, 0);
                }
                return;
            }
            const CGRect bounds = wv.bounds;
            if (bounds.size.width <= 1.0 || bounds.size.height <= 1.0) {
                if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                    svc->post_snapshot_captured(handle, req_id, false, "webview_not_laid_out", 0, 0);
                }
                return;
            }
            if (@available(iOS 11.0, *)) {
                WKSnapshotConfiguration* config = [[WKSnapshotConfiguration alloc] init];
                config.rect = bounds;
                const CGFloat targetW = std::max<CGFloat>(1.0, std::round(bounds.size.width * scale));
                config.snapshotWidth = @(targetW);
                if (@available(iOS 13.0, *)) {
                    config.afterScreenUpdates = YES;
                }
                [wv takeSnapshotWithConfiguration:config
                                completionHandler:^(UIImage* image, NSError* error) {
                                    if (error || !image) {
                                        if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                                            svc->post_snapshot_captured(
                                                handle, req_id, false,
                                                error ? from_ns(error.localizedDescription ?: @"snapshot_failed")
                                                      : "snapshot_failed",
                                                0, 0);
                                        }
                                        return;
                                    }
                                    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                                        @autoreleasepool {
                                            NSArray<NSString*>* cachePaths = NSSearchPathForDirectoriesInDomains(
                                                NSCachesDirectory, NSUserDomainMask, YES);
                                            NSString* cacheDir = cachePaths.firstObject;
                                            if (!cacheDir || cacheDir.length == 0) {
                                                if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                                                    svc->post_snapshot_captured(handle, req_id, false,
                                                                                "cache_dir_unavailable", 0, 0);
                                                }
                                                return;
                                            }
                                            const bool isPng = (fmt == "png");
                                            NSData* bytes = isPng
                                                ? UIImagePNGRepresentation(image)
                                                : UIImageJPEGRepresentation(image, static_cast<CGFloat>(quality) / 100.0);
                                            if (!bytes || bytes.length == 0) {
                                                if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                                                    svc->post_snapshot_captured(handle, req_id, false,
                                                                                "snapshot_encode_failed", 0, 0);
                                                }
                                                return;
                                            }
                                            NSString* filename = [NSString stringWithFormat:@"ark_wv_snap_%llu_%llu.%s",
                                                                                            static_cast<unsigned long long>(handle),
                                                                                            static_cast<unsigned long long>(req_id),
                                                                                            isPng ? "png" : "jpg"];
                                            NSString* fullPath = [cacheDir stringByAppendingPathComponent:filename];
                                            NSError* writeErr = nil;
                                            if (![bytes writeToFile:fullPath options:NSDataWritingAtomic error:&writeErr]) {
                                                if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                                                    svc->post_snapshot_captured(
                                                        handle, req_id, false,
                                                        writeErr ? from_ns(writeErr.localizedDescription ?: @"snapshot_write_failed")
                                                                 : "snapshot_write_failed",
                                                        0, 0);
                                                }
                                                return;
                                            }
                                            const int32_t pw = static_cast<int32_t>(std::lround(image.size.width * image.scale));
                                            const int32_t ph = static_cast<int32_t>(std::lround(image.size.height * image.scale));
                                            if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                                                svc->post_snapshot_captured(handle, req_id, true, from_ns(fullPath), pw, ph);
                                            }
                                        }
                                    });
                                }];
            } else {
                if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                    svc->post_snapshot_captured(handle, req_id, false, "ios_version_unsupported", 0, 0);
                }
            }
        });
        return true;
    };

    backend.delete_snapshot_file = [](const std::string& path) {
        if (path.empty()) return;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            @autoreleasepool {
                namespace fs = std::filesystem;
                NSArray<NSString*>* cachePaths =
                    NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES);
                NSString* cacheDir = cachePaths.firstObject;
                if (!cacheDir || !cacheDir.UTF8String) return;
                std::error_code ec;
                const fs::path base = fs::weakly_canonical(fs::path(cacheDir.UTF8String), ec);
                if (ec || base.empty()) return;
                const fs::path target = fs::weakly_canonical(fs::path(path), ec);
                if (ec || target.empty()) return;
                const std::string fname = target.filename().string();
                if (!fname.starts_with("ark_wv_snap_")) return;
                auto bit = base.begin();
                auto tit = target.begin();
                for (; bit != base.end(); ++bit, ++tit) {
                    if (tit == target.end() || *tit != *bit) return;
                }
                fs::remove(target, ec);
            }
        });
    };

    service.bind_backend(std::move(backend));
    if (logger) {
        logger->log(ARK_LOG_INFO, "WebView", "Bound iOS WKWebView backend");
    }
}

} // namespace ark::ios

#endif
