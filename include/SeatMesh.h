#pragma once

// Furniture collision triangles -> the seat surface cloth rests on. Plain math only (no game types), so the same code
// runs in Settle and in the offline tests (tests/).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace settle::seat
{
	struct P3
	{
		float x = 0, y = 0, z = 0;
	};
	struct Triangle
	{
		P3 a, b, c;  // world space, game units
	};

	struct Options
	{
		bool  upFacingOnly = true;
		float upFacingMinZ = 0.5f;
		float seatAbove = 3.0f;  // < 0 = keep surfaces above the seat
		bool  hasRoot = false;   // the sitting actor's NPC Root is known
		P3    root;
	};

	struct Mesh
	{
		std::vector<float>         pos;
		std::vector<std::uint32_t> idx;
		std::uint32_t              dropped = 0;
		std::uint32_t              aboveSeat = 0;    // up-facing triangles dropped because they lie above the seat
		float                      seatTop = 0.0f;   // world z of the detected seat surface
		bool                       byActor = false;  // the seat was found by where the actor sits, not by size alone
	};

	// Every sit animation puts the pelvis at the same height over the actor's root, so the seat's top is always in this
	// range above it (a normal chair: about 34), whatever the furniture stands on.
	inline constexpr float kSeatLow = 12.0f, kSeatHigh = 50.0f;
	inline constexpr float kSeatNear = 40.0f;  // and within this distance of the root, seen from above

	// Horizontal distance from p to the triangle's bounding rectangle (0 = above or below it).
	inline float FlatDistance(const P3& p, const P3& a, const P3& b, const P3& c)
	{
		const float dx = std::max({ std::min({ a.x, b.x, c.x }) - p.x, p.x - std::max({ a.x, b.x, c.x }), 0.0f });
		const float dy = std::max({ std::min({ a.y, b.y, c.y }) - p.y, p.y - std::max({ a.y, b.y, c.y }), 0.0f });
		return std::sqrt(dx * dx + dy * dy);
	}

	// Keeps the a_max triangles nearest to a_to (seen from above); a_soup holds 3 points per triangle, any type with
	// x/y/z. Returns how many triangles were left out.
	template <class Point>
	std::uint32_t KeepNearest(std::vector<Point>& a_soup, std::uint32_t a_max, const P3& a_to)
	{
		const auto n = static_cast<std::uint32_t>(a_soup.size() / 3);
		if (n <= a_max) {
			return 0;
		}
		std::vector<std::pair<float, std::uint32_t>> order;
		order.reserve(n);
		auto p3 = [](const Point& p) { return P3{ p.x, p.y, p.z }; };
		for (std::uint32_t i = 0; i < n; ++i) {
			order.emplace_back(FlatDistance(a_to, p3(a_soup[i * 3]), p3(a_soup[i * 3 + 1]), p3(a_soup[i * 3 + 2])), i);
		}
		std::stable_sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
		std::vector<Point> kept;
		kept.reserve(a_max * 3);
		for (std::uint32_t i = 0; i < a_max; ++i) {
			for (int k = 0; k < 3; ++k) {
				kept.push_back(a_soup[order[i].second * 3 + k]);
			}
		}
		a_soup = std::move(kept);
		return n - a_max;
	}

	inline Mesh Build(const std::vector<Triangle>& a_tris, const Options& o)
	{
		Mesh m;
		struct Tri
		{
			P3    A, B, C;
			bool  up;  // the original winding faced up (a real top surface)
			float area, zMin, zMax, zMid;
		};
		std::vector<Tri> tris;
		tris.reserve(a_tris.size());
		for (const auto& t : a_tris) {
			P3       A = t.a, B = t.b, C = t.c;
			const P3 e1{ B.x - A.x, B.y - A.y, B.z - A.z }, e2{ C.x - A.x, C.y - A.y, C.z - A.z };
			const P3 n{ e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x };
			const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
			if (!(len >= 1e-4f) || !std::isfinite(len)) {
				++m.dropped;
				continue;
			}
			const bool up = n.z > 0;
			if (o.upFacingOnly) {
				// orientation-independent: keep near-horizontal triangles, wound so the normal points up
				if (std::fabs(n.z) / len < o.upFacingMinZ) {
					++m.dropped;
					continue;
				}
				if (!up) {
					std::swap(B, C);
				}
			}
			tris.push_back({ A, B, C, up, 0.5f * len, std::min({ A.z, B.z, C.z }), std::max({ A.z, B.z, C.z }), (A.z + B.z + C.z) / 3.0f });
		}

		// Seat detection (up-facing mode). Surfaces entirely above the seat (armrests, backrest tops) would push the
		// cloth beside the thighs up over them, so they are dropped. Lower surfaces (stretchers, floor plates) are kept:
		// cloth never reaches them from above.
		// The seat is the largest horizontal level at sitting height under the actor. By size alone a throne's base or a
		// table top that is part of the furniture could win, and the real seat was dropped or the table was kept.
		if (o.upFacingOnly && o.seatAbove >= 0.0f) {
			std::vector<const Tri*> ups;
			for (const auto& t : tris) {
				if (t.up) {
					ups.push_back(&t);
				}
			}
			std::sort(ups.begin(), ups.end(), [](const Tri* x, const Tri* y) { return x->zMid < y->zMid; });
			struct Level
			{
				float area = 0.0f, top = -1e30f, dist = 1e30f;
			};
			std::vector<Level> levels;
			float              prevZ = -1e30f;
			for (const auto* t : ups) {
				if (levels.empty() || t->zMid - prevZ > 3.0f) {
					levels.emplace_back();
				}
				prevZ = t->zMid;
				auto& l = levels.back();
				l.area += t->area;
				l.top = std::max(l.top, t->zMax);
				l.dist = std::min(l.dist, FlatDistance(o.root, t->A, t->B, t->C));
			}
			const Level* best = nullptr;
			if (o.hasRoot) {
				for (const auto& l : levels) {
					const float h = l.top - o.root.z;
					if (h >= kSeatLow && h <= kSeatHigh && l.dist <= kSeatNear && (!best || l.area > best->area)) {
						best = &l;
					}
				}
				m.byActor = best != nullptr;
			}
			if (!best) {
				for (const auto& l : levels) {
					if (!best || l.area > best->area) {
						best = &l;
					}
				}
			}
			if (best) {
				m.seatTop = best->top;
				std::erase_if(tris, [&](const Tri& t) {
					const bool above = t.zMin > m.seatTop + o.seatAbove;
					m.aboveSeat += above ? 1 : 0;
					return above;
				});
			}
		}

		std::unordered_map<std::uint64_t, std::uint32_t> weld;
		auto vert = [&](const P3& p) -> std::uint32_t {
			const auto q = [](float f) { return static_cast<std::uint64_t>(std::llround(f * 20.0f) & 0x1FFFFF); };
			const std::uint64_t key = q(p.x) | (q(p.y) << 21) | (q(p.z) << 42);
			auto [it, fresh] = weld.try_emplace(key, static_cast<std::uint32_t>(m.pos.size() / 3));
			if (fresh) {
				m.pos.insert(m.pos.end(), { p.x, p.y, p.z });
			}
			return it->second;
		};
		for (const auto& t : tris) {
			const auto ia = vert(t.A), ib = vert(t.B), ic = vert(t.C);
			if (ia == ib || ib == ic || ia == ic) {
				++m.dropped;
				continue;
			}
			m.idx.insert(m.idx.end(), { ia, ib, ic });
		}
		return m;
	}
}
