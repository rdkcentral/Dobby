/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2026 RDK Management
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <gtest/gtest.h>

#include <cerrno>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "StorageHelper.h"

TEST(StorageHelperTest, CleanMountLostAndFoundRejectsSymlinkAndCleansStaleEntries)
{
    char mountTemplate[] = "/tmp/storage-helper-mount-XXXXXX";
    char targetTemplate[] = "/tmp/storage-helper-target-XXXXXX";
    char* mountPoint = mkdtemp(mountTemplate);
    char* target = mkdtemp(targetTemplate);
    ASSERT_NE(mountPoint, nullptr);
    ASSERT_NE(target, nullptr);

    std::string targetFile = std::string(target) + "/sentinel";
    int targetFd = open(targetFile.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    ASSERT_GE(targetFd, 0);
    close(targetFd);

    std::string lostFound = std::string(mountPoint) + "/lost+found";
    ASSERT_EQ(symlink(target, lostFound.c_str()), 0);
    StorageHelper::cleanMountLostAndFound(mountPoint, "symlink");
    EXPECT_EQ(access(targetFile.c_str(), F_OK), 0);
    ASSERT_EQ(unlink(lostFound.c_str()), 0);

    ASSERT_EQ(mkdir(lostFound.c_str(), 0700), 0);
    std::string staleFile = lostFound + "/stale-file";
    std::string staleDirectory = lostFound + "/stale-directory";
    std::string nestedDirectory = staleDirectory + "/nested-directory";
    std::string nestedFile = nestedDirectory + "/nested-file";
    std::string nestedSymlink = nestedDirectory + "/external";
    int staleFd = open(staleFile.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    ASSERT_GE(staleFd, 0);
    close(staleFd);
    ASSERT_EQ(mkdir(staleDirectory.c_str(), 0700), 0);
    ASSERT_EQ(mkdir(nestedDirectory.c_str(), 0700), 0);
    int nestedFd = open(nestedFile.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    ASSERT_GE(nestedFd, 0);
    close(nestedFd);
    ASSERT_EQ(symlink(target, nestedSymlink.c_str()), 0);

    StorageHelper::cleanMountLostAndFound(mountPoint, "stale");
    EXPECT_EQ(access(staleFile.c_str(), F_OK), -1);
    EXPECT_EQ(access(staleDirectory.c_str(), F_OK), -1);
    EXPECT_EQ(access(nestedDirectory.c_str(), F_OK), -1);
    EXPECT_EQ(access(nestedFile.c_str(), F_OK), -1);
    struct stat symlinkStat = {};
    errno = 0;
    EXPECT_EQ(lstat(nestedSymlink.c_str(), &symlinkStat), -1);
    EXPECT_EQ(errno, ENOENT);
    EXPECT_EQ(access(targetFile.c_str(), F_OK), 0);

    unlink(targetFile.c_str());
    rmdir(lostFound.c_str());
    rmdir(target);
    rmdir(mountPoint);
}

