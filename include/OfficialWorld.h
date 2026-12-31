#pragma once

// Settle 2.0: the world-collision interface implemented on the OFFICIAL Faster HDT-SMP, with no modified DLL.
//
// How a seat works here (see claude/SETTLE_OFFICIAL_FSMP_RESEARCH.md, route 1):
//  - FSMP builds an outfit's physics from its XML and finds every shape the XML names by NAME under the worn
//    outfit's node, taking bones from the shape's skin and vertex positions from a dynamic tri-shape's own data.
//  - So on addCollider Settle clones a hidden template mesh (meshes/Settle/SettleSeat.nif), writes the seat's
//    triangles into the clone, skins it to the actor's NPC Root and attaches it under each worn SMP outfit.
//  - It then writes a copy of that outfit's XML that adds the shape "SettleSeat" (tag settle_seat) and lets every
//    cloth shape with a whitelist collide with it, and swaps the copy in through DynamicHDT.SwapPhysicsFile.
//  - removeCollider swaps the original XML back and detaches the clone.

#include "WorldCollisionAPI.h"

namespace settle::official
{
	// The backend, or nullptr if it cannot work (template mesh missing). Main thread, after kDataLoaded.
	hdt::world::IWorldCollision* Get();

	// Once per frame on the main thread, right after FSMP's frame sync (see MainQueue.h).
	void EveryFrame();

	// Settle drives the official FSMP (false with the 1.x DLL, or when turned off).
	bool Running();
	// The actor wears something with SMP physics (cheap: one pass over the worn items, NIFs are remembered).
	bool WearsCloth(RE::Actor* a_actor);

	// Settle turned itself off for this session (FSMP's DynamicHDT script missing or too old).
	bool TurnedOff();
	// A message for the player, once ("" = none).
	std::string TakeNotice();

	// The actor's hug has reached FSMP and the cloth has not been frozen since the last change.
	bool ReadyToFreeze(RE::FormID a_actor);

	// Right after addCollider: the seat may wait this long for the hug, so that FSMP rebuilds the outfit once, not twice.
	void HoldSeat(RE::FormID a_actor, double a_seconds);

	// Re-applies the actor's physics copies if FSMP rebuilt its outfit (re-equip, 3D reload) or a swap failed.
	// Main thread; cheap when nothing changed. No-op when Settle runs on the fork.
	void Refresh(RE::FormID a_actor);

	// kPostLoadGame: physics swaps queued before the load may have been dropped; items are checked against the
	// files FSMP last confirmed on their next apply. No-op on the fork.
	void OnSaveLoaded();

	// [perf] measurement build: notes an event for the frame-spike log (main thread). No-op on the fork.
	void PerfMark(const char* a_what);
	void SetPerfLog(bool a_on);  // [perf] timing lines in Settle.log (bHugDebug)

	// Diagnostic (bHugDebug / bRideDebug): every 2 s while riding, how far the horse's SaddleBone / HorseSpine2 move
	// relative to the rider's NPC Root (decides how a horse collider must follow the horse).
	void SetRideProbe(RE::FormID a_actor, bool a_on);

	// Diagnostic (bHugDebug): logs, after FSMP's next frame sync, where the actor's shapes are relative to its seat.
	void QueueSeatReport(RE::FormID a_actor, const char* a_label);
}
