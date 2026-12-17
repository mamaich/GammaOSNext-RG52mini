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

// What the RetroAchievements pictures look like: the gameplay cards, the
// progress pill, a challenge badge, a leaderboard's box (each laid out at
// 0, 0 into a list that MenuGfx::Raster() draws into memory), and the
// bottom panel's cards while the Achievements pages are open (laid out into
// the menu's own list). Units and fonts are the menu's (MenuGfx.h), the
// look is the pico drawer's: the dark blue air of its glass, Inter, the
// accent stripe and wash of its focused row.

#ifndef MELONDS_NANO_RACARDS_H
#define MELONDS_NANO_RACARDS_H

#include <stdint.h>

#include <memory>
#include <string>
#include <vector>

#include "MenuGfx.h"
#include "RaClient.h"

namespace MelonNano
{

struct Picture;

namespace RaCards
{

// The server's word on this client (RaSource::Verdict()): while it says "not
// validated" the server credits hardcore unlocks as softcore, and every place
// that offers or shows hardcore says so, in the server's own words when it
// sends some, else in these (SPEC "Hardcore", user 11-14). Nothing is shown
// for "unknown" or "validated", and the notice goes the first time the server
// stops warning: no constant, no rebuild
constexpr const char* kNotApproved =
    "RetroAchievements has not approved GammaOS yet: hardcore unlocks count as softcore";
constexpr const char* kNotApprovedShort = "Not approved: counts as softcore";
// the pseudo achievement the server adds for a client it does not know: never a row, a count or a card
constexpr uint32_t kServerWarningId = 101000001;
// what hardcore does, one point each (the Hardcore row's card, its confirm); notice: the
// approval notice to head it ("" none)
std::vector<std::string> HardcoreRules(bool restart, const std::string& notice);

// the cards' accents beside the menu colour
constexpr uint32_t kGold = 0xFFD36B;    // unlocks, mastery
constexpr uint32_t kGreen = 0x8FE3B0;   // signed in, back online, all sent
constexpr uint32_t kRed = 0xFF9C9C;     // errors, a failed challenge
constexpr uint32_t kAmber = 0xFFC870;   // offline, waiting to sync

// ---- the gameplay pictures' text sizes, in one place ----
// (user 11-14: the cards must be read at arm's length on both panels.) The
// fonts are the menu's (MenuFont, rasterised for each panel's height); a unit
// is MenuUnits::PxPerUnit panel pixels: 0.867 on the RG DS (640x480, the 1.3
// text boost of small panels), 1.067 on the RG DS Plus (1024x768). Body text
// is the menu's row text, titles are larger, nothing is under 14 px on the RG
// DS. Translations and other fonts keep these sizes (mni18n: read them here).
//   header (upper case, the accent)   Value    16 units: 13.9 px RG DS, 17.1 px Plus
//   chip ("+25", "HARDCORE")          Value    16
//   title                             Title    29 units: 25.1 px, 30.9 px
//   description, note                 Row      21 units: 18.2 px, 22.4 px (the menu's rows)
//   pill and tracker figures          RowFocus 21
// A title wider than the card runs on the ticker; a description takes up to
// kBodyLines lines, and runs on the ticker on one line when it needs more.
// Text never shrinks. The card is at most kCardFrac of the DS top screen's
// width (and kCardMaxW units), at its top right; it stands on a solid dark
// ground, nothing of the game shows behind its text.
constexpr MenuFont kHeadFont = MenuFont::Value;
constexpr MenuFont kChipFont = MenuFont::Value;
constexpr MenuFont kTitleFont = MenuFont::Title;
constexpr MenuFont kBodyFont = MenuFont::Row;
constexpr MenuFont kFigureFont = MenuFont::RowFocus;
constexpr int kBodyLines = 3;
constexpr int kNoteLines = 3;
constexpr float kCardFrac = 0.62f;
constexpr float kCardMaxW = 500.0f;

// a gameplay card
struct Card
{
    uint32_t Accent = 0;
    std::string Header;                 // upper case, in the accent
    std::string Title;
    std::string Line;                   // the description, the detail
    std::string Chip;                   // a small tag right of the header ("+10", "HARDCORE")
    uint32_t ChipColour = 0;
    std::shared_ptr<const Picture> Pic; // the badge, the game's icon, the avatar
    MenuIcon Icon = MenuIcon::Count;    // in the picture's place while there is none
    bool Big = false;                   // mastery
    std::string Note;                   // a last line in the hardcore gold (why softcore; the player and time)
};

// a text of a card that runs on the ticker when it is wider than its room:
// the card leaves it out, a strip of its own carries it
struct CardText
{
    std::string Text;
    MenuFont Font = MenuFont::Info;
    uint32_t Rgb = 0;
    float X = 0, Baseline = 0, W = 0;   // its room on the card (units)
    float TextW = 0;                    // its width
    bool Ticker = false;
};
struct CardLayout
{
    float W = 0, H = 0;                 // units
    CardText Title, Line;               // (Line: one line, the ticker's when it runs)
};
// the card at 0, 0, at most maxW units wide
CardLayout DrawCard(MenuDrawList& L, const Card& c, float maxW);
// a text alone, for a ticker: its size (units) and baseline in the strip
void DrawStrip(MenuDrawList& L, const CardText& t, float& w, float& h, float& baseline);

// the progress pill: badge, "23/50", a bar of pct (0..100)
void DrawPill(MenuDrawList& L, std::shared_ptr<const Picture> pic, const std::string& value, float pct, uint32_t accent,
              float& w, float& h);
// a challenge badge: outcome 0 running, 1 ended in its unlock, -1 missed
void DrawChallenge(MenuDrawList& L, std::shared_ptr<const Picture> pic, int outcome, float& w, float& h);
// a leaderboard's running value
void DrawTracker(MenuDrawList& L, const std::string& value, uint32_t accent, float& w, float& h);

// ---- the bottom panel while the Achievements pages are open ----
// the box the cards fill on a panel (units): above the hints
void DetailBox(const MenuDrawList& L, float& x, float& y, float& w, float& h);
void DrawAchievement(MenuDrawList& L, const RaClient::Achievement& a, std::shared_ptr<const Picture> pic, bool hardcore,
                     uint32_t accent, float alpha);
struct Summary
{
    RaClient::State State = RaClient::State::Off;
    std::string Status;
    RaClient::UserInfo User;
    RaClient::GameInfo Game;
    RaClient::QueueInfo Queue;
    std::string GameTitle;              // the menu's own title when no set is loaded
    std::shared_ptr<const Picture> GamePic, AvatarPic;
};
void DrawSummary(MenuDrawList& L, const Summary& s, uint32_t accent, float alpha);
void DrawLeaderboard(MenuDrawList& L, const RaClient::Leaderboard& lb, const RaClient::Rankings* rank, uint32_t accent,
                     float alpha,
                     float tickerT = 0.0f);
// what RetroAchievements keeps and sends (the privacy note of the About row)
void DrawAbout(MenuDrawList& L, uint32_t accent, float alpha);
// what a confirm page's Yes does: a title, a tag, the points one under the other
void DrawNotice(MenuDrawList& L, const char* tag, uint32_t tagRgb, const std::string& title,
                const std::vector<std::string>& points, MenuIcon icon, uint32_t accent, float alpha);

// ---- helpers ----
// the text in lines of at most maxW units (words kept whole where they fit),
// at most maxLines, the last one cut with an ellipsis when more is left
std::vector<std::string> Wrap(const MenuDrawList& L, MenuFont f, const std::string& text, float maxW, int maxLines);
// 1234567 -> "1,234,567"
std::string Thousands(uint64_t v);
// "The game resumed" -> "the game resumed"
std::string LowerFirst(const std::string& s);
// 11520 s -> "3 h 12 min"
std::string PlayTime(uint32_t seconds);
const char* ModeName(RaClient::Mode m);
uint32_t ModeColour(RaClient::Mode m, uint32_t accent);

}

}

#endif // MELONDS_NANO_RACARDS_H
