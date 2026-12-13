// iOS / iPadOS: the Files app's picker for the ROM set (tools/ios_files.hpp).
#include "ios_files.hpp"

#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

@interface SpikeoutZipPicker : NSObject <UIDocumentPickerDelegate>
@property(nonatomic) SDL_DialogFileCallback answer;
@property(nonatomic) void* user;
@end

namespace {
SpikeoutZipPicker* g_picker = nil; // (kept until it answers: the picker holds its delegate weakly)
}

@implementation SpikeoutZipPicker
- (void)finish:(NSString*)path {
    const SDL_DialogFileCallback answer = self.answer;
    void* user = self.user;
    g_picker = nil;
    if (path) {
        const char* files[] = {path.fileSystemRepresentation, nullptr};
        answer(user, files, 0);
    } else {
        const char* none[] = {nullptr};
        answer(user, none, -1);
    }
}
- (void)documentPicker:(UIDocumentPickerViewController*)controller didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    (void)controller;
    NSURL* from = urls.firstObject;
    if (!from) {
        [self finish:nil];
        return;
    }
    // (asCopy: the system copied it into the app's inbox for us; kept in Documents under its own name, a set chosen
    // again replacing the one there)
    NSString* folder = [NSString stringWithUTF8String:tools::ios::documents_folder().c_str()];
    NSURL* to = [NSURL fileURLWithPath:[folder stringByAppendingPathComponent:from.lastPathComponent]];
    NSFileManager* fm = NSFileManager.defaultManager;
    NSError* error = nil;
    if (![from.URLByStandardizingPath isEqual:to.URLByStandardizingPath]) {
        [fm removeItemAtURL:to error:nil];
        if (![fm copyItemAtURL:from toURL:to error:&error]) {
            SDL_SetError("couldn't copy the ROM set into the app: %s", error.localizedDescription.UTF8String);
            [self finish:nil];
            return;
        }
        [fm removeItemAtURL:from error:nil];
    }
    [self finish:to.path];
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
    (void)controller;
    [self finish:nil];
}
@end

namespace tools::ios {

std::string documents_folder() {
    NSArray<NSURL*>* urls = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask];
    std::string path = urls.firstObject ? urls.firstObject.path.fileSystemRepresentation : "";
    if (!path.empty() && path.back() != '/') path += '/';
    return path;
}

bool monitor_ready() {
    for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]]) continue;
        if (![scene.session.role isEqualToString:UIWindowSceneSessionRoleExternalDisplayNonInteractive]) continue;
        if (scene.activationState == UISceneActivationStateForegroundActive ||
            scene.activationState == UISceneActivationStateForegroundInactive)
            return true;
    }
    return false;
}

void keep_keys(SDL_Window* window) {
    UIWindow* ui = (__bridge UIWindow*)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER,
                                                              nullptr);
    [ui makeKeyWindow];
}

void pick_zip(SDL_DialogFileCallback answer, void* user, SDL_Window* window) {
    UIWindow* ui = (__bridge UIWindow*)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER,
                                                              nullptr);
    UIViewController* top = ui.rootViewController;
    while (top.presentedViewController) top = top.presentedViewController;
    if (!top || g_picker) {
        SDL_SetError(top ? "the picker is already open" : "no window to show the picker over");
        const char* none[] = {nullptr};
        answer(user, none, -1);
        return;
    }
    g_picker = [SpikeoutZipPicker new];
    g_picker.answer = answer;
    g_picker.user = user;
    UIDocumentPickerViewController* picker =
        [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[ UTTypeZIP ] asCopy:YES];
    picker.delegate = g_picker;
    picker.allowsMultipleSelection = NO;
    picker.modalPresentationStyle = UIModalPresentationFormSheet;
    [top presentViewController:picker animated:YES completion:nil];
}

} // namespace tools::ios
