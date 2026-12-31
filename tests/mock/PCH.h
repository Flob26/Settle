#pragma once
// Offline tests: a very small stand-in for the parts of Skyrim, SKSE and Faster HDT-SMP that Settle touches.
// Not a simulation of the game. It keeps the rules Settle depends on: node trees and names, worn armor, the script
// engine answering some frames later, and FSMP's SwapPhysicsFile / ResetPhysics as written in FSMP 4.1.1's source.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <immintrin.h>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <unordered_set>
#include <vector>
using namespace std::literals;

namespace std::chrono
{
	struct fake_clock
	{
		using duration = std::chrono::nanoseconds;
		using rep = duration::rep;
		using period = duration::period;
		using time_point = std::chrono::time_point<fake_clock>;
		static constexpr bool    is_steady = true;
		static inline time_point t{ std::chrono::hours(1) };
		static time_point        now() { return t; }
	};
}
#define steady_clock fake_clock

namespace RE
{
	using FormID = std::uint32_t;
	inline std::string LowerS(std::string s)
	{
		for (auto& c : s) c = (char)std::tolower((unsigned char)c);
		return s;
	}
	inline void* malloc(std::size_t n) { return ::malloc(n); }

	struct BSFixedString
	{
		const char* p = "";
		BSFixedString() = default;
		BSFixedString(const char* s) { p = Intern(s ? s : ""); }
		BSFixedString(const std::string& s) : BSFixedString(s.c_str()) {}
		const char* c_str() const { return p; }
		const char* data() const { return p; }
		static const char* Intern(const std::string& s)
		{
			static std::unordered_map<std::string, std::unique_ptr<std::string>> pool;  // first spelling wins, like the game
			auto& e = pool[LowerS(s)];
			if (!e) e = std::make_unique<std::string>(s);
			return e->c_str();
		}
		bool operator==(const BSFixedString& o) const { return p == o.p; }
	};

	struct NiPoint3
	{
		float    x = 0, y = 0, z = 0;
		NiPoint3 operator+(const NiPoint3& o) const { return { x + o.x, y + o.y, z + o.z }; }
		NiPoint3 operator-(const NiPoint3& o) const { return { x - o.x, y - o.y, z - o.z }; }
		NiPoint3 operator*(float s) const { return { x * s, y * s, z * s }; }
		NiPoint3 operator/(float s) const { return { x / s, y / s, z / s }; }
		NiPoint3& operator+=(const NiPoint3& o) { return *this = *this + o; }
		float    Length() const { return std::sqrt(x * x + y * y + z * z); }
		float    GetDistance(const NiPoint3& o) const { return (*this - o).Length(); }
	};
	struct NiMatrix3
	{
		float entry[3][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
	};
	struct NiTransform
	{
		NiMatrix3 rotate;
		NiPoint3  translate;
		float     scale = 1;
		NiPoint3  R(const NiPoint3& p) const
		{
			auto& e = rotate.entry;
			return { e[0][0] * p.x + e[0][1] * p.y + e[0][2] * p.z, e[1][0] * p.x + e[1][1] * p.y + e[1][2] * p.z, e[2][0] * p.x + e[2][1] * p.y + e[2][2] * p.z };
		}
		NiPoint3    operator*(const NiPoint3& p) const { return R(p) * scale + translate; }
		NiTransform operator*(const NiTransform& o) const
		{
			NiTransform t;
			for (int i = 0; i < 3; ++i)
				for (int j = 0; j < 3; ++j) {
					t.rotate.entry[i][j] = 0;
					for (int k = 0; k < 3; ++k) t.rotate.entry[i][j] += rotate.entry[i][k] * o.rotate.entry[k][j];
				}
			t.translate = *this * o.translate;
			t.scale = scale * o.scale;
			return t;
		}
		NiTransform Invert() const
		{
			NiTransform t;
			for (int i = 0; i < 3; ++i)
				for (int j = 0; j < 3; ++j) t.rotate.entry[i][j] = rotate.entry[j][i];
			t.scale = 1 / scale;
			t.translate = t.R(translate) * (-t.scale);
			return t;
		}
	};

	struct NiRefObject
	{
		int                refs = 0;
		static inline int  alive = 0;
		NiRefObject() { ++alive; }
		NiRefObject(const NiRefObject&) { ++alive; }
		virtual ~NiRefObject() { --alive; }
	};
	template <class T>
	struct NiPointer
	{
		T* p = nullptr;
		NiPointer() = default;
		NiPointer(T* a) : p(a) { if (p) ++p->refs; }
		NiPointer(const NiPointer& o) : NiPointer(o.p) {}
		NiPointer(NiPointer&& o) noexcept : p(o.p) { o.p = nullptr; }
		~NiPointer() { reset(); }
		NiPointer& operator=(NiPointer o) { std::swap(p, o.p); return *this; }
		void       reset(T* a = nullptr)
		{
			if (a) ++a->refs;
			T* old = p;
			p = a;
			if (old && --old->refs == 0) delete old;
		}
		T*   get() const { return p; }
		T*   operator->() const { return p; }
		T&   operator*() const { return *p; }
		explicit operator bool() const { return p; }
		bool operator==(const T* o) const { return p == o; }
	};
	template <class T>
	struct BSTSmartPointer : std::shared_ptr<T>
	{
		BSTSmartPointer() = default;
		explicit BSTSmartPointer(T* a) : std::shared_ptr<T>(a) {}
	};

	struct NiNode;
	struct BSGeometry;
	struct NiUpdateData {};
	struct RTTI { const char* GetName() const { return "bhkRigidBody"; } };

	// ---- Havok
	struct hkVector4
	{
		__m128 quad{};
		hkVector4() = default;
		hkVector4(float x, float y, float z, float w) : quad(_mm_setr_ps(x, y, z, w)) {}
	};
	struct hkRotation { hkVector4 col0{ 1, 0, 0, 0 }, col1{ 0, 1, 0, 0 }, col2{ 0, 0, 1, 0 }; };
	struct hkTransform { hkRotation rotation; hkVector4 translation; };
	struct hkAabb { hkVector4 min, max; };
	enum class hkpShapeType { kTriangle, kConvexVertices, kBox, kList };
	using hkpShapeKey = std::uint32_t;
	struct hkpShapeBuffer {};
	struct hkpShape;
	struct hkpShapeContainer
	{
		std::vector<hkpShape*> shapes;
		hkpShapeKey            GetFirstKey() const { return shapes.empty() ? (hkpShapeKey)-1 : 0; }
		hkpShapeKey            GetNextKey(hkpShapeKey k) const { return k + 1 < shapes.size() ? k + 1 : (hkpShapeKey)-1; }
		const hkpShape*        GetChildShape(hkpShapeKey k, hkpShapeBuffer&) const { return shapes[k]; }
	};
	struct alignas(16) hkpShape
	{
		alignas(16) hkpShapeType type;
		const hkpShapeContainer* container = nullptr;
		std::byte                pad[0x30 - 0x10];
		hkVector4                v[3];  // 0x30, a triangle's corners
		const hkpShapeContainer* GetContainer() const { return container; }
		void                     GetAabbImpl(const hkTransform&, float, hkAabb& b) const
		{
			b.min.quad = _mm_min_ps(v[0].quad, _mm_min_ps(v[1].quad, v[2].quad));
			b.max.quad = _mm_max_ps(v[0].quad, _mm_max_ps(v[1].quad, v[2].quad));
		}
	};
	static_assert(offsetof(hkpShape, v) == 0x30);
	struct FourVectors { hkVector4 x, y, z; };
	struct hkpConvexVerticesShape : hkpShape
	{
		std::int32_t             numVertices = 0;
		std::vector<FourVectors> rotatedVertices;
		std::vector<hkVector4>   planeEquations;
	};
	struct hkpRigidBody
	{
		struct { struct { hkTransform transform; } motionState; } motion;
		const hkpShape* shape = nullptr;
		const hkpShape* GetShape() const { return shape; }
	};
	struct bhkWorldObject : NiRefObject { RTTI* GetRTTI() const { static RTTI r; return &r; } };
	struct bhkRigidBody : bhkWorldObject
	{
		hkpRigidBody  hk;
		hkpRigidBody* GetRigidBody() { return &hk; }
		void          GetTransform(hkTransform& t) { t = hk.motion.motionState.transform; }
		void          GetAabbWorldspace(hkAabb&) {}
	};
	struct bhkNiCollisionObject : NiRefObject
	{
		NiPointer<bhkWorldObject> body;
		bhkNiCollisionObject*     AsBhkNiCollisionObject() { return this; }
	};

	// ---- scene
	struct NiStringExtraData { const char* value; };
	struct TESObjectREFR;
	struct NiAVObject : NiRefObject
	{
		BSFixedString                   name;
		NiNode*                         parent = nullptr;
		NiTransform                     local, world, previousWorld;
		NiPointer<bhkNiCollisionObject> collisionObject;
		std::unique_ptr<NiStringExtraData> marker;
		bool                            culled = false;
		virtual NiNode*                 AsNode() { return nullptr; }
		virtual BSGeometry*             AsGeometry() { return nullptr; }
		template <class T>
		T*          GetExtraData(const char* n) { return std::strcmp(n, "HDT Skinned Mesh Physics Object") == 0 ? marker.get() : nullptr; }
		void        SetAppCulled(bool b) { culled = b; }
		NiAVObject* GetObjectByName(const BSFixedString& n);
		void        Update(NiUpdateData&);
	};
	struct NiNode : NiAVObject
	{
		static NiNode* Create(int) { return new NiNode; }
		std::vector<NiPointer<NiAVObject>>  children;
		std::vector<NiPointer<NiAVObject>>& GetChildren() { return children; }
		NiNode*                             AsNode() override { return this; }
		void AttachChild(NiAVObject* c, bool = false)
		{
			NiPointer<NiAVObject> k(c);
			if (c->parent) c->parent->DetachChild(c);
			c->parent = this;
			children.push_back(k);
		}
		void DetachChild(NiAVObject* c)
		{
			for (auto it = children.begin(); it != children.end(); ++it)
				if (it->get() == c) {
					NiPointer<NiAVObject> k = *it;
					children.erase(it);
					c->parent = nullptr;
					return;
				}
		}
		~NiNode() override
		{
			for (auto& c : children) c->parent = nullptr;
		}
	};
	inline NiAVObject* NiAVObject::GetObjectByName(const BSFixedString& n)
	{
		if (name == n) return this;
		if (auto* nd = AsNode())
			for (auto& c : nd->children)
				if (auto* r = c->GetObjectByName(n)) return r;
		return nullptr;
	}
	inline void NiAVObject::Update(NiUpdateData& d)
	{
		previousWorld = world;
		world = parent ? parent->world * local : local;
		if (auto* nd = AsNode())
			for (auto& c : nd->children) c->Update(d);
	}
	struct NiSkinData : NiRefObject { std::uint32_t n = 1; std::uint32_t GetBoneCount() const { return n; } };
	struct NiSkinInstance : NiRefObject
	{
		std::vector<NiAVObject*>  bonesV;
		std::vector<NiTransform*> worldV;
		NiAVObject**              bones = nullptr;
		NiTransform**             boneWorldTransforms = nullptr;
		NiAVObject*               rootParent = nullptr;
		NiPointer<NiSkinData>     skinData;
		NiSkinInstance(std::size_t n) : bonesV(n), worldV(n), bones(bonesV.data()), boneWorldTransforms(worldV.data()), skinData(new NiSkinData) { skinData->n = (std::uint32_t)n; }
	};
	struct BSGeometry : NiAVObject
	{
		struct RT { NiPointer<NiSkinInstance> skinInstance; } rt;
		RT&         GetGeometryRuntimeData() { return rt; }
		BSGeometry* AsGeometry() override { return this; }
	};
	struct BSSpinLock {};
	struct BSSpinLockGuard { BSSpinLockGuard(BSSpinLock&) {} };
	struct BSDynamicTriShape : BSGeometry
	{
		struct DT { void* dynamicData = nullptr; std::uint32_t dataSize = 0; BSSpinLock lock; } dt;
		DT&         GetDynamicTrishapeRuntimeData() { return dt; }
		NiAVObject* Clone()
		{
			auto* c = new BSDynamicTriShape;
			c->name = name;
			c->rt.skinInstance = new NiSkinInstance(1);
			c->dt = dt;
			c->dt.dynamicData = ::malloc(dt.dataSize);
			std::memcpy(c->dt.dynamicData, dt.dynamicData, dt.dataSize);
			return c;
		}
		~BSDynamicTriShape() override { ::free(dt.dynamicData); }
	};

	// ---- forms
	struct TESForm : NiRefObject
	{
		FormID                                             id = 0;
		static inline std::unordered_map<FormID, TESForm*> all;
		TESForm(FormID a = 0) : id(a) { if (a) all[a] = this; }
		~TESForm() override { if (id) all.erase(id); }
		FormID GetFormID() const { return id; }
		template <class T>
		T* As() { return dynamic_cast<T*>(this); }
		template <class T>
		static T* LookupByID(FormID i) { auto it = all.find(i); return it == all.end() ? nullptr : dynamic_cast<T*>(it->second); }
	};
	struct TESBoundObject : TESForm
	{
		using TESForm::TESForm;
		std::string name;
		const char* GetName() const { return name.c_str(); }
	};
	struct TESRace : TESForm {};
	struct SEX { enum E { kMale, kFemale }; };
	struct TESModel { std::string m; const char* GetModel() const { return m.c_str(); } };
	struct TESObjectARMA : TESForm
	{
		using TESForm::TESForm;
		TESModel bipedModels[2];
		bool     IsValidRace(TESRace*) const { return true; }
	};
	struct BGSBipedObjectForm { enum class BipedObjectSlot : std::uint32_t {}; };
	struct TESObjectARMO : TESBoundObject
	{
		using TESBoundObject::TESBoundObject;
		std::uint32_t               slots = 1;
		std::vector<TESObjectARMA*> armorAddons;
	};
	struct TESFurniture : TESBoundObject
	{
		using TESBoundObject::TESBoundObject;
		struct WorkBenchData { enum class BenchType { kNone, kForge }; struct { BenchType v = BenchType::kNone; BenchType get() const { return v; } } benchType; } workBenchData;
	};
	struct InventoryEntryData { TESBoundObject* object; bool worn; bool IsWorn() const { return worn; } };
	struct InventoryChanges { std::list<InventoryEntryData*>* entryList; };
	struct TESNPC : TESForm { SEX::E sex = SEX::kFemale; SEX::E GetSex() const { return sex; } };

	template <class T>
	struct Handle { FormID id = 0; NiPointer<T> get() const { return NiPointer<T>(TESForm::LookupByID<T>(id)); } };
	struct Actor;
	using ActorHandle = Handle<Actor>;
	using ObjectRefHandle = Handle<TESObjectREFR>;

	enum class SIT_SLEEP_STATE { kNormal, kWantToSit, kWaitingForSitAnim, kIsSitting, kRidingMount, kWantToStand };
	struct ActorState { SIT_SLEEP_STATE s = SIT_SLEEP_STATE::kNormal; SIT_SLEEP_STATE GetSitSleepState() const { return s; } };

	struct TESObjectREFR : TESForm
	{
		using TESForm::TESForm;
		std::string       name;
		TESBoundObject*   base = nullptr;
		NiPointer<NiNode> root;
		NiPoint3          pos;
		const char*       GetName() const { return name.c_str(); }
		TESBoundObject*   GetBaseObject() const { return base; }
		NiAVObject*       Get3D() const { return root.get(); }
		NiPoint3          GetPosition() const { return pos; }
		ObjectRefHandle   GetHandle() const { return { id }; }
	};
	struct Actor : TESObjectREFR
	{
		using TESObjectREFR::TESObjectREFR;
		TESNPC                         npc;
		TESRace                        race;
		ActorState                     st;
		bool                           mounted = false;
		FormID                         furniture = 0;
		std::list<InventoryEntryData>  inv;
		std::list<InventoryEntryData*> invP;
		InventoryChanges               changes{ &invP };
		static inline int              inventoryPasses = 0;
		using TESObjectREFR::Get3D;
		NiPointer<NiNode> root1;  // the 1st-person skeleton
		NiAVObject*       Get3D(bool a_first) const { return a_first && root1 ? root1.get() : root.get(); }
		NiAVObject*       Get3D1(bool) const { return root.get(); }
		TESNPC*           GetActorBase() { return &npc; }
		TESRace*          GetRace() { return &race; }
		InventoryChanges* GetInventoryChanges() { ++inventoryPasses; return &changes; }
		TESObjectARMO*    GetWornArmor(BGSBipedObjectForm::BipedObjectSlot s)
		{
			++inventoryPasses;
			for (auto* e : invP)
				if (auto* a = dynamic_cast<TESObjectARMO*>(e->object); a && e->worn && (a->slots & (std::uint32_t)s)) return a;
			return nullptr;
		}
		bool            IsOnMount() const { return mounted; }
		ActorState*     AsActorState() { return &st; }
		bool            GetMount(NiPointer<Actor>&) { return false; }
		ObjectRefHandle GetOccupiedFurniture() const { return { furniture }; }
		ActorHandle     GetHandle() const { return { id }; }
	};
	struct PlayerCharacter : Actor
	{
		using Actor::Actor;
		static inline PlayerCharacter* p = nullptr;
		static PlayerCharacter*        GetSingleton() { return p; }
	};
	struct ProcessLists { std::vector<ActorHandle> highActorHandles; static ProcessLists* GetSingleton() { static ProcessLists l; return &l; } };

	// ---- resources
	namespace BSResource { enum class ErrorCode { kNone, kNotExist }; }
	namespace BSModelDB
	{
		namespace DBTraits { struct ArgsType {}; }
		inline std::unordered_map<std::string, NiPointer<NiNode>> models;
		inline BSResource::ErrorCode Demand(const char* m, NiPointer<NiNode>& r, const DBTraits::ArgsType&)
		{
			auto it = models.find(LowerS(m));
			if (it == models.end()) return BSResource::ErrorCode::kNotExist;
			r = it->second;
			return BSResource::ErrorCode::kNone;
		}
	}
	inline std::unordered_map<std::string, std::string> files;  // lower-case Data-relative path -> text
	inline std::optional<std::string>                   ReadData(const std::string& a_path)
	{
		if (auto it = files.find(LowerS(a_path)); it != files.end()) return it->second;
		auto p = "Data/" + a_path;
		std::ranges::replace(p, '\\', '/');
		std::ifstream f(p, std::ios::binary);
		if (!f) return std::nullopt;
		return std::string(std::istreambuf_iterator<char>(f), {});
	}
	struct BSResourceNiBinaryStream
	{
		struct S { std::uint32_t totalSize; };
		std::unique_ptr<S>         stream;
		std::optional<std::string> t;
		static inline int          reads = 0;
		BSResourceNiBinaryStream(const char* p) : t(ReadData(p)) { ++reads; if (t) stream = std::make_unique<S>(S{ (std::uint32_t)t->size() }); }
		bool good() const { return t.has_value(); }
		void read(char* d, std::uint32_t n) { std::memcpy(d, t->data(), n); }
	};

	// ---- script engine
	struct FunctionArgs { FormID actor = 0; std::string a, b; bool flag = false; };
	namespace BSScript
	{
		struct Object {};
		struct Variable { bool v = false; bool IsBool() const { return true; } bool GetBool() const { return v; } };
		struct IStackCallbackFunctor { virtual ~IStackCallbackFunctor() = default; virtual void operator()(Variable) = 0; virtual void SetObject(const BSTSmartPointer<Object>&) = 0; };
		namespace Internal
		{
			struct VirtualMachine
			{
				struct Call { std::string fn; FunctionArgs args; BSTSmartPointer<IStackCallbackFunctor> cb; int due; };
				std::deque<Call>       calls;
				bool                   hasScript = true;
				int                    dispatched = 0;
				int                    delay = 3;
				static VirtualMachine* GetSingleton() { static VirtualMachine vm; return &vm; }
				bool                   DispatchStaticCall(const char*, const char* fn, FunctionArgs* a, BSTSmartPointer<IStackCallbackFunctor>& cb)
				{
					++dispatched;
					std::unique_ptr<FunctionArgs> own(a);
					if (!hasScript) return false;
					calls.push_back({ fn, *a, cb, delay });
					return true;
				}
			};
		}
	}
	inline FunctionArgs* MakeFunctionArguments(Actor*&& a, BSFixedString o, BSFixedString n, bool, bool) { return new FunctionArgs{ a->GetFormID(), o.c_str(), n.c_str(), false }; }
	inline FunctionArgs* MakeFunctionArguments(Actor*&& a, bool f) { return new FunctionArgs{ a->GetFormID(), {}, {}, f }; }

	struct SleepWaitMenu { static constexpr const char* MENU_NAME = "Sleep/Wait Menu"; };
	struct LoadingMenu { static constexpr const char* MENU_NAME = "Loading Menu"; };
	struct UI
	{
		bool       paused = false;
		static UI* GetSingleton() { static UI u; return &u; }
		bool       IsMenuOpen(const char*) const { return false; }
		bool       GameIsPaused() const { return paused; }
	};
	namespace SendHUDMessage { inline std::vector<std::string> shown; inline void ShowHUDMessage(const char* m) { shown.push_back(m); } }

	enum class BSEventNotifyControl { kContinue };
	template <class T> struct BSTEventSource {};
	template <class T> struct BSTEventSink { virtual ~BSTEventSink() = default; virtual BSEventNotifyControl ProcessEvent(const T*, BSTEventSource<T>*) = 0; };
	struct TESFurnitureEvent
	{
		enum class FurnitureEventType { kEnter, kExit };
		NiPointer<Actor>         actor;
		NiPointer<TESObjectREFR> targetFurniture;
		FurnitureEventType       type;
	};
	struct ScriptEventSourceHolder
	{
		std::vector<BSTEventSink<TESFurnitureEvent>*> sinks;
		static ScriptEventSourceHolder* GetSingleton() { static ScriptEventSourceHolder h; return &h; }
		template <class T> void AddEventSink(BSTEventSink<T>* s) { sinks.push_back(s); }
	};
}
template <class T, class U>
T netimmerse_cast(U* u) { return dynamic_cast<T>(u); }

namespace REL
{
	struct Version { int a, b, c, d; std::string string(const char*) const { return "1.6.1170"; } };
	struct VariantID { VariantID(int, int, int) {} };
	struct VariantOffset { VariantOffset(std::size_t, std::size_t, std::size_t) {} };
	struct Module
	{
		static Module&     get() { static Module m; return m; }
		static bool        IsAtLeast(Version) { return false; }
		Version            version() const { return {}; }
	};
	inline std::uint8_t callByte = 0xE8;
	template <class T>
	struct Relocation
	{
		std::function<void(void*)> f;
		Relocation() = default;
		Relocation(VariantID, VariantOffset) {}
		Relocation& operator=(std::function<void(void*)> g) { f = std::move(g); return *this; }
		std::uintptr_t address() const { return reinterpret_cast<std::uintptr_t>(&callByte); }
		void operator()(void* p) const { f(p); }
	};
}

namespace mock { void FsmpSync(); inline std::optional<bool> (*directSwap)(RE::FormID, const std::string&, const std::string&) = nullptr; inline void (*thunk)(void*) = nullptr; inline bool verbose = false; inline std::vector<std::string> log; }
namespace SKSE
{
	namespace log
	{
		template <class... A> void put(const char* l, std::format_string<A...> f, A&&... a)
		{
			auto s = std::format(f, std::forward<A>(a)...);
			if (mock::verbose) std::cout << "      [" << l << "] " << s << "\n";
			mock::log.push_back(l + (" "s + s));
		}
		template <class... A> void info(std::format_string<A...> f, A&&... a) { put("I", f, std::forward<A>(a)...); }
		template <class... A> void warn(std::format_string<A...> f, A&&... a) { put("W", f, std::forward<A>(a)...); }
		template <class... A> void error(std::format_string<A...> f, A&&... a) { put("E", f, std::forward<A>(a)...); }
		template <class... A> void critical(std::format_string<A...> f, A&&... a) { put("C", f, std::forward<A>(a)...); }
		inline std::optional<std::filesystem::path> log_directory() { return std::nullopt; }
	}
	struct TaskInterface { std::mutex m; std::vector<std::function<void()>> q; void AddTask(std::function<void()> f) { std::scoped_lock l(m); q.push_back(std::move(f)); } };
	inline TaskInterface* GetTaskInterface() { static TaskInterface t; return &t; }
	struct MessagingInterface
	{
		enum { kPostLoad, kDataLoaded, kPreLoadGame, kPostLoadGame, kNewGame };
		struct Message { std::uint32_t type; void* data = nullptr; };
		void (*listener)(Message*) = nullptr;
		bool RegisterListener(void (*f)(Message*)) { listener = f; return true; }
		bool RegisterListener(const char*, void (*)(Message*)) { return true; }
	};
	inline MessagingInterface* GetMessagingInterface() { static MessagingInterface m; return &m; }
	struct LoadInterface {};
	inline void Init(const LoadInterface*) {}
	struct PluginDeclaration { static PluginDeclaration* GetSingleton() { static PluginDeclaration d; return &d; } REL::Version GetVersion() const { return {}; } };
	struct Trampoline { template <int N> std::function<void(void*)> write_call(std::uintptr_t, void (*t)(void*)) { mock::thunk = t; return [](void*) { mock::FsmpSync(); }; } };
	inline Trampoline& GetTrampoline() { static Trampoline t; return t; }
	inline void AllocTrampoline(std::size_t) {}
}
#define SKSEPluginLoad(...) bool SettleLoad(__VA_ARGS__)
