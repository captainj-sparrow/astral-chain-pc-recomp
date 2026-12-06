// Finder entry point for the public installer. Only the selected local installation receives game files.
#import <AppKit/AppKit.h>
#include <unistd.h>

static void alert(NSString *title, NSString *message) {
    NSAlert *box = [NSAlert new];
    box.messageText = title;
    box.informativeText = message ?: @"";
    [box runModal];
}

static NSString *pick(NSString *message, BOOL directory, NSArray *extensions) {
    NSOpenPanel *p = NSOpenPanel.openPanel;
    p.message = message;
    p.canChooseDirectories = directory;
    p.canChooseFiles = !directory;
    p.canCreateDirectories = directory;
    if (extensions) p.allowedFileTypes = extensions;
    return [p runModal] == NSModalResponseOK ? p.URL.path : nil;
}

int main(void) {
    @autoreleasepool {
        NSApplication *app = NSApplication.sharedApplication;
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        [app activateIgnoringOtherApps:YES];
        NSString *kit = NSBundle.mainBundle.resourcePath;
        NSUserDefaults *prefs = NSUserDefaults.standardUserDefaults;
        NSString *root = [prefs stringForKey:@"LocalInstallation"];
        NSString *kitID = [NSString stringWithContentsOfFile:[kit stringByAppendingPathComponent:@"kit-id"]
                                                     encoding:NSUTF8StringEncoding error:NULL];
        NSString *ready = root ? [NSString stringWithContentsOfFile:[root stringByAppendingPathComponent:@".ready"]
                                                          encoding:NSUTF8StringEncoding error:NULL] : nil;
        NSString *game = [root stringByAppendingPathComponent:@"build/v101/astralchain"];
        if (!ready || ![ready isEqualToString:kitID] || ![NSFileManager.defaultManager isExecutableFileAtPath:game]) {
            NSAlert *intro = [NSAlert new];
            intro.messageText = @"Set up Astral Chain";
            intro.informativeText = @"Select your base game (1.0.0), update (1.0.1) and console keys. Setup builds the game and its shaders on this Mac. Choose a disk with 30 GiB free. Apple’s Command Line Tools are required.";
            [intro addButtonWithTitle:@"Choose Files…"];
            [intro addButtonWithTitle:@"Cancel"];
            if ([intro runModal] != NSAlertFirstButtonReturn) return 0;
            NSString *base = pick(@"Choose the 1.0.0 base game", NO, @[@"nsp", @"xci"]);
            if (!base) return 0;
            NSString *update = pick(@"Choose the 1.0.1 update", NO, @[@"nsp"]);
            if (!update) return 0;
            NSString *keys = pick(@"Choose your console’s prod.keys", NO, @[@"keys"]);
            if (!keys) return 0;
            NSString *folder = pick(@"Choose where to create the Astral Chain Local folder", YES, nil);
            if (!folder) return 0;
            root = [folder stringByAppendingPathComponent:@"Astral Chain Local"];
            game = [root stringByAppendingPathComponent:@"build/v101/astralchain"];
            NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 430, 95)
                styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
            panel.title = @"Astral Chain Setup";
            NSTextField *status = [NSTextField labelWithString:@"Preparing setup…"];
            status.frame = NSMakeRect(20, 48, 390, 24);
            [panel.contentView addSubview:status];
            NSProgressIndicator *bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(20, 20, 390, 16)];
            bar.indeterminate = YES;
            [panel.contentView addSubview:bar];
            [bar startAnimation:nil];
            [panel center];
            [panel makeKeyAndOrderFront:nil];
            NSTask *task = [NSTask new];
            task.executableURL = [NSURL fileURLWithPath:[kit stringByAppendingPathComponent:@"python/bin/python3.14"]];
            task.arguments = @[@"-E", @"-s", @"-B", [kit stringByAppendingPathComponent:@"setup_local.py"], root, base, update, keys];
            NSPipe *pipe = [NSPipe pipe];
            task.standardOutput = pipe;
            pipe.fileHandleForReading.readabilityHandler = ^(NSFileHandle *handle) {
                NSData *data = handle.availableData;
                if (!data.length) { handle.readabilityHandler = nil; return; }
                NSString *s = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
                dispatch_async(dispatch_get_main_queue(), ^{
                    status.stringValue = [s stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
                });
            };
            NSPipe *errors = [NSPipe pipe];
            task.standardError = errors;
            NSError *error = nil;
            if (![task launchAndReturnError:&error]) { alert(@"Setup could not start", error.localizedDescription); return 1; }
            while (task.running) [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
            [panel orderOut:nil];
            if (task.terminationStatus) {
                NSString *detail = [[NSString alloc] initWithData:[errors.fileHandleForReading readDataToEndOfFile]
                                                         encoding:NSUTF8StringEncoding];
                alert(@"Setup could not finish", [NSString stringWithFormat:@"%@\nSetup log: %@/setup.log", detail, root]);
                return 1;
            }
            [prefs setObject:root forKey:@"LocalInstallation"];
            [prefs synchronize];
        }
        NSString *dir = game.stringByDeletingLastPathComponent;
        setenv("VK_DRIVER_FILES", [dir stringByAppendingPathComponent:@"MoltenVK_icd.json"].fileSystemRepresentation, 1);
        if (chdir(dir.fileSystemRepresentation) == 0)
            execl(game.fileSystemRepresentation, game.fileSystemRepresentation, (char *)NULL);
        alert(@"The game could not start", @(strerror(errno)));
        return 1;
    }
}
