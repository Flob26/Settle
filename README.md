# Settle - Seat Collision for SMP Cloth

SKSE plugin for Skyrim SE/AE: SMP cloth (skirts, robes, capes) collides with the seat an actor sits on,
short skirts lie on the legs while seated, long skirts rest on a leg collider, and skirts no longer flatten
into a disc on horseback. Player and NPCs.

Since 2.0 Settle runs on the official Faster HDT-SMP: it writes copies of an outfit's physics XML (seat
mesh, leg ties, leg colliders added) and switches the outfit to them with `DynamicHDT.SwapPhysicsFile`.
Settle 1.x needed a modified FSMP (https://github.com/Flob26/Settle-hdtSMP64); 2.0 still uses its
interface (`include/WorldCollisionAPI.h`) when that build is installed.

## Tests
`tests/run.sh` (Linux, g++ 13+) builds the plugin against a small stand-in for the game and FSMP and runs it through
sitting, standing, riding, outfit changes and save loads. It does not replace testing in the game.

## Build
Windows, Visual Studio 2022/2026 with the v143 toolset, CMake, vcpkg (`VCPKG_ROOT`). Run `build.bat`
(clones CommonLibSSE-NG into `extern/`, builds Release, copies `Settle.dll` into the dev MO2 mod).

## Layout
- `src/main.cpp` - furniture/riding events, settings, hug on/off
- `src/OfficialWorld.cpp` - the official-FSMP backend (generated physics copies, swaps, freeze)
- `src/MainQueue.cpp` - runs all work once per frame on the main thread
- `include/SeatMesh.h` - which part of the furniture is the seat
- `src/Hug.cpp` - which cloth bones are tied to the legs, leg surface and leg colliders
- `src/SmpXml.cpp` - reading and editing FSMP physics XML
- `data/` - files shipped in `Data/` (Settle.ini, HugOverrides example, SeatSwap readme, seat template mesh)
- `tests/` - tests that run without the game
- `tools/mktemplate.cpp` - generates the seat template mesh
- `release/` - user readme and packaging notes

## License
GPL-3.0-or-later (see `LICENSE`).
