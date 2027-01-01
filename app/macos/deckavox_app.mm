// Deckavox Native macOS Desktop Shell (AppKit + WKWebView + Dual-Monitor Presenter/Stage).
// Launches the local C++20 engine (`deckavox_cli --live`) in process isolation, reads the
// ephemeral 256-bit authenticated loopback URL, and renders the Studio UI natively with zero
// terminal window, native Menu Bar, file pickers, and Dual-Monitor Stage support.

#import <Cocoa/Cocoa.h>
#import <CommonCrypto/CommonDigest.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

constexpr int64_t kItalianModelExpectedBytes = 190085487LL;
constexpr int64_t kItalianModelMinValidBytes = 50LL * 1024LL * 1024LL;
constexpr const char* kItalianModelExpectedSha256 =
    "ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb";

std::string compute_file_sha256_hex(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::in | std::ios::binary);
  if (!in.is_open()) {
    return {};
  }
  CC_SHA256_CTX ctx{};
  CC_SHA256_Init(&ctx);
  std::vector<char> buf(65536U);
  while (in) {
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const std::streamsize got = in.gcount();
    if (got > 0) {
      CC_SHA256_Update(&ctx, buf.data(), static_cast<CC_LONG>(got));
    }
  }
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256_Final(digest, &ctx);
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(CC_SHA256_DIGEST_LENGTH * 2U);
  for (std::size_t i = 0U; i < CC_SHA256_DIGEST_LENGTH; ++i) {
    out.push_back(kHex[(digest[i] >> 4U) & 0x0FU]);
    out.push_back(kHex[digest[i] & 0x0FU]);
  }
  return out;
}

struct SemVer {
  int major{0};
  int minor{0};
  int patch{0};
  std::string prerelease; // empty means stable release (ranks higher than any prerelease)
  bool valid{false};
};

SemVer parse_semver(const std::string& raw) {
  SemVer sv;
  std::size_t start = 0U;
  while (start < raw.size() && (raw[start] == 'v' || raw[start] == 'V' || raw[start] == ' ')) {
    ++start;
  }
  const std::string s = raw.substr(start);
  if (s.empty() || !std::isdigit(static_cast<unsigned char>(s[0]))) {
    return sv;
  }
  const std::size_t dash = s.find('-');
  const std::string core = (dash == std::string::npos) ? s : s.substr(0U, dash);
  if (dash != std::string::npos && dash + 1U < s.size()) {
    sv.prerelease = s.substr(dash + 1U);
  }
  std::vector<int> parts;
  std::size_t pos = 0U;
  while (pos < core.size()) {
    const std::size_t dot = core.find('.', pos);
    const std::string seg =
        (dot == std::string::npos) ? core.substr(pos) : core.substr(pos, dot - pos);
    if (seg.empty()) {
      return sv;
    }
    int val = 0;
    for (char c : seg) {
      if (!std::isdigit(static_cast<unsigned char>(c))) {
        return sv;
      }
      val = val * 10 + (c - '0');
    }
    parts.push_back(val);
    if (dot == std::string::npos) {
      break;
    }
    pos = dot + 1U;
  }
  if (parts.empty()) {
    return sv;
  }
  sv.major = parts[0];
  sv.minor = (parts.size() > 1U) ? parts[1] : 0;
  sv.patch = (parts.size() > 2U) ? parts[2] : 0;
  sv.valid = true;
  return sv;
}

int compare_prerelease(const std::string& a, const std::string& b) {
  if (a.empty() && b.empty()) return 0;
  if (a.empty()) return 1;  // stable > prerelease
  if (b.empty()) return -1; // prerelease < stable

  std::size_t ia = 0U;
  std::size_t ib = 0U;
  while (ia < a.size() || ib < b.size()) {
    const std::size_t da = a.find('.', ia);
    const std::size_t db = b.find('.', ib);
    const std::string sa = (ia >= a.size())
                               ? std::string()
                               : ((da == std::string::npos) ? a.substr(ia) : a.substr(ia, da - ia));
    const std::string sb = (ib >= b.size())
                               ? std::string()
                               : ((db == std::string::npos) ? b.substr(ib) : b.substr(ib, db - ib));
    if (sa.empty() && !sb.empty()) return -1;
    if (!sa.empty() && sb.empty()) return 1;

    auto is_num = [](const std::string& x) {
      if (x.empty()) return false;
      for (char c : x) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
      }
      return true;
    };
    if (is_num(sa) && is_num(sb)) {
      const int na = std::stoi(sa);
      const int nb = std::stoi(sb);
      if (na != nb) return (na < nb) ? -1 : 1;
    } else if (sa != sb) {
      return (sa < sb) ? -1 : 1;
    }
    ia = (da == std::string::npos) ? a.size() : (da + 1U);
    ib = (db == std::string::npos) ? b.size() : (db + 1U);
  }
  return 0;
}

bool is_remote_version_newer(const std::string& remote_tag, const std::string& local_ver) {
  const SemVer r = parse_semver(remote_tag);
  const SemVer l = parse_semver(local_ver);
  if (!r.valid || !l.valid) {
    return false;
  }
  if (r.major != l.major) return r.major > l.major;
  if (r.minor != l.minor) return r.minor > l.minor;
  if (r.patch != l.patch) return r.patch > l.patch;
  return compare_prerelease(r.prerelease, l.prerelease) > 0;
}

} // namespace

#ifndef DECKAVOX_DEFAULT_UI_DIR
#define DECKAVOX_DEFAULT_UI_DIR ""
#endif
#ifndef DECKAVOX_DEFAULT_EXAMPLES_DIR
#define DECKAVOX_DEFAULT_EXAMPLES_DIR ""
#endif
#ifndef DECKAVOX_DEFAULT_WHISPER_MODEL
#define DECKAVOX_DEFAULT_WHISPER_MODEL ""
#endif

// Custom NSWindow subclass that silences macOS AppKit's default NSBeep() when
// presentation hotkeys (1-9, 0, C, G, arrows) handled in WKWebView bubble up.
@interface DeckavoxWindow : NSWindow
@end

@implementation DeckavoxWindow
- (void)keyDown:(NSEvent*)event {
  (void)event;
}
- (void)noResponderFor:(SEL)eventSelector {
  if (eventSelector == @selector(keyDown:)) {
    return;
  }
  [super noResponderFor:eventSelector];
}
@end

@interface DeckavoxAppDelegate
    : NSObject <NSApplicationDelegate, WKUIDelegate, WKScriptMessageHandler, NSWindowDelegate,
                NSURLSessionDownloadDelegate>
@property(strong) NSWindow* mainWindow;
@property(strong) WKWebView* mainWebView;
@property(strong) NSWindow* stageWindow;
@property(strong) WKWebView* stageWebView;
@property(strong) NSTask* engineTask;
@property(strong) NSPipe* stdoutPipe;
@property(strong) NSPipe* stderrPipe;
@property(strong) NSMutableString* stdoutBuffer;
@property(strong) NSMutableString* stderrBuffer;
@property(strong) NSURLSession* modelDownloadSession;
@property(strong) NSURLSessionDownloadTask* modelDownloadTask;
@property(copy) NSString* liveUrl;
@property(copy) NSString* activeDeckPath;
@property(copy) NSString* pendingOpenDeckPath;
@property(copy) NSString* lastKnownSlideId;
@property(copy) NSString* lastKnownMode;
@property(copy) NSString* updateStatusState;
@property(copy) NSString* updateRemoteTag;
@property(copy) NSString* updateReleaseUrl;
@property(copy) NSString* italianModelStatus;
@property(copy) NSString* italianModelError;
@property(assign) double italianModelProgress;
@property(assign) int64_t italianModelBytesWritten;
@property(assign) int64_t italianModelTotalBytes;
@property(assign) NSTimeInterval lastModelProgressPushTime;
@property(assign) BOOL didFinishLaunching;
@property(assign) BOOL openInProjectHub;
@property(assign) BOOL isPresentingSession;
@property(assign) BOOL isRecoveringEngine;
@property(assign) BOOL isShuttingDown;
@property(assign) BOOL isCheckingUpdates;
@property(assign) NSInteger autoRestartAttempts;
@end

@implementation DeckavoxAppDelegate

- (NSString*)resolveEngineBinaryPath {
  NSBundle* bundle = [NSBundle mainBundle];
  NSString* bundled = [[bundle bundlePath] stringByAppendingPathComponent:@"Contents/MacOS/deckavox_cli"];
  if ([[NSFileManager defaultManager] isExecutableFileAtPath:bundled]) {
    return bundled;
  }
  // Dev build tree fallback: deckavox_cli sits right next to Deckavox.app
  NSString* parentDir = [[bundle bundlePath] stringByDeletingLastPathComponent];
  NSString* sibling = [parentDir stringByAppendingPathComponent:@"deckavox_cli"];
  if ([[NSFileManager defaultManager] isExecutableFileAtPath:sibling]) {
    return sibling;
  }
  return nil;
}

- (NSString*)resolveUiDir {
  NSString* bundled = [[[NSBundle mainBundle] resourcePath] stringByAppendingPathComponent:@"ui"];
  if ([[NSFileManager defaultManager]
          fileExistsAtPath:[bundled stringByAppendingPathComponent:@"preview.html"]]) {
    return bundled;
  }
  return @DECKAVOX_DEFAULT_UI_DIR;
}

- (NSString*)userProjectsDirectory {
  return [NSHomeDirectory() stringByAppendingPathComponent:@"Documents/Deckavox"];
}

- (NSString*)resolveBundledOrDevExamplesDir {
  NSFileManager* fm = [NSFileManager defaultManager];
  NSString* bundledExamples =
      [[[NSBundle mainBundle] resourcePath] stringByAppendingPathComponent:@"examples"];
  return [fm fileExistsAtPath:[bundledExamples
                                  stringByAppendingPathComponent:@"deckavox_showcase_demo.deck.json"]]
             ? bundledExamples
             : @DECKAVOX_DEFAULT_EXAMPLES_DIR;
}

- (void)ensureItalianDemoDeckInstalled {
  NSFileManager* fm = [NSFileManager defaultManager];
  NSString* workspaceDir = [self userProjectsDirectory];
  [fm createDirectoryAtPath:workspaceDir withIntermediateDirectories:YES attributes:nil error:nil];
  NSString* srcExamples = [self resolveBundledOrDevExamplesDir];

  NSString* dstSlidesDir = [workspaceDir stringByAppendingPathComponent:@"slides"];
  [fm createDirectoryAtPath:dstSlidesDir withIntermediateDirectories:YES attributes:nil error:nil];
  NSString* srcPdfIt =
      [[srcExamples stringByAppendingPathComponent:@"slides"]
          stringByAppendingPathComponent:@"edge_ai_showcase_it.pdf"];
  NSString* dstPdfIt = [dstSlidesDir stringByAppendingPathComponent:@"edge_ai_showcase_it.pdf"];
  if ([fm fileExistsAtPath:srcPdfIt] && ![fm fileExistsAtPath:dstPdfIt]) {
    [fm copyItemAtPath:srcPdfIt toPath:dstPdfIt error:nil];
  }

  NSString* starterDeckIt =
      [workspaceDir stringByAppendingPathComponent:@"deckavox_showcase_demo_it.dvox"];
  if (![fm fileExistsAtPath:starterDeckIt]) {
    NSString* srcDeckIt =
        [srcExamples stringByAppendingPathComponent:@"deckavox_showcase_demo_it.deck.json"];
    if ([fm fileExistsAtPath:srcDeckIt]) {
      [fm copyItemAtPath:srcDeckIt toPath:starterDeckIt error:nil];
    }
  }
}

- (NSString*)ensureUserProjectsWorkspace {
  NSFileManager* fm = [NSFileManager defaultManager];
  NSString* workspaceDir = [self userProjectsDirectory];
  NSError* dirErr = nil;
  if (![fm createDirectoryAtPath:workspaceDir
          withIntermediateDirectories:YES
                           attributes:nil
                                error:&dirErr]) {
    return nil;
  }

  // Locate template examples folder (bundled inside .app or dev tree fallback)
  NSString* srcExamples = [self resolveBundledOrDevExamplesDir];
  const BOOL hasItalianPack = [self isItalianModelPresent];

  NSString* starterDeck = [workspaceDir stringByAppendingPathComponent:@"deckavox_showcase_demo.dvox"];
  if (![fm fileExistsAtPath:starterDeck]) {
    NSString* srcDeck =
        [srcExamples stringByAppendingPathComponent:@"deckavox_showcase_demo.deck.json"];
    if ([fm fileExistsAtPath:srcDeck]) {
      [fm copyItemAtPath:srcDeck toPath:starterDeck error:nil];
    }
  }
  for (NSString* sub in @[ @"benchmarks", @"slides" ]) {
    NSString* dstSub = [workspaceDir stringByAppendingPathComponent:sub];
    NSString* srcSub = [srcExamples stringByAppendingPathComponent:sub];
    if (![fm fileExistsAtPath:srcSub]) {
      continue;
    }
    [fm createDirectoryAtPath:dstSub withIntermediateDirectories:YES attributes:nil error:nil];
    // Merge any newly added starter assets without overwriting existing user files
    NSArray<NSString*>* items = [fm contentsOfDirectoryAtPath:srcSub error:nil];
    for (NSString* item in items) {
      if (!hasItalianPack && [item isEqualToString:@"edge_ai_showcase_it.pdf"]) {
        continue;
      }
      NSString* srcItem = [srcSub stringByAppendingPathComponent:item];
      NSString* dstItem = [dstSub stringByAppendingPathComponent:item];
      if (![fm fileExistsAtPath:dstItem]) {
        [fm copyItemAtPath:srcItem toPath:dstItem error:nil];
      }
    }
  }
  if (hasItalianPack) {
    [self ensureItalianDemoDeckInstalled];
  }
  if ([fm fileExistsAtPath:starterDeck]) {
    return starterDeck;
  }
  return nil;
}

- (NSString*)resolveDefaultDeckPath {
  NSString* userStarter = [self ensureUserProjectsWorkspace];
  if (userStarter != nil) {
    return userStarter;
  }
  NSString* bundled =
      [[[NSBundle mainBundle] resourcePath]
          stringByAppendingPathComponent:@"examples/deckavox_showcase_demo.deck.json"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:bundled]) {
    return bundled;
  }
  NSString* devDeck =
      [@DECKAVOX_DEFAULT_EXAMPLES_DIR stringByAppendingPathComponent:@"deckavox_showcase_demo.deck.json"];
  return devDeck;
}

- (NSString*)modelsAppSupportDirectory {
  return [NSHomeDirectory()
      stringByAppendingPathComponent:@"Library/Application Support/Deckavox/models"];
}

- (NSString*)italianModelFilePath {
  return [[self modelsAppSupportDirectory] stringByAppendingPathComponent:@"ggml-small-q5_1.bin"];
}

- (BOOL)isItalianModelPresent {
  NSFileManager* fm = [NSFileManager defaultManager];
  NSString* appSupPath = [self italianModelFilePath];
  NSDictionary* attrs = [fm attributesOfItemAtPath:appSupPath error:nil];
  if (attrs != nil && [attrs fileSize] >= static_cast<unsigned long long>(kItalianModelMinValidBytes)) {
    return YES;
  }
  NSString* defaultBase = @DECKAVOX_DEFAULT_WHISPER_MODEL;
  if (defaultBase.length > 0) {
    NSString* devIt = [[defaultBase stringByDeletingLastPathComponent]
        stringByAppendingPathComponent:@"ggml-small-q5_1.bin"];
    NSDictionary* devAttrs = [fm attributesOfItemAtPath:devIt error:nil];
    if (devAttrs != nil &&
        [devAttrs fileSize] >= static_cast<unsigned long long>(kItalianModelMinValidBytes)) {
      return YES;
    }
  }
  return NO;
}

- (void)pushItalianModelStatusToWebView {
  const BOOL installed = [self isItalianModelPresent];
  NSString* status = self.italianModelStatus;
  if (status == nil ||
      ([status isEqualToString:@"not_installed"] && installed) ||
      ([status isEqualToString:@"ready"] && !installed)) {
    status = installed ? @"ready" : @"not_installed";
    self.italianModelStatus = status;
  }
  NSDictionary* payload = @{
    @"status" : status,
    @"installed" : @(installed),
    @"progress" : @(self.italianModelProgress),
    @"bytes_written" : @(self.italianModelBytesWritten),
    @"total_bytes" : @(self.italianModelTotalBytes > 0 ? self.italianModelTotalBytes
                                                       : kItalianModelExpectedBytes),
    @"error" : (self.italianModelError != nil) ? self.italianModelError : @"",
  };
  NSError* err = nil;
  NSData* jsonData = [NSJSONSerialization dataWithJSONObject:payload options:0 error:&err];
  if (err != nil || jsonData == nil) {
    return;
  }
  NSString* jsonStr = [[NSString alloc] initWithData:jsonData encoding:NSUTF8StringEncoding];
  if (jsonStr == nil) {
    return;
  }
  NSString* js = [NSString
      stringWithFormat:
          @"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setItalianModelStatus(%@);",
          jsonStr];
  [self evalMainJS:js];
}

- (void)startItalianModelDownload {
  if ([self isItalianModelPresent]) {
    self.italianModelStatus = @"ready";
    self.italianModelProgress = 1.0;
    self.italianModelError = @"";
    [self pushItalianModelStatusToWebView];
    return;
  }
  if (self.modelDownloadTask != nil || [self.italianModelStatus isEqualToString:@"verifying"]) {
    [self pushItalianModelStatusToWebView];
    return;
  }

  NSString* modelsDir = [self modelsAppSupportDirectory];
  NSError* dirErr = nil;
  if (![[NSFileManager defaultManager] createDirectoryAtPath:modelsDir
                                 withIntermediateDirectories:YES
                                                  attributes:nil
                                                       error:&dirErr]) {
    self.italianModelStatus = @"error";
    self.italianModelError =
        (dirErr.localizedDescription != nil) ? dirErr.localizedDescription
                                             : @"Cannot create models directory.";
    [self pushItalianModelStatusToWebView];
    return;
  }

  NSURLSessionConfiguration* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
  cfg.timeoutIntervalForRequest = 30.0;
  cfg.timeoutIntervalForResource = 3600.0;
  self.modelDownloadSession = [NSURLSession sessionWithConfiguration:cfg
                                                            delegate:self
                                                       delegateQueue:nil];
  NSURL* url = [NSURL
      URLWithString:
          @"https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-small-q5_1.bin"];
  NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:url];
  [req setValue:[NSString stringWithFormat:@"Deckavox/%@", [self currentAppVersionString]]
      forHTTPHeaderField:@"User-Agent"];

  self.italianModelStatus = @"downloading";
  self.italianModelProgress = 0.0;
  self.italianModelBytesWritten = 0;
  self.italianModelTotalBytes = kItalianModelExpectedBytes;
  self.italianModelError = @"";
  self.lastModelProgressPushTime = 0.0;

  self.modelDownloadTask = [self.modelDownloadSession downloadTaskWithRequest:req];
  [self.modelDownloadTask resume];
  [self pushItalianModelStatusToWebView];
}

- (void)cancelItalianModelDownload {
  if (self.modelDownloadTask != nil) {
    [self.modelDownloadTask cancel];
    self.modelDownloadTask = nil;
  }
  if (self.modelDownloadSession != nil) {
    [self.modelDownloadSession invalidateAndCancel];
    self.modelDownloadSession = nil;
  }
  NSString* tmpPath = [[self italianModelFilePath] stringByAppendingString:@".tmp"];
  [[NSFileManager defaultManager] removeItemAtPath:tmpPath error:nil];

  self.italianModelStatus = [self isItalianModelPresent] ? @"ready" : @"not_installed";
  self.italianModelProgress = [self isItalianModelPresent] ? 1.0 : 0.0;
  self.italianModelBytesWritten = 0;
  self.italianModelError = @"";
  [self pushItalianModelStatusToWebView];
}

- (void)deleteItalianModel {
  [self cancelItalianModelDownload];
  NSString* modelPath = [self italianModelFilePath];
  if ([[NSFileManager defaultManager] fileExistsAtPath:modelPath]) {
    [[NSFileManager defaultManager] removeItemAtPath:modelPath error:nil];
  }
  self.italianModelStatus = [self isItalianModelPresent] ? @"ready" : @"not_installed";
  self.italianModelProgress = [self isItalianModelPresent] ? 1.0 : 0.0;
  self.italianModelBytesWritten = 0;
  self.italianModelError = @"";
  [self pushItalianModelStatusToWebView];
}

- (void)URLSession:(NSURLSession*)session
                 downloadTask:(NSURLSessionDownloadTask*)downloadTask
                 didWriteData:(int64_t)bytesWritten
            totalBytesWritten:(int64_t)totalBytesWritten
    totalBytesExpectedToWrite:(int64_t)totalBytesExpectedToWrite {
  (void)session;
  (void)bytesWritten;
  const int64_t total =
      (totalBytesExpectedToWrite > 0) ? totalBytesExpectedToWrite : kItalianModelExpectedBytes;
  const double prog =
      (total > 0) ? std::min(0.99, static_cast<double>(totalBytesWritten) / static_cast<double>(total))
                  : 0.0;
  const NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self.modelDownloadTask != downloadTask || self.isShuttingDown) {
      return;
    }
    self.italianModelBytesWritten = totalBytesWritten;
    self.italianModelTotalBytes = total;
    self.italianModelProgress = prog;
    if ((now - self.lastModelProgressPushTime) >= 0.12 || prog >= 0.99) {
      self.lastModelProgressPushTime = now;
      [self pushItalianModelStatusToWebView];
    }
  });
}

- (void)URLSession:(NSURLSession*)session
                 downloadTask:(NSURLSessionDownloadTask*)downloadTask
    didFinishDownloadingToURL:(NSURL*)location {
  (void)session;
  NSHTTPURLResponse* httpResp =
      [downloadTask.response isKindOfClass:[NSHTTPURLResponse class]]
          ? (NSHTTPURLResponse*)downloadTask.response
          : nil;
  if (httpResp != nil && (httpResp.statusCode < 200 || httpResp.statusCode >= 300)) {
    const NSInteger code = httpResp.statusCode;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self.modelDownloadTask != downloadTask) return;
      self.modelDownloadTask = nil;
      [self.modelDownloadSession finishTasksAndInvalidate];
      self.modelDownloadSession = nil;
      self.italianModelStatus = @"error";
      self.italianModelError =
          [NSString stringWithFormat:@"Download failed (HTTP %ld).", static_cast<long>(code)];
      [self pushItalianModelStatusToWebView];
    });
    return;
  }

  NSString* finalPath = [self italianModelFilePath];
  NSString* tmpPath = [finalPath stringByAppendingString:@".tmp"];
  NSFileManager* fm = [NSFileManager defaultManager];
  [fm removeItemAtPath:tmpPath error:nil];

  NSError* moveErr = nil;
  if (![fm moveItemAtURL:location toURL:[NSURL fileURLWithPath:tmpPath] error:&moveErr]) {
    if (![fm copyItemAtURL:location toURL:[NSURL fileURLWithPath:tmpPath] error:&moveErr]) {
      NSString* errDesc =
          (moveErr.localizedDescription != nil) ? moveErr.localizedDescription
                                                : @"Failed to save downloaded model.";
      dispatch_async(dispatch_get_main_queue(), ^{
        if (self.modelDownloadTask != downloadTask) return;
        self.modelDownloadTask = nil;
        [self.modelDownloadSession finishTasksAndInvalidate];
        self.modelDownloadSession = nil;
        self.italianModelStatus = @"error";
        self.italianModelError = errDesc;
        [self pushItalianModelStatusToWebView];
      });
      return;
    }
  }

  dispatch_async(dispatch_get_main_queue(), ^{
    if (self.modelDownloadTask != downloadTask || self.isShuttingDown) {
      [fm removeItemAtPath:tmpPath error:nil];
      return;
    }
    self.modelDownloadTask = nil;
    [self.modelDownloadSession finishTasksAndInvalidate];
    self.modelDownloadSession = nil;
    self.italianModelStatus = @"verifying";
    self.italianModelProgress = 1.0;
    self.italianModelError = @"";
    [self pushItalianModelStatusToWebView];

    __weak DeckavoxAppDelegate* weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      const std::filesystem::path tmpFs(tmpPath.UTF8String);
      const std::filesystem::path finalFs(finalPath.UTF8String);
      const std::string actualSha = compute_file_sha256_hex(tmpFs);
      const bool shaOk = (actualSha == kItalianModelExpectedSha256);
      std::error_code fsEc;
      if (shaOk) {
        std::filesystem::rename(tmpFs, finalFs, fsEc);
      } else {
        std::filesystem::remove(tmpFs, fsEc);
      }

      dispatch_async(dispatch_get_main_queue(), ^{
        DeckavoxAppDelegate* strongSelf = weakSelf;
        if (strongSelf == nil || strongSelf.isShuttingDown) {
          return;
        }
        if (shaOk && !fsEc) {
          [strongSelf ensureItalianDemoDeckInstalled];
          strongSelf.italianModelStatus = @"ready";
          strongSelf.italianModelProgress = 1.0;
          strongSelf.italianModelError = @"";
        } else {
          strongSelf.italianModelStatus = @"error";
          strongSelf.italianModelProgress = 0.0;
          strongSelf.italianModelError =
              shaOk ? @"Could not finalize model file on disk."
                    : @"SHA-256 checksum mismatch. Please retry download.";
        }
        [strongSelf pushItalianModelStatusToWebView];
      });
    });
  });
}

- (void)URLSession:(NSURLSession*)session
                    task:(NSURLSessionTask*)task
    didCompleteWithError:(NSError*)error {
  (void)session;
  if (error == nil) {
    return;
  }
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self.modelDownloadTask != task || self.isShuttingDown) {
      return;
    }
    self.modelDownloadTask = nil;
    [self.modelDownloadSession finishTasksAndInvalidate];
    self.modelDownloadSession = nil;
    if ([error.domain isEqualToString:NSURLErrorDomain] && error.code == NSURLErrorCancelled) {
      self.italianModelStatus = [self isItalianModelPresent] ? @"ready" : @"not_installed";
      self.italianModelError = @"";
    } else {
      self.italianModelStatus = @"error";
      self.italianModelError =
          (error.localizedDescription != nil) ? error.localizedDescription : @"Download failed.";
    }
    [self pushItalianModelStatusToWebView];
  });
}

- (NSString*)resolveWhisperModelPath {
  NSString* appSupport = [NSHomeDirectory()
      stringByAppendingPathComponent:@"Library/Application Support/Deckavox/models/ggml-base.bin"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:appSupport]) {
    return appSupport;
  }
  NSString* bundled =
      [[[NSBundle mainBundle] resourcePath] stringByAppendingPathComponent:@"models/ggml-base.bin"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:bundled]) {
    return bundled;
  }
  return @DECKAVOX_DEFAULT_WHISPER_MODEL;
}

- (void)stopEngine {
  if (self.stdoutPipe != nil) {
    self.stdoutPipe.fileHandleForReading.readabilityHandler = nil;
    self.stdoutPipe = nil;
  }
  if (self.stderrPipe != nil) {
    self.stderrPipe.fileHandleForReading.readabilityHandler = nil;
    self.stderrPipe = nil;
  }
  if (self.engineTask != nil) {
    self.engineTask.terminationHandler = nil;
    if (self.engineTask.isRunning) {
      const pid_t pid = self.engineTask.processIdentifier;
      if (pid > 0) {
        (void)kill(pid, SIGINT);
      }
      [self.engineTask terminate];
    }
    self.engineTask = nil;
  }
}

- (void)showBootSplash {
  NSString* html =
      @"<!doctype html><html><head><meta charset='utf-8'><style>"
       "body{margin:0;height:100vh;display:flex;flex-direction:column;align-items:center;"
       "justify-content:center;background:#09090b;color:#f4f4f5;"
       "font-family:-apple-system,BlinkMacSystemFont,'SF Pro Text',sans-serif;}"
       ".mark{display:flex;align-items:center;gap:12px;}"
       ".mark svg{width:30px;height:21px;color:#f4f4f5;display:block;}"
       ".logo{font-size:20px;font-weight:600;letter-spacing:-0.02em;color:#f4f4f5;}"
       ".sub{margin-top:12px;font-size:12.5px;color:#71717a;}"
       "</style></head><body>"
       "<div class='mark'>"
       "<svg viewBox='0 0 100 70' aria-hidden='true'>"
       "<polygon points='0,0 72,0 39,49 0,49' fill='currentColor'/>"
       "<polygon points='68,19 100,19 100,70 34,70' fill='currentColor'/>"
       "</svg>"
       "<div class='logo'>Deckavox</div>"
       "</div>"
       "<div class='sub'>Starting local engine &amp; Whisper Metal GPU…</div>"
       "</body></html>";
  [self.mainWebView loadHTMLString:html baseURL:nil];
}

- (void)startEngineWithDeck:(NSString*)deckPath {
  [self startEngineWithDeck:deckPath isRecovery:NO];
}

- (void)startEngineWithDeck:(NSString*)deckPath isRecovery:(BOOL)isRecovery {
  [self stopEngine];
  self.activeDeckPath = deckPath;
  self.isRecoveringEngine = isRecovery;
  if (!isRecovery) {
    self.autoRestartAttempts = 0;
  }
  if (self.mainWindow != nil) {
    self.mainWindow.title = @"Deckavox";
  }
  self.liveUrl = nil;
  self.stdoutBuffer = [NSMutableString string];
  self.stderrBuffer = [NSMutableString string];
  if (!isRecovery) {
    [self showBootSplash];
  }

  NSString* cliPath = [self resolveEngineBinaryPath];
  if (cliPath == nil) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Deckavox Engine Binary Not Found";
    alert.informativeText = @"Expected deckavox_cli inside Deckavox.app/Contents/MacOS or build dir.";
    [alert runModal];
    return;
  }

  NSTask* task = [[NSTask alloc] init];
  task.executableURL = [NSURL fileURLWithPath:cliPath];
  NSMutableArray<NSString*>* args =
      [NSMutableArray arrayWithObjects:@"--live", deckPath, @"--port", @"0", nil];
  if (isRecovery && self.lastKnownSlideId.length > 0) {
    [args addObject:@"--initial-slide"];
    [args addObject:self.lastKnownSlideId];
  }
  task.arguments = args;

  NSMutableDictionary<NSString*, NSString*>* env =
      [[[NSProcessInfo processInfo] environment] mutableCopy];
  env[@"DECKAVOX_UI_DIR"] = [self resolveUiDir];
  NSString* bundledFw =
      [[[NSBundle mainBundle] bundlePath] stringByAppendingPathComponent:@"Contents/Frameworks"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:bundledFw]) {
    env[@"DECKAVOX_GGML_BACKEND_DIR"] = bundledFw;
  }
  NSString* modelPath = [self resolveWhisperModelPath];
  if (modelPath.length > 0 && [[NSFileManager defaultManager] fileExistsAtPath:modelPath]) {
    env[@"DECKAVOX_WHISPER_MODEL"] = modelPath;
  }
  task.environment = env;

  NSPipe* pipe = [NSPipe pipe];
  NSPipe* errPipe = [NSPipe pipe];
  task.standardOutput = pipe;
  task.standardError = errPipe;
  self.stdoutPipe = pipe;
  self.stderrPipe = errPipe;
  self.engineTask = task;

  __weak DeckavoxAppDelegate* weakSelf = self;
  errPipe.fileHandleForReading.readabilityHandler = ^(NSFileHandle* handle) {
    NSData* data = [handle availableData];
    if (data.length == 0) {
      handle.readabilityHandler = nil;
      return;
    }
    NSString* chunk = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    if (chunk == nil) {
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      DeckavoxAppDelegate* strongSelf = weakSelf;
      if (strongSelf == nil) {
        return;
      }
      [strongSelf.stderrBuffer appendString:chunk];
      if (strongSelf.stderrBuffer.length > 4096) {
        [strongSelf.stderrBuffer
            deleteCharactersInRange:NSMakeRange(0, strongSelf.stderrBuffer.length - 4096)];
      }
    });
  };

  task.terminationHandler = ^(NSTask* terminatedTask) {
    const int status = terminatedTask.terminationStatus;
    dispatch_async(dispatch_get_main_queue(), ^{
      DeckavoxAppDelegate* strongSelf = weakSelf;
      if (strongSelf == nil || strongSelf.engineTask != terminatedTask || strongSelf.isShuttingDown) {
        return;
      }
      if (strongSelf.liveUrl == nil && !strongSelf.isRecoveringEngine) {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText =
            [NSString stringWithFormat:@"Deckavox Engine Exited (code %d)", status];
        NSString* diag =
            (strongSelf.stderrBuffer.length > 0)
                ? strongSelf.stderrBuffer
                : @"Check Microphone permission in System Settings > Privacy & Security > Microphone.";
        alert.informativeText = diag;
        [alert runModal];
        return;
      }
      // Engine exited unexpectedly during an active session: auto-restart and restore Stage & slide!
      if (strongSelf.autoRestartAttempts < 3 && strongSelf.activeDeckPath.length > 0) {
        strongSelf.autoRestartAttempts += 1;
        NSString* deckToRestore = strongSelf.activeDeckPath;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(700 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
                         if (!strongSelf.isShuttingDown) {
                           [strongSelf startEngineWithDeck:deckToRestore isRecovery:YES];
                         }
                       });
      }
    });
  };
  pipe.fileHandleForReading.readabilityHandler = ^(NSFileHandle* handle) {
    NSData* data = [handle availableData];
    if (data.length == 0) {
      handle.readabilityHandler = nil;
      return;
    }
    NSString* chunk = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    if (chunk == nil) {
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      DeckavoxAppDelegate* strongSelf = weakSelf;
      if (strongSelf == nil || strongSelf.liveUrl != nil) {
        return;
      }
      [strongSelf.stdoutBuffer appendString:chunk];
      NSRange marker = [strongSelf.stdoutBuffer rangeOfString:@"OPEN UI     "];
      if (marker.location == NSNotFound) {
        return;
      }
      NSUInteger startIdx = NSMaxRange(marker);
      NSRange nl = [strongSelf.stdoutBuffer
          rangeOfString:@"\n"
                options:0
                  range:NSMakeRange(startIdx, strongSelf.stdoutBuffer.length - startIdx)];
      if (nl.location == NSNotFound) {
        return;
      }
      NSString* urlStr = [[strongSelf.stdoutBuffer
          substringWithRange:NSMakeRange(startIdx, nl.location - startIdx)]
          stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
      if ([urlStr hasPrefix:@"http://127.0.0.1:"]) {
        strongSelf.liveUrl = urlStr;
        strongSelf.autoRestartAttempts = 0;
        NSString* mainUrlStr = urlStr;
        if (strongSelf.isRecoveringEngine) {
          NSString* restoreMode =
              (strongSelf.lastKnownMode.length > 0) ? strongSelf.lastKnownMode : @"edit";
          mainUrlStr = [NSString stringWithFormat:@"%@&mode=%@%@", urlStr, restoreMode,
                                                  strongSelf.isPresentingSession ? @"&presenting=1"
                                                                                 : @""];
          strongSelf.isRecoveringEngine = NO;
        } else if (strongSelf.openInProjectHub) {
          mainUrlStr = [urlStr stringByAppendingString:@"&view=hub"];
        }
        NSURL* url = [NSURL URLWithString:mainUrlStr];
        if (url != nil) {
          [strongSelf.mainWebView loadRequest:[NSURLRequest requestWithURL:url]];
          if (strongSelf.stageWebView != nil) {
            NSString* stageUrlStr = [urlStr stringByAppendingString:@"&mode=stage&presenting=1"];
            [strongSelf.stageWebView
                loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:stageUrlStr]]];
          }
        }
      }
    });
  };

  NSError* launchErr = nil;
  if (![task launchAndReturnError:&launchErr]) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Failed to Start Deckavox Engine";
    alert.informativeText =
        (launchErr.localizedDescription != nil) ? launchErr.localizedDescription
                                                : @"Unknown launch error.";
    [alert runModal];
  }
}

- (void)buildMenuBar {
  NSMenu* mainMenu = [[NSMenu alloc] init];

  // 1. App Menu
  NSMenuItem* appItem = [[NSMenuItem alloc] init];
  NSMenu* appMenu = [[NSMenu alloc] initWithTitle:@"Deckavox"];
  [appMenu addItemWithTitle:@"About Deckavox"
                     action:@selector(orderFrontStandardAboutPanel:)
              keyEquivalent:@""];
  [appMenu addItemWithTitle:@"Check for Updates…"
                     action:@selector(menuCheckForUpdates:)
              keyEquivalent:@""];
  [appMenu addItem:[NSMenuItem separatorItem]];
  [appMenu addItemWithTitle:@"Quit Deckavox" action:@selector(terminate:) keyEquivalent:@"q"];
  appItem.submenu = appMenu;
  [mainMenu addItem:appItem];

  // 2. File Menu
  NSMenuItem* fileItem = [[NSMenuItem alloc] init];
  NSMenu* fileMenu = [[NSMenu alloc] initWithTitle:@"File"];
  [fileMenu addItemWithTitle:@"Import Presentation (PPTX / PDF)…"
                      action:@selector(menuImportPresentation:)
               keyEquivalent:@"o"];
  NSMenuItem* openProj = [[NSMenuItem alloc] initWithTitle:@"Open Deck Project (.dvox / .deck.json)…"
                                                    action:@selector(menuOpenDeckProject:)
                                             keyEquivalent:@"O"];
  openProj.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
  [fileMenu addItem:openProj];
  NSMenuItem* revealFolder =
      [[NSMenuItem alloc] initWithTitle:@"Reveal Projects Folder in Finder"
                                 action:@selector(menuRevealProjectsFolder:)
                          keyEquivalent:@"F"];
  revealFolder.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
  [fileMenu addItem:revealFolder];
  [fileMenu addItem:[NSMenuItem separatorItem]];
  [fileMenu addItemWithTitle:@"Save Deck" action:@selector(menuSaveDeck:) keyEquivalent:@"s"];
  fileItem.submenu = fileMenu;
  [mainMenu addItem:fileItem];

  // 3. Edit Menu
  NSMenuItem* editItem = [[NSMenuItem alloc] init];
  NSMenu* editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
  [editMenu addItemWithTitle:@"Undo" action:@selector(menuUndo:) keyEquivalent:@"z"];
  NSMenuItem* redoItem = [[NSMenuItem alloc] initWithTitle:@"Redo"
                                                    action:@selector(menuRedo:)
                                             keyEquivalent:@"Z"];
  redoItem.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
  [editMenu addItem:redoItem];
  [editMenu addItem:[NSMenuItem separatorItem]];
  [editMenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
  [editMenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
  [editMenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
  [editMenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
  editItem.submenu = editMenu;
  [mainMenu addItem:editItem];

  // 4. View Menu (with Dual-Monitor Stage Window!)
  NSMenuItem* viewItem = [[NSMenuItem alloc] init];
  NSMenu* viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
  [viewMenu addItemWithTitle:@"Edit Studio" action:@selector(menuModeEdit:) keyEquivalent:@"1"];
  [viewMenu addItemWithTitle:@"Presenter Mode"
                      action:@selector(menuModePresenter:)
               keyEquivalent:@"2"];
  [viewMenu addItemWithTitle:@"Stage Mode" action:@selector(menuModeStage:) keyEquivalent:@"3"];
  [viewMenu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* startPres = [[NSMenuItem alloc] initWithTitle:@"Start Presentation"
                                                     action:@selector(menuStartPresentation:)
                                              keyEquivalent:@"\r"];
  startPres.keyEquivalentModifierMask = NSEventModifierFlagCommand;
  [viewMenu addItem:startPres];
  NSMenuItem* dualStage = [[NSMenuItem alloc] initWithTitle:@"Open Dual-Monitor Stage Window"
                                                     action:@selector(menuOpenDualStage:)
                                              keyEquivalent:@"P"];
  dualStage.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
  [viewMenu addItem:dualStage];
  viewItem.submenu = viewMenu;
  [mainMenu addItem:viewItem];

  // 5. Voice Menu
  NSMenuItem* voiceItem = [[NSMenuItem alloc] init];
  NSMenu* voiceMenu = [[NSMenu alloc] initWithTitle:@"Voice"];
  [voiceMenu addItemWithTitle:@"Freeze / Resume Voice"
                       action:@selector(menuToggleFreeze:)
                keyEquivalent:@"."];
  voiceItem.submenu = voiceMenu;
  [mainMenu addItem:voiceItem];

  [NSApp setMainMenu:mainMenu];
}

- (NSString*)currentAppVersionString {
  NSDictionary* info = [[NSBundle mainBundle] infoDictionary];
  NSString* releaseTag = info[@"DeckavoxReleaseVersion"];
  if ([releaseTag isKindOfClass:[NSString class]] && releaseTag.length > 0) {
    return releaseTag;
  }
  NSString* shortVer = info[@"CFBundleShortVersionString"];
  if ([shortVer isKindOfClass:[NSString class]] && shortVer.length > 0) {
    return shortVer;
  }
  return @"0.4.0";
}

- (void)pushUpdateStatusToWebView {
  NSString* localVersion = [self currentAppVersionString];
  NSString* state = (self.updateStatusState != nil) ? self.updateStatusState : @"up_to_date";
  NSString* remoteTag = (self.updateRemoteTag != nil) ? self.updateRemoteTag : @"";
  NSDictionary* payload = @{
    @"status" : state,
    @"current" : (localVersion != nil) ? localVersion : @"",
    @"latest" : remoteTag,
  };
  NSError* err = nil;
  NSData* jsonData = [NSJSONSerialization dataWithJSONObject:payload options:0 error:&err];
  if (err != nil || jsonData == nil) {
    return;
  }
  NSString* jsonStr = [[NSString alloc] initWithData:jsonData encoding:NSUTF8StringEncoding];
  if (jsonStr == nil) {
    return;
  }
  NSString* js = [NSString
      stringWithFormat:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setUpdateStatus(%@);",
                       jsonStr];
  [self evalMainJS:js];
}

- (void)loadCachedUpdateStatus {
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  NSString* localVersion = [self currentAppVersionString];
  NSString* cachedTag = [defaults stringForKey:@"DeckavoxCachedLatestTag"];
  NSString* cachedUrl = [defaults stringForKey:@"DeckavoxCachedLatestUrl"];
  if (cachedTag.length > 0 && cachedUrl.length > 0 &&
      [cachedUrl hasPrefix:@"https://github.com/R1CcKk/deckavox/releases"] &&
      is_remote_version_newer(std::string(cachedTag.UTF8String),
                              std::string(localVersion.UTF8String))) {
    self.updateStatusState = @"update_available";
    self.updateRemoteTag = cachedTag;
    self.updateReleaseUrl = cachedUrl;
  } else {
    self.updateStatusState = @"up_to_date";
    self.updateRemoteTag = @"";
    self.updateReleaseUrl = @"";
  }
}

- (void)menuCheckForUpdates:(id)sender {
  (void)sender;
  [self checkForUpdatesUserInitiated:YES];
}

- (void)checkForUpdatesUserInitiated:(BOOL)userInitiated {
  if (self.isCheckingUpdates || self.isShuttingDown) {
    return;
  }
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  constexpr NSTimeInterval kCheckIntervalSec = 24.0 * 60.0 * 60.0;
  if (!userInitiated) {
    double lastCheck = [defaults doubleForKey:@"DeckavoxLastUpdateCheck"];
    if (lastCheck > 0.0 && ([[NSDate date] timeIntervalSince1970] - lastCheck) < kCheckIntervalSec) {
      [self loadCachedUpdateStatus];
      [self pushUpdateStatusToWebView];
      return;
    }
  }

  self.isCheckingUpdates = YES;
  NSString* localVersion = [self currentAppVersionString];
  NSURL* url =
      [NSURL URLWithString:@"https://api.github.com/repos/R1CcKk/deckavox/releases?per_page=5"];
  NSMutableURLRequest* req =
      [NSMutableURLRequest requestWithURL:url
                              cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                          timeoutInterval:6.0];
  [req setValue:@"application/vnd.github+json" forHTTPHeaderField:@"Accept"];
  [req setValue:[NSString stringWithFormat:@"Deckavox/%@", localVersion]
      forHTTPHeaderField:@"User-Agent"];

  NSURLSessionConfiguration* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
  cfg.timeoutIntervalForRequest = 6.0;
  cfg.timeoutIntervalForResource = 10.0;
  NSURLSession* session = [NSURLSession sessionWithConfiguration:cfg];

  __weak DeckavoxAppDelegate* weakSelf = self;
  NSURLSessionDataTask* task = [session
      dataTaskWithRequest:req
        completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
          [session finishTasksAndInvalidate];
          dispatch_async(dispatch_get_main_queue(), ^{
            DeckavoxAppDelegate* strongSelf = weakSelf;
            if (strongSelf == nil || strongSelf.isShuttingDown) {
              return;
            }
            strongSelf.isCheckingUpdates = NO;

            NSHTTPURLResponse* httpResp =
                [response isKindOfClass:[NSHTTPURLResponse class]] ? (NSHTTPURLResponse*)response : nil;
            if (error != nil || data == nil || httpResp == nil || httpResp.statusCode != 200) {
              if (userInitiated) {
                NSAlert* alert = [[NSAlert alloc] init];
                alert.messageText = @"Unable to Check for Updates";
                alert.informativeText =
                    @"Could not reach GitHub Releases. Check your internet connection and try again.";
                [alert runModal];
              }
              return;
            }

            [[NSUserDefaults standardUserDefaults]
                setDouble:[[NSDate date] timeIntervalSince1970]
                   forKey:@"DeckavoxLastUpdateCheck"];

            NSError* jsonErr = nil;
            id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:&jsonErr];
            if (jsonErr != nil || ![parsed isKindOfClass:[NSArray class]]) {
              return;
            }

            NSString* bestTag = nil;
            NSString* bestHtmlUrl = nil;
            for (id item in (NSArray*)parsed) {
              if (![item isKindOfClass:[NSDictionary class]]) {
                continue;
              }
              NSDictionary* rel = (NSDictionary*)item;
              if ([rel[@"draft"] respondsToSelector:@selector(boolValue)] &&
                  [rel[@"draft"] boolValue]) {
                continue;
              }
              NSString* tag = rel[@"tag_name"];
              NSString* htmlUrl = rel[@"html_url"];
              if (![tag isKindOfClass:[NSString class]] || tag.length == 0 ||
                  ![htmlUrl isKindOfClass:[NSString class]] ||
                  ![htmlUrl hasPrefix:@"https://github.com/R1CcKk/deckavox/releases"]) {
                continue;
              }
              if (bestTag == nil ||
                  is_remote_version_newer(std::string(tag.UTF8String),
                                          std::string(bestTag.UTF8String))) {
                bestTag = tag;
                bestHtmlUrl = htmlUrl;
              }
            }

            const bool hasUpdate =
                (bestTag != nil &&
                 is_remote_version_newer(std::string(bestTag.UTF8String),
                                         std::string(localVersion.UTF8String)));

            if (bestTag != nil && bestHtmlUrl != nil) {
              [[NSUserDefaults standardUserDefaults] setObject:bestTag
                                                        forKey:@"DeckavoxCachedLatestTag"];
              [[NSUserDefaults standardUserDefaults] setObject:bestHtmlUrl
                                                        forKey:@"DeckavoxCachedLatestUrl"];
            }

            if (hasUpdate) {
              strongSelf.updateStatusState = @"update_available";
              strongSelf.updateRemoteTag = bestTag;
              strongSelf.updateReleaseUrl = bestHtmlUrl;
            } else {
              strongSelf.updateStatusState = @"up_to_date";
              strongSelf.updateRemoteTag = @"";
              strongSelf.updateReleaseUrl = @"";
            }
            [strongSelf pushUpdateStatusToWebView];

            if (!hasUpdate) {
              if (userInitiated) {
                NSAlert* alert = [[NSAlert alloc] init];
                alert.messageText = @"Deckavox Is Up to Date";
                alert.informativeText =
                    [NSString stringWithFormat:@"You are running the latest version (%@).",
                                               localVersion];
                [alert runModal];
              }
              return;
            }

            if (!userInitiated) {
              if (strongSelf.isPresentingSession) {
                return;
              }
              NSString* skipped =
                  [[NSUserDefaults standardUserDefaults] stringForKey:@"DeckavoxSkippedUpdateTag"];
              if (skipped != nil && [skipped isEqualToString:bestTag]) {
                return;
              }
            }

            NSAlert* alert = [[NSAlert alloc] init];
            alert.alertStyle = NSAlertStyleInformational;
            alert.messageText =
                [NSString stringWithFormat:@"Update Available — Deckavox %@", bestTag];
            alert.informativeText = [NSString
                stringWithFormat:@"A newer version of Deckavox is available on GitHub Releases "
                                 @"(installed: %@).",
                                 localVersion];
            [alert addButtonWithTitle:@"Download Update"];
            [alert addButtonWithTitle:@"Later"];
            if (!userInitiated) {
              [alert addButtonWithTitle:@"Skip This Version"];
            }
            NSModalResponse resp = [alert runModal];
            if (resp == NSAlertFirstButtonReturn) {
              NSURL* target = [NSURL URLWithString:bestHtmlUrl];
              if (target != nil) {
                [[NSWorkspace sharedWorkspace] openURL:target];
              }
            } else if (!userInitiated && resp == NSAlertThirdButtonReturn) {
              [[NSUserDefaults standardUserDefaults] setObject:bestTag
                                                        forKey:@"DeckavoxSkippedUpdateTag"];
            }
          });
        }];
  [task resume];
}

- (void)evalMainJS:(NSString*)js {
  if (self.mainWebView != nil) {
    [self.mainWebView evaluateJavaScript:js completionHandler:nil];
  }
}

- (void)menuImportPresentation:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.openImport();"];
}

- (void)menuOpenDeckProject:(id)sender {
  (void)sender;
  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = NO;
  NSString* projectsDir = [self userProjectsDirectory];
  if ([[NSFileManager defaultManager] fileExistsAtPath:projectsDir]) {
    panel.directoryURL = [NSURL fileURLWithPath:projectsDir isDirectory:YES];
  }
  NSMutableArray<UTType*>* allowed = [NSMutableArray arrayWithObject:UTTypeJSON];
  UTType* dvoxType = [UTType typeWithFilenameExtension:@"dvox"];
  if (dvoxType != nil) {
    [allowed insertObject:dvoxType atIndex:0];
  }
  panel.allowedContentTypes = allowed;
  if ([panel runModal] == NSModalResponseOK && panel.URL != nil) {
    self.openInProjectHub = NO;
    [self startEngineWithDeck:panel.URL.path];
  }
}

- (void)menuRevealProjectsFolder:(id)sender {
  (void)sender;
  [self ensureUserProjectsWorkspace];
  NSString* projectsDir = [self userProjectsDirectory];
  [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:projectsDir isDirectory:YES]];
}

- (void)menuSaveDeck:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.save();"];
}

- (void)menuUndo:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.undo();"];
}

- (void)menuRedo:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.redo();"];
}

- (void)menuModeEdit:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setMode('edit');"];
}

- (void)menuModePresenter:(id)sender {
  (void)sender;
  if (self.mainWindow != nil && self.mainWebView != nil) {
    [self.mainWindow makeFirstResponder:self.mainWebView];
  }
  [self evalMainJS:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setMode('presenter');"];
}

- (void)menuModeStage:(id)sender {
  (void)sender;
  if (self.mainWindow != nil && self.mainWebView != nil) {
    [self.mainWindow makeFirstResponder:self.mainWebView];
  }
  [self evalMainJS:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setMode('stage');"];
}

- (void)menuToggleFreeze:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.DeckavoxAppBridge && window.DeckavoxAppBridge.toggleFreeze();"];
}

- (void)menuStartPresentation:(id)sender {
  (void)sender;
  [self startNativePresentation];
}

- (void)startNativePresentation {
  if (self.liveUrl == nil) {
    return;
  }
  NSArray<NSScreen*>* screens = [NSScreen screens];
  if (screens.count > 1) {
    // Dual-monitor / projector connected: Stage fullscreen on external screen, Presenter on MacBook
    [self menuOpenDualStage:nil];
    [self evalMainJS:
              @"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setPresenting(true, 'presenter');"];
  } else {
    // Single-screen: full-bleed Stage right on the main window in macOS fullscreen!
    [self evalMainJS:
              @"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setPresenting(true, 'stage');"];
    if (self.mainWindow != nil &&
        (self.mainWindow.styleMask & NSWindowStyleMaskFullScreen) == 0) {
      [self.mainWindow toggleFullScreen:nil];
    }
  }
}

- (void)closeStageWindowSafely {
  if (self.stageWebView != nil) {
    [self.stageWebView.configuration.userContentController
        removeScriptMessageHandlerForName:@"deckavoxHost"];
    self.stageWebView.UIDelegate = nil;
    self.stageWebView = nil;
  }
  if (self.stageWindow != nil) {
    NSWindow* winToClose = self.stageWindow;
    winToClose.delegate = nil;
    self.stageWindow = nil;
    [winToClose orderOut:nil];
    [winToClose close];
  }
}

- (void)stopNativePresentation {
  [self closeStageWindowSafely];
  if (self.mainWindow != nil && (self.mainWindow.styleMask & NSWindowStyleMaskFullScreen) != 0) {
    [self.mainWindow toggleFullScreen:nil];
  }
  if (self.mainWindow != nil) {
    [self.mainWindow makeKeyAndOrderFront:nil];
    if (self.mainWebView != nil) {
      [self.mainWindow makeFirstResponder:self.mainWebView];
    }
  }
  [self evalMainJS:
            @"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setPresenting(false, 'edit');"];
}

- (void)userContentController:(WKUserContentController*)userContentController
      didReceiveScriptMessage:(WKScriptMessage*)message {
  (void)userContentController;
  if (![message.name isEqualToString:@"deckavoxHost"]) {
    return;
  }
  if (![message.body isKindOfClass:[NSDictionary class]]) {
    return;
  }
  NSDictionary* dict = (NSDictionary*)message.body;
  NSString* action = dict[@"action"];
  if ([action isEqualToString:@"start_present"]) {
    self.isPresentingSession = YES;
    dispatch_async(dispatch_get_main_queue(), ^{
      [self startNativePresentation];
    });
  } else if ([action isEqualToString:@"stop_present"]) {
    self.isPresentingSession = NO;
    dispatch_async(dispatch_get_main_queue(), ^{
      [self stopNativePresentation];
    });
  } else if ([action isEqualToString:@"state_heartbeat"]) {
    NSString* sid = dict[@"slide_id"];
    if ([sid isKindOfClass:[NSString class]] && sid.length > 0) {
      self.lastKnownSlideId = sid;
    }
    if (message.webView != self.stageWebView) {
      NSString* mode = dict[@"mode"];
      if ([mode isKindOfClass:[NSString class]] && mode.length > 0) {
        self.lastKnownMode = mode;
      }
    }
    NSNumber* pres = dict[@"presenting"];
    if ([pres isKindOfClass:[NSNumber class]]) {
      self.isPresentingSession = pres.boolValue;
    }
  } else if ([action isEqualToString:@"request_update_status"]) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self.updateStatusState == nil) {
        [self loadCachedUpdateStatus];
      }
      [self pushUpdateStatusToWebView];
    });
  } else if ([action isEqualToString:@"open_update_url"]) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self.updateReleaseUrl.length > 0 &&
          [self.updateReleaseUrl hasPrefix:@"https://github.com/R1CcKk/deckavox/releases"]) {
        NSURL* target = [NSURL URLWithString:self.updateReleaseUrl];
        if (target != nil) {
          [[NSWorkspace sharedWorkspace] openURL:target];
        }
      }
    });
  } else if ([action isEqualToString:@"request_italian_model_status"]) {
    dispatch_async(dispatch_get_main_queue(), ^{
      [self pushItalianModelStatusToWebView];
    });
  } else if ([action isEqualToString:@"download_italian_model"]) {
    dispatch_async(dispatch_get_main_queue(), ^{
      [self startItalianModelDownload];
    });
  } else if ([action isEqualToString:@"cancel_italian_model_download"]) {
    dispatch_async(dispatch_get_main_queue(), ^{
      [self cancelItalianModelDownload];
    });
  } else if ([action isEqualToString:@"delete_italian_model"]) {
    dispatch_async(dispatch_get_main_queue(), ^{
      [self deleteItalianModel];
    });
  }
}

- (void)menuOpenDualStage:(id)sender {
  (void)sender;
  if (self.liveUrl == nil) {
    return;
  }
  if (self.stageWindow != nil) {
    [self.stageWindow makeKeyAndOrderFront:nil];
    return;
  }

  // Place automatically on external monitor/projector if connected!
  NSArray<NSScreen*>* screens = [NSScreen screens];
  NSScreen* targetScreen = (screens.count > 1) ? screens.lastObject : [NSScreen mainScreen];
  NSRect frame = (screens.count > 1)
                     ? targetScreen.frame
                     : NSMakeRect(160, 120, 1120, 660);

  NSWindowStyleMask style =
      (screens.count > 1)
          ? (NSWindowStyleMaskBorderless | NSWindowStyleMaskResizable)
          : (NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable |
             NSWindowStyleMaskMiniaturizable);
  NSWindow* win = [[DeckavoxWindow alloc] initWithContentRect:frame
                                                    styleMask:style
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
  win.title = @"Deckavox — Audience Stage";
  win.releasedWhenClosed = NO;
  win.backgroundColor = [NSColor blackColor];
  win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  win.delegate = self;

  WKWebViewConfiguration* cfg = [[WKWebViewConfiguration alloc] init];
  [cfg.userContentController addScriptMessageHandler:self name:@"deckavoxHost"];
  WKWebView* wv = [[WKWebView alloc] initWithFrame:win.contentView.bounds configuration:cfg];
  wv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  wv.UIDelegate = self;
  [win.contentView addSubview:wv];

  NSString* stageUrlStr = [self.liveUrl stringByAppendingString:@"&mode=stage&presenting=1"];
  [wv loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:stageUrlStr]]];

  self.stageWindow = win;
  self.stageWebView = wv;
  [win orderFront:nil];
  if (self.mainWindow != nil) {
    [self.mainWindow makeKeyAndOrderFront:nil];
    if (self.mainWebView != nil) {
      [self.mainWindow makeFirstResponder:self.mainWebView];
    }
  }

  // Auto-switch main MacBook window to Presenter mode for dual-monitor talks!
  [self evalMainJS:
            @"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setPresenting(true, 'presenter');"];
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification {
  if (notification.object == self.mainWindow && self.mainWebView != nil) {
    [self.mainWindow makeFirstResponder:self.mainWebView];
  }
}

- (void)windowDidExitFullScreen:(NSNotification*)notification {
  if (notification.object == self.mainWindow && self.isPresentingSession &&
      self.stageWindow == nil) {
    self.isPresentingSession = NO;
    [self evalMainJS:
              @"window.DeckavoxAppBridge && window.DeckavoxAppBridge.setPresenting(false, 'edit');"];
  }
}

- (void)windowWillClose:(NSNotification*)notification {
  if (notification.object == self.stageWindow) {
    if (self.stageWebView != nil) {
      [self.stageWebView.configuration.userContentController
          removeScriptMessageHandlerForName:@"deckavoxHost"];
      self.stageWebView.UIDelegate = nil;
      self.stageWebView = nil;
    }
    self.stageWindow = nil;
  }
}

// Enable native <input type="file"> picker inside WKWebView
- (void)webView:(WKWebView*)webView
    runOpenPanelWithParameters:(WKOpenPanelParameters*)parameters
              initiatedByFrame:(WKFrameInfo*)frame
             completionHandler:(void (^)(NSArray<NSURL*>* _Nullable URLs))completionHandler {
  (void)webView;
  (void)frame;
  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
  [panel beginSheetModalForWindow:self.mainWindow
                completionHandler:^(NSModalResponse result) {
                  if (result == NSModalResponseOK) {
                    completionHandler(panel.URLs);
                  } else {
                    completionHandler(nil);
                  }
                }];
}

// Enable native Save As / Rename prompt inside WKWebView
- (void)webView:(WKWebView*)webView
    runJavaScriptTextInputPanelWithPrompt:(NSString*)prompt
                              defaultText:(NSString*)defaultText
                         initiatedByFrame:(WKFrameInfo*)frame
                        completionHandler:(void (^)(NSString* _Nullable result))completionHandler {
  (void)webView;
  (void)frame;
  NSAlert* alert = [[NSAlert alloc] init];
  alert.messageText = (prompt != nil) ? prompt : @"Input";
  [alert addButtonWithTitle:@"OK"];
  [alert addButtonWithTitle:@"Cancel"];
  NSTextField* field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 280, 24)];
  field.stringValue = (defaultText != nil) ? defaultText : @"";
  alert.accessoryView = field;
  [alert.window setInitialFirstResponder:field];
  if ([alert runModal] == NSAlertFirstButtonReturn) {
    completionHandler(field.stringValue);
  } else {
    completionHandler(nil);
  }
}

// Enable native Delete confirmation dialog inside WKWebView
- (void)webView:(WKWebView*)webView
    runJavaScriptConfirmPanelWithMessage:(NSString*)message
                        initiatedByFrame:(WKFrameInfo*)frame
                       completionHandler:(void (^)(BOOL result))completionHandler {
  (void)webView;
  (void)frame;
  NSAlert* alert = [[NSAlert alloc] init];
  alert.messageText = (message != nil) ? message : @"Confirm";
  [alert addButtonWithTitle:@"Confirm"];
  [alert addButtonWithTitle:@"Cancel"];
  completionHandler([alert runModal] == NSAlertFirstButtonReturn);
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
  (void)notification;
  NSString* iconPath = [[NSBundle mainBundle] pathForResource:@"Deckavox" ofType:@"icns"];
  if (iconPath != nil) {
    NSImage* appIcon = [[NSImage alloc] initWithContentsOfFile:iconPath];
    if (appIcon != nil) {
      [NSApp setApplicationIconImage:appIcon];
    }
  }
  [self buildMenuBar];

  NSRect frame = NSMakeRect(80, 80, 1440, 900);
  NSWindowStyleMask style =
      NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
      NSWindowStyleMaskResizable;
  NSWindow* win = [[DeckavoxWindow alloc] initWithContentRect:frame
                                                    styleMask:style
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
  win.title = @"Deckavox";
  win.releasedWhenClosed = NO;
  win.backgroundColor = [NSColor colorWithRed:0.035 green:0.035 blue:0.043 alpha:1.0];
  win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  win.titlebarAppearsTransparent = YES;
  win.delegate = self;
  [win center];

  WKWebViewConfiguration* cfg = [[WKWebViewConfiguration alloc] init];
  [cfg.userContentController addScriptMessageHandler:self name:@"deckavoxHost"];
  WKWebView* wv = [[WKWebView alloc] initWithFrame:win.contentView.bounds configuration:cfg];
  wv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  wv.UIDelegate = self;
  [win.contentView addSubview:wv];

  self.mainWindow = win;
  self.mainWebView = wv;
  self.didFinishLaunching = YES;
  [win makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];

  const BOOL hasDirectFile = (self.pendingOpenDeckPath.length > 0);
  self.openInProjectHub = !hasDirectFile;
  NSString* initialDeck =
      hasDirectFile ? self.pendingOpenDeckPath : [self resolveDefaultDeckPath];
  self.pendingOpenDeckPath = nil;

  [[NSNotificationCenter defaultCenter]
      addObserver:self
         selector:@selector(handleScreenParametersChanged:)
             name:NSApplicationDidChangeScreenParametersNotification
           object:nil];

  [self startEngineWithDeck:initialDeck];

  // Quietly check GitHub Releases once per 24h after startup (never blocks launch or talks).
  __weak DeckavoxAppDelegate* weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(3.5 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   [weakSelf checkForUpdatesUserInitiated:NO];
                 });
}

// Automatically recovers Dual-Monitor Stage placement when HDMI / USB-C projectors hot-plug!
- (void)handleScreenParametersChanged:(NSNotification*)notification {
  (void)notification;
  NSArray<NSScreen*>* screens = [NSScreen screens];
  if (self.stageWindow != nil) {
    if (screens.count > 1) {
      NSScreen* ext = screens.lastObject;
      self.stageWindow.styleMask = NSWindowStyleMaskBorderless | NSWindowStyleMaskResizable;
      [self.stageWindow setFrame:ext.frame display:YES animate:NO];
      [self.stageWindow orderFront:nil];
      if (self.mainWindow != nil) {
        [self.mainWindow makeKeyAndOrderFront:nil];
      }
    } else {
      // External projector unplugged: keep Stage safely reachable on the laptop display.
      self.stageWindow.styleMask =
          NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable |
          NSWindowStyleMaskMiniaturizable;
      [self.stageWindow setFrame:NSMakeRect(160, 120, 1080, 640) display:YES animate:NO];
      [self.stageWindow center];
    }
  } else if (self.isPresentingSession && screens.count > 1 && self.liveUrl != nil) {
    // Presenter plugged in a projector mid-talk: auto-launch Stage on the external screen!
    [self menuOpenDualStage:nil];
  }
}

// Handle Finder double-click or "Open With Deckavox" on .dvox / .deck.json files
- (void)application:(NSApplication*)application openURLs:(NSArray<NSURL*>*)urls {
  (void)application;
  for (NSURL* url in urls) {
    if (!url.isFileURL) {
      continue;
    }
    NSString* path = url.path;
    if (path.length == 0) {
      continue;
    }
    self.openInProjectHub = NO;
    if (self.didFinishLaunching) {
      [self startEngineWithDeck:path];
    } else {
      self.pendingOpenDeckPath = path;
    }
    break;
  }
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
  (void)sender;
  return YES;
}

- (void)applicationWillTerminate:(NSNotification*)notification {
  (void)notification;
  self.isShuttingDown = YES;
  if (self.modelDownloadTask != nil) {
    [self.modelDownloadTask cancel];
    self.modelDownloadTask = nil;
  }
  if (self.modelDownloadSession != nil) {
    [self.modelDownloadSession invalidateAndCancel];
    self.modelDownloadSession = nil;
  }
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [self stopEngine];
}

@end

int main(int argc, const char* argv[]) {
  (void)argc;
  (void)argv;
  @autoreleasepool {
    NSApplication* app = [NSApplication sharedApplication];
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    DeckavoxAppDelegate* delegate = [[DeckavoxAppDelegate alloc] init];
    app.delegate = delegate;
    [app run];
  }
  return 0;
}
