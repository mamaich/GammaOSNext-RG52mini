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

// The in-game menu: the GammaOS pico "Current" drawer, one page at a time.
//
// A short press of Back, Mode or Home opens it over the frozen game (the
// frame loop pauses the game and its sound, see main.cpp; in hardcore the
// game runs on behind it and the menu is drawn over each new frame); the drawer slides
// in from the left of the upper panel, the lower panel shows the game dimmed
// with the button hints and the messages, and the save-state slots while the
// Save state or Load state row has the focus.
//
// Pages hold rows of four kinds: a value (Left/Right or A change it), an
// action (A runs it), an information line, a link to a page. Up/Down move
// the focus and wrap; held, they repeat after 0.32 s every 0.07 s, Left and
// Right the same. A selects, B goes back a page or closes the menu on the
// top one. Keys already held when the menu opens are no presses, and input
// waits until the drawer is most of the way in.
//
// The motion is the pico's: open 0.22 s and close 0.16 s (the drawer and its
// shadow slide, cubic ease out), the rows cascading in on the open, the
// focus and the scroll gliding (rate 18), pages sliding 56 units over 0.24 s
// (smoothstep), a changed value nudged 12 units in over 0.16 s, the message
// rising in over 0.18 s and fading from 1.9 s to 2.2 s.
//
// Opened again, it comes back where it was left, as the pico does: the page
// in view (no slide in), the focused row and the scroll of every page on the
// way there, for as long as this game runs. A question (a confirm page), the
// login or the search keyboard it was closed on is not come back to: the page
// that asked is. The
// header shows the time left of the battery, on the 12 or 24 hour clock the
// home uses (persist.gammaos.nano.clock12; the 12 hour time without its AM /
// PM on a panel too narrow for it beside "melonDS").
//
// The focused row runs a label or a value too long for its room on the
// title's bounce ticker (MenuDrawList::TickerText()), from its start again
// whenever the focus moves; the other rows cut theirs with an ellipsis.
//
// Controls > Button Mapping and Controls > Hotkeys (InputMap.h): a row per DS
// button and per shortcut with the control it is bound to. A on a row waits
// for the pad ("Press a button"): the next control pressed is bound (for a
// shortcut every control held together until all are let go, so a combo can
// be bound); Back, or five seconds without a press, leaves the row as it was.
// X clears the row, Reset to defaults gives every row of the page its default
// back. A control bound alone is taken from whatever else had it alone. While
// it waits the menu takes no key. The menu itself is always driven by the
// built-in mapping.
//
// The Cheats page can be searched (IngameMenuCheats.cpp): its Search row opens
// the on-screen keyboard (the login's, keys and touch), the list filters as
// letters are typed, the search stays on the page until Clear search.
//
// Two switches for captures, read once, nothing when unset:
// MELONDS_NANO_MENU_SLOW=N runs every motion N times slower (a frame of the
// slide can be caught), MELONDS_NANO_MENU_COLOUR=N draws the menu in colour N
// whatever the setting says (the pico's showcolour; the setting is kept).
//
// Settings are read and written through Settings (persist props and the
// per-game override); the ones that apply while the game runs take effect
// when the menu closes (Settings::Generation()), brightness and the menu
// colour at once. What only the frame loop can do (a save, a load, a restart,
// leaving the game, the override file) comes back from Frame() as a Request.
//
// Everything here runs on the emulation thread while the game is paused (in
// hardcore between the frames of the game running on behind the menu).

#ifndef MELONDS_NANO_INGAMEMENU_H
#define MELONDS_NANO_INGAMEMENU_H

#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

#include "MenuGfx.h"
#include "MenuKeyboard.h"
#include "RaClient.h"

namespace MelonNano
{

class StateSlots;
class Cheats;
class RaUi;
class RaSource;

// the touch screen as the menu gets it (InputSample::MenuTouch*): fractions
// of the lower panel, upright
struct MenuTouch
{
    bool Down = false, Tapped = false;
    float X = 0, Y = 0;
};

class IngameMenu
{
public:
    struct Request
    {
        enum Kind : uint8_t
        {
            None,
            SaveState,          // Slot
            LoadState,          // Slot
            RestartGame,        // the game from its start (the menu closes)
            ExitGame,           // back to the home (the menu is gone at once)
            RestartToApply,     // a setting that applies at launch changed: start the game again
            RestartToApplyFresh,    // ... from its beginning, nothing resumed (a hardcore session stays hardcore)
            OverrideCreate,
            OverrideDelete,
            CheatsChanged,      // what is on changed: apply it before the game goes on
            PowerOff,           // the console powers off, the game saved first (the menu is gone at once)
            Reboot,             // ... or reboots
            LeaveTwoPlayer,     // a two-player session (DualStart.h) is left: the game goes on alone
        };
        Kind What = None;
        int Slot = 0;
    };

    // what the menu shows that lives elsewhere
    struct Env
    {
        StateSlots* Slots = nullptr;
        Cheats* CheatList = nullptr;
        std::string GameTitle;          // the top page's title: the game's own (its banner), "" for none
        std::string FileName;           // the ROM's name without its extension (cleaned up here when there is no title)
        std::string DataFolder;         // System > Data folder (read only)
        RaUi* Ra = nullptr;             // RetroAchievements (nullptr: the row says Off)
        int Console = 0;                // the console running: 0 DS, 1 DSi (DsiMode.h)
        bool AutoDsi = false;           // what System > Console's Auto picks for this game: a DSi
        bool DsBiosAsked = false;       // System > DS BIOS files as the game was started with it
        bool SmoothOffered = false;     // Display > Motion Smoothing: the panels refresh a whole number of times a DS frame
        bool HasLid = false;            // Controls > Physical Lid Closes DS Lid: the console has a lid switch
        bool PowerRows = false;         // System > Power Off and Reboot: a session (the home is not there to ask)
    };
    void Init(const Env& env);

    // the drawer slides in; `held` (InputSample::Held) are no presses
    void Open(uint32_t held);
    // The same, on the Netplay page, by itself (a two-player session stands: the other player
    // opened the menu, or the other console is quiet). Untouched() says whether the player has
    // pressed anything since: an untouched menu closes by itself when the session goes on
    void OpenNetplay(uint32_t held);
    bool Untouched() const { return AutoOpened && !AutoTouched; }
    // slides out (B on the top page, Resume, the Back button again)
    void Close();
    // gone without the slide (Exit game)
    void CloseNow();
    // on screen: opening, open or closing
    bool Visible() const { return State != StClosed; }
    bool Closing() const { return State == StHiding; }

    // One frame while visible: dt seconds since the last one, held =
    // InputSample::Held, touch = the lower panel's touch (the keyboard's),
    // topTouch = the upper panel's on a device with a digitizer there (the
    // drawer's rows: a finger on a row focuses it, lifted on it selects it as
    // A does; on the title of a sub-page it goes back). Moves the animations,
    // handles the keys, and returns what the frame loop has to do (at most
    // one thing a frame). controls = InputSample::Controls, the pad's controls
    // as they are: what a mapping row waiting for a press binds
    Request Frame(float dt, uint32_t held, const MenuTouch& touch = MenuTouch(), const MenuTouch& topTouch = MenuTouch(),
                  uint32_t controls = 0);
    // a test hook (sys.gammaos.melonds_nano.menu_nav): up, down, left,
    // right, accept, cancel, row:<label prefix> (the first row of the page
    // whose label starts with it gets the focus), x (a mapping row: cleared);
    // on the login page also x,
    // y, l, r, start, select (the keyboard's buttons), type:<text> (each
    // character pressed on its key, the focus walking there as the d-pad
    // would), tap:<x>,<y> (a touch on the lower panel, fractions)
    void Nav(const std::string& cmd);
    // a message at the bottom (the loop tells how a save or a load went)
    void Toast(const std::string& text);
    // both panels' draw lists for this frame
    void Draw(MenuGfx& gfx);

    // the slot the Save state / Load state rows point at
    int Slot() const { return SlotSel; }
    // a slot's file or picture changed (its picture is drawn anew)
    void SlotChanged(int slot);
    // the label of the focused row and the page's title (for the test log)
    std::string FocusLabel() const;
    std::string PageTitle() const;

private:
    enum class RowKind : uint8_t { Value, Action, Info, Link, Field };
    // Netplay page: the search is on, what it found (a row's Ref is its place here), and the
    // last thing that happened
    bool NetFinding = false;
    std::string NetNote;
    // ... and the console's own network for a session without a router (NetLink.h): asked for
    // and coming up, and the networks of other consoles the Wi-Fi scan found (joining one is
    // Netplay::JoinOwn, which goes on with the menu closed)
    bool NetLinkWanted = false, NetLinkBusy = false;
    std::vector<std::string> NetLinks;
    // opened by OpenNetplay, and pressed in since
    bool AutoOpened = false, AutoTouched = false;
    enum PageId : int
    {
        PageTop, PageDisplay, PageSound, PageControls, PagePerformance, PageSystem,
        PageCheats, PageCheatFolder, PageConfirm,
        // RetroAchievements (IngameMenuRa.cpp)
        PageAchievements, PageLeaderboards, PageRankings, PageLogin,
        // the cheats' search, typed on the keyboard (IngameMenuCheats.cpp)
        PageCheatSearch,
        // the console's nickname, typed on the keyboard (System page)
        PageNickname,
        // the button mapping: the DS buttons, the shortcuts (InputMap.h)
        PageMapButtons, PageMapHotkeys,
        // local wireless play with another console (Netplay.h)
        PageNetplay,
    };
    enum ActionId : int
    {
        ActResume, ActSave, ActLoad, ActRestart, ActExit, ActRestartApply, ActOverride, ActConfirmYes,
        ActConfirmNo, ActCheatsReload,
        ActRaLogin, ActRaLogout, ActRaSync, ActRaLoginGo, ActRaHardcore, ActRaOffHardcore, ActRaOffCheats, ActRaSoftLoad,
        ActRaDeleteAll, ActRaResumeSoft,
        ActCheatSearch, ActCheatClear,
        ActNickname,
        ActMapBind, ActMapReset,
        ActPowerOff, ActReboot,
        ActNetHost, ActNetStop, ActNetFind, ActNetJoin, ActNetLeave, ActNetHostOwn, ActNetJoinOwn, ActNetCancel,
        ActNetLeaveTwo, ActNetKeepWaiting,
        ActNone,
    };
    // what PageConfirm asks (its Arg)
    enum ConfirmId : int
    {
        ConfirmOverrideCreate = 0, ConfirmOverrideDelete = 1, ConfirmHardcore = 2, ConfirmLogout = 3,
        ConfirmSoftLoad = 4,    // hardcore: a state is loaded only after the session goes softcore
        ConfirmDeleteAll = 5,   // log out and delete everything of this account
        ConfirmRestartApply = 6,    // hardcore: restart to apply from the beginning, or resume as softcore
        ConfirmConsoleRestart = 7,  // System > Console changed the console: the game starts from its beginning
        ConfirmPowerOff = 8,    // System > Power Off
        ConfirmReboot = 9,      // System > Reboot
    };
    struct Row
    {
        RowKind Kind = RowKind::Action;
        // in English (the tests' row:<label> and the log name rows by it); drawn
        // in the system's language (MenuLang::T()), but a Raw one (a cheat's, an
        // achievement's, a player's name) as it is
        std::string Label;
        bool Raw = false;
        MenuIcon Icon = MenuIcon::Count;    // Count: none (sub-pages have none)
        // a value row: the choices as shown and their index now; Change(dir)
        // steps it (dir +1 / -1; A steps +1)
        std::vector<std::string> Choices;
        int Index = 0;
        bool Wrap = true;                   // past the last choice comes the first
        bool Percent = false;               // the value is "NN%": drawn with its level bar
        std::function<void(int)> Change;
        std::string Text;                   // a value row without choices, an info row
        int Action = ActNone;
        int Link = -1, LinkArg = 0;
        bool Restart = false;               // applies when the game starts again
        bool SlotRow = false;               // Left/Right change the slot (Save / Load state)
        bool Dim = false;                   // a choice that cannot be taken now
        float ValueShare = 0.55f;           // the most of the row its value may take (the label gets the rest)
        // RetroAchievements rows
        bool Header = false;                // a group's name in a list: never focused
        bool Note = false;                  // (with Header) a line of text across the row, two at most, in ValueRgb
        bool NoLock = false;                // (with Note) without the lock in front: a plain notice, not a rule
        std::string Badge;                  // a picture left of the label (its URL; a trophy while it loads)
        float Progress = -1;                // 0..1: a thin bar under the label
        uint32_t ValueRgb = 0;              // the value in this colour (0: as usual)
        int Ref = -1;                       // the achievement, leaderboard or ranking it shows
        int Caret = -1;                     // a field typed into: where the caret is in Text (bytes)
        int MapAction = -1;                 // a mapping row: the InputMap::Action it binds
    };
    struct PageRef
    {
        int Id = PageTop;
        int Arg = 0;                        // the cheat folder, the confirm's subject
        int Focus = 0;
        float Scroll = 0;                   // rows scrolled (glides to ScrollTarget)
        int ScrollTarget = 0;
        float FocusY = 0;                   // units, glides to the focused row
        bool FocusYSet = false;
        // the focused row's label when the menu closed: the reopening looks
        // for it first (a list that changed meanwhile keeps the same row)
        std::string LeftOn;
    };
    enum MenuState : uint8_t { StClosed, StShowing, StOpen, StHiding };

    std::vector<Row> BuildRows(const PageRef& p);
    // System > Console now picks another console than the one running (a restart to
    // apply then starts the game from its beginning)
    bool ConsoleChanges() const;
    // System > DS BIOS files is not what the game was started with: the BIOS under the game
    // changes at the restart, and a state made on one BIOS does not go on running on the other
    bool BiosChanges() const;
    // ---- RetroAchievements (IngameMenuRa.cpp) ----
    void BuildRaRows(const PageRef& p, std::vector<Row>& rows);
    void RaTopRow(std::vector<Row>& rows);
    std::string RaTitle(const PageRef& p) const;
    bool RaGates() const;
    // the lists from the session: when a page opens and when it says something changed
    void RaRefresh(bool force);
    Request RaSelect(PageRef& p, Row& r);
    // a frame on the login page: the keys and the touch go to the keyboard
    Request RaLoginFrame(uint32_t pressed, uint32_t fire, const MenuTouch& touch);
    void RaKeyboardResult(MenuKeyboard::Result r);
    void RaLoginOpen();
    void RaLoginLeave();
    void RaFrame(float dt);
    void RaSubmitLogin();
    RaSource* RaSrc() const;
    void DrawRaBottom(MenuDrawList& L, float alpha, const std::vector<Row>& rows);
    void DrawRaRowExtras(MenuDrawList& L, const Row& r, float x, float yy, float a, bool focused, float& labelX);
    bool RaNav(const std::string& cmd);
    // ---- the cheats' search (IngameMenuCheats.cpp) ----
    // the Search row (and Clear search, and the matches while a search is on)
    // at the top of the Cheats page, the field and the matches of the search
    // page; true: the page is made, nothing else goes on it
    bool CheatSearchRows(const PageRef& p, std::vector<Row>& rows);
    // the matching cheats, each folder's under its name (the first kMatchesShown,
    // then how many more); how many match in all
    int CheatMatches(std::vector<Row>& rows);
    // the matches of the query, made again only when the query or the list changed
    void CheatHitsRefresh();
    void CheatSearchOpen();
    Request CheatSearchFrame(uint32_t pressed, uint32_t fire, const MenuTouch& touch);
    void CheatSearchResult(MenuKeyboard::Result r);
    bool CheatSearchNav(const std::string& cmd);
    // ---- the console's nickname (System page): typed on the keyboard, kept on Done ----
    void NicknameOpen();
    Request NicknameFrame(uint32_t pressed, uint32_t fire, const MenuTouch& touch);
    void NicknameResult(MenuKeyboard::Result r);
    bool NicknameNav(const std::string& cmd);
    void DrawNicknameBottom(MenuDrawList& L, float alpha);
    // ---- the button mapping ----
    // a mapping row waits for the pad; one frame of that wait; the controls it got
    void CaptureStart(int action);
    void CaptureFrame(float dt, uint32_t controls);
    void MapBind(int action, uint32_t controls);
    // X on a mapping row: nothing bound
    void MapClear(const PageRef& p, const std::vector<Row>& rows);
    void DrawCheatSearchBottom(MenuDrawList& L, float alpha);
    std::string Title(const PageRef& p) const;      // (in English: the log's)
    std::string TitleShown(const PageRef& p) const; // ... as the drawer shows it
    void Enter(int page, int arg, int focus = 0);
    void Back();
    void Step(PageRef& p, const std::vector<Row>& rows, int dir);
    void KeepInView(PageRef& p, int rows);
    Request Select(PageRef& p, std::vector<Row>& rows);
    void ChangeValue(PageRef& p, std::vector<Row>& rows, int dir);
    void ReadBattery(float dt);
    // the upper panel's touch on the drawer (see Frame())
    Request DrawerTouch(const MenuTouch& t, PageRef& p, std::vector<Row>& rows);
    // each page's focused row noted as the menu closes, and the place taken
    // up again as it opens
    void NoteWhereLeft();
    void ComeBack();
    // "the page", row n "label": the place, for the log
    std::string PlaceText() const;
    // the header's time of day ("15:22", "3:22 PM"), made again when the minute turns
    const std::string& ClockText();
    // (rows: the page in view's, built once a frame by Draw())
    void DrawDrawer(MenuDrawList& L, const std::vector<Row>& rows);
    void DrawRows(MenuDrawList& L, const PageRef& p, const std::vector<Row>& rows, float dx, float alpha,
                  float drawerX, float pwu, bool current);
    void DrawBottom(MenuDrawList& L, MenuGfx& gfx, const std::vector<Row>& rows);
    void DrawSlots(MenuDrawList& L, MenuGfx& gfx, float alpha);
    void DrawToast(MenuDrawList& L, float x0);
    void DrawHints(MenuDrawList& L, float x0, float alpha);
    // one hint: a button in its ring (or a word in a pill) and what it does; returns the next x
    float Hint(MenuDrawList& L, float x, const char* key, const char* what, float alpha);
    uint32_t AccentRgb() const;
    int Colour() const;

    Env E;
    std::string GameName;
    MenuState State = StClosed;
    float Show = 0;                         // 0 hidden .. 1 open
    float ShowTime = 0;                     // seconds since the open began (the row cascade)
    uint32_t PrevHeld = 0;
    // key repeat: the direction key held, since when, the next repeat
    uint32_t RepeatKey = 0;
    float RepeatHeld = 0, RepeatNext = 0;

    std::vector<PageRef> Stack;             // the top page first
    // the page change: the page left (its rows as they were), the way, the time
    bool Changing = false;
    PageRef LeftPage;
    std::vector<Row> LeftRows;
    std::string LeftTitle;
    int ChangeDir = 1;
    float ChangeT = 0;

    // the value just changed: its row, its way, the time
    int NudgeRow = -1, NudgeDir = 0;
    float NudgeT = 1;

    std::string ToastText;
    float ToastT = 10;

    // a title wider than its box runs on a ticker: the time since it started
    // (the menu opened, the page changed), and where the title of the page
    // left stood when it did
    float TickerT = 0, LeftTickerT = 0;
    bool TickerTold = false;            // (its log line, once a start)
    // the focused row's ticker (a label or a value that does not fit): the
    // time since the focus came to the row, and where the focus was (the
    // pages deep, the page, its subject, the row)
    float RowTickerT = 0;
    int RowTickerAt[4] = {-1, -1, -1, -1};

    // the drawer by touch (the upper panel's digitizer): the panel's units as
    // the last frame drew it, a finger down, and the row (or the title, -2)
    // it went down on (-1 nothing)
    MenuUnits TopUnits;
    bool TopFinger = false;
    int TopFingerOn = -1;

    int SlotSel = 0;
    // the rows in view on the top panel (MenuUnits::RowsInView(), set by Draw())
    // and where the list ends
    int ViewRows = MenuStyle::RowsInView;
    float ListBottom() const { return MenuStyle::RowY0 + (float)ViewRows * MenuStyle::RowPitch; }
    float SlotsShown = 0;                   // the slot preview fading in and out
    MenuImage SlotImage[10];
    bool SlotImageStale[10];

    int Battery = -1;
    bool Charging = false;
    float BatteryAge = 100;

    // the header's clock: the text, the minute it was made for (-1: make it
    // again, the 12 hour setting read anew), the 12 hour clock
    std::string Clock;
    int64_t ClockMinute = -1;
    bool Clock12 = false;

    // the capture switches (MELONDS_NANO_MENU_SLOW, MELONDS_NANO_MENU_COLOUR):
    // the share of each frame's time the motion moves by, the colour drawn in (-1: the setting's)
    float TimeScale = 1.0f;
    int ColourForced = -1;

    // the mapping row waiting for a press (-1: none): armed once every control is
    // let go (the A that started it), the controls pressed since, the time waited
    int CaptureAction = -1;
    bool CaptureArmed = false;
    uint32_t CaptureControls = 0;
    float CaptureT = 0;

    // the confirm page: what Yes does
    int ConfirmWhat = 0;
    Request Pending;

    // ---- RetroAchievements ----
    std::vector<RaClient::Achievement> RaAch;
    std::vector<RaClient::Leaderboard> RaBoards;
    RaClient::Rankings RaRank;
    RaClient::GameInfo RaGame;
    RaClient::UserInfo RaUser;
    RaClient::QueueInfo RaQueue;
    RaClient::State RaStateNow = RaClient::State::Off;
    std::string RaNotice, RaNoticeShort;    // the approval notice (ApprovalNotice()), "" none
    std::string RaStatus;
    RaClient::Prefs RaPrefs;
    bool RaHardcorePref = false, RaEnabledNow = false;
    uint32_t RaGenSeen = 0, RaMenuGenSeen = 0, RaSyncSeen = 0;
    bool RaHave = false;                    // a snapshot was taken this opening
    float RaTime = 0;                       // seconds the menu is open (the caret, the dots)
    // the leaderboard whose rankings the lower panel shows: asked once the focus rests on it
    uint32_t RaRankWant = 0, RaRankAsked = 0;
    float RaRankRest = 0;
    // the login page
    MenuKeyboard Kb;
    TextField LoginUser, LoginPass;
    int LoginField = 0;                     // 0 the user name, 1 the password
    bool LoginReveal = false, LoginBusy = false;
    bool LoginHardcore = false;             // the login's hardcore choice (off until RA approves GammaOS)
    bool LoginRestart = false;              // signed in with hardcore turned on: the game starts over
    std::string LoginMsg;
    uint32_t LoginMsgRgb = 0;
    float LoginDoneT = -1;                  // signed in: back to the Achievements page after a moment
    bool PrevTouchDown = false;
    MenuUnits RaBottomUnits;                // the lower panel, as the last frame drew it (the touch's units)

    // ---- the cheats' search: what is looked for (kept while the game runs) ----
    TextField CheatQuery;
    // the nickname as it is being typed (the setting changes on Done only)
    TextField NickField;
    // its matches, by group (0 the top level, 1.. the folders, last the player's
    // codes), for the query and the list they were made for (made again when the
    // list is loaded or read again, whatever its size and place)
    struct CheatHitGroup
    {
        int Group;
        std::vector<int> Hits;
    };
    std::vector<CheatHitGroup> CheatHits;
    int CheatHitTotal = 0;
    std::string CheatHitsFor;
    size_t CheatHitsCount = 0;
    const void* CheatHitsData = nullptr;
    bool CheatHitsMade = false;
};

}

#endif // MELONDS_NANO_INGAMEMENU_H
