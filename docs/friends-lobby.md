# The friends list: the lobby's part and the game's client

The lobby keeps accounts, friends and who is online; the game has a connection to it and a panel in its menu. The live lobby
has none of it yet. Code: `lobby/src/friends.js` (its messages are listed at the top), `lobby/src/discord.js`,
`lobby/src/names.js`, `src/net/friends.*`, `src/net/browser_back.*`, `src/ui/friends_panel.*`, `tools/friendstool.cpp`.

A Durable Object of its own, `Friends`, beside the rooms' `Lobby`: its own database, connections (`/v1/friends`) and daily
limit. A fault or a full day there never stops anyone hosting or joining. Games themselves never touch it.

## What it keeps

Accounts (name, a picture's number, country unless hidden, friend code, three switches, last seen), a hash of each device's
key, a hash of the recovery code and of a linked Discord account's number, friends and nicknames, requests, blocks, reports, and counts for the limits (by account, or
by a hash of the address). Never: email, the keys or codes themselves, addresses. Who is online is not stored, only when an
account was last seen. Deleting an account removes every row that names it (Cloudflare can still restore the database as it
was up to 30 days before).

## Rules

- A device makes a random key and is logged in by it. Another device: the recovery code (16 characters, told once). Ten wrong
  ones from an address: a wait; no limit for everyone together, which one person could use up to keep all others out.
- Friend code: 8 characters. A request ends after 30 days; at most 20 waiting, 200 friends.
- A decline or a block is never told: the request stays among the sender's. Sent again after a decline, it shows the other
  nothing until the 30 days from the decline are over; after a block, nothing for as long as the block lasts. A player who
  blocked someone is still found by their code. Unblocked, their requests are seen again.
- Two who asked each other are friends at once.
- Hidden ("Show me as online" off): offline for friends, last seen when it was hidden, and no message at all for what the
  player does after.
- Several devices: online once; the game started last is shown; a change goes to every device at once.
- A device not heard from for 90 s is gone (it sends "ping" every 30 s, which Cloudflare doesn't charge).

## The button in the game

Display > Friends button in game (settings.ini `show_friends`, off at first) keeps the button on screen with the menu
closed: fainter, under the enemy's panel and over a network game's seats, clear of what the game draws, the widescreen HUD
too. A click or tap opens the list alone, the menu's page hidden (`Menu::open_friends`); the pointer shows while the mouse
moves. The Friends list hotkey (Controls; F3, no pad button at first; F is player 2's kick) is the menu's key for it too, and does the same with the button
off, and closes it again. A game alone waits meanwhile, as with the menu. An action that opens a room shows the menu's page
for it. The menu's smooth edges are drawn over the game while the button is there (as for a network game's seat list; 0.12 ms a
frame at 2560x1440 on a GTX 1080), and nothing in the game's
state or the network's messages.

## Joining, watching and inviting

- Each game tells the lobby the internet room it is in: its code, players, seats, whether it has started. Friends are told
  all but the code. The lobby gives the code to one friend at the moment they press Join or Watch, or say yes to an invite,
  and only if they may. Nothing of it is stored.
- **Join:** a free seat; an Arcade link's room only before it starts. **Watch:** a network game that has started. Both only
  with that player's "Friends can join my game" on and the player not hidden. A private room too: the switch decides.
- **Invite:** into the room the game is in, whatever the switch says. With no room, a private one is opened first. A room on
  one network only has no code: no invites, no way in; friends see "In a LAN room". An Arcade link's room opened this way has 2 seats (all must be taken to start).
- An invite lasts 2 minutes, or until its room or connection is left, it is taken back, the friendship ends, or the invited player comes into that room another way. It goes to the
  device being played on, else to all. One declined looks to its sender as one not answered.
- At most 8 waiting, 60 an hour, 6 to the same friend in 15 minutes.
- A friend's distance is estimated as a listed game's (`lobby/src/distance.js`), and not told if they hide their country.
- Show my country off hides the flag in rooms and game lists too: the game's hello says `hide_country`
  (`LobbyClient::hide_country`, kept in settings.ini for before the friends list is connected), and the lobby then tells
  nobody. From the next room on; a listed game keeps its estimated time.
- The friends part only hands over a code. Joining itself goes through the rooms' part exactly as Join by code does, so a
  game on another version, full or closed is refused there, with the same words.
- A game back after a cut tells its `run` (random, made at its start) at the login: the lobby ends that same run's older
  connection at once, with its room and invites, instead of after 90 s of silence. Another window with the same key is
  another run, and stays.
- In a room of any kind no other can be joined: the round buttons only invite.

## Logging in with Discord

A way into an account from another device, beside the recovery code. No password, no secret in the game, and nothing of Discord's
kept but a hash of the account's number (scope `identify`; name and picture come with it and are dropped).

1. The game opens a web page address on its own computer only (`net::BrowserBack`: 127.0.0.1, any free port, a random path) and
   tells the lobby (`discord {port, path}`). The lobby answers with Discord's page, and the game opens it in the browser. The game
   opens no address but Discord's.
2. Discord sends the browser to the lobby (`/v1/friends/discord`). The lobby reads the number with the code Discord gave (PKCE:
   the code is no use to anyone else), gives the token up at once, and sends the browser on to the game's own address with a ticket.
3. The game sends the ticket. Logged in: that Discord is linked, in place of any before; one that is another account's is
   refused. Not logged in: this device is let into its account, or, if it is nobody's, an account can be made with it.

- **A ticket works once, within 2 minutes, only over the connection that asked.** So a login link sent to someone else
  logs nobody in (the ticket goes to the computer the browser is on), and a ticket pushed at a game from a web page does nothing.
- 10 minutes for the player at Discord's page; asked again, the page before is over. 30 tries a day for an account or an address.
- An attempt is a note at the connection: nothing in the database, gone with the connection.
- Not on the iPad yet: a game asleep behind Safari can't be come back to this way.
- The privacy page is `PRIVACY.md` on GitHub (main); the lobby's `/privacy`, which the login page opens, goes there. Keep it true.

**The application**, made once by the owner on their own Discord account; until its number is in `lobby/wrangler.jsonc`
(`DISCORD_APP`), the game says "Discord login is not on yet":

1. discord.com/developers/applications, New Application, a name (players see it on Discord's page).
2. OAuth2: under Redirects add `https://spikeout-lobby.spikeout-lobby.workers.dev/v1/friends/discord`; Public Client on.
3. General Information: an icon if wanted. The Privacy Policy URL:
   `https://github.com/tastyrepublic/spikeout-recomp/blob/main/PRIVACY.md` (the lobby's own address was refused, "not allowed", 2026-12-25).
4. The Application ID (public) into `DISCORD_APP`. No secret is needed. (If one is ever wanted: `npx wrangler secret put
   DISCORD_SECRET`, typed by the owner.)

## Names

12 wide (a Chinese or Japanese letter counts two), capitals, only the letters of the game's letter pages. The filter is a
short list, seen through dots, repeated letters, numbers for letters, wide letters and katakana. Rooms use the filter too, but
only for games that can tell their player why (`names: true` in `hello`; the owner's choice, 2026-12-25): a refused Player
name is shown to others as PLAYER, and `welcome` says `name_ok: false`. Older games keep their names as they are; players
of different versions can't share a room, so those names go away as people update.

## Cost (measured here, 2026-12-25)

One start of the game with 20 friends and four stages played: 1.25 requests, 159 rows read, 5 rows written (2 of those 5
counted ahead, for safety). The friends' own daily limit (40,000 requests, 2,000,000 read, 50,000 written) is reached at
about 10,000 starts a day; Cloudflare's free plan gives the whole lobby 100,000, 5,000,000 and 100,000. While anyone is
connected there is also one look a minute for devices gone: at most 1,440 requests and 1,440 writes a day. Past the limit
everyone is told until when (midnight UTC) and the rooms go on.

A connection must be closed on the lobby's side too when a player leaves: without it, waking after 360 players had come and
gone took 6 s in wrangler dev, 10 ms with it.

## The game's client

`net::FriendsClient`: its own threads; the game only looks and asks, and waits for nothing. Beside the build's lobby address
(`/v1/friends`), or beside SPIKEOUT_TEST_LOBBY.

- **No account, no connection.** With one, connected from the program's start to its end.
- **The key:** `account.dat` in the data folder, written before it is used, so an account made whose answer was lost is found
  again. Never in settings.ini, the log or a problem report. Whoever has the file has the account. Logged out from elsewhere,
  it is set aside as `account.dat.old`.
- **Logged out here** (`leave`): the key goes to `account.dat.saved` (each line an account logged out on this device), and the
  connection ends, so friends see the player as offline. `back` takes it out again. Removing the account from this device
  forgets its key at the lobby instead.
- **No connection:** again after 5 to 60 s (any moment in it, so players don't all come at once), twice as long each time,
  15 minutes at most; at once when the player asks. The list stays as it was. A connection silent for 75 s is dead.
- **The day's limit, or turned off:** again when the lobby says, up to 10 minutes later.
- **What is played** (`doing`): the window looks four times a second and tells what changed: alone with the stage, in a
  room or an arcade link (waiting or started, its players and code); nothing at the title, in the demo or while watching. Told again after each connection.

`friendstool KEY_FILE` drives it by typed commands, in place of the menu.

## The panel

`ui::FriendsPanel` (`src/ui/friends_panel.*`, `assets/ui/friends.*`): a button at the top right while the menu is open (its hotkey, F3 at first, or X
on a controller) and the panel it opens beside the menu. A document of its own in the menu's RmlUi context. Not there without
the lobby client, nor in a test run without SPIKEOUT_TEST_LOBBY: the menu is then as it was.

- **One highlight**, the menu's or the panel's. Right in the menu goes to the open panel, Left goes back; pointing does both.
- **Two tabs**: the friends (requests, online, offline), and the player's own page. The pages behind them stack; Back closes one.
- **What is shown is made again** when the client's news changes it; a row that moved slides there (rows are known by whose they
  are). Between the tabs nothing moves but the line under them.
- **Switches** slide (`src/ui/switch_motion.hpp`, the menu's too).
- **Unsaved changes** (a name, picture or nickname) are asked about before their page, the panel or the menu is closed by the
  player: Save, Don't save, or Back to go on editing. B on a controller's letter page keeps what was typed, in the form.
- **A field** is typed into while it has the highlight: a click gives it, the mouse moving to another row takes it.
- **Typing**: names from the keyboard, codes from the letters shown or the keyboard; a controller picks letters; on a touch
  screen the system's keyboard types both.
- **Icons**: `assets/ui/icons.png`, drawn by `tools/make-friends-icons.mjs`, our own.

### Names in Japanese and Chinese

One rule for every name (`src/net/names.hpp`, the lobby's `src/names.js`; keep them in step): capitals, numbers, space, `- _ .`,
kana and Chinese characters, 12 places, a Japanese or Chinese letter taking two. It is used for the account's name, nicknames, and
the Player name of Network play. While logged in, the account's name is the Player name (settings.ini `account_name`, kept for a
start without a connection; the menu's row then opens the account's page); logged out, the device's own again.

- **Font:** Noto Sans CJK Medium (SIL OFL), all regions in one file, 18 MB in the program. Its letters are drawn at 82% and a little higher, to match the capitals beside them, with a little space
  between them and English letters or numbers (CMakeLists.txt corrects two of RmlUi's font files; drawn only, not in the name). Not in the repository: CMake downloads it
  into the build folder and checks its bytes (`SPIKEOUT_CJK_FONT`: a copy already here). It is RmlUi's fallback face, so only
  letters Barlow Condensed hasn't come from it. The shapes are those of this computer's region (`ui::region`).
- **Large files** are put in the program by the assembler (`cmake/embed_big.cpp.in`), not as numbers in a source.
- **Keyboard and touch:** the system's own input methods. What one is making is shown in our box (SDL's "composition" hint);
  its list of choices is the system's.
- **Controller:** letter pages in the panel: ABC, あ, ア, 中, 123 (LB / RB). 中 has four ways, X changes them, the last one is kept
  (`chinese_way`; at first Taiwan 注音, Hong Kong 速成, others 拼音). Beside Delete there, 繁體 / 简体: which
  letters are shown, those both have always (`chinese_simplified`; at first by the region). On あ, kanji for the kana just typed show by themselves.
- **The table** (`assets/names/han.txt`, 18,757 characters, `tools/han-table.mjs`) is made from Unicode's Unihan (Unicode License
  V3). 注音 comes from the pinyin and 速成 from the 倉頡 code. The order: how often it is used, the hundred commonest surnames first
  among them; for kana, Japan's own lists first. Readings only names use (陽 as はる) are often not in it.
- The Player name page without an account keeps its keys for A-Z; a keyboard may type the other letters there too.
- Names on their way between players changed, so the protocols were raised (24, arcade link 4).

### The pictures

A player's picture is a number, 0 to 34; only that goes to the lobby. The pictures are made at start from the player's own ROM
set (`src/ui/faces.*`, about 0.15 s, before the game runs), and nothing made from it is in the program or kept in a file.

- 31 are the game's own small 2D pictures (the numbered ones: tables in the program ROM, packed tiles in the banked ROM).
- The four fighters have no drawing from the front: their 3D heads and shoulders are drawn, with the textures' own colours and no
  light, as small as the enemies' faces. The code only knows where things are: the models' nodes and textures in the banked ROM
  (stored as they are), the models in VROM.
- The numbers' order is what friends' games show: only add after the last. A number a version doesn't know shows as the "?".
- A ROM set without them where the game has them: the menu's own "?" for everyone, and no pictures to choose.

A name the lobby refused in a room (`name_ok: false`): the window says "PLEASE CHOOSE ANOTHER PLAYER NAME".

## The owner's

With the ADMIN_TOKEN, under `/v1/admin/friends`: today's use; `?off=1` turns the friends off for everyone (`off=0` on again);
`/reports?after=ID`; `/name?id=ID` puts a player's name back to PLAYER.

## Tests

`npm test` in `lobby/` (all on this machine): `friends.test.js`, `friends-limit.test.js`, `names.test.js`,
`discord.test.js` (against a stand-in for Discord, `test/lib/fake-discord.js`), `friends-client.test.js` (the game's client
against this lobby, once friendstool is built), and the rooms' own. In the game's tests: `tests/test_friends.cpp` (the list as the
messages make it, the browser's way back). The window: `SPIKEOUT_TEST_DISCORD` (the stand-in's address), `SPIKEOUT_TEST_OPEN=FILE`
(pages to open go in this file, no browser).
Not tried: the real Discord (how it answers a player who says no, and giving a token up without a secret, are not in its
documentation), the real Cloudflare (nothing deployed), a real sleep of its object, thousands connected at once.
Not written: Discord on the iPad.
