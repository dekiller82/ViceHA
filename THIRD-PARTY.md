# Third-party material

## ViceHook SDK (MIT)
`sdk/vicehook/` is the ViceHook SDK as shipped with Kerosene (github.com/ACDevkit/Kerosene, `sdk/vicehook`).
Copyright (c) 2026 Ethan Aldrich, MIT licence: see `sdk/vicehook/LICENSE` and `sdk/vicehook/NOTICE.md`.

## ViceHook.dll in ViceHA Setup (MIT, with MinHook: BSD-2-Clause)
ViceHA Setup carries `ViceHook.dll`, built unchanged from ViceHook v0.28.1 (github.com/0x000NULL/vicehook, commit
ee5d52a) by `build-all.bat`. ViceHook contains MinHook (github.com/TsudaKageyu/minhook, BSD-2-Clause, Copyright (C)
2009-2017 Tsuda Kageyu, with portions Copyright (c) 2008-2009 Vyacheslav Patkov). Both licences are in
`installer/licenses/ViceHook-LICENSE.txt`, which Setup installs next to `ViceHook.dll`.

## ViceHA Setup's Rust libraries (MIT / Apache-2.0)
ViceHA Setup is built with egui and eframe (github.com/emilk/egui, MIT or Apache-2.0), rfd (MIT), windows-sys (MIT or
Apache-2.0) and the crates they use, all under MIT, Apache-2.0, BSD, ISC, Zlib, Unicode-3.0 or similar permissive
licences (where a crate offers GPL as one choice, the permissive one is used). egui's built-in fonts are under the SIL
Open Font License 1.1 and the Ubuntu Font Licence 1.0. Run `cargo tree` in `installer/` for the full list.

## GTA VI NativeDB (CC BY 4.0)
`sdk/vicehook/inc/natives.h` is generated from the GTA VI NativeDB of ScriptHook VI
(github.com/modpapi/scripthook-vi), licensed under CC BY 4.0 (creativecommons.org/licenses/by/4.0/); changed into
C++ wrappers for ViceHook by ViceHook's authors.

## Weather type names (MIT)
`src/weather_names.inc` lists the game's weather type names from Kerosene's `src/weather_types.inc`
(github.com/ACDevkit/Kerosene, MIT), with a weather kind added per name.

## Game
ViceHA contains no game code, data or assets. GTA VI is a trademark of Take-Two Interactive. This project is not
affiliated with Rockstar Games, Take-Two, ViceHook, Kerosene or any emulator.
