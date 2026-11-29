// The runtime writes settings, logs and shader caches beside itself. Give each
// packaged runtime a writable copy, keeping saves shared across package updates.
#import <AppKit/AppKit.h>
#include <errno.h>
#include <unistd.h>

static int fail(NSString *message) {
    fprintf(stderr, "%s\n", message.UTF8String);
    if (isatty(STDERR_FILENO)) return 1;
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = @"Astral Chain could not start";
    alert.informativeText = message;
    [alert runModal];
    return 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        (void)argc;
        NSBundle *app = NSBundle.mainBundle;
        NSFileManager *fm = NSFileManager.defaultManager;
        NSURL *support = [[fm URLsForDirectory:NSApplicationSupportDirectory
                                     inDomains:NSUserDomainMask] firstObject];
        support = [support URLByAppendingPathComponent:@"Astral Chain Recomp"];
        NSString *package = [app objectForInfoDictionaryKey:@"ACRuntimeID"];
        NSURL *runtime = [support URLByAppendingPathComponent:package];
        NSURL *resources = app.resourceURL;
        NSError *error = nil;
        if (![fm createDirectoryAtURL:support withIntermediateDirectories:YES attributes:nil error:&error])
            return fail(error.localizedDescription);
        if (![fm fileExistsAtPath:runtime.path]) {
            NSURL *staging = [support URLByAppendingPathComponent:NSUUID.UUID.UUIDString];
            NSURL *seed = [resources URLByAppendingPathComponent:@"runtime"];
            BOOL copied = [fm copyItemAtURL:seed toURL:staging error:&error];
            BOOL installed = copied && [fm moveItemAtURL:staging toURL:runtime error:&error];
            if (!installed) {
                [fm removeItemAtURL:staging error:NULL];
                if (![fm fileExistsAtPath:runtime.path]) return fail(error.localizedDescription);
            }
        }
        NSDictionary *paths = @{
            @"AC_EXEFS": [resources URLByAppendingPathComponent:@"exefs"],
            @"AC_ROMFS": [resources URLByAppendingPathComponent:@"romfs"],
            @"AC_PROFILE_DIR": [support URLByAppendingPathComponent:@"profile"],
            @"VK_DRIVER_FILES": [runtime URLByAppendingPathComponent:@"MoltenVK_icd.json"]
        };
        for (NSString *key in paths) {
            NSURL *url = paths[key];
            setenv(key.UTF8String, url.fileSystemRepresentation, 1);
        }
        if (chdir(runtime.fileSystemRepresentation)) return fail(@(strerror(errno)));
        NSURL *game = [runtime URLByAppendingPathComponent:@"astralchain"];
        argv[0] = (char *)game.fileSystemRepresentation;
        execv(argv[0], argv);
        return fail(@(strerror(errno)));
    }
}
