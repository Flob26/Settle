#pragma once

// Faster HDT-SMP's DynamicHDT.SwapPhysicsFile, called without the script engine.
//
// Through Papyrus the function runs on one of the script engine's worker threads, while the main thread goes on and
// draws. FSMP puts the whole skeleton into its reference pose while it rebuilds an outfit, so the actor could be drawn
// standing for a frame, once per rebuild. Called from Settle's late-frame hook (main thread, right after FSMP's frame
// sync) nothing is drawn or animated in between.
namespace settle::fsmp
{
	// The function's own answer, or nothing if it could not be called this way (then ask the script engine).
	std::optional<bool> SwapPhysicsFile(RE::Actor* a_actor, const std::string& a_old, const std::string& a_new);
}
