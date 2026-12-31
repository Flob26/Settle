Settle - Seat Collision for SMP Cloth  2.1.1
============================================

What it does
- SMP cloth (skirts, robes, capes) collides with the seat of the chair, bench or stool an actor sits on,
  instead of passing through it. Player and NPCs.
- While seated, the lower cloth of short skirts and robes is tied to the thighs (and shins), so it lies on the lap;
  it is locked once settled to stop jitter. Long skirts get a leg collider instead, so they rest on the lap and
  knees rather than sinking through the legs.
- Riding: skirts no longer flatten into a disc on horseback. The outfit's invisible ground plane is switched off
  while riding, and short skirts and robes are tied to the thighs.
- Tails (equippable SMP tails) are never tied to the legs.
- Only real sitting gets the hug: it is applied once the actor has settled into a seated pose. Work stations (forge,
  smelter, workbench, ...) and standing poses (guard posts, leaning, kneeling, mining) never get it (fSeatedMaxThighDrop).

Requirements
- Skyrim SE/AE with SKSE and Address Library for SKSE Plugins. Tested on 1.6.1170.
- Faster HDT-SMP 4.1.1 (by DaymareOn and contributors), the official version, any CPU variant.
  Settle 2.0 does not replace FSMP's hdtsmp64.dll anymore: it works through FSMP's own DynamicHDT functions.

Upgrading from Settle 1.x
- Settle 1.x contained a modified hdtsmp64.dll. Remove Settle 1.x completely (in MO2: install 2.0 with "Replace",
  or delete the old mod first) and make sure the hdtsmp64.dll in use is the one from Faster HDT-SMP.
- The separate "Settle + Clipping Fix" file is no longer needed: remove it as well.
- If a 1.x hdtsmp64.dll is still installed, Settle 2.0 runs in its old 1.x mode without the 2.0 fixes, and
  Settle.log says so.

Settings
- SKSE\Plugins\Settle.ini, re-read every time an actor sits (no restart needed). bEnabled = 0 turns Settle off.
- Seat collision only (the former "Collision Only" version): bAutoHug = 0 and bRidingHug = 0.
- Per-outfit overrides: SKSE\Plugins\Settle\HugOverrides\*.ini (see _Examples.ini).
  bIgnore = 1 in an item's section: that item is never tied to the legs (it still rests on seats).
- Hand-tuned seated physics for specific outfits: SKSE\Plugins\Settle\SeatSwap\ (see _ReadMe.txt).
- Log: Documents\My Games\Skyrim Special Edition\SKSE\Settle.log

How it works
- When an actor sits or mounts, Settle writes a copy of the outfit's physics file with the seat, leg ties and
  leg colliders added, and switches the outfit to it with FSMP's DynamicHDT.SwapPhysicsFile; standing up switches back.
- The copies go to Data\SKSE\Plugins\Settle\gen (in MO2 they land in Overwrite or your SKSE output mod).
  They are only needed while someone sits or rides, and Settle removes them at the next game start.

Known limits
- Only real seats with collision: no effect on invisible sit markers (rocks, ledges, ground), tables or walls.
- Long skirts are not tied to the legs; on horseback they hang freely.
- The experimental horse collider of 1.x (bHorseCollider) is not available in 2.0.

Changelog
- 2.1.1: fewer hitches when sitting down and standing up, most of all with several SMP pieces on: the seat and the
  leg hug are now one physics rebuild instead of two, and the player's 1st-person copy of an outfit is skipped where
  possible.
  A worn piece Settle can't find on the actor (some backpacks) no longer makes it rebuild the rest of the outfit.
  If FSMP refuses a change, only that piece is tried again.
  The physics reset after standing up now allows for outfits that always hang far out, so it runs less often.
- 2.1.0: fixed the flicker while sitting down: actors could be drawn standing for a moment each time their outfit's
  physics were switched.
  Shorter pauses when someone sits, and fewer of them: the freeze no longer rebuilds the outfit's physics, the other
  switches are spread over several frames, and measuring the legs skips what it does not need (RaceMenu overlays too).
  Fixed a possible crash when an actor who had used a seat was reloaded (outfit change, area or save load) and sat
  down again.
  Settle turns itself off with a message when Faster HDT-SMP's DynamicHDT script is missing, instead of
  calling it again and again (possible crash).
  All work on actors now runs on the game's main thread, one actor per frame.
  Moving straight from one chair to another uses the new chair's shape.
  The seat is found by where the actor sits: works on thrones with a big base and benches joined to a table.
  Very detailed furniture keeps the part under the actor.
  Outfits changed or reloaded while seated get the seat collision and leg hug again.
  Actors who already sit when you arrive, or who sat down too far away, are picked up.
  Outfits whose physics file names shapes they do not wear, two worn items with the same shape name, and several worn
  pieces sharing one physics file are handled.
  Much less work per sit: the inventory is read once instead of up to 64 times, physics files are kept for a while, and
  actors without SMP cloth are skipped.
  Standing up only restarts the outfit's physics when the cloth is really caught.
  Loading a save while someone sits puts their outfit back on its own physics file.
  The freeze waits while a menu pauses the game.
- 2.0.1: much less work when an NPC gets the leg hug or the freeze (about 2.5x faster): less of a hitch when NPCs sit down.
  Outfits no longer keep their seated physics after loading a save made while sitting, or when a seated NPC
  unloads and comes back.
  After standing up or dismounting, the outfit's physics restart cleanly.
  NPCs that leave a seat without the game reporting it are now noticed within a second.
  Fixed NPCs sometimes keeping the seat collision after standing up.
  Fixed the leg hug sometimes not turning on after a long frame or a menu.
  Timing details in Settle.log only with bHugDebug = 1.
- 2.0.0: runs on the official Faster HDT-SMP: no modified hdtsmp64.dll, one Settle.dll for every CPU.
  Long skirts get a leg collider while seated (fHugLegCollider): they rest on the lap and knees.
  Tied cloth stops just above the measured skin of the hips and legs (fHugLegClearance).
  Less skin and underwear showing through pressed cloth when seated (fHugBodyMargin), e.g. on CBBE/3BA outfits.
  Riding: outfit changes while mounted and saves loaded while mounted are handled.
  Fixed the player's outfit sometimes keeping its old physics after a save loads (the swap reached the
  first-person copy only).
  Fixed a seated outfit staying locked in its seated shape after loading a save made while sitting.
  The Collision Only download is replaced by two INI settings (see Settings).
- 1.2.0: fixed skirts stretching into long sheets as soon as the actor sat down with some armors (e.g. Sons of
  Skyrim SMP Reborn guard armor): their own leg bones were not read before the leg ties were built.
  Cloth that is locked to the legs once settled no longer jitters against the seat (pouches, back panels).
  Capes, cloaks and other items that are not tied to the legs keep their physics untouched when someone sits.
  New No AVX version for CPUs without AVX.
- 1.1.3: the leg hug is now applied only once an actor has settled into a seated pose, so NPCs standing still
  at furniture (guard posts) no longer get it either.
- 1.1.2: the leg hug no longer applies to standing actors using furniture (guard posts, work stations, mining,
  leaning, kneeling), which could stretch their armor or clothes.
- 1.1.1: tails are no longer tied to the legs; bIgnore = 1 in HugOverrides to leave an item alone (paths are
  case-insensitive); hdtsmp64.pdb included for Banner Physics.
- 1.1.0: riding support (ground plane off while riding, riding hug in Main; optional experimental horse collider).
- 1.0.3: skirts no longer pushed up over chair armrests (fSeatAbove).
- 1.0.2: AVX2 and AVX-512 builds.
- 1.0.1: actors already seated when a save loads are handled.

Uninstall
- Remove Settle. Nothing is saved in your save game. Leftover files in Data\SKSE\Plugins\Settle\gen can be deleted.

License and source
- Settle.dll is licensed GPL-3.0-or-later (Licenses\GPL-3.0.txt).
- Source code: https://github.com/Flob26/Settle

Credits
- DaymareOn and all Faster HDT-SMP / HDT-SMP contributors.
- CommonLibSSE-NG (alandtse and contributors).
