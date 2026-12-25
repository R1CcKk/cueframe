// Cueframe Native macOS Desktop Shell (AppKit + WKWebView + Dual-Monitor Presenter/Stage).
// Launches the local C++20 engine (`cueframe_cli --live`) in process isolation, reads the
// ephemeral 256-bit authenticated loopback URL, and renders the Studio UI natively with zero
// terminal window, native Menu Bar, file pickers, and Dual-Monitor Stage support.

#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>

#include <csignal>
#include <filesystem>
#include <string>

#ifndef CUEFRAME_DEFAULT_UI_DIR
#define CUEFRAME_DEFAULT_UI_DIR ""
#endif
#ifndef CUEFRAME_DEFAULT_EXAMPLES_DIR
#define CUEFRAME_DEFAULT_EXAMPLES_DIR ""
#endif
#ifndef CUEFRAME_DEFAULT_WHISPER_MODEL
#define CUEFRAME_DEFAULT_WHISPER_MODEL ""
#endif

// Custom NSWindow subclass that silences macOS AppKit's default NSBeep() when
// presentation hotkeys (1-9, 0, C, G, arrows) handled in WKWebView bubble up.
@interface CueframeWindow : NSWindow
@end

@implementation CueframeWindow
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

@interface CueframeAppDelegate
    : NSObject <NSApplicationDelegate, WKUIDelegate, WKScriptMessageHandler, NSWindowDelegate>
@property(strong) NSWindow* mainWindow;
@property(strong) WKWebView* mainWebView;
@property(strong) NSWindow* stageWindow;
@property(strong) WKWebView* stageWebView;
@property(strong) NSTask* engineTask;
@property(strong) NSPipe* stdoutPipe;
@property(strong) NSPipe* stderrPipe;
@property(strong) NSMutableString* stdoutBuffer;
@property(strong) NSMutableString* stderrBuffer;
@property(copy) NSString* liveUrl;
@property(copy) NSString* activeDeckPath;
@property(copy) NSString* pendingOpenDeckPath;
@property(copy) NSString* lastKnownSlideId;
@property(copy) NSString* lastKnownMode;
@property(assign) BOOL didFinishLaunching;
@property(assign) BOOL openInProjectHub;
@property(assign) BOOL isPresentingSession;
@property(assign) BOOL isRecoveringEngine;
@property(assign) BOOL isShuttingDown;
@property(assign) NSInteger autoRestartAttempts;
@end

@implementation CueframeAppDelegate

- (NSString*)resolveEngineBinaryPath {
  NSBundle* bundle = [NSBundle mainBundle];
  NSString* bundled = [[bundle bundlePath] stringByAppendingPathComponent:@"Contents/MacOS/cueframe_cli"];
  if ([[NSFileManager defaultManager] isExecutableFileAtPath:bundled]) {
    return bundled;
  }
  // Dev build tree fallback: cueframe_cli sits right next to Cueframe.app
  NSString* parentDir = [[bundle bundlePath] stringByDeletingLastPathComponent];
  NSString* sibling = [parentDir stringByAppendingPathComponent:@"cueframe_cli"];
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
  return @CUEFRAME_DEFAULT_UI_DIR;
}

- (NSString*)userProjectsDirectory {
  return [NSHomeDirectory() stringByAppendingPathComponent:@"Documents/Cueframe"];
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
  NSString* bundledExamples =
      [[[NSBundle mainBundle] resourcePath] stringByAppendingPathComponent:@"examples"];
  NSString* srcExamples =
      [fm fileExistsAtPath:[bundledExamples
                               stringByAppendingPathComponent:@"cueframe_showcase_demo.deck.json"]]
          ? bundledExamples
          : @CUEFRAME_DEFAULT_EXAMPLES_DIR;

  NSString* starterDeck = [workspaceDir stringByAppendingPathComponent:@"cueframe_showcase_demo.cfm"];
  if (![fm fileExistsAtPath:starterDeck]) {
    NSString* srcDeck =
        [srcExamples stringByAppendingPathComponent:@"cueframe_showcase_demo.deck.json"];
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
    if (![fm fileExistsAtPath:dstSub]) {
      [fm copyItemAtPath:srcSub toPath:dstSub error:nil];
    } else {
      // Merge any newly added starter assets without overwriting existing user files
      NSArray<NSString*>* items = [fm contentsOfDirectoryAtPath:srcSub error:nil];
      for (NSString* item in items) {
        NSString* srcItem = [srcSub stringByAppendingPathComponent:item];
        NSString* dstItem = [dstSub stringByAppendingPathComponent:item];
        if (![fm fileExistsAtPath:dstItem]) {
          [fm copyItemAtPath:srcItem toPath:dstItem error:nil];
        }
      }
    }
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
          stringByAppendingPathComponent:@"examples/cueframe_showcase_demo.deck.json"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:bundled]) {
    return bundled;
  }
  NSString* devDeck =
      [@CUEFRAME_DEFAULT_EXAMPLES_DIR stringByAppendingPathComponent:@"cueframe_showcase_demo.deck.json"];
  return devDeck;
}

- (NSString*)resolveWhisperModelPath {
  NSString* appSupport = [NSHomeDirectory()
      stringByAppendingPathComponent:@"Library/Application Support/Cueframe/models/ggml-base.bin"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:appSupport]) {
    return appSupport;
  }
  NSString* bundled =
      [[[NSBundle mainBundle] resourcePath] stringByAppendingPathComponent:@"models/ggml-base.bin"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:bundled]) {
    return bundled;
  }
  return @CUEFRAME_DEFAULT_WHISPER_MODEL;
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
       "<div class='logo'>Cueframe</div>"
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
    self.mainWindow.title = @"Cueframe";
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
    alert.messageText = @"Cueframe Engine Binary Not Found";
    alert.informativeText = @"Expected cueframe_cli inside Cueframe.app/Contents/MacOS or build dir.";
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
  env[@"CUEFRAME_UI_DIR"] = [self resolveUiDir];
  NSString* bundledFw =
      [[[NSBundle mainBundle] bundlePath] stringByAppendingPathComponent:@"Contents/Frameworks"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:bundledFw]) {
    env[@"CUEFRAME_GGML_BACKEND_DIR"] = bundledFw;
  }
  NSString* modelPath = [self resolveWhisperModelPath];
  if (modelPath.length > 0 && [[NSFileManager defaultManager] fileExistsAtPath:modelPath]) {
    env[@"CUEFRAME_WHISPER_MODEL"] = modelPath;
  }
  task.environment = env;

  NSPipe* pipe = [NSPipe pipe];
  NSPipe* errPipe = [NSPipe pipe];
  task.standardOutput = pipe;
  task.standardError = errPipe;
  self.stdoutPipe = pipe;
  self.stderrPipe = errPipe;
  self.engineTask = task;

  __weak CueframeAppDelegate* weakSelf = self;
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
      CueframeAppDelegate* strongSelf = weakSelf;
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
      CueframeAppDelegate* strongSelf = weakSelf;
      if (strongSelf == nil || strongSelf.engineTask != terminatedTask || strongSelf.isShuttingDown) {
        return;
      }
      if (strongSelf.liveUrl == nil && !strongSelf.isRecoveringEngine) {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText =
            [NSString stringWithFormat:@"Cueframe Engine Exited (code %d)", status];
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
      CueframeAppDelegate* strongSelf = weakSelf;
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
    alert.messageText = @"Failed to Start Cueframe Engine";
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
  NSMenu* appMenu = [[NSMenu alloc] initWithTitle:@"Cueframe"];
  [appMenu addItemWithTitle:@"About Cueframe"
                     action:@selector(orderFrontStandardAboutPanel:)
              keyEquivalent:@""];
  [appMenu addItem:[NSMenuItem separatorItem]];
  [appMenu addItemWithTitle:@"Quit Cueframe" action:@selector(terminate:) keyEquivalent:@"q"];
  appItem.submenu = appMenu;
  [mainMenu addItem:appItem];

  // 2. File Menu
  NSMenuItem* fileItem = [[NSMenuItem alloc] init];
  NSMenu* fileMenu = [[NSMenu alloc] initWithTitle:@"File"];
  [fileMenu addItemWithTitle:@"Import Presentation (PPTX / PDF)…"
                      action:@selector(menuImportPresentation:)
               keyEquivalent:@"o"];
  NSMenuItem* openProj = [[NSMenuItem alloc] initWithTitle:@"Open Deck Project (.cfm / .deck.json)…"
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

- (void)evalMainJS:(NSString*)js {
  if (self.mainWebView != nil) {
    [self.mainWebView evaluateJavaScript:js completionHandler:nil];
  }
}

- (void)menuImportPresentation:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.CueframeAppBridge && window.CueframeAppBridge.openImport();"];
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
  UTType* cfmType = [UTType typeWithFilenameExtension:@"cfm"];
  if (cfmType != nil) {
    [allowed insertObject:cfmType atIndex:0];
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
  [self evalMainJS:@"window.CueframeAppBridge && window.CueframeAppBridge.save();"];
}

- (void)menuUndo:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.CueframeAppBridge && window.CueframeAppBridge.undo();"];
}

- (void)menuRedo:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.CueframeAppBridge && window.CueframeAppBridge.redo();"];
}

- (void)menuModeEdit:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.CueframeAppBridge && window.CueframeAppBridge.setMode('edit');"];
}

- (void)menuModePresenter:(id)sender {
  (void)sender;
  if (self.mainWindow != nil && self.mainWebView != nil) {
    [self.mainWindow makeFirstResponder:self.mainWebView];
  }
  [self evalMainJS:@"window.CueframeAppBridge && window.CueframeAppBridge.setMode('presenter');"];
}

- (void)menuModeStage:(id)sender {
  (void)sender;
  if (self.mainWindow != nil && self.mainWebView != nil) {
    [self.mainWindow makeFirstResponder:self.mainWebView];
  }
  [self evalMainJS:@"window.CueframeAppBridge && window.CueframeAppBridge.setMode('stage');"];
}

- (void)menuToggleFreeze:(id)sender {
  (void)sender;
  [self evalMainJS:@"window.CueframeAppBridge && window.CueframeAppBridge.toggleFreeze();"];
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
              @"window.CueframeAppBridge && window.CueframeAppBridge.setPresenting(true, 'presenter');"];
  } else {
    // Single-screen: full-bleed Stage right on the main window in macOS fullscreen!
    [self evalMainJS:
              @"window.CueframeAppBridge && window.CueframeAppBridge.setPresenting(true, 'stage');"];
    if (self.mainWindow != nil &&
        (self.mainWindow.styleMask & NSWindowStyleMaskFullScreen) == 0) {
      [self.mainWindow toggleFullScreen:nil];
    }
  }
}

- (void)closeStageWindowSafely {
  if (self.stageWebView != nil) {
    [self.stageWebView.configuration.userContentController
        removeScriptMessageHandlerForName:@"cueframeHost"];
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
            @"window.CueframeAppBridge && window.CueframeAppBridge.setPresenting(false, 'edit');"];
}

- (void)userContentController:(WKUserContentController*)userContentController
      didReceiveScriptMessage:(WKScriptMessage*)message {
  (void)userContentController;
  if (![message.name isEqualToString:@"cueframeHost"]) {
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
  NSWindow* win = [[CueframeWindow alloc] initWithContentRect:frame
                                                    styleMask:style
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
  win.title = @"Cueframe — Audience Stage";
  win.releasedWhenClosed = NO;
  win.backgroundColor = [NSColor blackColor];
  win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  win.delegate = self;

  WKWebViewConfiguration* cfg = [[WKWebViewConfiguration alloc] init];
  [cfg.userContentController addScriptMessageHandler:self name:@"cueframeHost"];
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
            @"window.CueframeAppBridge && window.CueframeAppBridge.setPresenting(true, 'presenter');"];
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
              @"window.CueframeAppBridge && window.CueframeAppBridge.setPresenting(false, 'edit');"];
  }
}

- (void)windowWillClose:(NSNotification*)notification {
  if (notification.object == self.stageWindow) {
    if (self.stageWebView != nil) {
      [self.stageWebView.configuration.userContentController
          removeScriptMessageHandlerForName:@"cueframeHost"];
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
  NSString* iconPath = [[NSBundle mainBundle] pathForResource:@"Cueframe" ofType:@"icns"];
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
  NSWindow* win = [[CueframeWindow alloc] initWithContentRect:frame
                                                    styleMask:style
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
  win.title = @"Cueframe";
  win.releasedWhenClosed = NO;
  win.backgroundColor = [NSColor colorWithRed:0.035 green:0.035 blue:0.043 alpha:1.0];
  win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  win.titlebarAppearsTransparent = YES;
  win.delegate = self;
  [win center];

  WKWebViewConfiguration* cfg = [[WKWebViewConfiguration alloc] init];
  [cfg.userContentController addScriptMessageHandler:self name:@"cueframeHost"];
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

// Handle Finder double-click or "Open With Cueframe" on .cfm / .deck.json files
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
    CueframeAppDelegate* delegate = [[CueframeAppDelegate alloc] init];
    app.delegate = delegate;
    [app run];
  }
  return 0;
}
