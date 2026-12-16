/*
    Copyright 2026 TheGammaSqueeze

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonds-nano is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonds-nano. If not, see http://www.gnu.org/licenses/.
*/

// What RetroAchievements keeps on disk, under <private root>/ra (0700, files 0600):
//
//   token                      "<user>\n<token>\n": melonds-nano's own login
//   cache/<user>/login.json    the server's last good answer to the login, with the token
//                              in it replaced by a marker (the token lives in token only;
//                              an offline start puts it back from there)
//   cache/<user>/<hash>/sets.json, session.json
//                              its last good answers to the game's set and session start,
//                              as they came (the session one also gets the unlocks the
//                              server accepted since, so an offline start sees them)
//   queue/<user>.log           unlocks earned while the server could not be reached,
//                              append-only, one record a line, each record chained to the
//                              one before by an HMAC (keyed by queue/.key, a random device
//                              secret): tamper-evident, not tamper-proof, on a device the
//                              user controls. A log that fails the check is renamed aside
//                              (<user>.log.damaged-<time>) and reported, never deleted.
//   badges/                    pictures (RaClient)
//
// A record is written and synced before rc_client is told the unlock went through, so
// a power cut can lose no unlock rc_client already showed. Records:
//   U  an unlock: user, ROM hash, game id, achievement id, wall clock ms, boot id and
//      CLOCK_BOOTTIME ms (to time it when the wall clock was wrong), an MD5 of the
//      achievement's logic at the time, its title
//   D  what became of an unlock: sent, already (the server had it), refused + the
//      server's reason
//   R  a refusal carried over when the log was started anew (kept until log out)
// Unlocks with no D record are the ones waiting. When none waits after a sync, the log
// starts over with only the R records (the settled ones leave the device).
//
// Every call takes the store's lock; file I/O happens on the caller's thread (the RA
// helper threads, never the emulation thread).

#ifndef MELONDS_NANO_RAOFFLINE_H
#define MELONDS_NANO_RAOFFLINE_H

#include <stdint.h>

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace MelonNano
{

class RaOffline
{
public:
    // root: <private root>/ra. A cached login answer that still holds the token (an earlier
    // build kept it so) gets the marker in its place here.
    bool Init(const std::string& root);
    const std::string& Root() const { return RootDir; }

    // ---- the login ----
    bool ReadToken(std::string& user, std::string& token);
    bool WriteToken(const std::string& user, const std::string& token);
    void DeleteToken();
    // Log out. Always: the token file and the cached login answer go, and any other file
    // under the root that holds the token (none should: checked anyway). deleteAll: also
    // every file of that user (the cached sets and sessions, the queue with its refusals,
    // the user's avatar) and, when no other user's files are left, the pictures and the
    // queue's key. Returns how many files went.
    int Logout(const std::string& user, const std::string& token, bool deleteAll);
    // the server's last verdict on this client (ra/approval, 0600): verdict 0 unknown, 1 not
    // validated, 2 validated; the time; the warning entry's title and description
    bool ReadApproval(int& verdict, int64_t& time, std::string& title, std::string& description);
    void WriteApproval(int verdict, int64_t time, const std::string& title, const std::string& description,
                       const std::string& message = "");
    bool ReadApprovalMessage(std::string& message);
    // the set answer's warning entry (id >= 101000001): 1 present (its words out), 0 absent
    // with real achievements in the set, -1 no verdict (not a set, or a set without achievements)
    static int SetWarning(const std::string& setsBody, std::string& title, std::string& description);
    // the set answer's own top-level "Warning" text, "" when it has none (rcheevos does not read it)
    static std::string SetWarningText(const std::string& setsBody);

    // ---- the answers kept for an offline start ----
    enum class Kind { Login, Sets, Session };
    void Store(Kind kind, const std::string& user, const std::string& hash, const std::string& body);
    bool Load(Kind kind, const std::string& user, const std::string& hash, std::string& body);
    // an unlock the server accepted: into session.json, so the next offline start knows it
    void NoteUnlock(const std::string& user, const std::string& hash, uint32_t id, bool hardcore, int64_t when);
    // the session answer an offline start gets: the cached one (or none) with the queued
    // unlocks of this user and hash added to its softcore list
    std::string OfflineSession(const std::string& user, const std::string& hash);
    // a session answer from the server with the queued unlocks of this user and hash added;
    // false (and nothing in out) when none waits
    bool MergeQueued(const std::string& body, const std::string& user, const std::string& hash, std::string& out);
    // every achievement of a set answer: the MD5 of its logic and its title
    struct Definition
    {
        std::string Digest, Title;
    };
    static std::map<uint32_t, Definition> Definitions(const std::string& setsBody);

    // ---- the queue ----
    struct Unlock
    {
        uint64_t Seq = 0;
        std::string User, Hash;
        uint32_t GameId = 0, AchievementId = 0;
        int64_t WallMs = 0;
        std::string BootId;
        int64_t BootMs = 0;
        std::string Digest;
        std::string Title;
    };
    struct Refused
    {
        uint32_t AchievementId = 0, GameId = 0;
        std::string Title, Reason;
        int64_t WallMs = 0;
    };
    // fills in Seq, the clocks and the boot id; true once it is on disk (synced)
    bool Append(Unlock& u);
    std::vector<Unlock> Pending(const std::string& user);
    // outcome: "sent", "already", "refused" (with reason)
    bool Settle(const std::string& user, uint64_t seq, const std::string& outcome, const std::string& reason);
    std::vector<Refused> Refusals(const std::string& user);
    // log out: the refusals go (pending unlocks stay for that user)
    void ForgetRefusals(const std::string& user);
    // no unlock waits: the log starts over with the refusals only
    void CompactIfSettled(const std::string& user);
    bool Damaged() const { return WasDamaged; }

    // the seconds to send with an unlock now (boot clock when it was this boot, else the
    // wall clock; never below 0)
    static uint32_t SecondsSince(const Unlock& u);
    static std::string BootId();
    static int64_t WallMs();
    static int64_t BootMs();

private:
    struct Record
    {
        uint64_t Seq = 0;
        char Type = 0;
        std::vector<std::string> F;
    };
    std::string UserDir(const std::string& user);
    std::string LogPath(const std::string& user);
    bool LoadLog(const std::string& user);
    bool AppendRecord(const std::string& user, char type, const std::vector<std::string>& fields);
    std::string Mac(const std::string& prev, const std::string& line) const;
    bool LoadKey();

    std::string RootDir;
    std::mutex Lock;
    uint8_t Key[16] = {};
    bool HaveKey = false;
    bool WasDamaged = false;
    // the log of one user, as read
    std::string LogUser;
    std::vector<Record> Records;
    std::string LastMac;
    uint64_t NextSeq = 1;
};

// helpers shared with RaClient
bool RaWriteFileAtomic(const std::string& path, const std::string& data, int mode = 0600);
bool RaReadFile(const std::string& path, std::string& out, size_t maxBytes = 64u << 20);
bool RaMakeDirs(const std::string& dir, int mode = 0700);
std::string RaSafeName(const std::string& s);
std::string RaMd5Hex(const std::string& s);

}

#endif // MELONDS_NANO_RAOFFLINE_H
