// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#include <string>

extern "C" const char* iosDocumentsPath() {
    static std::string path;
    if (path.empty()) {
        @autoreleasepool {
            NSArray<NSString*>* dirs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
            if (dirs.count > 0) {
                NSString* docs = dirs[0];
                [[NSFileManager defaultManager] createDirectoryAtPath:docs withIntermediateDirectories:YES attributes:nil error:nil];
                path = [docs UTF8String];
            }
        }
    }
    return path.c_str();
}

extern "C" const char* iosBundlePath() {
    static std::string path;
    if (path.empty()) {
        @autoreleasepool {
            NSString* res = [[NSBundle mainBundle] resourcePath];
            if (res) path = [res UTF8String];
        }
    }
    return path.c_str();
}
