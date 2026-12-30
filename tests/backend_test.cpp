// Drives OfficialWorld.cpp through its interface, so 2.0.1 and later versions run the same scenarios.
#include "OfficialWorld.h"
#include "Game.h"
#ifdef SETTLE_NEW
#include "MainQueue.h"
#endif
using namespace game;
static hdt::world::IWorldCollision* W;
static bool Start()
{
	W = settle::official::Get();
#ifdef SETTLE_NEW
	settle::mainq::Start([] { settle::official::EveryFrame(); });
#else
	if (W) settle::official::InstallLateFrameHook();
#endif
	return W;
}
static hdt::world::Handle Seat(RE::Actor* a, const std::vector<Tri3>& tris, RE::NiPoint3 at)
{
	std::vector<float> pos; std::vector<std::uint32_t> idx;
	for (auto& t : tris) for (auto& p : t) { idx.push_back((std::uint32_t)idx.size()); auto w = p + at; pos.insert(pos.end(), { w.x, w.y, w.z }); }
	hdt::world::ColliderDesc d;
	d.positions = pos.data(); d.vertexCount = (std::uint32_t)pos.size() / 3; d.indices = idx.data(); d.triangleCount = (std::uint32_t)idx.size() / 3;
	d.margin = 1; d.penetration = 12; d.friction = .5f; d.ownerFormID = a->id;
	return W->addCollider(d);
}
static void HugOn(RE::Actor* a) { hdt::world::HugParams p; p.size = sizeof p; W->setSeatedHug(a->id, &p, nullptr, 0); }
static bool AllHome(RE::Actor* a) { for (auto& i : fsmp[a->id]) if (i.file != i.nif || i.sys.file != i.nif) return false; return true; }
static std::vector<Tri3> Plate(float x, float y, float z, float h) { return { Tri3{ RE::NiPoint3{ x - h, y - h, z }, { x + h, y - h, z }, { x + h, y + h, z } }, Tri3{ RE::NiPoint3{ x - h, y - h, z }, { x + h, y + h, z }, { x - h, y + h, z } } }; }

int main(int argc, char** argv)
{
	mock::verbose = argc > 1 && argv[1] == "-v"s;
	std::filesystem::remove_all("Data");
	SeatTemplate();
	RE::files["scripts\\dynamichdt.pex"] = "x";
	auto dress = MakeOutfit("dress", "meshes\\dress.xml", { "Dress", "Body" });
	RE::files["meshes\\dress.xml"] = Xml({ "Dress", "Body" });
	RE::PlayerCharacter::p = MakeActor<RE::PlayerCharacter>(0x14, {}, {});
	Check(Start(), "starts");

	std::cout << "A sit, hug, freeze and stand\n";
	{
		auto* a = MakeActor(0x101, { 100, 0, 0 }, { dress });
		auto  h = Seat(a, Plate(0, 0, 34, 20), a->pos);
		Run(1);
		Check(fsmp[a->id][0].sys.seat && std::fabs(TopOver(fsmp[a->id][0].sys, a->pos) - 34) < .1f, "seat under the actor");
		HugOn(a); Run(1);
		Check(fsmp[a->id][0].sys.ties == 1, "cloth tied");
		const int built = rebuilds, held = heldFrames;
		W->freezeSeatedHug(a->id); Run(1);
		Check(fsmp[a->id][0].sys.ties == 1 && fsmp[a->id][0].sys.seat, "frozen with the seat");
		Check(rebuilds == built && heldFrames - held >= 58, std::format("the freeze rebuilds nothing and holds the cloth still ({} frames of 60)", heldFrames - held));
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(3);
		Check(AllHome(a), "back on its own file after standing up");
		Check(SettleNodes(a->root.get()) == 0, "no Settle mesh left on the actor");
		Check(resetsDone == 0, "no reset: the cloth hangs freely");
		h = Seat(a, Plate(0, 0, 34, 20), a->pos); HugOn(a); Run(1);
		clothSwing = 30; W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0);
		a->st.s = RE::SIT_SLEEP_STATE::kWantToStand; Run(3);
		Check(resetsDone == 0, "no reset while getting up");
		a->st.s = RE::SIT_SLEEP_STATE::kNormal; Run(3);
		Check(resetsDone == 1, "one reset once standing with the cloth caught");
		clothSwing = 5;
	}
	std::cout << "A2 the same through the script engine\n";
	{
		const int errors[] = { renderErrors, motionErrors, standingSeen };
		const bool was = std::exchange(direct, false);
		auto* a = MakeActor(0x111, { 150, 0, 0 }, { dress });
		auto  h = Seat(a, Plate(0, 0, 34, 20), a->pos); HugOn(a); Run(1);
		W->freezeSeatedHug(a->id); Run(1); W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(3);
		Check(AllHome(a), "works");
		direct = was;
		if (was) { renderErrors = errors[0]; motionErrors = errors[1]; standingSeen = errors[2]; }
	}
	std::cout << "B from one chair straight to another\n";
	{
		auto* a = MakeActor(0x102, { 200, 0, 0 }, { dress });
		auto  h = Seat(a, Plate(0, 0, 34, 20), a->pos);
		HugOn(a); Run(4);
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0);
		h = Seat(a, Plate(0, 0, 25, 20), a->pos);  // a lower stool
		Run(1); HugOn(a); Run(2);
		Check(std::fabs(TopOver(fsmp[a->id][0].sys, a->pos) - 25) < .1f, std::format("cloth collides with the new seat (height {:.0f}, should be 25)", TopOver(fsmp[a->id][0].sys, a->pos)));
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(3);
		Check(AllHome(a) && SettleNodes(a->root.get()) == 0, "clean after standing up");
	}
	std::cout << "C stands up and sits again before FSMP has answered\n";
	{
		auto* a = MakeActor(0x103, { 300, 0, 0 }, { dress });
		auto  h = Seat(a, Plate(0, 0, 34, 20), a->pos);
		HugOn(a); Run(1);
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Frame(); Frame();
		h = Seat(a, Plate(0, 0, 25, 20), a->pos); HugOn(a); Run(2);
		Check(fsmp[a->id][0].sys.seat && std::fabs(TopOver(fsmp[a->id][0].sys, a->pos) - 25) < .1f, "new seat");
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(3);
		Check(AllHome(a) && SettleNodes(a->root.get()) == 0, "clean after standing up");
	}
	std::cout << "D shape names\n";
	{
		RE::files["meshes\\c.xml"] = "<system><!-- <per-vertex-shape name=\"OldName\"> --><per-vertex-shape name='Cape'><can-collide-with-tag>x</can-collide-with-tag></per-vertex-shape></system>";
		auto* a = MakeActor(0x104, { 400, 0, 0 }, { MakeOutfit("cape", "meshes\\c.xml", { "Cape" }) });
		Seat(a, Plate(0, 0, 34, 20), a->pos); Run(1);
		Check(fsmp[a->id][0].sys.seat, "single quotes and a commented-out shape");
		RE::files["meshes\\shared.xml"] = Xml({ "HeavyRobe", "LightRobe" });
		auto* b = MakeActor(0x105, { 500, 0, 0 }, { MakeOutfit("light", "meshes\\shared.xml", { "LightRobe" }) });
		Seat(b, Plate(0, 0, 34, 20), b->pos); Run(1);
		Check(fsmp[b->id][0].sys.seat, "file shared by several outfits, first shape not worn");
		RE::files["meshes\\x1.xml"] = Xml({ "Skirt" }); RE::files["meshes\\x2.xml"] = Xml({ "Skirt", "Belt" });
		auto* c = MakeActor(0x106, { 600, 0, 0 }, { MakeOutfit("x1", "meshes\\x1.xml", { "Skirt" }), MakeOutfit("x2", "meshes\\x2.xml", { "Skirt", "Belt" }) });
		Seat(c, Plate(0, 0, 34, 20), c->pos); Run(1);
		Check(fsmp[c->id][0].sys.seat && fsmp[c->id][1].sys.seat, "two worn items with a shape of the same name");
	}
	std::cout << "E NPC wearing two pieces that share one file\n";
	{
		RE::files["meshes\\two.xml"] = Xml({ "Upper", "Lower" });
		auto* a = MakeActor(0x107, { 700, 0, 0 }, { MakeOutfit("up", "meshes\\two.xml", { "Upper" }), MakeOutfit("low", "meshes\\two.xml", { "Lower" }) });
		auto  h = Seat(a, Plate(0, 0, 34, 20), a->pos); HugOn(a); Run(2);
		Check(fsmp[a->id][0].sys.seat && fsmp[a->id][1].sys.seat, "both have the seat");
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(3);
		Check(AllHome(a) && SettleNodes(a->root.get()) == 0, "both back home");
	}
	std::cout << "F furniture with more triangles than the seat holds\n";
	{
		std::vector<Tri3> t;
		for (int i = 0; i < 12; ++i) for (int j = 0; j < 14; ++j) { auto p = Plate(60 + i * 4.f, -30 + j * 4.f, 34, 2); t.insert(t.end(), p.begin(), p.end()); }  // carving to the side, first in the list
		auto s = Plate(0, 0, 34, 20); t.insert(t.end(), s.begin(), s.end());
		auto* a = MakeActor(0x108, { 800, 0, 0 }, { dress });
		Seat(a, t, a->pos); Run(1);
		Check(std::fabs(TopOver(fsmp[a->id][0].sys, a->pos) - 34) < .1f, "the part under the actor is kept");
	}
	std::cout << "G FSMP refuses the swap for the hug\n";
	{
		auto* a = MakeActor(0x109, { 900, 0, 0 }, { dress });
		auto  h = Seat(a, Plate(0, 0, 34, 20), a->pos); Run(1);
		refuse = 1; HugOn(a);
		Run(6);
		Check(refuse == 0 && fsmp[a->id][0].sys.seat && fsmp[a->id][0].sys.ties == 1, "has its seat and hug a little later");
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(8);
		Check(AllHome(a) && SettleNodes(a->root.get()) == 0, "back home after standing up");
	}
	std::cout << "H new outfit while seated and frozen\n";
	{
		auto* a = MakeActor(0x10A, { 1000, 0, 0 }, { dress });
		RE::files["meshes\\robe.xml"] = Xml({ "Robe" });
		auto robe = MakeOutfit("robe", "meshes\\robe.xml", { "Robe" });
		auto h = Seat(a, Plate(0, 0, 34, 20), a->pos); HugOn(a); Run(1); W->freezeSeatedHug(a->id); Run(1);
		Unequip(a, dress); Equip(a, robe);
		for (int i = 0; i < 8; ++i) { Run(.5); settle::official::Refresh(a->id); }
		Run(1);
		Check(fsmp[a->id][0].sys.seat && fsmp[a->id][0].sys.ties == 1, "the new outfit gets the seat and the hug");
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(3);
		Check(AllHome(a) && SettleNodes(a->root.get()) == 0, "clean after standing up");
	}
	std::cout << "I actor leaves the world while seated and comes back\n";
	{
		auto* a = MakeActor(0x10B, { 1100, 0, 0 }, { dress });
		auto  h = Seat(a, Plate(0, 0, 34, 20), a->pos); HugOn(a); Run(1);
		auto root = a->root; a->root.reset(); Run(1);
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(1);
		a->root = root; Run(6);
		Check(AllHome(a) && SettleNodes(a->root.get()) == 0, "same 3D back: clean");
		h = Seat(a, Plate(0, 0, 34, 20), a->pos); HugOn(a); Run(1);
		a->root.reset(); Run(1);
		W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(1);
		Load3D(a, { dress }); Run(8);
		Check(AllHome(a) && SettleNodes(a->root.get()) == 0, "new 3D: clean");
	}
	std::cout << "I2 a save loads while seated, same 3D\n";
	{
		auto* a = MakeActor(0x10C, { 1200, 0, 0 }, { dress });
		Seat(a, Plate(0, 0, 34, 20), a->pos); HugOn(a); Run(2);
		W->removeAll(); settle::official::OnSaveLoaded(); Run(10);
		Check(AllHome(a) && SettleNodes(a->root.get()) == 0, "back on its own file");
	}
	std::cout << "J 30 people sit down at once (cost)\n";
	{
		std::vector<std::pair<RE::Actor*, hdt::world::Handle>> g;
		for (int i = 0; i < 30; ++i) { auto* a = MakeActor(0x200 + i, { 2000.f + i * 100, 0, 0 }, { dress }); g.push_back({ a, 0 }); }
		RE::Actor::inventoryPasses = 0; RE::BSResourceNiBinaryStream::reads = 0;
		for (auto& [a, h] : g) h = Seat(a, Plate(0, 0, 34, 20), a->pos);
		int most = 0;
		for (int i = 0; i < 120; ++i) { const int n = rebuilds; Frame(); most = std::max(most, rebuilds - n); }
		Check(most == 1, std::format("never more than one rebuild in a frame ({})", most));
		bool all = true; for (auto& [a, h] : g) { HugOn(a); all &= fsmp[a->id][0].sys.seat; }
		Check(all, "everyone has a seat");
		std::cout << "        inventory passes " << RE::Actor::inventoryPasses << ", physics files read " << RE::BSResourceNiBinaryStream::reads << ", most swaps sent in one later frame " << most << "\n";
		Run(1); for (auto& [a, h] : g) { W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); } Run(5);
		all = true; for (auto& [a, h] : g) all &= AllHome(a) && !SettleNodes(a->root.get());
		Check(all, "everyone clean afterwards");
	}
	std::cout << "K random sitting, standing, dressing, leaving (soak)\n";
	{
		RE::files["meshes\\r1.xml"] = Xml({ "R1" }); RE::files["meshes\\r2.xml"] = Xml({ "R2", "Dress" });
		std::vector<Outfit> wardrobe{ dress, MakeOutfit("r1", "meshes\\r1.xml", { "R1" }), MakeOutfit("r2", "meshes\\r2.xml", { "R2", "Dress" }) };
		struct S { RE::Actor* a; hdt::world::Handle h = 0; float z = 0; std::vector<Outfit> worn; bool seated = false; };
		std::vector<S> s;
		for (int i = 0; i < 6; ++i) { S x; x.a = MakeActor(0x300 + i, { 9000.f + i * 100, 0, 0 }, { wardrobe[i % 3] }); x.worn = { wardrobe[i % 3] }; s.push_back(x); }
		std::mt19937 r(42); int bad = 0, dirty = 0;
		for (int round = 0; round < 400; ++round) {
			auto& x = s[r() % s.size()];
			switch (r() % 6) {
			case 0: case 1: if (x.seated) { W->removeCollider(x.h); W->setSeatedHug(x.a->id, nullptr, nullptr, 0); }
				x.z = 20.f + r() % 20; x.h = Seat(x.a, Plate(0, 0, x.z, 20), x.a->pos); x.seated = x.h != 0; if (x.seated && r() % 2) HugOn(x.a); break;
			case 2: if (x.seated) { W->removeCollider(x.h); W->setSeatedHug(x.a->id, nullptr, nullptr, 0); x.seated = false; } break;
			case 3: if (x.seated) W->freezeSeatedHug(x.a->id); break;
			case 4: { auto& o = wardrobe[r() % 3]; Unequip(x.a, x.worn[0]); Equip(x.a, o); x.worn = { o }; break; }
			case 5: Load3D(x.a, x.worn); break;
			}
			for (int f = r() % 40; f--;) Frame();
			if (round % 40 == 39) {
				for (int i = 0; i < 24; ++i) { Run(.5); for (auto& y : s) if (y.seated) settle::official::Refresh(y.a->id); }
				for (auto& y : s) {
					auto& f = fsmp[y.a->id][0];
					if (y.seated && std::fabs(TopOver(f.sys, y.a->pos) - y.z) > .1f) ++bad;
					if (!y.seated && (!AllHome(y.a) || SettleNodes(y.a->root.get()))) ++dirty;
				}
			}
		}
		Check(bad == 0, std::format("seated: right seat after things calm down ({} wrong of up to 60)", bad));
		Check(dirty == 0, std::format("standing: clean after things calm down ({} not)", dirty));
	}
	if (direct) {
	Check(directCalls > 100 && standingSeen == 0, std::format("nobody could be drawn standing during a rebuild ({} of {})", standingSeen, directCalls));
	Check(renderErrors == 0, std::format("cloth always drawn where FSMP put it ({} times not)", renderErrors));
	Check(motionErrors == 0, std::format("no reference pose left in the motion vectors ({} times)", motionErrors));
	}
	std::cout << "L DynamicHDT.pex missing\n";
	{
		auto& vm = *RE::BSScript::Internal::VirtualMachine::GetSingleton();
		vm.hasScript = false; vm.dispatched = 0;
		for (int i = 0; i < 40; ++i) { auto* a = MakeActor(0x400 + i, { 20000.f + i * 100, 0, 0 }, { dress }); auto h = Seat(a, Plate(0, 0, 34, 20), a->pos); HugOn(a); Run(1); W->removeCollider(h); W->setSeatedHug(a->id, nullptr, nullptr, 0); Run(.5); }
		Check(vm.dispatched <= 2, std::format("stops calling a script that is not there ({} calls)", vm.dispatched));
		int left = 0; for (int i = 0; i < 40; ++i) left += SettleNodes(RE::TESForm::LookupByID<RE::Actor>(0x400 + i)->root.get());
		Check(left == 0, std::format("no meshes left behind ({})", left));
	}
	{ std::ofstream f("composed.txt"); int k = 0; std::filesystem::create_directories("composed"); for (auto& c : composed) if (k < 400) std::ofstream(std::format("composed/{}.xml", k++), std::ios::binary) << c; }
	std::cout << passed << " passed, " << failed << " failed\n";
	return failed != 0;
}
