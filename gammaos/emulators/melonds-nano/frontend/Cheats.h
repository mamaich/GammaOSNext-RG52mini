/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

// Action Replay cheats for the running game.
//
// The codes come from the R4 cheat database drastic-nano ships
// (/system/etc/drastic-nano/usrcheat.dat, the same file; a usrcheat.dat in
// the user's cheats folder is looked at first) and from the player's own
// codes. The database is not read whole: its table (game code, CRC, offset;
// 16 bytes a game) finds the game's block and only that block is read. A
// game is matched by its four letter code and the CRC the database keeps for
// it, which is the inverted CRC-32 of the first 0x200 bytes of the ROM; a
// ROM with no entry of that CRC takes the first entry of its code (a ROM
// patched or trimmed by its dumper).
//
// Database layout (little endian): a 0x100 byte header that starts with
// "R4 CheatCode"; then the table, 16 bytes a game ({char code[4]; u32 crc;
// u64 offset}) up to an entry of zeros; each game's block holds its title
// (zero ended, padded to 4 bytes), a word whose low 28 bits count the
// records at every level, 0x20 bytes of game data, then the records. A
// record starts with a word: a folder has bit 28 set, its children's count
// in the low 16 bits and, in bit 24, "one at a time"; a cheat has its size in
// words in the low 24 bits. Both go on with a name and a note (zero ended,
// together padded to 4 bytes); a cheat then has its word count and the code
// words. Folders hold cheats only.
//
// What is on per game, and the player's codes, live in <cheats dir>/<rom
// base>.txt, a text file a person can edit:
//   on <folder>/<name>          a database cheat that is on (<name> alone at the top level)
//   code on|off <name>          one of the player's codes, its words on the
//   XXXXXXXX YYYYYYYY           lines that follow, up to "end"
//   end
// Lines starting with # are comments. The codes go to melonDS's AREngine,
// which runs them in the ARM7's vblank interrupt as an Action Replay does;
// with no cheat on nothing changes in the run.

#ifndef MELONDS_NANO_CHEATS_H
#define MELONDS_NANO_CHEATS_H

#include <stdint.h>

#include <string>
#include <thread>
#include <vector>

namespace melonDS { class NDS; }

namespace MelonNano
{

struct Cheat
{
    std::string Name, Note;
    int Folder = -1;                // index into Cheats::Folders(), -1 at the top level
    std::vector<uint32_t> Code;     // word pairs
    bool On = false;
    bool Custom = false;            // the player's own code
    std::string Key;                // what the per-game file names it by
};

struct CheatFolder
{
    std::string Name, Note;
    bool OneAtATime = false;
};

class Cheats
{
public:
    // header: the ROM's first 0x200 bytes; dir: the cheats folder of the user
    // folder (empty: no per-game file, what is on lasts for the run); base:
    // the ROM's name without its extension. Reads the
    // per-game file, and the database only when a cheat of it is on (the
    // menu's Cheats page asks for the rest with LoadDatabase())
    void Init(const uint8_t* header, const std::string& dir, const std::string& base);
    // the game's cheats from the database (once; true when the game has an entry).
    // After PrefetchDatabase() it takes what the helper read (waiting for it if it
    // is not done yet) instead of reading the files on the caller's thread
    bool LoadDatabase();
    bool DatabaseLoaded() const { return DbTried; }
    // the database read on a helper thread from now on (the menu opening: the
    // Cheats page then shows at once instead of reading for a frame or more);
    // nothing when it was read already. The list is not touched until
    // LoadDatabase() takes it, on the caller's thread
    void PrefetchDatabase();
    ~Cheats();

    const std::vector<Cheat>& List() const { return Items; }
    const std::vector<CheatFolder>& Folders() const { return FolderList; }
    const std::string& Title() const { return GameTitle; }
    std::string GameId() const;     // "IRDO 012af769"
    int OnCount() const;

    // on <-> off; a folder that takes one at a time turns its others off
    void Toggle(int index);
    // the per-game file written now (true when written or nothing changed)
    bool Save();
    // what is on goes to the console's AREngine (between frames)
    void Apply(melonDS::NDS& nds) const;
    // the per-game file read again (the player edited it): the list and
    // what is on start over from it
    void Reload();

    // parses a code as the per-game file and the database hold it: hex words
    // in pairs, any spacing; false (and why) when it is not one
    static bool ParseCode(const std::string& text, std::vector<uint32_t>& words, std::string* why = nullptr);

    const std::string& FilePath() const { return UserFile; }

private:
    // one game's part of the database as read from a file, before it joins the list
    struct DbPart
    {
        bool Found = false;
        std::string Title;
        std::vector<Cheat> List;
        std::vector<CheatFolder> Folders;
    };
    // (these two only read Dir, Code4 and Crc: safe on the helper thread)
    bool ReadFrom(const std::string& dbPath, DbPart& out) const;
    DbPart ReadDatabase() const;
    void JoinPrefetch();
    void ReadUserFile(std::vector<std::string>& onKeys);
    void MarkOn(const std::vector<std::string>& onKeys);

    std::string Dir, Base, UserFile, GameTitle;
    char Code4[5] {};
    uint32_t Crc = 0;
    bool DbTried = false, Dirty = false;
    std::vector<Cheat> Items;           // database cheats first (in database order), then the player's
    std::vector<CheatFolder> FolderList;
    std::vector<std::string> PendingOn; // keys of the file not matched yet (the database not read)
    std::thread Prefetch;               // PrefetchDatabase()'s reader, joined by LoadDatabase()
    DbPart Prefetched;                  // what it read (only touched after the join)
};

}

#endif // MELONDS_NANO_CHEATS_H
