#pragma once

// Settle 2.0: the generic seated "hug" (cloth bones tied to the thighs/shins), ported from the FSMP fork's
// SkyrimSystemCreator::addSeatHug (hdtSeatHug.cpp, Settle 1.2.0). The fork ran inside FSMP's system build; here the
// same selection runs in Settle on the outfit's XML plus the actor's nodes, and the result is written into the
// outfit's physics copy as <generic-constraint>s. FSMP builds those with "frame in A = identity", measuring the
// leg-side frame itself in its reference-pose build, exactly as the fork did.

#include "SmpXml.h"
#include "WorldCollisionAPI.h"

namespace settle::hug
{
	// World transforms of the actor's nodes with the skeleton in the Havok reference pose FSMP builds in
	// (set, read, restore; main thread). Keyed by node pointer.
	class RefPose
	{
	public:
		explicit RefPose(RE::Actor* a_actor);
		bool                 ok() const { return valid; }
		const RE::NiTransform* Get(RE::NiAVObject* a_node) const;

	private:
		bool                                                   valid = false;
		std::unordered_map<RE::NiAVObject*, RE::NiTransform>   world;
	};

	using Live = std::unordered_map<RE::NiAVObject*, RE::NiTransform>;

	// The actor's node world transforms as they are now (FSMP has written the simulated cloth bones). Read this
	// before a RefPose, which rewrites them.
	Live LiveWorld(RE::Actor* a_actor);

	// Diagnostic (bHugDebug): where every skinned shape of the actor is now relative to the seat (a_seat: world
	// triangles, wound up). Per shape: vertices over the seat's footprint, how many lie below its top and how deep.
	std::string SeatReport(RE::Actor* a_actor, const Live& a_live, const std::vector<RE::NiPoint3>& a_seat, float a_reach, const char* a_dump = nullptr);

	// A leg-collider tube for one leg segment: triangles in the reference-pose world, the leg bone they follow.
	struct Tube
	{
		std::string               bone;  // skeleton name ("NPC L Thigh [LThg]", ...)
		RE::NiAVObject*           node = nullptr;
		std::vector<RE::NiPoint3> tris;
	};

	// A cloth bone and the leg bone (or pelvis) it is held to while the seated cloth is frozen.
	struct Hold
	{
		RE::NiPointer<RE::NiAVObject> bone, to;
		RE::NiTransform               offset{};  // the bone in to's space, set by the freeze
	};

	struct Result
	{
		std::vector<smp::Tie>    ties;
		std::vector<std::string> legBones;  // leg bones the ties use (declare them unless the XML does)
		std::string              report;
		bool                     longSkirt = false;  // no hug (cloth reaches far down the shin)
		std::vector<Hold>        holds;              // for the freeze
		std::vector<Tube>        tubes;              // long skirts: leg collider tubes (HugParams::legCollider > 0)
	};

	// a_resolve maps an XML bone name to the actor's node (FSMP renames an outfit's own nodes when it merges them).
	Result Select(const smp::Model& a_model, const hdt::world::HugParams& p, RE::Actor* a_actor, const RefPose& a_pose,
		const std::function<RE::NiAVObject*(const std::string&)>& a_resolve);
}
