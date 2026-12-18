# directinputtorawinput

A DirectInput 8 DLL replacer built on Raw Input that fixes input issues.

The system mouse and keyboard are read with Raw Input on a separate thread, so high polling rate mice work fine and
short clicks aren't lost. Joysticks and force feedback go to the system dinput8.dll.

## Install

Put `dinput8.dll` next to the game's exe: from `Win32` for 32-bit games, from `Win64` for 64-bit ones.

## Options

- `DINPUT8_RAWINPUT=0` - use the system mouse and keyboard
- `DINPUT8_LOG=1` - write `dinput8.log`, `2` for every call

## Build

Visual Studio 2022, `dinput8.sln`.

## License

[MPL 2.0](LICENSE)
