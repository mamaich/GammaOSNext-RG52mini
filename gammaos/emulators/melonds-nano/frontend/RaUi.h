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

// RetroAchievements on screen: the gameplay layer and what the menu's pages
// read through it.
//
// The gameplay layer (menu closed) draws on the DS top screen, as the user
// chose: the cards slide in at the top right, one after another (6 s each,
// 3 s while more wait; game start, welcome, unlock, mastery, leaderboard
// results, the connection and the sync, server errors once); the progress
// pill (badge, "23/50", a bar) sits at the bottom centre for 2 s after each
// change; the challenge badges stack at the left edge and end with a tick
// or a cross; a leaderboard's running value stands in a box at the bottom
// right. The touch screen stays clear. Each of these is a picture drawn
// once in memory (RaCards.h, MenuGfx::Raster(), on a worker thread) and
// shown by the renderer's overlay (VKRenderer::SetOverlay(), a box that
// samples the picture as its last draw on the top screen, or over the copy
// pass's panel picture at the panel's pixels: never under an LCD effect,
// VkPresent::PanelOverlays()); a frame only
// moves and fades the boxes. Nothing on screen and no event waiting:
// Wanted() is false and the frame loop does nothing for this layer (one
// test a frame). The unlock chime is mixed into the game's own sound
// (AudioOut::PlayCue()), never during fast forward.
//
// The data comes from RaClient (RaClient.h) through a Source, or, in the UI
// test mode (MELONDS_NANO_RAUI_FAKE=1, shell runs only), from a made-up
// session that fills every page and fires the cards on
// sys.gammaos.melonds_nano.ra_ui_test=<what> (see RaUi.cpp), for captures
// with any game and without the server.
//
// Threads: everything here is called on the emulation thread (between
// frames, or from the menu while the game is paused); the worker only draws
// the pictures it is handed.

#ifndef MELONDS_NANO_RAUI_H
#define MELONDS_NANO_RAUI_H

#include <stdint.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "MenuGfx.h"
#include "RaClient.h"

namespace melonDS { class VKRenderer; }

namespace MelonNano
{

class AudioOut;
struct Picture;

// What the UI reads and asks for: RaClient's interface for the UI, so the
// pages and the cards work the same from the real session and from the
// test mode's made-up one
class RaSource
{
public:
    virtual ~RaSource() = default;
    virtual RaClient::State GetState() const = 0;
    virtual std::string StatusText() const = 0;
    virtual RaClient::UserInfo User() const = 0;
    virtual RaClient::GameInfo Game() const = 0;
    virtual std::vector<RaClient::Achievement> Achievements() = 0;
    virtual std::vector<RaClient::Leaderboard> Leaderboards() = 0;
    virtual void FetchRankings(uint32_t leaderboardId, uint32_t first, uint32_t count) = 0;
    virtual RaClient::Rankings GetRankings() const = 0;
    virtual RaClient::QueueInfo Queue() const = 0;
    virtual void Login(const std::string& user, const std::string& password) = 0;
    virtual void Logout() = 0;
    virtual void Logout(RaClient::LogoutKind kind) = 0;
    virtual void SetEnabled(bool on) = 0;
    virtual bool Enabled() const = 0;
    virtual RaClient::HardcoreChange SetHardcore(bool on) = 0;
    virtual bool HardcorePreference() const = 0;
    virtual bool HardcoreActive() const = 0;
    virtual bool HardcoreGates() const = 0;
    virtual bool SwitchToSoftcore(const std::string& reason) = 0;
    virtual std::string UserAgent() const = 0;
    virtual void SyncNow() = 0;
    virtual RaClient::Prefs GetPrefs() const = 0;
    virtual void SetPrefs(const RaClient::Prefs& p) = 0;
    virtual uint32_t Generation() const = 0;
    virtual uint32_t PendingEvents() const = 0;
    virtual bool TakeEvent(RaClient::Event& out) = 0;
    virtual bool Badge(const std::string& url, std::shared_ptr<const Picture>& out) = 0;
    // the server's word on this client: unknown (nothing heard yet), not validated
    // (hardcore unlocks count as softcore: Title / Text are the server's own words
    // when it sent some), validated
    struct ClientVerdict
    {
        enum Kind : uint8_t { Unknown, NotValidated, Validated };
        Kind State = Unknown;
        std::string Title, Text;
        std::string Message;        // the answer's own warning text, "" none
    };
    virtual ClientVerdict Verdict() const = 0;
};

// the approval notice for a verdict: "" unless it is "not validated"; the
// server's words first, GammaOS's when it sent none (shortForm: one line)
std::string ApprovalNotice(const RaSource::ClientVerdict& v, bool shortForm);

class RaUi
{
public:
    RaUi();
    ~RaUi();
    RaUi(const RaUi&) = delete;
    RaUi& operator=(const RaUi&) = delete;

    // ra: the session (nullptr: none, the menu shows the Achievements row as
    // off). gfx: the menu's art and panels (the cards use its fonts and
    // icons). audio: the chime's way out (nullptr: none). gameTitle: what
    // the test mode calls its game
    void Init(RaClient* ra, MenuGfx& gfx, melonDS::VKRenderer& vk, AudioOut* audio, const std::string& gameTitle);
    // before the renderer and the menu layer go
    void Shutdown(melonDS::VKRenderer& vk);

    // the frame loop calls Frame() after a frame when this is true: an event
    // waits, or something is on screen or on its way
    bool Wanted() const
    {
        return Busy || (Ra ? Ra->PendingEvents() != 0 : FakeEvents.load(std::memory_order_relaxed) != 0);
    }
    // between frames (emulation thread): the events, the animations, the boxes
    void Frame(melonDS::VKRenderer& vk, bool fastForward);

    // the menu is about to open (before the frame it freezes): the boxes go,
    // the times stand still; closed again, they go on where they were
    void MenuOpening(melonDS::VKRenderer& vk);
    void MenuClosed();

    // (added for mnauto) a card that is not RetroAchievements' own, in the same look: the
    // autosave's notices at launch (AutoResume.h). Amber, the load icon; after Init
    void Notice(const std::string& header, const std::string& title, const std::string& line);
    // (added for mnauto) a line the game start card adds to its note: a hardcore start
    // that left the autosave alone says so (AutoResume::kHardcoreStartNote)
    void SetStartNote(const std::string& note);

    // ---- for the menu (emulation thread, game paused) ----
    // nullptr: no RetroAchievements in this run
    RaSource* Source() { return Src.get(); }
    // the events that came while the menu is open: the cards keep theirs
    // for later, the menu reads the ones it shows itself (a login's answer,
    // a sync's) through these; MenuGeneration() moves with each
    void Pump();
    uint32_t MenuGeneration() const { return MenuGen; }
    // the last login answer since LoginAsked(): 0 none yet, 1 ok, -1 failed (with its words)
    int LoginAnswer() const { return LoginResult; }
    const std::string& LoginError() const { return LoginWhy; }
    const std::string& LoginName() const { return LoginWho; }
    // the menu sent a login: its answer is the menu's (no welcome card while it shows it)
    void LoginAsked();
    void LoginShown() { LoginResult = 0; }
    // the menu left the login page before the answer: it is the cards' again
    void LoginLeft() { LoginFromMenu = false; }
    // the test mode is on
    bool Fake() const { return !Ra && Src; }
    // (the test mode: ra_ui_test=restartrow shows "Restart game to apply" without a
    // setting changed, for the captures of its hardcore confirm)
    bool TestRestartRow() const;
    // the last sync's answer (a menu toast): SyncGeneration() moves with each
    uint32_t SyncGeneration() const { return SyncGen; }
    int SyncSent = 0, SyncRefused = 0, SyncLeft = 0;

    struct Impl;

private:
    RaClient* Ra = nullptr;
    std::unique_ptr<RaSource> Src;
    std::unique_ptr<Impl> I;
    bool Busy = false;
    std::atomic<uint32_t> FakeEvents {0};
    uint32_t MenuGen = 0, SyncGen = 0;
    int LoginResult = 0;
    bool LoginFromMenu = false;
    std::string LoginWhy, LoginWho;
    friend struct Impl;
};

}

#endif // MELONDS_NANO_RAUI_H
