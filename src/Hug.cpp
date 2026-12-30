#include "Hug.h"

#include "LegSurface.h"
#include <map>
#include <unordered_map>
#include <cmath>

namespace settle::hug
{
	namespace
	{
		// FSMP's HavokUtils.h (same CommonLib): the animation skeleton and its reference pose.
		const RE::hkaSkeleton* AnimationSkeleton(RE::Actor* a_actor)
		{
			RE::BSAnimationGraphManagerPtr graphManager;
			if (!a_actor->GetAnimationGraphManager(graphManager) || !graphManager || graphManager->graphs.empty()) {
				return nullptr;
			}
			const auto& graph = graphManager->graphs[0];
			if (!graph || !graph->characterInstance.setup) {
				return nullptr;
			}
			return reinterpret_cast<const RE::hkaSkeleton*>(graph->characterInstance.setup->animationSkeleton.get());
		}

		RE::NiTransform ToNi(const RE::hkQsTransform& a_t)
		{
			const auto* r = a_t.rotation.vec.quad.m128_f32;
			const float qx = r[0], qy = r[1], qz = r[2], qw = r[3];
			const float sqx = qx * qx, sqy = qy * qy, sqz = qz * qz, sqw = qw * qw;
			const float invs = 1.0f / (sqx + sqy + sqz + sqw);
			RE::NiTransform result;
			result.rotate.entry[0][0] = (sqx - sqy - sqz + sqw) * invs;
			result.rotate.entry[1][1] = (-sqx + sqy - sqz + sqw) * invs;
			result.rotate.entry[2][2] = (-sqx - sqy + sqz + sqw) * invs;
			auto cross = [&](float a, float b, float c, float d, int i, int j) {
				result.rotate.entry[i][j] = 2.0f * (a * b + c * d) * invs;
				result.rotate.entry[j][i] = 2.0f * (a * b - c * d) * invs;
			};
			cross(qx, qy, qz, qw, 1, 0);
			cross(qx, qz, qy, qw, 0, 2);
			cross(qy, qz, qx, qw, 2, 1);
			const auto* t = a_t.translation.quad.m128_f32;
			result.translate = { t[0], t[1], t[2] };
			result.scale = a_t.scale.quad.m128_f32[0];
			return result;
		}

		void Snapshot(RE::NiAVObject* a_obj, std::unordered_map<RE::NiAVObject*, RE::NiTransform>& a_out, int a_depth = 0)
		{
			if (!a_obj || a_depth > 256) {
				return;
			}
			a_out[a_obj] = a_obj->world;
			if (auto* node = a_obj->AsNode()) {
				for (auto& child : node->GetChildren()) {
					Snapshot(child.get(), a_out, a_depth + 1);
				}
			}
		}

		void Shown(RE::NiAVObject* a_obj, std::vector<std::pair<RE::NiAVObject*, std::pair<RE::NiTransform, RE::NiTransform>>>& a_out, int a_depth = 0)
		{
			if (!a_obj || a_depth > 256) {
				return;
			}
			a_out.push_back({ a_obj, { a_obj->world, a_obj->previousWorld } });
			if (auto* node = a_obj->AsNode()) {
				for (auto& child : node->GetChildren()) {
					Shown(child.get(), a_out, a_depth + 1);
				}
			}
		}

		bool NodeUnder(RE::NiAVObject* n, const std::unordered_set<std::string>& names, RE::NiAVObject* stop)
		{
			for (int depth = 0; n && depth < 64; ++depth, n = n->parent) {
				if (n == stop) {
					return false;
				}
				if (names.contains(n->name.c_str())) {
					return true;
				}
			}
			return false;
		}

		// Settle 1.1.1: tails are not skirt cloth. "tail" anywhere in a node name, case-insensitive, except detail/retail.
		bool IsTailName(const char* name)
		{
			if (!name) {
				return false;
			}
			std::string s(name);
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			for (auto pos = s.find("tail"); pos != std::string::npos; pos = s.find("tail", pos + 1)) {
				const bool deRe = pos >= 2 && (s.compare(pos - 2, 2, "de") == 0 || s.compare(pos - 2, 2, "re") == 0);
				if (!deRe) {
					return true;
				}
			}
			return false;
		}

		float Dot(const RE::NiPoint3& a, const RE::NiPoint3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		float Len(const RE::NiPoint3& a) { return std::sqrt(Dot(a, a)); }

		// R^T * v (FSMP copies NiMatrix3 into btMatrix3x3 unchanged, so the fork's basis.inverse() is this)
		RE::NiPoint3 RotateInv(const RE::NiMatrix3& m, const RE::NiPoint3& v)
		{
			return { m.entry[0][0] * v.x + m.entry[1][0] * v.y + m.entry[2][0] * v.z,
				m.entry[0][1] * v.x + m.entry[1][1] * v.y + m.entry[2][1] * v.z,
				m.entry[0][2] * v.x + m.entry[1][2] * v.y + m.entry[2][2] * v.z };
		}
		RE::NiPoint3 Rotate(const RE::NiMatrix3& m, const RE::NiPoint3& v)
		{
			return { m.entry[0][0] * v.x + m.entry[0][1] * v.y + m.entry[0][2] * v.z,
				m.entry[1][0] * v.x + m.entry[1][1] * v.y + m.entry[1][2] * v.z,
				m.entry[2][0] * v.x + m.entry[2][1] * v.y + m.entry[2][2] * v.z };
		}

		leg::F3 F(const RE::NiPoint3& a) { return { a.x, a.y, a.z }; }

		// Reference-pose skin data for the leg-surface cap: the skin of the hips and legs (skin-shaded shapes and the
		// outfit's shader-less collision proxies), and per tied cloth bone the vertices it carries.
		struct LegData
		{
			leg::Surface                                       surface;
			std::unordered_map<std::string, leg::Carried>     carried;  // by the bone's XML name
			std::uint32_t                                      skinShapes = 0, clothShapes = 0;
			std::vector<std::string>                           shapes;  // per geometry: name, use, counts (debug)
		};

		// FSMP renames armour nodes to "hdtSSEPhysics_AutoRename_<...> <original name>" (and may keep two copies), so
		// cloth bones are matched by their original name, not by node pointer.
		std::string XmlName(RE::NiAVObject* a_node)
		{
			std::string n = a_node && a_node->name.c_str() ? a_node->name.c_str() : "";
			if (n.starts_with("hdtSSEPhysics_AutoRename")) {
				if (auto sp = n.find(' '); sp != std::string::npos) {
					n = n.substr(sp + 1);
				}
			}
			return n;
		}

		void CollectLegData(RE::NiAVObject* a_obj, RE::NiAVObject* a_root, const RefPose& pose,
			const std::unordered_set<std::string>& a_cloth, const std::unordered_set<std::string>& a_legNames, LegData& out, int a_depth = 0)
		{
			if (!a_obj || a_depth > 256) {
				return;
			}
			if (auto* node = a_obj->AsNode()) {
				for (auto& child : node->GetChildren()) {
					CollectLegData(child.get(), a_root, pose, a_cloth, a_legNames, out, a_depth + 1);
				}
				return;
			}
			auto* geom = a_obj->AsGeometry();
			if (!geom) {
				return;
			}
			const std::string name = geom->name.c_str() ? geom->name.c_str() : "";
			if (name.find("[Ovl") != std::string::npos || name.find("[SOvl") != std::string::npos) {
				return;  // RaceMenu's overlays: copies of the body, hands and feet, which are read themselves
			}
			auto skip = [&](const char* why) { out.shapes.push_back(std::format("'{}': skipped ({})", name, why)); };

			auto& rd = geom->GetGeometryRuntimeData();
			auto* skin = rd.skinInstance.get();
			if (!skin) {
				return;  // not skinned (weapons, static parts): silently ignored
			}
			auto* data = skin->skinData.get();
			auto* part = skin->skinPartition.get();
			if (!data || !part || !skin->bones) {
				return skip("no skin data/partition");
			}
			if (part->partitions.empty() || !part->partitions[0].buffData || !part->partitions[0].buffData->rawVertexData) {
				return skip("no CPU vertex data");
			}
			const std::uint32_t boneCount = data->GetBoneCount();
			bool                cloth = false;
			std::vector<RE::NiTransform> m(boneCount);
			// per bone, worked out once per shape (not per vertex): its XML name, whether it is a tied cloth bone
			std::vector<std::string> boneXml(boneCount);
			std::vector<char>        clothBone(boneCount, 0);
			for (std::uint32_t i = 0; i < boneCount; ++i) {
				auto* bone = skin->bones[i];
				const auto* w = bone ? pose.Get(bone) : nullptr;
				if (!w) {
					return skip(bone ? "bone missing from the reference pose" : "null bone");
				}
				m[i] = (*w) * data->GetBoneDataSkinToBone(i);
				boneXml[i] = XmlName(bone);
				clothBone[i] = a_cloth.contains(boneXml[i]) ? 1 : 0;
				cloth = cloth || clothBone[i];
			}
			if (!cloth) {
				auto* prop = rd.shaderProperty.get();
				auto* lsp = geom->lightingShaderProp_cast();
				const bool skinShader = lsp && lsp->material && lsp->material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGenRGBTint;
				if (prop && !skinShader) {
					return;  // ordinary clothing/armour that is not simulated: not skin, ignored
				}
			}
			auto&      p0 = part->partitions[0];
			const auto L = leg::SkinLayout::From(static_cast<std::uint16_t>(p0.vertexDesc.GetFlags()));
			if (!L.ok) {
				return skip("no position/skin data in the vertex layout");
			}
			if (auto desc = p0.vertexDesc; L.stride != desc.GetSize()) {
				return skip("unexpected vertex layout");
			}
			const std::uint8_t* raw = p0.buffData->rawVertexData;
			const std::uint8_t* dyn = nullptr;
			if (auto* d = ::netimmerse_cast<RE::BSDynamicTriShape*>(geom)) {
				auto& dd = d->GetDynamicTrishapeRuntimeData();
				if (!dd.dynamicData || dd.dataSize < part->vertexCount * 16u) {
					return skip("dynamic shape without enough vertex data");
				}
				dyn = static_cast<const std::uint8_t*>(dd.dynamicData);
			}
			const int bpv = std::min<int>(p0.bonesPerVertex, 4);
			std::uint32_t used = 0, bad = 0;
			// skin shapes: whether a vertex dominated by this bone is hip/leg skin (a leg bone or the pelvis/buttocks)
			std::vector<char> legBone;
			std::vector<leg::Carried*>              carriedOf;  // cloth shapes: the bone's list in out.carried (stable)
			if (cloth) {
				carriedOf.assign(boneCount, nullptr);
				for (std::uint32_t i = 0; i < boneCount; ++i) {
					if (clothBone[i]) {
						carriedOf[i] = &out.carried[boneXml[i]];
					}
				}
			} else {
				legBone.assign(boneCount, 0);
				for (std::uint32_t i = 0; i < boneCount; ++i) {
					auto*             b = skin->bones[i];
					const std::string bn = b->name.c_str() ? b->name.c_str() : "";
					legBone[i] = (NodeUnder(b, a_legNames, a_root) || bn.find("Pelvis") != std::string::npos || bn.find("Butt") != std::string::npos) ? 1 : 0;
				}
			}
			for (std::uint32_t k = 0; k < part->vertexCount; ++k) {
				leg::SkinVertex sv;
				if (!leg::Decode(raw, dyn, L, k, boneCount, bpv, sv)) {
					++bad;
					continue;
				}
				// most vertices are of no use here (upper body, cloth on fixed bones): found out before the costly part
				float tw = 0.0f, best = 0.0f;
				int   dom = -1;
				bool  wanted = false;
				for (int j = 0; j < 4; ++j) {
					if (sv.bone[j] < 0) {
						continue;
					}
					tw += sv.w[j];
					wanted = wanted || (cloth && sv.w[j] >= 0.2f && carriedOf[sv.bone[j]]);
					if (sv.w[j] > best) {
						best = sv.w[j];
						dom = sv.bone[j];
					}
				}
				if (!(tw > 0.0f) || dom < 0) {
					++bad;
					continue;
				}
				if (cloth ? !wanted : !legBone[dom]) {
					continue;
				}
				const RE::NiPoint3 v{ sv.pos.x, sv.pos.y, sv.pos.z };
				RE::NiPoint3       P{};
				for (int j = 0; j < 4; ++j) {
					if (sv.bone[j] >= 0) {
						P += (m[sv.bone[j]] * v) * sv.w[j];
					}
				}
				P = P / tw;
				if (cloth) {
					for (int j = 0; j < 4; ++j) {
						if (sv.bone[j] >= 0 && sv.w[j] >= 0.2f) {
							auto* list = carriedOf[sv.bone[j]];
							if (!list) {
								continue;
							}
							list->push_back({ F(P), sv.w[j] / tw });
							++used;
						}
					}
					continue;
				}
				// skin of the hips and legs only (dominant bone on a leg, or the pelvis/buttocks)
				if (out.surface.Add(F(P))) {
					++used;
				}
			}
			if (used > 0) {
				(cloth ? out.clothShapes : out.skinShapes) += 1;
			}
			out.shapes.push_back(std::format("'{}': {} ({}{}), {} verts, {} used, {} unreadable, stride {}", name, cloth ? "cloth" : "skin",
				!rd.shaderProperty ? "no shader" : (geom->lightingShaderProp_cast() ? "lighting shader" : "other shader"), dyn ? ", dynamic" : "", part->vertexCount, used, bad, L.stride));
		}
	}

	RefPose::RefPose(RE::Actor* a_actor)
	{
		auto* root = a_actor ? a_actor->Get3D(false) : nullptr;
		const auto* skel = a_actor ? AnimationSkeleton(a_actor) : nullptr;
		if (!root || !skel) {
			return;
		}
		// FSMP's createOrUpdateSystem: every Havok bone's node gets its reference-pose local, the skeleton is updated,
		// the system is read, then the saved locals are put back.
		// The simulated bones' world transforms and every node's previousWorld (motion vectors) are not made again from the
		// locals, so those are kept here and put back at the end: this runs right before the frame is drawn.
		std::vector<std::pair<RE::NiAVObject*, std::pair<RE::NiTransform, RE::NiTransform>>> shown;
		Shown(root, shown);
		std::vector<std::pair<RE::NiAVObject*, RE::NiTransform>> saved;
		saved.reserve(skel->bones.size());
		for (std::int32_t i = 0; i < static_cast<std::int32_t>(skel->bones.size()) && i < static_cast<std::int32_t>(skel->referencePose.size()); ++i) {
			const char* name = skel->bones[i].name.data();
			if (!name) {
				continue;
			}
			if (auto* node = root->GetObjectByName(RE::BSFixedString(name))) {
				saved.emplace_back(node, node->local);
				node->local = ToNi(skel->referencePose[i]);
			}
		}
		if (saved.empty()) {
			return;
		}
		RE::NiUpdateData ud;
		root->Update(ud);
		Snapshot(root, world);
		for (auto& [node, local] : saved) {
			node->local = local;
		}
		root->Update(ud);
		for (auto& [node, was] : shown) {
			node->world = was.first;
			node->previousWorld = was.second;
		}
		valid = true;
	}

	const RE::NiTransform* RefPose::Get(RE::NiAVObject* a_node) const
	{
		auto it = world.find(a_node);
		return it != world.end() ? &it->second : nullptr;
	}

	Live LiveWorld(RE::Actor* a_actor)
	{
		Live live;
		if (auto* root = a_actor ? a_actor->Get3D(false) : nullptr) {
			Snapshot(root, live);
		}
		return live;
	}

	namespace
	{
		struct SeatTri
		{
			RE::NiPoint3 a, b, c;
			float        nx, ny, nz, d;  // plane n.p = d, n up
			bool         Covers(float x, float y) const
			{
				auto side = [](float ax, float ay, float bx, float by, float px, float py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); };
				const float s1 = side(a.x, a.y, b.x, b.y, x, y), s2 = side(b.x, b.y, c.x, c.y, x, y), s3 = side(c.x, c.y, a.x, a.y, x, y);
				return (s1 >= 0 && s2 >= 0 && s3 >= 0) || (s1 <= 0 && s2 <= 0 && s3 <= 0);
			}
			float Z(float x, float y) const { return (d - nx * x - ny * y) / nz; }
		};

		struct ShapeStat
		{
			std::string name, kind;
			std::uint32_t verts = 0, foot = 0, below = 0, beyond = 0, resting = 0;
			float         maxDepth = 0.0f, lowZ = 1e9f;
		};

		// cloth vs skin (debug): where the skin pokes through the cloth
		struct Probe
		{
			std::vector<RE::NiPoint3> skinP;
			std::vector<RE::NiPoint3> bodyP, bodyN;  // the outfit's invisible collision bodies (no shader), outward normals
			struct Cloth
			{
				RE::NiPoint3  p, n;   // live position and outward normal (outer layer only: robes are double-sided)
				std::uint32_t shape, bone;
			};
			std::vector<Cloth>       cloth;
			std::vector<std::string> shapes, bones;
		};

		void WalkSeat(RE::NiAVObject* a_obj, const Live& a_live, const std::vector<SeatTri>& a_seat, float a_reach, std::vector<ShapeStat>& out, Probe& probe, int a_depth = 0)
		{
			if (!a_obj || a_depth > 256) {
				return;
			}
			if (auto* node = a_obj->AsNode()) {
				for (auto& child : node->GetChildren()) {
					WalkSeat(child.get(), a_live, a_seat, a_reach, out, probe, a_depth + 1);
				}
				return;
			}
			auto* geom = a_obj->AsGeometry();
			if (!geom) {
				return;
			}
			auto& rd = geom->GetGeometryRuntimeData();
			auto* skin = rd.skinInstance.get();
			auto* data = skin ? skin->skinData.get() : nullptr;
			auto* part = skin ? skin->skinPartition.get() : nullptr;
			if (!data || !part || !skin->bones || part->partitions.empty() || !part->partitions[0].buffData || !part->partitions[0].buffData->rawVertexData) {
				return;
			}
			ShapeStat st;
			st.name = geom->name.c_str() ? geom->name.c_str() : "";
			if (st.name.starts_with("Settle")) {
				return;
			}
			auto* lsp = geom->lightingShaderProp_cast();
			st.kind = !rd.shaderProperty ? "no shader" :
			          (lsp && lsp->material && lsp->material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGenRGBTint) ? "skin" :
			                                                                                                                        "shaded";
			const std::uint32_t boneCount = data->GetBoneCount();
			std::vector<RE::NiTransform> m(boneCount);
			for (std::uint32_t i = 0; i < boneCount; ++i) {
				auto* bone = skin->bones[i];
				auto  it = bone ? a_live.find(bone) : a_live.end();
				if (it == a_live.end()) {
					return;
				}
				m[i] = it->second * data->GetBoneDataSkinToBone(i);
			}
			auto&      p0 = part->partitions[0];
			const auto L = leg::SkinLayout::From(static_cast<std::uint16_t>(p0.vertexDesc.GetFlags()));
			if (!L.ok || L.stride != p0.vertexDesc.GetSize()) {
				return;
			}
			const std::uint8_t* raw = p0.buffData->rawVertexData;
			const std::uint8_t* dyn = nullptr;
			if (auto* d = ::netimmerse_cast<RE::BSDynamicTriShape*>(geom)) {
				auto& dd = d->GetDynamicTrishapeRuntimeData();
				if (!dd.dynamicData || dd.dataSize < part->vertexCount * 16u) {
					return;
				}
				dyn = static_cast<const std::uint8_t*>(dd.dynamicData);
			}
			const int bpv = std::min<int>(p0.bonesPerVertex, 4);
			const auto flags = static_cast<std::uint16_t>(p0.vertexDesc.GetFlags());
			const bool asSkin = st.kind == "skin" && st.name.find("Ovl") == std::string::npos;
			const bool asCloth = st.kind == "shaded" && (flags & leg::kVF_NORMAL);
			const bool asBody = st.kind == "no shader" && (flags & leg::kVF_NORMAL) && st.name.find("Ground") == std::string::npos;
			// outer layer test in the mesh's own (rest) space: normal pointing away from the shape's vertical axis
			float cx = 0.0f, cy = 0.0f;
			if (asCloth) {
				std::uint32_t cnt = 0;
				for (std::uint32_t k = 0; k < part->vertexCount; ++k) {
					leg::SkinVertex sv;
					if (leg::Decode(raw, dyn, L, k, boneCount, bpv, sv)) {
						cx += sv.pos.x;
						cy += sv.pos.y;
						++cnt;
					}
				}
				if (cnt) {
					cx /= cnt;
					cy /= cnt;
				}
			}
			const std::uint32_t nOff = 16 + ((flags & leg::kVF_UV) ? 4 : 0) + ((flags & leg::kVF_UV_2) ? 4 : 0);
			std::uint32_t       shapeIdx = 0, boneBase = 0;
			if (asCloth) {
				shapeIdx = static_cast<std::uint32_t>(probe.shapes.size());
				probe.shapes.push_back(st.name);
				boneBase = static_cast<std::uint32_t>(probe.bones.size());
				for (std::uint32_t i = 0; i < boneCount; ++i) {
					probe.bones.emplace_back(skin->bones[i] && skin->bones[i]->name.c_str() ? skin->bones[i]->name.c_str() : "?");
				}
			}
			for (std::uint32_t k = 0; k < part->vertexCount; ++k) {
				leg::SkinVertex sv;
				if (!leg::Decode(raw, dyn, L, k, boneCount, bpv, sv)) {
					continue;
				}
				const RE::NiPoint3 v{ sv.pos.x, sv.pos.y, sv.pos.z };
				RE::NiPoint3       P{};
				float              tw = 0.0f;
				int                dom = -1;
				float              domW = 0.0f;
				for (int j = 0; j < 4; ++j) {
					if (sv.bone[j] >= 0) {
						P += (m[sv.bone[j]] * v) * sv.w[j];
						tw += sv.w[j];
						if (sv.w[j] > domW) {
							domW = sv.w[j];
							dom = sv.bone[j];
						}
					}
				}
				if (!(tw > 0.0f)) {
					continue;
				}
				P = P / tw;
				if (asSkin) {
					probe.skinP.push_back(P);
				} else if (asBody) {
					const std::uint8_t* nb = raw + static_cast<std::size_t>(k) * L.stride + nOff;
					const RE::NiPoint3  n{ nb[0] / 127.5f - 1.0f, nb[1] / 127.5f - 1.0f, nb[2] / 127.5f - 1.0f };
					RE::NiPoint3        N{};
					for (int j = 0; j < 4; ++j) {
						if (sv.bone[j] >= 0) {
							N += (m[sv.bone[j]].rotate * n) * sv.w[j];
						}
					}
					const float nl = N.Length();
					if (nl > 1e-4f) {
						probe.bodyP.push_back(P);
						probe.bodyN.push_back(N / nl);
					}
				} else if (asCloth && dom >= 0) {
					const std::uint8_t* nb = raw + static_cast<std::size_t>(k) * L.stride + nOff;
					const RE::NiPoint3  n{ nb[0] / 127.5f - 1.0f, nb[1] / 127.5f - 1.0f, nb[2] / 127.5f - 1.0f };
					if (n.x * (sv.pos.x - cx) + n.y * (sv.pos.y - cy) > 0.0f) {
						RE::NiPoint3 N{};
						for (int j = 0; j < 4; ++j) {
							if (sv.bone[j] >= 0) {
								N += (m[sv.bone[j]].rotate * n) * sv.w[j];
							}
						}
						const float nl = N.Length();
						if (nl > 1e-4f) {
							probe.cloth.push_back({ P, N / nl, shapeIdx, boneBase + static_cast<std::uint32_t>(dom) });
						}
					}
				}
				++st.verts;
				float top = -1e9f;
				for (const auto& t : a_seat) {
					if (t.Covers(P.x, P.y)) {
						top = std::max(top, t.Z(P.x, P.y));
					}
				}
				if (top < -1e8f) {
					continue;
				}
				++st.foot;
				const float depth = top - P.z;
				st.lowZ = std::min(st.lowZ, P.z);
				if (depth > 0.0f) {
					++st.below;
					st.maxDepth = std::max(st.maxDepth, depth);
					if (depth > a_reach) {
						++st.beyond;
					}
				} else if (depth > -2.0f) {
					++st.resting;
				}
			}
			out.push_back(std::move(st));
		}
	}

	std::string SeatReport(RE::Actor* a_actor, const Live& a_live, const std::vector<RE::NiPoint3>& a_seat, float a_reach, const char* a_dump)
	{
		auto* root = a_actor ? a_actor->Get3D(false) : nullptr;
		if (!root || a_seat.size() < 3) {
			return "no 3D or no seat";
		}
		std::vector<SeatTri> tris;
		float zlo = 1e9f, zhi = -1e9f;
		for (std::size_t i = 0; i + 2 < a_seat.size(); i += 3) {
			SeatTri t{ a_seat[i], a_seat[i + 1], a_seat[i + 2] };
			const RE::NiPoint3 e1 = t.b - t.a, e2 = t.c - t.a;
			RE::NiPoint3       n = e1.Cross(e2);
			if (n.z < 0) {
				n = -n;
			}
			const float len = n.Length();
			if (len < 1e-5f || n.z / len < 0.3f) {
				continue;
			}
			n = n / len;
			t.nx = n.x, t.ny = n.y, t.nz = n.z, t.d = n.Dot(t.a);
			zlo = std::min({ zlo, t.a.z, t.b.z, t.c.z });
			zhi = std::max({ zhi, t.a.z, t.b.z, t.c.z });
			tris.push_back(t);
		}
		std::vector<ShapeStat> stats;
		Probe                  probe;
		WalkSeat(root, a_live, tris, a_reach, stats, probe);
		auto z = [&](const char* n) -> float {
			auto* o = root->GetObjectByName(n);
			auto  it = o ? a_live.find(o) : a_live.end();
			return it != a_live.end() ? it->second.translate.z : 0.0f;
		};
		std::string r = std::format("seat z {:.1f}..{:.1f} ({} tris); pelvis z {:.1f}, thighs {:.1f}/{:.1f}, calves {:.1f}/{:.1f}", zlo, zhi, tris.size(),
			z("NPC Pelvis [Pelv]"), z("NPC L Thigh [LThg]"), z("NPC R Thigh [RThg]"), z("NPC L Calf [LClf]"), z("NPC R Calf [RClf]"));
		for (const auto& s : stats) {
			if (s.foot == 0) {
				continue;
			}
			r += std::format("\n      [seat] '{}' ({}): {} verts, {} over the seat: {} resting on it, {} below its top (deepest {:.1f}, {} deeper than {:.0f}), lowest z {:.1f}",
				s.name, s.kind, s.verts, s.foot, s.resting, s.below, s.maxDepth, s.beyond, a_reach, s.lowZ);
		}
		// skin poking through cloth: a skin vertex lies outside the nearest outer-layer cloth vertex (within 3 units,
		// along that vertex's outward normal). Located in the pelvis frame (x right, y forward, z up).
		{
			constexpr float kCell = 3.0f;
			auto key = [](int x, int y, int z) { return (static_cast<std::int64_t>(x) * 73856093) ^ (static_cast<std::int64_t>(y) * 19349663) ^ (static_cast<std::int64_t>(z) * 83492791); };
			auto cell = [&](float v) { return static_cast<int>(std::floor(v / kCell)); };
			std::unordered_multimap<std::int64_t, std::uint32_t> grid;
			grid.reserve(probe.cloth.size());
			for (std::uint32_t i = 0; i < probe.cloth.size(); ++i) {
				grid.emplace(key(cell(probe.cloth[i].p.x), cell(probe.cloth[i].p.y), cell(probe.cloth[i].p.z)), i);
			}
			RE::NiTransform pelvisInv;
			if (auto* pv = root->GetObjectByName("NPC Pelvis [Pelv]")) {
				auto it = a_live.find(pv);
				pelvisInv = (it != a_live.end() ? it->second : pv->world).Invert();
			}
			struct Acc
			{
				std::uint32_t out = 0;
				float         deepest = 0.0f;
				RE::NiPoint3  sum{};
				std::map<std::uint32_t, std::uint32_t> bones;
			};
			std::vector<Acc> acc(probe.shapes.size());
			std::uint32_t    nearCount = 0;
			for (const auto& S : probe.skinP) {
				const int cx = cell(S.x), cy = cell(S.y), cz = cell(S.z);
				float     best = kCell * kCell;
				int       bi = -1;
				for (int dx = -1; dx <= 1; ++dx)
					for (int dy = -1; dy <= 1; ++dy)
						for (int dz = -1; dz <= 1; ++dz) {
							auto [b, e] = grid.equal_range(key(cx + dx, cy + dy, cz + dz));
							for (auto it = b; it != e; ++it) {
								const auto  d = S - probe.cloth[it->second].p;
								const float d2 = d.Dot(d);
								if (d2 < best) {
									best = d2;
									bi = static_cast<int>(it->second);
								}
							}
						}
				if (bi < 0) {
					continue;
				}
				++nearCount;
				const auto& C = probe.cloth[bi];
				const float side = (S - C.p).Dot(C.n);
				if (side > 0.3f && best - side * side < 1.5f * 1.5f) {  // straight out from the cloth, not beside a hem
					auto& a = acc[C.shape];
					++a.out;
					a.deepest = std::max(a.deepest, side);
					a.sum += pelvisInv * S;
					++a.bones[C.bone];
				}
			}
			bool any = false;
			for (std::size_t i = 0; i < acc.size(); ++i) {
				if (acc[i].out == 0) {
					continue;
				}
				any = true;
				std::vector<std::pair<std::uint32_t, std::uint32_t>> top(acc[i].bones.begin(), acc[i].bones.end());
				std::ranges::sort(top, [](auto& x, auto& y) { return x.second > y.second; });
				std::string bl;
				for (std::size_t j = 0; j < top.size() && j < 8; ++j) {
					bl += std::format("{}{} ({})", j ? ", " : "", probe.bones[top[j].first], top[j].second);
				}
				const auto c = acc[i].sum / static_cast<float>(acc[i].out);
				r += std::format("\n      [poke] '{}': skin outside it at {} skin vertices (deepest {:.1f}, centre in pelvis space {:.1f} {:.1f} {:.1f}); by cloth bone: {}",
					probe.shapes[i], acc[i].out, acc[i].deepest, c.x, c.y, c.z, bl);
			}
			if (!any) {
				r += std::format("\n      [poke] none ({} skin vertices within 3 of the cloth, {} outer cloth vertices)", nearCount, probe.cloth.size());
			}

			// cloth inside the outfit's collision body (behind its surface, within 3 units, straight in)
			std::unordered_multimap<std::int64_t, std::uint32_t> bgrid;
			for (std::uint32_t i = 0; i < probe.bodyP.size(); ++i) {
				bgrid.emplace(key(cell(probe.bodyP[i].x), cell(probe.bodyP[i].y), cell(probe.bodyP[i].z)), i);
			}
			std::vector<Acc> inb(probe.shapes.size());
			std::vector<std::uint8_t> flagged(probe.cloth.size(), 0);
			for (std::uint32_t ci = 0; ci < probe.cloth.size(); ++ci) {
				const auto& C = probe.cloth[ci];
				const int   cx = cell(C.p.x), cy = cell(C.p.y), cz = cell(C.p.z);
				float       best = kCell * kCell;
				int         bi = -1;
				for (int dx = -1; dx <= 1; ++dx)
					for (int dy = -1; dy <= 1; ++dy)
						for (int dz = -1; dz <= 1; ++dz) {
							auto [b, e] = bgrid.equal_range(key(cx + dx, cy + dy, cz + dz));
							for (auto it = b; it != e; ++it) {
								const auto  d = C.p - probe.bodyP[it->second];
								const float d2 = d.Dot(d);
								if (d2 < best) {
									best = d2;
									bi = static_cast<int>(it->second);
								}
							}
						}
				if (bi < 0) {
					continue;
				}
				const float side = (C.p - probe.bodyP[bi]).Dot(probe.bodyN[bi]);
				if (side < -0.3f && best - side * side < 1.5f * 1.5f) {
					auto& a = inb[C.shape];
					++a.out;
					a.deepest = std::max(a.deepest, -side);
					a.sum += pelvisInv * C.p;
					++a.bones[C.bone];
					flagged[ci] = 1;
				}
			}
			bool anyIn = false;
			for (std::size_t i = 0; i < inb.size(); ++i) {
				if (inb[i].out == 0) {
					continue;
				}
				anyIn = true;
				std::vector<std::pair<std::uint32_t, std::uint32_t>> top(inb[i].bones.begin(), inb[i].bones.end());
				std::ranges::sort(top, [](auto& x, auto& y) { return x.second > y.second; });
				std::string bl;
				for (std::size_t j = 0; j < top.size() && j < 8; ++j) {
					bl += std::format("{}{} ({})", j ? ", " : "", probe.bones[top[j].first], top[j].second);
				}
				const auto c = inb[i].sum / static_cast<float>(inb[i].out);
				r += std::format("\n      [inside] '{}': {} cloth vertices inside the collision body (deepest {:.1f}, centre in pelvis space {:.1f} {:.1f} {:.1f}); by cloth bone: {}",
					probe.shapes[i], inb[i].out, inb[i].deepest, c.x, c.y, c.z, bl);
			}
			if (!anyIn) {
				r += std::format("\n      [inside] none ({} collision body vertices)", probe.bodyP.size());
			}

			// point dump for renders (pelvis space): S skin, B body, C cloth, X cloth inside the body
			if (a_dump && *a_dump) {
				std::error_code ec;
				std::filesystem::create_directories("Data/SKSE/Plugins/Settle/debug", ec);
				std::ofstream f(std::format("Data/SKSE/Plugins/Settle/debug/{}.txt", a_dump), std::ios::trunc);
				for (const auto& q : probe.skinP) {
					const auto v = pelvisInv * q;
					f << std::format("S {:.2f} {:.2f} {:.2f}\n", v.x, v.y, v.z);
				}
				for (const auto& q : probe.bodyP) {
					const auto v = pelvisInv * q;
					f << std::format("B {:.2f} {:.2f} {:.2f}\n", v.x, v.y, v.z);
				}
				for (std::uint32_t ci = 0; ci < probe.cloth.size(); ++ci) {
					const auto v = pelvisInv * probe.cloth[ci].p;
					f << std::format("{} {:.2f} {:.2f} {:.2f} {}\n", flagged[ci] ? 'X' : 'C', v.x, v.y, v.z, probe.shapes[probe.cloth[ci].shape]);
				}
			}
		}
		return r;
	}

	Result Select(const smp::Model& m, const hdt::world::HugParams& p, RE::Actor* a_actor, const RefPose& pose,
		const std::function<RE::NiAVObject*(const std::string&)>& resolve)
	{
		static const char* kThigh[2] = { "NPC L Thigh [LThg]", "NPC R Thigh [RThg]" };
		static const char* kCalf[2] = { "NPC L Calf [LClf]", "NPC R Calf [RClf]" };
		static const char* kFoot[2] = { "NPC L Foot [Lft ]", "NPC R Foot [Rft ]" };
		static const std::unordered_set<std::string> kLeg = { "NPC L Thigh [LThg]", "NPC R Thigh [RThg]", "NPC L Calf [LClf]", "NPC R Calf [RClf]" };
		static const std::unordered_set<std::string> kUpper = { "NPC Spine1 [Spn1]", "NPC Spine2 [Spn2]", "NPC Neck [Neck]", "NPC Head [Head]",
			"NPC L Clavicle [LClv]", "NPC R Clavicle [RClv]" };

		Result out;
		auto* root = a_actor->Get3D(false);
		if (!root || !pose.ok()) {
			out.report = "no skeleton or reference pose, skipped";
			return out;
		}
		auto at = [&](RE::NiAVObject* n) -> const RE::NiTransform* { return n ? pose.Get(n) : nullptr; };

		// per side: segment 0 = thigh (hip -> knee), segment 1 = shin (knee -> ankle)
		RE::NiPoint3 segA[2][2], segB[2][2];
		for (int s = 0; s < 2; ++s) {
			const auto* thigh = at(root->GetObjectByName(kThigh[s]));
			const auto* calf = at(root->GetObjectByName(kCalf[s]));
			const auto* foot = at(root->GetObjectByName(kFoot[s]));
			if (!thigh || !calf || !foot) {
				out.report = "no thigh/calf/foot nodes, skipped";
				return out;
			}
			segA[s][0] = thigh->translate;
			segB[s][0] = calf->translate;
			segA[s][1] = segB[s][0];
			segB[s][1] = foot->translate;
		}
		auto fwd = Rotate(at(root)->rotate, { 0, 1, 0 });
		fwd = fwd / std::max(Len(fwd), 1e-6f);

		// the outfit's bones (declared, or created by its constraints) and the constraint graph
		std::unordered_set<std::string> names;
		for (const auto& [n, mass] : m.boneMass) {
			names.insert(n);
		}
		for (const auto& [n, mass] : m.implicitMass) {
			names.insert(n);
		}
		std::unordered_map<std::string, std::vector<std::string>> adj;
		for (const auto& [a, b] : m.edges) {
			adj[a].push_back(b);
			adj[b].push_back(a);
		}
		std::unordered_map<std::string, RE::NiAVObject*> nodeOf;
		for (const auto& n : names) {
			if (auto* node = resolve(n)) {
				nodeOf[n] = node;
			}
		}
		if (p.debug >= 2) {
			std::size_t shown = 0;
			for (const auto& n : names) {
				if (m.Dynamic(n) && shown++ < 3) {
					auto* nd = nodeOf.contains(n) ? nodeOf[n] : nullptr;
					const auto* tr = nd ? pose.Get(nd) : nullptr;
					out.report += std::format("\n      [node] '{}' -> '{}' at ({:.1f}, {:.1f}, {:.1f})", n, nd ? nd->name.c_str() : "(none)",
						tr ? tr->translate.x : 0.f, tr ? tr->translate.y : 0.f, tr ? tr->translate.z : 0.f);
				}
			}
		}
		auto node = [&](const std::string& n) -> RE::NiAVObject* {
			auto it = nodeOf.find(n);
			return it != nodeOf.end() ? it->second : nullptr;
		};

		// true when the dynamic bone's chain reaches kinematic anchors and none of them is upper body
		auto lowerBodyChain = [&](const std::string& start) {
			std::unordered_set<std::string> seen{ start };
			std::vector<std::string>        todo{ start };
			bool                            anchored = false;
			while (!todo.empty()) {
				auto b = todo.back();
				todo.pop_back();
				auto it = adj.find(b);
				if (it == adj.end()) {
					continue;
				}
				for (const auto& nb : it->second) {
					if (!seen.insert(nb).second) {
						continue;
					}
					if (!m.Dynamic(nb)) {
						auto* n = node(nb);
						if (!n) {
							continue;
						}
						if (NodeUnder(n, kUpper, root)) {
							return false;
						}
						anchored = true;
					} else {
						todo.push_back(nb);
					}
				}
			}
			return anchored;
		};

		// dynamic bones with a node and a reference-pose transform
		std::unordered_map<RE::NiAVObject*, std::string> dynByNode;
		std::vector<std::string>                         dynamicBones;
		for (const auto& n : names) {
			if (!m.Dynamic(n)) {
				continue;
			}
			auto* nd = node(n);
			if (nd && at(nd)) {
				dynByNode[nd] = n;
				dynamicBones.push_back(n);
			}
		}
		std::ranges::sort(dynamicBones);  // stable output order

		// leg-surface cap (Settle 2.0): skin of the hips/legs and the cloth each dynamic bone carries, reference pose
		const bool legCap = p.size >= offsetof(hdt::world::HugParams, legClearance) + sizeof(float) && p.legClearance >= 0.0f;
		LegData    legData;
		if (legCap) {
			for (int s = 0; s < 2; ++s) {
				legData.surface.seg[s][0].Set(F(segA[s][0]), F(segB[s][0]), F(fwd));
				legData.surface.seg[s][1].Set(F(segA[s][1]), F(segB[s][1]), F(fwd));
			}
			legData.surface.Clear();
			std::unordered_set<std::string> clothNodes;
			for (const auto& [nd, n] : dynByNode) {
				clothNodes.insert(n);
			}
			static const std::unordered_set<std::string> kThighs = { "NPC L Thigh [LThg]", "NPC R Thigh [RThg]" };
			CollectLegData(root, root, pose, clothNodes, kThighs, legData);
		}
		std::uint32_t capped = 0;

		auto columnRoot = [&](const std::string& b) {
			std::string    r = b;
			RE::NiAVObject* n = node(b) ? node(b)->parent : nullptr;
			for (int depth = 0; n && depth < 64; ++depth, n = n->parent) {
				auto it = dynByNode.find(n);
				if (it == dynByNode.end()) {
					break;
				}
				r = it->second;
			}
			return r;
		};
		auto isTail = [&](const std::string& b) {
			for (RE::NiAVObject* n = node(b); n && n != root; n = n->parent) {
				if (IsTailName(n->name.c_str())) {
					return true;
				}
			}
			return false;
		};
		auto thighDist = [&](const RE::NiPoint3& P, int s, float& t, RE::NiPoint3& on) {
			const auto ax = segB[s][0] - segA[s][0];
			const float len2 = std::max(Dot(ax, ax), 1.f);
			t = Dot(P - segA[s][0], ax) / len2;
			on = segA[s][0] + ax * std::clamp(t, 0.f, 1.f);
			return Len(P - on);
		};

		std::unordered_map<std::string, float> colSum, colFwd;
		std::unordered_map<std::string, int>   colCount;
		for (const auto& b : dynamicBones) {
			float        t0, t1;
			RE::NiPoint3 on0, on1;
			const auto   P = at(node(b))->translate;
			const auto   r = columnRoot(b);
			const float  d0 = thighDist(P, 0, t0, on0), d1 = thighDist(P, 1, t1, on1);
			colSum[r] += d0 - d1;
			const auto v = P - (d0 <= d1 ? on0 : on1);
			colFwd[r] += Dot(v, fwd) / std::max(Len(v), 0.01f);
			colCount[r] += 1;
		}

		// a leg bone the outfit simulates itself is left alone (fork: getSegBone)
		auto legUsable = [&](const char* leg) {
			if (m.Declared(leg) || m.implicitMass.contains(leg)) {
				return !m.Dynamic(leg);
			}
			return m.skinDefaultMass == 0.0f;  // created from skinning with the default template at that point
		};

		// skirt length: how far below the knee the cloth reaches (0 = knee, 1 = ankle), on the nearer leg
		float reachShin = -1.f;
		for (const auto& b : dynamicBones) {
			if (NodeUnder(node(b), kLeg, root) || !lowerBodyChain(b) || isTail(b)) {
				continue;
			}
			float        t0, t1;
			RE::NiPoint3 on0, on1;
			const auto   P = at(node(b))->translate;
			const float  d0 = thighDist(P, 0, t0, on0), d1 = thighDist(P, 1, t1, on1);
			const int    s = d0 <= d1 ? 0 : 1;
			if ((s == 0 ? t0 : t1) < 0.9f) {
				continue;
			}
			const auto ax = segB[s][1] - segA[s][1];
			reachShin = std::max(reachShin, Dot(P - segA[s][1], ax) / std::max(Dot(ax, ax), 1.f));
		}
		// what the freeze holds later: every lower-body cloth bone, with the leg bone it follows (or the pelvis above the hips)
		for (const auto& b : dynamicBones) {
			if (NodeUnder(node(b), kLeg, root) || isTail(b) || !lowerBodyChain(b)) {
				continue;
			}
			float        t[2], d[2];
			RE::NiPoint3 on;
			const auto   P = at(node(b))->translate;
			for (int s = 0; s < 2; ++s) {
				d[s] = thighDist(P, s, t[s], on);
			}
			const auto  r = columnRoot(b);
			const float colMean = colCount[r] ? colSum[r] / colCount[r] : (d[0] - d[1]);
			const int   s = colMean <= 0.f ? 0 : 1;
			if (auto* to = root->GetObjectByName(t[s] < p.tMin ? "NPC Pelvis [Pelv]" : (t[s] > p.kneeT && p.shinMax > 0.f) ? kCalf[s] : kThigh[s])) {
				out.holds.push_back({ RE::NiPointer<RE::NiAVObject>(node(b)), RE::NiPointer<RE::NiAVObject>(to) });
			}
		}
		if (p.longSkirt > 0.f && reachShin > p.longSkirt) {
			out.longSkirt = true;
			out.report = std::format("long skirt (cloth reaches {:.2f} down the shin > fHugLongSkirt {:.2f}): no hug, plain physics + seat collision", reachShin, p.longSkirt);
			const bool wantLegs = p.size >= offsetof(hdt::world::HugParams, legCollider) + sizeof(float) && p.legCollider > 0.f;
			if (wantLegs && legCap && legData.surface.Samples() > 0) {
				const float clear = std::max(p.legClearance, 0.0f);
				for (int s = 0; s < 2; ++s) {
					for (int g = 0; g < 2; ++g) {
						const char* bone = g == 0 ? kThigh[s] : kCalf[s];
						auto*       nd = root->GetObjectByName(bone);
						auto        tris = g == 0 ? leg::Tube(legData.surface, s, 0, clear, 0.05f, 1.0f) : leg::Tube(legData.surface, s, 1, clear, 0.0f, 0.95f);
						if (!nd || tris.empty() || !legUsable(bone)) {
							continue;
						}
						Tube tube;
						tube.bone = bone;
						tube.node = nd;
						for (const auto& q : tris) {
							tube.tris.push_back({ q.x, q.y, q.z });
						}
						out.tubes.push_back(std::move(tube));
					}
				}
				out.report += std::format("; leg collider: {} tubes", out.tubes.size());
			}
			return out;
		}


		std::uint32_t added = 0, dynamic = 0, upper = 0, leg = 0, outOfRange = 0, back = 0, pulled = 0, shin = 0, tails = 0;
		std::string   detail, tag;
		auto note = [&](const std::string& b, const char* what, const char* seg, float t, float d) {
			if (p.debug >= 2) {
				detail += std::format("\n      {} {} t={:.2f} d={:.1f}: {}{}", b, seg, t, d, what, tag);
			}
		};
		std::unordered_set<std::string> usedLegs;
		for (const auto& b : dynamicBones) {
			++dynamic;
			tag.clear();
			if (NodeUnder(node(b), kLeg, root)) {
				++leg;
				note(b, "under a leg node", "-", 0, 0);
				continue;
			}
			if (isTail(b)) {
				++tails;
				note(b, "tail, left free", "-", 0, 0);
				continue;
			}
			if (!lowerBodyChain(b)) {
				++upper;
				note(b, "upper-body or unanchored chain", "-", 0, 0);
				continue;
			}
			const auto* tr = at(node(b));
			const auto  P = tr->translate;
			float        thighT[2], thighD[2];
			RE::NiPoint3 thighOn[2];
			for (int s = 0; s < 2; ++s) {
				thighD[s] = thighDist(P, s, thighT[s], thighOn[s]);
			}
			const auto  r = columnRoot(b);
			const float colMean = colCount[r] ? colSum[r] / colCount[r] : (thighD[0] - thighD[1]);
			const int   side = colMean <= 0.f ? 0 : 1;  // the whole panel follows one thigh
			if (p.centerBand > 0.f && std::fabs(colMean) < p.centerBand) {
				++outOfRange;
				note(b, "centre panel (centerBand)", "-", thighT[side], thighD[side]);
				continue;
			}
			const float colF = colCount[r] ? colFwd[r] / colCount[r] : 1.f;
			tag = std::format(" [col {:+.1f}, fwd {:.2f}]", colMean, colF);
			const bool blend = p.centerBlend > 0.f && std::fabs(colMean) < p.centerBlend;
			auto hugTo = [&](int s, bool soft) -> int {
				int          seg = 0;
				float        bestT = thighT[s], bestD = thighD[s];
				RE::NiPoint3 bestAxis = thighOn[s];
				if (thighT[s] > p.kneeT && p.shinMax > 0.f) {
					const auto  ax = segB[s][1] - segA[s][1];
					const float len2 = std::max(Dot(ax, ax), 1.f);
					const float t = Dot(P - segA[s][1], ax) / len2;
					seg = 1;
					bestT = t;
					bestAxis = segA[s][1] + ax * std::clamp(t, 0.f, 1.f);
					bestD = Len(P - bestAxis);
				}
				const char* segName = seg == 0 ? "thigh" : "shin";
				if (seg == 0 && p.frontArc > 0.f && colF < std::cos(p.frontArc * 0.0174533f)) {
					note(b, "side/back panel left free (frontArc)", segName, bestT, bestD);
					return 0;
				}
				bool inRange = bestD <= p.maxDist;
				if (inRange && seg == 0) {
					inRange = bestT >= p.tMin && bestT <= p.tMax;
				}
				if (inRange && seg == 1) {
					inRange = p.shinMax > 0.f && bestT <= p.shinMax;
				}
				if (!inRange) {
					note(b, bestD > p.maxDist ? "beyond maxDist" : (seg == 0 && bestT < p.tMin) ? "above tMin" : "out of leg range", segName, bestT, bestD);
					return 0;
				}
				const char* target = seg == 0 ? kThigh[s] : kCalf[s];
				if (!legUsable(target)) {
					note(b, "leg bone is simulated by the item", segName, bestT, bestD);
					return 0;
				}
				// rest offset (world): the cloth bone rests `shift` away from its reference-pose spot relative to the leg;
				// linear diff = (B - A) in A's axes, so the equilibrium is -shift in A's axes
				RE::NiPoint3 shift{};
				const bool   isBack = Dot(P - bestAxis, fwd) < 0.f;
				if (p.backLift > 0.f && isBack && seg == 0) {
					shift += fwd * p.backLift;
					++back;
				}
				const float surface = seg == 0 ? p.surface : p.shinSurface;
				const bool  frontOnly = p.pullMode >= 0.5f;
				const float reach = frontOnly ? Dot(P - bestAxis, fwd) : bestD;
				const float inward = std::min(p.pull, std::max(0.f, reach - surface) * std::max(0.f, p.pullFraction));
				if (inward > 0.01f && bestD > 0.01f) {
					shift += frontOnly ? fwd * -inward : (bestAxis - P) / bestD * inward;
					++pulled;
				}
				float allowed = 1.0f;
				if (legCap && legData.surface.Samples() > 0 && Len(shift) > 0.01f) {
					auto it = legData.carried.find(b);
					if (it != legData.carried.end() && !it->second.empty()) {
						allowed = leg::Allowed(legData.surface, it->second, F(shift), p.legClearance, -1.0f);
						shift = shift * allowed;
						if (allowed < 0.99f) {
							++capped;
							tag += std::format(" [leg cap {:.0f}%]", allowed * 100.0f);
						}
					}
				}
				const auto eq = RotateInv(tr->rotate, shift) * -1.0f;
				note(b, soft ? (s == 0 ? "blend L (centerBlend)" : "blend R (centerBlend)") : inward > 0.01f ? (isBack && seg == 0 ? "hug + pull + back lift" : "hug + pull") : (isBack && seg == 0 ? "hug + back lift" : "hug"), segName, bestT, bestD);

				smp::Tie t;
				t.boneA = b;
				t.boneB = target;
				t.equilibrium = eq;
				t.linearLimit = soft ? std::max(p.linearLimit, 30.f) : p.linearLimit;
				t.angularLimit = soft ? std::max(p.angularLimit, 1.5f) : p.angularLimit;
				t.linearStiffness = p.linearStiffness;
				t.angularStiffness = p.angularStiffness;
				t.damping = p.damping;
				out.ties.push_back(std::move(t));
				usedLegs.insert(target);
				++added;
				if (seg == 1) {
					++shin;
				}
				return 1;
			};
			if (blend ? (hugTo(0, true) + hugTo(1, true)) == 0 : hugTo(side, false) == 0) {
				++outOfRange;
			}
		}
		for (const auto& l : usedLegs) {
			if (!m.Declared(l)) {
				out.legBones.push_back(l);
			}
		}
		std::ranges::sort(out.legBones);
		std::string legInfo = "leg cap off";
		if (legCap) {
			legInfo = std::format("{} moves capped at the leg surface ({} skin points from {} skin shapes, {} cloth shapes)", capped,
				legData.surface.Samples(), legData.skinShapes, legData.clothShapes);
			if (p.debug >= 2) {
				for (const auto& line : legData.shapes) {
					detail += "\n      [leg] " + line;
				}
			}
		}
		out.report = std::format("{}{} hug ties (skirt reaches {:.2f} down the shin; {} on the shins, {} pulled to the leg, {} with back lift; {}); {} dynamic bones: {} under the legs, {} on upper-body/unanchored chains, {} tail bones, {} outside leg range{}",
			std::exchange(out.report, std::string()), added, reachShin, shin, pulled, back, legInfo, dynamic, leg, upper, tails, outOfRange, detail);
		return out;
	}
}
