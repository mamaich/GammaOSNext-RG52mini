# melonds-nano and RetroAchievements

melonds-nano supports [RetroAchievements](https://retroachievements.org): achievements,
leaderboards and rich presence for DS games, in hardcore and softcore, with unlocks earned
offline sent later. It is built on rcheevos, RetroAchievements' own library (the
rc_client API), used unmodified.

This file maps RetroAchievements' requirements for hardcore approval onto melonds-nano:
what each requirement asks, where melonds-nano meets it, and how that was checked. The
privacy policy is [PRIVACY.md](PRIVACY.md); the open-source components in the executable,
with their licences and upstream links, are listed in [README.md](README.md).

The requirements come from two pages:
- RetroAchievements' [Hardcore Compliance Requirements](https://docs.retroachievements.org/general/hardcore-compliance-requirements.html)
  (sections A to G below follow its order);
- the rcheevos wiki's [rc_client integration](https://github.com/RetroAchievements/rcheevos/wiki/rc_client-integration) guide.

Source files named below are under frontend/ unless a path is given.

## How it fits together

- **RaClient** (RaClient.h, RaClient.cpp) owns rc_client. The emulation thread calls
  `rc_client_do_frame` right after every emulated frame (main.cpp, both `RunFrame` call
  sites: normal play and fast forward, and the frames the game runs behind the in-game
  menu in hardcore). A helper thread handles the login, the game's load and the server's
  answers; while the game is paused it calls `rc_client_idle` once a second. Every
  rc_client call is made under one lock.
- **RaTransport** (RaTransport.h, RaTransport.cpp) sends rc_client's requests with the
  device's curl, HTTPS only, certificates checked.
- **RaOffline** (RaOffline.h, RaOffline.cpp) keeps the login token, the answers needed to
  start a game offline, and the queue of unlocks earned offline.
- **The in-game menu** shows the achievement list, the account, the hardcore setting and
  the popups (IngameMenu, RaUi).

## User agent

melonds-nano identifies itself to RetroAchievements as

    GammaOS-MelonDSNano/<version> (Android <release>) rcheevos/<rcheevos version>

for example `GammaOS-MelonDSNano/1.0.0 (Android 14) rcheevos/12.3`.

- **Product:** GammaOS-MelonDSNano, used by no other client.
- **Version:** numeric (major.minor.patch). It is one constant, `MELONDS_NANO_VERSION` in
  frontend/CMakeLists.txt; the build refuses a value that is not numeric.
  It is raised for every release build of the executable and never reused
  (build-core.sh says so in its header and prints the version it builds).
- **System:** the Android release of the device (`ro.build.version.release`).
- **Extension:** `rc_client_get_user_agent_clause()`, which adds the rcheevos version.

The whole string is built in `RaClient::Start` (RaClient.cpp) and can be read back with
`RaClient::UserAgent()`.

| Version | Date | Notes |
| --- | --- | --- |
| 1.0.0 | 14 November 2026 | First version that talks to RetroAchievements. |
| 1.0.1 | 21 November 2026 | The first build from melonds-nano's own repository (melonDS as an untouched submodule with patches), with freshly taken optimisation profiles. No change to the RetroAchievements code. |
| 1.0.2 | 26 November 2026 | The build of GammaOS 1.5.0. Since 1.0.1: button mapping and hotkeys, the lid, Quick Resume before Android has started, the unregistered badge, retrained profiles. No change to the RetroAchievements code. |
| 1.0.3 | 27 November 2026 | After an Android app was open the display kept the small memory bandwidth requests of the Android composer and the game ran on a slower memory bus; the presenter now asks for the driver's own figure again. No change to the RetroAchievements code. |
| 1.0.4 | 12 December 2026 | A component update for GammaOS 1.5.1: the in-game menu no longer freezes the game for about two seconds the first time it opens after a GPU driver update, and Shader Alignment lays the LCD shaders on the screen's own pixels. Nothing about RetroAchievements changed. |

melonds-nano has never sent any other user agent. Its user agent is its own and is not
derived from another client's: GammaOS's other DS emulator, drastic-nano, has its own
product token (GammaOS-DrasticNano) and its own login, and the melonDS projects melonds-nano
builds on send none.

## Hardcore default and RetroAchievements' verdict on this client

RetroAchievements counts hardcore unlocks as softcore for a client whose user agent it has
not validated, and says so itself: for such a client its answer to every game's set carries
a warning entry (id 101000001 and up, today titled "Warning: Unknown Emulator", described
"Hardcore unlocks cannot be earned using this emulator."). melonds-nano reads that verdict
from every online answer to a set (`Impl::NoteVerdict`, `RaOffline::SetWarning`):

- warning entry present: not validated; absent, in a set with real achievements: validated;
  a set without achievements says nothing;
- the set answer for such a client also carries a top-level "Warning" text (rcheevos does
  not read it; today "The server does not recognize this client and will not allow
  hardcore unlocks. Please send a message to RAdmin on the RetroAchievements website for
  information on how to submit your emulator for hardcore consideration."); melonds-nano
  keeps it with the verdict and shows it as the server words it;
- the last online verdict, with its time and the entry's words, is kept on the device
  (ra/approval), so the login card and offline sessions show the last known state;
- while the verdict is "not validated", the menu says that hardcore unlocks count as
  softcore, in the server's own words (`RaClient::Approval`, `RaClient::HardcoreCountsAsSoftcore`);
- the hardcore setting, while the player has not chosen, follows the verdict: softcore
  until the server validates the client, hardcore by default from the next game start
  once it has. A choice the player made is never changed. A session that started in
  hardcore by default drops to softcore (allowed mid-session) if the online answer says
  "not validated", and its game start card says why ("RetroAchievements does not validate
  this client yet").

So approval shows up on every device with the next online answer, with no release and no
setting to change. The warning entry itself is never listed or counted as an achievement and
never shows an unlock card.

Until then softcore is the default, as RetroAchievements' compliance page allows when
hardcore is one press away and clearly shown: the login card offers it, the Achievements
page has a Hardcore row, and every game start shows the mode.

## Requirement map

### A. RetroAchievements features

| Requirement | How melonds-nano meets it | Where | Checked |
| --- | --- | --- | --- |
| The achievement list is easy to reach in the emulator | The in-game menu (Back or Guide) has an Achievements row on its top page; the page lists every achievement in groups (waiting to sync, active challenges, almost there, locked, unlocked, unsupported), with the focused one's details on the second screen | IngameMenu, RaUi; `RaClient::Achievements` | |
| Triggers are evaluated correctly; Measured and Trigger flags shown | `rc_client_do_frame` on every emulated frame; measured progress and challenge (trigger) indicators raised as events and drawn as the progress pill and challenge badges | main.cpp (after `nds->RunFrame()`), `RaClient::DoFrame`, `Impl::OnEvent` | Test ROM: a one-frame pulse and a delta edge unlock on exactly their frame; measured progress counts up; a primed challenge shows and hides with success or failure |
| Rich presence and leaderboards work | rc_client's own rich presence pings; leaderboards started, tracked, submitted, with the scoreboard result; rankings in the menu | rc_client; `RaClient::Leaderboards`, `RaClient::FetchRankings` | Test ROM in hardcore: start, tracker, submit, scoreboard (rank of total), rankings |
| Offline unlocks are stored securely and synced | Unlocks earned while the server cannot be reached go into a queue on disk (written and synced before rc_client is told; each record chained to the one before by an HMAC keyed with a device secret; files 0600 in a folder other apps cannot read), sent when the server answers again with the time since the unlock | RaOffline (`Append`, `Pending`, `Settle`), `Impl::HandleRc`, `Impl::RunSync` | Fake server: queued offline, sent later with seconds_since_unlock, refusals kept with the server's reason, an achievement whose logic changed held back |
| Hit counts in save states (recommended) | A "GORA" section in every save state with `rc_client_serialize_progress_sized`; restored on load, or the progress reset when a state has none | main.cpp `PutRaSection`, `FindRaSection`; `RaClient::SaveProgress`, `RaClient::LoadProgress` | Test ROM: a hit count carried across a save and its load |
| RAIntegration (Windows) | Not applicable: melonds-nano runs on Android | | |
| Save files in standard formats (recommended) | melonDS's raw save memory (.sav), the same format as melonDS and other DS emulators | src/NDSCart | |

### B. Hardcore rules

| Requirement | How melonds-nano meets it | Where | Checked |
| --- | --- | --- | --- |
| Cheats disabled in hardcore | The Action Replay engine is emptied at launch, when the cheats change and at every restart while hardcore holds; the Cheats page says cheats are off | main.cpp (`ra.HardcoreGates()` around `cheats.Apply`, `restartGame`); IngameMenu | Log line "ra: hardcore, the cheats are off" |
| Rewind disabled | melonds-nano has no rewind | | |
| Slowdown and frame advance disabled | melonds-nano has neither. Fast forward (allowed) runs at 110 % to 1000 % or uncapped, never below full speed | main.cpp `ffLimitNow` | |
| Loading save states blocked in hardcore | Every load path checks the hardcore gates: the menu's Load state (only after the player chooses to switch to softcore), the slot hook (does nothing in hardcore), the resume slot and `--load-state` at launch (the session drops to softcore first); the autosave of "Auto load state on launch" is not loaded in hardcore at all: the start is fresh, stays hardcore, and the game start card says so (`AutoResume::Decide`) | main.cpp `loadSlot`, `takeHooks`, the launch block; `RaClient::HardcoreGates`, `RaClient::SwitchToSoftcore` | Test ROM in hardcore: the Load state row refused, the load_state hook ignored; after the softcore switch the same load works |
| Rich presence and leaderboards cannot be disabled | There is no setting for either; only the leaderboard tracker popup can be hidden | RaClient.h (settings) | |
| A resumed session drops to softcore | The resume slot ("Restart game to apply") and a state given at launch make the session softcore before the state loads; the game start card says why ("The game resumed where it was left", "A saved state was loaded at launch") | main.cpp launch block; `RaClient::SwitchToSoftcore`, `StartArgs::StateLoadedAtLaunch`; `Event::Reason` | Test ROM: a session launch with the resume slot and a `--load-state` launch, both softcore with their reason |
| Softcore to hardcore needs a game reset; hardcore to softcore allowed mid-session | Turning hardcore on asks for confirmation and restarts the game in-process (`nds->Reset()` and `rc_client_reset`); turning it off is live | `RaClient::SetHardcore`, `RaClient::GameRestarted`; main.cpp `restartGame` | Test ROM: hardcore on restarts the game, unlocks then go out as hardcore; off is immediate |
| Save states may be created in hardcore | Saving stays allowed | main.cpp `saveSlot` | Test ROM: a save in hardcore |
| No memory editors, debuggers, scripting, TAS tools or recorded input playback | None of them exists. The GDB stub is compiled out (`-DENABLE_GDBSTUB=OFF` in build-core.sh). rcheevos is built without Lua. There is no input recording or playback. The test hooks that could show or change achievement state do nothing in hardcore, and a session started with a developer switch that changes the emulation's timing or reads its memory out runs softcore | build-core.sh; RaClient.cpp (`PollHooks`, `kDeveloperSwitches`); main.cpp `takeHooks` | Test ROM in hardcore: each gated hook logs that it did nothing |

The developer switches are environment variables for shell runs only; the service that
launches games sets none. The ones that force softcore are listed in RaClient.cpp
(`kDeveloperSwitchFamilies`, `kDeveloperSwitches`): the coarse timing mode, event batching
other than what ships, the display capture switches (a capture's picture lands in video
memory the game can read), the JIT's test modes, the per-frame memory hash and the
scripted menu test. Every other MELONDS_* switch changes only the frame pacing, the
threads' scheduling, how the renderer draws the screens, the sound output or the logs.

### C. Identity and integrity of the client

| Requirement | How melonds-nano meets it |
| --- | --- |
| Unique, stable user agent in the format `Name/1.2.3 (OS 10.0) core/0.5.0` | See [User agent](#user-agent) |
| Numeric, incrementing version | `MELONDS_NANO_VERSION`, checked by the build, raised for every release |
| Disclose a user agent used before or inherited from a fork | None: melonds-nano never sent another user agent |

### D. Eligibility

melonds-nano carries upstream melonDS in its repository, with GammaOS's changes on top
(see [README.md](README.md)), the same approach WatermelonDS takes. melonDS has been
publicly available since 2017, so melonds-nano meets the six months of public
availability through its parent.

### E. Defaults and UX

| Requirement | How melonds-nano meets it | Where |
| --- | --- | --- |
| Hardcore on by default (recommended); otherwise one press away and clearly marked | Follows RetroAchievements' own verdict on this client (see [Hardcore default](#hardcore-default-and-retroachievements-verdict-on-this-client)): softcore until the server validates the user agent, then hardcore by default; the login card and the Achievements page offer hardcore in one press | `RaClient::Start`, `Impl::NoteVerdict` |
| The active mode is visible at game start | The game start card shows the mode (Hardcore, Softcore, Offline softcore) and, when hardcore is the setting but the session is not hardcore, why | `Impl::OnLoad` (`Event::GameStart`, `Event::Reason`); RaUi |

### F. Transparency and legality

| Requirement | How melonds-nano meets it |
| --- | --- |
| Monetization | None: melonds-nano is free, with no paid features |
| Public list of shipped open-source components, licences and upstream links | [README.md](README.md), "Third-party components in the executable" |
| GPL and other licence obligations | melonds-nano is GPL 3.0 or later like melonDS; its full source, the build script included, is public; rcheevos' MIT licence text is installed with the executable in the GammaOS image |
| Privacy policy: easy to find, retention, server locations, GDPR | [PRIVACY.md](PRIVACY.md) |

### G. Auto-fail criteria

| Criterion | melonds-nano |
| --- | --- |
| Loading save states in hardcore | Every load path is gated (B) |
| Rewind, slow motion or frame advance in hardcore | None exists; fast forward never runs below full speed |
| Gameplay-altering cheats in hardcore | The cheat engine is emptied while hardcore holds |
| Switching to hardcore without a game reset | Only through the in-process restart |
| A non-unique user agent | GammaOS-MelonDSNano is melonds-nano's alone |
| Undisclosed use of another emulator's user agent | Never used one |
| Non-commercial cores with commercialization | No commercialization, no non-commercial cores |
| A privacy policy with placeholders or contradictions | [PRIVACY.md](PRIVACY.md) describes exactly what the code does (see Privacy below) |

### rc_client integration guide

| What the guide asks | melonds-nano | Where |
| --- | --- | --- |
| Hardcore on by default | Once RetroAchievements validates the client, read from the server (until then softcore, as the compliance page allows) | `RaClient::Start`, `Impl::NoteVerdict` |
| User agent `<product>/<version> (<system>) <extensions>` with `rc_client_get_user_agent_clause` | Yes | `RaClient::Start` |
| Call the server callback whatever the outcome; transport errors as retryable | Yes | `Impl::HandleRc` |
| `rc_client_do_frame` for every frame, fast forward frames included | Yes, after both `RunFrame` call sites, never skipped or batched | main.cpp, `RaClient::DoFrame` |
| `rc_client_idle` at least once a second while paused | Yes, on the helper thread (in softcore: the menu, a slot; any mode: the device asleep) | `Impl::HelperMain`, `RaClient::SetPaused` |
| `rc_client_can_pause` before every pause in hardcore | Not needed: melonds-nano never pauses a hardcore game. The in-game menu opens over the running game, which keeps getting `rc_client_do_frame` every frame (see [Pausing](#pausing)) | main.cpp `menuLoop` |
| Paused screen obscured (at least 70 % opaque, suggested) | A hardcore game is never paused, so no paused screen exists in hardcore; in softcore the menu draws over the frozen game | main.cpp `menuLoop`, IngameMenu |
| `rc_client_reset` when the emulator resets; reset on `RC_CLIENT_EVENT_RESET` | Yes | `RaClient::GameRestarted`, `Impl::OnEvent`, main.cpp `restartGame` |
| Runtime state in save states; deserialize with no data when a state has none | Yes | main.cpp `PutRaSection`, `RaClient::LoadProgress` |
| Tell the player when achievements become active | The game start card | `Event::GameStart` |
| Report server errors | One card per distinct error | `Event::ServerError` |
| Mastery with the player's name and play time, "Mastered" or "Completed" | Yes | `Event::Mastery` (`User`, `PlaySeconds`, `Text`) |
| One progress indicator at a time; one challenge indicator per achievement | Yes | RaUi |
| A game without achievements: hardcore off while loaded, back on afterwards | Hardcore is turned off for that game only; the setting is untouched, so the next game starts in hardcore | `Impl::OnLoad` |

## melonds-nano's hardcore restrictions

Everything hardcore restricts, from the two pages above and RetroAchievements'
[achievement hunting rules](https://docs.retroachievements.org/guidelines/users/global-leaderboard-and-achievement-hunting-rules.html),
with where melonds-nano enforces it and how that was tested. "The gates" are
`RaClient::HardcoreGates()`: hardcore now, or on its way (logged in with hardcore chosen,
the set still loading).

| # | Restriction | Enforced in | Test |
| --- | --- | --- | --- |
| 1 | No save state loading from any source; saving allowed; a resumed session is softcore with the reason shown | main.cpp `loadSlot` (refuses while the gates hold), `takeHooks` (load_state does nothing), the launch block (resume slot and `--load-state`: `RaClient::SwitchToSoftcore` / `StartArgs` before the load); the menu's load in hardcore only after "switch to softcore"; the slot previews read pictures only, never states | Test ROM in hardcore: Load state row refused, load_state hook ignored, a save made; `--session` launch with the resume slot and a `--load-state` launch softcore with their reasons; after the softcore switch the load works |
| 2 | No rewind | melonds-nano has none | |
| 3 | No slow motion | Nothing runs below full speed: fast forward 110 % to 1000 % or uncapped (`ffLimitNow`); `--free-run`, `--validation` and `MELONDS_NANO_UNCAPPED` make the session softcore | Developer option runs: softcore with the option named |
| 4 | No frame advance or frame step | melonds-nano has none. `MELONDS_NANO_STEP` is a pacing rule (a frame starts earlier behind a long one), not a step | |
| 5 | No gameplay-altering cheats | The Action Replay engine emptied at launch, on every cheat change and at every restart while the gates hold (main.cpp); the Cheats page closed and refusing (menu) | Log "ra: hardcore, the cheats are off" |
| 6 | No memory viewer or editor, debugger, scripting, TAS, input playback or injection; no test hook that writes memory or drives gameplay input | No such feature exists; the GDB stub is compiled out (`-DENABLE_GDBSTUB=OFF`, build-core.sh); rcheevos without Lua (`RC_DISABLE_LUA`); no input recording or playback; no hook writes memory or sends game input (the menu hooks drive the menu only); the RA test hooks that show or change achievement state do nothing in hardcore (`PollHooks`); developer switches that change timing or read memory out make the session softcore (`kDeveloperSwitchFamilies`, `kDeveloperSwitches`) | Test ROM in hardcore: ra_test_unlock, _indicator, _hardcore, _rank and load_state log that they did nothing |
| 7 | Softcore to hardcore only with a full game reset; hardcore to softcore at any time | `RaClient::SetHardcore` (NeedsRestart), main.cpp `restartGame`, `RaClient::GameRestarted` (`rc_client_reset`); off is live | Test ROM: hardcore on restarts the game, unlocks go out as hardcore; off at once |
| 8 | Rich presence and leaderboards cannot be disabled | No setting for either; only popups and the tracker can be hidden | |
| 9 | Pausing: stricter than `rc_client_can_pause`, the in-game menu never pauses a hardcore game; it runs on behind the menu with `rc_client_do_frame` every frame, its sound playing, no input reaching it, fast forward suspended until the menu closes | main.cpp `menuLoop` (follows `RaClient::HardcoreGates()` at every menu frame), `runPause` | See [Pausing](#pausing) |
| 10 | Every reset calls `rc_client_reset` | `restartGame` (Restart game, the hardcore restart) calls `RaClient::GameRestarted`; "Restart game to apply" starts a new process, whose rc_client starts from nothing | Test ROM: the hardcore restart |
| 11 | Fast forward is the one allowed speed change | As 3 | |
| 12 | Options that change the game's behaviour, timing or difficulty forced to accurate or refused | See the audit below | |
| 13 | Unique user agent with a numeric, incrementing version; unofficial achievements off; encore off | See [User agent](#user-agent); rc_client's defaults (unofficial and encore off) are never changed | Every run logs the user agent |
| 14 | Do not modify the game's files or memory by any means (achievement hunting rules) | No tool for either; a modified ROM has another hash and its set does not load unless RetroAchievements lists that hash | |
| 15 | Turbo is allowed (achievement hunting rules) | melonds-nano has no turbo of its own; a controller's turbo works as on the console | |

### Pausing

melonds-nano never pauses a hardcore game for its menu. While the gates hold, opening the
in-game menu (Back, Mode, Home, or the test hook) does not stop the game: it keeps running
at full speed behind the drawer, one emulated frame per refresh of the panels, with
`rc_client_do_frame` after each frame exactly as in play and its sound playing. The menu
takes every button and both touch screens; the game sees nothing held and no touch from
the frame the menu opens (to the game, the player let go), and keys still held when it
closes reach the game only once they are released. Fast forward is suspended while the
menu is open and comes back on its own afterwards if it was on. The menu is drawn over
the live picture with its normal look (no darkening: nothing is paused). Because nothing
pauses, `rc_client_can_pause` and the "at least 70 % obscured" paused screen are not
needed; melonds-nano does not call `rc_client_idle` for the menu in hardcore.

The menu's actions keep the rules while the game runs: a state is saved between two
frames; loading one first asks to switch to softcore, and from that moment the menu
pauses the game as in softcore (softcore allows it); turning hardcore off does the same;
Restart restarts the running game at once with `rc_client_reset`; cheats stay off. A
session that turns hardcore while the menu is open (a login with hardcore chosen) runs on
behind it from then on; turning hardcore on from softcore restarts the game after the
menu closes, as before.

In softcore and without RetroAchievements the menu pauses the game and its sound, and
`rc_client_idle` runs once a second meanwhile.

The device's sleep (the power key or the lid) suspends the whole device. RetroAchievements'
pages say nothing about it (checked: the compliance page and the rc_client guide; the
guide's pause rules are about the emulator pausing the game). melonds-nano treats it as a
pause in every mode: no frame runs, so no `rc_client_do_frame`, `rc_client_idle` on the
helper thread while the device is awake, the panels off; the game goes on after the wake.

### Options audit

Every setting of the in-game menu, every key of a per-game override (the same keys) and
every switch:

| Option | Effect on the game | In hardcore |
| --- | --- | --- |
| 3D resolution, Swap screens, Shader, FPS counter, Menu colour, GPU driver | How the picture is drawn and shown | Unchanged: video only |
| Volume, Audio latency | The sound output and its buffer | Unchanged: audio only |
| Nintendo layout, Stick as d-pad, Touch rotation, Back hold time | How the device's controls map to the DS's | Unchanged: input mapping |
| Fast Forward Speed | 110 % to 1000 % or uncapped, never slower | Allowed: fast forward is |
| Performance mode | The device's CPU and GPU clocks; the emulated console and its timing are the same | Unchanged: it does not change what the game computes (a device too slow for a game shows it as lost frames, as any emulator on that device would) |
| Firmware nickname, language, birthday, colour | The DS's own user settings, which a DS owner sets in its system menu | Unchanged: the console allows them |
| Use system time (the DS clock) | The DS clock starts at the device's time, or at the clock it always started with | Unchanged: RetroAchievements' documents set no rule on the DS clock (checked: the compliance page, the rc_client guide, the achievement hunting rules) |
| Cheats | Action Replay codes | Off (5) |
| Save state slots | Saving and loading | Saving allowed, loading refused (1) |
| Auto load state on launch | The game goes on from its autosave (written at every exit) when it starts | Not loaded: a hardcore start is fresh and stays hardcore; the exit still writes the autosave (1) |
| MELONDS_* switches that change timing, capture routes or read memory out (`kDeveloperSwitchFamilies`, `kDeveloperSwitches`), `MELONDS_NANO_UNCAPPED`, `--free-run`, `--validation` | Developer runs from a shell | The session is softcore |
| Every other MELONDS_* switch and command-line option | Pacing, thread scheduling, renderer work, sound output, logs, the run's length | Unchanged |

## Privacy

The privacy policy is [PRIVACY.md](PRIVACY.md). In the code:

- The login token is the only credential on the device (ra/token, mode 0600). The cached
  login answer has the token replaced by a marker; an answer cached by an earlier test
  build with the token in it gets the marker at the first start (`RaOffline::Init`). The
  password exists only in memory, for the one login request, and goes to curl through a
  pipe, never on a command line or to a file (`RaOffline::Store`, `RaTransport::RunCurl`).
- Log out removes the token and the cached login answer, and checks that no other file
  under the private root holds the token; log out and delete all data removes every file
  of that account (`RaOffline::Logout`).
- Every request is HTTPS only, redirects included, with the server's certificate checked
  against the system's certificate store (`RaTransport::Exchange`, `RaTransport::FetchFiles`).
- The log never contains the password, the token or the body of a request
  (`RaClient.cpp`, `RaTransport.cpp`, `RaOffline.cpp`: every message names the request, the
  user, the game or the achievement only).

## Validation

Checked on an Anbernic RG DS Plus (1024x768 panels) and an RG DS (640x480), with a GammaOS
test ROM against a local fake server (ratest, `MELONDS_NANO_RA_FAKE=1`) and with a
RetroAchievements test account against retroachievements.org.

- **Exactness:** with a real achievement set evaluated every frame, the console's memory,
  video memory, registers and save memory are identical, frame by frame, to a run with
  RetroAchievements off (600 frames of Pokemon White 2, both devices).
- **Frames:** the test ROM's one-frame pulse and its delta edge unlock on exactly the frame
  they happen, also at 225 % uncapped fast forward; hit counts, measured progress and
  challenge indicators behave as the set defines them.
- **Verdict:** the real server's answers carry the warning entry and the "Warning" text for
  this client today (not validated, softcore by default). Against the fake server with and
  without the entry, with no rebuild: a new login is softcore while the client is not
  validated; a validated answer turns the verdict, and the next start is hardcore by
  default; when the entry comes back, that default hardcore session drops to softcore and
  says why; a player's own choice stays in both directions; an offline start shows the
  cached verdict; the warning entry, when rc_client fires it in hardcore, shows no card.
- **Hardcore:** turning hardcore on restarts the game;
  state loads, the slot hook and the test hooks do nothing in hardcore; a resumed session
  and a state given at launch run softcore and say why; with the menu open the game keeps
  running behind it: test ROM in hardcore, both devices, `rc_client_do_frame` on every frame
  (60 a second) with the menu open, an unlock earned meanwhile sent as a hardcore unlock, the
  sound fed with no underrun, a save made from the menu; "Switch to softcore and load" stopped
  the game on that frame before the state loaded; `rc_client_idle` runs while paused in
  softcore.
- **Offline:** a game played once online starts offline from the cache in softcore; its
  unlocks are queued and sent later with the time since the unlock; refusals keep the
  server's reason.
- **Real server:** login, the game's set (Sonic Rush), badges and pictures, an offline
  start with the network unavailable and with an unreachable host, the token kept in
  one file only (a login answer an earlier build had cached with the token got the marker
  at the first start); an unlock earned by play; the offline queue's replay, with an unlock the account already had put
  back into the queue (no new credit possible): the signed request with its
  seconds_since_unlock reached the server, which answered that the account already has
  it, and the record was settled and removed.
- **Cost:** `rc_client_do_frame` takes about 0.1 to 0.5 ms a frame depending on the set
  (Pokemon White 2, 228 achievements: about 0.5 ms), after the frame has been handed to the
  display, so input latency does not change; frame rate and lost frames were level with
  RetroAchievements off in the scenes measured.
