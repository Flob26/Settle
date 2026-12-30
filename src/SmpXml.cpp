#include "SmpXml.h"

#include <charconv>

namespace settle::smp
{
	namespace
	{
		struct Token
		{
			enum class Type
			{
				kStart,
				kEnd,
				kText
			};
			Type                                         type = Type::kText;
			std::string                                  name;
			std::vector<std::pair<std::string, std::string>> attrs;
			bool                                         selfClose = false;
			std::size_t                                  begin = 0;
			std::size_t                                  end = 0;
			std::string                                  text;

			std::string Attr(const char* a_key, const char* a_default = "") const
			{
				for (const auto& [k, v] : attrs) {
					if (k == a_key) {
						return v;
					}
				}
				return a_default;
			}
		};

		std::string Decode(std::string s)
		{
			static const std::pair<const char*, const char*> kEnt[] = { { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" }, { "&amp;", "&" } };
			for (const auto& [from, to] : kEnt) {
				for (std::size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += std::strlen(to)) {
					s.replace(p, std::strlen(from), to);
				}
			}
			return s;
		}

		std::string Trim(std::string s)
		{
			const auto b = s.find_first_not_of(" \t\r\n");
			if (b == std::string::npos) {
				return {};
			}
			const auto e = s.find_last_not_of(" \t\r\n");
			return s.substr(b, e - b + 1);
		}

		bool IsNameChar(char c)
		{
			return !std::isspace(static_cast<unsigned char>(c)) && c != '>' && c != '/' && c != '=';
		}

		// Next token from a_pos. Comments, <? ?> and <! > are skipped.
		bool Next(const std::string& x, std::size_t& a_pos, Token& t)
		{
			while (a_pos < x.size()) {
				const auto lt = x.find('<', a_pos);
				if (lt != a_pos) {
					t = Token{};
					t.type = Token::Type::kText;
					t.begin = a_pos;
					t.end = lt == std::string::npos ? x.size() : lt;
					t.text = x.substr(a_pos, t.end - a_pos);
					a_pos = t.end;
					return true;
				}
				if (x.compare(lt, 4, "<!--") == 0) {
					const auto e = x.find("-->", lt + 4);
					a_pos = e == std::string::npos ? x.size() : e + 3;
					continue;
				}
				if (x.compare(lt, 2, "<?") == 0 || x.compare(lt, 2, "<!") == 0) {
					const auto e = x.find('>', lt);
					a_pos = e == std::string::npos ? x.size() : e + 1;
					continue;
				}
				t = Token{};
				t.begin = lt;
				std::size_t p = lt + 1;
				if (p < x.size() && x[p] == '/') {
					t.type = Token::Type::kEnd;
					++p;
				} else {
					t.type = Token::Type::kStart;
				}
				const auto n0 = p;
				while (p < x.size() && IsNameChar(x[p])) {
					++p;
				}
				t.name = x.substr(n0, p - n0);
				// attributes
				while (p < x.size() && x[p] != '>') {
					if (x[p] == '/') {
						t.selfClose = true;
						++p;
						continue;
					}
					if (std::isspace(static_cast<unsigned char>(x[p]))) {
						++p;
						continue;
					}
					const auto k0 = p;
					while (p < x.size() && IsNameChar(x[p])) {
						++p;
					}
					auto key = x.substr(k0, p - k0);
					while (p < x.size() && std::isspace(static_cast<unsigned char>(x[p]))) {
						++p;
					}
					if (p < x.size() && x[p] == '=') {
						++p;
						while (p < x.size() && std::isspace(static_cast<unsigned char>(x[p]))) {
							++p;
						}
						if (p < x.size() && (x[p] == '"' || x[p] == '\'')) {
							const char q = x[p++];
							const auto v0 = p;
							const auto ve = x.find(q, p);
							p = ve == std::string::npos ? x.size() : ve;
							t.attrs.emplace_back(std::move(key), Decode(x.substr(v0, p - v0)));
							if (p < x.size()) {
								++p;
							}
						}
					} else if (key.empty()) {
						++p;  // stray character
					}
				}
				t.end = p < x.size() ? p + 1 : x.size();
				a_pos = t.end;
				return true;
			}
			return false;
		}

		float ToFloat(const std::string& s, float a_default)
		{
			return ReadFloat(s).value_or(a_default);
		}

		std::string Esc(const std::string& s)
		{
			std::string o;
			for (char c : s) {
				switch (c) {
				case '&':
					o += "&amp;";
					break;
				case '"':
					o += "&quot;";
					break;
				case '<':
					o += "&lt;";
					break;
				case '>':
					o += "&gt;";
					break;
				default:
					o += c;
				}
			}
			return o;
		}

		std::string V3(const char* a_tag, float x, float y, float z)
		{
			return std::format("\t\t<{} x=\"{:.5f}\" y=\"{:.5f}\" z=\"{:.5f}\"/>\r\n", a_tag, x, y, z);
		}
	}

	std::optional<float> ReadFloat(std::string_view a_text)
	{
		std::string s = Trim(std::string(a_text));
		if (const auto comma = s.find(','); comma != std::string::npos) {
			s[comma] = '.';
		}
		const char* b = s.data();
		const char* e = b + s.size();
		if (b != e && *b == '+') {
			++b;
		}
		float v = 0.0f;
		const auto [ptr, ec] = std::from_chars(b, e, v);
		if (ec != std::errc() || ptr != e || !std::isfinite(v)) {
			return std::nullopt;
		}
		return v;
	}

	bool Shape::Ground() const
	{
		auto lower = [](std::string s) {
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		};
		return std::ranges::any_of(tags, [&](const std::string& t) { return lower(t) == "ground"; }) || lower(name).find("virtualground") != std::string::npos;
	}

	Model Parse(const std::string& x)
	{
		Model m;
		std::unordered_map<std::string, float> templates{ { "", 0.0f } };
		auto tmpl = [&](const std::string& k) {
			auto it = templates.find(k);
			return it != templates.end() ? it->second : templates[""];
		};

		std::vector<std::string> path;
		struct Pending
		{
			bool        active = false;
			std::string name;
			float       mass = 0.0f;
		} boneDefault, bone;
		float*      massTarget = nullptr;
		std::string massText;
		enum class Reading
		{
			kNothing,
			kTag,
			kWhitelist,
			kMargin
		} reading = Reading::kNothing;  // the text of one of a shape's own elements
		std::string shapeText;
		std::size_t textBegin = 0;
		int         shapeIdx = -1;

		std::size_t pos = 0;
		Token       t;
		while (Next(x, pos, t)) {
			if (t.type == Token::Type::kText) {
				if (massTarget) {
					massText += t.text;
				}
				if (reading != Reading::kNothing) {
					shapeText += t.text;
				}
				continue;
			}
			if (t.type == Token::Type::kStart) {
				const auto depth = path.size();
				if (depth == 0 && t.name == "system") {
					m.ok = true;
					m.systemOpenEnd = t.end;
				} else if (depth == 1 && t.name == "bone-default") {
					boneDefault = { true, t.Attr("name"), tmpl(t.Attr("extends")) };
					if (t.selfClose) {
						templates[boneDefault.name] = boneDefault.mass;
						boneDefault.active = false;
					}
				} else if (depth == 1 && t.name == "bone") {
					bone = { true, t.Attr("name"), tmpl(t.Attr("template")) };
					if (t.selfClose) {
						m.boneMass.try_emplace(bone.name, bone.mass);
						bone.active = false;
					}
				} else if (depth == 2 && t.name == "mass" && (bone.active || boneDefault.active) && !t.selfClose) {
					massTarget = bone.active ? &bone.mass : &boneDefault.mass;
					massText.clear();
				} else if (t.name == "generic-constraint" || t.name == "stiffspring-constraint" || t.name == "conetwist-constraint") {
					const auto a = t.Attr("bodyA"), b = t.Attr("bodyB");
					if (!a.empty() && !b.empty()) {
						m.edges.emplace_back(a, b);
						for (const auto& n : { a, b }) {
							if (!m.boneMass.contains(n) && !m.implicitMass.contains(n)) {
								m.implicitMass.emplace(n, templates[""]);
							}
						}
					}
				} else if (depth == 1 && (t.name == "per-vertex-shape" || t.name == "per-triangle-shape")) {
					if (m.shapes.empty()) {
						m.skinDefaultMass = templates[""];
					}
					Shape s;
					s.kind = t.name;
					s.name = t.Attr("name");
					s.begin = t.begin;
					if (t.selfClose) {
						s.closeBegin = t.begin;
						s.end = t.end;
						m.shapes.push_back(std::move(s));
					} else {
						m.shapes.push_back(std::move(s));
						shapeIdx = static_cast<int>(m.shapes.size()) - 1;
					}
				} else if (t.name == "pattern" || t.name == "pattern-default") {
					m.patterns = true;
				} else if (depth == 2 && shapeIdx >= 0) {
					if (t.name == "can-collide-with-tag") {
						m.shapes[shapeIdx].whitelist = true;
					}
					if (!t.selfClose) {
						reading = t.name == "tag" ? Reading::kTag : t.name == "can-collide-with-tag" ? Reading::kWhitelist : t.name == "margin" ? Reading::kMargin : Reading::kNothing;
						shapeText.clear();
						textBegin = t.end;
					}
				}
				if (!t.selfClose) {
					path.push_back(t.name);
				}
				continue;
			}
			// end tag
			if (!path.empty()) {
				path.pop_back();
			}
			if (t.name == "mass" && massTarget) {
				*massTarget = ToFloat(massText, *massTarget);
				massTarget = nullptr;
			} else if (reading != Reading::kNothing && path.size() == 2) {
				if (shapeIdx >= 0) {
					auto&      s = m.shapes[shapeIdx];
					const auto text = Trim(shapeText);
					if (reading == Reading::kTag) {
						s.tags.push_back(text);
					} else if (reading == Reading::kWhitelist) {
						s.seatTag |= text == kSeatTag;
						s.legTag |= text == kLegTag;
					} else if (const auto v = ReadFloat(text)) {
						s.hasMargin = true;
						s.margin = *v;
						s.marginBegin = textBegin;
						s.marginEnd = t.begin;
					}
				}
				reading = Reading::kNothing;
			} else if (t.name == "bone-default" && boneDefault.active && path.size() == 1) {
				templates[boneDefault.name] = boneDefault.mass;
				boneDefault.active = false;
			} else if (t.name == "bone" && bone.active && path.size() == 1) {
				m.boneMass.try_emplace(bone.name, bone.mass);
				bone.active = false;
			} else if ((t.name == "per-vertex-shape" || t.name == "per-triangle-shape") && shapeIdx >= 0 && path.size() == 1) {
				m.shapes[shapeIdx].closeBegin = t.begin;
				m.shapes[shapeIdx].end = t.end;
				shapeIdx = -1;
			} else if (t.name == "system" && path.empty()) {
				m.systemClose = t.begin;
			}
		}
		if (m.systemClose == 0) {
			m.ok = false;
		}
		return m;
	}

	std::string Compose(const std::string& a_xml, const Model& m, const Edit& e, int* a_whitelists, int* a_grounds, int* a_bodies)
	{
		if (!m.ok) {
			return {};
		}
		struct Change
		{
			std::size_t pos;
			std::size_t del;
			std::string ins;
		};
		std::vector<Change> changes;
		int                 whitelists = 0, grounds = 0, bodies = 0;

		for (const auto& s : m.shapes) {
			if (e.groundOff && s.Ground()) {
				changes.push_back({ s.begin, s.end - s.begin, std::string("<!-- Settle: ground shape left out while riding -->") });
				++grounds;
				continue;
			}
			// body collider: its <margin> (the contact distance cloth keeps from it) raised to e.bodyMargin; an absent
			// <margin> (the file's default applies, which may be larger) is left alone
			if (e.bodyMargin > 0.0f && s.end > s.closeBegin && std::ranges::find(e.bodyShapes, s.name) != e.bodyShapes.end()) {
				if (s.hasMargin && s.margin >= 0.0f && s.margin < e.bodyMargin) {
					changes.push_back({ s.marginBegin, s.marginEnd - s.marginBegin, std::format("{:.2f}", e.bodyMargin) });
					++bodies;
				}
			}
			if ((e.seat || !e.legShapes.empty()) && s.whitelist && s.end > s.closeBegin) {
				std::string add;
				if (e.seat && !s.seatTag) {
					add += std::format("<can-collide-with-tag>{}</can-collide-with-tag>", kSeatTag);
				}
				if (!e.legShapes.empty() && !s.legTag) {
					add += std::format("<can-collide-with-tag>{}</can-collide-with-tag>", kLegTag);
				}
				if (!add.empty()) {
					changes.push_back({ s.closeBegin, 0, add });
					++whitelists;
				}
			}
		}

		if (!e.declareBones.empty()) {
			std::string decl = "\r\n\t<!-- Settle: leg bones the hug ties use (kinematic, declared first so FSMP reads their transform) -->";
			for (const auto& b : e.declareBones) {
				decl += std::format("\r\n\t<bone name=\"{}\"/>", Esc(b));
			}
			changes.push_back({ m.systemOpenEnd, 0, decl + "\r\n" });
		}

		std::string tail;
		if (e.seat) {
			tail += std::format(
				"\r\n\t<!-- Settle: seat collision (the SettleSeat mesh is added by Settle at runtime; seat {:016X}) -->\r\n"
				"\t<per-triangle-shape name=\"{}\">\r\n"
				"\t\t<margin>{:.2f}</margin>\r\n"
				"\t\t<penetration>{:.2f}</penetration>\r\n"
				"\t\t<shared>private</shared>\r\n"
				"\t\t<tag>{}</tag>\r\n"
				"\t\t<no-collide-with-tag>{}</no-collide-with-tag>\r\n"
				"\t</per-triangle-shape>\r\n",
				e.seatId, kSeatShape, e.seatMargin, e.seatPenetration, kSeatTag, kSeatTag);
		}
		for (const auto& leg : e.legShapes) {
			tail += std::format(
				"\r\n\t<!-- Settle: leg collider (the {} mesh is added by Settle at runtime) -->\r\n"
				"\t<per-triangle-shape name=\"{}\">\r\n"
				"\t\t<margin>{:.2f}</margin>\r\n"
				"\t\t<penetration>{:.2f}</penetration>\r\n"
				"\t\t<shared>private</shared>\r\n"
				"\t\t<tag>{}</tag>\r\n"
				"\t\t<no-collide-with-tag>{}</no-collide-with-tag>\r\n"
				"\t\t<no-collide-with-tag>{}</no-collide-with-tag>\r\n"
				"\t</per-triangle-shape>\r\n",
				Esc(leg), Esc(leg), e.legMargin, e.legPenetration, kLegTag, kLegTag, kSeatTag);
		}
		if (!e.ties.empty()) {
			tail += std::format("\r\n\t<!-- Settle: {} leg-hug ties (cloth bone -> thigh/calf; frame measured by FSMP in the reference pose) -->\r\n", e.ties.size());
			for (const auto& t : e.ties) {
				const auto& q = t.equilibrium;
				tail += std::format("\t<generic-constraint bodyA=\"{}\" bodyB=\"{}\">\r\n", Esc(t.boneA), Esc(t.boneB));
				tail += "\t\t<frameInA><basis x=\"0\" y=\"0\" z=\"0\" w=\"1\"/><origin x=\"0\" y=\"0\" z=\"0\"/></frameInA>\r\n";
				tail += "\t\t<useLinearReferenceFrameA>false</useLinearReferenceFrameA>\r\n";
				tail += V3("linearLowerLimit", q.x - t.linearLimit, q.y - t.linearLimit, q.z - t.linearLimit);
				tail += V3("linearUpperLimit", q.x + t.linearLimit, q.y + t.linearLimit, q.z + t.linearLimit);
				const auto& w = t.angularEquilibrium;
				tail += V3("angularLowerLimit", w.x - t.angularLimit, w.y - t.angularLimit, w.z - t.angularLimit);
				tail += V3("angularUpperLimit", w.x + t.angularLimit, w.y + t.angularLimit, w.z + t.angularLimit);
				tail += V3("linearStiffness", t.linearStiffness, t.linearStiffness, t.linearStiffness);
				tail += V3("angularStiffness", t.angularStiffness, t.angularStiffness, t.angularStiffness);
				tail += V3("linearDamping", t.damping, t.damping, t.damping);
				tail += V3("angularDamping", t.damping, t.damping, t.damping);
				tail += V3("linearEquilibrium", q.x, q.y, q.z);
				tail += V3("angularEquilibrium", w.x, w.y, w.z);
				tail += V3("linearBounce", 0, 0, 0);
				tail += V3("angularBounce", 0, 0, 0);
				// the rest as FSMP's own defaults, so an outfit's <generic-constraint-default> cannot leak in
				tail += "\t\t<enableLinearSprings>true</enableLinearSprings><enableAngularSprings>true</enableAngularSprings>\r\n";
				tail += "\t\t<linearStiffnessLimited>true</linearStiffnessLimited><angularStiffnessLimited>true</angularStiffnessLimited><springDampingLimited>true</springDampingLimited>\r\n";
				tail += "\t\t<linearMotors>false</linearMotors><angularMotors>false</angularMotors><linearServoMotors>false</linearServoMotors><angularServoMotors>false</angularServoMotors>\r\n";
				tail += V3("linearNonHookeanDamping", 0, 0, 0);
				tail += V3("angularNonHookeanDamping", 0, 0, 0);
				tail += V3("linearNonHookeanStiffness", 0, 0, 0);
				tail += V3("angularNonHookeanStiffness", 0, 0, 0);
				tail += V3("linearTargetVelocity", 0, 0, 0);
				tail += V3("angularTargetVelocity", 0, 0, 0);
				tail += V3("linearMaxMotorForce", 0, 0, 0);
				tail += V3("angularMaxMotorForce", 0, 0, 0);
				tail += "\t\t<stopERP>0.2</stopERP><stopCFM>0</stopCFM><motorERP>0.9</motorERP><motorCFM>0</motorCFM>\r\n";
				tail += "\t</generic-constraint>\r\n";
			}
		}
		if (!tail.empty()) {
			changes.push_back({ m.systemClose, 0, tail });
		}

		std::ranges::sort(changes, [](const Change& a, const Change& b) { return a.pos > b.pos; });
		std::string out = a_xml;
		for (const auto& c : changes) {
			out.replace(c.pos, c.del, c.ins);
		}
		if (a_whitelists) {
			*a_whitelists = whitelists;
		}
		if (a_grounds) {
			*a_grounds = grounds;
		}
		if (a_bodies) {
			*a_bodies = bodies;
		}
		return out;
	}
}
