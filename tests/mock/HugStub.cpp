// Stands in for Hug.cpp: one tie per simulated bone of the outfit, and the same side effect on the skeleton (measuring
// in the reference pose rewrites every node's world transform).
#include "Hug.h"
namespace settle::hug
{
	static void Snap(RE::NiAVObject* o, std::unordered_map<RE::NiAVObject*, RE::NiTransform>& m)
	{
		if (!o) return;
		m[o] = o->world;
		if (auto* n = o->AsNode())
			for (auto& c : n->GetChildren()) Snap(c.get(), m);
	}
	RefPose::RefPose(RE::Actor* a)
	{
		std::vector<std::array<RE::NiTransform, 2>> was;
		std::function<void(RE::NiAVObject*, bool)>  walk = [&](RE::NiAVObject* o, bool back) {
			static std::size_t k;
			if (o == a->Get3D(false)) k = 0;
			if (back) { o->world = was[k][0]; o->previousWorld = was[k][1]; ++k; }
			else was.push_back({ o->world, o->previousWorld });
			if (auto* n = o->AsNode()) for (auto& c : n->GetChildren()) walk(c.get(), back);
		};
		walk(a->Get3D(false), false);
		RE::NiUpdateData d;
		a->Get3D(false)->Update(d);
		Snap(a->Get3D(false), world);
		walk(a->Get3D(false), true);
		valid = true;
	}
	const RE::NiTransform* RefPose::Get(RE::NiAVObject* n) const { auto it = world.find(n); return it == world.end() ? nullptr : &it->second; }
	Live LiveWorld(RE::Actor* a) { Live l; if (a) Snap(a->Get3D(false), l); return l; }
	std::string SeatReport(RE::Actor*, const Live&, const std::vector<RE::NiPoint3>&, float, const char*) { return {}; }
	Result Select(const smp::Model& m, const hdt::world::HugParams&, RE::Actor* a, const RefPose&, const std::function<RE::NiAVObject*(const std::string&)>& find)
	{
		Result r;
		for (auto& [b, mass] : m.boneMass)
			if (mass != 0) {
				smp::Tie t;
				t.boneA = b;
				t.boneB = "NPC L Thigh [LThg]";
				t.equilibrium.x = 1.0f;
				r.ties.push_back(t);
				if (auto* n = find(b)) r.holds.push_back({ RE::NiPointer<RE::NiAVObject>(n), RE::NiPointer<RE::NiAVObject>(a->Get3D(false)->GetObjectByName("NPC L Thigh [LThg]")) });
			}
		if (!r.ties.empty()) r.legBones = { "NPC L Thigh [LThg]" };
		return r;
	}
}
