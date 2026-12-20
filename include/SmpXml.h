#pragma once

// Settle 2.0: just enough of FSMP's physics XML to read an outfit's bones and constraints, and to write the copies
// Settle swaps in (seat shape, leg-hug ties, no ground planes while riding). No dependency on FSMP.

namespace settle::smp
{
	struct Shape
	{
		std::string              kind;        // "per-vertex-shape" or "per-triangle-shape"
		std::string              name;
		std::vector<std::string> tags;
		bool                     whitelist = false;   // has <can-collide-with-tag>
		std::size_t              begin = 0;           // '<' of the opening tag
		std::size_t              closeBegin = 0;      // '<' of the closing tag (== end for <.../>)
		std::size_t              end = 0;             // one past the closing '>'
	};

	struct Model
	{
		bool                                   ok = false;
		std::size_t                            systemOpenEnd = 0;  // one past the '>' of <system ...>
		std::size_t                            systemClose = 0;    // '<' of </system>
		std::unordered_map<std::string, float> boneMass;           // declared bones (first declaration wins), by XML name
		std::unordered_map<std::string, float> implicitMass;       // bones a constraint creates on the fly (default template at that point)
		float                                  skinDefaultMass = 0.0f;  // default template's mass when the first shape is read (bones created from skinning)
		std::vector<std::pair<std::string, std::string>> edges;    // every constraint's bodyA/bodyB (plain and inside groups)
		std::vector<Shape>                     shapes;

		bool Declared(const std::string& a_bone) const { return boneMass.contains(a_bone); }
		// FSMP's rule: a bone with mass 0 is kinematic (follows its node), anything else is simulated.
		bool Dynamic(const std::string& a_bone) const
		{
			if (auto it = boneMass.find(a_bone); it != boneMass.end()) {
				return it->second != 0.0f;
			}
			if (auto it = implicitMass.find(a_bone); it != implicitMass.end()) {
				return it->second != 0.0f;
			}
			return false;
		}
	};

	Model Parse(const std::string& a_xml);

	struct Tie
	{
		std::string  boneA;  // cloth bone (XML name)
		std::string  boneB;  // leg bone (skeleton name)
		RE::NiPoint3 equilibrium;
		RE::NiPoint3 angularEquilibrium{};  // freeze: the settled relative rotation (Bullet XYZ angles)
		float        linearLimit = 0.0f;
		float        angularLimit = 0.0f;
		float        linearStiffness = 0.0f;
		float        angularStiffness = 0.0f;
		float        damping = 0.0f;
	};

	struct Edit
	{
		bool                     seat = false;
		float                    seatMargin = 1.0f;
		float                    seatPenetration = 0.0f;
		bool                     groundOff = false;    // drop "ground" shapes (VirtualGround planes follow NPC Root: at the saddle while riding)
		std::vector<std::string> declareBones;         // kinematic bones declared at the top (leg bones the ties use)
		std::vector<Tie>         ties;
		std::vector<std::string> legShapes;            // leg collider meshes Settle adds at runtime
		float                    legMargin = 0.5f;
		float                    legPenetration = 5.0f;
		std::vector<std::string> bodyShapes;           // the outfit's body colliders (seated: thicker)
		float                    bodyMargin = 0.0f;  // > 0: their <margin> raised to at least this
	};

	// The original XML with the edits applied, or "" if it is not a <system> file.
	std::string Compose(const std::string& a_xml, const Model& a_model, const Edit& a_edit, int* a_whitelistsOpened = nullptr, int* a_groundsRemoved = nullptr,
		int* a_bodiesDeepened = nullptr);

	inline constexpr const char* kSeatShape = "SettleSeat";
	inline constexpr const char* kSeatTag = "settle_seat";
	inline constexpr const char* kLegTag = "settle_leg";
}
