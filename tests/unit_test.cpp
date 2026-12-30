// SmpXml and SeatMesh on their own, plus random damage to physics files.
#include "SmpXml.h"
#include "SeatMesh.h"
#include "Game.h"
using namespace game;
using namespace settle;
static std::vector<seat::Triangle> Tris(const std::vector<Tri3>& t) { std::vector<seat::Triangle> o; auto c = [](RE::NiPoint3 p) { return seat::P3{ p.x, p.y, p.z }; }; for (auto& x : t) o.push_back({ c(x[0]), c(x[1]), c(x[2]) }); return o; }
int main()
{
	std::cout << "numbers\n";
	Check(smp::ReadFloat("0,5") == 0.5f && smp::ReadFloat(" +1.25 ") == 1.25f && !smp::ReadFloat("abc") && !smp::ReadFloat("") && smp::ReadFloat("-3") == -3.f, "decimal comma, plus sign, junk");
	std::cout << "reading\n";
	auto m = smp::Parse("<!-- x --><system><bone-default><mass>0,5</mass></bone-default><bone name='A'/><per-triangle-shape name='B'><!-- <margin>9</margin> --><margin>0.2</margin><tag> GROUND </tag></per-triangle-shape><per-vertex-shape name=\"C\"><can-collide-with-tag>settle_seat</can-collide-with-tag></per-vertex-shape></system>");
	Check(m.ok && m.Dynamic("A") && m.boneMass["A"] == .5f, "mass with a decimal comma");
	Check(m.shapes.size() == 2 && m.shapes[0].Ground() && m.shapes[0].margin == .2f && m.shapes[1].whitelist && m.shapes[1].seatTag, "shapes");
	Check(!smp::Parse("<system><bone name=\"A\">").ok && !smp::Parse("").ok && !smp::Parse("<html></html>").ok, "cut off, empty, something else");
	std::cout << "writing\n";
	smp::Edit e; e.seat = true; e.seatId = 1; e.bodyMargin = 1; e.bodyShapes = { "B" };
	int bodies = 0; auto t = smp::Compose("<system><per-triangle-shape name=\"B\"><!-- <margin>9</margin> --><margin>0.2</margin></per-triangle-shape></system>", smp::Parse("<system><per-triangle-shape name=\"B\"><!-- <margin>9</margin> --><margin>0.2</margin></per-triangle-shape></system>"), e, nullptr, nullptr, &bodies);
	Check(bodies == 1 && t.find("<margin>9</margin> --><margin>1.00</margin>") != std::string::npos, "the real margin is changed, not the one in a comment");
	auto e2 = e; e2.seatId = 2; const std::string src = Xml({ "Dress" });
	Check(smp::Compose(src, smp::Parse(src), e) != smp::Compose(src, smp::Parse(src), e2), "another chair is another file");
	std::cout << "damaged files\n";
	std::mt19937 g(3); int kept = 0; std::string base = Xml({ "Dress", "Body" }) + "";
	std::filesystem::create_directories("fuzz");
	const char* bits[] = { "<", ">", "\"", "'", "/", "<!--", "-->", "</system>", "<margin>", "=", "\0x", "<bone name=\"", "&amp;", "<per-vertex-shape name=\"Q\"/>", "</tag>" };
	for (int i = 0; i < 60000; ++i) {
		auto x = base;
		for (int k = 1 + g() % 6; k--;) { const auto p = g() % x.size(); switch (g() % 3) { case 0: x.erase(p, g() % 40); break; case 1: x.insert(p, bits[g() % std::size(bits)]); break; case 2: x[p] = (char)(g() % 256); } if (x.empty()) x = " "; }
		auto pm = smp::Parse(x); smp::Edit ed = e; ed.groundOff = g() % 2; ed.legShapes = { "SettleLegL" }; ed.declareBones = { "L" }; ed.ties.resize(1); ed.ties[0].boneA = "Skirt1"; ed.ties[0].boneB = "L";
		auto y = smp::Compose(x, pm, ed);
		if (pm.ok) { ++kept; auto again = smp::Parse(y); if (!again.ok) { Check(false, "copy of a readable file is readable"); break; } if (i % 200 == 0) { std::ofstream(std::format("fuzz/{}.in", i), std::ios::binary) << x; std::ofstream(std::format("fuzz/{}.out", i), std::ios::binary) << y; } }
	}
	Check(true, std::format("60000 damaged files: no crash, {} still readable and their copies too", kept));

	std::cout << "finding the seat\n";
	auto top = [](const std::vector<Tri3>& t, RE::NiPoint3 root, bool known = true) { seat::Options o; o.hasRoot = known; o.root = { root.x, root.y, root.z }; return seat::Build(Tris(t), o); };
	auto chair = [] { std::vector<Tri3> t; Box(t, {}, 20, 20, 30, 34); Box(t, { 0, -22, 0 }, 20, 2, 34, 80); Box(t, { 24, 0, 0 }, 3, 20, 50, 53); return t; };
	Check(top(chair(), {}).seatTop == 34 && top(chair(), {}).aboveSeat > 0, "chair with armrests");
	auto throne = chair(); Box(throne, {}, 60, 60, -10, 1);
	Check(top(throne, {}).seatTop == 34, "throne on a big base"); std::cout << "        by size alone (2.0.1's rule): " << top(throne, {}, false).seatTop << "\n";
	std::vector<Tri3> booth; Box(booth, {}, 60, 15, 28, 32); Box(booth, { 0, 60, 0 }, 80, 30, 55, 58);
	Check(top(booth, {}).seatTop == 32, "bench and table in one piece"); std::cout << "        by size alone (2.0.1's rule): " << top(booth, {}, false).seatTop << "\n";
	std::vector<Tri3> raised; Box(raised, { 0, 0, 0 }, 20, 20, 90, 94);
	Check(top(raised, { 0, 0, 60 }).seatTop == 94, "chair on a platform: height counted from the actor");
	std::vector<Tri3> odd; Box(odd, { 0, 0, 0 }, 20, 20, 60, 70); Check(!top(odd, {}).byActor && top(odd, {}).seatTop == 70, "nothing at sitting height: old rule");
	{ std::vector<seat::Triangle> bad{ { { NAN, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } } }; seat::Options o; Check(seat::Build(bad, o).idx.empty(), "broken triangles are dropped"); }
	std::cout << passed << " passed, " << failed << " failed\n";
	return failed != 0;
}
