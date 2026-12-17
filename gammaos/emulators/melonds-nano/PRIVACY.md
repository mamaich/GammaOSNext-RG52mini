# melonds-nano privacy policy

Effective 4 December 2026. Changes to this policy are made in this file, and its history
in the repository shows every earlier version.

melonds-nano is the Nintendo DS emulator of GammaOS. This policy covers what melonds-nano
does with your data. GammaOS itself has no accounts, no analytics and no servers, and the
same is true of melonds-nano.

## In short

- melonds-nano collects no telemetry, no analytics, no crash reports and no advertising
  identifiers, and it has no server of its own. Nothing about you or your games is sent
  to GammaOS.
- The only connection melonds-nano makes to the internet is to RetroAchievements, and only
  when you log in to RetroAchievements in its menu. If you never log in, melonds-nano makes
  no connection to the internet at all.
- Netplay (local wireless play with other consoles) stays on your own Wi-Fi network (or a
  network one console opens for it), and only runs while a game uses its wireless play or
  you host or join a session from the Netplay page of its menu. Nothing of it goes to the
  internet or to GammaOS.
- When no game uses its wireless play and no session is open, the DS wireless features of
  games are not connected to any network.
- Your RetroAchievements password is never stored. melonds-nano keeps a login token on
  your device instead, and you can delete it and everything else at any time from the
  menu.

## RetroAchievements

RetroAchievements is a free service, run by RetroAchievements.org, that adds
achievements and leaderboards to classic games. It is optional and off until you log in
from Achievements in melonds-nano's in-game menu. Its own terms and privacy policy apply
to the data it receives: https://retroachievements.org/terms

### What is sent, and to whom

melonds-nano talks to two hosts, both run by RetroAchievements:

- retroachievements.org, for the login and the game session;
- media.retroachievements.org, for the badge pictures and your profile picture.

Every request uses HTTPS with the server's certificate checked. Requests that carry your
password or token are sent in the body of an HTTPS POST, never in a web address.

| When | What is sent |
| --- | --- |
| Logging in | Your RetroAchievements username and password, once. |
| Every later request | Your username and the login token the server gave you. |
| Starting a game | A fingerprint (hash) of the game file, worked out on your device, so the server can tell which game it is. The game itself is never uploaded. |
| While you play | That a session started and is still running, with a short rich presence line that the game's achievement set describes (for example the level you are in). |
| When you earn something | The achievement or leaderboard, the mode (softcore or hardcore), your score for a leaderboard, and for an unlock earned offline, how long ago it happened. |
| With every request | The emulator's name and version, the Android version and the rcheevos library version (the user agent). |

melonds-nano downloads the game's achievement set, your profile summary (name, points,
picture), leaderboard rankings you open, and badge pictures.

### What is kept on your device

Everything below lives in GammaOS's system data folder, /data/system/melonds-nano/ra/,
which other apps cannot read:

- **token**: your username and login token, readable only by the system (file mode
  0600). Your password is held in memory only for the login request and is never written
  anywhere.
- **cache/**: the server's answers for the games you played (achievement sets, sessions,
  profile summary), so the games keep their achievements when there is no connection.
- **queue/**: unlocks earned while offline, waiting to be sent. Each record holds:
  - your username;
  - the game fingerprint and the game and achievement ids;
  - the achievement's title and a digest of its logic, so a changed achievement is not
    sent;
  - when it happened, by the clock and by the device's boot counter;
  - a check value that detects damage to the file.

  Entries leave the queue when the server accepts them. When the server refuses one, the
  refusal and its reason stay so the menu can show it. A queue file found damaged is set
  aside, not deleted, so its unlocks are not lost; it stays until you delete all data.
- **approval**: whether RetroAchievements has approved melonds-nano for hardcore, as its
  server last said, with the server's message and the time it was seen.
- **badges/**: the pictures, so the menu does not download them again.

Settings such as achievements on or off, hardcore and the popups are stored as GammaOS
system properties (persist.gammaos.melonds_nano_ra.*). They hold no personal data.

The device log may contain your RetroAchievements username, your points and leaderboard
ranks, the names of games and achievements, game fingerprints and the server's messages.
It never contains your password or your token.

## Netplay (local wireless play)

Netplay carries the local wireless play of DS games between consoles that are on the same
Wi-Fi network. It runs in two ways:

- From the game's own menus (on by default, the Netplay page's From the Game's Menu row
  turns it off): only while the game has its wireless play switched on (its create or join
  screens and the play that follows), your console tells the other consoles on your own
  network that it is playing this game, so consoles whose games play together find each other.
  That message holds the game's four-letter code from its cartridge, a random number made
  for this run of the game, your console's session name, its player number in the game, how
  many consoles it is linked to, whether the game hosts a group or looks for one just then,
  and the game's group ids (up to four numbers the game itself puts in its wireless frames,
  the same for the versions of a game that play together, such as Pokemon Black 2 and White 2),
  and is sent about once a second (and for ten seconds after the game switches its wireless
  off, as games do between screens). If your console hears no other console of the game for a
  while, it also sends that message to the other addresses of your own network one by one, a
  few each second and less and less often over time (the switch
  `persist.gammaos.melonds_nano.net_sweep=0` turns that off). While your game hosts a group, its
  wireless announcements (the beacons a DS sends, which hold what the game puts in them, such as
  the host's name in the game) also go, directly, to consoles on your network whose game looks
  for a group, as a DS's beacons reach every DS in range; and while your game looks for a group,
  your console takes such announcements in. With no router, or when another console has no
  network of its own, the consoles meet on a Wi-Fi Direct group of one of them as with Host
  Without a Router below (a console on its router stays on it). While your console has such a
  group up beside its router, the message above also carries the group's network name (made from
  the end of the console's serial number, as the group's name on the air is) and its channel, so
  the consoles linked with it over your router can join that group when the way through the
  router is too slow for the game (two access points of a mesh); such a console then leaves your
  router for the rest of the game's wireless play and goes back to it afterwards.
- From the Netplay page, when you choose Host a Session or Join a Session.

Either way it ends when the game's wireless play stops, or you leave the session or the
game.

When two consoles meet through the Netplay page, each also tells the other, directly over your
network, what a two-player session needs to know: the melonds-nano version, the game's four-letter
code and a fingerprint (hash) of the game file, a fingerprint of the DS BIOS files, whether it can
run two DSes, its session name, and whether it has the other's game. When the session starts as
a two-player session (each console runs both players' DSes), each console sends the other its
player's DS firmware settings (the nickname, birthday, favourite colour, language and the
console's wireless address made from its serial number; never a firmware file of your own DS) and
its save of the game, so both consoles start the same two DSes; the host also sends its clock.
Then only each player's buttons, touch, lid and how loud the microphone is (a level, never the
sound itself) go to the other console, once a frame, with a small check value of both DSes. In
games that copy their own pictures back as part of the game (a display capture), each console
also sends the other those copied pictures of the DS it shows, so the other console need not draw
them again; they are pictures of the game, nothing else. When
the two consoles go out of step, the host sends the state of both DSes (as a save state would hold
them) so both go on from it. The other console keeps none of it when the session ends: your save
is only ever written by your own console. Game files are never sent.

- While you host, your console announces the session to the devices on your own network
  so the other console can find it: the announcement holds your console's session name
  (its model and the last four characters of its serial number) and how many players are
  in the session.
- While you look for a session, your console listens for such announcements on your own
  network.
- In a session, the consoles exchange the wireless data of the game being played, and
  each sees the others' session names and network addresses.

With Host Without a Router the host console opens a Wi-Fi Direct group of its own for the
session (or a Wi-Fi hotspot where a group cannot form), named after "GammaOS-" and the last
four characters of its serial number, and the other consoles join it for as long as the
session lasts. All go back to how they were when the session ends: the host's network stops
and the other consoles forget it.

None of this leaves your network, nothing is stored after the session, and no server is
involved.

## How long data is kept, and how to delete it

- On your device, the data above stays until you remove it:
  - **Log out** (Achievements, then your account row) removes your token and the stored
    login answer. The achievement sets, badges and any unlocks still waiting are kept, and
    the waiting unlocks are sent the next time you log in with the same account.
  - **Log out and delete all data** removes everything melonds-nano keeps for that
    account, unlocks still waiting included. The menu tells you how many are waiting
    before you confirm.
  - A factory reset of the device removes all of it as well.
- Data that has reached RetroAchievements is kept and handled by RetroAchievements under
  its own terms. To view or delete your account and its data there, use your account
  settings on retroachievements.org or contact RetroAchievements.

## Server locations

melonds-nano and GammaOS operate no servers. The only servers melonds-nano contacts
belong to RetroAchievements, which decides where they are located.

## Your rights (GDPR and similar laws)

Neither melonds-nano nor GammaOS collects, receives or keeps personal data, so there is
nothing held by us to export, correct or delete. The data on your device is under your
control as described above. For data held by RetroAchievements, make your request to
RetroAchievements.

## Contact

Questions about this policy go to the issue tracker of this repository.
