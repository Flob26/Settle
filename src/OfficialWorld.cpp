#include "OfficialWorld.h"

#include "FsmpCall.h"
#include "Hug.h"
#include "MainQueue.h"
#include "SeatMesh.h"
#include "SmpXml.h"

namespace settle::official
{
	namespace
	{
		constexpr const char* kMarker = "HDT Skinned Mesh Physics Object";
		constexpr const char* kTemplateNif = "Settle\\SettleSeat.nif";  // under meshes/
		constexpr const char* kGenDirOnDisk = "Data/SKSE/Plugins/Settle/gen";
		constexpr const char* kGenDirInData = "SKSE\\Plugins\\Settle\\gen\\";
		using smp::kSeatShape;

		struct TemplateSize
		{
			const char*   name;
			std::uint32_t tris;
		};
		constexpr TemplateSize kTemplates[] = { { "SettleSeat16", 16 }, { "SettleSeat64", 64 }, { "SettleSeat256", 256 } };

		// ---------------------------------------------------------------- small helpers

		std::string Lower(std::string s)
		{
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		// ---------------------------------------------------------------- [perf] timing (only with bHugDebug)
		using PerfClock = std::chrono::steady_clock;
		struct PerfEvent
		{
			PerfClock::time_point t;
			std::string           what;
		};
		std::deque<PerfEvent>  g_perf;
		bool                   g_perfLog = false;  // [perf] lines only with bHugDebug
		PerfClock::time_point g_lastFrame{};

		double Ms(PerfClock::time_point a_from, PerfClock::time_point a_to)
		{
			return std::chrono::duration<double, std::milli>(a_to - a_from).count();
		}
		void PerfNote(std::string a_what)
		{
			if (!g_perfLog) {
				return;
			}
			g_perf.push_back({ PerfClock::now(), std::move(a_what) });
			while (g_perf.size() > 64) {
				g_perf.pop_front();
			}
		}
		struct Span
		{
			double&               acc;
			PerfClock::time_point t0 = PerfClock::now();
			~Span() { acc += Ms(t0, PerfClock::now()); }
		};
		template <class F>
		decltype(auto) Timed(double& a_acc, F&& a_f)
		{
			Span s{ a_acc };
			return a_f();
		}
		// every frame: a frame of 50 ms or more is logged with the Settle work done just before it
		void PerfFrame()
		{
			const auto now = PerfClock::now();
			if (g_lastFrame != PerfClock::time_point{}) {
				const double dt = Ms(g_lastFrame, now);
				if (g_perfLog && dt >= 50.0 && dt < 5000.0) {
					std::string recent;
					for (const auto& e : g_perf) {
						const double ago = Ms(e.t, now);
						if (ago <= dt + 100.0) {
							recent += std::format(" | {:.0f} ms ago: {}", ago, e.what);
						}
					}
					SKSE::log::info("[perf] frame took {:.0f} ms{}", dt, recent.empty() ? std::string(" (no Settle work in it)") : recent);
				}
			}
			g_lastFrame = now;
		}

		std::string FindMarker(RE::NiAVObject* a_obj)
		{
			if (!a_obj) {
				return {};
			}
			if (auto* ed = a_obj->GetExtraData<RE::NiStringExtraData>(kMarker); ed && ed->value) {
				return ed->value;
			}
			if (auto* node = a_obj->AsNode()) {
				for (auto& child : node->GetChildren()) {
					if (auto s = FindMarker(child.get()); !s.empty()) {
						return s;
					}
				}
			}
			return {};
		}

		// A Data-relative file through the game's resource system (loose files, BSAs, MO2's virtual folder), like FSMP's readAllFile().
		std::optional<std::string> ReadThroughGame(const std::string& a_dataPath)
		{
			RE::BSResourceNiBinaryStream stream(a_dataPath.c_str());
			if (!stream.good() || !stream.stream) {
				return std::nullopt;
			}
			std::string text;
			text.resize(stream.stream->totalSize);
			stream.read(text.data(), static_cast<std::uint32_t>(text.size()));
			return text;
		}

		// ---------------------------------------------------------------- off switch
		// Without DynamicHDT.pex (or with an FSMP too old for it) no physics file can be swapped. Calling a script that
		// is not there again and again is also the one thing the crash report from a 1.5.97 user had in common with it, so
		// Settle stops for the session instead: one line in the log, one message in the game.
		bool        g_off = false;
		std::string g_notice;  // shown once in the game's corner

		bool        g_loading = false;  // the old game is being put away: a refused call means nothing then
		int         g_refused = 0;      // script calls in a row that could not even be sent

		void DropEverything();

		void TurnOff(const char* a_log, const char* a_notice)
		{
			if (g_off) {
				return;
			}
			g_off = true;
			g_notice = a_notice;
			SKSE::log::error("{} Settle is OFF until the game is restarted.", a_log);
			mainq::Post([]() { DropEverything(); });
		}

		// Whether a DynamicHDT call was taken by the script engine. Two refusals in a row: it is not going to work.
		bool Called(bool a_ok, const char* a_function)
		{
			if (a_ok) {
				g_refused = 0;
			} else if (!g_loading) {
				SKSE::log::error("DynamicHDT.{} could not be called", a_function);
				if (++g_refused >= 2) {
					TurnOff("Faster HDT-SMP's DynamicHDT script does not answer (missing, or overwritten by an older one?).",
						"Settle is off: Faster HDT-SMP's DynamicHDT script is missing or too old.");
				}
			}
			return a_ok;
		}

		// ---------------------------------------------------------------- what the actor wears

		// The armor the actor wears. One pass over the inventory's changed entries, where everything worn is listed.
		// (Actor::GetWornArmor copies the whole inventory for every slot it is asked about: 32 slots, twice per change and
		// twice a second for riders in 2.0.1.)
		std::vector<RE::TESObjectARMO*> WornArmor(RE::Actor* a_actor)
		{
			std::vector<RE::TESObjectARMO*> out;
			auto* changes = a_actor ? a_actor->GetInventoryChanges() : nullptr;
			if (!changes || !changes->entryList) {
				return out;
			}
			for (auto* entry : *changes->entryList) {
				auto* object = entry ? entry->object : nullptr;
				auto* armo = object ? object->As<RE::TESObjectARMO>() : nullptr;
				if (armo && entry->IsWorn() && std::ranges::find(out, armo) == out.end()) {
					out.push_back(armo);
				}
			}
			std::ranges::sort(out, {}, [](const RE::TESObjectARMO* a) { return a->GetFormID(); });
			return out;
		}

		std::vector<RE::FormID> FormIDs(const std::vector<RE::TESObjectARMO*>& a_armor)
		{
			std::vector<RE::FormID> out;
			for (const auto* a : a_armor) {
				out.push_back(a->GetFormID());
			}
			return out;
		}

		// The physics path a worn model names, exactly as written in its NIF (= the path FSMP stored); empty for models
		// without physics. FSMP reads the marker from the armor model before the engine attaches it, so it is not on the
		// actor's 3D: the NIF is loaded once here and the answer kept.
		std::unordered_map<std::string, std::string> g_modelPhysics;  // by lower-case model path; cleared on a save load

		const std::string& ModelPhysics(const char* a_model)
		{
			static const std::string none;
			auto                     key = Lower(a_model);
			if (auto it = g_modelPhysics.find(key); it != g_modelPhysics.end()) {
				return it->second;
			}
			RE::NiPointer<RE::NiNode>             root;
			const RE::BSModelDB::DBTraits::ArgsType args{};
			if (RE::BSModelDB::Demand(a_model, root, args) != RE::BSResource::ErrorCode::kNone || !root) {
				return none;
			}
			return g_modelPhysics.emplace(std::move(key), FindMarker(root.get())).first->second;
		}

		struct WornPhysics
		{
			std::string path;
			int         copies = 1;  // worn pieces that name the same file
		};

		std::vector<WornPhysics> WornPhysicsPaths(RE::Actor* a_actor, const std::vector<RE::TESObjectARMO*>& a_armor)
		{
			std::vector<WornPhysics> out;
			auto* base = a_actor ? a_actor->GetActorBase() : nullptr;
			if (!base) {
				return out;
			}
			const auto sex = base->GetSex() == RE::SEX::kFemale ? RE::SEX::kFemale : RE::SEX::kMale;
			const auto other = sex == RE::SEX::kFemale ? RE::SEX::kMale : RE::SEX::kFemale;
			auto* race = a_actor->GetRace();
			for (auto* armo : a_armor) {
				for (auto* arma : armo->armorAddons) {
					if (!arma || (race && !arma->IsValidRace(race))) {
						continue;
					}
					const char* model = arma->bipedModels[sex].GetModel();
					if (!model || !*model) {
						model = arma->bipedModels[other].GetModel();
					}
					if (!model || !*model) {
						continue;
					}
					const auto& path = ModelPhysics(model);
					if (path.empty()) {
						continue;
					}
					if (auto it = std::ranges::find(out, path, &WornPhysics::path); it != out.end()) {
						++it->copies;
					} else {
						out.push_back({ path, 1 });
					}
				}
			}
			return out;
		}

		// ---------------------------------------------------------------- the physics files

		struct Physics
		{
			std::string text;
			smp::Model  model;
		};

		struct CachedPhysics
		{
			std::shared_ptr<const Physics> physics;
			PerfClock::time_point          at;
		};
		std::unordered_map<std::string, CachedPhysics> g_physics;  // by lower-case path

		// An outfit's physics file, read and parsed. Kept for 30 s: sitting down needs it three times (seat, hug, freeze),
		// and a room of guests in the same outfit shares it. nullptr if it is not a readable physics file.
		std::shared_ptr<const Physics> LoadPhysics(const std::string& a_path)
		{
			const auto now = PerfClock::now();
			std::erase_if(g_physics, [&](const auto& kv) { return now - kv.second.at > std::chrono::seconds(30); });
			const auto key = Lower(a_path);
			if (auto it = g_physics.find(key); it != g_physics.end()) {
				return it->second.physics;
			}
			std::shared_ptr<const Physics> result;
			if (auto text = ReadThroughGame(a_path)) {
				auto p = std::make_shared<Physics>();
				p->text = std::move(*text);
				p->model = smp::Parse(p->text);
				if (p->model.patterns) {
					SKSE::log::info("    '{}' uses FSMP <pattern> macros: the bones they make are not tied to the legs", a_path);
				}
				if (p->model.ok) {
					result = std::move(p);
				}
			}
			g_physics[key] = { result, now };
			return result;
		}

		// Is a_what the object a_root or somewhere below it? (By address: a_what may be long gone from the scene.)
		bool Contains(RE::NiAVObject* a_root, const RE::NiAVObject* a_what, int a_depth = 0)
		{
			if (!a_root || a_depth > 256) {
				return false;
			}
			if (a_root == a_what) {
				return true;
			}
			if (auto* node = a_root->AsNode()) {
				for (auto& child : node->GetChildren()) {
					if (Contains(child.get(), a_what, a_depth + 1)) {
						return true;
					}
				}
			}
			return false;
		}

		// Where a worn item hangs in the actor's 3D: the nodes that hold the shapes its physics file names, best match
		// first, at most a_want of them, each with one of those shapes. Another worn item can use the same shape names
		// ("Skirt"), and a file shared by several outfits also names shapes this one does not have.
		std::vector<RE::NiAVObject*> FindItem(RE::NiAVObject* a_root, const smp::Model& a_model, std::size_t a_want, const std::vector<RE::NiNode*>& a_taken)
		{
			struct Place
			{
				RE::NiNode*                     parent;
				RE::NiAVObject*                 shape;
				std::unordered_set<std::string> names;
				bool                            taken;
			};
			std::unordered_set<std::string> wanted;
			for (const auto& sh : a_model.shapes) {
				if (!sh.name.empty() && !sh.name.starts_with("Settle")) {
					wanted.insert(Lower(sh.name));
				}
			}
			std::vector<Place> places;
			auto walk = [&](auto& self, RE::NiAVObject* a_obj, int a_depth) -> void {
				if (!a_obj || a_depth > 256) {
					return;
				}
				if (auto* node = a_obj->AsNode()) {
					for (auto& child : node->GetChildren()) {
						self(self, child.get(), a_depth + 1);
					}
					return;
				}
				if (!a_obj->parent || !a_obj->AsGeometry() || !a_obj->name.c_str()) {
					return;
				}
				auto name = Lower(a_obj->name.c_str());
				if (!wanted.contains(name)) {
					return;
				}
				auto it = std::ranges::find(places, a_obj->parent, &Place::parent);
				if (it == places.end()) {
					places.push_back({ a_obj->parent, a_obj, {}, std::ranges::find(a_taken, a_obj->parent) != a_taken.end() });
					it = std::prev(places.end());
				}
				it->names.insert(std::move(name));
			};
			walk(walk, a_root, 0);
			std::ranges::stable_sort(places, [](const Place& a, const Place& b) {
				return a.names.size() != b.names.size() ? a.names.size() > b.names.size() : a.taken < b.taken;
			});
			std::vector<RE::NiAVObject*> out;
			for (const auto& p : places) {
				if (out.size() < a_want) {
					out.push_back(p.shape);
				}
			}
			return out;
		}

		// ---------------------------------------------------------------- the seat mesh

		RE::NiPointer<RE::NiNode> g_templates;

		RE::BSDynamicTriShape* Template(std::uint32_t a_tris, std::uint32_t& a_capacity)
		{
			if (!g_templates) {
				RE::NiPointer<RE::NiNode> root;
				const RE::BSModelDB::DBTraits::ArgsType args{};
				if (RE::BSModelDB::Demand(kTemplateNif, root, args) != RE::BSResource::ErrorCode::kNone || !root) {
					return nullptr;
				}
				g_templates = root;
			}
			for (const auto& t : kTemplates) {
				if (t.tris >= a_tris || &t == &kTemplates[std::size(kTemplates) - 1]) {
					auto* obj = g_templates->GetObjectByName(t.name);
					a_capacity = t.tris;
					return obj ? ::netimmerse_cast<RE::BSDynamicTriShape*>(obj) : nullptr;
				}
			}
			return nullptr;
		}

		// A hidden clone of the template holding a_tris triangles (positions in the anchor's space), skinned to a_anchor.
		RE::NiPointer<RE::BSDynamicTriShape> MakeSeat(RE::NiNode* a_anchor, std::vector<RE::NiPoint3> a_soup, const char* a_name = kSeatShape)
		{
			std::uint32_t capacity = 0;
			// more than the biggest template holds: keep what is nearest to the actor (2.0.1 kept the first ones in the
			// furniture's own order, which could leave out the part the actor sits on)
			if (const auto left = seat::KeepNearest(a_soup, kTemplates[std::size(kTemplates) - 1].tris, {})) {
				SKSE::log::info("    furniture has {} more triangles than the seat holds: the farthest are left out", left);
			}
			const auto tris = static_cast<std::uint32_t>(a_soup.size() / 3);
			auto* tmpl = Template(tris, capacity);
			if (!tmpl) {
				SKSE::log::error("    seat template meshes\\{} missing or broken: is Settle installed completely?", kTemplateNif);
				return {};
			}
			auto* clone = ::netimmerse_cast<RE::BSDynamicTriShape*>(tmpl->Clone());
			if (!clone) {
				SKSE::log::error("    cloning the seat template failed");
				return {};
			}
			RE::NiPointer<RE::BSDynamicTriShape> seat(clone);
			seat->name = a_name;

			auto& geo = seat->GetGeometryRuntimeData();
			auto* skin = geo.skinInstance.get();
			if (!skin || !skin->bones || !skin->boneWorldTransforms || tmpl->GetGeometryRuntimeData().skinInstance.get() == skin) {
				SKSE::log::error("    seat clone has no own skin instance");
				return {};
			}
			skin->bones[0] = a_anchor;
			skin->boneWorldTransforms[0] = &a_anchor->world;
			skin->rootParent = a_anchor;

			auto& dyn = seat->GetDynamicTrishapeRuntimeData();
			const auto& tdyn = tmpl->GetDynamicTrishapeRuntimeData();
			if (!dyn.dynamicData || dyn.dataSize < capacity * 3 * 16) {
				SKSE::log::error("    seat clone has no dynamic vertex data ({} bytes)", dyn.dataSize);
				return {};
			}
			if (dyn.dynamicData == tdyn.dynamicData) {
				// the clone shares the template's buffer: give it its own (game heap, freed with the object)
				auto* own = RE::malloc(dyn.dataSize);
				if (!own) {
					return {};
				}
				std::memcpy(own, tdyn.dynamicData, dyn.dataSize);
				dyn.dynamicData = own;
				SKSE::log::info("    seat clone shared the template's vertex buffer; gave it its own");
			}

			// unused template triangles: 0.01-unit triangles parked 60 units under the lowest seat point (under the floor)
			RE::NiPoint3 lo{ 0, 0, std::numeric_limits<float>::max() }, sum{};
			for (const auto& p : a_soup) {
				lo.z = std::min(lo.z, p.z);
				sum += p;
			}
			const auto center = a_soup.empty() ? RE::NiPoint3{} : sum / static_cast<float>(a_soup.size());
			const RE::NiPoint3 park{ center.x, center.y, lo.z - 60.0f };
			{
				RE::BSSpinLockGuard guard(dyn.lock);
				auto* v = static_cast<float*>(dyn.dynamicData);
				const auto used = std::min(tris, capacity);
				for (std::uint32_t i = 0; i < capacity * 3; ++i) {
					RE::NiPoint3 p;
					if (i < used * 3) {
						p = a_soup[i];
					} else {
						p = park;
						if (i % 3 == 1) {
							p.x += 0.01f;
						} else if (i % 3 == 2) {
							p.y += 0.01f;
						}
					}
					v[i * 4 + 0] = p.x;
					v[i * 4 + 1] = p.y;
					v[i * 4 + 2] = p.z;
				}
			}
			seat->SetAppCulled(true);
			return seat;
		}

		// ---------------------------------------------------------------- no flash while FSMP rebuilds

		bool Differs(const RE::NiTransform& a, const RE::NiTransform& b)
		{
			if (a.translate.GetDistance(b.translate) > 0.01f) {
				return true;
			}
			for (int i = 0; i < 3; ++i) {
				for (int j = 0; j < 3; ++j) {
					if (std::fabs(a.rotate.entry[i][j] - b.rotate.entry[i][j]) > 0.001f) {
						return true;
					}
				}
			}
			return false;
		}

		// FSMP rebuilds an outfit inside SwapPhysicsFile (createOrUpdateSystem): it puts the whole skeleton into the
		// reference pose, updates it, reads the outfit, puts the animated pose back and updates it again. Two things are
		// not put back: the simulated bones (cloth, hair) stay in their rest pose until FSMP's next frame sync, and every
		// node's previousWorld (what motion vectors, so TAA / DLSS / motion blur, are made from) is the reference pose.
		// Settle makes that call right before the frame is drawn, so it keeps both and puts them back itself.
		class KeepShown
		{
		public:
			explicit KeepShown(RE::Actor* a_actor)
			{
				auto* third = a_actor->Get3D(false);
				Add(third);
				// a mark on the 3rd-person skeleton: an empty node of Settle's own, put out of place. Updating the skeleton (the
				// first thing a rebuild does) puts it right.
				if (auto* npcRoot = third ? third->GetObjectByName("NPC Root [Root]") : nullptr; npcRoot && npcRoot->AsNode()) {
					if (mark.reset(RE::NiNode::Create(0)); mark) {
						mark->name = "SettleMark";
						parent.reset(npcRoot->AsNode());
						parent->AttachChild(mark.get(), true);
						mark->world.translate.z = kOutOfPlace;
					}
				}
				if (auto* first = a_actor->Get3D(true); first != third) {
					Add(first);  // the player's 1st-person skeleton
				}
			}
			~KeepShown()
			{
				if (mark && mark->parent == parent.get()) {
					parent->DetachChild(mark.get());
				}
			}
			KeepShown(const KeepShown&) = delete;
			KeepShown& operator=(const KeepShown&) = delete;
			// Whether FSMP has just rebuilt an item on the 3rd-person skeleton.
			bool ThirdRebuilt() const { return mark && mark->world.translate.z != kOutOfPlace; }
			void PutBack()
			{
				for (auto& n : nodes) {
					n.node->world = n.world;
					n.node->previousWorld = n.previous;
				}
			}

		private:
			struct Node
			{
				RE::NiPointer<RE::NiAVObject> node;
				RE::NiTransform               world, previous;
			};

			void Add(RE::NiAVObject* a_obj, int a_depth = 0)
			{
				if (!a_obj || a_depth > 256) {
					return;
				}
				nodes.push_back({ RE::NiPointer<RE::NiAVObject>(a_obj), a_obj->world, a_obj->previousWorld });
				if (auto* node = a_obj->AsNode()) {
					for (auto& child : node->GetChildren()) {
						Add(child.get(), a_depth + 1);
					}
				}
			}

			std::vector<Node> nodes;
			static constexpr float    kOutOfPlace = -1.0e6f;
			RE::NiPointer<RE::NiNode> mark, parent;
		};

		// How far the actor's simulated bones hang from where their rest pose would put them on the body as it is now.
		float RestGap(RE::NiAVObject* a_obj, const RE::NiTransform& a_restParent, bool a_simulated, int a_depth = 0)
		{
			auto* node = a_obj && a_depth <= 256 ? a_obj->AsNode() : nullptr;
			if (!node) {
				return 0.0f;
			}
			float most = 0.0f;
			for (auto& child : node->GetChildren()) {
				if (!child || !child->AsNode()) {
					continue;
				}
				const bool simulated = a_simulated || Differs(node->world * child->local, child->world);
				const auto rest = simulated ? a_restParent * child->local : child->world;
				if (simulated) {
					most = std::max(most, rest.translate.GetDistance(child->world.translate));
				}
				most = std::max(most, RestGap(child.get(), rest, simulated, a_depth + 1));
			}
			return most;
		}

		// ---------------------------------------------------------------- DynamicHDT

		// A swap's answer: done or not, and whether it is known to have been the actor's 3rd-person skeleton.
		using Then = std::function<void(bool a_ok, bool a_third)>;

		class SwapCallback final : public RE::BSScript::IStackCallbackFunctor
		{
		public:
			explicit SwapCallback(Then a_then) : then(std::move(a_then)) {}
			void operator()(RE::BSScript::Variable a_result) override
			{
				const bool ok = a_result.IsBool() && a_result.GetBool();
				auto fn = then;
				mainq::Post([fn, ok]() { fn(ok, false); });
			}
			void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

		private:
			Then then;
		};

		// Generated files nobody has opened yet. The first read of a new file is slow (virus scanner, MO2's virtual folder:
		// about 5 ms on the test PC, more than the rest of FSMP's rebuild), so it is done once on a thread before FSMP
		// reads it on the main thread. By path; true = ready.
		std::unordered_map<std::string, std::shared_ptr<std::atomic<bool>>> g_reading;

		void ReadAhead(const std::string& a_dataPath, const std::filesystem::path& a_file)
		{
			auto ready = std::make_shared<std::atomic<bool>>(false);
			g_reading.insert_or_assign(a_dataPath, ready);
			auto read = [ready, a_file]() {
				std::ifstream in(a_file, std::ios::binary);
				char          buffer[4096];
				while (in.read(buffer, sizeof(buffer))) {}
				*ready = true;
			};
#ifdef SETTLE_TESTS
			read();
#else
			try {
				std::thread(read).detach();
			} catch (const std::exception&) {
				*ready = true;
			}
#endif
		}

		// Swaps wait here and are made in order, one per frame: each is one rebuild on the main thread (3 to 4 ms).
		struct WaitingSwap
		{
			RE::FormID                id;
			std::string               from, to;
			Then                      then;
			PerfClock::time_point     since;
		};
		std::deque<WaitingSwap> g_swaps;

		// DynamicHDT.psc: bool SwapPhysicsFile(Actor on_actor, String old, String new, Bool persist, Bool verbose_log)
		// False: not sent, a_swap.then is still there to be called.
		bool SwapNow(RE::Actor* a_actor, WaitingSwap& a_swap)
		{
			{
				const auto t0 = PerfClock::now();
				KeepShown  shown(a_actor);
				if (const auto ok = fsmp::SwapPhysicsFile(a_actor, a_swap.from, a_swap.to)) {
					const bool third = *ok && shown.ThirdRebuilt();
					shown.PutBack();
					if (*ok) {
						const double ms = Ms(t0, PerfClock::now());
						if (g_perfLog) {
							SKSE::log::info("[perf] {:08X} FSMP's rebuild {:.1f} ms", a_swap.id, ms);
							if (!third) {
								SKSE::log::info("[perf] {:08X} not seen on the 3rd-person skeleton: '{}'", a_swap.id, a_swap.from);
							}
						}
						PerfNote(std::format("{:08X} FSMP's rebuild {:.1f} ms", a_swap.id, ms));
					}
					mainq::Post([then = std::move(a_swap.then), ok = *ok, third]() { then(ok, third); });
					return true;
				}
			}
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm) {
				return false;
			}
			auto* args = RE::MakeFunctionArguments(std::move(a_actor), RE::BSFixedString(a_swap.from.c_str()), RE::BSFixedString(a_swap.to.c_str()), false, false);
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb(new SwapCallback(a_swap.then));
			return Called(vm->DispatchStaticCall("DynamicHDT", "SwapPhysicsFile", args, cb), "SwapPhysicsFile");
		}

		// Every frame.
		void NextSwap()
		{
			if (g_off || g_swaps.empty()) {
				return;
			}
			auto& front = g_swaps.front();
			if (auto r = g_reading.find(front.to); r != g_reading.end()) {
				if (!*r->second && PerfClock::now() - front.since < std::chrono::seconds(1)) {
					return;
				}
				g_reading.erase(r);
			}
			auto swap = std::move(front);
			g_swaps.pop_front();
			auto* actor = RE::TESForm::LookupByID<RE::Actor>(swap.id);
			if (!actor || !SwapNow(actor, swap)) {
				swap.then(false, false);
			}
		}

		bool SwapOnce(RE::Actor* a_actor, const std::string& a_old, const std::string& a_new, Then a_then)
		{
			if (!a_actor || g_off) {
				return false;
			}
			g_swaps.push_back({ a_actor->GetFormID(), a_old, a_new, std::move(a_then), PerfClock::now() });
			return true;
		}

		// FSMP tracks the player's worn items twice: on the 3rd-person and on the 1st-person skeleton (both owned by
		// the player). SwapPhysicsFile stops at the FIRST skeleton with a matching item (dhdtPapyrusFunctions.cpp,
		// SwapPhysicsFileImpl), and which one comes first depends on load order of the skeletons: after loading a save
		// the 1st-person copy can come first, so the visible 3rd-person item kept its old file (riding: ground plane
		// still there; sitting: no seat). So the swap is repeated until no item with the old path is left (the next call
		// returns false), at most a_max times. a_then gets the first call's result.
		// It also stops at the first matching ITEM, so for anyone wearing several pieces that share one file the swap is
		// repeated once per piece.
		// The repeats run a few frames later; if a newer swap of the same item started meanwhile (a_latest returns the
		// item's path Settle wants now), the lagging skeleton is moved straight to that path instead, so both
		// skeletons always end on the newest file.
		// FSMP itself never builds physics for the 1st-person skeleton; a swap there is a full rebuild nobody sees. So a
		// swap from the outfit's own file stops once every piece on the 3rd-person skeleton has it, and the 1st-person copy
		// stays on its own file. A 1st-person copy that did get a Settle file (it came first) is found when that is left.
		using Latest = std::function<std::string()>;

		struct Repeat
		{
			RE::FormID                id;
			std::string               from, to;
			int                       max;         // at most this many swaps
			int                       copies;      // pieces to change on the 3rd-person skeleton
			bool                      own;         // from the outfit's own file
			bool                      doubt;       // FSMP may still run another file on the 3rd-person skeleton (see Apply, item.uncertain)
			Latest                    latest;
			std::function<void(bool)> then;
			int                       done = 0, thirds = 0;
		};
		bool g_thirdSeen = false;  // which skeleton a swap changed can be told in this game

		void SwapRest(std::shared_ptr<Repeat> r);

		void SwapAnswered(std::shared_ptr<Repeat> r, bool ok, bool third)
		{
			if (ok) {
				++r->done;
				r->thirds += third;
				g_thirdSeen |= third;
				if (r->done > 1) {
					SKSE::log::info("    {:08X}: '{}' -> '{}': also swapped on another piece or skeleton ({})", r->id, r->from, r->to, r->done);
				}
			}
			// The visible piece may be on a file confirmed earlier: then a swap that only reached the 1st-person copy is not
			// the answer. Without that doubt a swap FSMP accepted counts, whichever skeleton it seems to have been on.
			const bool open = r->doubt && r->id == 0x14 && r->own && g_thirdSeen && r->done > 0 && r->thirds == 0;
			const bool more = ok && r->done < r->max && !(r->own && r->thirds >= r->copies);
			if (r->then && !(open && more)) {
				std::exchange(r->then, nullptr)(r->done > 0 && !open);
			}
			if (more) {
				SwapRest(std::move(r));
			}
		}

		void SwapRest(std::shared_ptr<Repeat> r)
		{
			auto* actor = RE::TESForm::LookupByID<RE::Actor>(r->id);
			bool  go = actor != nullptr;
			if (go && r->latest) {
				auto now = r->latest();
				if (!now.empty() && Lower(now) != Lower(r->to)) {
					if (Lower(now) == Lower(r->from)) {
						go = false;  // the item went back to the old path: a skeleton still on it is already right
					} else {
						SKSE::log::info("    {:08X}: '{}' -> '{}' became '{}' -> '{}' (a newer swap started)", r->id, r->from, r->to, r->from, now);
						r->to = std::move(now);
					}
				}
			}
			if (!go || !SwapOnce(actor, r->from, r->to, [r](bool ok, bool third) { SwapAnswered(r, ok, third); })) {
				if (r->then) {
					std::exchange(r->then, nullptr)(true);  // superseded: the newer swap has its own answer
				}
			}
		}

		bool Swap(RE::Actor* a_actor, const std::string& a_old, const std::string& a_new, bool a_own, std::function<void(bool)> a_then, Latest a_latest, int a_copies, bool a_doubt = false)
		{
			if (!a_actor) {
				return false;
			}
			const auto id = a_actor->GetFormID();
			const auto t0 = PerfClock::now();
			PerfNote(std::format("{:08X} swap sent", id));
			const int max = id == 0x14 ? std::max(3, a_copies * 2 + 1) : a_copies;  // the player: also the 1st-person skeleton
			auto      r = std::make_shared<Repeat>(Repeat{ id, a_old, a_new, max, a_copies, a_own, a_doubt, std::move(a_latest), std::move(a_then) });
			return SwapOnce(a_actor, a_old, a_new, [id, t0, r](bool ok, bool third) {
				const double ms = Ms(t0, PerfClock::now());
				if (g_perfLog) {
					SKSE::log::info("[perf] {:08X} FSMP answered the swap after {:.0f} ms ({})", id, ms, ok ? "ok" : "failed");
				}
				PerfNote(std::format("{:08X} swap answered after {:.0f} ms", id, ms));
				SwapAnswered(r, ok, third);
			});
		}



		// Writes a generated physics file (named by its content, so identical copies are written once). Returns its
		// Data-relative path, or "".
		std::string WriteGenerated(const std::string& a_text)
		{
			static std::unordered_set<std::string> written;
			const auto name = std::format("settle_{:016X}.xml", std::hash<std::string>{}(a_text));
			const auto dataPath = std::string(kGenDirInData) + name;
			if (written.contains(name)) {
				return dataPath;
			}
			std::error_code ec;
			std::filesystem::create_directories(kGenDirOnDisk, ec);
			std::ofstream out(std::filesystem::path(kGenDirOnDisk) / name, std::ios::binary | std::ios::trunc);
			out << a_text;
			if (!out) {
				SKSE::log::error("    could not write {}/{}", kGenDirOnDisk, name);
				return {};
			}
			out.close();
			written.insert(name);
			ReadAhead(dataPath, std::filesystem::path(kGenDirOnDisk) / name);
			return dataPath;
		}

		// XML bone name -> the actor's node. FSMP merges an outfit's own nodes into the skeleton renamed
		// "hdtSSEPhysics_AutoRename_<...> <original name>".
		class NodeIndex
		{
		public:
			explicit NodeIndex(RE::NiAVObject* a_root) : root(a_root) { Walk(a_root, 0); }
			// FSMP's getRenamedBone: the renamed (merged, physics-driven) node wins over any node with the plain name
			RE::NiAVObject* Find(const std::string& a_name) const
			{
				if (auto it = renamed.find(a_name); it != renamed.end()) {
					return it->second;
				}
				return root ? root->GetObjectByName(RE::BSFixedString(a_name.c_str())) : nullptr;
			}
			std::size_t RenamedCount() const { return renamed.size(); }

		private:
			void Walk(RE::NiAVObject* a_obj, int a_depth)
			{
				if (!a_obj || a_depth > 256) {
					return;
				}
				const std::string_view n = a_obj->name.c_str();
				if (n.starts_with("hdtSSEPhysics_AutoRename")) {
					if (const auto sp = n.find(' '); sp != std::string_view::npos) {
						renamed.try_emplace(std::string(n.substr(sp + 1)), a_obj);
					}
				}
				if (auto* node = a_obj->AsNode()) {
					for (auto& child : node->GetChildren()) {
						Walk(child.get(), a_depth + 1);
					}
				}
			}
			RE::NiAVObject*                                  root;
			std::unordered_map<std::string, RE::NiAVObject*> renamed;
		};

		// The outfit's body colliders: per-triangle shapes (not ground) whose mesh on the actor is skinned only to
		// kinematic bones (no simulated cloth bone), i.e. the invisible body proxy the cloth rests on.
		std::vector<std::string> BodyShapes(const smp::Model& a_model, RE::NiAVObject* a_item, RE::NiAVObject* a_root3D)
		{
			std::vector<std::string> out;
			for (const auto& sh : a_model.shapes) {
				if (sh.kind != "per-triangle-shape" || sh.name.starts_with("Settle") || sh.Ground()) {
					continue;
				}
				// the item's own mesh first: another worn item can have a shape of the same name
				const RE::BSFixedString name(sh.name.c_str());
				auto*                   geom = a_item ? a_item->GetObjectByName(name) : nullptr;
				if (!geom) {
					geom = a_root3D ? a_root3D->GetObjectByName(name) : nullptr;
				}
				geom = geom ? geom->AsGeometry() : nullptr;
				auto* skin = geom ? geom->AsGeometry()->GetGeometryRuntimeData().skinInstance.get() : nullptr;
				auto* data = skin ? skin->skinData.get() : nullptr;
				if (!data || !skin->bones) {
					continue;
				}
				bool cloth = false;
				for (std::uint32_t i = 0; i < data->GetBoneCount() && !cloth; ++i) {
					auto* b = skin->bones[i];
					std::string_view n = b && b->name.c_str() ? b->name.c_str() : "";
					if (n.starts_with("hdtSSEPhysics_AutoRename")) {
						const auto sp = n.find(' ');
						n = sp == std::string_view::npos ? std::string_view{} : n.substr(sp + 1);
					}
					cloth = a_model.Dynamic(std::string(n));
				}
				if (!cloth) {
					out.push_back(sh.name);
				}
			}
			return out;
		}

		// ---------------------------------------------------------------- the backend

		float g_bodyMargin = 1.0f;  // last fHugBodyMargin seen (the seat-only swap at sit start has no hug params yet)
		// bumped after every loaded save: swaps queued before it may have been dropped by the script VM without a callback
		std::uint32_t g_loadGen = 1;

		// A mesh Settle hung under a worn item (seat, leg tube).
		struct Clone
		{
			RE::NiPointer<RE::NiNode>            parent;
			RE::NiPointer<RE::BSDynamicTriShape> mesh;
		};
		void Detach(std::vector<Clone>& a_clones)
		{
			for (auto& c : a_clones) {
				if (c.parent && c.mesh && c.mesh->parent == c.parent.get()) {
					c.parent->DetachChild(c.mesh.get());
				}
			}
			a_clones.clear();
		}

		struct Item
		{
			std::string                          nif;       // physics path in the NIF (what FSMP loaded first)
			std::string                          standing;  // path outside the seat (the NIF's, or a Settle seat-swap file)
			std::string                          current;   // path FSMP has now (as far as we asked it)
			int                                  copies = 1;  // worn pieces that use this same file
			std::vector<Clone>                   seats;     // one under each of them
			std::vector<Clone>                   legs;      // leg collider tubes (long skirts)
			std::vector<std::string>             legNames;
			std::vector<std::string>             legBones;  // their bones, for the XML
			std::uint32_t                        ties = 0;
			std::vector<hug::Hold>               holds;    // the cloth the freeze holds (found with the hug)
			RE::NiPointer<RE::NiAVObject>        shape;     // one of its meshes on the actor when Settle last applied (to notice FSMP rebuilding it)
			int                                  missing = 0;  // Applies in a row that found none (3D not attached yet)
			std::uint32_t                        loadGen = 0;  // g_loadGen when this item was last checked against 'ran'
			bool                                 uncertain = false;  // which file FSMP runs is not known (see Apply)
			bool                                 failed = false;     // its last swap failed
			int                                  ranRetries = 0;     // swaps from the last confirmed file that failed (OnSwapFailed)

			void DropClones()
			{
				Detach(seats);
				Detach(legs);
				legNames.clear();
				legBones.clear();
			}
		};

		struct ActorState
		{
			RE::FormID                       id = 0;
			bool                             seatOn = false;
			bool                             seatedHug = false;  // the hug was turned on while not riding (HugOverrides apply)
			hdt::world::Handle               handle = 0;
			float                            margin = 1.0f, penetration = 0.0f;
			std::vector<RE::NiPoint3>        soup;  // seat triangles in the actor's NPC Root space
			std::uint64_t                    seatId = 0;  // hash of soup
			RE::NiPointer<RE::NiNode>        npcRoot;
			bool                             hugOn = false;
			hdt::world::HugParams            hug{};
			std::unordered_set<std::string>  skip;   // lower-case paths the hug leaves alone
			std::map<std::string, Item>      items;  // by lower-case NIF path
			bool                             applyQueued = false;
			bool                             frozen = false;  // the seated cloth is locked where it settled
			bool                             freezeTried = false;  // since the last change (nothing may have been lockable)
			// Refresh (riding poll): what the outfit looked like at the last Apply, to notice re-equips / 3D reloads
			RE::NiAVObject*                  root3D = nullptr;
			std::vector<RE::FormID>          wornArmor;
			std::chrono::steady_clock::time_point changedSince{};
			bool                             retry = false;  // a swap failed: apply again
			int                              retries = 0;
			bool                             onlyFailed = false;  // the next Apply is a retry: leave the pieces that worked alone
			int                              pending = 0;        // swaps sent and not answered yet
			std::chrono::steady_clock::time_point pendingSince{};  // the last one sent
			bool                             awaiting3D = false;  // unloaded with an item maybe still on a Settle copy
			std::chrono::steady_clock::time_point holdUntil{};   // the seat waits this long for the hug (HoldSeat)
			std::chrono::steady_clock::time_point applyAt{};     // apply again at this time (WatchReturns)
		};


		// ---------------------------------------------------------------- riding probe (debug, Phase B)
		// How much does the horse's back move relative to the rider's NPC Root (what a rider-skinned collider follows)?
		// Sampled every frame right after FSMP's frame sync (the same moment FSMP reads bone transforms), summarised
		// every 2 s per rider.
		struct RideStat
		{
			float lo[3]{ 1e9f, 1e9f, 1e9f }, hi[3]{ -1e9f, -1e9f, -1e9f };
			float pitchLo = 1e9f, pitchHi = -1e9f, rollLo = 1e9f, rollHi = -1e9f, yawLo = 1e9f, yawHi = -1e9f;
			void  Add(const RE::NiTransform& a_rel)
			{
				const float t[3]{ a_rel.translate.x, a_rel.translate.y, a_rel.translate.z };
				for (int i = 0; i < 3; ++i) {
					lo[i] = std::min(lo[i], t[i]);
					hi[i] = std::max(hi[i], t[i]);
				}
				// the node's forward (+Y) and right (+X) axes expressed in the root frame
				const auto& m = a_rel.rotate;
				const RE::NiPoint3 f{ m.entry[0][1], m.entry[1][1], m.entry[2][1] };
				const RE::NiPoint3 r{ m.entry[0][0], m.entry[1][0], m.entry[2][0] };
				constexpr float kDeg = 57.29578f;
				const float pitch = std::atan2(f.z, std::sqrt(f.x * f.x + f.y * f.y)) * kDeg;
				const float roll = std::atan2(r.z, std::sqrt(r.x * r.x + r.y * r.y)) * kDeg;
				const float yaw = std::atan2(f.x, f.y) * kDeg;
				pitchLo = std::min(pitchLo, pitch), pitchHi = std::max(pitchHi, pitch);
				rollLo = std::min(rollLo, roll), rollHi = std::max(rollHi, roll);
				yawLo = std::min(yawLo, yaw), yawHi = std::max(yawHi, yaw);
			}
			std::string Text() const
			{
				return std::format("x {:.1f}..{:.1f} y {:.1f}..{:.1f} z {:.1f}..{:.1f} (spread {:.1f}/{:.1f}/{:.1f}); pitch {:.1f}..{:.1f}, roll {:.1f}..{:.1f}, yaw {:.1f}..{:.1f} deg",
					lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], pitchLo, pitchHi, rollLo, rollHi, yawLo, yawHi);
			}
		};
		struct RideProbe
		{
			std::chrono::steady_clock::time_point since{}, last{};
			RE::NiPoint3 lastPos{};
			float        dist = 0.0f, maxSpeed = 0.0f;
			std::uint32_t frames = 0, missing = 0;
			RideStat     saddle, spine2, pelvisInSaddle;
		};
		std::unordered_map<RE::FormID, RideProbe> g_rideProbes;  // main thread only

		void RideProbeTick()
		{
			if (g_rideProbes.empty()) {
				return;
			}
			const auto now = std::chrono::steady_clock::now();
			for (auto& [id, pr] : g_rideProbes) {
				auto* actor = RE::TESForm::LookupByID<RE::Actor>(id);
				RE::NiPointer<RE::Actor> horse;
				if (!actor || !actor->GetMount(horse) || !horse) {
					continue;
				}
				auto* r3 = actor->Get3D(false);
				auto* h3 = horse->Get3D(false);
				auto* root = r3 ? r3->GetObjectByName("NPC Root [Root]") : nullptr;
				auto* pelvis = r3 ? r3->GetObjectByName("NPC Pelvis [Pelv]") : nullptr;
				auto* saddle = h3 ? h3->GetObjectByName("SaddleBone") : nullptr;
				auto* spine2 = h3 ? h3->GetObjectByName("HorseSpine2") : nullptr;
				if (!root || !pelvis || !saddle || !spine2) {
					++pr.missing;
					continue;
				}
				if (pr.since == std::chrono::steady_clock::time_point{}) {
					pr.since = now;
					pr.last = now;
					pr.lastPos = horse->GetPosition();
				}
				const float dt = std::chrono::duration<float>(now - pr.last).count();
				const auto  pos = horse->GetPosition();
				const float step = pos.GetDistance(pr.lastPos);
				if (dt > 1e-4f) {
					pr.maxSpeed = std::max(pr.maxSpeed, step / dt);
				}
				pr.dist += step;
				pr.last = now;
				pr.lastPos = pos;
				const auto rootInv = root->world.Invert();
				pr.saddle.Add(rootInv * saddle->world);
				pr.spine2.Add(rootInv * spine2->world);
				pr.pelvisInSaddle.Add(saddle->world.Invert() * pelvis->world);
				++pr.frames;
				const float span = std::chrono::duration<float>(now - pr.since).count();
				if (span >= 2.0f) {
					SKSE::log::info("    ride probe {:08X} ({:.1f} s, {} frames, horse avg {:.0f} / max {:.0f} units/s{}):\n      SaddleBone in rider NPC Root: {}\n      HorseSpine2 in rider NPC Root: {}\n      rider pelvis in SaddleBone: {}",
						id, span, pr.frames, pr.dist / span, pr.maxSpeed, pr.missing ? std::format(", {} frames without nodes", pr.missing) : "", pr.saddle.Text(), pr.spine2.Text(),
						pr.pelvisInSaddle.Text());
					pr = RideProbe{};
				}
			}
		}

		class World final : public hdt::world::IWorldCollision
		{
		public:
			std::uint32_t version() const override { return 5; }  // 5: per-outfit hug overrides (HugOverrides\*.ini)

			hdt::world::Handle addCollider(const hdt::world::ColliderDesc& d) override
			{
				if (g_off || !d.positions || !d.indices || d.triangleCount == 0 || d.ownerFormID == 0) {
					return 0;
				}
				auto* actor = RE::TESForm::LookupByID<RE::Actor>(d.ownerFormID);
				auto* root3D = actor ? actor->Get3D(false) : nullptr;
				// The seat is skinned to the actor's NPC Root: FSMP follows bones of the actor's own skeleton (a free
				// node outside it did not collide in test 1d). The root is snapped to the furniture marker when the
				// sit starts, so the seat, written in the root's space now, stays on the chair while seated.
				// FSMP culls collision pairs with each bone's bounding sphere relative to the bone (the template's:
				// centre 0, radius 200), so the seat must lie within 200 units of the root.
				auto* npcRoot = root3D ? root3D->GetObjectByName("NPC Root [Root]") : nullptr;
				if (!npcRoot || !npcRoot->AsNode()) {
					return 0;
				}
				auto& st = State(d.ownerFormID);
				// Straight from one chair to the next the old seat is still there: it must go, or the cloth would rest on the
				// old chair's shape in the new place.
				LeaveClones(st);
				Unfreeze(st);
				st.seatOn = true;
				st.handle = next++;
				st.margin = d.margin;
				st.penetration = d.penetration;
				st.npcRoot.reset(npcRoot->AsNode());
				st.soup.clear();
				const auto inv = npcRoot->world.Invert();
				float reach = 0.0f;
				for (std::uint32_t i = 0; i < d.triangleCount * 3; ++i) {
					const auto k = d.indices[i];
					if (k >= d.vertexCount) {
						st.seatOn = false;
						return 0;
					}
					auto p = inv * RE::NiPoint3(d.positions[k * 3], d.positions[k * 3 + 1], d.positions[k * 3 + 2]);
					reach = std::max(reach, p.Length());
					st.soup.push_back(p);
				}
				st.seatId = 14695981039346656037ull;
				for (const auto& p : st.soup) {
					for (const float v : { p.x, p.y, p.z }) {
						st.seatId = (st.seatId ^ static_cast<std::uint64_t>(std::lround(v * 10.0f))) * 1099511628211ull;
					}
				}
				if (reach > 190.0f) {
					SKSE::log::warn("    seat reaches {:.0f} units from the actor's root: parts past 200 may be ignored by FSMP", reach);
				}
				handles[st.handle] = d.ownerFormID;
				QueueApply(st);
				if (d.friction != 0.5f && !warnedFriction) {
					warnedFriction = true;
					SKSE::log::info("    note: fFriction is not applied on official FSMP yet (the seat uses FSMP's default)");
				}
				// Always hand the handle back: the seat may be built later (outfit 3D not ready yet), and only a known
				// handle gets removed at the stand-up (a 0 here left seatOn set and the seat copy on a walking NPC).
				return st.handle;
			}

			bool removeCollider(hdt::world::Handle h) override
			{
				auto it = handles.find(h);
				if (it == handles.end()) {
					return false;
				}
				const auto id = it->second;
				handles.erase(it);
				auto s = actors.find(id);
				if (s == actors.end() || s->second.handle != h) {
					return true;
				}
				s->second.seatOn = false;
				s->second.handle = 0;
				Unfreeze(s->second);
				QueueApply(s->second);  // standing up usually turns the hug off in the same frame: one swap for both
				return true;
			}

			void removeAll() override
			{
				g_loading = true;
				std::vector<RE::FormID> ids;
				for (auto& [id, st] : actors) {
					ids.push_back(id);
				}
				for (auto id : ids) {
					auto& st = actors[id];
					st.seatOn = false;
					st.hugOn = false;
					Unfreeze(st);
					st.handle = 0;
					if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(id)) {
						Apply(st, actor);
					}
				}
				g_loading = false;
				handles.clear();
			}

			std::uint32_t count() const override { return static_cast<std::uint32_t>(handles.size()); }

			bool swapPhysicsFile(std::uint32_t a_actor, const char* a_old, const char* a_new) override
			{
				auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actor);
				if (g_off || !actor || !a_old || !a_new) {
					return false;
				}
				// a Settle seat-swap pair (hand-made seated XML): it becomes the item's standing file
				auto& st = State(a_actor);
				for (auto& [key, item] : st.items) {
					if (Lower(item.standing) == Lower(a_old)) {
						item.standing = a_new;
						if (Lower(item.current) == Lower(a_old)) {
							item.current = a_new;
							return Swap(actor, a_old, a_new, Lower(a_old) == Lower(item.nif), Confirm(a_actor, key, a_old, a_new), LatestOf(a_actor, key), item.copies);
						}
						QueueApply(st);
						return true;
					}
				}
				// not tracked yet: remember it for the NIF path it replaces, if the actor wears it. (2.0.1 remembered every
				// pair of the SeatSwap folder for everyone who sat, worn or not, and never forgot them.)
				const auto worn = WornPhysicsPaths(actor, WornArmor(actor));
				const auto w = std::ranges::find_if(worn, [&](const WornPhysics& x) { return Lower(x.path) == Lower(a_old); });
				if (w == worn.end()) {
					MaybeForget(a_actor);
					return false;
				}
				Item item;
				item.nif = w->path;
				item.standing = a_new;
				item.current = a_new;
				item.copies = w->copies;
				item.loadGen = g_loadGen;
				st.items[Lower(w->path)] = item;
				return Swap(actor, item.nif, a_new, true, Confirm(a_actor, Lower(item.nif), item.nif, a_new), LatestOf(a_actor, Lower(item.nif)), item.copies);
			}

			std::uint32_t setSeatedHug(std::uint32_t a_actor, const hdt::world::HugParams* params, const char* const* skipPaths, std::uint32_t skipCount) override
			{
				auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actor);
				if (!actor || g_off) {
					return 0;
				}
				auto& st = State(a_actor);
				Unfreeze(st);
				if (!params) {
					st.hugOn = false;
					st.seatedHug = false;
					QueueApply(st);
					return 0;
				}
				st.hugOn = true;
				st.seatedHug = !actor->IsOnMount();  // HugOverrides apply to the seated hug only (like 1.x)
				st.hug = hdt::world::HugParams{};
				std::memcpy(&st.hug, params, std::min<std::size_t>(sizeof(hdt::world::HugParams), params->size ? params->size : sizeof(hdt::world::HugParams)));
				st.hug.size = sizeof(hdt::world::HugParams);
				g_bodyMargin = st.hug.bodyMargin;
				st.skip.clear();
				for (std::uint32_t i = 0; skipPaths && i < skipCount; ++i) {
					if (skipPaths[i]) {
						st.skip.insert(Lower(skipPaths[i]));
					}
				}
				QueueApply(st);
				return 0;  // the ties are counted in the log when the change is made
			}

			// Freeze (fHugFreezeDelay after the hug): FSMP writes the simulated cloth bones' world transforms late in the
			// frame (its FrameSync, hdtSkyrimPhysicsWorld.cpp) and the game's animation update overwrites them from the
			// bind locals early in the next one, so the settled pose can only be read after FSMP's write. The request is
			// queued here and carried out by the late-frame hook (OnLateFrame) right after FSMP's write.
			std::uint32_t freezeSeatedHug(std::uint32_t a_actor) override
			{
				auto it = actors.find(a_actor);
				if (it == actors.end() || !it->second.hugOn || it->second.frozen || !mainq::Hooked()) {
					return 0;
				}
				if (std::ranges::find(freezeQueue, a_actor) == freezeQueue.end()) {
					freezeQueue.push_back(a_actor);
				}
				return 1;
			}

			// The seat's change waits up to a_seconds for the hug, so that both are one rebuild.
			void HoldSeat(RE::FormID a_actor, double a_seconds)
			{
				if (auto it = actors.find(a_actor); it != actors.end()) {
					it->second.holdUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int>(a_seconds * 1000));
				}
			}

			void QueueReport(RE::FormID a_actor, std::string a_label) { reportQueue.emplace_back(a_actor, std::move(a_label)); }

			void Report(RE::FormID a_actor, const std::string& a_label, const hug::Live& a_live)
			{
				auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actor);
				auto  it = actors.find(a_actor);
				if (!actor || it == actors.end() || !(it->second.seatOn || it->second.hugOn)) {
					return;
				}
				auto& st = it->second;
				// seated: the seat; riding (no seat): the plane where the outfits' VirtualGround sits (NPC Root, z 0,
				// 160 x 160), to see whether cloth still rests on it
				RE::NiAVObject* rootNode = st.npcRoot.get();
				if (!st.seatOn) {
					auto* r3 = actor->Get3D(false);
					rootNode = r3 ? r3->GetObjectByName("NPC Root [Root]") : nullptr;
				}
				if (!rootNode) {
					return;
				}
				auto  rt = a_live.find(rootNode);
				const RE::NiTransform rootW = rt != a_live.end() ? rt->second : rootNode->world;
				static const std::vector<RE::NiPoint3> kRootPlane = { { -80, -80, 0 }, { 80, -80, 0 }, { 80, 80, 0 }, { -80, -80, 0 }, { 80, 80, 0 }, { -80, 80, 0 } };
				const auto& soup = st.seatOn ? st.soup : kRootPlane;
				std::vector<RE::NiPoint3> seat;
				seat.reserve(soup.size());
				for (const auto& p : soup) {
					seat.push_back(rootW * p);
				}
				SKSE::log::info("    {} report {:08X} ({}): {}", st.seatOn ? "seat" : "NPC Root plane", a_actor, a_label,
					hug::SeatReport(actor, a_live, seat, st.seatOn ? st.penetration : 12.0f,
						a_label == "at the freeze" ? std::format("freeze_{:%H%M%S}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now())).c_str() : nullptr));
			}

			// Every frame, right after FSMP wrote the cloth.
			void OnLateFrame()
			{
				PerfFrame();
				if (g_off) {
					return;
				}
				// One actor's change per frame: a room full of people sitting down is spread out instead of one long frame.
				const auto frame = std::chrono::steady_clock::now();
				for (std::size_t q = 0; q < applyQueue.size();) {
					const auto id = applyQueue[q];
					auto it = actors.find(id);
					if (it != actors.end() && it->second.applyQueued && it->second.seatOn && !it->second.hugOn && frame < it->second.holdUntil) {
						++q;
						continue;
					}
					applyQueue.erase(applyQueue.begin() + q);
					if (it == actors.end() || !it->second.applyQueued) {
						continue;
					}
					it->second.applyQueued = false;
					if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(id)) {
						Apply(it->second, actor);
						break;
					}
					Forget(id);
				}
				if (g_off) {
					return;
				}
				if (!resets.empty()) {
					ResetStood();
				}
				if (const auto now = std::chrono::steady_clock::now(); now - lastWatch >= std::chrono::seconds(1)) {
					lastWatch = now;
					WatchReturns();
				}
				RideProbeTick();
				if (!reportQueue.empty()) {
					auto reports = std::exchange(reportQueue, {});
					for (const auto& [id, label] : reports) {
						auto* actor = RE::TESForm::LookupByID<RE::Actor>(id);
						Report(id, label, hug::LiveWorld(actor));
					}
				}
				if (freezeQueue.empty()) {
					return;
				}
				auto queue = std::exchange(freezeQueue, {});
				for (auto id : queue) {
					Freeze(id);
				}
			}

			// Holds every seated item's lower-body cloth where it has settled: each cloth bone keeps its place relative to
			// its leg (or the pelvis) from now on, written right after FSMP has written its own (Hold). FSMP is not told, so
			// nothing is rebuilt. Undone by the next Apply (stand, re-sit), which goes on from FSMP's simulation.
			std::uint32_t Freeze(RE::FormID a_actor)
			{
				auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actor);
				auto  it = actors.find(a_actor);
				if (!actor || !actor->Get3D(false) || it == actors.end() || !it->second.hugOn || !it->second.seatOn || it->second.frozen) {
					return 0;
				}
				auto& st = it->second;
				st.freezeTried = true;
				if (st.hug.debug >= 2) {
					Report(a_actor, "at the freeze", hug::LiveWorld(actor));
				}
				std::size_t total = 0;
				for (auto& [key, item] : st.items) {
					for (auto& h : item.holds) {
						h.offset = h.to->world.Invert() * h.bone->world;
					}
					total += item.holds.size();
				}
				st.frozen = total > 0;
				SKSE::log::info("+++ {:08X}: seated cloth frozen where it settled ({} bones held)", a_actor, total);
				return static_cast<std::uint32_t>(total);
			}

			// Every frame, after FSMP wrote the simulated bones and before anything is drawn.
			void Hold()
			{
				for (auto& [id, st] : actors) {
					if (!st.frozen) {
						continue;
					}
					for (auto& [key, item] : st.items) {
						for (auto& h : item.holds) {
							h.bone->world = h.to->world * h.offset;
						}
					}
				}
			}

			// HugOverrides\*.ini (seated only, like 1.1): per physics file, replaces the hug parameters for that item
			void setHugOverride(const char* a_path, const hdt::world::HugParams* a_params) override
			{
				if (!a_path) {
					return;
				}
				if (!a_params) {
					hugOverrides.erase(Lower(a_path));
					return;
				}
				hdt::world::HugParams p{};
				std::memcpy(&p, a_params, std::min<std::size_t>(sizeof(p), a_params->size ? a_params->size : sizeof(p)));
				p.size = sizeof(p);
				hugOverrides[Lower(a_path)] = p;
			}
			void clearHugOverrides() override { hugOverrides.clear(); }
			hdt::world::Handle addAttachedCollider(const hdt::world::ColliderDesc&, std::uint32_t, const char*) override { return 0; }

		private:
			ActorState& State(RE::FormID a_id)
			{
				auto& st = actors[a_id];
				st.id = a_id;
				return st;
			}

			// the path Settle currently wants for one item (for repeated swaps on the player's second skeleton)
			Latest LatestOf(RE::FormID a_id, std::string a_key)
			{
				return [this, a_id, key = std::move(a_key)]() -> std::string {
					auto s = actors.find(a_id);
					if (s == actors.end()) {
						return {};
					}
					auto i = s->second.items.find(key);
					return i == s->second.items.end() ? std::string() : i->second.current;
				};
			}

			static std::function<void(bool)> Logger(RE::FormID a_id, std::string a_from, std::string a_to)
			{
				return [a_id, a_from, a_to](bool ok) {
					SKSE::log::info("--- {:08X}: '{}' -> '{}': {}", a_id, a_from, a_to, ok ? "ok" : "failed (outfit changed or actor unloaded)");
				};
			}

			void QueueApply(ActorState& st, bool a_onlyFailed = false)
			{
				st.onlyFailed = a_onlyFailed && (st.onlyFailed || !st.applyQueued);
				if (st.applyQueued) {
					return;
				}
				st.applyQueued = true;
				if (st.id == 0x14) {
					applyQueue.push_front(st.id);  // the player is the one being looked at
				} else {
					applyQueue.push_back(st.id);
				}
			}

			void Sent(ActorState& st)
			{
				++st.pending;
				st.pendingSince = std::chrono::steady_clock::now();
			}

			static void Unfreeze(ActorState& st)
			{
				st.frozen = false;
				st.freezeTried = false;
			}

			// FSMP is still running with these meshes until it has answered the next swap, so they stay where they are, but
			// under another name: FSMP looks for "SettleSeat" by name and must find the new one.
			void Leave(RE::FormID a_id, std::vector<Clone>& a_clones)
			{
				if (a_clones.empty()) {
					return;
				}
				auto& l = leaving[a_id];
				for (auto& c : a_clones) {
					if (c.mesh) {
						c.mesh->name = "SettleOld";
					}
					l.push_back(std::move(c));
				}
				a_clones.clear();
			}
			void LeaveClones(ActorState& st)
			{
				for (auto& [key, item] : st.items) {
					Leave(st.id, item.seats);
					Leave(st.id, item.legs);
					item.legNames.clear();
					item.legBones.clear();
				}
			}
			void DetachLeft(RE::FormID a_id)
			{
				if (auto l = leaving.find(a_id); l != leaving.end()) {
					Detach(l->second);
					leaving.erase(l);
				}
			}

			void Forget(RE::FormID a_id)
			{
				DetachLeft(a_id);
				if (auto s = actors.find(a_id); s != actors.end()) {
					for (auto& [key, item] : s->second.items) {
						item.DropClones();
					}
					actors.erase(s);
				}
				returning.erase(a_id);
			}

		public:
			// A swap DynamicHDT refused (outfit changed, actor unloaded, FSMP not built yet): FSMP still runs the old file.
			void OnSwapFailed(RE::FormID a_id, const std::string& a_key, const std::string& a_from, const std::string& a_target)
			{
				auto s = actors.find(a_id);
				if (s == actors.end()) {
					return;
				}
				auto i = s->second.items.find(a_key);
				if (i == s->second.items.end() || Lower(i->second.current) != Lower(a_target)) {
					return;  // a newer swap of this item superseded this one
				}
				auto& item = i->second;
				Unfreeze(s->second);  // a failed freeze left the cloth as it was; let the next Apply through
				// FSMP runs neither 'from' nor 'target' for this item. Earlier swaps all ran before this one (the script VM
				// runs them in order), so the last file FSMP confirmed is the best guess; none = the NIF's own file.
				const auto confirmed = RanFor(a_id, a_key);
				const auto known = confirmed.empty() ? item.nif : confirmed;
				if (Lower(known) == Lower(a_from)) {
					if (!confirmed.empty()) {
						// Started from the confirmed file and failed. Right after an actor's 3D comes back FSMP may not have
						// attached the outfit yet (every swap fails then), so try again a few times, 1 s apart, before
						// concluding that FSMP rebuilt the item from its NIF.
						if (item.ranRetries < 3) {
							++item.ranRetries;
							item.uncertain = true;
							s->second.applyAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);
							SKSE::log::info("    {:08X}: FSMP did not take the swap from '{}' (outfit not attached yet?): trying again in 1 s ({} of 3)", a_id, a_from, item.ranRetries);
							return;
						}
						item.ranRetries = 0;
						// FSMP rebuilt the item from its NIF since (e.g. a save loaded with a new 3D). Back to the NIF's
						// file and apply once more.
						SetRan(a_id, a_key, {});
						SKSE::log::info("    {:08X}: FSMP no longer runs '{}': back on '{}', applying again", a_id, a_from, item.nif);
						item.current = item.nif;
						QueueApply(s->second);
						return;
					}
					item.current = a_from;  // the NIF's file and the swap failed: outfit changed or actor unloaded
				} else {
					SKSE::log::info("    {:08X}: FSMP last confirmed '{}' for this item, not '{}': applying again from it", a_id, known, a_from);
					item.current = known;
					QueueApply(s->second);
					return;
				}
				item.failed = true;
				if (s->second.retries < 3) {
					s->second.retry = true;
				}
			}

			// The file FSMP last confirmed for one item (a successful swap), kept across Settle's own state resets:
			// empty = the NIF's own file (or nothing known).
			std::string RanFor(RE::FormID a_id, const std::string& a_key) const
			{
				auto a = ran.find(a_id);
				if (a == ran.end()) {
					return {};
				}
				auto i = a->second.find(a_key);
				return i == a->second.end() ? std::string() : i->second;
			}
			void SetRan(RE::FormID a_id, const std::string& a_key, const std::string& a_path)
			{
				if (auto s = actors.find(a_id); s != actors.end()) {
					if (auto i = s->second.items.find(a_key); i != s->second.items.end()) {
						i->second.ranRetries = 0;
					}
				}
				if (a_path.empty() || Lower(a_path) == a_key) {  // keys are the NIF's path, lower-case
					if (auto a = ran.find(a_id); a != ran.end()) {
						a->second.erase(a_key);
						if (a->second.empty()) {
							ran.erase(a);
						}
					}
					return;
				}
				ran[a_id][a_key] = a_path;
			}
			std::function<void(bool)> Confirm(RE::FormID a_id, std::string a_key, std::string a_from, std::string a_to)
			{
				return [this, a_id, key = std::move(a_key), from = std::move(a_from), to = std::move(a_to)](bool ok) {
					Logger(a_id, from, to)(ok);
					if (ok) {
						SetRan(a_id, key, to);
					}
				};
			}

			// While something is on, every 0.5 s: FSMP rebuilds an item from its NIF on re-equip, outfit change or 3D reload,
			// which brings back its ground plane and drops Settle's copy. Re-applies once the outfit has been stable
			// for a second, and after a failed swap (at most 3 times). (2.0.1 did this for riders only.)
			void Refresh(RE::FormID a_id)
			{
				auto s = actors.find(a_id);
				auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_id);
				if (s == actors.end() || !actor || s->second.applyQueued || (!s->second.hugOn && !s->second.seatOn)) {
					return;
				}
				auto& st = s->second;
				auto* root3D = actor->Get3D(false);
				if (!root3D) {
					return;
				}
				bool changed = root3D != st.root3D || FormIDs(WornArmor(actor)) != st.wornArmor;
				for (auto& [key, item] : st.items) {
					if (!changed && item.shape && !Contains(root3D, item.shape.get())) {
						changed = true;  // FSMP built it anew
					}
				}
				// a piece whose 3D was not there the last time: apply again only if it is there now
				bool waiting = false, onlyFailed = false;
				for (auto& [key, item] : st.items) {
					waiting |= !changed && item.missing > 0 && item.missing < 5;
				}
				const auto now = std::chrono::steady_clock::now();
				if (changed || waiting) {
					if (st.changedSince == std::chrono::steady_clock::time_point{}) {
						st.changedSince = now;
						return;
					}
					if (now - st.changedSince < std::chrono::milliseconds(1000)) {
						return;
					}
					if (!changed) {
						for (auto& [key, item] : st.items) {
							if (item.missing > 0 && item.missing < 5) {
								const auto physics = LoadPhysics(item.standing);
								changed |= physics && !FindItem(root3D, physics->model, 1, {}).empty();
								++item.missing;
							}
						}
						if (!changed) {
							st.changedSince = {};
							if (!st.retry) {
								return;
							}
						}
					}
				}
				if (changed) {
					SKSE::log::info("    {:08X}: outfit rebuilt (re-equip, outfit change or 3D reload): applying again", a_id);
					st.retries = 0;
				} else if (st.retry) {
					onlyFailed = true;
					++st.retries;
					SKSE::log::info("    {:08X}: a physics swap failed: applying again ({} of 3)", a_id, st.retries);
				} else {
					st.changedSince = {};
					return;
				}
				st.retry = false;
				Unfreeze(st);
				QueueApply(st, onlyFailed);
			}

			// Hug on, nothing on its way to FSMP, and not frozen (nor tried) since the last change.
			bool ReadyToFreeze(RE::FormID a_id) const
			{
				auto s = actors.find(a_id);
				return s != actors.end() && s->second.hugOn && s->second.seatOn && !s->second.frozen && !s->second.freezeTried && !s->second.applyQueued && s->second.pending == 0;
			}

		private:
			// The hug parameters for one item: its HugOverrides entry while seated, else the actor's. Logging, ground and
			// body settings always come from the actor's (they are not per outfit).
			const hdt::world::HugParams& HugFor(const ActorState& st, const Item& item, hdt::world::HugParams& tmp) const
			{
				if (!(st.seatOn || st.seatedHug) || hugOverrides.empty()) {
					return st.hug;
				}
				auto it = hugOverrides.find(Lower(item.standing));
				if (it == hugOverrides.end()) {
					it = hugOverrides.find(Lower(item.nif));
				}
				if (it == hugOverrides.end()) {
					return st.hug;
				}
				tmp = it->second;
				tmp.size = sizeof(tmp);
				tmp.log = st.hug.log;
				tmp.debug = st.hug.debug;
				tmp.groundOff = st.hug.groundOff;
				tmp.bodyMargin = st.hug.bodyMargin;
				return tmp;
			}

			// Brings every worn SMP item of the actor to the physics file its state asks for. Returns the hug ties.
			std::uint32_t Apply(ActorState& st, RE::Actor* actor)
			{
				auto* root3D = actor->Get3D(false);
				if (!root3D) {
					// No 3D (unloaded). When it comes back, FSMP may have rebuilt the outfit from its NIF, or still run the
					// file it had (a 3D kept in the cell buffer: confirmed in game, Ysoldas walked out with frozen dresses).
					// Not known, so the next Apply works from the file FSMP last confirmed (WatchReturns queues it).
					for (auto& [key, item] : st.items) {
						item.uncertain = true;
					}
					if (!st.seatOn && !st.hugOn && !ran.contains(st.id) && st.pending == 0 && !st.applyQueued) {
						Forget(st.id);
					} else {
						st.awaiting3D = true;
					}
					return 0;
				}
				st.awaiting3D = false;
				st.root3D = root3D;
				const auto armor = WornArmor(actor);
				st.wornArmor = FormIDs(armor);
				st.changedSince = {};
				if (st.frozen && st.seatOn && st.hugOn) {
					return 0;  // locked where it settled; the stand-up, a re-sit or a new outfit unfreezes
				}
				st.freezeTried = false;
				struct ApplyPerf
				{
					RE::FormID            id;
					PerfClock::time_point t0 = PerfClock::now();
					double                paths = 0, read = 0, seat = 0, pose = 0, hug = 0, tubes = 0, bodies = 0, compose = 0, write = 0, send = 0;
					int                   swaps = 0, items = 0;
					~ApplyPerf()
					{
						const double ms = Ms(t0, PerfClock::now());
						if (g_perfLog)
						SKSE::log::info("[perf] {:08X} apply {:.1f} ms: worn NIFs {:.1f}, read+parse {:.1f}, seat {:.1f}, pose {:.1f}, hug {:.1f}, leg tubes {:.1f}, body shapes {:.1f}, compose {:.1f}, write {:.1f}, send {:.1f} ({} items, {} swaps)",
							id, ms, paths, read, seat, pose, hug, tubes, bodies, compose, write, send, items, swaps);
						PerfNote(std::format("{:08X} apply {:.1f} ms, {} swaps", id, ms, swaps));
					}
				} perf{ st.id };
				std::optional<hug::RefPose> pose;  // measured once, only if an item needs ties
				std::optional<NodeIndex>    nodes;
				std::uint32_t               totalTies = 0;
				const bool                  onlyFailed = std::exchange(st.onlyFailed, false);
				const auto                  worn = Timed(perf.paths, [&] { return WornPhysicsPaths(actor, armor); });

				for (const auto& [nif, copies] : worn) {
					auto [it, isNew] = st.items.try_emplace(Lower(nif));
					auto& item = it->second;
					if (isNew) {
						item.nif = nif;
						item.standing = nif;
						item.current = nif;
						if (std::string_view(RE::BSFixedString(nif.c_str()).c_str()) != nif) {
							// FSMP compares paths letter by letter; the game keeps the first spelling it ever saw of a string
							SKSE::log::warn("    '{}': the game knows this path with other upper/lower case letters, FSMP may refuse the swap", nif);
						}
					}
					item.copies = copies;
					// Settle's state for this actor was reset (it stood up / dismounted while a save was loading, and the
					// swap back was dropped with the old game's scripts) or a save was loaded since: FSMP may still run
					// the last file it confirmed, so continue from that one. If FSMP rebuilt the item meanwhile, the
					// swap from it fails and OnSwapFailed falls back to the NIF's file.
					if (isNew || item.loadGen != g_loadGen) {
						item.loadGen = g_loadGen;
						item.uncertain = true;  // Settle had forgotten this item, or a save loaded since (swaps may have been dropped)
					}
					// FSMP rebuilt this item from its NIF since Settle last applied (re-equip, 3D reload): it runs the
					// NIF's physics file again and the clones went with the old 3D
					if (item.shape && !Contains(root3D, item.shape.get())) {
						SKSE::log::info("    '{}': its 3D changed since the last change (FSMP may have rebuilt it from '{}')", item.standing, item.nif);
						item.current = item.nif;
						item.uncertain = true;
						item.DropClones();
						item.shape.reset();
					}
					if (onlyFailed && !isNew && !item.failed && !item.uncertain && item.shape && Lower(item.current) != Lower(item.standing)) {
						totalTies += item.ties;
						continue;  // measuring it again could give slightly other ties, so one more rebuild for nothing
					}
					item.failed = false;
					const bool wantHug = st.hugOn && !st.skip.contains(Lower(item.standing)) && !st.skip.contains(Lower(nif));
					bool       wantSeat = st.seatOn;
					std::string target = item.standing;
					item.ties = 0;
					item.holds.clear();

					++perf.items;
					if (wantSeat || wantHug) {
						const auto physics = Timed(perf.read, [&] { return LoadPhysics(item.standing); });
						if (!physics) {
							SKSE::log::info("    '{}': not readable as a physics file, left alone", item.standing);
							continue;
						}
						const auto& model = physics->model;
						if (!item.shape || (wantSeat && item.seats.empty())) {
							Span                     seatSpan{ perf.seat };
							std::vector<RE::NiNode*> taken;
							for (const auto& [otherKey, other] : st.items) {
								if (&other != &item && other.shape && other.shape->parent) {
									taken.push_back(other.shape->parent);
								}
							}
							const auto places = FindItem(root3D, model, static_cast<std::size_t>(std::max(1, item.copies)), taken);
							item.shape.reset(places.empty() ? nullptr : places.front());
							item.missing = places.empty() ? item.missing + 1 : 0;
							if (places.empty()) {
								SKSE::log::info("    '{}': none of its shapes found on the actor, no seat for it", item.standing);
							}
							for (auto* shape : places) {
								if (!wantSeat) {
									break;
								}
								if (auto mesh = MakeSeat(st.npcRoot.get(), st.soup)) {
									RE::NiPointer<RE::NiNode> parent(shape->parent);
									parent->AttachChild(mesh.get(), true);
									item.seats.push_back({ parent, mesh });
								}
							}
						}
						wantSeat = wantSeat && !item.seats.empty();

						smp::Edit edit;
						edit.seat = wantSeat;
						edit.seatId = st.seatId;
						edit.seatMargin = st.margin;
						edit.seatPenetration = st.penetration;
						if (wantSeat) {
							edit.bodyMargin = st.hugOn ? st.hug.bodyMargin : g_bodyMargin;
							if (edit.bodyMargin > 0.0f) {
								edit.bodyShapes = Timed(perf.bodies, [&] { return BodyShapes(model, item.shape ? item.shape->parent : nullptr, root3D); });
							}
						}
						std::string hugReport;
						if (wantHug) {
							if (!pose) {
								Span poseSpan{ perf.pose };
								// measuring in the reference pose rewrites every node, the simulated cloth too: put back exactly
								// what FSMP wrote for this frame (like Freeze)
								const auto live = hug::LiveWorld(actor);
								pose.emplace(actor);
								for (const auto& [node, world] : live) {
									node->world = world;
								}
								nodes.emplace(root3D);
							}
							hdt::world::HugParams ovTmp;
							const auto&           hp = HugFor(st, item, ovTmp);
							auto res = Timed(perf.hug, [&] { return hug::Select(model, hp, actor, *pose, [&](const std::string& n) { return nodes->Find(n); }); });
							edit.ties = std::move(res.ties);
							item.holds = std::move(res.holds);
							edit.declareBones = std::move(res.legBones);
							edit.groundOff = st.hug.groundOff > 0.0f;
							hugReport = std::move(res.report);
							item.ties = static_cast<std::uint32_t>(edit.ties.size());
							totalTies += item.ties;
							// long skirt: leg collider tubes (meshes skinned to the thighs/calves, triangles in each bone's space)
							if (wantSeat && res.longSkirt && !res.tubes.empty() && item.legs.empty()) {
								Span               tubeSpan{ perf.tubes };
								static const char* kLegNames[4] = { "SettleLegL", "SettleShinL", "SettleLegR", "SettleShinR" };
								for (const auto& tube : res.tubes) {
									const auto* ref = pose->Get(tube.node);
									auto*       anchor = tube.node ? tube.node->AsNode() : nullptr;
									if (!ref || !anchor) {
										continue;
									}
									const auto inv = ref->Invert();
									std::vector<RE::NiPoint3> soup;
									soup.reserve(tube.tris.size());
									for (const auto& q : tube.tris) {
										soup.push_back(inv * q);
									}
									const bool  right = tube.bone.find(" R ") != std::string::npos, calf = tube.bone.find("Calf") != std::string::npos;
									const char* name = kLegNames[(right ? 2 : 0) + (calf ? 1 : 0)];
									bool added = false;
									for (const auto& seat : item.seats) {
										if (auto mesh = MakeSeat(anchor, soup, name)) {
											seat.parent->AttachChild(mesh.get(), true);
											item.legs.push_back({ seat.parent, mesh });
											added = true;
										}
									}
									if (added) {
										item.legNames.push_back(name);
										item.legBones.push_back(tube.bone);
									}
								}
							}
							if (!item.legs.empty() && wantSeat && res.longSkirt) {
								edit.legShapes = item.legNames;
								edit.legPenetration = hp.legCollider;
								for (const auto& b : item.legBones) {
									if (!model.Declared(b) && std::ranges::find(edit.declareBones, b) == edit.declareBones.end()) {
										edit.declareBones.push_back(b);
									}
								}
							}
						}
						if (st.hug.log && wantHug) {
							const auto line = std::format("hug {:08X} '{}': {}", st.id, item.standing, hugReport);
							st.hug.log(line.c_str());
						}
						// Settle 1.1.4 (fork keepUnhugged): an item the hug skips keeps its current physics, unless it needs the seat
						if (wantSeat || item.ties > 0 || edit.groundOff) {
							int        opened = 0, grounds = 0, bodies = 0;
							const auto copy = Timed(perf.compose, [&] { return smp::Compose(physics->text, model, edit, &opened, &grounds, &bodies); });
							// riding: an item with no ties and no ground shape (a cape) keeps its own physics, no rebuild
							const bool needed = wantSeat || item.ties > 0 || grounds > 0 || !edit.legShapes.empty();
							target = copy.empty() || !needed ? item.standing : Timed(perf.write, [&] { return WriteGenerated(copy); });
							if (target.empty()) {
								target = item.standing;
							}
							if (needed) SKSE::log::info("    '{}' -> '{}': seat {}, {} ties, {} whitelists opened{}{}", item.standing, target, wantSeat ? "on" : "off", item.ties, opened,
								std::string(grounds ? std::format(", {} ground shapes out", grounds) : "") +
									(bodies ? std::format(", body collider margin {:.2f} ({})", edit.bodyMargin, bodies) : ""),
								edit.legShapes.empty() ? "" : std::format(", leg collider ({} tubes)", edit.legShapes.size()));
						}
					}

					// Not sure which file FSMP runs (see above): start from the more likely one; a wrong guess makes the swap fail
					// and OnSwapFailed continues from the other (the NIF's file, or the file FSMP last confirmed).
					bool doubt = false;
					if (item.uncertain) {
						item.uncertain = false;
						const auto r = RanFor(st.id, it->first);
						doubt = !r.empty();
						if (r.empty()) {
							item.current = item.nif;
						} else {
							const bool toNif = Lower(target) == Lower(item.nif);
							item.current = toNif ? r : item.nif;
							SKSE::log::info("    '{}': FSMP last confirmed '{}' for it; {}", item.standing, r,
								toNif ? "switching back from that file" : "trying from the NIF's file first");
						}
					}
					if (Lower(target) != Lower(item.current)) {
						const auto from = item.current;
						item.current = target;
						// FSMP needs these until it has built the new file: they are taken away when it answers
						if (!wantSeat) {
							Leave(st.id, item.seats);
						}
						if (!wantSeat || !wantHug) {
							Leave(st.id, item.legs);
							item.legNames.clear();
							item.legBones.clear();
						}
						const auto id = st.id;
						const auto key = it->first;
						++perf.swaps;
						Span       sendSpan{ perf.send };
						Sent(st);
						// back to the outfit's own file while standing / dismounted: FSMP carries the cloth's current pose
						// (tied to the seated thighs, pressed onto the seat) into the new system and skips its reset, so the
						// cloth can stay caught on the outfit's body collision; reset the actor's physics once afterwards
						const bool backHome = !st.seatOn && !st.hugOn && Lower(target) == Lower(item.nif) && Lower(from) != Lower(item.nif);
						const bool queued = Swap(actor, from, target, Lower(from) == Lower(item.nif), [this, id, key, from, target, backHome](bool ok) {
							if (ok) {
								SetRan(id, key, target);
								if (backHome) {
									resets.insert_or_assign(id, PerfClock::now());
								}
							} else {
								OnSwapFailed(id, key, from, target);
							}
							Answered(id);
							SKSE::log::info("--- {:08X}: '{}' -> '{}': {}", id, from, target, ok ? "ok" : "failed (outfit changed or actor unloaded)");
						}, LatestOf(id, key), item.copies, doubt);
						if (!queued) {
							if (g_off) {
								return totalTies;
							}
							item.current = from;
							item.failed = true;
							--st.pending;
							st.retry = st.retries < 3;
						}
					} else if (!wantSeat) {
						item.DropClones();
					}
					if (!wantSeat && !wantHug) {
						item.missing = 0;
					}
				}
				// items no longer worn: their 3D is gone
				for (auto& [key, item] : st.items) {
					if (std::ranges::none_of(worn, [&](const WornPhysics& w) { return Lower(w.path) == key; }) &&
						(!item.shape || !Contains(root3D, item.shape.get()))) {
						item.shape.reset();
						item.holds.clear();
						item.missing = 0;
						item.DropClones();
						item.current = item.nif;  // unequipped: FSMP builds it from the NIF when it is worn again (confirmed)
						SetRan(st.id, key, item.nif);
					}
				}
				if (st.pending == 0) {
					DetachLeft(st.id);
				}
				const auto id = st.id;
				MaybeForget(id);  // may erase st
				return totalTies;
			}

			// forget the actor once nothing is on, every item is back on its standing file and no swap is on its way
			void MaybeForget(RE::FormID a_id)
			{
				auto s = actors.find(a_id);
				if (s == actors.end()) {
					return;
				}
				auto& st = s->second;
				if (st.seatOn || st.hugOn || st.pending > 0 || st.applyQueued || st.awaiting3D || st.applyAt != std::chrono::steady_clock::time_point{}) {
					return;
				}
				if (!std::ranges::all_of(st.items, [](auto& kv) { return Lower(kv.second.current) == Lower(kv.second.standing) && kv.second.seats.empty(); })) {
					return;
				}
				if (std::ranges::any_of(st.items, [](auto& kv) { return Lower(kv.second.standing) != Lower(kv.second.nif); })) {
					return;  // seat-swap pairs keep their state
				}
				Forget(a_id);
			}

			// a swap of this actor was answered (ok or not)
			void Answered(RE::FormID a_id)
			{
				auto s = actors.find(a_id);
				if (s == actors.end()) {
					return;
				}
				if (s->second.pending > 0) {
					--s->second.pending;
				}
				if (s->second.pending == 0) {
					DetachLeft(a_id);
				}
				MaybeForget(a_id);
			}

			// About once a second: actors that left the world while an item may still have been on a Settle copy, and are
			// back (3D loaded): apply, which switches the item back to its own file (see Apply, item.uncertain).
			void WatchReturns()
			{
				const auto now = std::chrono::steady_clock::now();
				for (auto& [id, st] : actors) {
					if (st.pending > 0 && now - st.pendingSince > std::chrono::seconds(30) && !RE::UI::GetSingleton()->GameIsPaused()) {
						SKSE::log::info("    {:08X}: {} physics swap(s) never answered", id, st.pending);
						st.pending = 0;
						DetachLeft(id);
						if (!st.seatOn && !st.hugOn) {
							QueueApply(st);
						}
					}
					if (st.applyAt != std::chrono::steady_clock::time_point{} && now >= st.applyAt && st.pending == 0) {
						st.applyAt = {};
						QueueApply(st);
					}
				}
				std::vector<RE::FormID> ids;
				for (const auto& [id, files] : ran) {
					auto s = actors.find(id);
					if (s != actors.end() && (!s->second.awaiting3D || s->second.pending > 0 || s->second.applyQueued)) {
						continue;
					}
					ids.push_back(id);
				}
				for (auto id : ids) {
					auto* actor = RE::TESForm::LookupByID<RE::Actor>(id);
					if (!actor) {
						ran.erase(id);
						Forget(id);
						continue;
					}
					if (!actor->Get3D(false)) {
						returning.erase(id);
						continue;
					}
					// give FSMP a moment to attach the outfit to the new 3D before swapping
					auto [r, first] = returning.try_emplace(id, now);
					if (now - r->second < std::chrono::seconds(1)) {
						continue;
					}
					returning.erase(r);
					auto& st = State(id);
					st.awaiting3D = false;
					Unfreeze(st);
					SKSE::log::info("+++ {:08X}: back with an item FSMP last ran on a Settle copy: applying", id);
					QueueApply(st);
				}
			}

			// After an actor's outfit went back to its own file: FSMP's swap keeps the seated pose on purpose, and cloth that
			// was pressed onto the legs can stay caught on the outfit's body collision. DynamicHDT.ResetPhysics(actor, full =
			// true) starts it clean from the rest pose, but that is a visible jump of everything simulated on the actor, hair
			// too. So (2.1.0) it waits until the actor really stands, and is only done if the cloth is still caught then.
			// Held while the Wait/Sleep or loading menu is open (time skips move NPCs without an FSMP reset), skipped if the
			// actor sat down again meanwhile.
			void ResetStood()
			{
				if (auto* ui = RE::UI::GetSingleton();
					ui && (ui->IsMenuOpen(RE::SleepWaitMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME))) {
					return;
				}
				constexpr auto  kSettle = std::chrono::milliseconds(1000);  // standing this long
				constexpr float kCaught = 15.0f;                            // units from the rest pose
				constexpr float kMore = 10.0f;      // further out than the outfit hangs by itself
				constexpr float kMostHang = 60.0f;
				const auto now = PerfClock::now();
				for (auto it = resets.begin(); it != resets.end();) {
					const auto id = it->first;
					auto*      actor = RE::TESForm::LookupByID<RE::Actor>(id);
					auto*      root = actor ? actor->Get3D(false) : nullptr;
					auto       s = actors.find(id);
					if (!root || (s != actors.end() && (s->second.seatOn || s->second.hugOn))) {
						if (auto h = hangs.find(id); h != hangs.end()) {
							h->second.measure = false;
						}
						it = resets.erase(it);
						continue;
					}
					if (actor->AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal) {
						it->second = now;  // still getting up
						++it;
						continue;
					}
					if (now - it->second < kSettle) {
						++it;
						continue;
					}
					resets.erase(it);
					const float gap = RestGap(root, root->world, false);
					const auto  worn = FormIDs(WornArmor(actor));
					auto&       hang = hangs[id];
					if (hang.worn != worn) {
						hang = { worn };
					}
					if (hang.measure) {
						// a second after a reset: this is how the outfit hangs when nothing is caught
						hang.measure = false;
						hang.gap = std::min(gap, kMostHang);
						SKSE::log::info("--- {:08X}: after the reset this outfit hangs {:.0f} units from its rest pose", id, gap);
						return;
					}
					if (gap <= std::max(kCaught, hang.gap + kMore)) {
						SKSE::log::info("--- {:08X}: cloth hangs freely after standing up ({:.0f} units from its rest pose), no reset needed", id, gap);
						return;  // one actor per frame
					}
					auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
					if (!vm) {
						return;
					}
					auto* args = RE::MakeFunctionArguments(std::move(actor), true);
					RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
					if (Called(vm->DispatchStaticCall("DynamicHDT", "ResetPhysics", args, none), "ResetPhysics")) {
						SKSE::log::info("--- {:08X}: cloth still {:.0f} units from its rest pose after standing up: physics reset (clean start)", id, gap);
						hang.measure = true;
						resets.insert_or_assign(id, now);
					}
					return;  // one per frame: FSMP rebuilds everything the actor wears
				}
			}

		public:
			void ResetPending()
			{
				for (auto& [id, st] : actors) {
					if (st.pending > 0) {
						// FSMP may still run the seated copy if this 3D stayed: apply again once FSMP has built the outfits
						st.applyAt = std::chrono::steady_clock::now() + std::chrono::seconds(3);
					}
					st.pending = 0;
					DetachLeft(id);
				}
			}

			// Settle has turned itself off: take its meshes away, forget everything.
			void DropAll()
			{
				g_swaps.clear();
				for (auto& [id, st] : actors) {
					for (auto& [key, item] : st.items) {
						item.DropClones();
					}
				}
				for (auto& [id, clones] : leaving) {
					Detach(clones);
				}
				actors.clear();
				leaving.clear();
				ran.clear();
				returning.clear();
				resets.clear();
				hangs.clear();
				freezeQueue.clear();
				reportQueue.clear();
				applyQueue.clear();
				handles.clear();
			}

		private:

			std::unordered_map<RE::FormID, ActorState>        actors;
			std::unordered_map<RE::FormID, std::unordered_map<std::string, std::string>> ran;  // see RanFor
			std::chrono::steady_clock::time_point             lastWatch{};
			std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> returning;  // 3D back since
			std::unordered_map<RE::FormID, PerfClock::time_point> resets;  // when the outfit went back to its own file, see ResetStood
			struct Hang
			{
				std::vector<RE::FormID> worn;
				float                   gap = 0.0f;
				bool                    measure = false;
			};
			std::unordered_map<RE::FormID, Hang>              hangs;  // how far an outfit hangs from its rest pose by itself, see ResetStood
			std::deque<RE::FormID>                            applyQueue;  // actors to Apply, one per frame
			std::unordered_map<RE::FormID, std::vector<Clone>> leaving;  // see Leave
			std::vector<RE::FormID>                           freezeQueue;
			std::vector<std::pair<RE::FormID, std::string>>   reportQueue;
			std::unordered_map<std::string, hdt::world::HugParams> hugOverrides;  // by lower-case physics path
			std::unordered_map<hdt::world::Handle, RE::FormID> handles;
			hdt::world::Handle                                next = 1;
			bool                                              warnedFriction = false;
		};
	}

	namespace
	{
		World* g_world = nullptr;

		void DropEverything()
		{
			if (g_world) {
				g_world->DropAll();
			}
		}
	}

	void EveryFrame()
	{
		if (g_world) {
			g_world->OnLateFrame();
			NextSwap();
			g_world->Hold();
		}
	}

	bool Running() { return g_world && !g_off; }
	bool TurnedOff() { return g_off; }

	bool WearsCloth(RE::Actor* a_actor) { return !WornPhysicsPaths(a_actor, WornArmor(a_actor)).empty(); }

	std::string TakeNotice() { return std::exchange(g_notice, {}); }

	bool ReadyToFreeze(RE::FormID a_actor) { return g_world && !g_off && g_world->ReadyToFreeze(a_actor); }

	void Refresh(RE::FormID a_actor)
	{
		if (g_world && !g_off) {
			g_world->Refresh(a_actor);
		}
	}

	void OnSaveLoaded()
	{
		++g_loadGen;
		g_swaps.clear();
		g_modelPhysics.clear();
		g_physics.clear();
		if (g_world) {
			g_world->ResetPending();  // swaps queued before the load were dropped with the old game's scripts
		}
	}

	void HoldSeat(RE::FormID a_actor, double a_seconds)
	{
		if (g_world && !g_off) {
			g_world->HoldSeat(a_actor, a_seconds);
		}
	}

	void SetPerfLog(bool a_on)
	{
		g_perfLog = a_on;
	}

	void PerfMark(const char* a_what)
	{
		if (g_world) {
			PerfNote(a_what);
		}
	}

	void SetRideProbe(RE::FormID a_actor, bool a_on)
	{
		if (!a_on) {
			g_rideProbes.erase(a_actor);
		} else if (g_world && mainq::Hooked()) {
			g_rideProbes.try_emplace(a_actor);
		}
	}

	void QueueSeatReport(RE::FormID a_actor, const char* a_label)
	{
		if (g_world && mainq::Hooked()) {
			g_world->QueueReport(a_actor, a_label ? a_label : "");
		}
	}

	hdt::world::IWorldCollision* Get()
	{
		// FSMP's script, the only way in. Looked up like the game does (loose or in an archive), and once more on disk.
		{
			RE::BSResourceNiBinaryStream script("Scripts\\DynamicHDT.pex");
			std::error_code              ec;
			if (!script.good() && !std::filesystem::exists("Data/Scripts/DynamicHDT.pex", ec)) {
				g_off = true;
				g_notice = "Settle is off: Scripts\\DynamicHDT.pex from Faster HDT-SMP is missing. Reinstall Faster HDT-SMP.";
				SKSE::log::error("Scripts\\DynamicHDT.pex not found. It comes with Faster HDT-SMP; reinstall that mod with all its files.");
				return nullptr;
			}
		}
		static World world;
		g_world = &world;
		std::uint32_t cap = 0;
		if (!Template(1, cap)) {
			SKSE::log::error("official FSMP mode: seat template meshes\\{} not found", kTemplateNif);
			return nullptr;
		}
		// Generated physics copies are only needed while their sit/ride lasts (swaps are not persisted, and FSMP
		// builds every item from its NIF after a load), so the previous sessions' copies are removed at startup,
		// before anything is swapped. Only Settle's own settle_*.xml files.
		std::error_code ec;
		std::uint32_t   removed = 0;
		try {  // directory iteration can throw; a leftover file is harmless, a crash at startup is not
			for (const auto& e : std::filesystem::directory_iterator(kGenDirOnDisk, ec)) {
				const auto name = e.path().filename().wstring();
				if (name.starts_with(L"settle_") && name.ends_with(L".xml") && e.is_regular_file(ec) && std::filesystem::remove(e.path(), ec)) {
					++removed;
				}
			}
		} catch (const std::exception& ex) {
			SKSE::log::warn("official FSMP mode: could not clear old generated physics files: {}", ex.what());
		}
		if (removed) {
			SKSE::log::info("official FSMP mode: removed {} generated physics files from the last session", removed);
		}
		return &world;
	}
}
