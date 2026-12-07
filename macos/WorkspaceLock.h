#pragma once

#import <Foundation/Foundation.h>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

inline NSURL *patchRibbonWorkspace() {
    NSURL *support = [NSFileManager.defaultManager URLForDirectory:NSApplicationSupportDirectory
        inDomain:NSUserDomainMask appropriateForURL:nil create:YES error:nil];
    return [support URLByAppendingPathComponent:@"PatchRibbon" isDirectory:YES];
}

inline int lockWorkspace(NSURL *directory) {
    if (!directory || ![NSFileManager.defaultManager createDirectoryAtURL:directory
        withIntermediateDirectories:YES attributes:@{NSFilePosixPermissions: @0700} error:nil]) {
        errno = EACCES;
        return -1;
    }
    NSURL *file = [directory URLByAppendingPathComponent:@"engine.lock"];
    int fd = open(file.fileSystemRepresentation, O_CREAT | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}
