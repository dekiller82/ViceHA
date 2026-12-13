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
| On a bike, Siren on | only with `experimental=1` (less well known game functions) |

The device shows as unavailable while the game isn't running.

## Install

You need an **MQTT broker** that Home Assistant uses: Settings > Apps > Mosquitto broker, then the **MQTT** integration.

1. Download **ViceHA-Setup.exe** from [Releases](https://github.com/dekiller82/ViceHA/releases) and run it.
2. **Game:** it finds VODKA by itself; otherwise click **Find it for me** or **Browse...** and pick your emulator's
   folder. It works out the mods folder.
3. **Home Assistant:** fill in your Home Assistant's address and a user name and password, then click
   **Test connection**.
   - Best is a Home Assistant user just for this: Settings > People > Users > Add user.
4. **Install:** puts `ViceHook.dll` (if you don't have one yet), `ViceHA.asi` and `ViceHA.ini` in the mods folder.
   - A file it replaces is moved to `mods\ViceHA-backup\<time>\`, never deleted. **Uninstall** works the same way.
   - If Kerosene or another mod already put a ViceHook there, yours is kept unless you tick "replace".
5. Start the game. "ViceHA: connected to Home Assistant" appears in the corner, and Settings > Devices & services >
   MQTT now lists a **GTA VI** device.

| | |
|---|---|
| ![Game](docs/setup-1.png) | ![Home Assistant](docs/setup-2.png) |
| ![Install](docs/setup-3.png) | ![Effects](docs/setup-4.png) |

<details><summary>Installing by hand</summary>

Copy `ViceHA.asi` from the release zip into the mods folder next to `ViceHook.dll` (VODKA: the `mods` folder beside
`vodka.exe`; larp: the `mods` folder in larp's folder). Start the game once: a `ViceHA.ini` appears. Fill in `host`,
`username` and `password`, then press **Insert** in game (ViceHook's reload key).
</details>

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

The `blueprints` folder has eight ready-made effects. In each one, you pick the sensor and the lights in Home Assistant's
UI.

| Blueprint | Does |
|---|---|
| **Police lights when wanted** | Red/blue flashing while wanted, faster with more stars. When you lose the police, a green flash, then the lights go back as they were |
| **Pulse when health is low** | A slow red pulse below a health you choose |
| **Wasted** | The lights fade to dark red when you die, and come back when you respawn |
| **Room follows the in-game time of day** | Sunrise, bright day, orange and pink sunset, dim blue night, every in-game hour |
| **Weather mood** | Lightning flashes in a thunderstorm, a tint for rain and fog |
| **Lights follow your speed** | While you drive: calm blue when slow, hot red and bright at top speed |
| **Underwater** | A slow blue-green wave while you're in the water |
| **Your own actions on game events** | Runs anything you pick when the game starts or closes, you're wanted or lose the police, you're wasted or respawn, or get in or out of a vehicle |

To add one:
1. Click **Add to Home Assistant** on Setup's Effects page. Or go to Settings > Automations & scenes > Blueprints >
   **Import blueprint** and paste the blueprint's GitHub link, or copy the files into
   `config/blueprints/automation/viceha/`.
2. Click it and **Create automation**.
3. Pick your **GTA VI** sensor and your lights, then save.

Every light effect remembers your lights first and puts them back afterwards. Light groups work: they're opened up
into their lights, so each light gets its own colour back. Give each effect its own lights, or at least
don't pair Wanted and Wasted on the same lights: two effects that restore the same lights can put each other's colours
back.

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
- `build-all.bat`: everything for a release, into `release\`: the zip and `ViceHA-Setup-<version>.exe`. It also needs
  Git and Rust. It builds `ViceHook.dll` from ViceHook's own source, pinned to v0.9.0 (commit c4f3532), so Setup
  only carries files built from source.

The installer is in `installer/` (Rust, egui); `cargo test` there tests install, update, backup and uninstall in a temp
folder. `test/` has an offline test for the plugin: a fake ViceHook and a fake MQTT broker.

## Licence

MIT. See [LICENSE](LICENSE) and [THIRD-PARTY.md](THIRD-PARTY.md).
