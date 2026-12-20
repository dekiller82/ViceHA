# Installing ViceHA by hand (without ViceHA Setup)

Everything Setup does, you can do yourself with the files in this zip.

## 1. Find your mods folder

| Emulator | Mods folder |
|---|---|
| VODKA | the `mods` folder next to `vodka.exe` (usually `%LOCALAPPDATA%\VODKA\mods`) |
| larp and its forks | the `mods` folder in larp's folder (next to `larp.exe`, or next to its `bin` folder) |
| VIctory | `%LOCALAPPDATA%\victory\mods` |
| darner | `%DARNER_HOME%\mods`, or `%LOCALAPPDATA%\darner\mods` |

Make the folder if it isn't there.

## 2. Copy the files

Copy everything in this zip's `mods` folder into your mods folder:

- `ViceHA.asi`: the plugin.
- `ViceHA.manifest.ini`: tells ViceHook (0.21.0 and newer) ViceHA's version, for ViceHook's own update check.
- `ViceHA.ini`: its settings.
- `ViceHook.dll` and `ViceHook-LICENSE.txt`: ViceHook, which loads the plugin into the game. **If you already have a
  `ViceHook.dll`** (Kerosene and other mods install it too), keep yours and don't copy these two.

## 3. Fill in ViceHA.ini

Open `ViceHA.ini` in the mods folder with Notepad and fill in:

- `host`: your Home Assistant's address, for example `homeassistant.local` or `192.168.1.10`.
- `username` and `password`: a Home Assistant user. Best is one just for this: Settings > People > Users > Add user.

You need the **Mosquitto broker** app and the **MQTT** integration in Home Assistant.

## 4. Start the game

"ViceHA: connected to Home Assistant" appears in the corner. A **GTA VI** device now shows in Settings > Devices &
services > MQTT. It stays there after you close the game (its entities show as unavailable then), so you only need to
run the game once before setting up effects.

Press **F8** in game for the debug menu: test mode sends made-up values (3 stars, low health...) so you can try your
effects without playing for them.

## 5. Add effects

The `blueprints` folder has the effects. Either:

- In Home Assistant: Settings > Automations & scenes > Blueprints > **Import blueprint**, and paste a link from
  https://github.com/dekiller82/ViceHA/tree/main/blueprints/automation/viceha (open a file and copy its address), or
- copy the `.yaml` files into your Home Assistant's `config/blueprints/automation/viceha/` folder and restart
  Home Assistant (or reload automations).

Then click a blueprint, **Create automation**, pick your GTA VI sensor and your lights, and save.

## Updating and removing

- **Update:** replace `ViceHA.asi` and `ViceHA.manifest.ini` with the new ones. Keep your `ViceHA.ini`.
- **Remove:** delete `ViceHA.asi`, `ViceHA.manifest.ini` and `ViceHA.ini` (and `ViceHook.dll` if nothing else uses it).

## Not working?

ViceHA writes to `ViceHook.log` next to `ViceHook.dll`; search it for `ViceHA:`. See the README's troubleshooting table.
