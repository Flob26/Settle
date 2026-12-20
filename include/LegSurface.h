#pragma once

// Settle 2.0: where the actor's legs actually are, so the seated hug never pulls cloth inside them.
//
// Why: the hug moves each tied cloth bone's rest spot toward the thigh (pull / surface / back lift). Settle 1.x
// relied on the outfit's own body collision (e.g. a "32colBody" shape) to stop the cloth at the skin. FSMP's
// per-triangle collision only acts on cloth at most `penetration` behind a triangle
// (hdtSkinnedMeshAlgorithm.cpp: distanceFromPlane >= -penetration), so a collision body that is thin, offset or
// creases when seated lets the cloth through, and the hug then drags it to the bone (Dibella's Grace with the
// vanilla-body meshes, Dec 2026). Fix: measure the leg surface from the actor's own skinned meshes in the
// reference pose and limit each tie's move so none of the cloth vertices it carries ends up inside it.
//
// Plain math only (no game types), so the same code runs in Settle and in the offline test harness.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace settle::leg
{
	struct F3
	{
		float x = 0, y = 0, z = 0;
		F3 operator+(const F3& o) const { return { x + o.x, y + o.y, z + o.z }; }
		F3 operator-(const F3& o) const { return { x - o.x, y - o.y, z - o.z }; }
		F3 operator*(float s) const { return { x * s, y * s, z * s }; }
	};
	inline float Dot(const F3& a, const F3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	inline F3    Cross(const F3& a, const F3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
	inline float Len(const F3& a) { return std::sqrt(Dot(a, a)); }
	inline F3    Norm(const F3& a)
	{
		const float l = Len(a);
		return l > 1e-6f ? a * (1.0f / l) : F3{ 0, 0, 1 };
	}

	// one leg segment (thigh: hip -> knee, shin: knee -> ankle) and a frame around it for the angle bins
	struct Segment
	{
		F3   a, b;     // ends (bone origins)
		F3   u, v;     // unit vectors perpendicular to the segment; u = the actor's forward
		bool ok = false;

		void Set(const F3& a_from, const F3& a_to, const F3& a_fwd)
		{
			a = a_from;
			b = a_to;
			const F3 ax = Norm(b - a);
			u = Norm(a_fwd - ax * Dot(a_fwd, ax));
			v = Cross(ax, u);
			ok = Len(b - a) > 1.0f;
		}
		// t along the segment (0 = a, 1 = b, unclamped), distance from the segment's line (clamped to its ends),
		// angle around it
		void Measure(const F3& p, float& t, float& d, float& ang) const
		{
			const F3    ax = b - a;
			const float len2 = std::max(Dot(ax, ax), 1.0f);
			t = Dot(p - a, ax) * (1.0f / len2);
			const F3 r = p - (a + ax * std::clamp(t, 0.0f, 1.0f));
			d = Len(r);
			ang = std::atan2(Dot(r, v), Dot(r, u));
		}
	};

	class Surface
	{
	public:
		static constexpr int   kT = 15;  // t bins of 0.1 from -0.2 to 1.3
		static constexpr int   kA = 12;  // angle bins of 30 degrees
		static constexpr float kT0 = -0.2f, kDT = 0.1f;

		Segment seg[2][2];  // [side L/R][0 thigh, 1 shin]

		void Clear()
		{
			for (auto& s : r)
				for (auto& g : s)
					for (auto& t : g)
						std::fill(std::begin(t), std::end(t), -1.0f);
			samples = 0;
		}
		// a point on the skin of the hips or legs: filed under the nearest leg segment (within a_maxDist of its line)
		bool Add(const F3& p, float a_maxDist = 16.0f)
		{
			int   bs = -1, bg = -1;
			float bt = 0, bd = a_maxDist, ba = 0;
			for (int s = 0; s < 2; ++s) {
				for (int g = 0; g < 2; ++g) {
					if (!seg[s][g].ok) {
						continue;
					}
					float t, d, ang;
					seg[s][g].Measure(p, t, d, ang);
					if (TBin(t) >= 0 && d < bd) {
						bs = s, bg = g, bt = t, bd = d, ba = ang;
					}
				}
			}
			if (bs < 0) {
				return false;
			}
			auto& cell = r[bs][bg][TBin(bt)][ABin(ba)];
			cell = std::max(cell, bd);
			++samples;
			return true;
		}
		int Samples() const { return samples; }

		// radius of the skin around the segment at (t, angle): the largest sample in the bin and its neighbours
		// (low-poly bodies leave bins empty); < 0 = no data
		float Radius(int a_side, int a_seg, float t, float ang) const
		{
			const int ti = TBin(t), ai = ABin(ang);
			if (ti < 0) {
				return -1.0f;
			}
			// widen along the leg until something is found (at most 3 bins = 0.3 of the segment each way)
			for (int reach = 1; reach <= 3; ++reach) {
				float best = -1.0f;
				for (int dt = -reach; dt <= reach; ++dt) {
					const int tt = ti + dt;
					if (tt < 0 || tt >= kT) {
						continue;
					}
					for (int da = -1; da <= 1; ++da) {
						best = std::max(best, r[a_side][a_seg][tt][(ai + da + kA) % kA]);
					}
				}
				if (best >= 0.0f) {
					return best;
				}
			}
			return -1.0f;
		}

		// how far p is inside the skin of the given segment (+ clearance); <= 0 = outside. a_fallback: radius to use
		// where nothing was measured (< 0 = treat as outside)
		float Depth(int a_side, int a_seg, const F3& p, float a_clearance, float a_fallback) const
		{
			const auto& s = seg[a_side][a_seg];
			if (!s.ok) {
				return 0.0f;
			}
			float t, d, ang;
			s.Measure(p, t, d, ang);
			if (t < kT0 || t > kT0 + kT * kDT) {
				return 0.0f;
			}
			float rad = Radius(a_side, a_seg, t, ang);
			if (rad < 0.0f) {
				rad = a_fallback;
			}
			return rad < 0.0f ? 0.0f : rad + a_clearance - d;
		}

	private:
		static int TBin(float t)
		{
			const int i = static_cast<int>(std::floor((t - kT0) / kDT));
			return i >= 0 && i < kT ? i : -1;
		}
		static int ABin(float ang)
		{
			const float u = (ang + 3.14159265f) / (2.0f * 3.14159265f);
			return std::clamp(static_cast<int>(u * kA), 0, kA - 1);
		}

		float r[2][2][kT][kA];
		int   samples = 0;
	};

	// One tie's cloth: the vertices the tied bone carries (reference-pose position, that bone's weight).
	using Carried = std::vector<std::pair<F3, float>>;

	// The largest fraction (0..1) of the move `a_shift` that keeps every carried vertex outside the skin of both
	// legs (+ clearance). A vertex that already starts inside may not go deeper. a_fallback = radius used where no
	// skin was measured (< 0 = no limit there).
	inline float Allowed(const Surface& s, const Carried& a_verts, const F3& a_shift, float a_clearance, float a_fallback,
		int* a_worst = nullptr)
	{
		auto depth = [&](const F3& p) {
			float d = 0.0f;
			for (int side = 0; side < 2; ++side) {
				for (int g = 0; g < 2; ++g) {
					d = std::max(d, s.Depth(side, g, p, a_clearance, a_fallback));
				}
			}
			return d;
		};
		std::vector<float> start(a_verts.size());
		for (std::size_t i = 0; i < a_verts.size(); ++i) {
			start[i] = std::max(0.0f, depth(a_verts[i].first));
		}
		auto fits = [&](float f, int* worst) {
			for (std::size_t i = 0; i < a_verts.size(); ++i) {
				const auto& [p, w] = a_verts[i];
				if (depth(p + a_shift * (w * f)) > start[i] + 0.05f) {
					if (worst) {
						*worst = static_cast<int>(i);
					}
					return false;
				}
			}
			return true;
		};
		if (fits(1.0f, nullptr)) {
			return 1.0f;
		}
		float lo = 0.0f, hi = 1.0f;
		for (int it = 0; it < 14; ++it) {
			const float mid = 0.5f * (lo + hi);
			(fits(mid, nullptr) ? lo : hi) = mid;
		}
		if (a_worst) {
			fits(hi, a_worst);
		}
		return lo;
	}

	// ---- skinned vertex data (NiSkinPartition::Partition::buffData->rawVertexData) ---------------------------------
	// Layout as FSMP's generateMeshBody reads it (hdtSkyrimSystem.cpp): the position is always 16 bytes (float3 + one
	// float) in skin-partition data, whether or not the shape has the full-precision flag; then 4 bytes each for UV,
	// UV2, normal, tangent, colour (when present); then 4 half-float weights and 4 byte bone indices. The bone indices
	// index the shape's NiSkinInstance::bones / NiSkinData bone list. Dynamic tri-shapes keep live positions in
	// dynamicData (16 bytes per vertex); their weights are still in the partition data.
	enum : std::uint16_t
	{
		kVF_VERTEX = 1 << 0,
		kVF_UV = 1 << 1,
		kVF_UV_2 = 1 << 2,
		kVF_NORMAL = 1 << 3,
		kVF_TANGENT = 1 << 4,
		kVF_COLORS = 1 << 5,
		kVF_SKINNED = 1 << 6,
		kVF_EYEDATA = 1 << 8,
	};

	struct SkinLayout
	{
		std::uint32_t stride = 0, skinOff = 0;
		bool          ok = false;

		static SkinLayout From(std::uint16_t a_flags)
		{
			SkinLayout l;
			if (!(a_flags & kVF_VERTEX) || !(a_flags & kVF_SKINNED)) {
				return l;
			}
			// same sizes as CommonLib's VertexDesc::GetSize (tangent only counts with a normal)
			std::uint32_t off = 16;
			off += (a_flags & kVF_UV) ? 4 : 0;
			off += (a_flags & kVF_UV_2) ? 4 : 0;
			off += (a_flags & kVF_NORMAL) ? ((a_flags & kVF_TANGENT) ? 8 : 4) : 0;
			off += (a_flags & kVF_COLORS) ? 4 : 0;
			l.skinOff = off;
			l.stride = off + 12 + ((a_flags & kVF_EYEDATA) ? 4 : 0);
			l.ok = true;
			return l;
		}
	};

	inline float HalfToFloat(std::uint16_t h)
	{
		const std::uint32_t sign = (h & 0x8000u) << 16, exp = (h >> 10) & 0x1Fu, man = h & 0x3FFu;
		std::uint32_t       bits;
		if (exp == 0) {
			if (man == 0) {
				bits = sign;
			} else {
				int           e = -1;
				std::uint32_t m = man;
				do {
					++e;
					m <<= 1;
				} while ((m & 0x400u) == 0);
				bits = sign | (static_cast<std::uint32_t>(127 - 15 - e) << 23) | ((m & 0x3FFu) << 13);
			}
		} else if (exp == 31) {
			bits = sign | 0x7F800000u | (man << 13);
		} else {
			bits = sign | ((exp - 15 + 127) << 23) | (man << 13);
		}
		float f;
		std::memcpy(&f, &bits, sizeof(f));
		return f;
	}

	struct SkinVertex
	{
		F3    pos;      // skin space
		int   bone[4];  // -1 = unused
		float w[4];
	};

	// false = unusable vertex (no valid weight)
	inline bool Decode(const std::uint8_t* a_raw, const std::uint8_t* a_dyn, const SkinLayout& L, std::uint32_t k, std::uint32_t a_bones,
		int a_bpv, SkinVertex& out)
	{
		const std::uint8_t* v = a_raw + static_cast<std::size_t>(k) * L.stride;
		std::memcpy(&out.pos, a_dyn ? a_dyn + static_cast<std::size_t>(k) * 16 : v, sizeof(float) * 3);
		std::uint16_t hw[4];
		std::memcpy(hw, v + L.skinOff, sizeof(hw));
		const std::uint8_t* bi = v + L.skinOff + 8;
		bool any = false;
		for (int j = 0; j < 4; ++j) {
			out.bone[j] = -1;
			out.w[j] = 0.0f;
			if (j >= a_bpv) {
				continue;
			}
			const float w = HalfToFloat(hw[j]);
			if (!std::isfinite(w) || w <= 0.0f || w > 1.01f || bi[j] >= a_bones) {
				continue;
			}
			out.bone[j] = bi[j];
			out.w[j] = w;
			any = true;
		}
		return any && std::isfinite(out.pos.x) && std::isfinite(out.pos.y) && std::isfinite(out.pos.z);
	}

	// ---- freeze (Settle 2.0) -------------------------------------------------------------------------------------
	// FSMP builds a <generic-constraint> with frameInA = identity as frameA = I, frameB = B0^-1 * A0 (bone transforms
	// in the reference pose; hdtSkyrimSystem.cpp calcFrame, hdtGeneric6DofConstraint.cpp), and Bullet's
	// btGeneric6DofSpring2Constraint (RO_XYZ) measures
	//   linear  = TA.basis^-1 * (TB.origin - TA.origin)       TA = A * frameA, TB = B * frameB
	//   angular = matrixToEulerXYZ(TA.basis^-1 * TB.basis)
	// To lock a cloth bone where it has settled, both limits are set (lower = upper) to those values computed from the
	// live transforms As / Bs.
	struct Xf
	{
		float m[3][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };  // row-major, p' = m * p + t
		F3    t;
	};
	inline F3 Apply(const Xf& a, const F3& p)
	{
		return { a.m[0][0] * p.x + a.m[0][1] * p.y + a.m[0][2] * p.z + a.t.x, a.m[1][0] * p.x + a.m[1][1] * p.y + a.m[1][2] * p.z + a.t.y,
			a.m[2][0] * p.x + a.m[2][1] * p.y + a.m[2][2] * p.z + a.t.z };
	}
	inline Xf Mul(const Xf& a, const Xf& b)
	{
		Xf r;
		for (int i = 0; i < 3; ++i) {
			for (int j = 0; j < 3; ++j) {
				r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
			}
		}
		Xf a0 = a;
		a0.t = {};
		r.t = Apply(a0, b.t) + a.t;
		return r;
	}
	inline Xf Inv(const Xf& a)  // rigid (rotation + translation)
	{
		Xf r;
		for (int i = 0; i < 3; ++i) {
			for (int j = 0; j < 3; ++j) {
				r.m[i][j] = a.m[j][i];
			}
		}
		Xf r0 = r;
		r.t = Apply(r0, a.t) * -1.0f;
		return r;
	}
	inline void FreezeLimits(const Xf& A0, const Xf& B0, const Xf& As, const Xf& Bs, F3& a_lin, F3& a_ang)
	{
		const Xf frameB = Mul(Inv(B0), A0);
		const Xf TA = As;
		const Xf TB = Mul(Bs, frameB);
		Xf TAr = TA;
		TAr.t = {};
		const Xf invA = Inv(TAr);
		a_lin = Apply(invA, TB.t - TA.t);
		Xf TBr = TB;
		TBr.t = {};
		const Xf rel = Mul(invA, TBr);
		// btGeneric6DofSpring2Constraint::matrixToEulerXYZ; btGetMatrixElem(m, i) = m[i % 3][i / 3]
		const float fi = rel.m[2][0];
		if (fi < 1.0f) {
			if (fi > -1.0f) {
				a_ang = { std::atan2(-rel.m[2][1], rel.m[2][2]), std::asin(fi), std::atan2(-rel.m[1][0], rel.m[0][0]) };
			} else {
				a_ang = { -std::atan2(rel.m[0][1], rel.m[1][1]), -1.57079633f, 0.0f };
			}
		} else {
			a_ang = { std::atan2(rel.m[0][1], rel.m[1][1]), 1.57079633f, 0.0f };
		}
	}

	// ---- leg collider (Settle 2.0, long skirts) ----------------------------------------------------------------
	// A closed tube around one leg segment at the measured skin radius + clearance, as a triangle soup (world, the
	// reference pose) whose triangles face outward: FSMP's per-triangle collision pushes a cloth vertex out along
	// the triangle normal (cross(p1 - p0, p2 - p0)) while it is at most `penetration` behind it.
	// a_openBack: leave out the triangles that face backwards (thighs: the underside rests on the seat when seated,
	// so an outward-facing underside would push cloth down into the seat while the seat pushes it up)
	inline std::vector<F3> Tube(const Surface& s, int a_side, int a_seg, float a_clearance, float t0, float t1, int a_rings = 6, int a_sides = 12,
		bool a_openBack = false)
	{
		std::vector<F3> out;
		const auto&     g = s.seg[a_side][a_seg];
		if (!g.ok || a_rings < 2 || a_sides < 3) {
			return out;
		}
		const F3 ax = g.b - g.a;
		std::vector<std::vector<F3>> ring(a_rings, std::vector<F3>(a_sides));
		std::vector<F3>              centre(a_rings);
		for (int i = 0; i < a_rings; ++i) {
			const float t = t0 + (t1 - t0) * i / (a_rings - 1);
			centre[i] = g.a + ax * t;
			float sum = 0;
			int   n = 0;
			std::vector<float> r(a_sides, -1.0f);
			for (int j = 0; j < a_sides; ++j) {
				const float ang = -3.14159265f + 2.0f * 3.14159265f * (j + 0.5f) / a_sides;
				r[j] = s.Radius(a_side, a_seg, t, ang);
				if (r[j] > 0) {
					sum += r[j];
					++n;
				}
			}
			const float fill = n ? sum / n : 0.0f;
			for (int j = 0; j < a_sides; ++j) {
				const float ang = -3.14159265f + 2.0f * 3.14159265f * (j + 0.5f) / a_sides;
				const float rad = (r[j] > 0 ? r[j] : fill) + a_clearance;
				ring[i][j] = centre[i] + (g.u * std::cos(ang) + g.v * std::sin(ang)) * rad;
			}
			if (!n) {
				return {};  // no skin measured around this part of the leg
			}
		}
		auto tri = [&](const F3& p0, const F3& p1, const F3& p2, const F3& c) {
			const F3 n = Cross(p1 - p0, p2 - p0);
			const F3 mid = (p0 + p1 + p2) * (1.0f / 3.0f);
			if (a_openBack && Dot(Norm(mid - c), g.u) < -0.5f) {
				return;
			}
			if (Dot(n, mid - c) >= 0) {
				out.insert(out.end(), { p0, p1, p2 });
			} else {
				out.insert(out.end(), { p0, p2, p1 });
			}
		};
		for (int i = 0; i + 1 < a_rings; ++i) {
			const F3 c = (centre[i] + centre[i + 1]) * 0.5f;
			for (int j = 0; j < a_sides; ++j) {
				const int k = (j + 1) % a_sides;
				tri(ring[i][j], ring[i + 1][j], ring[i + 1][k], c);
				tri(ring[i][j], ring[i + 1][k], ring[i][k], c);
			}
		}
		return out;
	}
}
