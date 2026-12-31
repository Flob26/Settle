// SPDX-License-Identifier: GPL-3.0-or-later
// Settle - Copyright (C) 2026 Robert. This program comes with ABSOLUTELY NO WARRANTY; see LICENSE.
// Settle - Seat Collision for SMP Cloth (SKSE plugin). Runs on the official Faster HDT-SMP (OfficialWorld.h); the
// modified hdtsmp64.dll of Settle 1.x is still recognised.
// - Everything happens on the main thread, once per frame (MainQueue.h).
// - Seat collision: when an actor sits down, the furniture's Havok collision triangles are read in world space, the
//   seat is found among them (SeatMesh.h) and handed over as a collider for that actor's SMP cloth; removed on exit.
// - Seated hug: short skirts get their lower cloth bones tied to the thighs/shins while seated (and locked after
//   fHugFreezeDelay); long skirts (fHugLongSkirt) keep plain physics + seat collision.
// - Per-outfit hug overrides: Data\SKSE\Plugins\Settle\HugOverrides\*.ini ([physics xml path] + fHug* keys,
//   or bIgnore = 1: that item is never tied to the legs, sitting or riding; it still rests on seats).
// - Actors already seated (a save loads, a cell loads, the player comes near) are found by a 0.5 s poll.
// - Riding: riders get the hug too (thighs only, [Riding] fRide* keys); found by the same poll.
// - Seat swap: Data\SKSE\Plugins\Settle\SeatSwap\*.ini ("standing physics XML = seated physics XML").
// Settings: Data\SKSE\Plugins\Settle.ini, read again when someone sits. Log: Documents\My Games\Skyrim Special Edition\SKSE\Settle.log

#include "WorldCollisionAPI.h"
#include "OfficialWorld.h"
#include "MainQueue.h"
#include "SeatMesh.h"
#include "SmpXml.h"

namespace
{
	constexpr float kHavokToGame = 69.99125f;

	struct V3
	{
		float x{}, y{}, z{};
		V3 operator+(const V3& o) const { return { x + o.x, y + o.y, z + o.z }; }
		V3 operator-(const V3& o) const { return { x - o.x, y - o.y, z - o.z }; }
		V3 operator*(float s) const { return { x * s, y * s, z * s }; }
	};

	V3 ToV3(const RE::hkVector4& a_v)
	{
		alignas(16) float f[4];
		_mm_store_ps(f, a_v.quad);
		return { f[0], f[1], f[2] };
	}

	std::string Fmt(const V3& a_v) { return std::format("({:.1f}, {:.1f}, {:.1f})", a_v.x, a_v.y, a_v.z); }

	RE::hkTransform Identity()
	{
		RE::hkTransform t;
		t.rotation.col0 = RE::hkVector4(1.0f, 0.0f, 0.0f, 0.0f);
		t.rotation.col1 = RE::hkVector4(0.0f, 1.0f, 0.0f, 0.0f);
		t.rotation.col2 = RE::hkVector4(0.0f, 0.0f, 1.0f, 0.0f);
		t.translation = RE::hkVector4(0.0f, 0.0f, 0.0f, 0.0f);
		return t;
	}

	// hkpTriangleShape is not in CommonLib. Havok 2010 layout: hkpConvexShape (0x28) +
	// u16 weldingInfo (0x28), u8 weldingType (0x2A), u8 isExtruded (0x2B), vertexA/B/C at 0x30/0x40/0x50.
	struct TriangleShapeView
	{
		static const RE::hkVector4* Vertices(const RE::hkpShape* a_shape)
		{
			return reinterpret_cast<const RE::hkVector4*>(reinterpret_cast<const std::byte*>(a_shape) + 0x30);
		}
	};

	struct Tri
	{
		V3 a, b, c;  // local to the rigid body, game units
	};

	struct BodyTris
	{
		std::string     node;
		RE::hkTransform bodyXf;    // Havok units
		RE::NiTransform nodeWorld;
		RE::hkAabb      worldAabb;  // Havok units
		std::vector<Tri> tris;
		int             otherShapes = 0;
		int             layoutBad = 0;
		int             hulls = 0;
		int             boxFallbacks = 0;
		std::vector<int> otherTypes;
		std::string     rtti;
		bool            hasT = false;      // bhkRigidBodyT: extra local transform between node and shape
		V3              tTrans{};          // game units
		float           tQuat[4]{ 0, 0, 0, 1 };
		RE::hkTransform motionXf;          // hkpRigidBody motion state (Havok units)
	};

	// Fallback for primitive shapes (box, capsule, sphere, ...): the shape's local AABB as 12 triangles.
	void BoxTris(const RE::hkpShape* a_shape, BodyTris& a_out)
	{
		RE::hkAabb box;
		a_shape->GetAabbImpl(Identity(), 0.0f, box);
		const V3 n = ToV3(box.min) * kHavokToGame, x = ToV3(box.max) * kHavokToGame;
		const V3 c[8] = { { n.x, n.y, n.z }, { x.x, n.y, n.z }, { x.x, x.y, n.z }, { n.x, x.y, n.z },
			{ n.x, n.y, x.z }, { x.x, n.y, x.z }, { x.x, x.y, x.z }, { n.x, x.y, x.z } };
		const int f[12][3] = { { 0, 2, 1 }, { 0, 3, 2 }, { 4, 5, 6 }, { 4, 6, 7 }, { 0, 1, 5 }, { 0, 5, 4 },
			{ 1, 2, 6 }, { 1, 6, 5 }, { 2, 3, 7 }, { 2, 7, 6 }, { 3, 0, 4 }, { 3, 4, 7 } };
		for (const auto& t : f) {
			a_out.tris.push_back({ c[t[0]], c[t[1]], c[t[2]] });
		}
		++a_out.boxFallbacks;
	}

	// Convex hull -> triangles: for each plane equation, take the vertices lying on it, sort them around
	// the plane normal (counter-clockwise, so triangle normals point outward) and fan-triangulate.
	bool HullTris(const RE::hkpConvexVerticesShape* a_cv, BodyTris& a_out)
	{
		std::vector<V3> verts;
		for (std::int32_t i = 0; i < a_cv->numVertices; ++i) {
			const auto& four = a_cv->rotatedVertices[i / 4];
			alignas(16) float xs[4], ys[4], zs[4];
			_mm_store_ps(xs, four.x.quad);
			_mm_store_ps(ys, four.y.quad);
			_mm_store_ps(zs, four.z.quad);
			verts.push_back({ xs[i % 4], ys[i % 4], zs[i % 4] });  // Havok units
		}
		if (verts.size() < 4 || a_cv->planeEquations.empty()) {
			return false;
		}
		std::size_t added = 0;
		for (const auto& pe : a_cv->planeEquations) {
			alignas(16) float q[4];
			_mm_store_ps(q, pe.quad);
			const V3 nrm{ q[0], q[1], q[2] };
			std::vector<V3> on;
			for (const auto& v : verts) {
				if (std::fabs(nrm.x * v.x + nrm.y * v.y + nrm.z * v.z + q[3]) < 1e-3f) {
					on.push_back(v);
				}
			}
			if (on.size() < 3) {
				continue;
			}
			V3 ctr{};
			for (const auto& v : on) {
				ctr = ctr + v;
			}
			ctr = ctr * (1.0f / static_cast<float>(on.size()));
			// in-plane basis u, w with u x w = n
			V3 u = on[0] - ctr;
			const float ul = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
			if (ul < 1e-6f) {
				continue;
			}
			u = u * (1.0f / ul);
			const V3 w{ nrm.y * u.z - nrm.z * u.y, nrm.z * u.x - nrm.x * u.z, nrm.x * u.y - nrm.y * u.x };
			std::sort(on.begin(), on.end(), [&](const V3& a, const V3& b) {
				const V3 da = a - ctr, db = b - ctr;
				return std::atan2(da.x * w.x + da.y * w.y + da.z * w.z, da.x * u.x + da.y * u.y + da.z * u.z) <
				       std::atan2(db.x * w.x + db.y * w.y + db.z * w.z, db.x * u.x + db.y * u.y + db.z * u.z);
			});
			for (std::size_t k = 1; k + 1 < on.size(); ++k) {
				a_out.tris.push_back({ on[0] * kHavokToGame, on[k] * kHavokToGame, on[k + 1] * kHavokToGame });
				++added;
			}
		}
		if (added) {
			++a_out.hulls;
		}
		return added > 0;
	}

	void CollectTris(const RE::hkpShape* a_shape, BodyTris& a_out, int a_depth = 0)
	{
		if (!a_shape || a_depth > 8) {
			return;
		}
		if (a_shape->type == RE::hkpShapeType::kTriangle) {
			const auto* v = TriangleShapeView::Vertices(a_shape);
			Tri t{ ToV3(v[0]) * kHavokToGame, ToV3(v[1]) * kHavokToGame, ToV3(v[2]) * kHavokToGame };

			// validate the assumed layout: every vertex must lie inside the shape's own local AABB
			RE::hkAabb box;
			a_shape->GetAabbImpl(Identity(), 0.0f, box);
			const V3 mn = ToV3(box.min) * kHavokToGame, mx = ToV3(box.max) * kHavokToGame;
			constexpr float eps = 1.0f;
			for (const V3* p : { &t.a, &t.b, &t.c }) {
				if (p->x < mn.x - eps || p->y < mn.y - eps || p->z < mn.z - eps ||
					p->x > mx.x + eps || p->y > mx.y + eps || p->z > mx.z + eps) {
					++a_out.layoutBad;
					break;
				}
			}
			a_out.tris.push_back(t);
			return;
		}
		if (const auto* container = a_shape->GetContainer()) {
			for (auto key = container->GetFirstKey(); key != static_cast<RE::hkpShapeKey>(-1); key = container->GetNextKey(key)) {
				RE::hkpShapeBuffer buffer;
				CollectTris(container->GetChildShape(key, buffer), a_out, a_depth + 1);
			}
			return;
		}
		++a_out.otherShapes;
		a_out.otherTypes.push_back(static_cast<int>(a_shape->type));
		if (a_shape->type == RE::hkpShapeType::kConvexVertices && HullTris(static_cast<const RE::hkpConvexVerticesShape*>(a_shape), a_out)) {
			return;
		}
		BoxTris(a_shape, a_out);
	}

	void CollectBodies(RE::NiAVObject* a_obj, std::vector<BodyTris>& a_out)
	{
		if (!a_obj) {
			return;
		}
		if (a_obj->collisionObject) {
			auto* bhkCol = a_obj->collisionObject->AsBhkNiCollisionObject();
			auto* worldObj = bhkCol ? bhkCol->body.get() : nullptr;
			if (auto* rigid = worldObj ? netimmerse_cast<RE::bhkRigidBody*>(worldObj) : nullptr) {
				BodyTris b;
				b.node = a_obj->name.c_str();
				rigid->GetTransform(b.bodyXf);
				b.rtti = worldObj->GetRTTI() ? worldObj->GetRTTI()->GetName() : "?";
				if (b.rtti == "bhkRigidBodyT") {
					// bhkRigidBodyT privately inherits bhkRigidBody in CommonLib; read its members by layout (0x40 quat, 0x50 translation)
					const auto* base = reinterpret_cast<const std::byte*>(worldObj);
					alignas(16) float q[4], t[4];
					_mm_store_ps(q, reinterpret_cast<const RE::hkVector4*>(base + 0x40)->quad);
					_mm_store_ps(t, reinterpret_cast<const RE::hkVector4*>(base + 0x50)->quad);
					b.hasT = true;
					for (int k = 0; k < 4; ++k) {
						b.tQuat[k] = q[k];
					}
					b.tTrans = V3{ t[0], t[1], t[2] } * kHavokToGame;
				}
				if (auto* hk0 = rigid->GetRigidBody()) {
					b.motionXf = hk0->motion.motionState.transform;
				}
				rigid->GetAabbWorldspace(b.worldAabb);
				b.nodeWorld = a_obj->world;
				if (auto* hk = rigid->GetRigidBody()) {
					CollectTris(hk->GetShape(), b);
				}
				a_out.push_back(std::move(b));
			}
		}
		if (auto* node = a_obj->AsNode()) {
			for (auto& child : node->GetChildren()) {
				CollectBodies(child.get(), a_out);
			}
		}
	}

	// Havok body transform (Havok units) applied to a local point in game units -> world game units
	V3 ByBody(const RE::hkTransform& a_xf, const V3& p)
	{
		const V3 c0 = ToV3(a_xf.rotation.col0), c1 = ToV3(a_xf.rotation.col1), c2 = ToV3(a_xf.rotation.col2);
		return c0 * p.x + c1 * p.y + c2 * p.z + ToV3(a_xf.translation) * kHavokToGame;
	}

	// NiNode world transform applied to a local point in game units
	V3 ByNode(const RE::NiTransform& a_xf, const V3& p)
	{
		const RE::NiPoint3 w = a_xf * RE::NiPoint3(p.x, p.y, p.z);
		return { w.x, w.y, w.z };
	}

	V3 QuatRotate(const float q[4], const V3& v)
	{
		// v' = v + 2w(u x v) + 2 u x (u x v), u = (x, y, z)
		const V3 u{ q[0], q[1], q[2] };
		const float w = q[3];
		const V3 uv{ u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x };
		const V3 uuv{ u.y * uv.z - u.z * uv.y, u.z * uv.x - u.x * uv.z, u.x * uv.y - u.y * uv.x };
		return v + uv * (2.0f * w) + uuv * 2.0f;
	}

	// best world position: node world transform, plus the bhkRigidBodyT local transform when present
	V3 World(const BodyTris& b, const V3& p)
	{
		if (!b.hasT) {
			return ByBody(b.bodyXf, p);
		}
		return ByNode(b.nodeWorld, QuatRotate(b.tQuat, p) + b.tTrans);
	}

	// highest collision surface directly below (x, y) and not above maxZ; returns false if none
	bool SurfaceBelow(const std::vector<BodyTris>& a_bodies, float x, float y, float maxZ, float& outZ)
	{
		bool found = false;
		for (const auto& b : a_bodies) {
			for (const auto& t : b.tris) {
				const V3 A = World(b, t.a), B = World(b, t.b), C = World(b, t.c);
				const float d = (B.y - C.y) * (A.x - C.x) + (C.x - B.x) * (A.y - C.y);
				if (std::fabs(d) < 1e-4f) {
					continue;  // vertical triangle
				}
				const float l1 = ((B.y - C.y) * (x - C.x) + (C.x - B.x) * (y - C.y)) / d;
				const float l2 = ((C.y - A.y) * (x - C.x) + (A.x - C.x) * (y - C.y)) / d;
				const float l3 = 1.0f - l1 - l2;
				if (l1 < 0 || l2 < 0 || l3 < 0) {
					continue;
				}
				const float z = l1 * A.z + l2 * B.z + l3 * C.z;
				if (z <= maxZ && (!found || z > outZ)) {
					outZ = z;
					found = true;
				}
			}
		}
		return found;
	}

	std::string SafeFileName(std::string s)
	{
		for (auto& ch : s) {
			if (!std::isalnum(static_cast<unsigned char>(ch))) {
				ch = '_';
			}
		}
		return s;
	}

	void WriteObj(const std::vector<BodyTris>& a_bodies, const std::string& a_name)
	{
		auto dir = SKSE::log::log_directory();
		if (!dir) {
			return;
		}
		const auto folder = *dir / "Settle";
		std::error_code ec;
		std::filesystem::create_directories(folder, ec);
		const auto path = folder / (SafeFileName(a_name) + ".obj");
		std::ofstream f(path);
		f << "# Settle furniture collision, world space, game units\n";
		std::size_t base = 1;
		for (const auto& b : a_bodies) {
			f << "o " << SafeFileName(b.node) << "\n";
			for (const auto& t : b.tris) {
				for (const V3& p : { t.a, t.b, t.c }) {
					const V3 w = World(b, p);
					f << std::format("v {:.3f} {:.3f} {:.3f}\n", w.x, w.y, w.z);
				}
				f << std::format("f {} {} {}\n", base, base + 1, base + 2);
				base += 3;
			}
		}
		SKSE::log::info("    wrote {}", path.string());
	}


	// ------------------------------------------------------------------ settings

	// Release defaults (tuned in game 2026-11-16): rigid hug of short skirts, cloth resting on the thigh surface,
	// back panels lifted, shins tied below kneeT, long skirts skipped.
	hdt::world::HugParams DefaultHug()
	{
		hdt::world::HugParams h;
		h.tMin = -0.05f;
		h.tMax = 1.15f;
		h.maxDist = 35.0f;
		h.linearLimit = 0.0f;
		h.angularLimit = 0.0f;
		h.linearStiffness = 20.0f;
		h.angularStiffness = 5.0f;
		h.damping = 0.5f;
		h.backLift = 3.5f;
		h.pull = 30.0f;
		h.surface = 5.5f;
		h.debug = 0;
		h.shinMax = 1.0f;
		h.shinSurface = 5.0f;
		h.pullFraction = 1.0f;
		h.kneeT = 0.9f;
		h.centerBand = 0.0f;
		h.pullMode = 0.0f;
		h.frontArc = 0.0f;
		h.centerBlend = 0.0f;
		h.longSkirt = 0.18f;
		h.legClearance = 1.0f;
		h.legCollider = 5.0f;
		h.bodyMargin = 1.0f;
		return h;
	}

	// Riding: same engine, different pose. Thigh ties only (below the knee hangs free, also for long skirts),
	// centre panels tied softly to both thighs so they settle over the saddle instead of splitting, no back lift.
	hdt::world::HugParams DefaultRideHug()
	{
		auto h = DefaultHug();
		h.backLift = 0.0f;
		h.shinMax = 0.0f;
		h.centerBlend = 6.0f;
		h.longSkirt = 0.18f;      // long skirts: no ties, their own cloth is relaxed instead so it drapes over the horse
		h.relaxStiffness = 0.0f;  // tried 11/18: loosening alone made long skirts floppy, not draped
		h.relaxAngle = 0.0f;
		h.groundOff = 1.0f;       // the real cause of the flat disc: VirtualGround rides at saddle height
		return h;
	}

	struct Settings
	{
		bool  enabled = true;
		bool  playerOnly = false;
		float maxDistance = 4096.0f;   // actors farther than this from the player are ignored
		bool  upFacingOnly = true;     // keep only seat-like triangles (normal pointing up)
		float upFacingMinZ = 0.5f;     // normal.z threshold for "up facing" (0.5 = up to 60 degrees tilt)
		float margin = 1.0f;
		float penetration = 12.0f;     // up-facing mode: cloth this far below a seat surface is pushed up onto it
		float friction = 0.5f;
		bool  debugObj = false;        // player only: write the registered triangles as .obj
		bool  seatSwap = true;         // use the SeatSwap pairs (needs the fork's interface v2)
		bool  autoHug = true;          // generic seated hug (needs interface v3)
		hdt::world::HugParams hug = DefaultHug();  // release defaults (Settle.ini overrides any of them)
		float freezeDelay = 2.5f;      // seconds after the hug turned on before the cloth is locked (0 = never)
		float seatedMaxThighDrop = 45.0f;  // 1.1.2: hug kept only if thighs point at most this far below level; -1 = no check
		bool  ridingHug = true;        // hug while riding a horse
		bool  horseCollider = false;    // riding: a collider over the horse's back and flanks that follows its spine (needs interface v6)
		float horseWidth = 22.0f;      // half width of the horse's back (units)
		float horseHeight = 30.0f;     // how far the flanks curve down (units)
		float horseFront = 25.0f;      // collider length in front of / behind the rider (units)
		float horseBack = 35.0f;
		float horseSaddleDrop = 6.0f;  // top of the collider this far below the rider's pelvis
		float horseArc = 110.0f;       // degrees from the top down each flank
		float horsePenetration = 8.0f; // cloth this far inside the horse is pushed back out
		hdt::world::HugParams ride = DefaultRideHug();  // [Riding] fRide* keys
		float seatAbove = 3.0f;        // up-facing mode: drop surfaces whose lowest point is more than this above the seat (armrests); < 0 = keep all
	};

	std::string Trim(std::string s)
	{
		const auto ws = " \t\r\n";
		s.erase(0, s.find_first_not_of(ws));
		const auto e = s.find_last_not_of(ws);
		s.erase(e == std::string::npos ? 0 : e + 1);
		return s;
	}

	// fHug* keys (main INI [AutoHug] and HugOverrides sections); key already lower-case
	bool ApplyHugKey(hdt::world::HugParams& h, const std::string& key, float v)
	{
		if (key == "fhugmint") h.tMin = v;
		else if (key == "fhugmaxt") h.tMax = v;
		else if (key == "fhugmaxdist") h.maxDist = v;
		else if (key == "fhuglinearlimit") h.linearLimit = v;
		else if (key == "fhugangularlimit") h.angularLimit = v;
		else if (key == "fhuglinearstiffness") h.linearStiffness = v;
		else if (key == "fhugangularstiffness") h.angularStiffness = v;
		else if (key == "fhugdamping") h.damping = v;
		else if (key == "fhugbacklift") h.backLift = v;
		else if (key == "fhugpull") h.pull = v;
		else if (key == "fhugsurface") h.surface = v;
		else if (key == "bhugdebug") h.debug = v >= 2.0f ? 2u : v != 0.0f ? 1u : 0u;  // 2: also the slow reports
		else if (key == "fhugshinmax") h.shinMax = v;
		else if (key == "fhugshinsurface") h.shinSurface = v;
		else if (key == "fhugpullfraction") h.pullFraction = v;
		else if (key == "fhugkneet") h.kneeT = v;
		else if (key == "fhugcenterband") h.centerBand = v;
		else if (key == "fhugpullmode") h.pullMode = v;
		else if (key == "fhugfrontarc") h.frontArc = v;
		else if (key == "fhugcenterblend") h.centerBlend = v;
		else if (key == "fhuglongskirt") h.longSkirt = v;
		else if (key == "fhugrelaxstiffness") h.relaxStiffness = v;
		else if (key == "fhugrelaxangle") h.relaxAngle = v;
		else if (key == "fhuggroundoff") h.groundOff = v;
		else if (key == "fhuglegclearance") h.legClearance = v;
		else if (key == "fhuglegcollider") h.legCollider = v;
		else if (key == "fhugbodymargin") h.bodyMargin = v;
		else return false;
		return true;
	}

	Settings ReadSettings()
	{
		Settings s;
		std::ifstream f("Data/SKSE/Plugins/Settle.ini");
		if (!f) {
			return s;
		}
		std::string line;
		while (std::getline(f, line)) {
			const auto c = line.find_first_of(";#");
			if (c != std::string::npos) {
				line.erase(c);
			}
			const auto eq = line.find('=');
			if (eq == std::string::npos) {
				continue;
			}
			std::string key = Trim(line.substr(0, eq)), val = Trim(line.substr(eq + 1));
			std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			if (key.empty() || val.empty()) {
				continue;
			}
			if (const auto number = settle::smp::ReadFloat(val)) {
				const float v = *number;
				if (key == "benabled") s.enabled = v != 0.0f;
				else if (key == "bplayeronly") s.playerOnly = v != 0.0f;
				else if (key == "fmaxdistance") s.maxDistance = v;
				else if (key == "bupfacingonly") s.upFacingOnly = v != 0.0f;
				else if (key == "fupfacingminz") s.upFacingMinZ = v;
				else if (key == "fmargin") s.margin = v;
				else if (key == "fpenetration") s.penetration = v;
				else if (key == "ffriction") s.friction = v;
				else if (key == "bdebugobj") s.debugObj = v != 0.0f;
				else if (key == "bseatswap") s.seatSwap = v != 0.0f;
				else if (key == "bautohug") s.autoHug = v != 0.0f;
				else if (key == "fhugfreezedelay") s.freezeDelay = v;
				else if (key == "fseatedmaxthighdrop") s.seatedMaxThighDrop = v;
				else if (key == "fseatabove") s.seatAbove = v;
				else if (key == "bridinghug") s.ridingHug = v != 0.0f;
				else if (key == "bhorsecollider") s.horseCollider = v != 0.0f;
				else if (key == "fhorsewidth") s.horseWidth = v;
				else if (key == "fhorseheight") s.horseHeight = v;
				else if (key == "fhorsefront") s.horseFront = v;
				else if (key == "fhorseback") s.horseBack = v;
				else if (key == "fhorsesaddledrop") s.horseSaddleDrop = v;
				else if (key == "fhorsearc") s.horseArc = v;
				else if (key == "fhorsepenetration") s.horsePenetration = v;
				else if (key.rfind("fride", 0) == 0) ApplyHugKey(s.ride, "fhug" + key.substr(5), v);
				else if (key == "bridedebug") ApplyHugKey(s.ride, "bhugdebug", v);
				else ApplyHugKey(s.hug, key, v);
			}
		}
		return s;
	}


	// A file read at most every 2 s: a room of people sitting down reads it once, an edit counts from the next sit on.
	template <class T>
	struct Recent
	{
		std::optional<T>                      value;
		std::chrono::steady_clock::time_point at{};

		template <class F>
		const T& Get(F&& a_read)
		{
			const auto now = std::chrono::steady_clock::now();
			if (!value || now - at > std::chrono::seconds(2)) {
				value = a_read();
				at = now;
			}
			return *value;
		}
	};

	Settings LoadSettings()
	{
		static Recent<Settings> recent;
		return recent.Get(ReadSettings);
	}

	struct SwapPair
	{
		std::string standing, seated;
	};

	// Data\SKSE\Plugins\Settle\SeatSwap\*.ini: "standing XML path = seated XML path" per line.
	// Paths must match the physics path exactly as the outfit's NIF writes it (e.g. meshes\...\x.xml).
	std::vector<SwapPair> ReadSwapPairs()
	{
		std::vector<SwapPair> pairs;
		std::error_code ec;
		const std::filesystem::path dir("Data/SKSE/Plugins/Settle/SeatSwap");
		if (!std::filesystem::is_directory(dir, ec)) {
			return pairs;
		}
		try {  // directory iteration and path-to-string conversion can throw (odd file names)
		for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
			if (!e.is_regular_file(ec)) {
				continue;
			}
			auto ext = e.path().extension().string();
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			if (ext != ".ini") {
				continue;
			}
			std::ifstream f(e.path());
			std::string line;
			while (std::getline(f, line)) {
				const auto c = line.find(';');
				if (c != std::string::npos) {
					line.erase(c);
				}
				const auto eq = line.find('=');
				if (eq == std::string::npos) {
					continue;
				}
				SwapPair sp{ Trim(line.substr(0, eq)), Trim(line.substr(eq + 1)) };
				if (!sp.standing.empty() && !sp.seated.empty() && sp.standing != sp.seated) {
					pairs.push_back(std::move(sp));
				}
			}
		}
		} catch (const std::exception& ex) {
			SKSE::log::warn("SeatSwap folder could not be read completely: {}", ex.what());
		}
		return pairs;
	}

	std::vector<SwapPair> LoadSwapPairs()
	{
		static Recent<std::vector<SwapPair>> recent;
		return recent.Get(ReadSwapPairs);
	}

	// Data\SKSE\Plugins\Settle\HugOverrides\*.ini:
	//   [meshes\armor\Some Outfit\skirt.xml]   <- the outfit's physics XML path (as in the log's "hug ..." lines)
	//   fHugPullFraction = 0.5                  <- any fHug* key; unlisted keys keep the main INI value
	//   bIgnore = 1                             <- never tied to the legs (it still rests on seats)
	struct HugOverride
	{
		std::string path;
		hdt::world::HugParams params;
		bool ignore = false;
	};

	std::vector<HugOverride> LoadHugOverrides(const hdt::world::HugParams& base)
	{
		std::vector<HugOverride> out;
		std::error_code ec;
		const std::filesystem::path dir("Data/SKSE/Plugins/Settle/HugOverrides");
		if (!std::filesystem::is_directory(dir, ec)) {
			return out;
		}
		try {  // directory iteration and path-to-string conversion can throw (odd file names)
		for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
			auto ext = e.path().extension().string();
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			if (!e.is_regular_file(ec) || ext != ".ini") {
				continue;
			}
			std::ifstream f(e.path());
			std::string line;
			int cur = -1;
			while (std::getline(f, line)) {
				const auto c = line.find(';');
				if (c != std::string::npos) {
					line.erase(c);
				}
				line = Trim(line);
				if (line.size() > 2 && line.front() == '[' && line.back() == ']') {
					out.push_back({ Trim(line.substr(1, line.size() - 2)), base, false });
					cur = static_cast<int>(out.size()) - 1;
					continue;
				}
				const auto eq = line.find('=');
				if (cur < 0 || eq == std::string::npos) {
					continue;
				}
				std::string key = Trim(line.substr(0, eq)), val = Trim(line.substr(eq + 1));
				std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
				if (const auto v = settle::smp::ReadFloat(val)) {
					if (key == "bignore")
						out[cur].ignore = *v != 0.0f;
					else
						ApplyHugKey(out[cur].params, key, *v);
				}
			}
		}
		} catch (const std::exception& ex) {
			SKSE::log::warn("HugOverrides folder could not be read completely: {}", ex.what());
		}
		return out;
	}

	// ------------------------------------------------------------------ FSMP link

	hdt::world::IWorldCollision* g_world = nullptr;

	struct Active
	{
		hdt::world::Handle handle = 0;
		RE::FormID         furniture = 0;
		RE::ActorHandle    actor;
		RE::ObjectRefHandle furnitureRef;
		bool               noCloth = false;  // wears nothing with SMP physics (checked again while seated)
		std::vector<SwapPair> swapped;  // seat swaps applied on sit, reverted on stand
		// the seated hug: waiting for a seated pose -> on (locked once it has settled); or not a seated pose -> never
		enum class Hug
		{
			kOff,
			kWaiting,
			kOn
		} hug = Hug::kOff;
		float              maxDrop = 45.0f;      // fSeatedMaxThighDrop at the sit
		float              freezeDelay = 0.0f;   // fHugFreezeDelay at the sit
		double             nextCheck = 0.0;      // game clock (see GameClock)
		double             firstSample = -1.0;   // when the pose was first measured
		float              lo = 1000.0f, hi = -1000.0f;  // thigh angles measured since
		double             settled = 0.0;        // seconds the hug has been on in FSMP without a freeze
		int                freezes = 0;          // freezes asked for in this sit
		int                reports = 0;          // debug seat reports sent
		double             hugAt = 0.0;
		int                notSitting = 0;  // consecutive 0.5 s polls that found the actor not sitting (PollSweep)
	};
	// Seconds of running game: stands still while a menu pauses it, because the cloth does not move then either.
	double g_clock = 0.0;
	std::unordered_map<RE::FormID, Active> g_active;  // by actor FormID; main thread only

	void RemoveFor(RE::FormID a_actor, const char* a_why)
	{
		auto it = g_active.find(a_actor);
		if (it == g_active.end()) {
			return;
		}
		if (it->second.handle) {
			const bool ok = g_world && g_world->removeCollider(it->second.handle);
			SKSE::log::info("--- {:08X}: seat collider {} removed ({}{})", a_actor, it->second.handle, a_why, ok ? "" : ", was already gone");
		}
		if (it->second.hug == Active::Hug::kOn && g_world && g_world->version() >= 3) {
			g_world->setSeatedHug(a_actor, nullptr, nullptr, 0);
			SKSE::log::info("--- {:08X}: seated hug off ({})", a_actor, a_why);
		}
		for (const auto& sp : it->second.swapped) {
			const bool back = g_world && g_world->version() >= 2 && g_world->swapPhysicsFile(a_actor, sp.seated.c_str(), sp.standing.c_str());
			SKSE::log::info("--- {:08X}: seat swap reverted '{}' -> '{}': {}", a_actor, sp.seated, sp.standing, back ? "ok" : "failed (outfit changed or actor unloaded)");
		}
		g_active.erase(it);
	}

	void RemoveAll(const char* a_why)
	{
		std::vector<RE::FormID> ids;
		for (auto& [id, a] : g_active) {
			ids.push_back(id);
		}
		for (auto id : ids) {
			RemoveFor(id, a_why);  // hug off + swaps back while the systems still exist
		}
		if (g_world) {
			g_world->removeAll();
		}
	}

	void HugLog(const char* a_line)
	{
		SKSE::log::info("    {}", a_line);
	}

	// Every 0.5 s: the furniture exit event does not always come (an NPC that gives up a sit, AI moving actors during a
	// time skip, a reset): an actor Settle still treats as seated but found standing on two polls in a row (1 s, so a
	// sit that is just starting is left alone) gets the stand-up handling.
	void PollSweep()
	{
		std::vector<std::pair<RE::FormID, const char*>> stale;
		for (auto& [id, a] : g_active) {
			auto actor = a.actor.get();
			if (!actor || !actor->Get3D()) {
				stale.emplace_back(id, "poll: actor gone");
				continue;
			}
			if (actor->AsActorState()->GetSitSleepState() == RE::SIT_SLEEP_STATE::kNormal) {
				if (++a.notSitting >= 2) {
					stale.emplace_back(id, "poll: standing, no exit event");
				}
			} else {
				a.notSitting = 0;
			}
		}
		for (auto& [id, why] : stale) {
			RemoveFor(id, why);
		}
	}

	// The seat surface among the furniture's collision (SeatMesh.h). a_root: the sitting actor's NPC Root.
	settle::seat::Mesh BuildMesh(const std::vector<BodyTris>& a_bodies, const Settings& s, const RE::NiAVObject* a_root)
	{
		std::vector<settle::seat::Triangle> tris;
		auto p3 = [](const V3& v) { return settle::seat::P3{ v.x, v.y, v.z }; };
		for (const auto& b : a_bodies) {
			for (const auto& t : b.tris) {
				tris.push_back({ p3(World(b, t.a)), p3(World(b, t.b)), p3(World(b, t.c)) });
			}
		}
		settle::seat::Options o;
		o.upFacingOnly = s.upFacingOnly;
		o.upFacingMinZ = s.upFacingMinZ;
		o.seatAbove = s.seatAbove;
		if (a_root) {
			o.hasRoot = true;
			o.root = { a_root->world.translate.x, a_root->world.translate.y, a_root->world.translate.z };
		}
		return settle::seat::Build(tris, o);
	}

	// Settle 1.1.2: crafting stations (forge, smelter, anvil, workbench, tanning rack, alchemy, enchanting) are
	// furniture too, but the actor stands and works at them: never tie cloth to the legs there.
	bool IsWorkStation(RE::TESObjectREFR* a_furn)
	{
		auto* base = a_furn ? a_furn->GetBaseObject() : nullptr;
		auto* furn = base ? base->As<RE::TESFurniture>() : nullptr;
		return furn && furn->workBenchData.benchType.get() != RE::TESFurniture::WorkBenchData::BenchType::kNone;
	}

	// Settle 1.1.2: Skyrim flags nearly every furniture marker as "sit" (guard posts, leaning, mining, kneeling),
	// so check the actual pose once the actor has settled: how far the thighs point below level (degrees,
	// average of both legs; 0 = level, 90 = straight down). Negative = could not tell.
	float ThighDropDegrees(RE::Actor* a_actor)
	{
		auto* root = a_actor ? a_actor->Get3D(false) : nullptr;
		if (!root) {
			return -1.0f;
		}
		float sum = 0.0f;
		int legs = 0;
		static const char* kNames[2][2] = { { "NPC L Thigh [LThg]", "NPC L Calf [LClf]" }, { "NPC R Thigh [RThg]", "NPC R Calf [RClf]" } };
		for (const auto& leg : kNames) {
			auto* hip = root->GetObjectByName(RE::BSFixedString(leg[0]));
			auto* knee = root->GetObjectByName(RE::BSFixedString(leg[1]));
			if (!hip || !knee) {
				continue;
			}
			const auto v = knee->world.translate - hip->world.translate;
			const float len = v.Length();
			if (len < 1.0f) {
				continue;
			}
			sum += std::asin(std::clamp(-v.z / len, -1.0f, 1.0f)) * 57.2958f;
			++legs;
		}
		return legs ? sum / legs : -1.0f;
	}

	// turn the generic hug on for every item not already swapped to a hand-made seated XML (main thread)
	void TurnHugOn(RE::FormID id, const char* a_name, const std::vector<SwapPair>& swapped)
	{
		const auto s = LoadSettings();
		std::vector<const char*> skip;
		for (const auto& sp : swapped) {
			skip.push_back(sp.seated.c_str());
		}
		auto params = s.hug;
		params.size = sizeof(params);
		params.log = &HugLog;
		std::vector<HugOverride> overrides;  // must outlive setSeatedHug (skip points into it)
		if (g_world->version() >= 5) {
			overrides = LoadHugOverrides(s.hug);
			g_world->clearHugOverrides();
			for (auto& [path, ov, ignore] : overrides) {
				if (ignore) {
					skip.push_back(path.c_str());
					SKSE::log::info("    hug override '{}': ignored (bIgnore)", path);
					continue;
				}
				ov.size = sizeof(ov);
				g_world->setHugOverride(path.c_str(), &ov);
				SKSE::log::info("    hug override '{}': pullFraction {:.2f}, pull {:.1f}, centerBand {:.1f}, kneeT {:.2f}, shinMax {:.2f}, pullMode {:.0f}, shinSurface {:.1f}, frontArc {:.0f}, centerBlend {:.1f}",
					path, ov.pullFraction, ov.pull, ov.centerBand, ov.kneeT, ov.shinMax, ov.pullMode, ov.shinSurface, ov.frontArc, ov.centerBlend);
			}
		}
		g_world->setSeatedHug(id, &params, skip.data(), static_cast<std::uint32_t>(skip.size()));
		SKSE::log::info("+++ {} ({:08X}): seated hug on (tMin {:.2f}, tMax {:.2f}, maxDist {:.1f}, lin {:.1f}/{:.0f}, ang {:.2f}/{:.0f}, damping {:.2f}, backLift {:.1f}, pull {:.1f}, surface {:.1f}, shinMax {:.2f}, shinSurface {:.1f}, pullFraction {:.2f}, kneeT {:.2f}, centerBand {:.1f})",
			a_name, id, params.tMin, params.tMax, params.maxDist, params.linearLimit, params.linearStiffness,
			params.angularLimit, params.angularStiffness, params.damping, params.backLift, params.pull, params.surface,
			params.shinMax, params.shinSurface, params.pullFraction, params.kneeT, params.centerBand);
	}

	void OnSit(RE::Actor* a_actor, RE::TESObjectREFR* a_furn)
	{
		const auto s = LoadSettings();
		const auto id = a_actor->GetFormID();
		if (a_actor->IsOnMount()) {
			return;  // riders are handled by the riding poll, never as seated on furniture
		}
		RemoveFor(id, "re-sit");
		if (!s.enabled || !g_world || settle::official::TurnedOff()) {
			return;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		const bool isPlayer = a_actor == player;
		if (s.playerOnly && !isPlayer) {
			return;
		}
		if (!isPlayer && player && a_actor->GetPosition().GetDistance(player->GetPosition()) > s.maxDistance) {
			return;
		}
		auto* root = a_furn->Get3D();
		if (!root) {
			return;
		}

		const bool workStation = IsWorkStation(a_furn);
		if (workStation && (s.autoHug || s.seatSwap)) {
			SKSE::log::info("+++ {} ({:08X}) uses work station {:08X}: no seated hug or seat swap", a_actor->GetName(), id, a_furn->GetFormID());
		}

		// seated physics swap (before the collider; swapped systems keep their pose)
		std::vector<SwapPair> swapped;
		if (s.seatSwap && !workStation && g_world->version() >= 2) {
			for (const auto& sp : LoadSwapPairs()) {
				if (g_world->swapPhysicsFile(id, sp.standing.c_str(), sp.seated.c_str())) {
					SKSE::log::info("+++ {} ({:08X}): seat swap '{}' -> '{}'", a_actor->GetName(), id, sp.standing, sp.seated);
					swapped.push_back(sp);
				}
			}
		}
		// generic hug: since 1.1.2 it is NOT applied on entering the furniture. Skyrim flags nearly every furniture
		// marker as "sit" (guard posts, leaning, mining, kneeling), so Settle waits until the actor has settled and
		// only ties the cloth once it actually sees a seated pose (thighs near level); standing actors never get it.
		const bool wantHug = s.autoHug && !workStation && g_world->version() >= 3;
		// Everyone handled is remembered, also without a collider or a hug: the poll must not take them for new.
		auto remember = [&](hdt::world::Handle h) {
			Active a;
			a.handle = h;
			a.furniture = a_furn->GetFormID();
			a.actor = a_actor->GetHandle();
			a.furnitureRef = a_furn->GetHandle();
			a.swapped = std::move(swapped);
			a.hug = wantHug ? Active::Hug::kWaiting : Active::Hug::kOff;
			a.maxDrop = s.seatedMaxThighDrop;
			a.freezeDelay = g_world->version() >= 4 ? s.freezeDelay : 0.0f;
			a.nextCheck = g_clock + 0.25;
			g_active[id] = std::move(a);
		};
		if (settle::official::Running() && !settle::official::WearsCloth(a_actor)) {
			remember(0);  // nothing to collide or tie: do not even read the furniture
			g_active[id].noCloth = true;
			g_active[id].hug = Active::Hug::kOff;
			return;
		}

		const auto perfSit = std::chrono::steady_clock::now();  // [perf] timing (logged with bHugDebug)
		settle::official::SetPerfLog(s.hug.debug != 0);
		std::vector<BodyTris> bodies;
		CollectBodies(root, bodies);
		std::size_t raw = 0;
		for (const auto& b : bodies) {
			raw += b.tris.size();
		}
		auto* base = a_furn->GetBaseObject();
		const std::string furnName = base ? base->GetName() : "";
		if (raw == 0) {
			SKSE::log::info("+++ {} ({:08X}) sat in {:08X} '{}': no collision (marker furniture), no collider", a_actor->GetName(), id, a_furn->GetFormID(), furnName);
			remember(0);
			return;
		}
		auto* root3D = a_actor->Get3D(false);
		const auto mesh = BuildMesh(bodies, s, root3D ? root3D->GetObjectByName("NPC Root [Root]") : nullptr);
		if (mesh.idx.empty()) {
			SKSE::log::info("+++ {} ({:08X}) sat in {:08X} '{}': {} triangles, none kept (filter), no collider", a_actor->GetName(), id, a_furn->GetFormID(), furnName, raw);
			remember(0);
			return;
		}
		hdt::world::ColliderDesc d;
		d.positions = mesh.pos.data();
		d.vertexCount = static_cast<std::uint32_t>(mesh.pos.size() / 3);
		d.indices = mesh.idx.data();
		d.triangleCount = static_cast<std::uint32_t>(mesh.idx.size() / 3);
		d.margin = s.margin;
		d.penetration = s.upFacingOnly ? s.penetration : 0.0f;  // all-triangles mode: winding unknown -> two-sided
		d.friction = s.friction;
		d.ownerFormID = id;
		const auto handle = g_world->addCollider(d);
		{
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - perfSit).count();
			if (s.hug.debug) {
				SKSE::log::info("[perf] {:08X} seat collider built in {:.1f} ms ({} triangles read)", id, ms, raw);
			}
			settle::official::PerfMark(std::format("{:08X} seat collider {:.1f} ms", id, ms).c_str());
		}
		SKSE::log::info("+++ {} ({:08X}) sat in {:08X} '{}': {} of {} triangles, {} vertices -> collider {} (margin {:.1f}, penetration {:.1f}, friction {:.2f}, {})",
			a_actor->GetName(), id, a_furn->GetFormID(), furnName, d.triangleCount, raw, d.vertexCount, handle,
			d.margin, d.penetration, d.friction, s.upFacingOnly ? "up-facing only" : "all triangles");
		if (mesh.aboveSeat > 0) {
			SKSE::log::info("    seat at z {:.1f}{}: {} raised surfaces (armrests, backrest tops) left out", mesh.seatTop, mesh.byActor ? "" : " (by size)", mesh.aboveSeat);
		}
		remember(handle);
		if (wantHug && handle) {
			settle::official::HoldSeat(id, 0.4);  // the pose is looked at in 0.25 s
		}
		if (isPlayer && s.debugObj) {
			WriteObj(bodies, std::format("{:08X}_{}", a_furn->GetFormID(), furnName.empty() ? "furniture" : furnName));
		}
	}

	std::chrono::steady_clock::time_point g_loadedAt{};  // kPostLoadGame

	// right after loading a save FSMP is still building the outfits
	bool Settling()
	{
		return g_loadedAt != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() - g_loadedAt < std::chrono::seconds(3);
	}

	// Every frame: the seated hug of everyone who sits. The pose is looked at four times a second; the hug turns on once
	// the actor is seen seated (thighs near level), or is given up when they visibly move for 3 s without that. The cloth
	// is locked fHugFreezeDelay after the hug reached FSMP, and again after a change of outfit.
	void HugTick(double a_dt)
	{
		for (auto& [id, a] : g_active) {
			if (a.hug == Active::Hug::kOff) {
				continue;
			}
			if (a.hug == Active::Hug::kOn) {
				const bool official = settle::official::Running();  // 1.x: one freeze, straight after the delay
				const bool ready = official ? settle::official::ReadyToFreeze(id) : a.freezes == 0;
				a.settled = ready ? a.settled + a_dt : 0.0;
			}
			if (g_clock < a.nextCheck) {
				continue;
			}
			a.nextCheck = g_clock + 0.25;
			auto actor = a.actor.get();
			if (!actor || actor->AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kIsSitting) {
				continue;  // PollSweep takes care of the ones that left
			}
			if (a.hug == Active::Hug::kOn) {
				if (LoadSettings().hug.debug >= 2 && a.reports < 3 && g_clock - a.hugAt >= (a.reports == 0 ? 0.25 : a.reports == 1 ? 1.0 : 2.0)) {
					++a.reports;
					settle::official::QueueSeatReport(id, std::format("{:.2f} s after the hug turned on", g_clock - a.hugAt).c_str());
				}
				if (a.freezeDelay > 0.0f && a.settled >= a.freezeDelay && a.freezes < 5) {
					++a.freezes;
					a.settled = 0.0;
					const auto c = g_world->freezeSeatedHug(id);
					SKSE::log::info("+++ {:08X}: seated hug freeze {} ({})", id, c ? "requested" : "not available", c);
				}
				continue;
			}
			const float drop = ThighDropDegrees(actor.get());
			if (a.maxDrop < 0.0f || drop < 0.0f || drop <= a.maxDrop) {  // seated (or check off / legs not found)
				TurnHugOn(id, actor->GetName(), a.swapped);
				a.hug = Active::Hug::kOn;
				a.hugAt = g_clock;
				if (drop >= 0.0f) {
					SKSE::log::info("    {:08X}: seated pose (thighs {:.0f} deg below level)", id, drop);
				}
				continue;
			}
			if (a.firstSample < 0.0) {
				a.firstSample = g_clock;
			}
			a.lo = std::min(a.lo, drop);
			a.hi = std::max(a.hi, drop);
			if (a.hi - a.lo >= 1.0f && g_clock - a.firstSample >= 3.0) {
				a.hug = Active::Hug::kOff;
				SKSE::log::info("--- {:08X}: not a seated pose (thighs {:.0f}-{:.0f} deg below level > fSeatedMaxThighDrop {:.0f}): no hug, seat collision only", id, a.lo, a.hi, a.maxDrop);
			}
		}
	}

	// The player and everyone the game is running at full detail.
	std::vector<RE::NiPointer<RE::Actor>> NearActors()
	{
		std::vector<RE::NiPointer<RE::Actor>> out;
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			out.emplace_back(player);
		}
		if (auto* lists = RE::ProcessLists::GetSingleton()) {
			for (auto& h : lists->highActorHandles) {
				if (auto a = h.get()) {
					out.push_back(std::move(a));
				}
			}
		}
		return out;
	}

	// Every 0.5 s: someone who already sits when a save or a cell loads, or who sat down too far away, sends no furniture
	// event any more. Seen seated for 2 s without Settle knowing them: handled like a sit.
	std::unordered_map<RE::FormID, int> g_unknownSeated;

	void PollSeated(const std::vector<RE::NiPointer<RE::Actor>>& a_actors)
	{
		if (Settling()) {
			return;
		}
		const auto s = LoadSettings();
		if (!s.enabled) {
			return;
		}
		auto*                               player = RE::PlayerCharacter::GetSingleton();
		std::unordered_map<RE::FormID, int> unknown;
		int                                 started = 0;
		for (const auto& a : a_actors) {
			const auto id = a->GetFormID();
			auto*      state = a->AsActorState();
			if (g_active.contains(id) || !state || state->GetSitSleepState() != RE::SIT_SLEEP_STATE::kIsSitting || a->IsOnMount() || !a->Get3D(false)) {
				continue;
			}
			if (a.get() != player && (s.playerOnly || (player && a->GetPosition().GetDistance(player->GetPosition()) > s.maxDistance))) {
				continue;
			}
			auto it = g_unknownSeated.find(id);
			const int polls = it == g_unknownSeated.end() ? 1 : it->second + 1;
			if (polls < 4 || started >= 3) {
				unknown[id] = polls;
				continue;
			}
			auto furn = a->GetOccupiedFurniture().get();
			if (!furn || !furn->Get3D()) {
				unknown[id] = polls;
				continue;
			}
			++started;
			SKSE::log::info("+++ {} ({:08X}) was already seated: applying", a->GetName(), id);
			OnSit(a.get(), furn.get());
		}
		g_unknownSeated = std::move(unknown);
	}

	// ------------------------------------------------------------------ riding
	// Mounting a horse sends no furniture event, so riders are found by a light poll (every 0.5 s, main thread):
	// fully mounted (on a mount and in the riding sit state) -> riding hug on; dismounting or gone -> off.
	struct Riding
	{
		RE::ActorHandle    actor;
		hdt::world::Handle collider = 0;
		bool               rebuilt = false;  // outfits rebuilt for riding (hug and/or ground plane off)
		int                polls = 0;        // debug: NPC Root plane report every 2 s
	};
	std::unordered_map<RE::FormID, Riding> g_riding;  // main thread only

	void RideOff(RE::FormID a_id, const char* a_why)
	{
		auto it = g_riding.find(a_id);
		if (it == g_riding.end()) {
			return;
		}
		if (it->second.collider && g_world) {
			g_world->removeCollider(it->second.collider);
			SKSE::log::info("--- {:08X}: horse collider {} removed ({})", a_id, it->second.collider, a_why);
		}
		const bool rebuilt = it->second.rebuilt;
		g_riding.erase(it);
		settle::official::SetRideProbe(a_id, false);
		if (rebuilt && g_world && g_world->version() >= 3) {
			g_world->setSeatedHug(a_id, nullptr, nullptr, 0);
		}
		SKSE::log::info("--- {:08X}: riding off ({})", a_id, a_why);
	}

	// Picks the horse spine node nearest to the rider's pelvis (works with any horse skeleton that names its spine bones *Spine*).
	RE::NiNode* NearestSpineNode(RE::NiAVObject* a_obj, const RE::NiPoint3& a_to, RE::NiNode* a_best, float& a_bestD)
	{
		auto node = a_obj ? a_obj->AsNode() : nullptr;
		if (!node) {
			return a_best;
		}
		std::string nm = node->name.c_str();
		std::transform(nm.begin(), nm.end(), nm.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (nm.find("spine") != std::string::npos) {
			const float d = node->world.translate.GetDistance(a_to);
			if (d < a_bestD) {
				a_bestD = d;
				a_best = node;
			}
		}
		for (auto& child : node->GetChildren()) {
			a_best = NearestSpineNode(child.get(), a_to, a_best, a_bestD);
		}
		return a_best;
	}

	// A half barrel over the horse's back and flanks under the rider, normals outward, attached to the spine.
	hdt::world::Handle AddHorseCollider(RE::Actor* a_rider, const Settings& s)
	{
		if (!s.horseCollider || g_world->version() < 6) {
			return 0;
		}
		RE::NiPointer<RE::Actor> horse;
		if (!a_rider->GetMount(horse) || !horse) {
			return 0;
		}
		auto riderRoot = a_rider->Get3D1(false);
		auto horseRoot = horse->Get3D1(false);
		auto pelvis = riderRoot ? riderRoot->GetObjectByName(RE::BSFixedString("NPC Pelvis [Pelv]")) : nullptr;
		if (!horseRoot || !pelvis) {
			return 0;
		}
		const auto P = pelvis->world.translate;
		float bestD = 1e30f;
		auto spine = NearestSpineNode(horseRoot, P, nullptr, bestD);
		if (!spine) {
			SKSE::log::info("    horse {:08X}: no spine node found, no horse collider", horse->GetFormID());
			return 0;
		}
		const auto& R = horseRoot->world.rotate;
		V3 f{ R.entry[0][1], R.entry[1][1], 0.0f };  // horse forward (model +Y) flattened
		const float fl = std::sqrt(f.x * f.x + f.y * f.y);
		if (fl < 1e-3f) {
			return 0;
		}
		f = { f.x / fl, f.y / fl, 0.0f };
		const V3 r{ f.y, -f.x, 0.0f };  // right
		const float ztop = P.z - s.horseSaddleDrop;
		const int ns = 14, nl = 4;
		const float arc = s.horseArc * 0.0174533f;
		std::vector<float> pos;
		std::vector<std::uint32_t> idx;
		for (int il = 0; il <= nl; ++il) {
			const float along = -s.horseBack + (s.horseFront + s.horseBack) * il / nl;
			for (int is = 0; is <= ns; ++is) {
				const float a = -arc + 2.0f * arc * is / ns;
				const float side = s.horseWidth * std::sin(a);
				const float z = ztop - s.horseHeight * (1.0f - std::cos(a));
				pos.insert(pos.end(), { P.x + f.x * along + r.x * side, P.y + f.y * along + r.y * side, z });
			}
		}
		auto at = [&](int il, int is) { return static_cast<std::uint32_t>(il * (ns + 1) + is); };
		auto vtx = [&](std::uint32_t i) { return V3{ pos[3 * i], pos[3 * i + 1], pos[3 * i + 2] }; };
		auto tri = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
			const V3 A = vtx(a), B = vtx(b), C = vtx(c);
			const V3 e1 = B - A, e2 = C - A;
			const V3 nrm{ e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x };
			// outward = away from the barrel's axis (through P at the axis height of this cross-section)
			const V3 m{ (A.x + B.x + C.x) / 3, (A.y + B.y + C.y) / 3, (A.z + B.z + C.z) / 3 };
			const float t = (m.x - P.x) * f.x + (m.y - P.y) * f.y;
			const V3 axis{ P.x + f.x * t, P.y + f.y * t, ztop - s.horseHeight };
			const V3 out = m - axis;
			if (nrm.x * out.x + nrm.y * out.y + nrm.z * out.z < 0) {
				idx.insert(idx.end(), { a, c, b });
			} else {
				idx.insert(idx.end(), { a, b, c });
			}
		};
		for (int il = 0; il < nl; ++il) {
			for (int is = 0; is < ns; ++is) {
				tri(at(il, is), at(il + 1, is), at(il + 1, is + 1));
				tri(at(il, is), at(il + 1, is + 1), at(il, is + 1));
			}
		}
		hdt::world::ColliderDesc d;
		d.positions = pos.data();
		d.vertexCount = static_cast<std::uint32_t>(pos.size() / 3);
		d.indices = idx.data();
		d.triangleCount = static_cast<std::uint32_t>(idx.size() / 3);
		d.margin = s.margin;
		d.penetration = s.horsePenetration;
		d.friction = s.friction;
		d.ownerFormID = a_rider->GetFormID();
		const auto h = g_world->addAttachedCollider(d, horse->GetFormID(), spine->name.c_str());
		SKSE::log::info("    horse {:08X}: collider {} on '{}' ({} triangles; width {:.0f}, height {:.0f}, length {:.0f}+{:.0f}, top {:.1f} below pelvis)",
			horse->GetFormID(), h, spine->name.c_str(), d.triangleCount, s.horseWidth, s.horseHeight, s.horseBack, s.horseFront, s.horseSaddleDrop);
		return h;
	}

	void RideOffAll(const char* a_why)
	{
		std::vector<RE::FormID> ids;
		for (auto& [id, h] : g_riding) {
			ids.push_back(id);
		}
		for (auto id : ids) {
			RideOff(id, a_why);
		}
	}

	// Settings for the riding poll: read when someone new mounts, not on every poll.
	std::optional<Settings> g_rideSettings;

	void PollRiding(const std::vector<RE::NiPointer<RE::Actor>>& actors)
	{
		if (!g_world || g_world->version() < 3) {
			return;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		// on the horse: mounting (waiting for / playing the mount animation) or riding. Applying while the mount
		// animation plays keeps the ground plane (NPC Root at saddle height) from flattening the skirt meanwhile.
		auto fullyMounted = [](RE::Actor* a) {
			auto* state = a->AsActorState();
			if (!state || !a->IsOnMount()) {
				return false;
			}
			const auto ss = state->GetSitSleepState();
			return ss == RE::SIT_SLEEP_STATE::kRidingMount || ss == RE::SIT_SLEEP_STATE::kWaitingForSitAnim || ss == RE::SIT_SLEEP_STATE::kWantToSit;
		};
		// a rider keeps the riding setup until fully off the horse (not when the dismount animation starts:
		// the ground plane would come back while NPC Root is still at saddle height)
		auto stillOnHorse = [](RE::Actor* a) {
			auto* state = a->AsActorState();
			return a->IsOnMount() || (state && state->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal);
		};

		bool newRider = false;
		for (const auto& a : actors) {
			if (fullyMounted(a.get()) && !g_riding.contains(a->GetFormID())) {
				newRider = true;
			}
		}
		if (!g_rideSettings || newRider) {
			g_rideSettings = LoadSettings();
		}
		const auto& s = *g_rideSettings;
		// Riding fixes: ground plane off + horse collider (both versions); the riding hug (leg ties) only with bRidingHug.
		const bool on = s.enabled && (s.ridingHug || s.ride.groundOff > 0.f || s.horseCollider);

		std::unordered_set<RE::FormID> seen;
		for (const auto& actor : actors) {
			auto* a = actor.get();
			const auto id = a->GetFormID();
			const bool inRange = a == player || (!s.playerOnly && (!player || a->GetPosition().GetDistance(player->GetPosition()) <= s.maxDistance));
			if (g_riding.contains(id)) {
				if (on && inRange && stillOnHorse(a)) {
					seen.insert(id);
					settle::official::Refresh(id);  // re-equip / outfit change / 3D reload while riding
					if (s.ride.debug && ++g_riding[id].polls % 4 == 2) {  // full shape report: bRideDebug only (heavy)
						settle::official::QueueSeatReport(id, "riding");
					}
				}
				continue;
			}
			if (on && inRange && fullyMounted(a) && g_active.contains(id)) {
				RemoveFor(id, "mounted a horse");  // a furniture entry that never got its stand-up event
			}
			if (on && inRange && !Settling() && fullyMounted(a) && !g_active.contains(id)) {
				seen.insert(id);
				auto params = s.ride;
				params.size = sizeof(params);
				params.log = &HugLog;
				if (!s.ridingHug) {
					params.maxDist = 0.0f;  // no leg ties: only the ground-plane fix (rebuild) below
					params.relaxStiffness = 0.0f;
					params.relaxAngle = 0.0f;
				}
				const bool rebuild = s.ridingHug || params.groundOff > 0.f;
				// items marked bIgnore in HugOverrides are left alone while riding too
				const auto overrides = rebuild ? LoadHugOverrides(s.ride) : std::vector<HugOverride>{};
				std::vector<const char*> skip;
				for (const auto& o : overrides)
					if (o.ignore)
						skip.push_back(o.path.c_str());
				if (rebuild) {
					g_world->setSeatedHug(id, &params, skip.data(), static_cast<std::uint32_t>(skip.size()));
				}
				g_riding[id] = { a->GetHandle(), AddHorseCollider(a, s), rebuild };
				if (s.ride.debug || s.hug.debug) {
					settle::official::SetRideProbe(id, true);
				}
				auto* rs = a->AsActorState();
				SKSE::log::info("+++ {} ({:08X}): riding on ({}; ground plane {}, riding hug {})",
					a->GetName(), id, rs && rs->GetSitSleepState() == RE::SIT_SLEEP_STATE::kRidingMount ? "mounted" : "mounting",
					params.groundOff > 0.f ? "off" : "kept", s.ridingHug ? "on" : "off");
			}
		}
		std::vector<RE::FormID> gone;
		for (auto& [id, h] : g_riding) {
			if (!seen.contains(id)) {
				gone.push_back(id);
			}
		}
		for (auto id : gone) {
			RideOff(id, on ? "dismounted or out of range" : "riding disabled");
		}
	}

	double g_nextPoll = 0.0;
	double g_inWorld = 0.0;  // seconds the player has been in the world (for the in-game message)

	// Every 0.5 s: outfit changes and 3D reloads while seated.
	void PollOutfits()
	{
		std::vector<std::pair<RE::ActorHandle, RE::ObjectRefHandle>> dressed;
		for (const auto& [id, a] : g_active) {
			if (!a.noCloth) {
				settle::official::Refresh(id);
			} else if (auto actor = a.actor.get(); actor && settle::official::WearsCloth(actor.get())) {
				dressed.emplace_back(a.actor, a.furnitureRef);
			}
		}
		for (const auto& [actorHandle, furnHandle] : dressed) {  // put on SMP cloth while seated: like a new sit
			auto actor = actorHandle.get();
			auto furn = furnHandle.get();
			if (actor && furn) {
				OnSit(actor.get(), furn.get());
			}
		}
	}

	// Every frame, on the main thread (MainQueue.h).
	void EveryFrame()
	{
		static auto last = std::chrono::steady_clock::now();
		const auto  now = std::chrono::steady_clock::now();
		const double dt = std::min(std::chrono::duration<double>(now - last).count(), 0.1);
		last = now;

		auto* ui = RE::UI::GetSingleton();
		if (ui && !ui->GameIsPaused()) {
			g_clock += dt;
			auto* player = RE::PlayerCharacter::GetSingleton();
			g_inWorld = player && player->Get3D(false) ? g_inWorld + dt : 0.0;
			if (g_inWorld > 5.0) {
				if (const auto notice = settle::official::TakeNotice(); !notice.empty()) {
					RE::SendHUDMessage::ShowHUDMessage(notice.c_str());
				}
			}
			if (g_world && !settle::official::TurnedOff()) {
				HugTick(dt);
				if (g_clock >= g_nextPoll) {
					g_nextPoll = g_clock + 0.5;
					PollSweep();
					const auto actors = NearActors();
					PollRiding(actors);
					PollSeated(actors);
					PollOutfits();
				}
			}
		}
		if (g_world) {
			settle::official::EveryFrame();
		}
	}

	class FurnitureSink final : public RE::BSTEventSink<RE::TESFurnitureEvent>
	{
	public:
		static FurnitureSink* Get()
		{
			static FurnitureSink sink;
			return &sink;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESFurnitureEvent* a_event, RE::BSTEventSource<RE::TESFurnitureEvent>*) override
		{
			if (!a_event || !a_event->actor || !a_event->targetFurniture) {
				return RE::BSEventNotifyControl::kContinue;
			}
			// events arrive on several threads: the work is done on the main thread
			const bool enter = a_event->type == RE::TESFurnitureEvent::FurnitureEventType::kEnter;
			auto actorHandle = a_event->actor->GetHandle();
			auto furnHandle = a_event->targetFurniture->GetHandle();
			const auto actorID = a_event->actor->GetFormID();
			settle::mainq::Post([enter, actorHandle, furnHandle, actorID]() {
				if (!enter) {
					RemoveFor(actorID, "stood up");
					return;
				}
				auto actor = actorHandle.get();
				auto furn = furnHandle.get();
				auto* asActor = actor ? actor->As<RE::Actor>() : nullptr;
				if (asActor && furn) {
					OnSit(asActor, furn.get());
				}
			});
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	void OnFsmpMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg || a_msg->type != hdt::world::MSG_WORLD_COLLISION_INTERFACE || !a_msg->data) {
			return;
		}
		auto* api = static_cast<hdt::world::IWorldCollision*>(a_msg->data);
		if (api->version() < 1) {
			SKSE::log::error("FSMP world-collision interface v{} is not supported", api->version());
			return;
		}
		g_world = api;
		SKSE::log::info("FSMP world-collision interface v{} received{}{}", api->version(), api->version() >= 2 ? "" : " (no seat swap: needs v2)",
			api->version() >= 3 ? "" : " (no generic hug: needs v3)");
		SKSE::log::warn("the Settle 1.x FSMP build (modified hdtsmp64.dll) is installed: Settle runs in its 1.x mode. Settle 2.0 needs only the "
						"official Faster HDT-SMP; reinstall official FSMP to get the 2.0 fixes (3BA/CBBE clipping, long-skirt leg collider, riding fixes).");
	}

	void OnMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		// loading a save can be announced on another thread than the one Settle works on
		std::scoped_lock guard(settle::mainq::Lock());
		switch (a_msg->type) {
		case SKSE::MessagingInterface::kPostLoad:
			if (!SKSE::GetMessagingInterface()->RegisterListener("hdtsmp64", OnFsmpMessage)) {
				SKSE::log::warn("could not listen to hdtsmp64 (is Faster HDT-SMP installed?)");
			}
			break;
		case SKSE::MessagingInterface::kDataLoaded:
			if (!g_world) {
				// Settle 2.0: no fork DLL -> official FSMP, through generated physics copies and DynamicHDT
				g_world = settle::official::Get();
				if (g_world) {
					SKSE::log::info("official FSMP mode (no Settle FSMP build): seat collision, leg hug, leg collider, freeze and riding through generated physics copies");
				} else {
					SKSE::log::error("no FSMP world-collision interface and the official-FSMP mode could not start. Seat collision is OFF.");
				}
			}
			if (g_world) {
				RE::ScriptEventSourceHolder::GetSingleton()->AddEventSink<RE::TESFurnitureEvent>(FurnitureSink::Get());
			}
			settle::mainq::Start(EveryFrame);
			{
				const auto s = LoadSettings();
				SKSE::log::info("kDataLoaded: settings: enabled {}, playerOnly {}, maxDistance {:.0f}, upFacingOnly {} (minZ {:.2f}), margin {:.1f}, penetration {:.1f}, friction {:.2f}, seatSwap {}",
					s.enabled, s.playerOnly, s.maxDistance, s.upFacingOnly, s.upFacingMinZ, s.margin, s.penetration, s.friction, s.seatSwap);
				SKSE::log::info("  auto hug {}: tMin {:.2f}, tMax {:.2f}, maxDist {:.1f}, linearLimit {:.1f}, angularLimit {:.2f}, stiffness {:.0f}/{:.0f}, damping {:.2f}, backLift {:.1f}",
					s.autoHug, s.hug.tMin, s.hug.tMax, s.hug.maxDist, s.hug.linearLimit, s.hug.angularLimit, s.hug.linearStiffness, s.hug.angularStiffness, s.hug.damping, s.hug.backLift);
				for (const auto& sp : LoadSwapPairs()) {
					SKSE::log::info("  seat swap pair: '{}' -> '{}'", sp.standing, sp.seated);
				}
			}
			break;
		case SKSE::MessagingInterface::kPreLoadGame:
			RideOffAll("loading a save");
			g_rideSettings.reset();
			RemoveAll("loading a save");
			break;
		case SKSE::MessagingInterface::kPostLoadGame:
			g_loadedAt = std::chrono::steady_clock::now();
			g_unknownSeated.clear();
			settle::official::OnSaveLoaded();
			break;
		case SKSE::MessagingInterface::kNewGame:
			RideOffAll("new game");
			RemoveAll("new game");
			g_unknownSeated.clear();
			break;
		default:
			break;
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);
	SKSE::log::info("Settle {} loaded; game runtime {}",
		SKSE::PluginDeclaration::GetSingleton()->GetVersion().string("."),
		REL::Module::get().version().string("."));

	if (!SKSE::GetMessagingInterface()->RegisterListener(OnMessage)) {
		SKSE::log::critical("could not register the SKSE message listener");
		return false;
	}
	return true;
}
