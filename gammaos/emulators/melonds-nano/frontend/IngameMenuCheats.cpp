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

// The in-game menu's search of the cheats (IngameMenu.h).
//
// The Cheats page starts with a Search row. A opens the search page: its
// field on the upper panel, the on-screen keyboard (MenuKeyboard, the same as
// the RetroAchievements login) on the lower one, keys and touch alike. Every
// key filters the list under the field at once: a cheat matches when its
// name or its folder's name holds what is typed, letters in either case.
// B, Done or Cancel close the keyboard and keep the search; the Cheats page
// then shows the Search row with the words, a Clear search row and the
// matches, each folder's under its name, every one switched on or off there
// as on its own page (and saved the same way). Hardcore keeps the Cheats
// page closed, so the search with it.

#include "IngameMenu.h"

#include <stdio.h>
#include <string.h>

#include "Cheats.h"
#include "Input.h"
#include "MenuLang.h"

namespace MelonNano
{

namespace
{

// the text with its ASCII letters in lower case (the rest as it is): the
// search does not care about case
std::string Folded(const std::string& s)
{
    std::string out = s;
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return out;
}

constexpr size_t kQueryMax = 40;      // bytes typed, at most
constexpr int kMatchesShown = 60;     // matches listed, at most (then "and N more")

}

void IngameMenu::CheatHitsRefresh()
{
    Cheats* c = E.CheatList;
    const std::vector<Cheat>* list = c ? &c->List() : nullptr;
    const size_t n = list ? list->size() : 0;
    const void* at = n ? (const void*)list->data() : nullptr;
    if (CheatHitsFor == CheatQuery.Text && CheatHitsCount == n && CheatHitsData == at && CheatHitsMade)
        return;
    CheatHitsFor = CheatQuery.Text;
    CheatHitsCount = n;
    CheatHitsData = at;
    CheatHitsMade = true;
    CheatHits.clear();
    CheatHitTotal = 0;
    if (!c || CheatQuery.Text.empty())
        return;
    // (once per query and list: every name folded once, not per drawn frame)
    const std::vector<CheatFolder>& folders = c->Folders();
    const std::string q = Folded(CheatQuery.Text);
    std::vector<bool> folderHolds(folders.size());
    for (size_t f = 0; f < folders.size(); f++)
        folderHolds[f] = Folded(folders[f].Name).find(q) != std::string::npos;
    const bool customHolds = Folded("Your codes").find(q) != std::string::npos;
    // the groups as the Cheats page has them: the top level (0), each folder (1..), the player's codes (last)
    const int groups = (int)folders.size() + 2;
    std::vector<std::vector<int>> by(groups);
    for (int i = 0; i < (int)n; i++)
    {
        const Cheat& ch = (*list)[i];
        const int g = ch.Custom ? groups - 1 : (ch.Folder >= 0 && ch.Folder < (int)folders.size()) ? ch.Folder + 1 : 0;
        const bool groupHolds = g == groups - 1 ? customHolds : g > 0 && folderHolds[g - 1];
        if (groupHolds || Folded(ch.Name).find(q) != std::string::npos)
            by[g].push_back(i);
    }
    for (int g = 0; g < groups; g++)
        if (!by[g].empty())
        {
            CheatHitTotal += (int)by[g].size();
            CheatHits.push_back({g, std::move(by[g])});
        }
}

int IngameMenu::CheatMatches(std::vector<Row>& rows)
{
    Cheats* c = E.CheatList;
    if (!c)
        return 0;
    CheatHitsRefresh();
    const std::vector<Cheat>& list = c->List();
    const std::vector<CheatFolder>& folders = c->Folders();
    const int groups = (int)folders.size() + 2;
    // the first matches only: a page of them is what a search is for, and every
    // row is made again each frame (a large database would not keep the pace)
    int shown = 0;
    for (const CheatHitGroup& grp : CheatHits)
    {
        if (shown >= kMatchesShown)
            break;
        if (grp.Group > 0)
        {
            // the folder of the matches under it
            Row h;
            h.Kind = RowKind::Info;
            h.Header = true;
            h.Label = grp.Group == groups - 1 ? std::string("Your codes") : folders[grp.Group - 1].Name;
            h.Raw = grp.Group != groups - 1;
            h.Text = std::to_string(grp.Hits.size());
            rows.push_back(std::move(h));
        }
        for (int i : grp.Hits)
        {
            if (shown >= kMatchesShown)
                break;
            Row r;
            r.Kind = RowKind::Value;
            r.Label = list[i].Name;
            r.Raw = true;
            r.Choices = {"Off", "On"};
            r.Index = list[i].On ? 1 : 0;
            r.Change = [this, c, i](int)
            {
                c->Toggle(i);
                c->Save();
                if (Pending.What == Request::None)
                    Pending.What = Request::CheatsChanged;
            };
            rows.push_back(std::move(r));
            shown++;
        }
    }
    if (CheatHitTotal > shown)
    {
        Row more;
        more.Kind = RowKind::Info;
        more.Label = MenuLang::F("And %d more: type more letters", CheatHitTotal - shown);
        rows.push_back(more);
    }
    return CheatHitTotal;
}

bool IngameMenu::CheatSearchRows(const PageRef& p, std::vector<Row>& rows)
{
    Cheats* c = E.CheatList;
    if (!c || c->List().empty())
        return false;
    if (p.Id == PageCheatSearch)
    {
        // the field (typed into from the keyboard below) and what it finds so far
        Row f;
        f.Kind = RowKind::Field;
        f.Label = "Search";
        f.Text = CheatQuery.Text;
        f.Caret = CheatQuery.Caret;
        f.Choices = {"Name or folder"};
        f.ValueShare = 0.66f;
        rows.push_back(std::move(f));
        if (CheatQuery.Text.empty())
        {
            Row hint;
            hint.Kind = RowKind::Info;
            hint.Label = "Type part of a name";
            rows.push_back(std::move(hint));
        }
        else if (CheatMatches(rows) == 0)
        {
            Row none;
            none.Kind = RowKind::Info;
            none.Label = "No cheat matches";
            rows.push_back(std::move(none));
        }
        return true;
    }
    Row s;
    s.Kind = RowKind::Action;
    s.Label = "Search";
    s.Action = ActCheatSearch;
    s.Text = CheatQuery.Text;
    s.ValueShare = 0.62f;
    rows.push_back(std::move(s));
    if (CheatQuery.Text.empty())
        return false;
    Row clear;
    clear.Kind = RowKind::Action;
    clear.Label = "Clear search";
    clear.Action = ActCheatClear;
    rows.push_back(std::move(clear));
    if (CheatMatches(rows) == 0)
    {
        Row none;
        none.Kind = RowKind::Info;
        none.Label = "No cheat matches";
        rows.push_back(std::move(none));
    }
    return true;
}

void IngameMenu::CheatSearchOpen()
{
    if (RaGates())
    {
        // (the Cheats row refuses in hardcore; this is the same refusal for any other way in)
        Toast("Cheats are off in hardcore");
        return;
    }
    CheatQuery.MaxBytes = kQueryMax;
    CheatQuery.Caret = (int)CheatQuery.Text.size();
    if (Cheats* c = E.CheatList)
    {
        // (for the log: what a search goes through, and its largest folder)
        std::vector<int> per(c->Folders().size());
        for (const Cheat& ch : c->List())
            if (!ch.Custom && ch.Folder >= 0 && ch.Folder < (int)per.size())
                per[ch.Folder]++;
        int big = -1;
        for (int f = 0; f < (int)per.size(); f++)
            if (big < 0 || per[f] > per[big])
                big = f;
        fprintf(stderr, "menu: search over %d cheats in %d folders (the largest \"%s\", %d)\n", (int)c->List().size(),
                (int)per.size(), big >= 0 ? c->Folders()[big].Name.c_str() : "", big >= 0 ? per[big] : 0);
    }
    Kb.Reset();
    PrevTouchDown = false;
    Enter(PageCheatSearch, 0, 0);
}

void IngameMenu::CheatSearchResult(MenuKeyboard::Result r)
{
    switch (r)
    {
        case MenuKeyboard::Result::Edited:
        {
            std::vector<Row> rows;
            const int n = CheatMatches(rows);
            fprintf(stderr, "menu: search \"%s\": %d cheat%s\n", CheatQuery.Text.c_str(), n, n == 1 ? "" : "s");
            break;
        }
        case MenuKeyboard::Result::Action:
        case MenuKeyboard::Result::Cancel:
            // Done or Cancel: the keyboard goes, the search stays
            Back();
            break;
        default:
            break;
    }
}

IngameMenu::Request IngameMenu::CheatSearchFrame(uint32_t pressed, uint32_t fire, const MenuTouch& touch)
{
    // B closes the keyboard and keeps the search (Delete on the keyboard, or
    // a touch on it, takes a letter back)
    if (pressed & kKeyB)
    {
        Back();
        return Request();
    }
    MenuKeyboard::Result r = Kb.Keys(CheatQuery, pressed, fire, RaTime);
    if ((touch.Down || touch.Tapped || PrevTouchDown) && RaBottomUnits.W > 0)
    {
        const MenuKeyboard::Result t = Kb.Touch(CheatQuery, touch.Down, touch.Tapped, touch.X * RaBottomUnits.W,
                                                touch.Y * RaBottomUnits.H, RaTime);
        if (t != MenuKeyboard::Result::None)
            r = t;
    }
    PrevTouchDown = touch.Down;
    CheatSearchResult(r);
    return Request();
}

bool IngameMenu::CheatSearchNav(const std::string& cmd)
{
    if (Stack.empty() || Stack.back().Id != PageCheatSearch)
        return false;
    if (cmd.compare(0, 5, "type:") == 0)
    {
        // (tests: each character on its key, as a press would)
        const std::string text = cmd.substr(5);
        for (size_t i = 0; i < text.size(); i++)
        {
            const uint32_t cp = (unsigned char)text[i];
            if (cp < 0x80 && !Kb.Type(CheatQuery, cp, RaTime))
                fprintf(stderr, "menu: no key types '%c'\n", (char)cp);
        }
        CheatSearchResult(MenuKeyboard::Result::Edited);
        return true;
    }
    if (cmd.compare(0, 4, "tap:") == 0)
    {
        // (tests: a touch on the lower panel, fractions of it, down and up)
        float x = 0, y = 0;
        if (sscanf(cmd.c_str() + 4, "%f,%f", &x, &y) == 2 && RaBottomUnits.W > 0)
        {
            Kb.Touch(CheatQuery, true, false, x * RaBottomUnits.W, y * RaBottomUnits.H, RaTime);
            CheatSearchResult(Kb.Touch(CheatQuery, false, false, x * RaBottomUnits.W, y * RaBottomUnits.H, RaTime));
        }
        return true;
    }
    static const struct { const char* Name; uint32_t Press, Fire; } kKeys[] = {
        {"up", 0, kKeyUp}, {"down", 0, kKeyDown}, {"left", 0, kKeyLeft}, {"right", 0, kKeyRight},
        {"accept", kKeyA, 0}, {"a", kKeyA, 0}, {"cancel", kKeyB, 0}, {"b", kKeyB, 0}, {"x", kKeyX, 0},
        {"y", kKeyY, 0}, {"l", kKeyL, 0}, {"r", kKeyR, 0}, {"start", kKeyStart, 0}, {"select", kKeySelect, 0},
    };
    for (const auto& k : kKeys)
        if (cmd == k.Name)
        {
            CheatSearchFrame(k.Press, k.Fire, MenuTouch());
            return true;
        }
    return false;
}

void IngameMenu::DrawCheatSearchBottom(MenuDrawList& L, float alpha)
{
    if (Stack.empty() || Stack.back().Id != PageCheatSearch)
        return;
    MenuKeyboard::Labels lab;
    lab.Field = "Search";
    lab.ActionText = "Done";
    lab.ActionIcon = MenuIcon::Enter;
    lab.Placeholder = "Type a cheat or folder name";
    // (the keyboard fades in with its page)
    Kb.Draw(L, CheatQuery, lab, AccentRgb(), alpha * (Changing ? MenuAnim::Smooth(ChangeT) : 1.0f), RaTime);
}

}
