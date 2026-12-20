# ViceHA

**GTA VI's game state in Home Assistant.** A ViceHook plugin that sends your wanted level, health, vehicle, the game's
clock and weather to Home Assistant over MQTT. A **GTA VI** device shows up on its own, and you decide in Home
Assistant what happens: police lights when the cops are after you, a red pulse at low health, your room dimming when
you're wasted, or anything else an automation can do.

Story mode, offline. Runs wherever ViceHook runs (VODKA, larp and its forks, VIctory, darner...).

## What you get in Home Assistant

| Entity | Value |
|---|---|
| Wanted level | 0 to 6 |
| Wanted | on / off |
| Health | % of your maximum |
| Wasted | on while you're dead |
| In vehicle, In water | on / off |
| Speed | km/h |
| Game time, Game hour | the in-game clock |
| Weather, Weather type | e.g. "Thunderstorm", and one of clear, cloudy, fog, rain, storm |
| Rain | % |
| In game | off on loading screens |
| In a fight, Explosion nearby, On fire, Knocked down, Reloading | on / off |
| Enemies fighting you, Fires nearby | how many |
| Engine health, Body health | % of the vehicle you're in |
| Vehicle in the air, Burnout, Upside down | on / off |
| Vehicle type | none, car, bike, boat or train |
| Sprinting, Jumping, Climbing, Falling, Swimming, Underwater, Parachuting, Special ability | on / off |
| Height above ground | m |
| Indoors, Cinematic camera, Screen black or switching | on / off |
| Wind, Snow | km/h, % |
| Game weekday, Game day of the month, Game month | the in-game date |
| Engine RPM, Revs, Gear * | the car's revs (Revs is % of the redline), and R, N, 1, 2... |
| Cash, Bank * | the wallet, and BuckMe checking plus Family Savings |
| Phone open, Phone notification * | on / off (the notification is known once you've opened the phone) |
| Saving * | on while the game autosaves |
| Objective * | the objective line at the bottom of the screen |
| Paused * | on while the pause menu is open (ViceHook 0.10.0 or newer) |
| Light effects (a switch) | turns every light effect off and on; also in the game's pause menu (Light effects blueprint v3) |
| On a bike, Siren on, Busted, At a red light, Car alarm, Crouching | only with `experimental=1` (less well known game functions) |

\* Needs a newer ViceHook (0.14.0 for money and the objective, 0.28.1 for RPM and gear; Setup brings 0.28.1). On an older
ViceHook these entities are left out, and ViceHook.log says which.

The device shows as unavailable while the game isn't running.

### In the pause menu

With ViceHook 0.28.1 or newer, the game's pause menu has two ViceHA rows below Settings:

- **ViceHA**: whether ViceHA is connected to Home Assistant and, if not, what to check; whether a newer ViceHA or newer
  blueprints are out; and the debug menu's key. The row itself says "ViceHA: not connected" or "ViceHA: update out"
  when something needs you.
- **Light effects: on / off**: pick it to turn every light effect off (your lights go back to how they were) or on
  again, without leaving the game. It's the same as the Light effects switch in Home Assistant, and ViceHA remembers it.

## Install

You need an **MQTT broker** that Home Assistant uses: Settings > Apps > Mosquitto broker, then the **MQTT** integration.

1. Download **[ViceHA-Setup.exe](https://github.com/dekiller82/ViceHA/releases/latest/download/ViceHA-Setup.exe)**
   and run it. Nothing to unpack: it's one file.
2. **Game:** it finds VODKA by itself; otherwise click **Find it for me** or **Browse...** and pick your emulator's
   folder. It works out the mods folder.
3. **Home Assistant:** fill in your Home Assistant's address and a user name and password, then click
   **Test connection**.
   - Best is a Home Assistant user just for this: Settings > People > Users > Add user.
   - **Add the device** puts the GTA VI device and its entities in Home Assistant right away, without the game, so you
     can set up effects before you play. (Without it, the device appears the first time the game runs, and stays.)
4. **Install:** puts `ViceHook.dll` (if you don't have one yet), `ViceHA.asi`, `ViceHA.manifest.ini` and `ViceHA.ini`
   in the mods folder.
   - A file it replaces is moved to `mods\ViceHA-backup\<time>\`, never deleted. **Uninstall** works the same way.
   - If Kerosene or another mod already put a ViceHook there, yours is kept unless you tick "replace".
5. Start the game. "ViceHA: connected to Home Assistant" appears in the corner, and Settings > Devices & services >
   MQTT now lists a **GTA VI** device.

| | |
|---|---|
| ![Game](docs/setup-1.png) | ![Home Assistant](docs/setup-2.png) |
| ![Install](docs/setup-3.png) | ![Effects](docs/setup-4.png) |

### Updates

Setup checks GitHub for a new release when it starts (it only asks GitHub's API for the latest release; nothing about
you is sent). When there is one, click **Update now**: Setup downloads the new version from the release, checks its
SHA-256 checksum, replaces itself and restarts. Then click **Update ViceHA in the game** on the **Overview** page,
which is where Setup opens once ViceHA is installed. It also shows what's installed and has the blueprint links.

ViceHA itself tells you about new versions too: once per game start it asks GitHub for the newest version number (nothing
is downloaded), then shows a note in game, shows it in the debug menu's title, and adds a **ViceHA** update entity to
Home Assistant, listed under Settings > Updates. Turn this off in Setup (More settings) or with `check_updates=0`.

Setup also puts `ViceHA.manifest.ini` beside `ViceHA.asi`. With it, ViceHook's own update check (ViceHook 0.21.0 and
newer, off until you turn it on) lists ViceHA too; ViceHA then leaves the in-game note to ViceHook, so you get one.

### Without the exe

Rather not run an installer? Download `ViceHA-<version>.zip` from
[the latest release](https://github.com/dekiller82/ViceHA/releases/latest). It has a `mods` folder ready to copy
(ViceHA, ViceHook and a `ViceHA.ini` to fill in), the blueprints, and step-by-step instructions in
[INSTALL.txt](INSTALL.md).

## Debug menu: test without playing

Press **F8** in game (change the key in Setup or `debug_key` in `ViceHA.ini`).

- **Up/Down** picks a row, **Left/Right** changes it, **Enter** toggles. On a controller: d-pad and A, B closes.
- **Test mode** sends made-up values instead of the game's. Changing any value turns it on, starting from the game's
  current values. Set 3 stars, 10 % health or Wasted and watch your lights react.
- **Copy the game's values here**, **Send the device to Home Assistant again** and **Reconnect to MQTT** help when
  something doesn't show up.
- The menu shows the MQTT connection and how many updates were sent. Home Assistant shows a **Test mode** entity while
  test values are being sent.

## Effects: the blueprints

### Light effects (all in one)

**ViceHA - Light effects** (`lights.yaml`) does every light effect in one automation. Tick the ones you want and set
their colours:

[![Add to Home Assistant](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fgithub.com%2Fdekiller82%2FViceHA%2Fblob%2Fmain%2Fblueprints%2Fautomation%2Fviceha%2Flights.yaml)

| Effect | Does |
|---|---|
| **Wasted** | Dark red when you die |
| **Police** | Red/blue flashing while wanted, faster with more stars, a green flash when you lose them |
| **On fire** * | A slow orange pulse while you burn |
| **Low health** | A slow red pulse below a health you choose |
| **Underwater** | A slow blue-green wave while you're in the water |
| **Cinematic camera** * | Keeps the colour and dims while the cinematic camera shows, in the daytime only |
| **In the air** * | Sky blue while parachuting or high above the ground |
| **Damaged car** * | Amber, then deep red, as your engine wears down |
| **Driving** | While you drive: calm blue when slow, hot red and bright at top speed |
| **Indoors** * | A room white inside buildings (you pick how warm), instead of the sky or the weather |
| **Weather** | Lightning flashes in a thunderstorm, a tint for rain and fog |
| **Time of day** | Sunrise, white daylight (you pick how cold), sunset, dim blue night, fading with the in-game clock, when nothing else shows |

When several apply, the one highest in this list shows. On top of that, three **short flashes** * can each be ticked:
a warm flash for an explosion near you, brighter lights while your car is in the air for over a second, and a blue
flash when you're busted (that one needs `experimental=1`). And **Black screens** * holds the lights still during fades
to black and character switches. **Pause menu** * fades the lights back to how they were before the game while you're
in the pause menu, and the effects carry on when you play again. When you quit the game, the lights always go back.
ViceHA's **Light effects** switch (in the pause menu, or in Home Assistant) turns all of them off and on (blueprint
version 3).

\* New in ViceHA 0.4.0, off until you tick it. Before the first effect starts, your lights are remembered
once; when no effect applies any more (or the game closes), they go back to exactly that, light by light (light groups
work). The game sensors are filled in already.

To add it:
1. Click the **Add to Home Assistant** button above, or **Add the blueprint** on Setup's Overview page. Or go to
   Settings > Automations & scenes > Blueprints > **Import blueprint** and paste the blueprint's GitHub link, or copy
   the files into `config/blueprints/automation/viceha/`.
2. Click it and **Create automation**.
3. Pick your lights, tick the effects you want, and save.

To update a blueprint later: in Home Assistant's Blueprints list, the three-dot menu next to it > **Re-import
blueprint**. Your automations keep their settings.

### Your own actions

**Your own actions on game events** (`game_events.yaml`) runs anything you pick when the game starts or closes, you're
wanted or lose the police, you're wasted or respawn, or get in or out of a vehicle.

[![Add to Home Assistant](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fgithub.com%2Fdekiller82%2FViceHA%2Fblob%2Fmain%2Fblueprints%2Fautomation%2Fviceha%2Fgame_events.yaml)

### Single effects (from 0.3)

The single-effect blueprints (`wanted_lights`, `low_health`, `wasted`, `time_of_day`, `weather`, `speed`,
`underwater`) still work. Don't use them on the same lights as Light effects, or as each other: each one remembers and
restores the lights on its own, so they can put each other's colours back.

### More ideas

Any automation can use these entities, or start from **Your own actions on game events**. Some ideas:
- Pause the TV or music when you're wanted, and play it again when you lose them.
- Turn on a fan above 200 km/h.
- Turn on a "gaming" scene when the game starts, and turn it off when it closes.
- Send a phone notification when you're wasted.

## Settings (`ViceHA.ini`)

| Key | Default | |
|---|---|---|
| `[mqtt] host`, `port`, `username`, `password` | homeassistant.local, 1883 | your broker |
| `[homeassistant] discovery_prefix` | homeassistant | only if you changed it in the MQTT integration |
| `[homeassistant] topic` | viceha | change it for a second PC on the same broker |
| `[homeassistant] device_name` | GTA VI | |
| `[game] update_ms` | 100 | how often the game is read |
| `[game] experimental` | 0 | 1 adds On a bike and Siren on |
| `[game] notifications` | 1 | 0 hides the corner messages |
| `[game] check_updates` | 1 | 0: don't ask GitHub for the newest version |
| `[game] debug_key` | F8 | F1 to F12 |

Your password is stored in plain text in this file and sent unencrypted over your home network: plain MQTT has no
encryption. Use a Home Assistant user made only for ViceHA.

## Troubleshooting

ViceHA writes its lines to `ViceHook.log` (next to `ViceHook.dll`); search it for `ViceHA:`.

| Line | Fix |
|---|---|
| `can't find host` | Use your Home Assistant's IP address instead of `homeassistant.local` |
| `can't reach ...:1883` | Is the Mosquitto broker app running? Is port 1883 open? |
| `login refused: wrong user name or password` | Check `username` and `password` |
| nothing at all | Is `ViceHook.dll` in the same folder, and does ViceHook load? (see its own log) |

## How it works

- The plugin runs on ViceHook's script fiber. It reads the game every 100 ms and publishes one JSON message to
  `viceha/state`, retained, only when something changed.
- The network code never blocks: the socket is non-blocking and gets a little work each frame. The game never waits
  on your network, even if Home Assistant is down.
- The only thread it starts is a short one that looks up the broker's host name.
- Home Assistant's MQTT discovery creates the entities.
- A last will marks the device offline if the game closes or crashes.

## Build

- `build.bat`: only `ViceHA.asi`. Needs Visual Studio 2022 or newer with "Desktop development with C++". Nothing is
  downloaded: the ViceHook SDK headers are in `sdk/vicehook`.
- `build-all.bat`: everything for a release, into `release\`: the zip, `ViceHA-Setup.exe` and its `.sha256`. It also
  needs Git and Rust.
- `publish.bat`: runs `build-all.bat` and publishes GitHub release `v<version>` with those files (needs the GitHub CLI).
  The version is `kVersion` in `src/viceha.cpp` and must match `installer/Cargo.toml`; the release text is
  `docs/release-notes/<version>.md`. It builds `ViceHook.dll` from ViceHook's own source, pinned to v0.28.1 (commit ee5d52a), so Setup
  only carries files built from source.

The installer is in `installer/` (Rust, egui); `cargo test` there tests install, update, backup and uninstall in a temp
folder. `test/` has an offline test for the plugin: a fake ViceHook and a fake MQTT broker.

## Licence

MIT. See [LICENSE](LICENSE) and [THIRD-PARTY.md](THIRD-PARTY.md).
