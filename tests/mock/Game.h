#pragma once
// The fake game around the mock: actors, furniture, frames, and FSMP's swap/reset rules (dhdtPapyrusFunctions.cpp 4.1.1).
#include <random>
namespace game
{
	inline int  failed = 0, passed = 0;
	inline void Check(bool ok, const std::string& what)
	{
		(ok ? passed : failed)++;
		std::cout << (ok ? "  ok    " : "  FAIL  ") << what << "\n";
	}

	struct System { std::string file; bool built = false; bool seat = false; std::vector<RE::NiPoint3> verts; int ties = 0; };
	struct Item { RE::NiPointer<RE::NiNode> node; std::string file, nif; System sys; bool first = false; };
	inline std::unordered_map<RE::FormID, std::vector<Item>> fsmp;
	inline int firstRebuilds = 0;      // on the 1st-person skeleton (nobody sees them)
	inline int rebuilds = 0, resetsDone = 0, renderErrors = 0, motionErrors = 0;
	inline bool  direct = !std::getenv("SETTLE_VM");  // FSMP's function can be called without the script engine
	inline int   heldFrames = 0;
	inline int   refuse = 0;           // the next swaps that fail

	inline int   directCalls = 0;
	inline int   standingSeen = 0;     // rebuilds on the script engine's threads: the game can draw the reference pose meanwhile
	inline bool  vmAfterSync = true;   // the script engine runs after FSMP's frame sync, right before drawing
	inline float clothSwing = 5;       // how far the simulated cloth is from its rest pose
	inline std::vector<std::string> composed;  // every generated file FSMP was asked to load

	inline System Build(Item& i)
	{
		System s;
		++rebuilds;
		s.file = i.file;
		auto t = RE::ReadData(i.file);
		if (!t) return s;
		if (i.file.find("gen\\") != std::string::npos) composed.push_back(*t);
		s.built = true;
		for (std::size_t p = 0; (p = t->find("bodyB=\"NPC L Thigh", p)) != std::string::npos; ++p) ++s.ties;
		if (t->find("name=\"SettleSeat\"") != std::string::npos) {
			auto* g = dynamic_cast<RE::BSDynamicTriShape*>(i.node->GetObjectByName("SettleSeat"));
			if (g) {
				s.seat = true;
				auto* v = static_cast<float*>(g->dt.dynamicData);
				auto* bone = g->rt.skinInstance->bones[0];
				for (std::uint32_t k = 0; k < g->dt.dataSize / 16; ++k) s.verts.push_back(bone->world * RE::NiPoint3{ v[k * 4], v[k * 4 + 1], v[k * 4 + 2] });
			}
		}
		return s;
	}
	inline bool SwapPhysicsFile(RE::FormID a, const std::string& o, const std::string& n)
	{
		if (refuse > 0 && refuse--) return false;
		for (auto& i : fsmp[a])
			if (i.file == o) {  // letter by letter, first match only
				i.file = n;
				i.sys = Build(i);
				firstRebuilds += i.first;
				// createOrUpdateSystem: reference pose, update, animated pose back, update
				if (auto* act = RE::TESForm::LookupByID<RE::Actor>(a); act && (i.first ? act->root1 : act->root)) {
					auto& root = i.first ? act->root1 : act->root;
					auto* pelvis = root->GetObjectByName("NPC Pelvis [Pelv]");
					const auto was = pelvis->local;
					RE::NiUpdateData d;
					pelvis->local.translate.z += 30;
					root->Update(d);
					pelvis->local = was;
					root->Update(d);
				}
				return true;
			}
		return false;
	}
	inline std::optional<bool> DirectSwap(RE::FormID a, const std::string& o, const std::string& n)
	{
		if (!direct || !RE::BSScript::Internal::VirtualMachine::GetSingleton()->hasScript) return std::nullopt;
		++directCalls;
		return SwapPhysicsFile(a, o, n);
	}
	inline const bool directSet = (mock::directSwap = DirectSwap, true);
	inline void ResetPhysics(RE::FormID a) { ++resetsDone; for (auto& i : fsmp[a]) i.sys = Build(i); }

	// ---- content
	inline RE::NiNode* Node(const char* n, RE::NiPoint3 p = {}) { auto* o = new RE::NiNode; o->name = n; o->local.translate = p; return o; }
	struct Outfit { std::string model, xml; std::vector<std::string> shapes; RE::TESObjectARMO* armo; };
	inline RE::FormID nextForm = 0x1000;
	inline Outfit MakeOutfit(const std::string& name, const std::string& xmlPath, const std::vector<std::string>& shapes)
	{
		Outfit o{ "armor\\" + name + ".nif", xmlPath, shapes, new RE::TESObjectARMO(nextForm++) };
		auto* arma = new RE::TESObjectARMA(nextForm++);
		arma->bipedModels[1].m = o.model;
		o.armo->armorAddons = { arma };
		static std::uint32_t slot = 1;
		o.armo->slots = slot;
		slot <<= 1;
		auto* root = Node(name.c_str());
		if (!xmlPath.empty()) {
			static std::list<std::string> keep;
			keep.push_back(xmlPath);
			root->marker = std::make_unique<RE::NiStringExtraData>(keep.back().c_str());
		}
		RE::BSModelDB::models[RE::LowerS(o.model)] = root;
		return o;
	}
	inline std::string Xml(const std::vector<std::string>& shapes, const std::string& bone = "Skirt1")
	{
		std::string s = "<?xml version=\"1.0\"?>\r\n<system>\r\n\t<bone-default><mass>1</mass></bone-default>\r\n\t<bone name=\"" + bone + "\"><mass>1.5</mass></bone>\r\n";
		for (auto& n : shapes) s += "\t<per-vertex-shape name=\"" + n + "\">\r\n\t\t<margin>0.1</margin>\r\n\t\t<tag>cloth</tag>\r\n\t\t<can-collide-with-tag>body</can-collide-with-tag>\r\n\t</per-vertex-shape>\r\n";
		return s + "</system>\r\n";
	}

	inline RE::NiNode* Skeleton(RE::Actor* a)
	{
		auto* r = Node("skeleton", a->pos);
		auto* n = Node("NPC Root [Root]");
		auto* p = Node("NPC Pelvis [Pelv]", { 0, 0, 36 });
		r->AttachChild(n);
		n->AttachChild(p);
		for (const char* s : { "L", "R" }) {
			auto* t = Node((s == "L"s ? "NPC L Thigh [LThg]" : "NPC R Thigh [RThg]"), { s == "L"s ? -6.f : 6.f, 0, 0 });
			p->AttachChild(t);
			t->AttachChild(Node((s == "L"s ? "NPC L Calf [LClf]" : "NPC R Calf [RClf]"), { 0, 3, -30 }));
		}
		return r;
	}
	inline void Pose(RE::Actor* a, bool seated)
	{
		for (const char* n : { "NPC L Calf [LClf]", "NPC R Calf [RClf]" }) a->root->GetObjectByName(n)->local.translate = seated ? RE::NiPoint3{ 0, 30, -3 } : RE::NiPoint3{ 0, 3, -30 };
		RE::NiUpdateData d;
		a->root->local.translate = a->pos;
		a->root->Update(d);
	}
	inline void AttachOutfit(RE::Actor* a, const Outfit& o)
	{
		auto* node = Node((o.model + " attached").c_str());
		RE::NiPointer<RE::NiNode> keep(node);
		for (auto& s : o.shapes) {
			auto* g = new RE::BSGeometry;
			g->name = s;
			g->rt.skinInstance = new RE::NiSkinInstance(1);
			node->AttachChild(g);
		}
		auto* cloth = Node("hdtSSEPhysics_AutoRename_Armor_1 Skirt1");
		node->AttachChild(cloth);
		a->root->AttachChild(node);
		Item i;
		i.node = keep;
		i.nif = i.file = o.xml;
		if (!o.xml.empty()) {
			i.sys = Build(i);
			fsmp[a->id].push_back(i);
		}
	}
	inline void Equip(RE::Actor* a, const Outfit& o)
	{
		a->inv.push_back({ o.armo, true });
		a->invP.push_back(&a->inv.back());
		if (a->root) AttachOutfit(a, o);
	}
	inline void Unequip(RE::Actor* a, const Outfit& o)
	{
		for (auto it = a->invP.begin(); it != a->invP.end(); ++it)
			if ((*it)->object == o.armo) { a->invP.erase(it); break; }
		auto& v = fsmp[a->id];
		for (std::size_t k = 0; k < v.size(); ++k)
			if (v[k].nif == o.xml && v[k].node->name == RE::BSFixedString(o.model + " attached")) { a->root->DetachChild(v[k].node.get()); v.erase(v.begin() + k); break; }
	}
	// The 1st-person copies of what an actor wears: tracked by FSMP, without physics of their own. a_before: found first.
	inline void FirstPerson(RE::Actor* a, bool a_before)
	{
		std::vector<Item> copies;
		a->root1 = Skeleton(a);
		for (auto& i : fsmp[a->id]) {
			Item c;
			c.node = RE::NiPointer<RE::NiNode>(Node("1st copy"));
			a->root1->AsNode()->AttachChild(c.node.get());
			c.nif = c.file = i.nif;
			c.first = true;
			copies.push_back(c);
		}
		RE::NiUpdateData d;
		a->root1->Update(d);
		auto& v = fsmp[a->id];
		v.insert(a_before ? v.begin() : v.end(), copies.begin(), copies.end());
	}
	inline void Load3D(RE::Actor* a, const std::vector<Outfit>& worn)
	{
		a->root = Skeleton(a);
		fsmp[a->id].clear();
		for (auto& o : worn) AttachOutfit(a, o);
		Pose(a, a->st.s == RE::SIT_SLEEP_STATE::kIsSitting);
	}
	template <class A = RE::Actor>
	A* MakeActor(RE::FormID id, RE::NiPoint3 pos, const std::vector<Outfit>& worn)
	{
		auto* a = new A(id);
		++a->refs;
		a->name = std::format("Actor{:X}", id);
		a->pos = pos;
		a->root = Skeleton(a);
		for (auto& o : worn) Equip(a, o);
		Pose(a, false);
		return a;
	}
	inline void SeatTemplate()
	{
		auto* r = Node("SettleSeat");
		for (std::uint32_t n : { 16u, 64u, 256u }) {
			auto* g = new RE::BSDynamicTriShape;
			g->name = "SettleSeat" + std::to_string(n);
			g->rt.skinInstance = new RE::NiSkinInstance(1);
			g->dt.dataSize = n * 48;
			g->dt.dynamicData = std::calloc(n * 3, 16);
			r->AttachChild(g);
		}
		RE::BSModelDB::models["settle\\settleseat.nif"] = r;
	}

	// a chair at a_pos: a box seat (top at a_height, half size a_half)
	using Tri3 = std::array<RE::NiPoint3, 3>;
	inline void Box(std::vector<Tri3>& t, RE::NiPoint3 c, float hx, float hy, float z0, float z1)
	{
		auto p = [&](int i) { return RE::NiPoint3{ c.x + (i & 1 ? hx : -hx), c.y + (i & 2 ? hy : -hy), i & 4 ? z1 : z0 }; };
		for (auto [a, b, d] : std::initializer_list<std::array<int, 3>>{ { 4, 5, 7 }, { 4, 7, 6 }, { 0, 3, 1 }, { 0, 2, 3 }, { 0, 1, 5 }, { 0, 5, 4 }, { 1, 3, 7 }, { 1, 7, 5 }, { 3, 2, 6 }, { 3, 6, 7 }, { 2, 0, 4 }, { 2, 4, 6 } }) t.push_back({ p(a), p(b), p(d) });
	}
	inline RE::TESObjectREFR* MakeFurniture(RE::NiPoint3 pos, const std::vector<Tri3>& tris)
	{
		auto* f = new RE::TESObjectREFR(nextForm++);
		++f->refs;
		f->pos = pos;
		f->base = new RE::TESFurniture(nextForm++);
		f->base->name = "Chair";
		f->root = Node("chair", pos);
		RE::NiUpdateData d;
		f->root->Update(d);
		if (tris.empty()) return f;
		auto* co = new RE::bhkNiCollisionObject;
		auto* rb = new RE::bhkRigidBody;
		co->body = RE::NiPointer<RE::bhkWorldObject>(rb);
		constexpr float k = 69.99125f;
		rb->hk.motion.motionState.transform.translation = RE::hkVector4(pos.x / k, pos.y / k, pos.z / k, 0);
		auto* cont = new RE::hkpShapeContainer;
		for (auto& t : tris) {
			auto* s = new RE::hkpShape;
			s->type = RE::hkpShapeType::kTriangle;
			for (int i = 0; i < 3; ++i) s->v[i] = RE::hkVector4(t[i].x / k, t[i].y / k, t[i].z / k, 0);
			cont->shapes.push_back(s);
		}
		auto* list = new RE::hkpShape;
		list->type = RE::hkpShapeType::kList;
		list->container = cont;
		rb->hk.shape = list;
		f->root->collisionObject = co;
		return f;
	}

	// ---- frames
	inline std::mt19937 rng{ 1 };
	inline std::unordered_map<RE::NiAVObject*, RE::NiTransform> written;
	inline void ForCloth(auto&& f)
	{
		for (auto& [id, items] : fsmp)
			if (auto* a = RE::TESForm::LookupByID<RE::Actor>(id); a && a->root)
				for (auto& i : items)
					if (auto* c = i.first ? nullptr : i.node->GetObjectByName("hdtSSEPhysics_AutoRename_Armor_1 Skirt1")) f(c);
	}
	inline void RunVM()
	{
		auto& vm = *RE::BSScript::Internal::VirtualMachine::GetSingleton();
		for (std::size_t n = vm.calls.size(); n--;) {
			auto c = std::move(vm.calls.front());
			vm.calls.pop_front();
			if (--c.due > 0) { vm.calls.push_back(std::move(c)); continue; }
			bool ok = true;
			if (c.fn == "SwapPhysicsFile") standingSeen += ok = SwapPhysicsFile(c.args.actor, c.args.a, c.args.b);
			else ResetPhysics(c.args.actor);
			if (c.cb) (*c.cb)(RE::BSScript::Variable{ ok });
		}
	}
	inline void Frame(double dt = 1.0 / 60)
	{
		std::chrono::fake_clock::t += std::chrono::nanoseconds((long long)(dt * 1e9));
		for (auto& [id, items] : fsmp)  // animation
			if (auto* a = RE::TESForm::LookupByID<RE::Actor>(id); a && a->root) { RE::NiUpdateData d; a->root->Update(d); if (a->root1) a->root1->Update(d); }
		if (!vmAfterSync) RunVM();
		std::vector<std::function<void()>> q;
		q.swap(SKSE::GetTaskInterface()->q);
		for (auto& f : q) f();
		if (mock::thunk) mock::thunk(nullptr);
		if (vmAfterSync) RunVM();
		// what is drawn: the cloth must be where FSMP put it
		// (or, frozen, exactly where it was on the thigh in the frame before)
		static std::unordered_map<RE::NiAVObject*, RE::NiPoint3> last;
		for (auto& [n, w] : written) {
			auto* top = n;
			while (top->parent) top = top->parent;
			auto* thigh = top->GetObjectByName("NPC L Thigh [LThg]");
			const auto on = thigh ? thigh->world.Invert() * n->world.translate : n->world.translate;
			const auto was = std::exchange(last[n], on);
			if (n->world.translate.GetDistance(w.translate) <= 1e-3f) continue;
			if (was.GetDistance(on) <= 1e-2f) ++heldFrames;
			else ++renderErrors;
		}
		for (auto& [id, items] : fsmp)  // nobody moves in these tests: the last frame's body must be where the body is
			if (auto* a = RE::TESForm::LookupByID<RE::Actor>(id); a && a->root)
				if (auto* p = a->root->GetObjectByName("NPC Pelvis [Pelv]"); p->previousWorld.translate.GetDistance(p->world.translate) > 1e-3f) ++motionErrors;
	}
	inline void Run(double seconds) { for (int i = 0; i < seconds * 60; ++i) Frame(); }

	// ---- questions
	inline int SettleNodes(RE::NiAVObject* o)
	{
		if (!o) return 0;
		int n = std::string_view(o->name.c_str()).starts_with("Settle") ? 1 : 0;
		if (auto* nd = o->AsNode()) for (auto& c : nd->children) n += SettleNodes(c.get());
		return n;
	}
	inline float TopOver(const System& s, RE::NiPoint3 p)  // height of the seat triangles over p, -1e9 = none
	{
		float best = -1e9f;
		for (std::size_t i = 0; i + 2 < s.verts.size(); i += 3) {
			auto &A = s.verts[i], &B = s.verts[i + 1], &C = s.verts[i + 2];
			const float d = (B.y - C.y) * (A.x - C.x) + (C.x - B.x) * (A.y - C.y);
			if (std::fabs(d) < 1e-3f) continue;
			const float l1 = ((B.y - C.y) * (p.x - C.x) + (C.x - B.x) * (p.y - C.y)) / d, l2 = ((C.y - A.y) * (p.x - C.x) + (A.x - C.x) * (p.y - C.y)) / d, l3 = 1 - l1 - l2;
			if (l1 < -1e-3f || l2 < -1e-3f || l3 < -1e-3f) continue;
			best = std::max(best, l1 * A.z + l2 * B.z + l3 * C.z);
		}
		return best;
	}
}
namespace mock
{
	void FsmpSync()
	{
		game::written.clear();
		std::uniform_real_distribution<float> u(-1, 1);
		game::ForCloth([&](RE::NiAVObject* c) { c->world = c->parent->world * c->local; c->world.translate.x += game::clothSwing + u(game::rng); game::written[c] = c->world; });
	}
}
