/*
 * Copyright (C) 2026 GammaOS
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Shared storage path helpers for the nano home and the native emulators (drastic-nano,
// azahar-nano). Header-only so every binary can include it.
//
// In nano mode the user's internal storage is usable long before Android mounts the emulated
// FUSE view: vold installs user 0's CE key right after /data is mounted, so /data/media/0 is
// readable at about T+11 s, while /storage/emulated/0 (and /sdcard, which points at it) stays an
// empty tmpfs placeholder until the framework mounts FUSE at about T+50 s. Anything written under
// the placeholder is lost when FUSE mounts over it. Native code therefore does all its I/O on the
// backing paths: /data/media/<user> for internal storage and /mnt/media_rw/<uuid> for SD cards.
// Paths shown to the user and stored in settings keep their usual /storage form.

#pragma once

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <string>

namespace nano_storage {

// media_rw owns everything under /data/media and /mnt/media_rw.
constexpr uid_t kMediaRwUid = 1023;
constexpr gid_t kMediaRwGid = 1023;

inline bool startsWithDir(const std::string& p, const char* prefix, size_t* restLen) {
    const size_t n = strlen(prefix);
    if (p.compare(0, n, prefix) != 0) return false;
    if (p.size() != n && p[n] != '/') return false;
    *restLen = n;
    return true;
}

inline bool isDir(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// True once the framework's emulated FUSE view is mounted (the placeholder has no Android/).
inline bool fuseReady() { return isDir("/storage/emulated/0/Android"); }

// Maps an app-visible storage path to the path native code should open. Internal storage maps
// to /data/media/<user>; /storage/<uuid> maps to /mnt/media_rw/<uuid> when that volume is
// mounted. Anything else (already a backing path, app data, adoptable storage) is returned as is.
inline std::string directPath(const std::string& p) {
    size_t n = 0;
    if (startsWithDir(p, "/sdcard", &n) || startsWithDir(p, "/storage/self/primary", &n))
        return "/data/media/0" + p.substr(n);
    if (p.compare(0, 18, "/storage/emulated/") == 0) {
        // /storage/emulated/<user>[/...]
        size_t slash = p.find('/', 18);
        std::string user = p.substr(18, slash == std::string::npos ? std::string::npos : slash - 18);
        if (!user.empty() && user.find_first_not_of("0123456789") == std::string::npos)
            return "/data/media/" + user + (slash == std::string::npos ? "" : p.substr(slash));
        return p;
    }
    if (p.compare(0, 9, "/storage/") == 0) {
        size_t slash = p.find('/', 9);
        std::string vol = p.substr(9, slash == std::string::npos ? std::string::npos : slash - 9);
        if (!vol.empty() && vol != "emulated" && vol != "self") {
            std::string backing = "/mnt/media_rw/" + vol;
            if (isDir(backing)) return backing + (slash == std::string::npos ? "" : p.substr(slash));
        }
        return p;
    }
    return p;
}

// Maps a backing path back to the form the user and Android see. Inverse of directPath().
inline std::string appPath(const std::string& p) {
    size_t n = 0;
    if (startsWithDir(p, "/data/media/0", &n)) return "/storage/emulated/0" + p.substr(n);
    if (startsWithDir(p, "/mnt/media_rw", &n)) return "/storage" + p.substr(n);
    return p;
}

// True for paths under the user-visible storage trees.
inline bool isMediaPath(const std::string& p) {
    size_t n = 0;
    return startsWithDir(p, "/data/media", &n) || startsWithDir(p, "/mnt/media_rw", &n);
}

// Gives a file or directory created by a root process under /data/media the ownership and mode
// the FUSE daemon expects, so apps see it once Android mounts FUSE. A no-op elsewhere.
inline void fixMediaOwner(const std::string& p) {
    size_t n = 0;
    if (!startsWithDir(p, "/data/media", &n)) return;  // vfat/exfat SD cards have no owners
    struct stat st;
    if (lstat(p.c_str(), &st) != 0 || S_ISLNK(st.st_mode)) return;
    // The mode first, while root owns the file: the nano services run without CAP_FOWNER, so
    // once the file belongs to media_rw a chmod by them is refused. Done the other way round,
    // every folder an emulator made stayed 0750 and no file manager, MTP or sync app (members
    // of the group) could write into it. A file that is not root's is taken for the moment.
    // A folder keeps its set-group-id bit, so what is made inside it gets the group too.
    const mode_t want = S_ISDIR(st.st_mode) ? (0770 | (st.st_mode & 02000)) : 0660;
    const bool mode = (st.st_mode & 07777) != want;
    if (mode) {
        if (st.st_uid != 0) lchown(p.c_str(), 0, (gid_t)-1);
        chmod(p.c_str(), want);
    }
    if (mode || st.st_uid != kMediaRwUid || st.st_gid != kMediaRwGid) lchown(p.c_str(), kMediaRwUid, kMediaRwGid);
}

// mkdir -p for a backing path; every directory it creates gets media_rw ownership.
inline bool mkdirsMedia(const std::string& dir) {
    if (dir.empty()) return false;
    if (isDir(dir)) return true;
    size_t pos = 1;
    while (true) {
        pos = dir.find('/', pos);
        std::string part = dir.substr(0, pos);
        if (!part.empty() && !isDir(part)) {
            if (mkdir(part.c_str(), 0770) != 0 && errno != EEXIST) return false;
            fixMediaOwner(part);
        }
        if (pos == std::string::npos) break;
        pos++;
    }
    return isDir(dir);
}

}  // namespace nano_storage
