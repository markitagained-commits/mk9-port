/**
 * @file    ios/mk9_ios_app.mm
 * @brief   ios-port (2026-11-30): the launcher shown before the game starts.
 *
 * Runs on the main thread inside SDL_main (rex_ios_prelaunch, called by windowed_app_main_sdl.cpp before SDL video
 * starts), in a window of its own with a nested run loop until the player taps Play:
 *   - game files: Documents/game_root (Files app > On My iPhone > MK9). Import an Xbox 360 ISO (extracted with the
 *     XDVDFS reader from Theft4-MetalFX, verified file by file) or an extracted game folder, from the Files picker,
 *     or extract an ISO already copied into Documents.
 *   - settings: upscaler (MetalFX / bilinear; whether this device's GPU supports MetalFX is shown) and render
 *     resolution; passed to the game as command-line cvars (--ios_upscaler, --renut_resolution), which outrank
 *     mk9.toml. Stored in NSUserDefaults.
 *   - build 7: movement controls (d-pad + stick / stick / d-pad -> --touch_controls_movement), the performance overlay
 *     (--mk9_perf_overlay, with --mk9_perf=1 for the per-thread and GPU times) and a one-launch audio recording for
 *     diagnostics (--audio_dump_output_s / --audio_dump_output_from_s -> Documents/audio_output.wav).
 * Logs, mk9.toml, the pipeline cache and saves live in Documents too, so they can be shared from the Files app.
 */
#include <algorithm>
#include <string>
#include <thread>
#include <vector>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "ios/mk9_xiso.h"

namespace {

NSString *DocumentsDir() {
  return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
}
NSString *GameRoot() {
  return [DocumentsDir() stringByAppendingPathComponent:@"game_root"];
}
bool GamePresent() {
  NSFileManager *fm = NSFileManager.defaultManager;
  return [fm fileExistsAtPath:[GameRoot() stringByAppendingPathComponent:@"default.xex"]] ||
         [fm fileExistsAtPath:[GameRoot() stringByAppendingPathComponent:@"Default.xex"]];
}
NSString *IsoInDocuments() {
  for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:DocumentsDir() error:nil]) {
    if ([name.pathExtension.lowercaseString isEqualToString:@"iso"])
      return [DocumentsDir() stringByAppendingPathComponent:name];
  }
  return nil;
}
bool MetalFXSupported() {
  if (@available(iOS 16.0, *)) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    return device && [MTLFXSpatialScalerDescriptor supportsDevice:device];
  }
  return false;
}

}  // namespace

@interface MK9Launcher : UIViewController <UIDocumentPickerDelegate>
@property(nonatomic) BOOL done;
@property(nonatomic) BOOL busy;
@property(nonatomic) BOOL pickingFolder;
@property(nonatomic) BOOL recordAudioThisLaunch;
@property(nonatomic, strong) UILabel *status;
@property(nonatomic, strong) UIProgressView *progress;
@property(nonatomic, strong) UIButton *play;
@property(nonatomic, strong) UIButton *extractLocal;
@property(nonatomic, strong) UISegmentedControl *upscaler;
@property(nonatomic, strong) UISegmentedControl *resolution;
@property(nonatomic, strong) UISegmentedControl *movement;
@property(nonatomic, strong) UISegmentedControl *perfOverlay;
@property(nonatomic, strong) UISegmentedControl *recordAudio;
@end

static NSArray<NSString *> *kResolutions = @[ @"360p", @"480p", @"540p", @"720p" ];
// ios-port (build 7): touch_controls_movement values, in the order of the Movement control's segments.
static NSArray<NSString *> *kMovements = @[ @"both", @"joystick", @"dpad" ];

@implementation MK9Launcher

- (UIButton *)button:(NSString *)title action:(SEL)action {
  UIButton *b = [UIButton buttonWithType:UIButtonTypeSystem];
  [b setTitle:title forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont boldSystemFontOfSize:20];
  b.backgroundColor = [UIColor colorWithWhite:0.18 alpha:1];
  b.layer.cornerRadius = 10;
  b.contentEdgeInsets = UIEdgeInsetsMake(10, 18, 10, 18);
  [b setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
  [b setTitleColor:UIColor.grayColor forState:UIControlStateDisabled];
  [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return b;
}

- (UILabel *)label:(NSString *)text size:(CGFloat)size bold:(BOOL)bold {
  UILabel *l = [UILabel new];
  l.text = text;
  l.textColor = UIColor.whiteColor;
  l.numberOfLines = 0;
  l.textAlignment = NSTextAlignmentCenter;
  l.font = bold ? [UIFont boldSystemFontOfSize:size] : [UIFont systemFontOfSize:size];
  return l;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = UIColor.blackColor;
  NSUserDefaults *d = NSUserDefaults.standardUserDefaults;

  UILabel *title = [self label:@"MK9" size:34 bold:YES];
  self.status = [self label:@"" size:15 bold:NO];
  self.progress = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
  self.progress.hidden = YES;

  self.play = [self button:@"Play" action:@selector(onPlay)];
  UIButton *iso = [self button:@"Import ISO…" action:@selector(onImportIso)];
  UIButton *folder = [self button:@"Import game folder…" action:@selector(onImportFolder)];
  self.extractLocal = [self button:@"Extract ISO from Documents" action:@selector(onExtractLocal)];
  UIStackView *buttons = [[UIStackView alloc] initWithArrangedSubviews:@[ self.play, iso, folder, self.extractLocal ]];
  buttons.axis = UILayoutConstraintAxisHorizontal;
  buttons.spacing = 12;
  buttons.distribution = UIStackViewDistributionFillProportionally;

  const bool metalfx = MetalFXSupported();
  self.upscaler = [[UISegmentedControl alloc] initWithItems:@[ @"MetalFX", @"Bilinear" ]];
  self.upscaler.selectedSegmentIndex = [[d stringForKey:@"MK9Upscaler"] isEqualToString:@"bilinear"] ? 1 : 0;
  UILabel *upscalerNote =
      [self label:metalfx ? @"Upscaler — MetalFX is supported on this iPhone."
                          : @"Upscaler — MetalFX is not available here (needs iOS 16 and a GPU that "
                            @"MTLFXSpatialScalerDescriptor supportsDevice: accepts): the picture is scaled with plain "
                            @"bilinear filtering."
             size:13
             bold:NO];

  self.resolution = [[UISegmentedControl alloc] initWithItems:kResolutions];
  NSString *res = [d stringForKey:@"MK9Resolution"] ?: @"540p";
  NSUInteger idx = [kResolutions indexOfObject:res];
  self.resolution.selectedSegmentIndex = idx == NSNotFound ? 2 : NSInteger(idx);
  UILabel *resNote = [self label:@"Render resolution (always 60 fps). 540p is the iPhone XR default." size:13 bold:NO];
  // ios-port (build 7): movement controls, performance overlay, audio recording.
  self.movement = [[UISegmentedControl alloc] initWithItems:@[ @"D-pad + stick", @"Stick only", @"D-pad only" ]];
  NSUInteger mv = [kMovements indexOfObject:[d stringForKey:@"MK9Movement"] ?: @"both"];
  self.movement.selectedSegmentIndex = mv == NSNotFound ? 0 : NSInteger(mv);
  UILabel *movementNote = [self label:@"On-screen movement: d-pad (bottom-left corner) and the floating stick together, "
                                      @"or just one of them."
                                 size:13
                                 bold:NO];
  self.perfOverlay = [[UISegmentedControl alloc] initWithItems:@[ @"Off", @"On" ]];
  self.perfOverlay.selectedSegmentIndex = [d boolForKey:@"MK9PerfOverlay"] ? 1 : 0;
  UILabel *perfNote = [self label:@"Performance overlay: FPS, frame times, game / render / GPU ms, memory, heat and "
                                  @"audio underruns at the top of the screen (also writes logs/perf.txt)."
                             size:13
                             bold:NO];
  self.recordAudio = [[UISegmentedControl alloc] initWithItems:@[ @"Off", @"Record on this launch" ]];
  self.recordAudio.selectedSegmentIndex = 0;
  UILabel *recordNote = [self label:@"Audio diagnostics: saves 30 s of exactly what the game sends to the speaker, "
                                    @"starting 20 s after Play, as audio_output.wav in Files › On My iPhone › MK9."
                               size:13
                               bold:NO];
  UILabel *help = [self label:@"Your own Xbox 360 disc only. You can also copy an ISO or the extracted game_root "
                              @"folder into Files › On My iPhone › MK9. Logs are in the logs folder there."
                         size:12
                         bold:NO];
  help.textColor = UIColor.lightGrayColor;

  UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[
    title, self.status, self.progress, buttons, upscalerNote, self.upscaler, resNote, self.resolution, movementNote,
    self.movement, perfNote, self.perfOverlay, recordNote, self.recordAudio, help
  ]];
  stack.axis = UILayoutConstraintAxisVertical;
  stack.alignment = UIStackViewAlignmentCenter;
  stack.spacing = 10;
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  UIScrollView *scroll = [UIScrollView new];
  scroll.translatesAutoresizingMaskIntoConstraints = NO;
  [self.view addSubview:scroll];
  [scroll addSubview:stack];
  UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
    [scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
    [scroll.topAnchor constraintEqualToAnchor:safe.topAnchor],
    [scroll.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],
    [stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:12],
    [stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-12],
    [stack.centerXAnchor constraintEqualToAnchor:scroll.centerXAnchor],
    [stack.widthAnchor constraintEqualToAnchor:scroll.widthAnchor constant:-32],
    [self.progress.widthAnchor constraintEqualToAnchor:stack.widthAnchor multiplier:0.6],
  ]];
  [self refresh];
}

- (BOOL)prefersStatusBarHidden {
  return YES;
}
- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  return UIInterfaceOrientationMaskLandscape;
}

- (void)refresh {
  const bool present = GamePresent();
  NSString *iso = IsoInDocuments();
  self.play.enabled = present && !self.busy;
  self.extractLocal.hidden = present || iso == nil;
  if (!self.busy) {
    self.status.text = present ? @"Game files found. Ready to play."
                               : (iso ? [NSString stringWithFormat:@"Found %@ in Documents: tap Extract.",
                                                                   iso.lastPathComponent]
                                      : @"No game files yet: import your Xbox 360 ISO or the extracted game folder.");
  }
}

- (void)onPlay {
  NSUserDefaults *d = NSUserDefaults.standardUserDefaults;
  [d setObject:self.upscaler.selectedSegmentIndex == 1 ? @"bilinear" : @"metalfx" forKey:@"MK9Upscaler"];
  [d setObject:kResolutions[NSUInteger(self.resolution.selectedSegmentIndex)] forKey:@"MK9Resolution"];
  [d setObject:kMovements[NSUInteger(std::max<NSInteger>(0, self.movement.selectedSegmentIndex))] forKey:@"MK9Movement"];
  [d setBool:self.perfOverlay.selectedSegmentIndex == 1 forKey:@"MK9PerfOverlay"];
  self.recordAudioThisLaunch = self.recordAudio.selectedSegmentIndex == 1;  // one launch only, never stored
  self.done = YES;
}

- (void)presentPicker:(BOOL)folder {
  if (self.busy)
    return;
  self.pickingFolder = folder;
  UIDocumentPickerViewController *picker;
  if (@available(iOS 14.0, *)) {
    picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:folder ? @[ UTTypeFolder ] : @[ UTTypeData, UTTypeDiskImage ]
                           asCopy:NO];
  } else {
    return;
  }
  picker.delegate = self;
  picker.allowsMultipleSelection = NO;
  [self presentViewController:picker animated:YES completion:nil];
}
- (void)onImportIso {
  [self presentPicker:NO];
}
- (void)onImportFolder {
  [self presentPicker:YES];
}
- (void)onExtractLocal {
  NSString *iso = IsoInDocuments();
  if (iso)
    [self extractIso:[NSURL fileURLWithPath:iso] scoped:NO];
}

- (void)setBusyText:(NSString *)text {
  self.busy = text != nil;
  self.status.text = text ?: self.status.text;
  self.progress.hidden = text == nil;
  [self refresh];
}

- (void)extractIso:(NSURL *)url scoped:(BOOL)scoped {
  [self setBusyText:@"Extracting the ISO… keep the app open."];
  self.progress.progress = 0;
  NSString *dest = GameRoot();
  NSString *tmp = [DocumentsDir() stringByAppendingPathComponent:@".game_root.partial"];
  std::thread([self, url, scoped, dest, tmp] {
    BOOL access = scoped ? [url startAccessingSecurityScopedResource] : NO;
    [NSFileManager.defaultManager removeItemAtPath:tmp error:nil];
    std::string err;
    const bool ok = mk9xiso::extract(
        url.path.UTF8String, tmp.UTF8String,
        [self](double p) {
          dispatch_async(dispatch_get_main_queue(), ^{
            self.progress.progress = float(p);
          });
        },
        {}, err);
    if (access)
      [url stopAccessingSecurityScopedResource];
    NSString *message;
    if (ok) {
      [NSFileManager.defaultManager removeItemAtPath:dest error:nil];
      [NSFileManager.defaultManager moveItemAtPath:tmp toPath:dest error:nil];
      message = GamePresent() ? @"Done. You can delete the ISO from Files to free space."
                              : @"Extracted, but no default.xex was found in the disc's root.";
    } else {
      [NSFileManager.defaultManager removeItemAtPath:tmp error:nil];
      message = [NSString stringWithFormat:@"Could not extract: %s", err.c_str()];
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [self setBusyText:nil];
      self.status.text = message;
      [self refresh];
      if (GamePresent())
        self.status.text = message;
    });
  }).detach();
}

- (void)copyFolder:(NSURL *)url {
  [self setBusyText:@"Copying the game folder…"];
  NSString *dest = GameRoot();
  std::thread([self, url, dest] {
    BOOL access = [url startAccessingSecurityScopedResource];
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *tmp = [DocumentsDir() stringByAppendingPathComponent:@".game_root.partial"];
    [fm removeItemAtPath:tmp error:nil];
    NSError *error = nil;
    BOOL ok = [fm copyItemAtURL:url toURL:[NSURL fileURLWithPath:tmp] error:&error];
    if (access)
      [url stopAccessingSecurityScopedResource];
    if (ok) {
      [fm removeItemAtPath:dest error:nil];
      ok = [fm moveItemAtPath:tmp toPath:dest error:&error];
    } else {
      [fm removeItemAtPath:tmp error:nil];
    }
    NSString *message = ok ? (GamePresent() ? @"Game folder copied." : @"Copied, but no default.xex in that folder.")
                           : [NSString stringWithFormat:@"Copy failed: %@", error.localizedDescription];
    dispatch_async(dispatch_get_main_queue(), ^{
      [self setBusyText:nil];
      self.status.text = message;
      [self refresh];
    });
  }).detach();
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
  NSURL *url = urls.firstObject;
  if (!url)
    return;
  if (self.pickingFolder)
    [self copyFolder:url];
  else
    [self extractIso:url scoped:YES];
}

@end

// Called by the SDK (windowed_app_main_sdl.cpp, iOS) on the main thread before SDL video starts. Adds the launcher's
// choices to the command line.
extern "C" void rex_ios_prelaunch(std::vector<std::string> *extra_args) {
  @autoreleasepool {
    UIWindow *window = nil;
    if (@available(iOS 13.0, *)) {
      for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
        if ([scene isKindOfClass:UIWindowScene.class]) {
          window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
          break;
        }
      }
    }
    if (!window)
      window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    MK9Launcher *launcher = [MK9Launcher new];
    window.rootViewController = launcher;
    window.windowLevel = UIWindowLevelNormal + 1;
    [window makeKeyAndVisible];
    while (!launcher.done) {
      @autoreleasepool {
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
      }
    }
    window.hidden = YES;
    window.rootViewController = nil;
    NSUserDefaults *d = NSUserDefaults.standardUserDefaults;
    NSString *upscaler = [d stringForKey:@"MK9Upscaler"] ?: @"metalfx";
    NSString *res = [d stringForKey:@"MK9Resolution"] ?: @"540p";
    extra_args->push_back(std::string("--ios_upscaler=") + upscaler.UTF8String);
    extra_args->push_back(std::string("--renut_resolution=") + res.UTF8String);
    // ios-port (build 7)
    NSString *movement = [d stringForKey:@"MK9Movement"] ?: @"both";
    extra_args->push_back(std::string("--touch_controls_movement=") + movement.UTF8String);
    if ([d boolForKey:@"MK9PerfOverlay"]) {
      extra_args->push_back("--mk9_perf_overlay=true");
      extra_args->push_back("--mk9_perf=1");
    } else {
      extra_args->push_back("--mk9_perf_overlay=false");
    }
    if (launcher.recordAudioThisLaunch) {
      extra_args->push_back("--audio_dump_output_s=30");
      extra_args->push_back("--audio_dump_output_from_s=20");
    }
  }
}
