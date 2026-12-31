// The whole plugin (main.cpp and everything below it) in the fake game: events, polls, timers, menus, saves.
#include "WorldCollisionAPI.h"
#include "Game.h"
using namespace game;
bool SettleLoad(const SKSE::LoadInterface*);
static void Msg(std::uint32_t t) { SKSE::MessagingInterface::Message m{ t }; SKSE::GetMessagingInterface()->listener(&m); }
static void Event(RE::Actor* a, RE::TESObjectREFR* f, bool enter)
{
	RE::TESFurnitureEvent e{ a, f, enter ? RE::TESFurnitureEvent::FurnitureEventType::kEnter : RE::TESFurnitureEvent::FurnitureEventType::kExit };
	for (auto* s : RE::ScriptEventSourceHolder::GetSingleton()->sinks) s->ProcessEvent(&e, nullptr);
}
static void Sit(RE::Actor* a, RE::TESObjectREFR* f, bool event = true, bool seatedPose = true)
{
	a->furniture = f->id; a->pos = f->pos; a->st.s = RE::SIT_SLEEP_STATE::kWantToSit; Pose(a, false);
	if (event) { Event(a, f, true); Run(1.5); }
	a->st.s = RE::SIT_SLEEP_STATE::kIsSitting; Pose(a, seatedPose);
}
static void Stand(RE::Actor* a, RE::TESObjectREFR* f, bool event = true)
{
	a->st.s = RE::SIT_SLEEP_STATE::kNormal; a->furniture = 0; Pose(a, false);
	if (event) Event(a, f, false);
}
static System& Sys(RE::Actor* a, int i = 0) { return fsmp[a->id][i].sys; }
static bool Home(RE::Actor* a) { for (auto& i : fsmp[a->id]) if (i.file != i.nif) return false; return SettleNodes(a->root.get()) == 0; }
static int  Logged(const std::string& s) { int n = 0; for (auto& l : mock::log) n += l.find(s) != std::string::npos; return n; }
static RE::Actor* Npc(RE::FormID id, RE::NiPoint3 p, const std::vector<Outfit>& w) { auto* a = MakeActor(id, p, w); RE::ProcessLists::GetSingleton()->highActorHandles.push_back(a->GetHandle()); return a; }

int main(int argc, char** argv)
{
	mock::verbose = argc > 1 && argv[1] == "-v"s;
	const bool noScript = argc > 1 && argv[1] == "noscript"s;
	const bool noHook = argc > 1 && argv[1] == "nohook"s;
	std::filesystem::remove_all("Data"); std::filesystem::create_directories("Data/SKSE/Plugins/Settle/SeatSwap"); std::filesystem::create_directories("Data/SKSE/Plugins/Settle/HugOverrides");
	SeatTemplate();
	if (!noScript) RE::files["scripts\\dynamichdt.pex"] = "x"; else RE::BSScript::Internal::VirtualMachine::GetSingleton()->hasScript = false;
	auto dress = MakeOutfit("dress", "meshes\\dress.xml", { "Dress" });
	auto pants = MakeOutfit("pants", "", { "Pants" });
	RE::files["meshes\\dress.xml"] = Xml({ "Dress" });
	auto* pc = RE::PlayerCharacter::p = MakeActor<RE::PlayerCharacter>(0x14, {}, { dress });
	SKSE::LoadInterface li; SettleLoad(&li);
	Msg(SKSE::MessagingInterface::kPostLoad); Msg(SKSE::MessagingInterface::kDataLoaded); Msg(SKSE::MessagingInterface::kNewGame);
	std::vector<Tri3> chair; Box(chair, {}, 20, 20, 30, 34); Box(chair, { 0, -22, 0 }, 20, 2, 34, 80); Box(chair, { 24, 0, 0 }, 3, 20, 50, 53);
	auto* c1 = MakeFurniture({ 100, 0, 0 }, chair);

	if (noScript) {
		std::cout << "no DynamicHDT.pex\n";
		auto* a = Npc(0x101, {}, { dress });
		Sit(a, c1); Run(8); Stand(a, c1); Run(2);
		Check(RE::SendHUDMessage::shown.size() == 1, "one message in the game");
		Check(RE::BSScript::Internal::VirtualMachine::GetSingleton()->dispatched == 0, "the missing script is never called");
		Check(Home(a), "actor untouched");
		std::cout << passed << " passed, " << failed << " failed\n";
		return failed != 0;
	}
	(void)noHook;

	std::cout << "1 NPC sits, hug, freeze, stands\n";
	auto* a = Npc(0x101, {}, { dress });
	Sit(a, c1, true, true);
	Check(Sys(a).seat && std::fabs(TopOver(Sys(a), a->pos) - 34) < .2f, std::format("seat at 34 ({:.1f})", TopOver(Sys(a), a->pos)));
	Run(1); Check(Sys(a).ties == 1, "hug on once seated");
	Run(4); Check(Logged("cloth frozen where it settled (1 bones held)") == 1, "frozen once");
	Run(10); Check(Logged("freeze requested") == 1, "and only once");
	Check(TopOver(Sys(a), a->pos + RE::NiPoint3{ 24, 0, 0 }) < 0, "armrest left out");
	Stand(a, c1); Run(3); Check(Home(a), "clean after standing up");

	std::cout << "2 a pause does not count towards the freeze\n";
	Sit(a, c1); Run(1.5);
	int before = Logged("freeze requested");
	RE::UI::GetSingleton()->paused = true; Run(20); Check(Logged("freeze requested") == before, "not frozen while a menu is open");
	RE::UI::GetSingleton()->paused = false; Run(4); Check(Logged("freeze requested") == before + 1, "frozen afterwards");
	std::cout << "3 stands up without an event\n";
	Stand(a, c1, false); Run(4); Check(Home(a), "noticed and cleaned up");

	std::cout << "4 already seated, no event\n";
	Sit(a, c1, false); Run(6); Check(Sys(a).seat && Sys(a).ties == 1, "picked up");
	Stand(a, c1); Run(3); Check(Home(a), "clean");

	std::cout << "5 sits too far away, the player comes near\n";
	auto* far = MakeFurniture({ 9000, 0, 0 }, chair);
	Sit(a, far); Run(3); Check(!Sys(a).seat, "ignored while far away");
	pc->pos = { 8900, 0, 0 }; Pose(pc, false); Run(4); Check(Sys(a).seat, "picked up when near");
	pc->pos = {}; Pose(pc, false); Stand(a, far); Run(3); Check(Home(a), "clean");

	std::cout << "6 guard leaning on furniture (not seated)\n";
	Sit(a, c1, true, false);
	for (int i = 0; i < 30; ++i) { for (auto n : { "NPC L Calf [LClf]", "NPC R Calf [RClf]" }) a->root->GetObjectByName(n)->local.translate.y = 3.f + i % 5; RE::NiUpdateData d; a->root->Update(d); Run(.25); }
	Check(Sys(a).ties == 0 && Logged("not a seated pose") == 1, "no hug"); Stand(a, c1); Run(3); Check(Home(a), "clean");

	std::cout << "7 changes clothes while seated\n";
	RE::files["meshes\\robe.xml"] = Xml({ "Robe" }); auto robe = MakeOutfit("robe", "meshes\\robe.xml", { "Robe" });
	Sit(a, c1); Run(5); before = Logged("freeze requested");
	Unequip(a, dress); Equip(a, robe); Run(8);
	Check(Sys(a).seat && Sys(a).ties == 1 && Logged("freeze requested") == before + 1, "seat, hug and freeze for the new outfit");
	Unequip(a, robe); Equip(a, pants); Run(5); Unequip(a, pants); Equip(a, dress); Run(8);
	Check(Sys(a).seat && Sys(a).ties == 1, "again after a change to something without physics"); Stand(a, c1); Run(3); Check(Home(a), "clean");

	std::cout << "8 nobody wearing SMP cloth costs anything\n";
	auto* b = Npc(0x102, { 0, 50, 0 }, { pants });
	auto& vm = *RE::BSScript::Internal::VirtualMachine::GetSingleton(); before = vm.dispatched + directCalls;
	Sit(b, c1); Run(5); Check(vm.dispatched + directCalls == before, "no physics work");
	Equip(b, dress); Run(6); Check(Sys(b).seat && Sys(b).ties == 1, "puts on SMP cloth while seated: gets it"); Stand(b, c1); Run(3); Check(Home(b), "clean");

	std::cout << "9 riding\n";
	RE::files["meshes\\g.xml"] = "<system><bone name=\"Skirt1\"><mass>1</mass></bone><per-triangle-shape name=\"VirtualGround\"><tag>Ground</tag></per-triangle-shape><per-vertex-shape name=\"G\"><can-collide-with-tag>ground</can-collide-with-tag></per-vertex-shape></system>";
	auto* r = Npc(0x103, { 0, 80, 0 }, { MakeOutfit("g", "meshes\\g.xml", { "G", "VirtualGround" }) });
	r->mounted = true; r->st.s = RE::SIT_SLEEP_STATE::kRidingMount; Run(3);
	Check(fsmp[r->id][0].file.find("gen\\") != std::string::npos && RE::ReadData(fsmp[r->id][0].file)->find("name=\"VirtualGround\"") == std::string::npos, "ground plane out while riding");
	r->mounted = false; r->st.s = RE::SIT_SLEEP_STATE::kNormal; Run(3); Check(Home(r), "back after dismounting");

	std::cout << "10 a save loads while people sit\n";
	Sit(a, c1); Sit(pc, c1); Run(5); Check(Sys(pc).seat, "player seated");
	Msg(SKSE::MessagingInterface::kPreLoadGame); vm.calls.clear();
	Load3D(a, { dress }); Load3D(pc, { dress }); Msg(SKSE::MessagingInterface::kPostLoadGame);
	Run(12); Check(Sys(a).seat && Sys(a).ties == 1 && Sys(pc).seat, "picked up again after the load");
	Stand(a, c1); Stand(pc, c1); Run(5); Check(Home(a) && Home(pc), "clean");
	Sit(a, c1); Run(5); Msg(SKSE::MessagingInterface::kPreLoadGame); vm.calls.clear(); Stand(a, c1, false); Msg(SKSE::MessagingInterface::kPostLoadGame);
	Run(12); Check(Home(a), "loaded into standing with the same 3D: clean");

	std::cout << "11 seat swap files\n";
	std::ofstream("Data/SKSE/Plugins/Settle/SeatSwap/x.ini") << "meshes\\robe.xml = meshes\\robe_seated.xml\n"; RE::files["meshes\\robe_seated.xml"] = Xml({ "Robe" });
	auto* w = Npc(0x104, { 0, 120, 0 }, { robe }); Run(3); Sit(w, c1); Run(2);
	Check(Logged("seat swap 'meshes\\robe.xml'") == 1, "swapped for the one who wears it"); Check(Sys(w).seat && Sys(w).ties == 0, "hand-made file: seat, no hug");
	Stand(w, c1); Run(5); Check(Home(w), "clean");
	before = Logged("seat swap '"); Sit(a, c1); Run(2); Check(Logged("seat swap '") == before, "not for others"); Stand(a, c1); Run(4); Check(Home(a), "clean");

	std::cout << "11b how many rebuilds one sit and stand costs\n";
	{
		RE::files["meshes\\scarf.xml"] = Xml({ "Scarf" }); auto scarf = MakeOutfit("scarf", "meshes\\scarf.xml", { "Scarf" });
		RE::files["meshes\\pack.xml"] = Xml({ "PackNamedOtherwise" }); auto pack = MakeOutfit("pack", "meshes\\pack.xml", { "Pack" });
		auto cycle = [&](RE::Actor* x, bool event = true) {
			const int was = rebuilds;
			x->furniture = c1->id; x->pos = c1->pos; x->st.s = RE::SIT_SLEEP_STATE::kIsSitting; Pose(x, true); if (event) Event(x, c1, true);
			Run(.6); const int sit = rebuilds - was;
			Check(Sys(x, 0).ties == 1 || Sys(x, (int)fsmp[x->id].size() / 2).ties == 1, "seat and hug there after 0.6 s");
			Run(10); const int stay = rebuilds - was - sit;
			Stand(x, c1); Run(4);
			return std::array{ sit, stay, rebuilds - was - sit - stay };
		};
		auto* n = Npc(0x105, { 0, 160, 0 }, { dress, scarf });
		auto c = cycle(n); Check(c == std::array{ 2, 0, 2 }, std::format("two pieces: {} for the sit, {} while seated, {} for the stand", c[0], c[1], c[2])); Check(Home(n), "clean");
		auto* m = Npc(0x106, { 0, 200, 0 }, { dress, pack }); const int again = Logged("applying again");
		c = cycle(m); Check(c[0] + c[1] + c[2] <= 4 && Logged("applying again") == again, std::format("a piece that is never found is not applied over and over ({} {} {})", c[0], c[1], c[2]));
		clothSwing = 30; const int resets0 = resetsDone;
		for (int i = 0; i < 4; ++i) cycle(n);
		Check(resetsDone == resets0 + 1, std::format("an outfit that always hangs far out is reset once, not every time ({})", resetsDone - resets0));
		clothSwing = 60; cycle(n); Check(resetsDone == resets0 + 2, "really caught: still reset"); clothSwing = 5;
		for (bool before : { false, true }) {
			Load3D(pc, { dress }); FirstPerson(pc, before); Run(1);
			for (int i = 0; i < 2; ++i) {
				const int first = firstRebuilds; c = cycle(pc);
				Check(Home(pc), "player: clean");
				std::cout << "        1st-person copy " << (before ? "first" : "last") << ": " << c[0] << " " << c[1] << " " << c[2] << ", of these on the 1st-person skeleton " << firstRebuilds - first << "\n";
				if (!before && direct) Check(c == std::array{ 1, 0, 1 }, "player: one rebuild to sit, one to stand");
			}
			// a save loads while seated, the 3D stays: the 1st-person copy must not hide that the visible one is on an old file
			Sit(pc, c1); Run(3); Msg(SKSE::MessagingInterface::kPreLoadGame); vm.calls.clear(); Msg(SKSE::MessagingInterface::kPostLoadGame); Run(15);
			bool seat = false; for (auto& i : fsmp[pc->id]) seat |= !i.first && i.sys.seat && i.sys.ties == 1;
			Check(seat, "player: right after a load while seated"); Stand(pc, c1); Run(6); Check(Home(pc), "player: clean");
		}
		// a piece whose only swap does not look like one on the 3rd-person skeleton (seen with a cape)
		Unequip(pc, dress); Load3D(pc, {}); pc->root1 = Skeleton(pc); Equip(pc, scarf); Equip(pc, dress);
		for (auto& i : fsmp[pc->id]) i.first = i.nif == scarf.xml;
		for (int i = 0; i < 2; ++i) {
			const int bad = Logged("swap failed"); const int was = rebuilds;
			pc->furniture = c1->id; pc->pos = c1->pos; pc->st.s = RE::SIT_SLEEP_STATE::kIsSitting; Pose(pc, true); Event(pc, c1, true); Run(8); const int sit = rebuilds - was; Stand(pc, c1); Run(4);
			Check(sit == 2 && rebuilds - was - sit == 2 && Logged("swap failed") == bad, std::format("player: cape taken as done ({} {})", sit, rebuilds - was - sit));
			Check(Home(pc), "player: cape and dress back home");
		}
		// one piece fails: the other one is not measured and rebuilt again
		{
			const int was = rebuilds, tries = Logged("a physics swap failed");
			pc->furniture = c1->id; pc->pos = c1->pos; pc->st.s = RE::SIT_SLEEP_STATE::kIsSitting; Pose(pc, true); refuse = 1; Event(pc, c1, true); Run(8);
			Check(refuse == 0 && rebuilds - was == 2 && Logged("a physics swap failed") == tries + 1, std::format("a retry redoes only the piece that failed ({} rebuilds)", rebuilds - was));
			Stand(pc, c1); Run(4); Check(Home(pc), "player: clean");
		}
		pc->inv.clear(); pc->invP.clear(); pc->root1.reset(); Load3D(pc, {}); Equip(pc, dress); pc->pos = {}; Pose(pc, false); Run(2);
	}

	std::cout << "12 soak: everything at random\n";
	std::mt19937 g(7); std::vector<RE::Actor*> who{ a, b, w, pc }; std::vector<RE::TESObjectREFR*> on(4, nullptr); std::vector<Outfit> wear{ dress, dress, robe, dress };
	std::vector<RE::TESObjectREFR*> chairs{ c1, MakeFurniture({ 300, 100, 0 }, [] { std::vector<Tri3> t; Box(t, {}, 20, 20, 20, 26); return t; }()), MakeFurniture({ -300, 100, 50 }, chair) };
	Unequip(b, pants);
	int wrong = 0, dirty = 0;
	for (int n = 0; n < 600; ++n) {
		const int k = g() % 4; auto* x = who[k];
		switch (g() % 7) {
		case 0: case 1: on[k] = chairs[g() % 3]; x->pos = on[k]->pos; x->furniture = on[k]->id; x->st.s = RE::SIT_SLEEP_STATE::kIsSitting; Pose(x, true); if (g() % 4) Event(x, on[k], true); break;
		case 2: case 3: if (on[k]) { Stand(x, on[k], g() % 4 != 0); on[k] = nullptr; } break;
		case 4: Unequip(x, wear[k]); wear[k] = g() % 2 ? dress : robe; Equip(x, wear[k]); break;
		case 5: Load3D(x, { wear[k] }); break;
		case 6: if (g() % 5 == 0) { Msg(SKSE::MessagingInterface::kPreLoadGame); vm.calls.clear(); for (int q = 0; q < 4; ++q) if (g() % 2) Load3D(who[q], { wear[q] }); Msg(SKSE::MessagingInterface::kPostLoadGame); } break;
		}
		for (int f = g() % 60; f--;) Frame();
		if (n % 30 == 29) {
			Run(15);
			for (int q = 0; q < 4; ++q) {
				const float want = on[q] == chairs[1] ? 26.f : on[q] == chairs[2] ? 84.f : 34.f;
				if (on[q] ? std::fabs(TopOver(Sys(who[q]), who[q]->pos) - want) > .3f : !Home(who[q])) { (on[q] ? wrong : dirty)++; if (mock::verbose) std::cout << "      !! " << n << " actor " << q << " want " << want << " got " << TopOver(Sys(who[q]), who[q]->pos) << "\n"; }
			}
		}
	}
	Check(wrong == 0, std::format("seated: right seat ({} wrong of up to 80)", wrong)); Check(dirty == 0, std::format("standing: clean ({} not)", dirty));
	if (direct) Check(renderErrors == 0 && standingSeen == 0, "cloth always drawn where FSMP put it");
	Check(Logged("a Settle job failed") == 0, "no internal errors");
	std::cout << passed << " passed, " << failed << " failed\n";
	return failed != 0;
}
