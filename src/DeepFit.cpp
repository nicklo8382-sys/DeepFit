#include <excpt.h>
#include <unordered_set>
#include <deque>
#include <functional>
#include <cctype>
#include <mutex>
#include <chrono>
#include <atomic>
#include <queue>
#include <map>
#include <array>
#include <random>
#include <filesystem>
#include "DeepFit.h"
#include "Config.h"
#include "Heads.h"
#include <iterator>

// 1.2.1: finding another mod's DLL and its exports - the newer CommonLibSSE-NG brings in <Windows.h> itself (no
// SKSE::WinAPI); the older one has its own wrappers
namespace dfwin
{
#ifdef _WINDOWS_
	inline HMODULE Module(const wchar_t* a_name) { return ::GetModuleHandleW(a_name); }
	inline void*   Proc(HMODULE a_mod, const char* a_name) { return reinterpret_cast<void*>(::GetProcAddress(a_mod, a_name)); }
#else
	inline auto  Module(const wchar_t* a_name) { return GetModuleHandle(a_name); }   // (a macro there: SKSE::WinAPI::GetModuleHandle)
	inline void* Proc(SKSE::WinAPI::HMODULE a_mod, const char* a_name) { return SKSE::WinAPI::GetProcAddress(a_mod, a_name); }
#endif
}

// 1.2.1: a shape's shader (effect) property - the newer CommonLibSSE-NG names it shaderProperty, the older one keeps
// it in properties[1] (kEffect)
template <class G>
inline RE::NiProperty* effectProperty(G* a_geo)
{
	auto& rd = a_geo->GetGeometryRuntimeData();
	if constexpr (requires { rd.shaderProperty; })
		return rd.shaderProperty.get();
	else
		return rd.properties[1].get();
}

// ---------------------------------------------------------------------------------------------
// DeepFit
//
// Every frame, for every loaded actor that has the SMP Head mouth bones, find the schlong meshes
// of nearby actors, skin their vertices on the CPU (so TNG scaling/bending and the real mesh
// shape are respected), and push the lip / corner / nose / throat bones straight out to the
// shaft surface.  No physics: the bones are placed where the shaft is, every frame.
// ---------------------------------------------------------------------------------------------

namespace
{
	using namespace RE;

	enum class Kind : std::uint8_t
	{
		Lip,
		Corner,
		Nose,
		Throat,
		Cheek,  // 0.4.0
		Jaw     // 0.5.1: a beast's whole lower jaw (a head profile's "Lower Jaw" bone) - drops as far as the front of the lower lip has to
	};

	struct BoneSpec
	{
		const char* suffix;  // bone name (FSMP may prefix it with "hdtSSEPhysics_AutoRename_Head_XXXXXXXX ")
		Kind        kind;
		NiPoint3    dir;     // push direction in head space (X right, Y forward, Z up)
	};

	// Nif convention of this head: "Left" bones sit at negative X.
	const BoneSpec kSpecs[] = {
		{ "Upper Lip Center", Kind::Lip, { 0.0f, 0.0f, 1.0f } },
		{ "Upper Lip Left", Kind::Lip, { -0.6f, 0.0f, 0.8f } },
		{ "Upper Lip Right", Kind::Lip, { 0.6f, 0.0f, 0.8f } },
		{ "Bottom Lip Center", Kind::Lip, { 0.0f, 0.0f, -1.0f } },
		{ "Bottom Lip Left", Kind::Lip, { -0.6f, 0.0f, -0.8f } },
		{ "Bottom Lip Right", Kind::Lip, { 0.6f, 0.0f, -0.8f } },
		{ "Corner Lip Left", Kind::Corner, { -1.0f, 0.0f, 0.0f } },
		{ "Corner Lip Right", Kind::Corner, { 1.0f, 0.0f, 0.0f } },
		{ "Nose Base", Kind::Nose, { 0.0f, 0.0f, 1.0f } },
		{ "Throat Center 1", Kind::Throat, { 0.0f, 1.0f, 0.0f } },
		{ "Throat Center 2", Kind::Throat, { 0.0f, 1.0f, 0.0f } },
		{ "Throat Center 3", Kind::Throat, { 0.0f, 1.0f, 0.0f } },
		{ "Cheeck Side L", Kind::Cheek, { -1.0f, 0.0f, 0.0f } },   // 0.4.0: a shaft pushed to one side bulges that cheek (SMP Head's spelling)
		{ "Cheeck Side R", Kind::Cheek, { 1.0f, 0.0f, 0.0f } },
		// beast-race heads (Argonian / Khajiit): just in front of each corner, above and below the mouth line, and the side of
		// the lower jaw. Heads without them skip them; a head profile can change any bone's direction or add its own bones.
		{ "Muzzle Upper Left", Kind::Lip, { -0.3f, 0.0f, 0.95f } },
		{ "Muzzle Upper Right", Kind::Lip, { 0.3f, 0.0f, 0.95f } },
		{ "Muzzle Lower Left", Kind::Lip, { -0.3f, 0.0f, -0.95f } },
		{ "Muzzle Lower Right", Kind::Lip, { 0.3f, 0.0f, -0.95f } },
		{ "Muzzle Jaw Left", Kind::Lip, { -0.3f, 0.0f, -0.95f } },   // the middle of the lower jaw's side
		{ "Muzzle Jaw Right", Kind::Lip, { 0.3f, 0.0f, -0.95f } },
	};
	constexpr int kUpperCenter = 0;
	constexpr int kBottomCenter = 3;
	constexpr int kNumSpecs = static_cast<int>(sizeof(kSpecs) / sizeof(kSpecs[0]));
	constexpr int kMaxSpecs = 48;   // 0.4.6: DeepFit's own bones plus what a head profile adds
	// 0.5.6: a rigged mouth with 24 bones: bones 8-23 copy how far each of these of his head's own bones moved, so the
	// edge of the mouth (where it meets his lips, cheeks and jaw) moves exactly as his lips do - with the two averaged
	// lip bones the palate's front came away from his upper lip and the floor of his mouth stuck out under his lower lip
	const char* const kMouthRim[] = { "Upper Lip Center", "Upper Lip Left", "Upper Lip Right", "Bottom Lip Center", "Bottom Lip Left",
		"Bottom Lip Right", "Corner Lip Left", "Corner Lip Right", "Muzzle Upper Left", "Muzzle Upper Right", "Muzzle Lower Left",
		"Muzzle Lower Right", "Muzzle Jaw Left", "Muzzle Jaw Right", "Cheeck Side L", "Cheeck Side R" };
	constexpr int kMouthRimN = static_cast<int>(sizeof(kMouthRim) / sizeof(kMouthRim[0]));
	constexpr int kMouthNodes = 7 + kMouthRimN;
	constexpr int kTeethLowerNode = 6 + kMouthRimN;   // 0.6.0: the lower teeth's node (his bottom lip's middle three bones)
	constexpr int  kTeethLowerSlot = 8 + kMouthRimN;   // 0.5.9: a 25-bone mouth's lower teeth (bone 24)
	constexpr const char* kHumanMouthName = "DeepFitMouthHuman";   // 0.6.1: its head part's editor ID (the mesh is named so)
	constexpr int  kThroatSlot0 = 9 + kMouthRimN;     // 0.5.9: a 30-bone mouth's throat bones (25-29)
	constexpr int  kThroatN = 5;
	constexpr bool rigMouthBones(std::uint32_t nb) { return nb == 6 || nb == 8 || nb == 8 + kMouthRimN || nb == 9 + kMouthRimN || nb == 9 + kMouthRimN + kThroatN; }

	// 0.5.4: the lips are mostly moved by DeepFit's bones, not its morphs - a beard following only the morphs stayed where
	// the lips were pushed out of it (the moustache sank into the upper lip, the chin beard into the lower). Each lip bone
	// also gets two morphs in the beard's .tri - the beard over it moved 1 unit out along the bone's push (P) and in (N),
	// scaled to kBeardBoneUnits at 100 - and DeepFit sets them as the bone moves
	// 0.6.9o: 20 (was 5) - a jaw DeepFit drops further than 5 units (Jaw drop 11 in a scene) left the beard behind at 5:
	// chin horns stopped following halfway and their roots showed in his open mouth
	constexpr float kBeardBoneUnits = 20.0f;
	const std::string& beardBoneName(int a_spec, bool a_in)
	{
		static std::vector<std::string> names = [] {
			std::vector<std::string> v;
			for (int i = 0; i < kMaxSpecs; ++i) {
				v.push_back("DF_BeardBone" + std::to_string(i) + "P");
				v.push_back("DF_BeardBone" + std::to_string(i) + "N");
			}
			return v;
		}();
		return names[a_spec * 2 + (a_in ? 1 : 0)];
	}

	// 0.4.6: the bones one head has: DeepFit's own list, then its head profile's changes (direction / kind) and additions
	struct HeadSpec
	{
		std::string name;
		Kind        kind;
		NiPoint3    dir;
	};
	std::vector<HeadSpec> specsFor(int profile)
	{
		std::vector<HeadSpec> v;
		for (auto& k : kSpecs)
			v.push_back({ k.suffix, k.kind, k.dir });
		auto& heads = Heads::All();
		if (profile < 0 || profile >= static_cast<int>(heads.size()))
			return v;
		for (auto& b : heads[profile].bones) {
			std::string kk = b.kind;
			for (auto& c : kk)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			const Kind kind = kk == "corner" ? Kind::Corner : kk == "nose" ? Kind::Nose : kk == "throat" ? Kind::Throat : kk == "cheek" ? Kind::Cheek : kk == "jaw" ? Kind::Jaw : Kind::Lip;
			const NiPoint3 d(b.x, b.y, b.z);
			auto it = std::find_if(v.begin(), v.end(), [&](const HeadSpec& h) { return h.name == b.name; });
			if (it != v.end()) {
				it->kind = kind;
				it->dir = d;
			} else if (static_cast<int>(v.size()) < kMaxSpecs)
				v.push_back({ b.name, kind, d });
		}
		return v;
	}

	struct DrivenBone
	{
		NiPointer<NiAVObject> node;
		NiPointer<NiNode>     parent;
		NiPoint3              restLocal{};
		float                 cur = 0.0f;  // current push along dir
		bool                  valid = false;
		// 1.2.17o: the bone it was before a physics mod's copy took over (SMP's "AutoRename" copies) - moved the same way, for
		// the pieces still drawn with it: his face went to the copies, his beard stayed on the first ones, and the beard stood
		// off his chin with his jaw open (shaft wrap on or off)
		NiPointer<NiAVObject> mirror;
		NiPoint3              mirrorRest{};
	};
	// 1.2.17t: no longer called - his face is drawn partly with the first bones too, and moving both moved his lips twice: his lower
	// lip dropped off the shaft (the gap under it). It did not fix his beard either
	[[maybe_unused]] inline void syncMirror(DrivenBone& b, const NiPoint3& offLocal)
	{
		auto* m = b.mirror.get();
		if (!m || !m->parent || m == b.node.get())
			return;
		m->local.translate = b.mirrorRest + offLocal;
		m->world = m->parent->world * m->local;
	}

	// 0.2.0: the mouth morphs DeepFit drives (SMP Head's, through MFEE)
	// 0.3.5: + DeepFit's own throat morphs (added to SMP Head's PPA_HPH_Male.tri), ten thin bands down the front of his
	// throat along the straight line from under his chin to the neck seam: DF_ThroatFill1-10 bring the band's skin out onto
	// that line (rounded across, like a tube under the skin), DF_Throat1-10 push it 1 unit further out at 100
	constexpr int         kBands = 10;
	constexpr int         kFill0 = 6, kBand0 = kFill0 + kBands, kWide0 = kBand0 + kBands;   // 0.3.5: + DF_ThroatWide1-10 (a wide shaft spreads it sideways)
	constexpr int         kWideT0 = kWide0 + kBands;   // 0.3.6: + DF_ThroatWideT1-10 (the swelling spread across that width too)
	constexpr int         kMouthWide = kWideT0 + kBands;   // 0.3.8: DF_MouthWide - the corners pulled out to the sides (a wide-open mouth, not a pucker)
	constexpr int         kRidge0 = kMouthWide + 1;        // 0.4.0: DF_ThroatRidge1-10 - a ridged schlong's ridge down the middle
	constexpr int         kKnob0 = kRidge0 + kBands;       // 0.4.0: DF_ThroatKnob1-10 - a segmented one's knobs, one each side
	constexpr int         kLowerRound = kKnob0 + kBands;   // 0.4.4: DF_LowerLipRound - the lower lip's sides out and down (a round opening)
	constexpr int         kUpperJaw = kLowerRound + 1;   // 0.4.7: DF_UpperJawDown - a beast's upper snout tilted down onto the shaft
	constexpr int         kCornerPull = kUpperJaw + 1;   // 1.2.16: DF_CornerPull - a snout's far-back corners drawn forward onto the shaft (made on this PC)
	constexpr int         kLipBulge = kCornerPull + 1;     // 1.2.16: DF_LipBulge - his lips pushed out round a thicker part passing them (made on this PC)
	constexpr int         kLipRollOut = kLipBulge + 1;     // 1.2.16: DF_LipRollOut - their edges turned out (dragged out with it)
	constexpr int         kLipRollIn = kLipRollOut + 1;    // 1.2.16: DF_LipRollIn - their edges tucked in (pushed in with it)
	constexpr int         kLipWrap = kLipRollIn + 1;      // 1.2.16b: DF_LipWrap - a snout's lips drawn in onto the shaft's line (the head's own shape)
	constexpr int         kLipWrapOut = kLipWrap + 1;     // 1.2.16b: DF_LipWrapOut - ... pushed back out 4 units at 100 (with it: a ring the shaft's size)
	constexpr int         kLipZip = kLipWrapOut + 1;      // 1.2.16b: DF_LipZip - behind the ring, the jaw's opening undone at the lips (sealed shut)
	constexpr int         kCornerFollow = kLipZip + 1;    // 1.2.16b: DF_CornerFollow - the skin round his corners following his corner bones in (3 units at 100; the head's own shape)
	constexpr int         kLowerTip = kCornerFollow + 1;  // 1.2.16b: DF_LowerLipTip - the front of a snout's lower lip raised onto the shaft (2 units at 100)
	constexpr int         kTeethBack = kLowerTip + 1;     // 1.2.16b: DF_TeethBack - his upper teeth and gum drawn back into his mouth (2 units at 100; DeepFit's maws)
	constexpr int         kTeethDown = kTeethBack + 1;    // 1.2.16b: DF_TeethDown - his lower teeth and gum drawn down into his jaw (2 units at 100; DeepFit's maws)
	constexpr int         kUpperFull = kTeethDown + 1;    // 1.2.16c: DF_UpperLipFull - his upper lip's red kept full and rounded while stretched (1.5 units at 100; made on this PC)
	constexpr int         kLowerFull = kUpperFull + 1;    // 1.2.16c: DF_LowerLipFull - the same for his lower lip (1.5 units at 100)
	constexpr int         kLipPress = kLowerFull + 1;     // 1.2.16c: DF_LipPress - his lips' inner edges pressed onto the shaft (1 unit at 100)
	constexpr int         kUpperDrag = kLipPress + 1;     // 1.2.16c: DF_UpperLipDrag - his upper lip drawn forward along the shaft (1 unit at 100)
	constexpr int         kCornerStrain = kUpperDrag + 1; // 1.2.16c: DF_CornerStrain - creases fanning out from his corners (0.3 units deep at 100)
	constexpr int         kUpperThick = kCornerStrain + 1; // 1.2.16e: DF_UpperLipThick - his upper lip's red thickened in place (taller, hardly forward; 4 units at 100 since 1.2.16z)
	constexpr int         kLowerThick = kUpperThick + 1;   // 1.2.16e: DF_LowerLipThick - the same for his lower lip (1.5 units at 100)
	constexpr int         kMorphs = kLowerThick + 1;
	constexpr float       kUpperFullUnits = 4.0f;   // 1.2.16d: the upper lip can go thicker (tune it down) (1.2.16z: 2.5 -> 4 - asked for a bigger upper lip; the same setting gives the same size)
	constexpr float       kLowerFullUnits = 1.5f;
	constexpr float       kTeethBackUnits = 2.0f;
	constexpr float       kLowerTipUnits = 2.0f;
	constexpr float       kWrapOutUnits = 4.0f;
	constexpr const char* kMorphNames[kMorphs] = { "PPA_JawWide", "PPA_LipStretch", "PPA_LipWiden", "PPA_TH1", "PPA_TH2", "PPA_TH3",
		"DF_ThroatFill1", "DF_ThroatFill2", "DF_ThroatFill3", "DF_ThroatFill4", "DF_ThroatFill5",
		"DF_ThroatFill6", "DF_ThroatFill7", "DF_ThroatFill8", "DF_ThroatFill9", "DF_ThroatFill10",
		"DF_Throat1", "DF_Throat2", "DF_Throat3", "DF_Throat4", "DF_Throat5",
		"DF_Throat6", "DF_Throat7", "DF_Throat8", "DF_Throat9", "DF_Throat10",
		"DF_ThroatWide1", "DF_ThroatWide2", "DF_ThroatWide3", "DF_ThroatWide4", "DF_ThroatWide5",
		"DF_ThroatWide6", "DF_ThroatWide7", "DF_ThroatWide8", "DF_ThroatWide9", "DF_ThroatWide10",
		"DF_ThroatWideT1", "DF_ThroatWideT2", "DF_ThroatWideT3", "DF_ThroatWideT4", "DF_ThroatWideT5",
		"DF_ThroatWideT6", "DF_ThroatWideT7", "DF_ThroatWideT8", "DF_ThroatWideT9", "DF_ThroatWideT10",
		"DF_MouthWide",
		"DF_ThroatRidge1", "DF_ThroatRidge2", "DF_ThroatRidge3", "DF_ThroatRidge4", "DF_ThroatRidge5",
		"DF_ThroatRidge6", "DF_ThroatRidge7", "DF_ThroatRidge8", "DF_ThroatRidge9", "DF_ThroatRidge10",
		"DF_ThroatKnob1", "DF_ThroatKnob2", "DF_ThroatKnob3", "DF_ThroatKnob4", "DF_ThroatKnob5",
		"DF_ThroatKnob6", "DF_ThroatKnob7", "DF_ThroatKnob8", "DF_ThroatKnob9", "DF_ThroatKnob10",
		"DF_LowerLipRound", "DF_UpperJawDown", "DF_CornerPull", "DF_LipBulge", "DF_LipRollOut", "DF_LipRollIn",
		"DF_LipWrap", "DF_LipWrapOut", "DF_LipZip", "DF_CornerFollow", "DF_LowerLipTip", "DF_TeethBack", "DF_TeethDown", "DF_UpperLipFull",
		"DF_LowerLipFull", "DF_LipPress", "DF_UpperLipDrag", "DF_CornerStrain", "DF_UpperLipThick", "DF_LowerLipThick" };

	// 0.4.4: DF_Throat / DF_ThroatWideT / DF_ThroatRidge / DF_ThroatKnob are 3 units at 100 in the head (were 1): every
	// value DeepFit works out for them (in units x 100) is sent as a third, so a big bulge no longer hits MFEE's limit of
	// 100 (all shapes looked the same, flattened at 1 unit)
	constexpr float kThroatScale = 3.0f;
	// 1.2.16z: the chest bulge (Anatomica's body sliders past the neck seam) is retired - the body is rebuilt a moment after
	// the head, so the two never met at the seam. Off for good (its menu sliders are gone; a ChestBulge left in an ini is
	// ignored); a bulge an older version left on a man's body is still cleared once, the first time he is fitted
	constexpr bool kChestBulgeOn = false;
	// 1.2.16d: MFEE's own Max (its MuFacialExpressionExtended.ini) - no morph goes past it. The throat's swelling families are 3
	// units at 100, so with MFEE's default 100 a bulge stops at 3 units; raise MFEE's Max (300 = 9 units) for a bigger one.
	float mfeeMax()
	{
		static float v = -1.0f;
		if (v < 0.0f) {
			v = 100.0f;
			std::ifstream in("Data\\SKSE\\Plugins\\MuFacialExpressionExtended.ini");
			std::string   line;
			while (std::getline(in, line)) {
				const auto h = line.find_first_of("#;");
				if (h != std::string::npos) line.erase(h);
				const auto eq = line.find('=');
				if (eq == std::string::npos) continue;
				std::string k = line.substr(0, eq);
				k.erase(std::remove_if(k.begin(), k.end(), [](unsigned char ch) { return std::isspace(ch); }), k.end());
				if (_stricmp(k.c_str(), "Max") != 0) continue;
				try { v = std::clamp(std::stof(line.substr(eq + 1)), 1.0f, 1000.0f); } catch (...) {}
				break;
			}
		}
		return v;
	}
	constexpr bool throatScaled(int m)
	{
		return (m >= kBand0 && m < kBand0 + kBands) || (m >= kWideT0 && m < kWideT0 + kBands) || (m >= kRidge0 && m < kRidge0 + kBands) ||
		       (m >= kKnob0 && m < kKnob0 + kBands);
	}

	// 1.2.16: a lip point's skin (the bones that move its vertex, and how much) - read once when his lip points are found, so
	// where it is drawn can be worked out (the face's vertices are read before the skin moves them: on a head whose lips
	// DeepFit moves by bones, without it his lips were read where they would be with no bones at all)
	struct LmSkin
	{
		std::uint16_t bone[4]{};
		float         w[4]{};
		bool          ok = false;
		int           lipBone = -1;   // 1.2.16: his lip bone moves this vertex (spec index) - the bone itself is read (below)
		float         lipWt = 0.0f;   // 1.2.16: ... this much of it
	};
	struct Receiver
	{
		NiAVObject*           root = nullptr;  // identity of the 3D we cached from
		NiPointer<NiAVObject> head;
		NiPointer<NiAVObject> hmag;          // 0.1.3: "NPC Head MagicNode [Hmag]" - in front of his face
		NiPoint3              fx{ 1, 0, 0 }, fy{ 0, 1, 0 }, fz{ 0, 0, 1 };   // 0.1.3: his face's right / forward / up, this frame
		bool                  toldFrame = false;
		std::string           toldMouthAt;          // z32: his mouth's place in his head bone's space logged (for this face)
		DrivenBone            bones[kMaxSpecs];
		std::vector<HeadSpec> specs;              // 0.4.6: this head's bones (DeepFit's list + its head profile)
		int                   profile = -1;       // 0.4.6: its head profile (-1 none)
		int                   headsGen = -1;
		double                skinCheckAt = -1e9;   // 0.4.9: when his lip bones were last checked against his face's skin
		int                   nspecs() const { return static_cast<int>(specs.size()); }
		ActorHandle           actor;                 // 0.2.0: whose face the morphs go on
		float                 morph[kMorphs] = {};   // 0.2.0: eased mouth morph values (0-100)
		int                   sent[kMorphs];   // set to -1 (never sent) in the constructor
		int                   beardSent[kMaxSpecs * 2];   // 0.5.4: the beard's bone morphs (out / in for each lip bone), as sent
		std::uint64_t         beardBones = 0;             // 0.5.4: the lip bones his beards have morphs for (DF_BeardBone<i>P / N)
		Receiver()
		{
			std::fill(std::begin(sent), std::end(sent), -1);
			std::fill(std::begin(beardSent), std::end(beardSent), -1);
		}
		float                 sendTimer = 0.0f;
		bool                  teeth = false;
		bool                  teethSent = false;
		std::string           npcKey;                   // 1.2.7: his face (plugin|ID) - his own settings, if he has some
		mutable Config*       npcCfg = nullptr;
		mutable std::uint32_t npcCfgAt = 0;
		// 1.2.16: learning by itself - this scene's readings, the kind of shaft, and his settings with what was learned for it
		std::vector<float>    lU, lL, lC;
		std::vector<float>    lUd, lLd, lCd;   // 1.2.16: the same while he is deep (the deep columns)
		float                 learnShare = 1.0f;   // 1.2.16: how much of the nearest row the blend is
		mutable float         learnDeepAt = 0.0f;
		double                learnAt = -1e9;
		float                 learnTall = 0.0f, learnTallAt = -1.0f;
		std::string           learnClass;
		mutable Heads::Learned learnNow;
		int                   learnLm[4]{ -1, -1, -1, -1 };
		LmSkin                learnSk[4];   // 1.2.16
		std::vector<std::pair<int, LmSkin>> learnBand[4];   // 1.2.16b: his lips and corners whole (bandGaps)
		bool                  learnRest = false;   // 1.2.16: his lip points found on his face as made (else nothing is learned)
		const void*           learnGeo = nullptr;
		mutable Config        learnCfg;
		mutable Config        simpleCfg;              // z79: his settings with the Simple page's sliders over them
		mutable const Config* simpleBase = nullptr;
		mutable std::uint32_t simpleStamp = 0;
		mutable double        simpleAt = -1e9;
		mutable const Config* learnBase = nullptr;
		mutable double        learnCfgAt = -1e9;
		mutable std::uint32_t learnStamp = 0;
		bool                  ownReal = false;
		bool                  bonesRest = false;   // 1.2.19c: his real mouth bones left at rest - his mouth opened by DeepFit's shapes alone
		int                   ownLogged = 0;   // 1.2.19a: the last way logged (1-4)
		double                beardOffAt = -1e9;   // 1.2.19b: when a beard at his mouth was last hidden / gone   // 1.2.19: own mode on a head with real mouth bones - its lip bones left at rest (as the player's)
		mutable Config        cmpCfg;   // 1.2.17q: (Compare: his settings with some of the player's over them)
		mutable std::uint32_t cmpGen = 0;
		mutable double        cmpAt = -1e9;
		float                 farAcc = 0.0f;   // 1.2.16: time saved up while far away
		float                 jawTrim = 0.0f;  // 1.2.16: how much less the jaw opens - the lower lip was hauling itself back up that far
		float                 jawTrimUp = 0.0f; // z99m: (that pull, smoothed)
		float                 dbgBody = 0.0f, dbgOpen = 0.0f;   // 1.2.17h: (for the log - the shaft's height the jaw opens to, and what it opens)
		float                 lowerUpPush = 0.0f;   // 1.2.16z75: this frame's "Lower lip pushed back up" on the middle of the lower lip (not a haul)
		NiPoint3              lipW[4];         // 1.2.16: his lips on his real face (world), ten times a second, for OStrands
		double                lipWAt = -1e9;
		bool                  lipWOk = false;
		float                 lastGapC = 0.0f, lastGapU = 0.0f, lastGapL = 0.0f;
		double                lastGapAt = -1e9;
		float                 loopU = 0.0f, loopL = 0.0f, loopC = 0.0f;   // 1.2.16z: "Lips feel the shaft" - each lip's nudge (units, outward)
		double                loopAt = -1e9;
		bool                  cornerPullTried = false;   // 1.2.16
		bool                  lipShapesTried = false;    // 1.2.16
		double                lipShapesNext = 0.0;       // 1.2.16z: tried again then (his face read while the game was rebuilding it)
		int                   lipShapesTries = 0;
		bool                  ringTried = false;   // 1.2.16z: the lip ring
		double                ringNext = 0.0;
		double                ringMawCheck = 0.0;
		std::vector<float>    mawJawW;
		std::vector<float>    mawNodeW;   // z37: each lining vertex's weight on jaw nodes front / middle / back (3 a vertex)
		std::vector<float>    mawTeethW;  // z51: ... and on its upper / lower teeth bones (2 a vertex) - its gums
		NiPoint3              mawJawNodeRest[3];   // 1.2.16z: its three jaw nodes where they rest, in its own (skin) space
		bool                  mawJawNodeOk = false;
		bool                  mawJawNodeFromMesh = false;
		float                 jawHold = 0.0f;       // z36: the jaw's drop, held near its widest through a stroke
		double                jawHoldAt = -1.0;
		float                 headLow = 0.0f;       // z98: how far above (+) or below (-) his mouth's middle the shaft runs (eased)
		float                 headCentre = 0.0f;    // z99e: (for the log - how far his mouth's middle was off the shaft's line)
		float                 headOffUp = 0.0f, headOffSide = 0.0f, headCentre0 = 0.0f;   // z99n: (for the log - which way, as the animation had it)
		NiPoint3              meshAx{}, meshM{};    // z99u: the shaft's line from its mesh (no bone piece at his lips), held steady
		double                meshAt = -100.0;
		bool                  headMesh = false;     // z99g: (for the log - measured from the shaft's mesh, not its bones)
		float                 upOver = 0.0f;        // z99z5: how far the shaft stands past what his upper lip can reach (the head then gives way)
		float                 headThick = 0.0f;     // z36: the shaft's height at his lips for the head's chin-up, held the same way   // z33: the nodes' places from the lining's own vertices
		NiPoint3              ringJawN[3];         // 1.2.16z: each jaw node's move with the ring - his face's jaw shape where that node sits              // 1.2.16z: each of the maw lining's vertices - how much of it his jaw nodes carry (its skin)   // 1.2.16z: when it was last looked whether DeepFit's maw has been put on him since his ring was made
		int                   ringTries = 0;
		std::string           ringKey;             // his face's .tri (g_ringInfo) - empty: no ring for him
		std::vector<float>    ringVal;             // each ring shape's value now (0 - 100), in RingInfo::names order
		std::vector<int>      ringSent;
		bool                  ringActive = false;  // the ring fits him this frame (the lip bones stand down)
		double                ringSendAt = -1e9;
		bool                  ringToldWait = false;
		double                ringLogAt = -1e9;
		float                 ringSec[4]{};        // 1.2.16z: the shaft's outline at his lips, smoothed (middle across / up, half width / height)
		double                ringSecAt = -1.0;
		float                 jawExtraNow = 0.0f;  // 1.2.16z: a gag's extra jaw opening this frame (sent on top of the jaw shape)
		bool                  measOk = false;      // 1.2.16z: the mouth's own reading of the shaft at his lips this frame (world units)
		float                 measH = 0.0f, measW = 0.0f, measZT = 0.0f, measZB = 0.0f;
		// 1.2.16z: the inside of his mouth with the ring - its rim nodes moved as far as the ring moves his lips' edge near
		// each of them (his lip bones stand down then, and the maw's rim copied those). In his head bone's space
		std::array<NiPoint3, kMouthRimN> ringRim{}, ringRimTo{};
		NiPoint3                         ringJaw, ringJawTo;   // the jaw's drop past its full swing (DF_RingJawDrop) - the gums, floor and lower teeth with it
		std::vector<std::vector<std::pair<int, float>>> ringRimW;   // each rim node's nearby lip edge vertices (and how much)
		std::array<float, kMouthRimN>    ringRimFall{};
		std::string                      ringRimKey;
		NiTransform                      mawS2B;               // the maw's skin space to his head bone (its first bone)
		bool                             mawS2BOk = false;
		// 1.2.16: a thicker part passing his lips - its thickness there against the shaft's usual, the lips' spring, the ridges
		float                 passK = 0.0f, passV = 0.0f, passPrevT = 0.0f, rippleK = 0.0f;
		bool                  passBig = false;   // (a big part in his lips - for the pop when it leaves)
		double                popAt = -1e9;      // the last time a knot / flared head popped out of his lips
		float                 teethOpenCur = 0.0f;      // 1.2.7: the teeth-open modifier as held (eased)
		double                rigLogAt = 0.0;           // 1.2.12: (debug) the rig morphs last logged
		int                   mawKindC = -2;          // 1.2.16b: which of DeepFit's maws fits his face (mawKind; -2 not looked yet)
		double                mawKindAt = -1e9;
		double                mawOffLogAt = -1e9;     // 1.2.16b
		const void*           faceHp = nullptr;         // z69: the face head part he was fitted for (another one = fitted again)
		int                   mouthSquint = -1;         // 1.2.12: his mouth opens its teeth with it (1), not (0), not looked yet (-1)
		bool                  toldMouth = false;
		int                   found = 0;
		bool                  checked = false;
		float                 retry = 0.0f;  // seconds until we look for the mouth bones again
		int                   shape = 0;     // 0.4.0: the shape family of the schlong in his mouth (Anatomica's, by mod event; 6 ridged, 7 segmented)
		double                shapeAt = -1e9;
		double                gulpAt = -1e9, gagAt = -1e9;   // 0.4.0: a swallow / a gag (Anatomica's mod events)
		float                 gagK = 1.0f;
		// 0.4.0: how he moves in the mouth (lip drag, the face, gag / gulp by themselves, the mouth after he pulls out)
		bool                  full = false;          // the shaft in his mouth this frame
		float                 depthPrev = -1.0f, vel = 0.0f, drag = 0.0f, dragWant = 0.0f, depthK = 0.0f;
		float                 wavePos[48]{}, waveVel[48]{};   // 1.2.16: each lip bone's ripple / bounce (a spring)
		float                 stillT = 0.0f, suckPh = 0.0f, suckK = 0.0f;   // 1.2.16: how long held still, the sucking pulse
		float                 faceDepthPeak = 0.0f;   // 0.6.9q: the depth the eyes / brows follow - its peaks, let go of slowly
		float                 faceEyesCur = 0.0f, faceBrowsCur = 0.0f;   // 0.6.4: the eyes / brows eased (not every stroke)
		bool                  wasIn = false, recoverGulped = true;
		double                leftAt = -1e9, extAt = -1e9;   // when it left his mouth; Anatomica's last gag / gulp
		float                 leftJaw = 0.0f, holdT = 0.0f;
		double                droolAt = -1e9, strandAt = -1e9, droolGagAt = -1e9;   // 0.6.9g: OStrands drool / the strand on pull-out
		float                 droolT = 0.0f;
		// 0.6.9h: a finish in his mouth (OStim's orgasm event for the man in it, or DeepFit_Finish from another mod)
		FormID                giver = 0;            // whose shaft is in his mouth (last seen)
		double                giverAt = -1e9;
		double                finishAt = -1e9, spillAt = -1e9, dribbleAt = -1e9, gulpNextAt = -1e9, lastDrool = -1e9;
		float                 finishLoads = 1.0f;
		bool                  finishDeep = false, finishStrands = true;
		int                   gulpsLeft = 0;
		float                 cumRgb[3] = { 0.925f, 0.914f, 0.871f };
		// 0.6.9i: the finish's pulses, how it goes (spat out, shown, choked on), how full he is, what his face does
		int                   pulsesLeft = 0;
		double                pulseNextAt = -1e9, chokeAt = -1e9, coughAt = -1e9, coughSounded = -1e9, outDuringFinish = -1e9;
		float                 pulseK = 0.0f;         // each pulse's share of the load
		bool                  spit = false, show = false, choke = false, showGulped = false, choked = false;
		float                 fullness = 0.0f;       // loads in him lately (goes down over a few minutes)
		float                 expK = 0.6f;           // 1 new to it .. 0.15 practised (Anatomica)
		float                 puff = 0.0f, puffWant = 0.0f;   // cheeks full (units out)
		float                 jawExtra = 0.0f;       // the jaw held open after (spitting, showing it, lips parted) - morph units
		float                 surfT[kMaxSpecs]{};    // 1.2.16z: where each lip bone would sit right on the shaft's surface this frame (-1e9: no shaft under it)
		float                 jawSeen = 0.0f;        // 1.2.16z: how far his jaw shape really is open (MFEE eases it in over its blend time, after Papyrus passes it on)
		float                 gulpScale = 1.0f;      // a big load: a bigger, slower swallow
		// 0.6.9k: told to other mods (DeepFitSN_* mod events - SkyrimNet's triggers)
		double                gagToldAt = -1e9, gagMissAt = -1e9, deepToldAt = -1e9, lastFullAt = -1e9;
		double                inAt = -1e9, stretchToldAt = -1e9, breathToldAt = -1e9;
		float                 stretchT = 0.0f, deepT = 0.0f;   // seconds his lips have been stretched wide / it has been deep, this time in
		int                   gagsIn = 0;                      // gags this time in
		// 1.2.16b: SkyrimNet is told how deep he took it, once per go (not every gag): the go's deepest, its gags, its start
		double                goAt = -1e9, goToldAt = -1e9;
		float                 goDeep = 0.0f;
		int                   goGags = 0;
		int                   goStretch = 0;   // 1.2.16b: his lips stretched wide round it this go (2: round a knot)
		bool                  goIn = false;
		bool                  stretchKnot = false;
		// 0.6.9k: More Nasty Critters - a knot tie, a flared finish, his belly, the cum's thickness
		double                tieUntil = -1e9, flareUntil = -1e9;
		bool                  tied = false;
		float                 critFull = 0.0f, bellySent = 0.0f, cumThick = 1.0f;
		double                bellyAt = -1e9;
		// 1.2.16e: Anatomica's body - the shaft's bulge carried on down his chest past the neck seam ("Anatomica Oral Bulge 1-8")
		float                 chestWant[8]{}, chestCur[8]{}, chestSent[8]{};
		bool                  chestCleared = false;
		int                   sceneKind = 0;          // 1.2.16z: OStim's scene: 0 not known, 1 licking / on his face, 2 blowjob, 3 deepthroating
		int                   sceneGen = -1;          // 1.2.16z: the scene change it was last asked for (-1: not yet in this scene)
		double                sceneAskAt = -1e9;   // 1.2.16z: a chest bulge left on his body by an earlier session cleared once
		double                chestWantAt = -1e9, chestAt = -1e9, chestLogAt = -1e9;
		float                 chestTip = 0.0f;
		bool                  toldSpit = false, toldShow = false, toldSwallow = false, toldNose = false;
		NiPoint3              tipPos{};              // the shaft's point nearest his lips (its tip once it is out)
		bool                  tipOk = false;
		std::uint32_t         ropeId = 0;
		float                 raceK = 1.0f;          // 0.4.0: the partner's race strength
		float                 faceBase[8] = {}, faceSent[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
		bool                  faceOn = false;
		// 0.4.0: the teeth moved down / back (their head-bone weights hung on a node of DeepFit's own under his head)
		struct TeethHook { NiPointer<BSGeometry> geo; std::uint32_t idx; NiPointer<NiAVObject> orig; };
		std::vector<TeethHook> teethHooks;
		std::vector<NiPointer<NiAVObject>> teethHidden;   // 0.4.6: his teeth / mouth parts hidden for the scene
		bool                               guarded = false;   // 1.2.14: his face parts guarded against MFEE's by-vertex-count (once)
		std::vector<NiPointer<NiAVObject>> browsCulled;   // 1.2.14: his brows and lashes, hidden for the scene (failsafe)
		float                              browsScan = 0.0f;
		std::vector<NiPointer<NiAVObject>> mawTeethCulled;   // 0.6.9h: DeepFit's maw teeth, hidden whole for the scene
		std::vector<NiPointer<NiAVObject>> teethBones;    // 0.4.7: "DF Teeth Only" bones in his mouth parts (the teeth alone - the tongue stays)
		float                  hideScan = 0.0f;
		const NiAVObject*      hideRoot = nullptr;   // 0.6.9l
		NiPointer<NiNode>      teethNode;
		NiPointer<NiNode>      teethHideNode;            // 0.5.2: the teeth slot of DeepFit's mouths hangs here, shrunk
		std::vector<TeethHook> teethSlots;
		// 0.5.4: DeepFit's mouths (six bones: head, teeth, three lower-jaw ones, tongue) - their lower gums and floor follow
		// his lower jaw bones and the tongue is pushed down by the shaft; the mouth's own bones hang on these nodes of DeepFit's
		NiPointer<NiNode>      mouthNodes[kMouthNodes];
		// 0.5.9: the throat a 30-bone mouth carries on into his neck: its bones' rest centres and radii (head-bone space,
		// read from the mouth's skin), where they are now (off their rest, and how much wider), and the shaft's points
		NiPointer<NiNode>      throatNodes[kThroatN];
		NiPoint3               throatC[kThroatN], throatOff[kThroatN], throatDir[kThroatN];   // (0.6.0: and which way it faces now)
		float                  throatR[kThroatN]{}, throatK[kThroatN]{ 1, 1, 1, 1, 1 };
		bool                   throatSet = false;
		std::vector<NiPoint3>  shaftWorld;
		// 0.5.5: a head that opens with a skeleton jaw bone (no lip bones): DeepFit's own lip markers and that bone
		NiPointer<NiNode>      virtLips[2];
		// 1.1: a head without mouth bones whose profile has a [Rig]: DeepFit's own bone nodes on his head bone, and the face
		// moved with them through its rig morphs (DFRig<nn><axis><P|N>) - each as sent
		struct RigNode
		{
			NiPointer<NiNode> node;
			NiPoint3          rest;
			int               sent[6]{ -1, -1, -1, -1, -1, -1 };
			bool              corner = false;   // 1.2.14: a mouth corner (its morphs times "Rig: corner strength")
		};
		std::vector<RigNode>   rig;
		float                  rigUnits = 8.0f;
		NiPointer<NiAVObject>  jawBone;
		NiMatrix3              jawBase, jawSet;
		bool                   jawSetValid = false;
		float                  jawBoneDeg = 0.0f;
		float                  jawSign = 0.0f;   // jaw front / mid / back, tongue, 0.5.5: upper lip, lower lip
		bool                   tongueLicks = false;   // 0.5.5: the shaft is in his mouth - the tongue may lick
		std::vector<TeethHook> mouthSlots;
		float                  tongueWant = 0.0f, tongueCur = 0.0f, mouthScan = 0.0f, tongueFwd = 0.0f;
		float                  teethK = 0.0f, teethScan = 0.0f;
		NiPoint3               mouthC{ 0, 0, 0 };        // 0.4.0: the middle of his lips (world), and the test schlong's
		float                  previewD = 0.0f, previewR = 1.3f;   // tip depth and thickness this frame
		int                    previewShape = 0;
		bool                   tiltSet = false;          // 0.4.1: the test page's head tilt
		NiPoint3               headRv{};                 // 1.2.16: his head turned onto the shaft (rotation vector, his upper spine's frame)
		double                 headToldAt = -1e9;        // ... logged
		bool                   headOn = false;           // ... logged: turning
		NiPoint3               headHold{};               // ... the last turn wanted while the shaft was at his lips
		double                 headHoldAt = -1e9;        // ... when (held a moment through a pull-out)
		NiMatrix3              tiltBase, tiltLast;
		bool                   teethTold = false;
		bool                   axesOk = false;
		NiPoint3 dir(int i) const { return specs[i].dir; }
		bool                   inScene = false;
		NiPointer<BSGeometry>  dfMouth;                  // 0.6.1: DeepFit's human mouth on him (shown only in scenes)
		float                  extraCur = 0.0f, prevVel = 0.0f;   // 0.4.4: an extra push (how much deeper it goes now)
		float                  lastH = 0.0f, lastW = 0.0f;         // 0.4.5: the shaft at his lips, a moment ago
		double                 lastThroughAt = -1e9;
		double                 extraUntil = -1e9;
		bool                   shapeFromAnatomica = false;   // 0.4.4: the shape came from Anatomica (else DeepFit found it)
		float                  knotOpen = 0.0f;
		bool                   female = false;   // 0.4.4: a woman's head built for DeepFit - her own settings
		// 0.5.0: his beards follow his mouth
		struct BeardHead
		{
			NiPointer<BSGeometry>  geo;                 // his face mesh
			NiTransform            bind;                // its mesh -> head bone
			std::vector<NiPoint3>  rest;                // its vertices when looked at (mesh space)
			std::vector<NiPoint3>  base;                // 0.6.0: its .tri's own vertices (no expression on them) - what beards are matched to
			std::string            tri;
			std::vector<NiPoint3>  morph[kMorphs];      // DeepFit's morphs on it (at 100), where its .tri files have them
			std::vector<std::pair<std::string, std::vector<NiPoint3>>> rigMorph;   // 1.1: a rigged head's rig morphs (DFRig..), for its beards
			struct BW { std::int8_t spec[4]{}; float w[4]{}; int n = 0; };
			std::vector<BW>        bw;                  // DeepFit's bones on each of its vertices
			int                    weighted = 0;
		};
		struct Beard
		{
			std::string                name, state;
			NiPointer<BSGeometry>      geo;
			std::uint32_t              n = 0;
			std::vector<std::uint32_t> hv;     // the three face vertices under each beard vertex ...
			std::vector<float>         hw;     // ... and how much each counts
			std::vector<float>         dist;   // how far it is from the face
			NiMatrix3                  toBeard;
			float                      toBeardK = 1.0f;
			NiMatrix3                  toBeardRot;          // 0.5.4: head bone -> beard mesh
			float                      toBeardHeadK = 1.0f;
			bool                       culled = false;
		};
		BeardHead              beardHead;
		std::vector<Beard>     beards;
		float                  beardScan = 0.0f;
		int                    beardTries = 0;            // 0.6.9l: reads of a face with none of DeepFit's morphs (given up after 3)
		const NiAVObject*      beardTriedGeo = nullptr;
		double                 gulpSounded = -1e9, gagSounded = -1e9, gaspSounded = -1e9;   // 0.4.4    // 0.4.2: a partner's schlong near him this frame (in a scene)   // 0.4.2: fx/fy/fz found from his mouth (until then his head bone's axes)
	};

	// 0.4.6: the settings this head uses: its head profile's, else the women's / the main set
	// 0.4.8: how far his lower lip drops with the jaw fully open (the head profile's JawDrop; 4.1 on the human head)
	float headJawDrop(const Receiver& r)
	{
		auto& h = Heads::All();
		return (r.profile >= 0 && r.profile < static_cast<int>(h.size())) ? h[r.profile].jawDrop : 4.1f;
	}

	std::string faceKey(TESNPC* face);   // (below)
	extern double g_clock;   // (below)
	// z79: the Simple page's sliders over a head's own settings (each a share of what the head is tuned to)
	// z91: what does not depend on the head's shape is set once for every head (the shared settings, DeepFit.ini): his face's
	// reactions, the sounds, the extra push, swallows and gags, and the mouth after he pulls out
	void sharedOver(Config& c)
	{
		const Config& g = Config::get();
		if (&c == &g) return;
		c.faceReact = g.faceReact; c.faceEyes = g.faceEyes; c.faceBrows = g.faceBrows; c.faceGag = g.faceGag;
		c.soundGulp = g.soundGulp; c.soundGag = g.soundGag; c.soundGasp = g.soundGasp; c.soundOwnOnly = g.soundOwnOnly;
		c.extraPush = g.extraPush; c.extraDepth = g.extraDepth; c.extraChance = g.extraChance; c.extraHold = g.extraHold; c.extraSwell = g.extraSwell;
		c.gulpSize = g.gulpSize; c.gulpTime = g.gulpTime; c.gagJaw = g.gagJaw; c.gagSqueeze = g.gagSqueeze; c.gagTime = g.gagTime;
		c.autoGagGulp = g.autoGagGulp; c.autoDeep = g.autoDeep; c.autoGagSpeed = g.autoGagSpeed; c.autoGagCooldown = g.autoGagCooldown; c.autoGulpHold = g.autoGulpHold;
		c.recoverHold = g.recoverHold; c.recoverOpen = g.recoverOpen; c.recoverGulp = g.recoverGulp;
	}
	Config& simpleScaled(const Receiver& r, Config& src)
	{
		const auto& sk = DeepFit::Simple();
		// (z91: always through here now - the shared settings go over every head's)
		if (r.simpleBase != &src || r.simpleStamp != sk.stamp || g_clock - r.simpleAt > 1.0) {
			const auto& hp = Heads::All();
			const DeepFit::SimpleSet k = DeepFit::SimpleFor((r.profile >= 0 && r.profile < static_cast<int>(hp.size())) ? hp[r.profile].file : std::string());   // z80
			Config c = src;
			sharedOver(c);   // z91
			// z82: each slider moves its group of settings. Below 100% they go down towards 0 (0% = off); above 100% they go
			// up by a share of a typical amount (or of the head's own, if that is more) - so a head tuned to 0 (or a
			// setting the head leaves at 0) still answers the slider, and the Advanced settings stay the base it moves from
			auto mv = [](float& v, float s, float typical) { v = s <= 1.0f ? v * s : v + (s - 1.0f) * std::max(v, typical); };
			const float open = std::clamp(k.open, 0.25f, 4.0f);
			auto units = [&](float& u, float typical) { if (u < 0.05f) u = typical; u /= open; };   // a bigger share = a wider mouth for the same shaft
			units(c.jawUnits, 4.4f); units(c.widenUnits, 2.3f); units(c.lipUnits, 7.7f);
			if (c.morphMax <= 0.0f && open > 1.0f) c.morphMax = (open - 1.0f) * 100.0f;          // (a head with no room to open at all)
			// z83: the upper and the lower lip each on their own (how far each closes onto the shaft and how far it can move)
			mv(c.lipCloseMax, std::max(k.upper, k.lower), 4.0f);
			mv(c.upperLipClose, k.upper, 1.0f); mv(c.upperLipDown, k.upper, 0.4f); mv(c.upperLipMax, k.upper, 2.6f); mv(c.upperLipOnto, k.upper, 0.1f);
			mv(c.lowerLipClose, k.lower, 1.5f); mv(c.lowerLipUp, k.lower, 1.5f); mv(c.lowerLipMax, k.lower, 2.6f);
			mv(c.cornerClose, k.corners, 1.2f); mv(c.rigCornerGain, k.corners, 1.0f);             // corners
			if (c.cornerCloseMax >= 0.0f) mv(c.cornerCloseMax, k.corners, 1.5f);
			// (z89: the lip ring's squareness and spread taken out - the ring is retired (always off), they did nothing)
			// z85: heads fitted by their lip bones (no lip ring - the game's heads): the lower lip's sides pushed down with the jaw
			// and the rounding shape - without them the lips meet in a V
			mv(c.lowerLipRound, k.shape, 0.8f); mv(c.lipRound, k.shape, 0.3f); mv(c.mouthWideGain, k.shape, 1.0f);
			mv(c.upperLipFull, k.full, 0.3f); mv(c.lowerLipFull, k.full, 0.5f); mv(c.lipPress, k.full, 1.0f); mv(c.ringRoll, k.full, 1.0f);   // lip fullness (and turned out)
			mv(c.throatShapeGain, k.throat, 1.2f); mv(c.throatShapeMax, k.throat, 2.0f);          // throat bulge
			mv(c.lipDrag, k.motion, 0.5f); mv(c.upperLipDrag, k.motion, 0.25f); mv(c.lipWave, k.motion, 0.3f); mv(c.lipBounce, k.motion, 0.3f);   // z81: motion with each stroke
			mv(c.suckPulse, k.motion, 0.3f); mv(c.wrapDrag, k.motion, 0.2f); mv(c.wrapRipple, k.motion, 0.3f); mv(c.throatMotion, k.motion, 0.4f);
			mv(c.faceEyes, k.face, 0.15f); mv(c.faceBrows, k.face, 0.15f); mv(c.faceGag, k.face, 0.15f);   // face reactions
			mv(c.teethDown, k.inside, 0.9f); mv(c.teethBack, k.inside, 0.9f); mv(c.tonguePush, k.inside, 1.0f); mv(c.tongueLick, k.inside, 1.4f);   // inside of the mouth
			// z88: the Quick Tuning page's feature switches and big-partner stretch (every head)
			if (sk.throatOff) { c.throatShape = false; c.throatShapeGain = 0.0f; c.throatMotion = 0.0f; }
			if (sk.faceOff) c.faceReact = false;
			if (sk.soundsOff) c.soundGulp = c.soundGag = c.soundGasp = 0.0f;
			if (sk.big != 1.0f) {
				const float big = std::clamp(sk.big, 0.5f, 2.0f);
				c.jawFollowMax *= big;   // (z89: was the retired lip ring's jaw cap - a snout's lower jaw drops further instead)
				mv(c.lowerLipMax, big, 2.6f);
				c.wrapMaxPush *= big;
				if (c.morphMax > 0.0f) c.morphMax *= big >= 1.0f ? 1.0f + (big - 1.0f) * 0.5f : big;   // (past 100: the jaw opens on past its full shape)
			}
			r.simpleCfg = c;
			r.simpleBase = &src;
			r.simpleStamp = sk.stamp;
			r.simpleAt = g_clock;
		}
		return r.simpleCfg;
	}

	// 1.2.17q: Compare - the player's settings against an NPC's, and the ones that differ handed to the NPC half at a time until the
	// one that makes the difference is found (the Settings page's debug section). Asked from the menu, done on the game's thread
	struct CmpState
	{
		std::atomic<bool>                                on{ false };
		const Receiver*                                  target = nullptr;
		std::uint32_t                                    gen = 1;
		std::vector<std::pair<std::string, std::string>> donor;   // (the player's values)
		std::unordered_map<std::string, std::string>     mine;    // (the NPC's own, for the log)
		std::vector<std::string>                         cand, test;
		std::string                                      status, who;
		int                                              step = 0;
	};
	std::mutex       g_cmpMx;
	CmpState         g_cmp;
	std::atomic<int> g_cmpReq{ 0 };   // 1 start, 2 fixed, 3 not fixed, 4 stop
	Config&          cfgOfBase(const Receiver& r);
	Config& cfgOf(const Receiver& r)
	{
		Config& c = cfgOfBase(r);
		if (!g_cmp.on.load(std::memory_order_relaxed) || &r != g_cmp.target)
			return c;
		std::lock_guard l(g_cmpMx);
		if (!g_cmp.on || &r != g_cmp.target)
			return c;
		if (r.cmpGen != g_cmp.gen || r.cmpAt != g_clock) {
			r.cmpCfg = c;
			std::unordered_set<std::string> use(g_cmp.test.begin(), g_cmp.test.end());
			for (auto& [k, v] : g_cmp.donor)
				if (use.contains(k))
					r.cmpCfg.applyKey(k, v);
			r.cmpGen = g_cmp.gen;
			r.cmpAt = g_clock;
		}
		return r.cmpCfg;
	}
	Config& cfgOfBase(const Receiver& r)
	{
		// 1.2.7: his own settings over his head's (the Selected NPC page), looked up again only when any change
		if (!r.npcKey.empty()) {
			if (const std::uint32_t st = Heads::NpcStamp(); r.npcCfgAt != st) {
				r.npcCfg = Heads::NpcConfig(r.npcKey, r.profile);
				r.npcCfgAt = st;
			}
		}
		auto&   h = Heads::All();
		Config& base = (!r.npcKey.empty() && r.npcCfg) ? *r.npcCfg : (r.profile >= 0 && r.profile < static_cast<int>(h.size())) ? h[r.profile].cfg : Config::of(r.female);
		// 1.2.16: what was learned for this kind of shaft on his head, added over his settings (rebuilt every second at most)
		// (1.2.16: the shaping row for this kind of shaft - learned or set by hand on the Schlong shaping page - re-read when any row changes)
		if (!r.learnClass.empty() && r.learnStamp != Heads::ShapingStamp()) {
			r.learnStamp = Heads::ShapingStamp();
			std::string dom;
			float       share = 1.0f;
			r.learnNow = Heads::BlendedFor(static_cast<std::size_t>(std::max(r.profile, 0)), r.learnTall, g_clock - r.shapeAt < 5.0 ? r.shape : 0, dom, share);
			r.learnCfgAt = -1e9;
		}
		if (r.learnNow.set() && !(r.profile >= 0 && r.profile < static_cast<int>(h.size()) && h[r.profile].locked)) {
			if (r.learnBase != &base || g_clock - r.learnCfgAt > 1.0 || std::fabs(r.depthK - r.learnDeepAt) > 0.1f) {
				r.learnCfg = base;
				r.learnDeepAt = r.depthK;
				Heads::ApplyLearned(r.learnCfg, r.learnNow, r.depthK, !r.rig.empty());   // (the deep columns by how deep he is)
				r.learnBase = &base;
				r.learnCfgAt = g_clock;
			}
			return simpleScaled(r, r.learnCfg);
		}
		return simpleScaled(r, base);
	}

	struct ShaftVert
	{
		NiPoint3     skinPos;
		std::uint8_t bone[4];
		float        weight[4];
	};

	struct ShaftShape
	{
		NiPointer<BSGeometry>  geom;
		std::vector<ShaftVert> verts;
	};

	struct Partner
	{
		NiAVObject*             root = nullptr;
		std::vector<ShaftShape> shapes;
		float                   age = 0.0f;  // seconds since built
		std::uint64_t           sig = 0;     // z99i: what his body is made of when read (its pieces, their skins, hidden or not)
		float                   sigAge = 0.0f;
		std::vector<NiPoint3>   world;       // skinned this frame
		bool                    skinnedThisFrame = false;
		int                     looked = 0, genital = 0;  // last scan, for the log
		bool                    told = false;
		// 0.3.1: his schlong's bone line (base to tip) and its thickness. The mesh skinned on the CPU landed far from where
		// the schlong really is in some games (140 units off, so the mouth never found it): each frame the skinned points
		// are checked against the bone line, and when they are off the shaft is built round the bones instead
		std::vector<NiPointer<NiAVObject>> chain;
		// 0.4.7: a bone his mesh names but the game draws it with another one's transform (a creature's parts re-attached
		// to its skeleton) - read where it is drawn
		std::unordered_map<const NiAVObject*, const NiTransform*> drawnBy;
		int                     drawnOther = 0;
		float                   radius = 1.6f;
		int                     method = -1;   // 0 the mesh, 1 the bone line (last frame), for the log
		float                   meshOff = 0.0f;
		bool                    slot52 = false;    // 1.2.16c: his shaft's mesh is a schlong's own piece (an armour addon on body slot 52)
		NiAVObject*             slotRoot = nullptr;   // 1.2.16c: what he wears on body slot 52 (while he is read)
		bool                    anyMesh = false;   // 0.4.0: nothing recognisable - his whole mesh is read (only what reaches the lips counts)
		std::string             source;            // 0.4.0: how he was read, for the menu
		int                     kind = -1;         // 0.4.4: his schlong's shape, found by DeepFit itself (-1 not looked yet)
		std::string             kindWhy;
		float                   kindAge = 0.0f;
		// z43: the shaft wrap's tube - for each of his chain's bones (and his tip, in the last bone's space) the middle of his
		// shaft there, in that bone's own space, and its thickness (half across) - learned from his mesh as it is read
		std::vector<NiPoint3>   tubeLocal;
		std::vector<float>      tubeR;
		int                     tubeN = 0;
		bool                    tubeTold = false;
	};

	// his schlong's bones, base to tip
	// 0.4.0: every schlong bone chain DeepFit knows, base to tip (the skeleton rigs OStrands lists, as well as people's
	// and beast forms')
	const std::vector<std::vector<const char*>>& schlongChains()
	{
		static const std::vector<std::vector<const char*>> c{
			{ "NPC Genitals01 [Gen01]", "NPC Genitals02 [Gen02]", "NPC Genitals03 [Gen03]", "NPC Genitals04 [Gen04]", "NPC Genitals05 [Gen05]", "NPC Genitals06 [Gen06]" },
			{ "WWD 2", "WWD 3", "WWD 4", "WWD 5", "WWD 6", "WWD 7", "WWD 8", "WWD 9" },
			{ "VLDick02", "VLDick03", "VLDick04", "VLDick05", "VLDick06" },
			{ "BearD 4", "BearD 5", "BearD 6", "BearD 7", "BearD 8", "BearD 9" },
			{ "BoarDick01", "BoarDick02", "BoarDick03", "BoarDick04", "BoarDick05", "BoarDick06" },
			{ "CDmiddle 3", "CDPenis 1", "CDPenis 2", "CDPenis 3", "CDPenis 4", "CDPenis 5", "CDPenis 6", "CDPenis 7" },
			{ "CO 2", "CO 3", "CO 4", "CO 5", "CO 6", "CO 7", "CO 8", "CO 9" },
			{ "ElkD03", "ElkD04", "ElkD05", "ElkD06" },
			{ "DD 2", "DD 3", "DD 4", "DD 5", "DD 6" },
			{ "FD 2", "FD 3", "FD 4", "FD 5", "FD 6", "FD 7" },
			{ "GD 2", "GD 3", "GD 4", "GD 5", "GD 6", "GD 7" },
			{ "GS 2", "GS 3", "GS 4", "GS 5", "GS 6", "GS 7" },
			{ "Goat_Penis02", "Goat_Penis03", "Goat_Penis04", "Goat_Penis05", "Goat_Penis06" },
			{ "Horker_Penis02", "Horker_Penis03", "Horker_Penis04", "Horker_Penis05", "Horker_Penis06", "Horker_Penis07", "Horker_Penis08", "Horker_Penis09", "Horker_Penis10" },
			{ "HS 3", "HS 4", "HS 5", "HS 6", "HS 7" },
			{ "Mammoth Gen05", "Mammoth Gen06", "Mammoth Gen07", "Mammoth Gen08", "Mammoth Gen09", "Mammoth Gen10" },
			{ "RD Base", "RD 2", "RD 3", "RD 4", "RD 5" },
			{ "SCD 2", "SCD 3", "SCD 4", "SCD 5", "SCD 6", "SCD 7" },
			{ "SkeeverD 01", "SkeeverD 02", "SkeeverD 03", "SkeeverD 04", "SkeeverD 05", "SkeeverD 06", "SkeeverD 07" },
			{ "TD 2", "TD 3", "TD 4", "TD 5", "TD 6", "TD 7" }
		};
		return c;
	}

	// 0.4.0: a skeleton DeepFit does not know: its schlong bones guessed from their names ("...Penis..", "..Dick..",
	// "..Cock..", "Genital..", "Schlong..", "..Shaft..", "Knot..", or the short "XD 2" style many rigs use)
	bool guessGenital(std::string_view name)
	{
		std::string n(name);
		for (auto& c : n)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		for (const char* bad : { "scrot", "testic", "ball", "head", "hand", "pad", "shield", "beard", "braid", "sheath", "weapon", "magic", "camera" })
			if (n.find(bad) != std::string::npos)
				return false;
		for (const char* kw : { "penis", "dick", "cock", "genital", "schlong", "shaft", "phallus", "glans", "knot" })
			if (n.find(kw) != std::string::npos)
				return true;
		// "td 2", "scd 3", "skeeverd 01", "elkd03": letters ending in d, then a number
		std::size_t i = n.size();
		while (i > 0 && std::isdigit(static_cast<unsigned char>(n[i - 1])))
			--i;
		if (i == n.size() || n.size() - i > 2)
			return false;
		if (i > 0 && (n[i - 1] == ' ' || n[i - 1] == '_'))
			--i;
		if (i < 2 || n[i - 1] != 'd')
			return false;
		for (std::size_t k = 0; k + 1 < i; ++k)
			if (!std::isalpha(static_cast<unsigned char>(n[k])))
				return false;
		return i <= 9;
	}

	std::vector<NiPointer<NiAVObject>> guessChain(NiAVObject* root)
	{
		std::vector<NiPointer<NiAVObject>> best;
		std::function<void(NiAVObject*, bool)> walk = [&](NiAVObject* o, bool parentHit) {
			if (!o)
				return;
			const bool hit = !o->AsGeometry() && guessGenital(o->name.c_str() ? o->name.c_str() : "");
			if (hit && !parentHit) {   // the base of a chain: follow it down through children that are hits too
				std::vector<NiPointer<NiAVObject>> c;
				NiAVObject* cur = o;
				while (cur) {
					c.emplace_back(cur);
					NiAVObject* next = nullptr;
					if (auto* nd = cur->AsNode())
						for (auto& ch : nd->GetChildren())
							if (ch && !ch->AsGeometry() && guessGenital(ch->name.c_str() ? ch->name.c_str() : "")) { next = ch.get(); break; }
					cur = next;
				}
				if (c.size() > best.size())
					best = std::move(c);
			}
			if (auto* nd = o->AsNode())
				for (auto& ch : nd->GetChildren())
					if (ch)
						walk(ch.get(), hit);
		};
		walk(root, false);
		if (best.size() < 3)
			best.clear();
		return best;
	}

	std::vector<NiPointer<NiAVObject>> findChain(NiAVObject* root)
	{
		static const auto& kChains = schlongChains();
		std::vector<NiPointer<NiAVObject>> best;
		for (auto& names : kChains) {   // the beast chains win over the human bones a beast skeleton also carries (unused)
			std::vector<NiPointer<NiAVObject>> c;
			for (auto* n : names)
				if (auto* o = root->GetObjectByName(n))
					c.emplace_back(o);
			if (c.size() >= 3 && (best.empty() || names[0][0] != 'N'))
				best = std::move(c);
		}
		if (best.empty() && Config::get().guessRigs)   // 0.4.0: a skeleton it does not know
			best = guessChain(root);
		return best;
	}

	std::atomic<bool>                    g_capture{ false };   // 0.3.1: the menu waits for the Mega mouth key
	int                                  g_mods = 0;           // Shift 1 / Ctrl 2 / Alt 4 held now
	std::unordered_map<FormID, Receiver> g_receivers;
	bool g_anatomica = false;   // AnatomicaMenu.dll is installed
	// 0.6.9g: each fitted mouth's frame this frame, for other plugins (DeepFit_MouthFrame may be called from any thread)
	struct MouthFrame
	{
		NiPoint3 c, f, u;
		double   at = -1e9;
		// 1.2.16: for OStrands - his lips as they are (upper, lower, left and right corner), how open, how deep the shaft, how
		// well his lips seal on it (0-1, -1 not known), and when he last gagged / swallowed
		NiPoint3 lips[4];
		bool     lipsOk = false, inMouth = false;
		float    open = 0.0f, depth = 0.0f, seal = -1.0f;
		double   gagAt = -1e9, gulpAt = -1e9;
		double   popAt = -1e9;   // 1.2.16: a knot / flared head popped out of his lips
	};
	std::mutex                           g_mouthFrameLock;
	// 1.2.16d: how full OStrands says his mouth is (0-1.5) and when it said so - his cheeks fill with it
	std::unordered_map<RE::FormID, std::pair<float, double>> g_osMouthFull;
	std::unordered_map<FormID, MouthFrame> g_mouthFrames;
	std::mt19937                         g_rng{ std::random_device{}() };   // 0.4.4 (extra push, sounds)
	std::atomic<bool>                    g_gameLoading{ false };   // 0.6.9c: a save loading (see gameSettled; 1.1.1: declared here, TNG's asks use it)
	double                               g_loadedAt = -1e9;        // when the last save / new game finished loading (1.1.1: declared here)
	double                               g_loadScreenAt = -1e9;    // 1.1.1: the last frame a loading screen was up (doors, fast travel, saves)
	double                               g_clock = 0.0;   // 0.4.0: seconds since the game started (for gulps / gags)
	int scriptFunc(const char* cls, const char* name, std::uint32_t nargs, int argKind = 0);   // 1.1.1: see below
	using MfeeSetFn = void(RE::StaticFunctionTag*, RE::Actor*, RE::BSFixedString, std::int32_t, std::int32_t);   // 1.2.16z
	const std::function<MfeeSetFn>* mfeeDirect();                                                               // 1.2.16z: see below
	void mfeeSet(RE::BSScript::Internal::VirtualMachine* vm, RE::Actor* act, const char* name, std::int32_t v, std::int32_t lerp);   // 1.2.16z
	DeepFit::Preview                     g_preview;        // 0.4.0: the menu's test page
	std::unordered_map<FormID, Partner>  g_partners;

	// 0.6.9k: the partner's size (TNG's size category, asked once each) - a bigger one makes him gag and choke more often
	std::mutex                      g_sizeLock;
	std::unordered_map<FormID, int> g_giverSize;   // 0-4 TNG's XS..XL; -1 none / not TNG; -2 asked
	float giverLoad(FormID giver);
	void  askGiverSize(FormID giver);
	// 0.6.9k: More Nasty Critters (MoreNastyCritters.esp loaded) - what kind of creature a partner is, by his race's editor ID
	bool mncOn()
	{
		static int on = -1;
		if (on < 0)
			if (auto* dh = TESDataHandler::GetSingleton())
				on = (dh->LookupModByName("MoreNastyCritters.esp") || dh->LookupLoadedLightModByName("MoreNastyCritters.esp")) ? 1 : 0;
		return on == 1;
	}
	enum class Crit { None, Canine, Horse, Big, Small, Sabre, Bug, Dragon, Undead, Other };
	struct CritInfo
	{
		Crit        kind = Crit::None;
		const char* noun = "";
	};
	CritInfo critOfUncached(FormID giver);
	CritInfo critOf(FormID giver)   // 0.6.9l: remembered for each partner (asked several times a frame)
	{
		if (!giver || !mncOn())
			return {};
		static std::unordered_map<FormID, std::pair<CritInfo, const TESRace*>> cache;
		auto* a = TESForm::LookupByID<Actor>(giver);
		const TESRace* race = a ? a->GetRace() : nullptr;   // (a werewolf's race changes - looked at again then)
		if (auto it = cache.find(giver); it != cache.end() && it->second.second == race)
			return it->second.first;
		const CritInfo ci = critOfUncached(giver);
		cache[giver] = { ci, race };
		return ci;
	}
	CritInfo critOfUncached(FormID giver)
	{
		if (!giver || !mncOn())
			return {};
		auto* a = TESForm::LookupByID<Actor>(giver);
		auto* race = a ? a->GetRace() : nullptr;
		if (!race || !(race->HasKeywordString("ActorTypeCreature") || race->HasKeywordString("ActorTypeAnimal")))
			return {};
		std::string ed = race->GetFormEditorID() ? race->GetFormEditorID() : "";
		for (auto& c : ed)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (ed.find("werewolf") != std::string::npos || ed.find("werebear") != std::string::npos || ed.find("vampirelord") != std::string::npos)
			return {};
		static const std::pair<const char*, CritInfo> kTable[] = {
			{ "sabre", { Crit::Sabre, "sabre cat" } }, { "horse", { Crit::Horse, "stallion" } }, { "wolf", { Crit::Canine, "wolf" } },
			{ "dog", { Crit::Canine, "hound" } }, { "husky", { Crit::Canine, "hound" } }, { "hound", { Crit::Canine, "hound" } }, { "fox", { Crit::Small, "fox" } },
			{ "skeever", { Crit::Small, "skeever" } }, { "goat", { Crit::Small, "goat" } }, { "deer", { Crit::Small, "stag" } }, { "elk", { Crit::Small, "stag" } },
			{ "riekling", { Crit::Small, "riekling" } }, { "boar", { Crit::Other, "boar" } }, { "giant", { Crit::Big, "giant" } },
			{ "mammoth", { Crit::Big, "mammoth" } }, { "troll", { Crit::Big, "troll" } }, { "bear", { Crit::Big, "bear" } }, { "gargoyle", { Crit::Big, "gargoyle" } },
			{ "lurker", { Crit::Big, "lurker" } }, { "daedroth", { Crit::Big, "daedroth" } }, { "ogre", { Crit::Big, "ogre" } },
			{ "spider", { Crit::Bug, "spider" } }, { "chaurus", { Crit::Bug, "chaurus" } }, { "dragonpriest", { Crit::Undead, "dragon priest" } },
			{ "dragon", { Crit::Dragon, "dragon" } }, { "draugr", { Crit::Undead, "draugr" } }, { "skeleton", { Crit::Undead, "skeleton" } },
			{ "atronach", { Crit::Other, "atronach" } },
		};
		for (const auto& [w, ci] : kTable)
			if (ed.find(w) != std::string::npos)
				return ci;
		return { Crit::Other, "" };
	}
	bool partnerRadius(FormID giver, float& out);
	int   giverSizeCat(FormID giver)
	{
		if (!giver)
			return -1;
		{
			std::lock_guard lk(g_sizeLock);
			if (auto it = g_giverSize.find(giver); it != g_giverSize.end())
				return it->second >= 0 ? it->second : -1;
		}
		askGiverSize(giver);
		return -1;
	}
	float sizeChance(FormID giver)   // the chances times this
	{
		const auto& cfg = Config::get();
		if (!cfg.chanceBySize || !giver)
			return 1.0f;
		static const float kCat[5] = { 0.2f, 0.5f, 1.0f, 1.5f, 2.0f };
		int cat = giverSizeCat(giver);
		if (cfg.critMeasure && critOf(giver).kind != Crit::None) {   // 0.6.9k: a creature - from the shaft DeepFit reads
			float rad = 0.0f;
			if (partnerRadius(giver, rad))
				cat = rad < 1.0f ? 0 : rad < 1.3f ? 1 : rad < 1.75f ? 2 : rad < 2.3f ? 3 : 4;
		}
		float     k = cat >= 0 ? kCat[cat] : (giverLoad(giver) > 1.5f ? 2.0f : 1.0f);   // a beast: as big as XL
		return std::max(0.05f, 1.0f + (k - 1.0f) * cfg.sizeChanceK);
	}
	std::string sizeWord(FormID giver)
	{
		static const char* const kW[5] = { "small", "modest", "", "large", "huge" };
		int cat = giverSizeCat(giver);
		if (Config::get().critMeasure && critOf(giver).kind != Crit::None) {   // 0.6.9k
			float rad = 0.0f;
			if (partnerRadius(giver, rad))
				cat = rad < 1.0f ? 0 : rad < 1.3f ? 1 : rad < 1.75f ? 2 : rad < 2.3f ? 3 : 4;
		}
		if (cat >= 0)
			return kW[cat];
		return giverLoad(giver) > 1.5f ? "monstrous" : "";
	}
	std::string nameOf(Actor* a, const char* none = "someone")
	{
		const char* n = a ? a->GetDisplayFullName() : nullptr;
		return n && *n ? n : none;
	}
	std::string giverName(FormID giver)
	{
		auto* g = giver ? TESForm::LookupByID<Actor>(giver) : nullptr;
		if (const auto ci = critOf(giver); ci.kind != Crit::None && *ci.noun && Config::get().critNames)   // 0.6.9k: "the stallion"
			return std::string("the ") + ci.noun;
		return g ? nameOf(g) : "his partner";
	}
	std::string shaftOf(FormID giver)   // "Ulfric's large cock" / "the stallion's huge flared cock"
	{
		auto*             g = giver ? TESForm::LookupByID<Actor>(giver) : nullptr;
		const std::string w = sizeWord(giver);
		const auto        ci = critOf(giver);
		const char*       shape = !Config::get().critNames ? "" : ci.kind == Crit::Horse ? "flared " : ci.kind == Crit::Canine ? "knotted " :
		                                                    ci.kind == Crit::Sabre ? "barbed " : ci.kind == Crit::Dragon ? "ridged " : "";
		return (g ? giverName(giver) + "'s " : std::string("a ")) + (w.empty() ? "" : w + " ") + shape + "cock";
	}
	// a DeepFitSN_* mod event: sender = whose mouth it is, strArg = what happened (a plain sentence), numArg = how much
	void snSend(const char* a_name, Actor* a_who, const std::string& a_text, float a_num = 1.0f)
	{
		if (!Config::get().snEvents || !a_who)
			return;
		std::string text = a_text;
		// (the sentences say "his"). 1.2.4: a woman by her record, or by her face - a woman's face on a record set to male
		// (a futa or sex-swap mod) is told as "her" too; and "he" becomes "she"
		bool female = false;
		if (auto* b = a_who->GetActorBase()) {
			female = b->GetSex() == SEX::kFemale;
			if (auto* hp = b->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace))
				if (hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale))
					female = true;
		}
		if (female)
			for (auto [from, to] : { std::pair{ " his ", " her " }, std::pair{ " him", " her" }, std::pair{ " he ", " she " } })
				for (std::size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += std::strlen(to))
					text.replace(at, std::strlen(from), to);
		if (auto* src = SKSE::GetModCallbackEventSource()) {
			SKSE::ModCallbackEvent ev{ a_name, text.c_str(), a_num, a_who };
			src->SendEvent(&ev);
		}
		if (Config::get().debugLog)
			logs::info("DeepFit: {} - {}", a_name, text);   // 1.2.4: as sent (it logged the "his" sentence before the swap)
	}

	// 1.2.16b: DeepFitSN_Depth - how deep he took it this go (see where it is told)
	void tellGo(Receiver& rr, Actor* recv)
	{
		Receiver* r = &rr;
				const float k = r->goDeep;
				const std::string who = nameOf(recv), what = shaftOf(r->giver);
				std::string s = k < 0.3f ? std::format("{} keeps {} shallow, only the head between his lips", who, what) :
				                k < 0.6f ? std::format("{} takes {} about halfway into his mouth", who, what) :
				                k < 0.85f ? std::format("{} takes {} deep, into his throat", who, what) :
				                            std::format("{} takes {} all the way down his throat", who, what);
				// 1.2.16b: his lips stretched wide round it (was its own event, every 2 minutes)
				if (r->goStretch == 2)
					s += std::format(", his lips stretched wide round {}'s knot", giverName(r->giver));
				else if (r->goStretch == 1)
					s += ", his lips stretched wide round it";
				if (r->goGags >= 5)
					s += std::string(r->goStretch ? " and" : ",") + " gagging on it again and again";
				else if (r->goGags >= 2)
					s += std::string(r->goStretch ? " and" : ",") + " gagging on it";
				snSend("DeepFitSN_Depth", recv, s + ".", k);
	}

	// 0.6.5: who is in an OStim / SexLab scene - only they are fitted (SceneOnly)
	TESFaction*                        g_sceneFac[4]{};
	double                             g_sceneFacAt = -1e9;
	std::unordered_map<FormID, double> g_sceneSeen;   // when each was last seen in one
	bool inSexScene(Actor* a)
	{
		if (!a)
			return false;
		bool any = false;
		for (auto* f : g_sceneFac)
			any |= f != nullptr;
		if (!any && g_clock - g_sceneFacAt > 10.0) {   // (again later: looked up before the game's data was there)
			g_sceneFacAt = g_clock;
			if (auto* dh = TESDataHandler::GetSingleton()) {
				g_sceneFac[0] = dh->LookupForm<TESFaction>(0xD93, "OStim.esp");     // OStimExcitementFaction (everyone in a scene)
				g_sceneFac[1] = dh->LookupForm<TESFaction>(0xEA7, "OStim.esp");     // OStimAnyOralActorFaction
				g_sceneFac[2] = dh->LookupForm<TESFaction>(0xEA8, "OStim.esp");     // OStimAnyOralTargetFaction
				g_sceneFac[3] = dh->LookupForm<TESFaction>(0xE50F, "SexLab.esm");   // SexLabAnimatingFaction
				static bool told = false;
				if (!told && (g_sceneFac[0] || g_sceneFac[3])) {
					told = true;
					logs::info("DeepFit: scenes are read from{}{}", g_sceneFac[0] ? " OStim" : "", g_sceneFac[3] ? " SexLab" : "");
				} else if (!told && g_clock > 60.0) {
					told = true;
					logs::warn("DeepFit: neither OStim nor SexLab found - with \"Only in OStim / SexLab scenes\" on, no mouth is fitted");
				}
			}
		}
		for (int i = 0; i < 4; ++i) {
			auto* f = g_sceneFac[i];
			if (!f || !a->IsInFaction(f))
				continue;
			if (i != 3)
				return true;
			// 1.2.6: SexLab's faction alone is not trusted - a scene that ended badly can leave an actor in it for good (Frem
			// Skodlig: his "hide in scenes" beard stayed hidden). He also has to be in one of SexLab's running thread quests
			// (an alias of a SexLab.esm quest that is running) - read off his own extra data, only for actors in that faction
			if (auto* xa = a->extraList.GetByType<ExtraAliasInstanceArray>()) {
				BSReadLockGuard lk(xa->lock);
				for (auto* d : xa->aliases)
					if (d && d->quest && d->quest->IsRunning())
						if (auto* file = d->quest->GetFile(0); file && std::string_view(file->GetFilename()) == "SexLab.esm") {
							// (its thread quests, SexLabThread00-14 - not SexLab's other quests, where the player has an alias)
							const char* ed = d->quest->GetFormEditorID();
							if (!ed || !*ed || std::string_view(ed).starts_with("SexLabThread"))
								return true;
						}
			}
		}
		return false;
	}
	// 0.4.5: his schlong's bones as they were at the start of this frame - last frame's final pose, after PPA bent it into
	// the mouth (PPA does that in its own late hook, after DeepFit had read the animation's pose: a canine aimed into his
	// mouth on screen was read 25 units off and the mouth never opened)
	std::unordered_map<const NiAVObject*, NiTransform> g_snap;
	bool                                               g_useSnap = false;
	std::unordered_map<const NiTransform*, NiTransform> g_snapT;   // 0.4.7: the same, by the transform the game draws with
	const NiTransform& tOf(const NiTransform* t)
	{
		if (g_useSnap) {
			auto it = g_snapT.find(t);
			if (it != g_snapT.end())
				return it->second;
		}
		return *t;
	}
	const NiTransform& wOf(const NiAVObject* o)
	{
		if (g_useSnap) {
			auto it = g_snap.find(o);
			if (it != g_snap.end())
				return it->second;
		}
		return o->world;
	}
	// a partner's bone as the game draws it (its own transform, or the one its mesh is drawn with), as the last frame ended
	const NiTransform& wP(const Partner& p, const NiAVObject* o)
	{
		auto it = p.drawnBy.find(o);
		return it != p.drawnBy.end() ? tOf(it->second) : wOf(o);
	}
	float                                g_logTimer = 0.0f;

	// ------------------------------------------------------------------ small helpers

	inline float dot(const NiPoint3& a, const NiPoint3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	inline float len(const NiPoint3& a) { return std::sqrt(dot(a, a)); }
	inline NiPoint3 norm(const NiPoint3& a)
	{
		float l = len(a);
		return l > 1e-6f ? NiPoint3(a.x / l, a.y / l, a.z / l) : NiPoint3(0, 0, 0);
	}

	float half2float(std::uint16_t h)
	{
		std::uint32_t s = (h >> 15) & 1, e = (h >> 10) & 0x1f, m = h & 0x3ff;
		float         v;
		if (e == 0)
			v = std::ldexp(static_cast<float>(m), -24);
		else if (e == 31)
			v = m ? NAN : INFINITY;
		else
			v = std::ldexp(static_cast<float>(m | 0x400), static_cast<int>(e) - 25);
		return s ? -v : v;
	}

	bool endsWith(const std::string_view s, const std::string_view suf)
	{
		return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
	}

	// "Upper Lip Center" or "<prefix> Upper Lip Center", but never "... Pre Upper Lip Center"
	int matchSpec(const char* name, const std::vector<HeadSpec>& specs)
	{
		if (!name)
			return -1;
		std::string_view n(name);
		for (int i = 0; i < static_cast<int>(specs.size()); ++i) {
			std::string_view suf(specs[i].name);
			if (n == suf)
				return i;
			if (n.size() > suf.size() && endsWith(n, suf) && n[n.size() - suf.size() - 1] == ' ') {
				std::string_view before = n.substr(0, n.size() - suf.size() - 1);
				// 1.2.11: nor DeepFit's maw's own bones ("DF Rim Upper Lip Center", and a physics mod's renamed copies of them)
				// - taken for his lips, his lips were never moved and his mouth was read 40-60 units off (a tester's maw)
				if (!endsWith(before, "Pre") && !endsWith(before, "DF Rim") && !endsWith(before, "DF Mouth"))
					return i;
			}
		}
		return -1;
	}

	bool knownSchlongBone(std::string_view n)   // 0.4.0: one of the rigs DeepFit knows
	{
		if (n.find("NPC Genitals0") != std::string_view::npos)
			return true;
		static const std::unordered_set<std::string_view> kAll = [] {
			std::unordered_set<std::string_view> s;
			for (auto& ch : schlongChains())
				for (auto* b : ch)
					s.insert(b);
			return s;
		}();
		return kAll.contains(n);
	}

	bool isGenitalBone(const char* name)
	{
		if (!name)
			return false;
		std::string_view n(name);
		// "NPC Genitals01 [Gen01]" ... "NPC Genitals06 [Gen06]"; 0.3.1: a werewolf's (WWD 2-9), a Vampire Lord's (VLDick02-06)
		// and a werebear's (BearD 4-9) hang on their own bones
		if (n.find("Scrotum") != std::string_view::npos)
			return false;
		return knownSchlongBone(n) || (Config::get().guessRigs && guessGenital(n));   // 0.4.0: guessed by name
	}

	template <class F>
	void traverse(NiAVObject* obj, F&& f)
	{
		if (!obj)
			return;
		f(obj);
		if (auto node = obj->AsNode()) {
			for (auto& child : node->GetChildren()) {
				if (child)
					traverse(child.get(), f);
			}
		}
	}

	// ------------------------------------------------------------------ receiver cache

	// 0.6.5: a skin's bone list read under a guard - a mesh being swapped (an outfit or item put on or taken off, a face
	// rebuilt) can be read while the game is replacing it, its bone slots then pointing at freed memory: a tester's game
	// closed reading a lip bone's name through one (access violation, outside any scene)
	int readSkinBones(NiSkinInstance* si, NiAVObject** out, int cap)
	{
		__try {
			if (!si || !si->bones || !si->skinData)
				return 0;
			const std::uint32_t nb = si->skinData->bones;
			int                 n = 0;
			for (std::uint32_t i = 0; i < nb && n < cap; ++i)
				if (auto* b = si->bones[i])
					out[n++] = b;
			return n;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return 0;
		}
	}

	int matchSpecGuarded(const NiAVObject* o, const std::vector<HeadSpec>& specs)   // 0.6.5: see above
	{
		__try {
			return o ? matchSpec(o->name.c_str(), specs) : -1;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return -1;
		}
	}

	// 0.6.5: his face's meshes only (where the lip bones are) - not every item he wears
	NiAVObject* faceRoot(NiAVObject* root)
	{
		if (!root)
			return nullptr;
		if (auto* f = root->GetObjectByName("BSFaceGenNiNodeSkinned"))
			return f;
		return root;
	}

	// 0.4.9: every bone a mesh of his is skinned to now. A rebuilt face can leave old copies of his lip bones hung on his
	// skeleton - they still move with his head, but his face is no longer drawn with them: a canine scene read his mouth
	// ~24 units off his lips (under his chin) until "Refresh my head", and the mouth never opened
	void skinnedBones(NiAVObject* root, std::unordered_set<const NiAVObject*>& out)
	{
		static thread_local std::vector<NiAVObject*> buf(1024);
		traverse(faceRoot(root), [&](NiAVObject* o) {
			auto* g = o ? o->AsGeometry() : nullptr;
			if (!g || !o->parent)   // 0.6.5: not one being taken off
				return;
			const int n = readSkinBones(g->GetGeometryRuntimeData().skinInstance.get(), buf.data(), static_cast<int>(buf.size()));
			for (int i = 0; i < n; ++i)
				out.insert(buf[i]);
		});
	}

	// 1.2.16: the bones his FACE is drawn with (his head mesh alone, once read) - all his face's parts together also held a
	// beard's (or hair's) own physics copies of his lip bones: DeepFit kept driving a beard's copy of his upper lip, his face's
	// upper lip never moved (the inside of his mouth, on DeepFit's own nodes, did). Not read yet: every part, as before.
	void faceSkinBones(const Receiver& r, NiAVObject* root, std::unordered_set<const NiAVObject*>& out)
	{
		// (found again each time - the face mesh DeepFit read can be an old one after his face is rebuilt, still on the old
		// copies: the biggest mesh on his face skinned to an upper lip bone is his head - a beard has a few hundred vertices)
		static thread_local std::vector<NiAVObject*> buf(1024);
		BSGeometry*  best = nullptr;
		std::uint32_t bestN = 0;
		traverse(faceRoot(root), [&](NiAVObject* o) {
			auto* g = o ? o->AsGeometry() : nullptr;
			if (!g || !o->parent)
				return;
			auto*     si = g->GetGeometryRuntimeData().skinInstance.get();
			auto*     sp = si ? si->skinPartition.get() : nullptr;
			const int n = readSkinBones(si, buf.data(), static_cast<int>(buf.size()));
			bool      lip = false;
			for (int k = 0; k < n && !lip; ++k)
				lip = buf[k] && matchSpecGuarded(buf[k], r.specs) == kUpperCenter;
			if (lip && sp && sp->vertexCount > bestN) {
				bestN = sp->vertexCount;
				best = g;
			}
		});
		if (best) {
			const int n = readSkinBones(best->GetGeometryRuntimeData().skinInstance.get(), buf.data(), static_cast<int>(buf.size()));
			for (int k = 0; k < n; ++k)
				out.insert(buf[k]);
			return;
		}
		skinnedBones(root, out);
	}
	// 1.2.16c: never a child. The game's own child flag is not enough: child mods' races (a tester's SkyChild) leave it off,
	// and those actors were given head profiles. Also a race whose editor ID says "child", or a face mesh in a "child"
	// folder or file. Erring on the safe side - an adult race named so is left alone too.
	bool hasChildWord(const char* s)
	{
		if (!s)
			return false;
		std::string t(s);
		for (auto& c : t)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return t.find("child") != std::string::npos;
	}
	bool isChildActor(Actor* a)
	{
		if (!a)
			return false;
		if (a->IsChild())
			return true;
		bool child = false;
		if (auto* r = a->GetRace())
			child = r->data.flags.any(RE::RACE_DATA::Flag::kChild) || hasChildWord(r->GetFormEditorID());
		if (!child)
			if (auto* b = a->GetActorBase()) {
				if (auto* f = b->GetRootFaceNPC(); f && f->GetRace())
					child = f->GetRace()->data.flags.any(RE::RACE_DATA::Flag::kChild) || hasChildWord(f->GetRace()->GetFormEditorID());
				if (!child)
					if (auto* hp = b->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace))
						child = hasChildWord(hp->GetModel());
			}
		if (child && Config::get().debugLog) {
			static std::unordered_set<FormID> told;
			if (told.insert(a->GetFormID()).second)
				logs::info("DeepFit: {:08X} ({}) is a child - DeepFit leaves it alone", a->GetFormID(), a->GetDisplayFullName());
		}
		return child;
	}

	Receiver* getReceiver(Actor* actor, float delta)
	{
		if (!actor || isChildActor(actor))   // 1.2.5: never a child - whatever head or scene (1.2.16c: by race and face too)
			return nullptr;
		if (actor->IsDead())   // 1.2.16: a dead actor is given back and left alone (dfDeadPass)
			return nullptr;
		auto* root = actor->Get3D(false);
		if (!root)
			return nullptr;
		auto& r = g_receivers[actor->GetFormID()];
		// z69: his face head part now - a race or head changed in RaceMenu keeps the same body, and the lip bones DeepFit made
		// for the game's own head stayed on his head bone, so he kept the old head's profile: the High Poly Argonian's face
		// was driven through the vanilla head's rig and its jaw tore away
		const void* faceHpNow = nullptr;
		if (auto* b = actor->GetActorBase())
			faceHpNow = b->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace);
		if (r.root == root && r.found > 0 && r.headsGen == Heads::Generation() && r.faceHp == faceHpNow) {   // 0.4.6: head files reloaded = look again
			// 0.3.2: the face can be rebuilt under the same body (a face paint / overlay change, an expression mod): the lip
			// bones we kept are then the old, detached ones - frozen where the face once was, ~500 units off in the log -
			// so the mouth never met the shaft. Still on his head, near it? Then keep them, else look them up again.
			auto& up = r.bones[kUpperCenter];
			const bool live = r.head && r.head->parent && up.valid && up.node && up.node->parent && up.node->parent == up.parent.get() &&
			                  len(up.node->world.translate - r.head->world.translate) < 40.0f;
			bool stale = false;
			// 0.6.5: only in a scene (or the test page) - outside one his mouth is not fitted, and the check is done again
			// on the scene's first frame
			// (1.2.10: every 0.15 s, was 0.5 - a physics mod's new copies of the bones went undriven until it was seen)
			if (live && (r.inScene || g_preview.on) && g_clock - r.skinCheckAt > 0.15) {   // 0.4.9: still the lip bones his face is drawn with?
				r.skinCheckAt = g_clock;
				std::unordered_set<const NiAVObject*> skin;
				faceSkinBones(r, root, skin);
				bool anyLip = false;
				for (auto* b : skin)
					if (b && matchSpecGuarded(b, r.specs) == kUpperCenter) {
						anyLip = true;
						break;
					}
				stale = anyLip && !skin.contains(up.node.get());
			}
			if (live && !stale)
				return &r;
			// 1.2.7: his face is now drawn with other copies of the same mouth bones (a physics mod such as SMP makes its
			// own renamed copies of a head's bones, and can make them again and again): the bones DeepFit drives are
			// switched to the ones the face is drawn with, in place - not the whole mouth found again. That rebuild re-did
			// his mouth part every time, the copies were made again, and his mouth flickered (Hroldar: every second)
			if (live && stale && r.rig.empty()) {
				std::unordered_set<const NiAVObject*> skin;
				faceSkinBones(r, root, skin);
				int swapped = 0;
				for (int i = 0; i < r.nspecs(); ++i) {
					auto& b = r.bones[i];
					if (!b.valid || !b.node || skin.contains(b.node.get()))
						continue;
					NiAVObject* now = nullptr;
					for (auto* o : skin)
						if (o && o->parent && matchSpecGuarded(o, r.specs) == i) {
							now = const_cast<NiAVObject*>(o);
							break;
						}
					if (!now)
						continue;
					// 1.2.10: carried over as it is - the new copy takes the same offset from its own rest at once, and the fit
					// goes on from where it was (it restarted from rest: the lips jumped back each time the copies were made)
					const NiPoint3 off = b.node->local.translate - b.restLocal;
					b.node->local.translate = b.restLocal;   // (the copy no longer drawn: put back where it was)
					if (!b.mirror) {   // 1.2.17o: (the first bone kept, moved with the copy - other pieces may still be drawn with it)
						b.mirror = b.node;
						b.mirrorRest = b.restLocal;
					}
					b.node = NiPointer<NiAVObject>(now);
					b.parent = NiPointer<NiNode>(now->parent);
					b.restLocal = now->local.translate;
					now->local.translate = b.restLocal + off;
					++swapped;
				}
				if (swapped > 0 && skin.contains(r.bones[kUpperCenter].node.get())) {
					static std::unordered_map<FormID, int> told;
					if (Config::get().debugLog && told[actor->GetFormID()]++ < 3)
						logs::info("DeepFit: {:08X}'s face is drawn with other copies of its mouth bones ({}, {} bones) - DeepFit moves those now",
							actor->GetFormID(), r.bones[kUpperCenter].node->name.c_str(), swapped);
					return &r;
				}
			}
			if (Config::get().debugLog && stale)
				logs::info("DeepFit: {:08X}'s face is drawn with other lip bones than DeepFit had - finding them again", actor->GetFormID());
			else if (Config::get().debugLog)
				logs::info("DeepFit: {:08X}'s face was rebuilt - finding the mouth bones again", actor->GetFormID());
			r.found = 0;
			r.checked = false;
		}
		if (r.root == root && r.found == 0 && r.checked && r.headsGen == Heads::Generation()) {
			// the facegen head attaches a little after the body 3D: keep looking every 2 s
			r.retry -= delta;
			if (r.retry > 0.0f)
				return nullptr;
		}

		// (re)build - 0.4.7: his face rebuilt under the same body (often in a scene) keeps where his mouth was, instead of
		// snapping shut and easing open again (the chin jittered every few seconds)
		float keepMorph[kMorphs];
		std::copy(std::begin(r.morph), std::end(r.morph), keepMorph);
		const bool keep = r.root == root;
		// 1.2.16c: and the go SkyrimNet is told about (DeepFitSN_Depth) - his face is rebuilt as a scene ends (he is
		// dressed again), within the 3 seconds the go waited to be told, and the go was wiped: it was never sent
		const double kGoAt = r.goAt, kGoToldAt = r.goToldAt, kLeftAt = r.leftAt;
		const float  kGoDeep = r.goDeep;
		const int    kGoGags = r.goGags, kGoStretch = r.goStretch;
		const bool   kGoIn = r.goIn, kWasIn = r.wasIn;
		const FormID kGiver = r.giver;
		r = Receiver{};
		if (keep)
			std::copy(std::begin(keepMorph), std::end(keepMorph), r.morph);
		r.goAt = kGoAt; r.goToldAt = kGoToldAt; r.leftAt = kLeftAt; r.goDeep = kGoDeep; r.goGags = kGoGags;
		r.goStretch = kGoStretch; r.goIn = kGoIn; r.wasIn = kWasIn; r.giver = kGiver;
		r.root = root;
		r.actor = actor->GetHandle();
		r.checked = true;
		r.retry = 2.0f;
		auto headObj = root->GetObjectByName("NPC Head [Head]");
		if (!headObj) {
			if (Config::get().debugLog && actor->IsPlayerRef())
				logs::info("DeepFit: player 3D has no 'NPC Head [Head]' node yet");
			return nullptr;
		}
		r.head = NiPointer<NiAVObject>(headObj);
		if (auto* mg = root->GetObjectByName("NPC Head MagicNode [Hmag]"))
			r.hmag = NiPointer<NiAVObject>(mg);
		// 0.4.6: his head profile (by his face mesh, then his race) and the bones it has
		r.headsGen = Heads::Generation();
		{
			std::string race, mesh;
			bool        fem = false;
			if (auto* rc = actor->GetRace(); rc && rc->GetFormEditorID())
				race = rc->GetFormEditorID();
			if (auto* base = actor->GetActorBase()) {
				fem = base->GetSex() == SEX::kFemale;
				if (auto* hp = base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace); hp && hp->GetModel()) {
					mesh = hp->GetModel();
					// 1.2.4: a woman's face (a women-only head part) on a record set to male - a futa or sex-swap mod - is fitted
					// as the woman's head it is (it matched no profile: the women's ones skipped her)
					if (hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale))
						fem = true;
				}
			}
			r.profile = Heads::Find(race, mesh, fem);
			r.mouthSquint = -1;   // 1.2.12 (looked at again: his face may have changed)
			r.faceHp = faceHpNow;
			r.npcKey.clear();   // 1.2.7
			r.npcCfgAt = 0;
			if (auto* base = actor->GetActorBase(); base && !actor->IsPlayerRef())
				if (auto* face = base->GetRootFaceNPC())
					r.npcKey = faceKey(face);
			Heads::NoteSeen(mesh);   // 1.2.1: the menu's custom-head finder marks the heads seen in game
			r.specs = specsFor(r.profile);
			static std::unordered_set<FormID> told;   // once per actor, not on every 2 s retry of a head without the bones
			if ((r.profile >= 0 || Config::get().debugLog) && told.insert(actor->GetFormID()).second)
				logs::info("DeepFit: {:08X} race {} head {} - {}", actor->GetFormID(), race, mesh,
					r.profile >= 0 ? "head profile \"" + Heads::All()[r.profile].name + "\"" : std::string("DeepFit's own bones"));
		}
		std::unordered_set<const NiAVObject*> skin;   // 0.4.9: a copy his face is skinned to beats one it is not
		faceSkinBones(r, root, skin);
		// 1.2.2: a head profile with a [Rig] (the game's own heads) always uses DeepFit's own bones. Looking for real ones
		// found DeepFit's leftovers after his face was rebuilt (RaceMenu, the maw, a reload): last time's rig nodes, or the
		// "DF Rim ..." nodes of DeepFit's own mouth - taken for his lip bones, no rig was made and his face never moved
		bool useRig = r.profile >= 0 && !Heads::All()[r.profile].rig.empty();
		// 1.2.4: ... except a supported head copy's rig (added in the menu or by DeepFit) on a face that has the mouth bones
		// itself now - its mod or a patch added them: the real ones (skinned to - never DeepFit's own rig nodes) win
		if (useRig && Heads::All()[r.profile].custom && !Heads::All()[r.profile].rigTri.empty()) {
			const auto& hp = Heads::All()[r.profile];
			bool        real = false;
			traverse(root, [&](NiAVObject* o) {
				if (!real && o && o->name.c_str() && skin.contains(o))
					for (const auto& rb : hp.rig)
						if (rb.name == o->name.c_str()) {
							real = true;
							break;
						}
			});
			if (real) {
				useRig = false;
				static std::unordered_set<FormID> toldReal;
				if (toldReal.insert(actor->GetFormID()).second)
					logs::info("DeepFit: {:08X} - its face has its own mouth bones now: they are used, not the rig of \"{}\" (set aside at the next game start)",
						actor->GetFormID(), hp.name);
			}
		}
		traverse(root, [&](NiAVObject* o) {
			if (useRig || !o->name.c_str() || std::string_view(o->name.c_str()).starts_with("DF "))
				return;
			int i = matchSpec(o->name.c_str(), r.specs);
			if (i < 0 || !o->parent)
				return;
			auto& b = r.bones[i];
			if (b.valid) {   // first match wins - unless only this one is drawn with
				if (skin.contains(b.node.get()) || !skin.contains(o))
					return;
			} else
				++r.found;
			b.node = NiPointer<NiAVObject>(o);
			b.parent = NiPointer<NiNode>(o->parent);
			b.restLocal = o->local.translate;
			b.cur = 0.0f;
			b.valid = true;
		});
		// 1.1: no lip bones, but a head profile with a [Rig] (the game's own heads): DeepFit makes the bones itself on his head
		// bone, where the matching High Poly Head has them, and the fitting moves them as it moves any lip bones. Nothing is
		// skinned to them: the face follows them through the rig morphs in its DeepFit .tri (see sendMorphs)
		r.rig.clear();
		if (useRig) {
			const auto& hp = Heads::All()[r.profile];
			if (auto* headNode = r.head->AsNode()) {
				for (const auto& rb : hp.rig) {
					NiPointer<NiNode> n;
					for (auto& ch : headNode->GetChildren())   // (again after a rebuild: the one already there)
						if (ch && ch->name.c_str() && rb.name == ch->name.c_str() && ch->AsNode())
							n = NiPointer<NiNode>(ch->AsNode());
					if (!n) {
						n = NiPointer<NiNode>(NiNode::Create(0));
						n->name = rb.name.c_str();
						headNode->AttachChild(n.get(), true);
					}
					n->local = NiTransform();
					n->local.translate = NiPoint3(rb.at[0], rb.at[1], rb.at[2]);
					n->world = r.head->world * n->local;
					Receiver::RigNode rn;
					rn.node = n;
					rn.rest = n->local.translate;
					rn.corner = rb.name.find("Corner") != std::string::npos;   // 1.2.14
					r.rig.push_back(rn);
					const int i = matchSpec(rb.name.c_str(), r.specs);
					if (i < 0)
						continue;
					auto& b = r.bones[i];
					if (!b.valid)
						++r.found;
					b.node = NiPointer<NiAVObject>(n.get());
					b.parent = NiPointer<NiNode>(headNode);
					b.restLocal = n->local.translate;
					b.cur = 0.0f;
					b.valid = true;
				}
				r.rigUnits = hp.rigUnits;
				if (r.bones[kUpperCenter].valid && r.bones[kBottomCenter].valid)
					logs::info("DeepFit: receiver {:08X} - its head has no mouth bones: DeepFit's own {} ({}), moved through its rig morphs",
						actor->GetFormID(), r.rig.size(), hp.name);
			}
		}
		// 0.5.5: no lip bones, but a head profile that opens it with a skeleton jaw bone (a werewolf's): DeepFit's own two
		// markers where its lips are, so the shaft is measured at its mouth, and the jaw bone turned open
		if ((!r.bones[kUpperCenter].valid || !r.bones[kBottomCenter].valid) && r.profile >= 0) {
			const auto& hp = Heads::All()[r.profile];
			auto*       headNode = r.head->AsNode();
			auto*       jaw = hp.jawBone.empty() ? nullptr : root->GetObjectByName(hp.jawBone.c_str());
			if (hp.hasLips && headNode && jaw) {
				const float* at[2] = { hp.upperLipAt, hp.lowerLipAt };
				const int    idx[2] = { kUpperCenter, kBottomCenter };
				for (int k = 0; k < 2; ++k) {
					const char* nm = k ? "DF Lower Lip Marker" : "DF Upper Lip Marker";
					NiPointer<NiNode> n;
					for (auto& ch : headNode->GetChildren())   // (again after a rebuild: the one already there)
						if (ch && ch->name.c_str() && std::strcmp(ch->name.c_str(), nm) == 0 && ch->AsNode())
							n = NiPointer<NiNode>(ch->AsNode());
					if (!n) {
						n = NiPointer<NiNode>(NiNode::Create(0));
						n->name = nm;
						headNode->AttachChild(n.get(), true);
					}
					n->local = NiTransform();
					n->local.translate = NiPoint3(at[k][0], at[k][1], at[k][2]);
					n->world = r.head->world * n->local;
					r.virtLips[k] = n;
					auto& b = r.bones[idx[k]];
					b.node = NiPointer<NiAVObject>(n.get());
					b.parent = NiPointer<NiNode>(headNode);
					b.restLocal = n->local.translate;
					b.cur = 0.0f;
					b.valid = true;
				}
				r.found = std::max(r.found, 2);
				r.jawBone = NiPointer<NiAVObject>(jaw);
				r.jawBoneDeg = hp.jawBoneDeg;
				r.jawSetValid = false;
				r.jawSign = 0.0f;
				logs::info("DeepFit: receiver {:08X} opens with its jaw bone ({}) - no lip bones", actor->GetFormID(), hp.jawBone);
				return &r;
			}
		}
		if (r.found == 0 || !r.bones[kUpperCenter].valid || !r.bones[kBottomCenter].valid) {
			if (Config::get().debugLog && actor->IsPlayerRef())
				logs::info("DeepFit: player head found but only {} mouth bones matched (need Upper/Bottom Lip Center)", r.found);
			r.found = 0;
			return nullptr;
		}
		logs::info("DeepFit: receiver {:08X} has {} mouth bones", actor->GetFormID(), r.found);
		return &r;
	}

	// ------------------------------------------------------------------ partner (shaft) cache

	// 1.2.16c: a mesh the game names after its armour addon - "(armour ID)[n]/ (addon ID) [x%]" - whose addon covers body slot 52,
	// the slot every schlong framework uses (TNG, SOS and their add-ons): it is his schlong, not his body or an outfit
	bool schlongSlotPiece(const char* geomName)
	{
		if (!geomName)
			return false;
		const std::string_view n(geomName);
		const auto at = n.find("/ (");
		if (at == std::string_view::npos)
			return false;
		const auto end = n.find(')', at + 3);
		if (end == std::string_view::npos || end - (at + 3) != 8)
			return false;
		FormID id = 0;
		try {
			id = static_cast<FormID>(std::stoul(std::string(n.substr(at + 3, 8)), nullptr, 16));
		} catch (...) {
			return false;
		}
		auto* arma = TESForm::LookupByID<TESObjectARMA>(id);
		return arma && arma->HasPartOf(BGSBipedObjectForm::BipedObjectSlot::kModPelvisSecondary);
	}

	void buildPartner(Partner& p, NiAVObject* root)
	{
		p.shapes.clear();
		p.looked = p.genital = 0;
		p.root = root;
		p.age = 0.0f;
		p.drawnBy.clear();
		p.drawnOther = 0;
		p.chain = findChain(root);
		p.anyMesh = false;
		p.slot52 = false;
		if (p.chain.empty() && Config::get().anyMeshAtLips) {   // 0.4.0: no schlong bones known or guessed: is any of his mesh weighted to one?
			bool named = false;
			traverse(root, [&](NiAVObject* o) { if (!named && o && !o->AsGeometry() && isGenitalBone(o->name.c_str())) named = true; });
			p.anyMesh = !named;
		}
		traverse(root, [&](NiAVObject* o) {
			auto* geom = o->AsGeometry();
			if (!geom)
				return;
			auto& rd = geom->GetGeometryRuntimeData();
			auto* si = rd.skinInstance.get();
			if (!si)
				return;
			auto* sd = si->skinData.get();
			auto* sp = si->skinPartition.get();
			if (!sd || !sp || sp->numPartitions == 0 || !si->bones || !sd->boneData)
				return;
			const std::uint32_t nb = sd->bones;
			std::vector<bool>   isGen(nb, false);
			bool                any = false;
			for (std::uint32_t i = 0; i < nb; ++i) {
				auto* b = si->bones[i];
				if (b && isGenitalBone(b->name.c_str())) {
					isGen[i] = true;
					any = true;
				}
			}
			++p.looked;
			// 0.4.5: not the shaft: strings of cum (OStrands' "Strand"), drips, the balls / sheath and the like are weighted to
			// the schlong's bones too - read as the shaft they sat above his lips, made it 11 units wide at them, and the mouth
			// lost track of it
			if (any) {
				std::string gn = geom->name.c_str() ? geom->name.c_str() : "";
				for (auto& c : gn)
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				// 1.2.7: and a physics collision shape (Schlongs of Skyrim's "peniscollision" - never drawn as his schlong)
				// 1.2.11: and weapons worn on him (a tester's "Crossbow:0" was weighted to the schlong's bones and read as it)
				for (const char* bad : { "strand", "cum", "drip", "drool", "saliva", "fluid", "glint", "sheen", "ball", "scrot", "testic", "sack", "sheath", "collision", "collider",
				         "crossbow", "quiver", "arrow", "bolt", "sword", "dagger", "weapon", "shield", "scabbard", "sheath" })
					if (gn.find(bad) != std::string::npos) {
						any = false;
						if (Config::get().debugLog && !p.told)
							logs::info("DeepFit: {} is not the shaft - not read", geom->name.c_str() ? geom->name.c_str() : "?");
						break;
					}
			}
			// 0.4.2: a hidden part is not his schlong as it is drawn - at the start of a scene a hidden copy (the soft one, or
			// one about to be swapped out) was read and his schlong was taken to be 17 units below where it showed, so the
			// mouth never opened until the scene was started again
			if (any) {
				for (NiAVObject* up = geom; up && up != root->parent; up = up->parent) {
					if (up->GetAppCulled()) {
						any = false;
						if (Config::get().debugLog)
							logs::info("DeepFit: {} is hidden - not read as his schlong", geom->name.c_str() ? geom->name.c_str() : "?");
						break;
					}
				}
			}
			if (!any && p.anyMesh) {   // 0.4.0: nothing recognisable at all - every part of him counts (DeepFit keeps what is at his lips)
				if (sp->vertexCount > 20000)
					return;
				std::fill(isGen.begin(), isGen.end(), true);
				any = true;
			}
			if (!any)
				return;
			++p.genital;
			if (!p.anyMesh) {   // 1.2.16c
				bool under = false;
				for (NiAVObject* up = geom; up && !under; up = up->parent)
					under = p.slotRoot && up == p.slotRoot;
				if (under || schlongSlotPiece(geom->name.c_str()))
					p.slot52 = true;
				if (Config::get().debugLog && !p.told)
					logs::info("DeepFit: {} - {}", geom->name.c_str() ? geom->name.c_str() : "?",
						under ? "worn on body slot 52 (his schlong's own piece)" : p.slot52 ? "its armour addon covers body slot 52" : "not on body slot 52");
			}
			auto& part = sp->partitions[0];
			auto  flags = part.vertexDesc.GetFlags();
			// 1.2.16z: said why in the log (a tester's Schlongs of Skyrim shape on slot 52 was found and then nothing came of it)
			if (!(flags & BSGraphics::Vertex::VF_SKINNED) || !(flags & BSGraphics::Vertex::VF_VERTEX)) {
				if (Config::get().debugLog && !p.told)
					logs::info("DeepFit: {} - its vertices carry no skinning (not readable as his schlong) - his bones are used", geom->name.c_str() ? geom->name.c_str() : "?");
				return;
			}
			if (!part.buffData || !part.buffData->rawVertexData) {
				if (!p.told)   // (said even without the debug log: it can crash the game)
					logs::warn("DeepFit: {} - its skin has none of Skyrim SE's vertex data: most likely a mesh still in the old Skyrim LE format "
					           "(a known crash risk in SE - convert it with Cathedral Assets Optimizer). His bones are used instead", geom->name.c_str() ? geom->name.c_str() : "?");
				return;
			}
			const std::uint32_t vSize = part.vertexDesc.GetSize();
			const std::uint32_t skinOff = part.vertexDesc.GetAttributeOffset(BSGraphics::Vertex::VA_SKINNING);
			const std::uint8_t* data = part.buffData->rawVertexData;
			// 0.1.4: full or half precision positions: the size of the position block before the next attribute (as OStrands reads it)
			std::uint32_t posBytes = vSize;
			for (std::uint8_t at = BSGraphics::Vertex::VA_TEXCOORD0; at < BSGraphics::Vertex::VA_COUNT; ++at) {
				if (part.vertexDesc.HasFlag(static_cast<BSGraphics::Vertex::Flags>(1u << at)))
					posBytes = std::min(posBytes, part.vertexDesc.GetAttributeOffset(static_cast<BSGraphics::Vertex::Attribute>(at)));
			}
			const bool fullPrec = posBytes >= 12;

			// 0.4.4: which partition each vertex is drawn in. A mesh in several partitions (many non-human schlongs) may number
			// its vertices' bones within their partition, not across the whole mesh: read that way the points landed on the
			// wrong bones, 20-25 units from where the schlong was drawn, and the mouth never opened. Both readings are tried
			// and the one whose points sit on their own bones is kept.
			std::vector<std::int16_t> partOf;
			if (sp->numPartitions > 1) {
				partOf.assign(sp->vertexCount, -1);
				for (std::uint32_t pi = 0; pi < sp->numPartitions; ++pi) {
					auto&                pp = sp->partitions[pi];
					const std::uint16_t* idx = (pp.buffData && pp.buffData->rawIndexData) ? pp.buffData->rawIndexData : pp.triList;
					if (!idx)
						continue;
					for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(pp.triangles) * 3u; ++t)
						if (idx[t] < sp->vertexCount && partOf[idx[t]] < 0)
							partOf[idx[t]] = static_cast<std::int16_t>(pi);
				}
			}
			auto readVerts = [&](bool local) {
				ShaftShape out;
				out.geom = NiPointer<BSGeometry>(geom);
				for (std::uint32_t j = 0; j < sp->vertexCount; ++j) {
					const std::uint8_t*  v = data + static_cast<std::size_t>(j) * vSize;
					const std::uint16_t* hw = reinterpret_cast<const std::uint16_t*>(v + skinOff);
					const std::uint8_t*  bi0 = reinterpret_cast<const std::uint8_t*>(hw + 4);
					std::uint32_t        bi[4];
					for (int k = 0; k < 4; ++k) {
						bi[k] = bi0[k];
						if (local && !partOf.empty() && partOf[j] >= 0) {
							auto& pp = sp->partitions[partOf[j]];
							bi[k] = (pp.bones && bi0[k] < pp.numBones) ? pp.bones[bi0[k]] : 0xFFFF;
						}
					}
					float w[4];
					float genW = 0.0f, tot = 0.0f;
					for (int k = 0; k < 4; ++k) {
						w[k] = half2float(hw[k]);
						if (!(w[k] > 0.0f) || bi[k] >= nb || !si->bones[bi[k]])
							w[k] = 0.0f;
						tot += w[k];
						if (w[k] > 0.0f && isGen[bi[k]])
							genW += w[k];
					}
					if (tot <= 0.0f || genW / tot < 0.6f)
						continue;
					ShaftVert sv;
					if (fullPrec)
						sv.skinPos = *reinterpret_cast<const NiPoint3*>(v);
					else {   // 0.1.4: half-precision positions (most SE meshes) - 0.1.3 read them as floats and got scattered points
						const std::uint16_t* h3 = reinterpret_cast<const std::uint16_t*>(v);
						sv.skinPos = NiPoint3(half2float(h3[0]), half2float(h3[1]), half2float(h3[2]));
					}
					for (int k = 0; k < 4; ++k) {
						sv.bone[k] = static_cast<std::uint8_t>(std::min<std::uint32_t>(bi[k], 255u));
						sv.weight[k] = (bi[k] < 256u) ? w[k] / tot : 0.0f;
					}
					out.verts.push_back(sv);
				}
				return out;
			};
			// how far the points land from the bone that moves each most (small = read right)
			auto offBones = [&](const ShaftShape& sh) {
				std::vector<float> dd;
				const std::size_t  step = std::max<std::size_t>(1, sh.verts.size() / 80);
				for (std::size_t i = 0; i < sh.verts.size(); i += step) {
					const auto& sv = sh.verts[i];
					int         kb = 0;
					for (int k = 1; k < 4; ++k)
						if (sv.weight[k] > sv.weight[kb]) kb = k;
					const std::uint32_t b = sv.bone[kb];
					if (b >= nb || !si->bones[b])
						continue;
					const NiTransform& bw = (si->boneWorldTransforms && si->boneWorldTransforms[b]) ? tOf(si->boneWorldTransforms[b]) : wOf(si->bones[b]);
					const NiPoint3 q = (bw * sd->boneData[b].skinToBone) * sv.skinPos;
					dd.push_back(len(q - bw.translate));
				}
				if (dd.empty())
					return 1e9f;
				std::nth_element(dd.begin(), dd.begin() + dd.size() / 2, dd.end());
				return dd[dd.size() / 2];
			};
			ShaftShape shape = readVerts(false);
			if (!partOf.empty()) {
				ShaftShape alt = readVerts(true);
				const float a = offBones(shape), b = offBones(alt);
				if (!alt.verts.empty() && (shape.verts.empty() || b < a * 0.7f)) {
					if (Config::get().debugLog)
						logs::info("DeepFit: {} numbers its bones per partition ({} partitions; {:.1f} from its bones read that way, {:.1f} the other)",
							geom->name.c_str() ? geom->name.c_str() : "?", sp->numPartitions, b, a);
					shape = std::move(alt);
				}
			}
			if (!shape.verts.empty() && si->boneWorldTransforms) {   // 0.4.7: bones drawn with another bone's transform
				int other = 0;
				for (std::uint32_t i = 0; i < nb; ++i)
					if (si->bones[i] && si->boneWorldTransforms[i] && si->boneWorldTransforms[i] != &si->bones[i]->world) {
						p.drawnBy[si->bones[i]] = si->boneWorldTransforms[i];
						++other;
					}
				p.drawnOther += other;
				if (other && Config::get().debugLog)
					logs::info("DeepFit: {} is drawn with other bones than it names ({} of {}) - read as it is drawn",
						geom->name.c_str() ? geom->name.c_str() : "?", other, nb);
			}
			if (!shape.verts.empty()) {
				if (Config::get().debugLog)   // 0.4.2: which parts of him are read
					logs::info("DeepFit: reading {} ({} of its {} vertices)", geom->name.c_str() ? geom->name.c_str() : "?", shape.verts.size(), sp->vertexCount);
				p.shapes.push_back(std::move(shape));
			}
		});
		// 1.2.8: the same shaft twice (a pack's "Penis" and "Creaturepenis" - one mesh in two shapes, drawn on top of each
		// other): read once, the one with the most vertices kept. Two shapes are the same when their vertices fill the same box
		if (p.shapes.size() > 1) {
			auto box = [](const ShaftShape& sh, NiPoint3& lo, NiPoint3& hi) {
				lo = hi = sh.verts.front().skinPos;
				for (auto& v : sh.verts) {
					lo.x = std::min(lo.x, v.skinPos.x); lo.y = std::min(lo.y, v.skinPos.y); lo.z = std::min(lo.z, v.skinPos.z);
					hi.x = std::max(hi.x, v.skinPos.x); hi.y = std::max(hi.y, v.skinPos.y); hi.z = std::max(hi.z, v.skinPos.z);
				}
			};
			std::sort(p.shapes.begin(), p.shapes.end(), [](const ShaftShape& a, const ShaftShape& b) { return a.verts.size() > b.verts.size(); });
			std::vector<ShaftShape> kept;
			for (auto& sh : p.shapes) {
				NiPoint3 lo, hi;
				box(sh, lo, hi);
				bool dup = false;
				for (auto& k : kept) {
					NiPoint3 klo, khi;
					box(k, klo, khi);
					if (len(lo - klo) < 0.3f && len(hi - khi) < 0.3f) {
						dup = true;
						if (Config::get().debugLog && !p.told)
							logs::info("DeepFit: {} is the same shaft as {} - read once", sh.geom && sh.geom->name.c_str() ? sh.geom->name.c_str() : "?",
								k.geom && k.geom->name.c_str() ? k.geom->name.c_str() : "?");
						break;
					}
				}
				if (!dup)
					kept.push_back(std::move(sh));
			}
			p.shapes = std::move(kept);
		}
		// 0.3.1: his thickness, from the mesh itself (skin space: no bones needed): the spread of the shaft vertices round
		// the line through them, the outer part (a few inner ones do not shrink it)
		std::vector<NiPoint3> all;
		for (auto& sh : p.shapes)
			for (auto& v : sh.verts)
				all.push_back(v.skinPos);
		const bool beast = !p.chain.empty() && p.chain[0]->name.c_str()[0] != 'N';
		p.radius = beast ? 2.5f : 1.6f;
		if (all.size() >= 30) {
			NiPoint3 c(0, 0, 0);
			for (auto& v : all) c += v;
			c = c * (1.0f / static_cast<float>(all.size()));
			NiPoint3 a = all[0], b = all[0];   // its length: the two vertices farthest apart (two passes)
			float    d = -1.0f;
			for (auto& v : all) if (len(v - c) > d) { d = len(v - c); a = v; }
			d = -1.0f;
			for (auto& v : all) if (len(v - a) > d) { d = len(v - a); b = v; }
			const NiPoint3 ax = norm(b - a);
			std::vector<float> r;
			for (auto& v : all) {
				NiPoint3 q = v - c;
				q = q - ax * dot(q, ax);
				r.push_back(len(q));
			}
			std::sort(r.begin(), r.end());
			const float m = r[r.size() * 7 / 10];
			if (m > 0.4f && m < 8.0f)
				p.radius = m;
		}
	}

	// 0.3.1: the shaft as a tube round his bone line (base to tip, the tip a little past the last bone)
	void tubePoints(const Partner& p, std::vector<NiPoint3>& out)
	{
		std::vector<NiPoint3> b;
		for (auto& n : p.chain)
			if (n) b.push_back(wP(p, n.get()).translate);
		if (b.size() < 2)
			return;
		const NiPoint3 last = b.back() - b[b.size() - 2];
		// 1.2.16c: "Shaft thickness when read from his bones" - his mesh read wrong (a tester's schlong addon made for another
		// body sat 4.8 off his bones and read 2.7 across, about half what was drawn) and the tube took that, so the mouth
		// opened for a slim one and his lips went through it
		const float rad = Config::get().boneShaftThick > 0.1f ? 0.5f * Config::get().boneShaftThick : p.radius;
		b.push_back(b.back() + norm(last) * std::min(1.5f, len(last) + 0.5f));
		for (std::size_t i = 0; i + 1 < b.size(); ++i) {
			const NiPoint3 d = b[i + 1] - b[i];
			const float    L = len(d);
			if (L < 1e-3f)
				continue;
			const NiPoint3 ax = d * (1.0f / L);
			NiPoint3       u = std::fabs(ax.z) < 0.9f ? NiPoint3(0, 0, 1) : NiPoint3(1, 0, 0);
			u = norm(u - ax * dot(u, ax));
			const NiPoint3 v(ax.y * u.z - ax.z * u.y, ax.z * u.x - ax.x * u.z, ax.x * u.y - ax.y * u.x);
			const int      steps = std::max(1, static_cast<int>(L / 0.4f));
			for (int s = 0; s < steps; ++s) {
				const float    t = static_cast<float>(s) / static_cast<float>(steps);
				const bool     tip = i + 2 == b.size();
				const float    r = rad * (tip ? 1.0f - 0.5f * t : 1.0f);
				const NiPoint3 c = b[i] + d * t;
				for (int k = 0; k < 12; ++k) {
					const float a = 0.5235988f * static_cast<float>(k);
					out.push_back(c + u * (std::cos(a) * r) + v * (std::sin(a) * r));
				}
			}
		}
	}

	Partner* getPartner(Actor* actor, float delta)
	{
		if (isChildActor(actor))   // 1.2.16c
			return nullptr;
		auto* root = actor->Get3D(false);
		if (!root)
			return nullptr;
		auto& p = g_partners[actor->GetFormID()];
		p.age += delta;
		// z99c: read again when his body changed, else every 8 s at least (2 s read the whole schlong mesh again every 2 s - the
		// spikes of up to 12 ms in "finding the shaft"; his bones carry it between reads either way)
		bool gone = false;   // (a piece of his schlong taken off - an outfit or TNG swapping it: read again at once)
		for (auto& sh : p.shapes) {
			if (!sh.geom || !sh.geom->parent) { gone = true; break; }
			// z99f: or hidden now (a soft / hard swap that keeps the old piece attached)
			for (NiAVObject* up = sh.geom.get(); up && up != root->parent && !gone; up = up->parent)
				if (up->GetAppCulled()) gone = true;
			if (gone) break;
		}
		// z99f: with his schlong read and still shown, every 60 s (every 8 s read his whole body's meshes again: 11 ms each
		// time, "finding the shaft" in the timing log); nothing read yet - looked for every 8 s as before
		// z99i: and only when his body is really made of something else now - every 60 s (or every 8 s with nothing found) read
		// his whole body again even when nothing had changed: a 12 ms hitch a minute for each partner in a scene ("finding the
		// shaft" in the timing log). Every 2 s now a quick look at what his body is made of (its pieces, their skins, hidden or
		// not - a few microseconds); read again only when that changed, and every 10 minutes at the most
		auto sigOf = [&]() {
			std::uint64_t h = 1469598103934665603ull;
			auto mix = [&](std::uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); };
			traverse(root, [&](NiAVObject* o) {
				auto* g = o ? o->AsGeometry() : nullptr;
				if (!g) return;
				// z99k: not RaceMenu's overlay copies ("Body [Ovl0]" ...) - they are made again every few seconds (dirt, cum and
				// paint overlays changing), and each time his whole body was read again: 11 ms every 6-8 s for a partner
				if (const char* gn = g->name.c_str(); gn && std::strstr(gn, "Ovl")) return;
				auto* si = g->GetGeometryRuntimeData().skinInstance.get();
				mix(reinterpret_cast<std::uintptr_t>(g));
				mix(o->GetAppCulled() ? 1u : 0u);
				// (z99m: no piece's skin rebuild counted at all - RaceMenu rebuilds his schlong's pieces too, every few seconds, and
				// that alone read his whole body again every 6 s; his bones carry the shaft between reads either way)
				(void)si;
			});
			const auto& biped = actor->GetBiped2();
			mix(reinterpret_cast<std::uintptr_t>(biped ? biped->objects[BIPED_OBJECTS::kModPelvisSecondary].partClone.get() : nullptr));
			return h;
		};
		bool changed = false;
		p.sigAge += delta;
		if (p.root == root && !gone && p.sigAge >= 2.0f) {
			p.sigAge = 0.0f;
			const std::uint64_t now = sigOf();
			changed = now != p.sig;
		}
		const float every = std::max(Config::get().cacheRefreshSeconds, 600.0f);
		if (p.root != root || gone || changed || p.age > every) {
			std::size_t before = p.shapes.size();
			// 1.2.16c: what he wears on body slot 52 - every schlong framework's slot (TNG, SOS and their add-ons): a mesh
			// under it is his schlong's own piece (as Anatomica finds it). The addon's name alone was not enough - the
			// tester's TNG shaped schlong was still read as "off its bones"
			{
				const auto& biped = actor->GetBiped2();
				p.slotRoot = biped ? biped->objects[BIPED_OBJECTS::kModPelvisSecondary].partClone.get() : nullptr;
			}
			buildPartner(p, root);
			p.slotRoot = nullptr;
			p.sig = sigOf();   // z99i
			p.sigAge = 0.0f;
			// 0.4.0: how he was read (the menu shows it)
			if (p.anyMesh)
				p.source = "anything at his lips (no schlong bones found)";
			else if (!p.chain.empty() && !knownSchlongBone(p.chain[0]->name.c_str() ? p.chain[0]->name.c_str() : "")) {
				p.source = "guessed bones:";
				for (std::size_t i = 0; i < p.chain.size() && i < 6; ++i)
					p.source += std::string(i ? ", " : " ") + (p.chain[i]->name.c_str() ? p.chain[i]->name.c_str() : "?");
				if (p.chain.size() > 6)
					p.source += ", ...";
			} else if (!p.chain.empty())
				p.source = std::string("known skeleton (") + (p.chain[0]->name.c_str() ? p.chain[0]->name.c_str() : "?") + ")";
			else
				p.source = "his mesh (schlong bones found by name)";
			if (Config::get().debugLog && (p.shapes.size() != before || (p.shapes.empty() && !p.told))) {
				p.told = true;
				logs::info("DeepFit: partner {:08X} ({}) shaft shapes {} ({} skinned shapes looked at, {} weighted to NPC Genitals01-06)",
					actor->GetFormID(), actor->GetDisplayFullName(), p.shapes.size(), p.looked, p.genital);
			}
		}
		return (p.shapes.empty() && p.chain.size() < 2) ? nullptr : &p;
	}

	void skinPartner(Partner& p)
	{
		if (p.skinnedThisFrame)
			return;
		p.skinnedThisFrame = true;
		p.world.clear();
		for (auto& shape : p.shapes) {
			auto* geom = shape.geom.get();
			auto& rd = geom->GetGeometryRuntimeData();
			auto* si = rd.skinInstance.get();
			if (!si || !si->skinData || !si->bones)
				continue;
			auto*               sd = si->skinData.get();
			const std::uint32_t nb = sd->bones;
			// per-bone skin->world transform
			std::vector<NiTransform> xf(nb);
			std::vector<bool>        ok(nb, false);
			for (std::uint32_t i = 0; i < nb; ++i) {
				auto* b = si->bones[i];
				if (!b)
					continue;
				const NiTransform* dt = si->boneWorldTransforms ? si->boneWorldTransforms[i] : nullptr;   // 0.4.7: as the game draws it
				xf[i] = (dt ? tOf(dt) : wOf(b)) * sd->boneData[i].skinToBone;
				ok[i] = true;
			}
			for (auto& sv : shape.verts) {
				NiPoint3 acc(0, 0, 0);
				float    wt = 0.0f;
				for (int k = 0; k < 4; ++k) {
					if (sv.weight[k] <= 0.0f || sv.bone[k] >= nb || !ok[sv.bone[k]])
						continue;
					NiPoint3 q = xf[sv.bone[k]] * sv.skinPos;
					acc.x += q.x * sv.weight[k];
					acc.y += q.y * sv.weight[k];
					acc.z += q.z * sv.weight[k];
					wt += sv.weight[k];
				}
				if (wt > 0.0f)
					p.world.emplace_back(acc.x / wt, acc.y / wt, acc.z / wt);
			}
		}
		// 0.3.1: are the skinned points where his schlong is? (median distance to his bone line)
		if (p.chain.size() >= 2) {
			std::vector<float> dd;
			const std::size_t step = std::max<std::size_t>(1, p.world.size() / 60);
			for (std::size_t i = 0; i < p.world.size(); i += step) {
				float best = 1e9f;
				for (std::size_t k = 0; k + 1 < p.chain.size(); ++k) {
					const NiPoint3 a = wP(p, p.chain[k].get()).translate, b = wP(p, p.chain[k + 1].get()).translate, ab = b - a;
					const float    l2 = dot(ab, ab);
					const float    t = l2 > 1e-6f ? std::clamp(dot(p.world[i] - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
					best = std::min(best, len(p.world[i] - (a + ab * t)));
				}
				dd.push_back(best);
			}
			float off = 1e9f;
			if (!dd.empty()) {
				std::nth_element(dd.begin(), dd.begin() + dd.size() / 2, dd.end());
				off = dd[dd.size() / 2];
			}
			// 1.2.16c: a schlong's own piece (slot 52, and shaft-sized) may sit further off its bones - TNG's default male mesh is
			// built about 2 units off its bone line, more at TNG's bigger sizes (the bones are scaled), and shapes made on it more
			// (3.2-5.4 in game): read as "wrong", the lips fitted a thin tube round the bones instead of the shaft drawn beside it.
			// Anything else (his body, an outfit - a body read as his shaft sat 6 off) keeps the strict limit
			const bool  own = p.slot52 && p.world.size() < 6000;
			const int   method = off < p.radius * 2.0f + (own ? 5.0f : 3.0f) ? 0 : 1;
			if (method == 1) {
				p.world.clear();
				tubePoints(p, p.world);
			}
			if (method != p.method && Config::get().debugLog)
				logs::info("DeepFit: shaft from {} ({} points, thickness {:.1f} across; the skinned mesh sits {:.1f} from his bones{}){}",
					method == 0 ? "his mesh" : "his bone line", p.world.size(),
					method == 1 && Config::get().boneShaftThick > 0.1f ? Config::get().boneShaftThick : p.radius * 2.0f, off < 1e8f ? off : -1.0f,
					own ? " - his schlong's own piece (slot 52), allowed further off" : "",
					method == 1 ? " - the mesh reads wrong here, the bones are used" : "");
			p.method = method;
			p.meshOff = off;
		}
	}

	// ------------------------------------------------------------------ per receiver solve

	// 0.4.1: the test schlong's thickness along it (1 = as set), sIn units past his lips, its tip D deep
	float previewProfile(float sIn, float D, int shape)
	{
		const auto& pv = g_preview;
		float k = 1.0f;
		if (shape == 1) {   // horse: a medial ring, and the flared head
			k += 0.3f * std::exp(-std::pow((sIn - D * 0.45f) / 0.35f, 2.0f));
			if (sIn > D - 2.2f) k = std::max(k, 1.45f);
		} else if (shape == 2)   // knot: a bulb near the base
			k += 0.85f * std::exp(-std::pow((sIn - std::min(2.0f, D * 0.3f)) / 0.9f, 2.0f));
		else if (shape == 5) {   // a bump, BumpAt along it from where it enters (3 units out) to the tip
			const float at = -3.0f + std::clamp(pv.bumpAt, 0.0f, 1.0f) * (std::max(pv.depth, 0.5f) + 3.0f);
			k += pv.bumpSize * std::exp(-std::pow((sIn - at) / 0.9f, 2.0f));
		}
		return k;
	}
	double g_strokePhase = 0.0;

	// 0.4.1: the test schlong placed and angled in his face's frame (right, forward, up from the middle of his lips): tip up
	// by Pitch, to his right by Yaw, entering Up / Side off the middle. The lips fit what is placed, so it still collides.
	float g_previewDrop = 0.0f;   // 0.4.6: the test schlong lowered to the middle of the open mouth (half the jaw's drop)
	NiPoint3 previewPlace(const NiPoint3& p)
	{
		const auto& pv = g_preview;
		const float a = -pv.pitch * 0.01745329f, b = pv.yaw * 0.01745329f;
		NiPoint3 q(p.x, p.y * std::cos(a) - p.z * std::sin(a), p.y * std::sin(a) + p.z * std::cos(a));
		q = NiPoint3(q.x * std::cos(b) - q.y * std::sin(b), q.x * std::sin(b) + q.y * std::cos(b), q.z);
		return NiPoint3(q.x + pv.side, q.y, q.z + pv.up + g_previewDrop);
	}

	// 1.2.15: the in-scene calibration (one at a time)
	bool dynVerts(BSGeometry* g, std::vector<NiPoint3>& out);  // (below)
	DeepFit::MouthMeasure measureAt(const std::string& tri, const HeadProfile& h, const int lm[4]);   // (below)
	// 1.2.16: the face vertices nearest his upper / lower lip middle and corner bones (where the lips really are on any head,
	// snouts too) - his face as it is now: lm = upper, lower, corner, corner
	// 1.2.16: a vertex's skin on his face (its bones in the skin's own list, and their weights). nb: how many bones the skin
	// has; a mesh split in partitions may number its bones within each (both are tried by the caller)
	bool vertSkin(BSGeometry* g, std::uint32_t vi, bool local, LmSkin& out)
	{
		out = {};
		auto* si = g ? g->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		auto* sd = si ? si->skinData.get() : nullptr;
		auto* sp = si ? si->skinPartition.get() : nullptr;
		if (!sd || !sp || sp->numPartitions == 0 || !si->bones || !sd->boneData || vi >= sp->vertexCount)
			return false;
		auto& part = sp->partitions[0];
		if (!(part.vertexDesc.GetFlags() & BSGraphics::Vertex::VF_SKINNED) || !part.buffData || !part.buffData->rawVertexData)
			return false;
		const std::uint8_t*  v = part.buffData->rawVertexData + static_cast<std::size_t>(vi) * part.vertexDesc.GetSize();
		const std::uint16_t* hw = reinterpret_cast<const std::uint16_t*>(v + part.vertexDesc.GetAttributeOffset(BSGraphics::Vertex::VA_SKINNING));
		const std::uint8_t*  bi0 = reinterpret_cast<const std::uint8_t*>(hw + 4);
		int pi = -1;
		if (local && sp->numPartitions > 1)
			for (std::uint32_t q = 0; q < sp->numPartitions && pi < 0; ++q) {
				auto&                pp = sp->partitions[q];
				const std::uint16_t* idx = (pp.buffData && pp.buffData->rawIndexData) ? pp.buffData->rawIndexData : pp.triList;
				if (!idx) continue;
				for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(pp.triangles) * 3u; ++t)
					if (idx[t] == vi) { pi = static_cast<int>(q); break; }
			}
		float tot = 0.0f;
		for (int k = 0; k < 4; ++k) {
			std::uint32_t b = bi0[k];
			if (pi >= 0) {
				auto& pp = sp->partitions[pi];
				b = (pp.bones && b < pp.numBones) ? pp.bones[b] : 0xFFFF;
			}
			float w = half2float(hw[k]);
			if (!(w > 0.0f) || b >= sd->bones || !si->bones[b])
				w = 0.0f, b = 0;
			out.bone[k] = static_cast<std::uint16_t>(b);
			out.w[k] = w;
			tot += w;
		}
		if (tot <= 0.0f)
			return false;
		for (float& w : out.w)
			w /= tot;
		out.ok = true;
		return true;
	}
	// 1.2.16: his face's vertices as made (before any shape - the skin's own copy of them), so his lip points are found the
	// same whatever his face is doing (found with his mouth open, his lip bones' nearest vertices were other parts of it)
	struct TriFull
	{
		std::int32_t                                         nv = 0;
		std::vector<NiPoint3>                                base;
		std::vector<char>                                    geo;      // header + vertices + triangles + UVs (no modifiers)
		std::vector<std::pair<std::string, std::vector<NiPoint3>>> morphs;   // (only the ones asked for, or all)
	};
	bool readTriFull(const std::string& rel, TriFull& t, const std::vector<std::string>* only);   // (below)
	// 1.2.16z: the lip ring (buildRingShapes, below)
	constexpr int   kRingK = 16;
	constexpr float kRingPi = 3.14159265f;
	constexpr float kRingNearUnits = 1.0f, kRingFarUnits = 4.0f, kRingCheekUnits = 1.0f;
	struct RingInfo   // what the per-frame code needs to place the ring (kept beside the shapes, and in memory)
	{
		bool                  ok = false;
		std::vector<int>      edge;       // his lips' edge vertices (upper lip left to right, then lower lip left to right)
		std::vector<float>    ang;        // each one's place round the ring (radians: pi = left corner, 0 = right, upper half > 0)
		std::vector<float>    share;      // edge x ring point: how much each ring point moves each edge vertex (row-major)
		NiPoint3              M, X, Y, Z;
		std::vector<NiPoint3> edgeRest;   // each edge vertex at rest, in his mouth's frame (across, forward, up from its middle)  // his mouth (rest): middle, across, forward (out of his mouth), up - in the .tri's space
		float                 halfWidth = 0.0f;
		int                   upperMid = -1, lowerMid = -1;
		std::vector<float>    pinv;       // ring point x edge: the ring points' moves that best take each edge vertex where it goes
		std::vector<NiPoint3> jawEdge;    // each edge vertex's move with his jaw shape (PPA_JawWide) at 100, in his mouth's frame
		float                 jawPart = 0.0f;   // how far his lips part with the jaw shape at 100 (his mouth's frame)
		std::vector<NiPoint3> widenEdge;  // 1.2.16z: each edge vertex's move with his widening shape (PPA_LipWiden) at 100 - his corners go out with it
		float                 widenPart = 0.0f;   // how far each corner goes out with it at 100
		int                   cornerL = -1, cornerR = -1;   // his corners (the edge's leftmost / rightmost)
		float                 upperZ = 0.0f, lowerZ = 0.0f;   // his upper / lower lip's middle, up from his mouth's middle (rest)
		std::array<float, 24> cheekR{};   // his cheek's own distance from the shaft's line at each cheek shape (rest)
		std::vector<std::string> names;   // the shapes, in order (P / N pairs for the ring points)
		bool                  mawWeighted = false;
		NiPoint3              jawNode[3];       // 1.2.16z: his face's jaw shape (at 100, his mouth's frame) where each of the maw's jaw nodes sits
		bool                  jawNodeOk = false;   // 1.2.16z: made knowing the maw lining's jaw weights
		std::string           mawTried;         // 1.2.16z: the maw it was made with ("" none)
		bool                  snout = false;    // 1.2.16z: an Argonian's long snout - its upper jaw stays, only the front of its mouth closes round the shaft
		std::string           mawTri, mawExt;   // 1.2.16z: the inside of his mouth's own ring shapes (its .tri, the file made for it)
		// (each shape's place in names, worked out once - not looked up by name every frame)
		std::array<std::array<std::array<int, 2>, 2>, kRingK> iN{}, iF{};   // [ring point][X / Z][out / back]
		std::array<int, 24> iCheek{};
		int iJawDrop = -1, iRollU = -1, iRollL = -1, iFwd = -1, iBack = -1, iCornerBack = -1, iTongueLip = -1;
	};
	std::unordered_map<std::string, RingInfo> g_ringInfo;   // by face .tri (lower case)
	bool        ringLive(const std::string& tri);            // (below)
	bool        mawRingLive(const std::string& mawTri, const std::string& mawExt);   // (below)
	inline bool isOwnMawName(const std::string& p)   // z67: DeepFit's own maws (human, Argonian, Khajiit - man's and woman's)
	{
		std::string l = p;
		for (auto& c : l) c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return l.find("\\deepfit\\") != std::string::npos && l.find("maw") != std::string::npos;
	}
	std::string lipShapesName(const std::string& tri);       // (below)
	bool        stableLandmarks(struct Receiver& r, const std::string& tri, int lm[4]);   // 1.2.16 z31 (below)
	bool restVerts(BSGeometry* g, std::vector<NiPoint3>& out)
	{
		out.clear();
		auto* si = g ? g->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		auto* sp = si ? si->skinPartition.get() : nullptr;
		if (!sp || sp->numPartitions == 0)
			return false;
		auto& part = sp->partitions[0];
		if (!(part.vertexDesc.GetFlags() & BSGraphics::Vertex::VF_VERTEX) || !part.buffData || !part.buffData->rawVertexData)
			return false;
		const std::uint32_t vSize = part.vertexDesc.GetSize();
		std::uint32_t       posBytes = vSize;
		for (std::uint8_t at = BSGraphics::Vertex::VA_TEXCOORD0; at < BSGraphics::Vertex::VA_COUNT; ++at)
			if (part.vertexDesc.HasFlag(static_cast<BSGraphics::Vertex::Flags>(1u << at)))
				posBytes = std::min(posBytes, part.vertexDesc.GetAttributeOffset(static_cast<BSGraphics::Vertex::Attribute>(at)));
		const bool full = posBytes >= 12;
		out.resize(sp->vertexCount);
		for (std::uint32_t j = 0; j < sp->vertexCount; ++j) {
			const std::uint8_t* v = part.buffData->rawVertexData + static_cast<std::size_t>(j) * vSize;
			if (full)
				out[j] = *reinterpret_cast<const NiPoint3*>(v);
			else {
				const std::uint16_t* h3 = reinterpret_cast<const std::uint16_t*>(v);
				out[j] = NiPoint3(half2float(h3[0]), half2float(h3[1]), half2float(h3[2]));
			}
		}
		return true;
	}
	// 1.2.16: where his lip is, for the readings: on a head whose lips DeepFit moves by bones, the lip bone itself (where
	// DeepFit put the lip) - the vertices along the lip's inner edge follow it only part way (half, on High Poly Head), so
	// read there his lip seemed 1-2 units inside the shaft while it sat on it, and calibration lifted it off; a rigged
	// head's (its lips moved by shapes): the vertex as drawn
	NiPoint3 drawnAt(const Receiver& r, const NiPoint3& meshP, const struct LmSkin& k);
	NiPoint3 lipReadAt(const Receiver& r, const NiPoint3& meshP, const LmSkin& k)
	{
		if (k.lipBone >= 0 && k.lipBone < r.nspecs() && r.bones[k.lipBone].valid && r.bones[k.lipBone].node)
			return r.bones[k.lipBone].node->world.translate;
		return drawnAt(r, meshP, k);
	}
	// where a vertex of his face is drawn: skinned (k.ok), else as the face sits on his head (a rigged head - its lips move by
	// its shapes, already in the vertices)
	NiPoint3 drawnAt(const Receiver& r, const NiPoint3& meshP, const LmSkin& k)
	{
		auto* g = r.beardHead.geo.get();
		auto* si = (k.ok && g) ? g->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		auto* sd = si ? si->skinData.get() : nullptr;
		if (!sd || !si->bones || !sd->boneData)
			return r.head->world * (r.beardHead.bind * meshP);
		NiPoint3 out(0.0f, 0.0f, 0.0f);
		for (int q = 0; q < 4; ++q) {
			const std::uint16_t b = k.bone[q];
			if (k.w[q] <= 0.0f || b >= sd->bones || !si->bones[b])
				continue;
			const NiTransform& bw = (si->boneWorldTransforms && si->boneWorldTransforms[b]) ? tOf(si->boneWorldTransforms[b]) : wOf(si->bones[b]);
			out += ((bw * sd->boneData[b].skinToBone) * meshP) * k.w[q];
		}
		return out;
	}
	// his lip points: the vertices at his lip bones (upper, lower, two corners). byWeight (1.2.16, for where his lips sit on the
	// shaft): the one his lip bone moves most within a unit of it - the nearest alone was, on High Poly Head, the lower lip's
	// inner edge for the upper lip (the lips meet there) - with each one's skin (sk) so it is read where it is drawn.
	// Without it (the shape measuring, whose reference numbers were taken that way): the nearest vertex.
	std::vector<float> rigScore(const Receiver& r, const std::string& bone);   // (below)
	// 1.2.16b band: for the upper and lower lip, every vertex of the lip itself round its lip point (its lip bone moves it at
	// least 15%, or - a rigged head - its rig shapes move it at least half as much as the lip point), within 1.5 units
	using LipBand = std::vector<std::pair<int, LmSkin>>;
	bool boneLandmarks(Receiver& r, int lm[4], LmSkin* sk = nullptr, bool* restOut = nullptr, LipBand* band = nullptr)
	{
		if (band)
			for (int q = 0; q < 4; ++q) band[q].clear();
		const int spec[4] = { kUpperCenter, kBottomCenter, 6, 7 };
		if (!r.head || !r.beardHead.geo || static_cast<int>(r.nspecs()) <= 7)
			return false;
		std::vector<NiPoint3> v;
		if (!dynVerts(r.beardHead.geo.get(), v) || v.empty())
			return false;
		// 1.2.16: as made (no shapes), when the skin has them - else as his face is now
		// (a copy is only used if it IS his face: most of it within a unit of his face as it is now - on High Poly Head's face
		// the skin's copy holds no real positions, and his lip points were not found at all)
		float fSkin = -1.0f, fTri = -1.0f;   // (how much of each matched - for the log)
		// (1.2.16: a copy may sit somewhere else as a whole - High Poly Head's .tri keeps his face about 120 units lower than
		// it is drawn - so it is moved onto his face first, by the middle of the differences: his moving mouth does not pull it)
		auto isHisFace = [&](std::vector<NiPoint3>& c, float& frac) {
			if (c.size() != v.size() || v.empty())
				return false;
			std::vector<float> dx, dy, dz;
			for (std::size_t i = 0; i < v.size(); i += 7) {
				dx.push_back(v[i].x - c[i].x); dy.push_back(v[i].y - c[i].y); dz.push_back(v[i].z - c[i].z);
			}
			auto mid = [](std::vector<float>& a) { std::nth_element(a.begin(), a.begin() + a.size() / 2, a.end()); return a[a.size() / 2]; };
			const NiPoint3 off(mid(dx), mid(dy), mid(dz));
			for (auto& p : c)
				p += off;
			std::size_t close = 0, n = 0;
			for (std::size_t i = 0; i < v.size(); i += 7, ++n)
				if (len(c[i] - v[i]) < 0.5f) ++close;
			frac = n ? static_cast<float>(close) / static_cast<float>(n) : 0.0f;
			return frac >= 0.4f;   // (40% - his jaw, mouth, throat and brows may all be moving in a scene)
		};
		std::vector<NiPoint3> rp;
		bool                  asMade = restVerts(r.beardHead.geo.get(), rp) && isHisFace(rp, fSkin);
		if (!asMade && !r.beardHead.tri.empty()) {   // his .tri's own shape
			static const std::vector<std::string> none;
			TriFull t;
			asMade = readTriFull(r.beardHead.tri, t, &none) && isHisFace(t.base, fTri);
			if (asMade)
				rp = std::move(t.base);
		}
		if (!asMade && Config::get().debugLog)
			logs::info("DeepFit: his face as made was not found ({} vertices; the skin's copy {}, his .tri {}) - his lip points are found on his face as it is now",
				v.size(), fSkin < 0.0f ? std::string("not read") : std::format("{:.0f}% on his face", 100.0f * fSkin),
				fTri < 0.0f ? std::string("not read") : std::format("{:.0f}% on his face", 100.0f * fTri));
		if (asMade)
			v = std::move(rp);
		if (restOut)
			*restOut = asMade;
		const NiTransform& H = r.head->world;
		std::vector<NiPoint3> w(v.size());
		for (std::size_t i = 0; i < v.size(); ++i)
			w[i] = H * (r.beardHead.bind * v[i]);
		for (int q = 0; q < 4; ++q) {
			auto& b = r.bones[spec[q]];
			if (!b.valid || !b.parent)
				return false;
			const NiPoint3 at = b.parent->world * b.restLocal;
			float best = 1e30f;
			int   bi = -1;
			for (std::size_t i = 0; i < w.size(); ++i) {
				const NiPoint3 d = w[i] - at;
				const float    dd = d.x * d.x + d.y * d.y + d.z * d.z;
				if (dd < best) { best = dd; bi = static_cast<int>(i); }
			}
			if (bi < 0 || best > 4.0f)   // (over 2 units from the bone: not his lip)
				return false;
			lm[q] = bi;
			if (sk) {
				sk[q] = {};
				auto* g = r.beardHead.geo.get();
				// the skin read as one list, or per partition: the way whose rest position lands on the face as drawn
				LmSkin a, b2;
				const bool okA = vertSkin(g, static_cast<std::uint32_t>(bi), false, a), okB = vertSkin(g, static_cast<std::uint32_t>(bi), true, b2);
				auto off = [&](const LmSkin& k) { return len(drawnAt(r, v[bi], k) - w[bi]); };
				const bool useB = okB && (!okA || off(b2) < off(a) * 0.7f);
				const bool local = useB;
				auto* si = g ? g->GetGeometryRuntimeData().skinInstance.get() : nullptr;
				auto boneW = [&](const LmSkin& k) {   // how much his lip bone (by name) moves this vertex
					float x = 0.0f;
					if (!si || !si->bones || !b.node) return x;
					for (int c = 0; c < 4; ++c)
						if (k.w[c] > 0.0f && si->bones[k.bone[c]] && si->bones[k.bone[c]]->name == b.node->name)
							x += k.w[c];
					return x;
				};
				// the vertex his lip bone moves most, within a unit of the bone (ties: the nearer)
				int   pick = -1;
				float pw = 0.05f, pd = 1e30f;
				for (std::size_t i = 0; i < w.size(); ++i) {
					const NiPoint3 d = w[i] - at;
					const float    dd = d.x * d.x + d.y * d.y + d.z * d.z;
					if (dd > 1.0f)
						continue;
					LmSkin k;
					if (!vertSkin(g, static_cast<std::uint32_t>(i), local, k))
						continue;
					const float bw = boneW(k);
					if (bw > pw + 0.02f || (std::fabs(bw - pw) <= 0.02f && dd < pd)) { pw = bw; pd = dd; pick = static_cast<int>(i); sk[q] = k; }
				}
				if (band && pick >= 0)
					for (std::size_t i = 0; i < w.size(); ++i) {
						if (len(w[i] - at) > 1.5f)
							continue;
						LmSkin k;
						if (vertSkin(g, static_cast<std::uint32_t>(i), local, k) && boneW(k) >= 0.15f)
							band[q].emplace_back(static_cast<int>(i), k);
					}
				// 1.2.16: a rigged head (its lips moved by its rig shapes - his lip bone is not in its skin): the vertex that
				// bone's rig shapes move most, within a unit of it (the nearest was, on the game's heads, the front of the
				// lower lip almost a unit below its edge)
				float rigMove = 0.0f;
				if (pick < 0 && b.node)
					if (const auto rs = rigScore(r, b.node->name.c_str()); rs.size() == w.size()) {
						float pd2 = 1e30f;
						for (std::size_t i = 0; i < w.size(); ++i) {
							const NiPoint3 d = w[i] - at;
							const float    dd = d.x * d.x + d.y * d.y + d.z * d.z;
							if (dd > 1.0f || rs[i] <= 0.0f)
								continue;
							if (rs[i] > rigMove + 0.02f || (std::fabs(rs[i] - rigMove) <= 0.02f && dd < pd2)) { rigMove = rs[i]; pd2 = dd; pick = static_cast<int>(i); }
						}
						if (pick >= 0 && band)
							for (std::size_t i = 0; i < w.size(); ++i)
								if (len(w[i] - at) <= 1.5f && rs[i] >= 0.5f * rigMove) {
									LmSkin k;
									band[q].emplace_back(static_cast<int>(i), vertSkin(g, static_cast<std::uint32_t>(i), local, k) ? k : LmSkin{});
								}
						if (pick >= 0) {
							LmSkin k;
							sk[q] = vertSkin(g, static_cast<std::uint32_t>(pick), local, k) ? k : LmSkin{};
							lm[q] = pick;
							pick = -2;   // (taken)
						}
					}
				if (pick >= 0) {
					lm[q] = pick;
					sk[q].lipBone = spec[q];
					sk[q].lipWt = pw;
				} else if (pick == -2) {
				} else   // (his lip bone moves none of them - a rigged head: its lips move by its shapes) - the nearest, skinned all the same
					sk[q] = useB ? b2 : a;
				// (a skin whose rest position is not on the face as drawn is not used)
				if (sk[q].ok && len(drawnAt(r, v[lm[q]], sk[q]) - w[lm[q]]) > 1.0f + len(b.node ? b.node->world.translate - at : NiPoint3()))
					sk[q] = {};
				if (Config::get().debugLog) {
					float bwt = 0.0f;
					if (sk[q].ok) bwt = boneW(sk[q]);
					logs::info("DeepFit: lip point {} - vertex {} ({}), {:.2f} from his {} bone, {}, {}", q, lm[q], asMade ? "as made" : "as now",
						len(w[lm[q]] - at), b.node ? b.node->name.c_str() : "?",
						rigMove > 0.0f ? std::format("its rig shapes move it {:.2f}", rigMove) : std::format("{:.0f}% moved by it", 100.0f * bwt),
						sk[q].ok ? "read skinned" : "read on his head");
				}
			}
		}
		return true;
	}
	FormID calTarget()   // the console's pick (if it is an actor), else you
	{
		if (auto ref = RE::Console::GetSelectedRef(); ref && ref->As<RE::Actor>())
			return ref->GetFormID();
		auto* pc = RE::PlayerCharacter::GetSingleton();
		return pc ? pc->GetFormID() : 0;
	}
	// 1.2.16: "Calibrate his head" - asked from the menu, done here (the game's thread) for that one character
	struct ShapeCal
	{
		bool        pending = false, feel = false, asDefault = false, allHeads = false;
		FormID      target = 0;
		double      at = 0.0;
		std::string status;
	};
	std::mutex g_shapeLock;
	ShapeCal   g_shape;
	void shapeCalStep(Receiver& r, Actor* act)
	{
		ShapeCal req;
		{
			std::lock_guard lk(g_shapeLock);
			if (!g_shape.pending || !act || act->GetFormID() != g_shape.target)
				return;
			g_shape.pending = false;
			req = g_shape;
		}
		std::string rep;
		int         lm[4];
		const auto& hs = Heads::All();
		// 1.2.16b: the profile his face takes now - a head changed just before (RaceMenu) and this ran before he was read
		// again: a High Poly Head woman's measures went into the vanilla women's profile
		int now = -2;
		{
			std::string race, mesh;
			bool        fem = false;
			if (auto* rc = act->GetRace(); rc && rc->GetFormEditorID())
				race = rc->GetFormEditorID();
			if (auto* base = act->GetActorBase()) {
				fem = base->GetSex() == SEX::kFemale;
				if (auto* hp = base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace); hp && hp->GetModel()) {
					mesh = hp->GetModel();
					if (hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale))
						fem = true;
				}
			}
			now = Heads::Find(race, mesh, fem);
		}
		if (now != r.profile) {
			rep = nameOf(act) + ": his head has just changed and is still being read - try again in a moment (nothing changed).";
		} else if (r.profile < 0 || r.profile >= static_cast<int>(hs.size()))
			rep = nameOf(act) + ": DeepFit has no head profile for his head.";
		else if (r.beardHead.tri.empty() || !r.beardHead.geo)
			rep = nameOf(act) + ": his face has not been read yet - try again in a moment.";
		else if (bool rest = false; !boneLandmarks(r, lm, nullptr, &rest))
			rep = nameOf(act) + ": his lip bones were not found on his face (is he fitted? DeepFit fits men in scenes, or you on the Testing page).";
		else if (!rest && r.inScene)   // 1.2.16: his face as made could not be read - measured with his mouth working it is wrong
			rep = nameOf(act) + ": his face could not be read at rest while he is in a scene - measure his shapes outside a scene (nothing changed).";
		else {
			const auto m = measureAt(r.beardHead.tri, hs[r.profile], lm);
			if (!m.ok)
				rep = nameOf(act) + ": " + m.why;
			else
			{
				auto*       base = act->GetActorBase();
				const char* race = act->GetRace() && act->GetRace()->GetFormEditorID() ? act->GetRace()->GetFormEditorID() : "";
				Heads::ApplyHeadMeasure(static_cast<std::size_t>(r.profile), m, req.feel, req.asDefault, req.allHeads, race, base && base->GetSex() == SEX::kFemale, rep);
			}
		}
		std::lock_guard lk(g_shapeLock);
		g_shape.status = rep;
	}
	struct SceneCal
	{
		int         state = 0;   // 0 off, 1 waiting for a man with the shaft in his mouth, 2 watching, 3 done / failed
		double      askedAt = 0.0, startedAt = 0.0, lastAt = 0.0;
		FormID      who = 0;
		int         profile = -1;
		std::string name, status;
		int         lm[4]{};
		LmSkin      sk[4];   // 1.2.16
		std::vector<std::pair<int, LmSkin>> band[4];   // 1.2.16b: the whole of each lip and corner (boneLandmarks)
		FormID      target = 0;
		// 1.2.16: the whole scene is watched - every reading kept, the middle one (median) used at the end, so a bad moment
		// (a crooked angle, the shaft half out) does not pull it
		std::vector<float> vUp, vLo, vC, vT;
		std::vector<float> vJaw;   // 1.2.16: his lower lip where his jaw alone puts it
		int                samples = 0;
		// 1.2.16: the throat (when ticked): how far the shaft's front pokes out past the outside of his neck - just before
		// where the throat starts swelling (vPre: the swelling starts too deep), and along the swelling bands (vPoke)
		bool               throat = false;
		std::vector<float> vPre, vPoke;
		bool               finish = false;   // "Finish now" pressed
		float              teethClear = 0.0f;
		int                pointUp = 0, pointLo = 0;
		std::vector<float> vUpAlt;   // 1.2.16z: the upper lip's point (its bone) every reading - logged beside the lip's own, to compare
		std::vector<float> vUpP, vLoP;   // 1.2.16b: readings from the lip point alone - used only when the lip itself gave too few   // 1.2.16b: readings taken from the lip point alone (the lip itself not over the shaft)
		double             loggedAt = -1e9;   // 1.2.16b: a beast's maw - its teeth stand at his lips: they sit this far off the shaft
		int                nFast = 0, nFastIn = 0;   // 1.2.16z: readings on a fast stroke, and how many had a lip inside the shaft
		int                stages = 31;              // 1.2.16z: which parts this run may change (Heads::CalStage bits)
		bool               muzzle = false;           // 1.2.16z: a muzzle / snout / jaw bone found on him (see calibStep)
	};
	int mawKind(TESNPC* base);   // (below)
	std::mutex g_calLock;
	SceneCal   g_cal;
	int        g_calOrder = -1, g_calOrderRuns = 0;   // 1.2.16z: "Calibrate all, in order": which part (0-4; -1 not running), scenes spent on it
	constexpr int kCalMin = 30;   // (readings every 0.1 s with the shaft in his mouth: at least three seconds of it)
	float median(std::vector<float> v)
	{
		if (v.empty())
			return 0.0f;
		const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
		std::nth_element(v.begin(), mid, v.end());
		return *mid;
	}
	float spread(std::vector<float> v)   // how far apart the middle half of the readings are
	{
		if (v.size() < 4)
			return 0.0f;
		std::sort(v.begin(), v.end());
		return v[v.size() * 3 / 4] - v[v.size() / 4];
	}
	// at the end of the scene (or "Finish now"): his head's settings from everything seen. Called with the lock held.
	void calibFinish(std::unique_lock<std::mutex>& lk)
	{
		g_cal.state = 3;
		// 1.2.16b: each lip from its own readings (the lip itself) - its point alone only if those were too few
		if (static_cast<int>(g_cal.vUp.size()) < kCalMin && g_cal.vUpP.size() > g_cal.vUp.size()) g_cal.vUp.swap(g_cal.vUpP);
		if (static_cast<int>(g_cal.vLo.size()) < kCalMin && g_cal.vLoP.size() > g_cal.vLo.size()) g_cal.vLo.swap(g_cal.vLoP);
		if (static_cast<int>(g_cal.vUp.size()) < kCalMin || static_cast<int>(g_cal.vLo.size()) < kCalMin) {
			g_cal.status = g_cal.name + std::format(": only {} readings with the shaft under his lips - not enough to go on (at least {}). Try a scene with more of it in his mouth.",
				std::min(g_cal.vUp.size(), g_cal.vLo.size()), kCalMin);
			logs::info("DeepFit: in-scene calibration - {} (upper lip {}, lower lip {}, over {} s)", g_cal.status, g_cal.vUp.size(), g_cal.vLo.size(), g_cal.samples / 10);
			return;
		}
		const float gUp = median(g_cal.vUp), gLo = median(g_cal.vLo);
		logs::info("DeepFit: in-scene calibration - upper lip read by the lip itself {:+.2f} (spread {:.2f}, {} readings), by its lip point {:+.2f} ({} readings)",
			gUp, spread(g_cal.vUp), g_cal.vUp.size(), median(g_cal.vUpAlt), g_cal.vUpAlt.size());
		const float gC = static_cast<int>(g_cal.vC.size()) >= kCalMin ? median(g_cal.vC) : 0.0f;
		const float sT = median(g_cal.vT);
		// the more of the scene seen, and the steadier it was, the further each setting may move in one go (0.5 - 1.0)
		const float steady = std::max(spread(g_cal.vUp), spread(g_cal.vLo));
		const float step = std::clamp(0.5f + 0.5f * std::min(1.0f, g_cal.samples / 600.0f) * (steady < 0.6f ? 1.0f : 0.5f), 0.5f, 1.0f);
		const int   prof = g_cal.profile, n = g_cal.samples;
		const std::string who = g_cal.name;
		lk.unlock();
		std::string rep;
		Heads::ThroatReading th;
		th.on = g_cal.throat;
		th.nPre = static_cast<int>(g_cal.vPre.size());
		th.nPoke = static_cast<int>(g_cal.vPoke.size());
		th.pre = th.nPre >= kCalMin ? median(g_cal.vPre) : 0.0f;
		th.poke = th.nPoke >= kCalMin ? median(g_cal.vPoke) : 0.0f;
		th.nJaw = static_cast<int>(g_cal.vJaw.size());
		th.jawGap = th.nJaw >= kCalMin ? median(g_cal.vJaw) : 0.0f;
		th.teethClear = g_cal.teethClear;
		th.nFast = g_cal.nFast;
		th.nFastIn = g_cal.nFastIn;
		th.stages = g_cal.stages;
		th.muzzle = g_cal.muzzle;
		th.nUpPoint = static_cast<int>(g_cal.vUpAlt.size());
		th.upPoint = th.nUpPoint >= kCalMin ? median(g_cal.vUpAlt) : 0.0f;
		Heads::ApplySceneCalibration(static_cast<std::size_t>(prof), gUp, gLo, gC, sT, step, th, rep);
		lk.lock();
		g_cal.status = std::format("{} ({} readings over the scene, {:.1f} s with the shaft in his mouth) - ", who, n, n * 0.1) + rep;
		// 1.2.16z: "Calibrate all, in order" - this part settled (or nothing to go on): on to the next; then watch the next scene
		if (g_calOrder >= 0) {
			static constexpr int kOrder[5] = { Heads::kStJaw, Heads::kStShaping, Heads::kStLips, Heads::kStCorners, Heads::kStThroat };
			const auto ss = Heads::CalStageStatus(static_cast<std::size_t>(prof), kOrder[g_calOrder]);
			if (ss.state == 2 || ss.state == 4 || ++g_calOrderRuns >= 4) {   // (at most 4 scenes on one part)
				++g_calOrder;
				g_calOrderRuns = 0;
			}
			if (g_calOrder >= 5) {
				g_calOrder = -1;
				g_cal.status += " All five parts done - check him in the next scene.";
				logs::info("DeepFit: in-scene calibration - in order: all five parts done");
			} else {
				logs::info("DeepFit: in-scene calibration - in order: {} ({} of 5, scene {} on it)", Heads::CalStageName(kOrder[g_calOrder]), g_calOrder + 1, g_calOrderRuns + 1);
				const FormID tgt = g_cal.target;
				const std::string st = g_cal.status;
				g_cal = SceneCal{};
				g_cal.stages = kOrder[g_calOrder];
				g_cal.throat = g_cal.stages == Heads::kStThroat;
				g_cal.state = 1;
				g_cal.askedAt = g_clock;
				g_cal.target = tgt;
				g_cal.status = st + std::format(" Next: {} - start another scene (or keep this one going).", Heads::CalStageName(kOrder[g_calOrder]));
			}
		}
	}
	// every frame for each fitted man: the watched one's scene is over, or "Finish now" - finish
	void calibIdle(Receiver& r, Actor* act, bool sceneOn)
	{
		(void)r;
		std::unique_lock lk(g_calLock);
		// (1.2.16: the scene itself over - not just the shaft out of reach for a moment, a change of position)
		if (g_cal.state == 2 && act && act->GetFormID() == g_cal.who && (g_cal.finish || !sceneOn))
			calibFinish(lk);
	}

	// 1.2.16: one throat reading (in-scene calibration, lock held): the shaft's line (as the throat's own shaping finds it),
	// then at each half unit along it how far the shaft's front stands past the outermost skin of his face mesh there
	// (+ = it pokes out of his neck). Inner mouth geometry is closer to the shaft than that skin, so it never counts.
	template <class F>
	void throatSample(Receiver& r, const std::vector<NiPoint3>& hs, const std::vector<NiPoint3>& v, F&& mouthSpace)
	{
		const auto& cfg = cfgOf(r);
		NiPoint3 ax(0.0f, -1.0f, 0.0f), org(0.0f, 0.0f, 0.0f);
		{
			NiPoint3 m(0, 0, 0); int n = 0;
			for (auto& p : hs)
				if (p.y < 0.5f && p.y > -40.0f && std::fabs(p.x) < 8.0f && std::fabs(p.z) < 8.0f) { m = m + p; ++n; }
			if (n < 24)
				return;
			m = m * (1.0f / n);
			float cxx = 0, cxy = 0, cxz = 0, cyy = 0, cyz = 0, czz = 0;
			for (auto& p : hs)
				if (p.y < 0.5f && p.y > -40.0f && std::fabs(p.x) < 8.0f && std::fabs(p.z) < 8.0f) {
					const NiPoint3 d = p - m;
					cxx += d.x * d.x; cxy += d.x * d.y; cxz += d.x * d.z; cyy += d.y * d.y; cyz += d.y * d.z; czz += d.z * d.z;
				}
			NiPoint3 w0(0.0f, -1.0f, 0.0f);
			for (int it = 0; it < 12; ++it) {
				NiPoint3 w(cxx * w0.x + cxy * w0.y + cxz * w0.z, cxy * w0.x + cyy * w0.y + cyz * w0.z, cxz * w0.x + cyz * w0.y + czz * w0.z);
				const float lw = len(w);
				if (lw < 1e-6f) break;
				w0 = w * (1.0f / lw);
			}
			if (w0.y > 0.0f) w0 = w0 * -1.0f;
			if (w0.y < -0.5f) { ax = w0; org = m - ax * (m.y / ax.y); }
		}
		NiPoint3 ux = NiPoint3(1.0f, 0.0f, 0.0f) - ax * ax.x;
		ux = len(ux) > 1e-4f ? norm(ux) : NiPoint3(1.0f, 0.0f, 0.0f);
		const NiPoint3 uz = norm(NiPoint3(ax.y * ux.z - ax.z * ux.y, ax.z * ux.x - ax.x * ux.z, ax.x * ux.y - ax.y * ux.x)) * -1.0f;   // the front of his throat
		constexpr int kB = 60;   // half-unit bins along the line (30 units)
		float front[kB], skin[kB];
		for (int b = 0; b < kB; ++b) { front[b] = -1e9f; skin[b] = -1e9f; }
		float tip = -1.0f;
		for (auto& p : hs) {
			const NiPoint3 q = p - org;
			const float    sA = dot(q, ax);
			const NiPoint3 d = q - ax * sA;
			const float    px = dot(d, ux), pz = dot(d, uz);
			if (px * px + pz * pz > 64.0f) continue;
			const int b = static_cast<int>(std::floor(sA * 2.0f));
			if (b < 0 || b >= kB) continue;
			if (std::fabs(px) < 1.0f) front[b] = std::max(front[b], pz);
			tip = std::max(tip, sA);
		}
		for (auto& mv : v) {
			const NiPoint3 q = mouthSpace(mv) - org;
			const float    sA = dot(q, ax);
			const NiPoint3 d = q - ax * sA;
			const float    px = dot(d, ux), pz = dot(d, uz);
			if (std::fabs(px) > 1.0f || pz <= 0.0f || pz > 12.0f) continue;
			const int b = static_cast<int>(std::floor(sA * 2.0f));
			if (b < 0 || b >= kB) continue;
			skin[b] = std::max(skin[b], pz);
		}
		const float from = cfg.throatFrom, end = cfg.throatFrom + 10.0f * cfg.throatBand;
		float pre = -1e9f, poke = -1e9f;
		for (int b = 0; b < kB; ++b) {
			const float s = (b + 0.5f) * 0.5f;
			if (front[b] < -1e8f || skin[b] < -1e8f || s > tip - 0.5f)
				continue;   // (no shaft or no skin there, or the tip's rounded end)
			const float o = front[b] - skin[b];
			if (s >= from - 2.0f && s < from) pre = std::max(pre, o);
			else if (s >= from && s < end) poke = std::max(poke, o);
		}
		if (pre > -1e8f) g_cal.vPre.push_back(pre);
		if (poke > -1e8f) g_cal.vPoke.push_back(poke);
	}

	// 1.2.16b: where each lip and corner itself meets the shaft - the closest any part of its front comes (its band of
	// vertices from boneLandmarks). One lip point (or its bone) was not what you see: High Poly Head's lip bones sat on the
	// shaft while the lips' edges, moved only half as far, stood off it - and its inner half (the lining) read pressed in.
	// gU / gL / gL,gR: 1e9 where none of it was over the shaft
	void bandGaps(const Receiver& r, const std::vector<NiPoint3>& v, const std::vector<std::pair<int, LmSkin>>* band, const std::vector<NiPoint3>& hs,
		const NiPoint3& C, const NiPoint3& X, const NiPoint3& Y, const NiPoint3& Z, const NiPoint3& up, const NiPoint3& lo, const NiPoint3& cA,
		const NiPoint3& cB, float& bandUp, float& bandLo, float& bandL, float& bandR)
	{
		bandUp = bandLo = bandL = bandR = 1e9f;
		auto at = [&](int vi, const LmSkin& k) {
			const NiPoint3 d = drawnAt(r, v[vi], k) - C;
			return NiPoint3(dot(d, X), dot(d, Y), dot(d, Z));
		};
		for (int q = 0; q < 2; ++q) {
			const NiPoint3& ref = q ? lo : up;
			// (1.2.16b: its front judged by the lip itself - the front 0.7 units of its middle. By its bone it was wrong both
			// ways on High Poly Head: the lower lip's bone sits in front of the lip - none of it was read - and the upper
			// lip's behind its edge - its lining inside the mouth was read, 1.9 into the shaft)
			std::vector<NiPoint3> pts;
			pts.reserve(band[q].size());
			float front = -1e9f;
			for (const auto& [vi, k] : band[q]) {
				if (vi < 0 || static_cast<std::size_t>(vi) >= v.size())
					continue;
				const NiPoint3 p = at(vi, k);
				if (std::fabs(p.x - ref.x) > 0.8f)
					continue;
				pts.push_back(p);
				front = std::max(front, p.y);
			}
			for (const NiPoint3& p : pts) {
				if (p.y < front - 0.7f)
					continue;
				float t = -1e9f, b = 1e9f;
				for (auto& h : hs)
					if (std::fabs(h.y - p.y) < 0.5f && std::fabs(h.x - p.x) < 0.5f) { t = std::max(t, h.z); b = std::min(b, h.z); }
				if (q == 0 && t > -1e8f && p.z > t - 4.0f)
					bandUp = std::min(bandUp, p.z - t);
				if (q == 1 && b < 1e8f && p.z < b + 4.0f)
					bandLo = std::min(bandLo, b - p.z);
			}
		}
		const float midX = 0.5f * (cA.x + cB.x), frontY = std::min(cA.y, cB.y) - 0.05f;
		for (int q = 2; q < 4; ++q)
			for (const auto& [vi, k] : band[q]) {
				if (vi < 0 || static_cast<std::size_t>(vi) >= v.size())
					continue;
				const NiPoint3 p = at(vi, k);
				if (p.y < frontY)
					continue;
				float lx = 1e9f, rx = -1e9f;
				for (auto& h : hs)
					if (std::fabs(h.y - p.y) < 0.5f && std::fabs(h.z - p.z) < 0.5f) { lx = std::min(lx, h.x); rx = std::max(rx, h.x); }
				if (p.x < midX && lx < 1e8f && p.x > lx - 4.0f) bandL = std::min(bandL, lx - p.x);
				if (p.x >= midX && rx > -1e8f && p.x < rx + 4.0f) bandR = std::min(bandR, p.x - rx);
			}
	}
	void calibStep(Receiver& r, Actor* act, const std::vector<NiPoint3>& hs, bool inMouth, const NiPoint3& C, const NiPoint3& X, const NiPoint3& Y, const NiPoint3& Z, float shaftTall)
	{
		std::unique_lock lk(g_calLock);
		if (g_cal.state != 1 && g_cal.state != 2)
			return;
		if (!act || !r.inScene || r.profile < 0)
			return;
		if (g_cal.state == 1) {   // 1.2.16: only the character asked for (the console's pick, or you)
			if (act->GetFormID() != g_cal.target || !inMouth)
				return;
			if (!r.beardHead.geo || r.beardHead.tri.empty()) {
				g_cal.status = "Waiting - his face has not been read yet.";
				return;
			}
			bool rest = false;
			if (!boneLandmarks(r, g_cal.lm, g_cal.sk, &rest, g_cal.band)) {
				g_cal.state = 3;
				g_cal.status = nameOf(act) + ": his lip bones were not found on his face.";
				return;
			}
			if (!rest) {   // 1.2.16: found on his face as it is mid-scene they may be other parts of his mouth - not used
				g_cal.state = 3;
				g_cal.status = nameOf(act) + ": his face could not be read at rest, so where his lips are is not known for sure - nothing changed.";
				logs::info("DeepFit: in-scene calibration - {}", g_cal.status);
				return;
			}
			logs::info("DeepFit: in-scene calibration - his lips read across {} (upper), {} (lower) and {} / {} (corners) of their vertices", g_cal.band[0].size(), g_cal.band[1].size(), g_cal.band[2].size(), g_cal.band[3].size());   // 1.2.16b
			g_cal.state = 2;
			g_cal.who = act->GetFormID();
			g_cal.profile = r.profile;
			g_cal.name = nameOf(act);
			{
				const int mk = mawKind(act->GetActorBase());   // 0 Argonian, 3 / 4 Khajiit
				g_cal.teethClear = (mk == 0 || mk == 3 || mk == 4) ? 0.5f : 0.0f;
				// 1.2.16z: does he have a muzzle or snout? - his own Muzzle bones, a muzzle / snout / jaw bone under his head
				// in his skeleton, or a beast's maw. A person's face (none of them) has the calibration's floors on his upper
				// lip and corners; a muzzle is left free (its lips may need lifting off its teeth)
				std::string why;
				for (int i = 0; i < r.nspecs() && why.empty(); ++i)
					if (r.bones[i].valid && r.specs[i].name.rfind("Muzzle", 0) == 0)
						why = "his \"" + r.specs[i].name + "\" bone";
				if (why.empty() && r.head) {
					std::vector<NiAVObject*> stack{ r.head.get() };
					while (!stack.empty() && why.empty() && stack.size() < 4096) {
						NiAVObject* o = stack.back();
						stack.pop_back();
						if (!o) continue;
						std::string nm = o->name.c_str() ? o->name.c_str() : "";
						std::string lo = nm;
						for (auto& ch : lo) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
						// (not DeepFit's own rim bones - "DF Rim Muzzle Jaw Right" is on every head it fits, a person's too)
						const bool ours = lo.rfind("df ", 0) == 0 || lo.find(" df ") != std::string::npos || lo.find("df rim") != std::string::npos;
						if (!ours && (lo.find("muzzle") != std::string::npos || lo.find("snout") != std::string::npos || lo.find("jaw") != std::string::npos))
							why = "the \"" + nm + "\" bone in his skeleton";
						if (auto* nd = o->AsNode())
							for (auto& ch : nd->GetChildren())
								if (ch) stack.push_back(ch.get());
					}
				}
				if (why.empty() && g_cal.teethClear > 0.0f)
					why = "a beast's maw";
				g_cal.muzzle = !why.empty();
				logs::info("DeepFit: in-scene calibration - {}", g_cal.muzzle ? "he has a muzzle (" + why + "): his upper lip and corners are free to go as low as they need"
				                                                              : std::string("no muzzle or jaw bone found: a person's face - his upper lip is not lifted below 0 and his corners not opened below 1"));
			}
			g_cal.startedAt = g_cal.lastAt = g_clock;
			g_cal.vUp.clear(); g_cal.vLo.clear(); g_cal.vC.clear(); g_cal.vT.clear(); g_cal.vJaw.clear();
			g_cal.samples = 0;
			g_cal.pointUp = g_cal.pointLo = 0;
			g_cal.vUpP.clear(); g_cal.vLoP.clear(); g_cal.vUpAlt.clear();
			g_cal.loggedAt = -1e9;
			g_cal.nFast = g_cal.nFastIn = 0;
		}
		if (act->GetFormID() != g_cal.who)
			return;
		if (!inMouth || g_clock - g_cal.lastAt < 0.1)
			return;
		g_cal.lastAt = g_clock;
		std::vector<NiPoint3> v;
		if (!dynVerts(r.beardHead.geo.get(), v))
			return;
		for (int q = 0; q < 4; ++q)
			if (g_cal.lm[q] < 0 || static_cast<std::size_t>(g_cal.lm[q]) >= v.size())
				return;
		const NiTransform& H = r.head->world;
		auto mouthSpace = [&](const NiPoint3& meshP) {
			const NiPoint3 w = H * (r.beardHead.bind * meshP);
			const NiPoint3 d = w - C;
			return NiPoint3(dot(d, X), dot(d, Y), dot(d, Z));
		};
		auto lipAt = [&](int q) {   // 1.2.16: where his lip point is drawn (its skin - the bones DeepFit moves)
			const NiPoint3 d = lipReadAt(r, v[g_cal.lm[q]], g_cal.sk[q]) - C;
			return NiPoint3(dot(d, X), dot(d, Y), dot(d, Z));
		};
		NiPoint3 cA = lipAt(2), cB = lipAt(3);
		if (cA.x > cB.x) std::swap(cA, cB);   // (cA the one to the left in the mouth's own frame)
		const NiPoint3 up = lipAt(0), lo = lipAt(1);
		// the shaft where each one is (the same slab and lane the fitting uses)
		float top = -1e9f, bot = 1e9f, left = 1e9f, right = -1e9f;
		for (auto& p : hs) {
			if (std::fabs(p.y - up.y) < 0.8f && std::fabs(p.x - up.x) < 0.6f) top = std::max(top, p.z);
			if (std::fabs(p.y - lo.y) < 0.8f && std::fabs(p.x - lo.x) < 0.6f) bot = std::min(bot, p.z);
			if (std::fabs(p.y - cA.y) < 0.8f && std::fabs(p.z - cA.z) < 0.6f) left = std::min(left, p.x);
			if (std::fabs(p.y - cB.y) < 0.8f && std::fabs(p.z - cB.z) < 0.6f) right = std::max(right, p.x);
		}
		float bandUp, bandLo, bandL, bandR;
		bandGaps(r, v, g_cal.band, hs, C, X, Y, Z, up, lo, cA, cB, bandUp, bandLo, bandL, bandR);
		// (a reading over 4 units off is a lip point that is not on the shaft at that moment - not kept)
		// 1.2.16z: on a fast stroke (over 8 units a second), was either lip inside the shaft - the lips not keeping up
		if (std::fabs(r.vel) > 8.0f && (bandUp < 4.0f || bandLo < 4.0f)) {
			++g_cal.nFast;
			if ((bandUp < 4.0f && bandUp < -0.4f) || (bandLo < 4.0f && bandLo < -0.4f))
				++g_cal.nFastIn;
		}
		if (top > -1e8f && std::fabs(up.z - top) < 4.0f) g_cal.vUpAlt.push_back(up.z - top);
		if (bandUp < 4.0f) g_cal.vUp.push_back(bandUp);
		else if (top > -1e8f && std::fabs(up.z - top) < 4.0f) { g_cal.vUpP.push_back(up.z - top); ++g_cal.pointUp; }   // (1.2.16b: none of the lip over the shaft at this moment - its point, as before)
		if (bandLo < 4.0f) g_cal.vLo.push_back(bandLo);
		else if (bot < 1e8f && std::fabs(bot - lo.z) < 4.0f) { g_cal.vLoP.push_back(bot - lo.z); ++g_cal.pointLo; }
		// 1.2.16: his lower lip where his jaw alone puts it - as drawn, less what his lip bone adds (a bone-moved lip only)
		if (const auto& k = g_cal.sk[1]; bot < 1e8f && k.lipBone >= 0 && k.lipBone < r.nspecs() && r.bones[k.lipBone].valid && r.bones[k.lipBone].node &&
		                                 r.bones[k.lipBone].parent) {
			const auto&    b = r.bones[k.lipBone];
			const NiPoint3 add = (b.node->world.translate - b.parent->world * b.restLocal) * k.lipWt;
			const NiPoint3 d = drawnAt(r, v[g_cal.lm[1]], k) - add - C;
			const float    jz = dot(d, Z);
			if (std::fabs(bot - jz) < 6.0f)
				g_cal.vJaw.push_back(bot - jz);
		}
		if (bandL < 4.0f && bandR < 4.0f)
			g_cal.vC.push_back(0.5f * (bandL + bandR));
		else if (left < 1e8f && right > -1e8f)
			if (const float c = 0.5f * ((left - cA.x) + (cB.x - right)); std::fabs(c) < 4.0f) g_cal.vC.push_back(c);
		{   // the shaft's height at the lips
			float t = -1e9f, b = 1e9f;
			for (auto& p : hs)
				if (std::fabs(p.y) < 0.8f && std::fabs(p.x) < 0.6f) { t = std::max(t, p.z); b = std::min(b, p.z); }
			if (t > b) shaftTall = t - b;
		}
		if (shaftTall > 0.1f) g_cal.vT.push_back(shaftTall);
		if (g_cal.throat)
			throatSample(r, hs, v, mouthSpace);
		++g_cal.samples;
		g_cal.status = std::format("Watching {}'s mouth for the whole scene - {:.0f} s with the shaft in it so far{}; readings: upper lip {}, lower lip {}, corners {}. It finishes when the scene ends (or press Finish now).",
			g_cal.name, g_cal.samples * 0.1, g_cal.samples < kCalMin ? " (needs at least 3 s)" : "", g_cal.vUp.size(), g_cal.vLo.size(), g_cal.vC.size());
		if (g_clock - g_cal.loggedAt > 10.0) {   // 1.2.16b: its progress in the log too
			g_cal.loggedAt = g_clock;
			logs::info("DeepFit: in-scene calibration - {} s so far; readings from the lips themselves: upper {} (and {} from its point alone), lower {} (and {}), corners {}", g_cal.samples / 10,
				g_cal.vUp.size(), g_cal.pointUp, g_cal.vLo.size(), g_cal.pointLo, g_cal.vC.size());
		}
	}

	// 1.2.16: learning by itself - while the shaft is in his mouth, four times a second: where his inner lips and corners sit
	// against it (the same readings as the in-scene calibration, at the vertices nearest his lip bones) and how tall it is
	// at his lips (the kind of shaft). Not while the in-scene calibration watches him (that one sets his head itself).
	// 1.2.16: which kind of shaft is in his mouth (how tall at his lips, and its shape) - its schlong shaping row is used -
	// and, for the characters learning is on for (LearnShaping: you / everyone / those chosen), where his lips sit on it
	bool learnsFrom(Actor* act)
	{
		const auto& g = Config::get();
		if (!act || g.learnShaping <= 0)
			return false;
		if (g.learnShaping == 1)
			return act->IsPlayerRef();
		if (g.learnShaping == 2)
			return true;
		char id[16];
		std::snprintf(id, sizeof(id), "%08X", act->GetFormID());
		std::string list = g.learnFor;
		for (auto& c : list) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
		return list.find(id) != std::string::npos;
	}
	void learnStep(Receiver& r, Actor* act, const std::vector<NiPoint3>& hs, bool inMouth, const NiPoint3& C, const NiPoint3& X, const NiPoint3& Y, const NiPoint3& Z)
	{
		if (!inMouth || !act || r.profile < 0 || g_clock - r.learnAt < (Config::get().lipLoop ? 0.1 : 0.25))
			return;
		r.learnAt = g_clock;
		{   // the kind of shaft: how tall at his lips (eased), and its shape
			float t = -1e9f, b = 1e9f;
			for (auto& p : hs)
				if (std::fabs(p.y) < 0.8f && std::fabs(p.x) < 0.6f) { t = std::max(t, p.z); b = std::min(b, p.z); }
			if (t > b)
				r.learnTall = r.learnTall <= 0.0f ? t - b : r.learnTall + (t - b - r.learnTall) * 0.1f;
			// (1.2.16: the two rows either side of his thickness, blended - re-read when he has moved a tenth of a unit)
			if (std::fabs(r.learnTall - r.learnTallAt) > 0.1f || r.learnClass.empty()) {
				r.learnTallAt = r.learnTall;
				std::string dom;
				float       share = 1.0f;
				r.learnNow = Heads::BlendedFor(static_cast<std::size_t>(r.profile), r.learnTall, g_clock - r.shapeAt < 5.0 ? r.shape : 0, dom, share);
				r.learnClass = dom;
				r.learnShare = share;
				r.learnStamp = Heads::ShapingStamp();
				r.learnCfgAt = -1e9;
			}
		}
		if (!r.head || !r.beardHead.geo)
			return;
		// (his lips are read for everyone fitted - OStrands takes his real lips and how well they seal from them - but only
		// kept for learning for those it is on for, and not while the in-scene calibration watches him)
		bool keep = learnsFrom(act);
		if (keep) {
			std::lock_guard lk(g_calLock);
			if ((g_cal.state == 1 || g_cal.state == 2) && g_cal.target == act->GetFormID())
				keep = false;
		}
		if (r.learnGeo != r.beardHead.geo.get()) {   // his face (re)loaded: its lip vertices found again
			r.learnGeo = r.beardHead.geo.get();
			if (!boneLandmarks(r, r.learnLm, r.learnSk, &r.learnRest, r.learnBand))
				r.learnLm[0] = -1;
		}
		if (r.learnLm[0] < 0)
			return;
		if (!r.learnRest)   // 1.2.16: (his lips still read for OStrands - nothing learned from them)
			keep = false;
		std::vector<NiPoint3> v;
		if (!dynVerts(r.beardHead.geo.get(), v))
			return;
		for (int q = 0; q < 4; ++q)
			if (r.learnLm[q] < 0 || static_cast<std::size_t>(r.learnLm[q]) >= v.size())
				return;
		auto lipAt = [&](int q) {   // 1.2.16: where his lip point is drawn (its skin - the bones DeepFit moves)
			const NiPoint3 d = lipReadAt(r, v[r.learnLm[q]], r.learnSk[q]) - C;
			return NiPoint3(dot(d, X), dot(d, Y), dot(d, Z));
		};
		const NiPoint3 up = lipAt(0), lo = lipAt(1);
		NiPoint3       cA = lipAt(2), cB = lipAt(3);
		if (cA.x > cB.x) std::swap(cA, cB);
		float top = -1e9f, bot = 1e9f, left = 1e9f, right = -1e9f;
		for (auto& p : hs) {
			if (std::fabs(p.y - up.y) < 0.8f && std::fabs(p.x - up.x) < 0.6f) top = std::max(top, p.z);
			if (std::fabs(p.y - lo.y) < 0.8f && std::fabs(p.x - lo.x) < 0.6f) bot = std::min(bot, p.z);
			if (std::fabs(p.y - cA.y) < 0.8f && std::fabs(p.z - cA.z) < 0.6f) left = std::min(left, p.x);
			if (std::fabs(p.y - cB.y) < 0.8f && std::fabs(p.z - cB.z) < 0.6f) right = std::max(right, p.x);
		}
		// (1.2.16: deep strokes kept apart - they set the row's deep columns)
		const bool deep = r.depthK > 0.6f;
		auto&      vU = deep ? r.lUd : r.lU;
		auto&      vL = deep ? r.lLd : r.lL;
		auto&      vC = deep ? r.lCd : r.lC;
		// 1.2.16b: read the same way as the calibration - each lip and corner whole (bandGaps); its one point only without
		float bU, bL, bCl, bCr;
		bandGaps(r, v, r.learnBand, hs, C, X, Y, Z, up, lo, cA, cB, bU, bL, bCl, bCr);
		const float gU = bU < 4.0f ? bU : (top > -1e8f && std::fabs(up.z - top) < 4.0f) ? up.z - top : 1e9f;
		const float gL = bL < 4.0f ? bL : (bot < 1e8f && std::fabs(bot - lo.z) < 4.0f) ? bot - lo.z : 1e9f;
		float       gC = (bCl < 4.0f && bCr < 4.0f) ? 0.5f * (bCl + bCr) : 1e9f;
		if (gC > 1e8f && left < 1e8f && right > -1e8f)
			if (const float c = 0.5f * ((left - cA.x) + (cB.x - right)); std::fabs(c) < 4.0f) gC = c;
		if (gU < 1e8f) { if (keep) vU.push_back(gU); r.lastGapU = gU; }
		if (gL < 1e8f) { if (keep) vL.push_back(gL); r.lastGapL = gL; }
		if (gC < 1e8f) { if (keep) vC.push_back(gC); r.lastGapC = gC; r.lastGapAt = g_clock; }
		// 1.2.16z: "Lips feel the shaft" - each lip, as drawn, nudged a share of the way to where it should sit (Lip margin +
		// Stretch off the shaft; a beast's lower lip that much more for his teeth). Not while calibration watches him (it
		// judges his settings, not the nudge)
		if (Config::get().lipLoop) {
			bool calOn = false;
			{
				std::lock_guard lk(g_calLock);
				calOn = (g_cal.state == 1 || g_cal.state == 2) && g_cal.target == act->GetFormID();
			}
			const auto& c = cfgOf(r);
			const float tgt = c.lipMargin + std::max(c.stretch, 0.0f);
			const float teeth = (r.mawKindC == 0 || r.mawKindC == 3 || r.mawKindC == 4) ? 0.5f : 0.0f;
			const float k = std::clamp(Config::get().lipLoopGain, 0.05f, 1.0f);
			auto step = [&](float& loop, float gap, float aim, float lo, float hi) {
				if (gap > -6.0f && gap < 4.0f)
					loop = std::clamp(loop + std::clamp(k * (aim - gap), -0.3f, 0.3f), lo, hi);
			};
			if (calOn) {
				r.loopU = r.loopL = r.loopC = 0.0f;
			} else {
				// (1.2.16z: kept within a unit (the corners half) - in the first test its readings of his lips were not where you
				// see them, and it pushed his upper lip 3-4 units up and his corners out as far as they went)
				step(r.loopU, gU, tgt, -1.0f, 1.0f);
				step(r.loopL, gL, tgt + teeth, -1.0f, 1.0f);
				step(r.loopC, gC, tgt, -0.5f, 0.5f);
				r.loopAt = g_clock;
			}
		}
	}
	// the scene over for him: what this one showed is kept (at least 10 seconds of readings with the shaft in his mouth)
	void learnIdle(Receiver& r, Actor* act, bool sceneOn)
	{
		const std::size_t n = r.lU.size() + r.lUd.size();
		if (sceneOn || n < 40 || r.profile < 0 || r.learnClass.empty())
			return;
		// (each set needs 5 seconds of readings - 20 - or it is left as it is; NAN = not enough)
		auto med = [](const std::vector<float>& v) { return v.size() >= 20 ? median(v) : NAN; };
		const float gC = med(r.lC);
		std::string rep;
		Heads::Learn(static_cast<std::size_t>(r.profile), r.learnClass, med(r.lU), med(r.lL), gC, med(r.lUd), med(r.lLd), med(r.lCd), static_cast<int>(n), rep);
		logs::info("DeepFit: {} - {}", nameOf(act), rep);
		r.lU.clear(); r.lL.clear(); r.lC.clear(); r.lUd.clear(); r.lLd.clear(); r.lCd.clear();
		r.learnStamp = 0;   // (re-read the rows)
	}

	void playSound(const char* kind, Actor* a, float volume);   // (below)

	// 1.2.16z: how much further out (+) or in (-) each lip bone is set than the shaft alone puts it: "Upper lip: skin below its
	// bones" and "Lips feel the shaft" (each lip's nudge - its middle in full, its sides a little less)
	float lipNudge(const Receiver& r, const Config& cfg, const HeadSpec& spec, int i)
	{
		if (spec.kind == Kind::Corner)
			return r.loopC;
		if (spec.kind != Kind::Lip)
			return 0.0f;
		const bool upper = r.dir(i).z > 0.0f;
		const float side = (i == kUpperCenter || i == kBottomCenter) ? 1.0f : 0.85f;
		return upper ? cfg.upperLipSkin + r.loopU * side : r.loopL * side;
	}
	// 1.2.16z: the lip ring, each frame (see buildRingShapes). hs: the shaft round his mouth, in his mouth's frame (across,
	// forward, up from the middle of his lips at rest; world units)
	// who gets the ring (twice a second): you, then your followers, then whoever is nearest the camera - those within
	// "only this close to the camera" (you always), at most "at most this many at once"
	std::atomic<int> g_sceneGen{ 0 };   // 1.2.16z: raised on every OStim scene change (askSceneKind)
	std::mutex                         g_kindLock;
	std::unordered_map<FormID, int>    g_kindOf;
	std::unordered_map<FormID, int>    g_threadOf;   // 1.2.16z: his OStim thread (0 = the player's scene; -1 none)
	// (1.2.16z: with "only when OStim says it's oral": the man giving oral in OStim's scene - OStim's oral faction or his
	// scene's actions - picked again the moment OStim's scene changes; your own scene, OStim's thread 0, comes first)
	std::unordered_set<FormID> g_ringAllowed;
	double                     g_ringPickAt = -1e9;
	int                        g_ringPickGen = -1;
	void ringPick()
	{
		const int gen = g_sceneGen.load(std::memory_order_relaxed);
		if (g_clock - g_ringPickAt < 0.5 && gen == g_ringPickGen)
			return;
		g_ringPickAt = g_clock;
		g_ringPickGen = gen;
		const bool ostim = g_sceneFac[0] != nullptr;   // (OStim is there)
		const Config& g = Config::get();
		NiPoint3 cam;
		if (auto* pc = RE::PlayerCamera::GetSingleton(); pc && pc->cameraRoot) cam = pc->cameraRoot->world.translate;
		else if (auto* pl = RE::PlayerCharacter::GetSingleton()) cam = pl->GetPosition();
		struct C { FormID id; int rank; float dist; };
		std::vector<C> c;
		for (auto& [id, r] : g_receivers) {
			if (r.ringKey.empty() || !r.inScene) continue;
			auto a = r.actor.get();
			if (!a) continue;
			int tid = -1;
			{
				std::lock_guard lk(g_kindLock);
				if (auto t = g_threadOf.find(id); t != g_threadOf.end()) tid = t->second;
			}
			// (a SexLab scene - or no OStim at all - goes by the shaft near his mouth, as before)
			if (g.ringOStim && ostim && a->IsInFaction(g_sceneFac[0])) {
				const bool oral = r.sceneKind >= 1 || (g_sceneFac[1] && a->IsInFaction(g_sceneFac[1])) || (g_sceneFac[2] && a->IsInFaction(g_sceneFac[2]));
				if (!oral) continue;
			}
			const int   rank = (a->IsPlayerRef() || tid == 0) ? 0 : a->IsPlayerTeammate() ? 1 : 2;
			// (whoever has it now keeps it unless clearly beaten - near the edge or neck and neck it doesn't flick between them)
			const bool  has  = g_ringAllowed.contains(id);
			const float dist = (a->GetPosition() - cam).Length() * (has ? 0.8f : 1.0f);
			if (rank > 0 && dist > g.ringDistance * (rank == 1 ? 1.1f : 1.0f)) continue;   // (your followers: 10% further)
			c.push_back({ id, rank, dist });
		}
		std::sort(c.begin(), c.end(), [](const C& a, const C& b) { return a.rank != b.rank ? a.rank < b.rank : a.dist < b.dist; });
		g_ringAllowed.clear();
		for (std::size_t i = 0; i < c.size() && static_cast<int>(i) < g.ringMax; ++i) g_ringAllowed.insert(c[i].id);
	}
	void ringSolve(Receiver& r, const Config& cfg, const std::vector<NiPoint3>& hs, float* want, bool fitting)
	{
		r.ringActive = false;
		const Config& g = Config::get();
		ringPick();
		bool allowed = false;
		if (auto a = r.actor.get()) allowed = g_ringAllowed.contains(a->GetFormID());
		bool live = !r.ringKey.empty() && ringLive(r.ringKey);
		if (!live && g.ringOn && allowed && !r.ringKey.empty() && !r.ringToldWait) {
			r.ringToldWait = true;
			logs::info("DeepFit: lip ring - MFEE does not have {}'s ring shapes yet - his lips fitted the old way until the next game start", r.ringKey);
		}
		auto it = (!g.ringOn || !cfg.ringHead || r.ringKey.empty() || !allowed || !live) ? g_ringInfo.end() : g_ringInfo.find(r.ringKey);
		if (it == g_ringInfo.end() || !it->second.ok) {
			// (handed back - the lip ring eases off rather than snapping, while the lip bones ease back in)
			for (auto& v : r.ringVal) v = v < 0.5f ? 0.0f : v * 0.75f;
			for (auto& v : r.ringRim) v = v * 0.75f;
			r.ringJaw = r.ringJaw * 0.75f;
			return;
		}
		const RingInfo& ri = it->second;
		const std::size_t ns = ri.names.size();
		if (r.ringVal.size() != ns) { r.ringVal.assign(ns, 0.0f); r.ringSent.assign(ns, -1); }
		std::vector<float> to(ns, 0.0f);
		auto set = [&](int i, float v) { if (i >= 0 && static_cast<std::size_t>(i) < ns) to[i] = v; };
		// the shaft's outline at his lips (in his face's units)
		const float sc = (r.head && r.head->world.scale > 1e-4f) ? r.head->world.scale : 1.0f;
		float zT = -1e9f, zB = 1e9f, xL = 1e9f, xR = -1e9f;
		for (auto& p : hs)
			if (std::fabs(p.y) < 0.6f * sc && p.x * p.x + p.z * p.z < 64.0f * sc * sc) {
				zT = std::max(zT, p.z); zB = std::min(zB, p.z); xL = std::min(xL, p.x); xR = std::max(xR, p.x);
			}
		if (fitting && zT > zB + 0.2f * sc && xR > xL + 0.2f * sc) {
			r.ringActive = true;
			constexpr float margin = 0.04f;
			float cx = 0.5f * (xL + xR) / sc, cz = 0.5f * (zT + zB) / sc;
			float Rx = 0.5f * (xR - xL) / sc + margin, Rz = 0.5f * (zT - zB) / sc + margin;
			// 1.2.16z: the shaft's real outline where it crosses his lips - cut square across it (its own thickness and width),
			// then leaned as it goes through his face. A straight slab through his face read a slanted shaft far too tall (6.4
			// for a 4.8 one) and its middle too low: his jaw opened too far and his lips stood off it
			const float slabRx = Rx, slabRz = Rz;
			{
				NiPoint3 m(0, 0, 0);
				int      n = 0;
				const float lim = 36.0f * sc * sc;
				for (auto& p : hs)
					if (p.y < 3.0f * sc && p.y > -6.0f * sc && p.x * p.x + p.z * p.z < lim) { m += p; ++n; }
				if (n >= 24) {
					m = m * (1.0f / n);
					float cxx = 0, cxy = 0, cxz = 0, cyy = 0, cyz = 0, czz = 0;
					for (auto& p : hs)
						if (p.y < 3.0f * sc && p.y > -6.0f * sc && p.x * p.x + p.z * p.z < lim) {
							const NiPoint3 d = p - m;
							cxx += d.x * d.x; cxy += d.x * d.y; cxz += d.x * d.z; cyy += d.y * d.y; cyz += d.y * d.z; czz += d.z * d.z;
						}
					NiPoint3 v(0.0f, -1.0f, 0.0f);
					for (int it = 0; it < 16; ++it) {
						NiPoint3 w(cxx * v.x + cxy * v.y + cxz * v.z, cxy * v.x + cyy * v.y + cyz * v.z, cxz * v.x + cyz * v.y + czz * v.z);
						const float lw = w.Length();
						if (lw < 1e-6f) break;
						v = w * (1.0f / lw);
					}
					if (v.y > 0.0f) v = v * -1.0f;
					if (v.y < -0.5f) {   // (going into his mouth, not across it)
						NiPoint3 ux = NiPoint3(1.0f, 0.0f, 0.0f) - v * v.x;
						ux = ux.Length() > 1e-4f ? ux * (1.0f / ux.Length()) : NiPoint3(1.0f, 0.0f, 0.0f);
						const NiPoint3 uz(v.y * ux.z - v.z * ux.y, v.z * ux.x - v.x * ux.z, v.x * ux.y - v.y * ux.x);
						const float ay = std::max(std::fabs(v.y), 0.5f);
						// (1.2.16z: cut at his lips' front and again as deep as his lips' edge goes - his corners sit 1.3-1.5 back on
						// this head, where the shaft is wider than at the front of his lips: read at the front only, his corners were
						// laid inside the shaft. Its widest and tallest are used; its middle from the front cut)
						bool  any = false;
						float bRx = 0.0f, bRz = 0.0f;
						for (const float yk : { 0.6f, 0.0f, -0.75f, -1.5f }) {
							// (1.2.16z: + half a unit outside his lips while it is going in fast - the part about to come in: on a fast
							// thrust his mouth opened a beat late and the shaft went through his lips)
							if (yk > 0.1f && r.vel < 4.0f) continue;
							const NiPoint3 org = m - v * ((m.y - yk * sc) / v.y);   // (where its middle line is that deep)
							float zl = 1e9f, zh = -1e9f, xl = 1e9f, xh = -1e9f;
							int   cut = 0;
							for (auto& p : hs) {
								const NiPoint3 q = p - org;
								const float    sAl = q.Dot(v);
								if (std::fabs(sAl) > 0.5f * sc)
									continue;
								const NiPoint3 d = q - v * sAl;
								const float    px = d.Dot(ux), pz = d.Dot(uz);
								if (px * px + pz * pz > lim)
									continue;
								zl = std::min(zl, pz); zh = std::max(zh, pz); xl = std::min(xl, px); xh = std::max(xh, px);
								++cut;
							}
							if (cut < 8 || zh <= zl + 0.3f * sc || xh <= xl + 0.3f * sc)
								continue;
							if (yk == 0.0f) {
								const NiPoint3 mid = org + ux * (0.5f * (xl + xh)) + uz * (0.5f * (zl + zh));   // (the cut's own middle, on his lips)
								cx = mid.x / sc;
								cz = mid.z / sc;
							}
							bRx = std::max(bRx, 0.5f * (xh - xl) / sc * std::sqrt(1.0f + (v.x / ay) * (v.x / ay)) + margin);
							if (yk > -1.0f)   // (1.2.16z: its height from his lips' front - the deep cut's taller reading laid his lower lip under the shaft with a gap)
								bRz = std::max(bRz, 0.5f * (zh - zl) / sc * std::sqrt(1.0f + (v.z / ay) * (v.z / ay)) + margin);
							any = true;
						}
						if (any) {
							Rx = std::min(bRx, slabRx * 1.3f);   // (a bad cut never more than a third past the straight one)
							Rz = std::min(bRz, slabRz);
						}
					}
				}
			}
			// (1.2.16z: its top and bottom straight across the middle of his lips, where his lips' middles close on it - the
			// cuts read a slanted or ridged shaft taller there by half a unit and more, its middle low: his lower lip hung under it)
			float mT = -1e9f, mB = 1e9f;   // (z36: kept - the outline is made to cover them after the mouth's reading below)
			{
				for (auto& p : hs)
					if (std::fabs(p.x - cx * sc) < 0.75f * sc && std::fabs(p.y) < 0.75f * sc) { mT = std::max(mT, p.z / sc); mB = std::min(mB, p.z / sc); }
				if (mT > mB + 0.5f && mT - mB < 2.0f * Rz + 1.0f) {
					Rz = 0.5f * (mT - mB) + margin;
					cz = 0.5f * (mT + mB);
				}
			}
			// (1.2.16z: never taller or wider than the mouth's own reading, and its middle within that reading's top and bottom)
			if (r.measOk && r.measH > 0.2f * sc) {
				Rz = std::min(Rz, 0.5f * r.measH / sc + margin);
				Rx = std::min(Rx, 0.5f * r.measW / sc + margin + 0.25f);
				const float top = r.measZT / sc, bot = r.measZB / sc;
				const float lo = bot + Rz - margin, hi = top - Rz + margin;
				if (top > bot) cz = lo <= hi ? std::clamp(cz, lo, hi) : 0.5f * (lo + hi);
			}
			// z36: ... but never inside the shaft's own top and bottom straight across the middle of his lips: the mouth's reading
			// lagged a big one by 0.3-0.7 at the bottom (a horse's), and his lower lip sat inside it while his jaw went down
			if (mT > mB + 0.5f && mT - mB < 2.0f * Rz + 3.0f) {
				const float t = std::max(cz + Rz, mT + 0.5f * margin), b = std::min(cz - Rz, mB - 0.5f * margin);
				cz = 0.5f * (t + b);
				Rz = 0.5f * (t - b);
			}
			// 1.2.16z: the outline smoothed over time - read fresh each frame it jumped about as the shaft slid and his head bobbed
			// (its middle up to a unit and a half between readings) and his jaw jittered on the way in. It widens quickly and
			// narrows slowly, so a thicker part arriving is never late
			{
				const float dt = static_cast<float>(std::clamp(g_clock - r.ringSecAt, 0.0, 0.25));
				if (r.ringSecAt < 0.0 || g_clock - r.ringSecAt > 0.5) { r.ringSec[0] = cx; r.ringSec[1] = cz; r.ringSec[2] = Rx; r.ringSec[3] = Rz; }
				else {
					const float kc = 1.0f - std::exp(-dt / 0.12f);
					r.ringSec[0] += (cx - r.ringSec[0]) * kc;
					r.ringSec[1] += (cz - r.ringSec[1]) * kc;
					for (int i = 2; i < 4; ++i) {
						const float want = i == 2 ? Rx : Rz;
						r.ringSec[i] += (want - r.ringSec[i]) * (1.0f - std::exp(-dt / (want > r.ringSec[i] ? 0.06f : 0.15f)));
					}
				}
				r.ringSecAt = g_clock;
				cx = r.ringSec[0]; cz = r.ringSec[1]; Rx = r.ringSec[2]; Rz = r.ringSec[3];
			}
			// z37: and after the smoothing, the top and bottom kept on the shaft straight across the middle of his lips - not inside
			// it, and not more than half a unit off it (the outline read 2 units over a shaft going in at a slant: his upper lip
			// stood off it and his lips never closed round it)
			if (mT > mB + 0.5f && mT - mB < 2.0f * Rz + 3.0f) {
				// (z54: his lower lip at most 0.15 under the shaft - 0.5 left it hanging under it with a gap; the log read 0.46 every time)
				const float t = std::clamp(cz + Rz, mT + 0.05f, mT + 0.5f), b = std::clamp(cz - Rz, mB - 0.15f, mB - 0.02f);
				cz = 0.5f * (t + b);
				Rz = 0.5f * (t - b);
			}
			// z41: and as wide and as high as the shaft just inside his lips (a unit in) - near the base of a thick one it widens
			// fast behind his lips, and his upper lip's sides and his corners, fitted at his lips, had it come through them
			{
				float dT = -1e9f, dW = 0.0f;
				int   n = 0;
				for (auto& p : hs) {
					const float y = p.y / sc;
					if (y > -1.7f && y < -0.7f && std::fabs(p.x / sc - cx) < Rx + 2.0f && p.z / sc > cz - Rz - 1.0f) {
						dT = std::max(dT, p.z / sc);
						if (std::fabs(p.z / sc - cz) < 0.5f * Rz) dW = std::max(dW, std::fabs(p.x / sc - cx));
						++n;
					}
				}
				if (n >= 8) {
					if (dW > Rx && dW < Rx + 1.5f) Rx = dW;
					// (z50: its width only - not its height. The shaft rising behind his lips (angled up to the roof of his mouth)
					// lifted his upper lip up to 1.5 over the shaft at his lips, up into his nose with the shaft below his teeth:
					// his upper lip stays as low as the shaft at his lips lets it)
					(void)dT;
				}
			}
			// the jaw: his lower lip down to the shaft's underside (its share), its own swing kept to its full range
			float drop = std::max(0.0f, ri.lowerZ - (cz - Rz));
			{   // z36: his jaw (and chin) held near its widest through a stroke - it rose and fell with the shaft's thickness at his
				// lips on every stroke and his chin wobbled like jelly. It opens at once and closes over about a second; his lips
				// still close tight on the thinner part (the ring moves them from wherever the jaw puts them)
				const float dt = static_cast<float>(std::clamp(g_clock - r.jawHoldAt, 0.0, 0.25));
				r.jawHoldAt = g_clock;
				if (drop >= r.jawHold) r.jawHold += (drop - r.jawHold) * (1.0f - std::exp(-dt / 0.07f));   // (z41: eased over a few frames - it jumped open)
				else r.jawHold += (drop - r.jawHold) * (1.0f - std::exp(-dt / 0.9f));
				drop = std::min(r.jawHold, drop + 0.3f);   // (z53: 0.3, not 0.8 - his lower lip hung open under a thinner part)   // (z38: at most 0.8 past what the shaft needs - held wider, his lower lip hung open under it)
			}
			const float jaw = ri.jawPart > 0.05f ? std::clamp(cfg.ringJawShare * drop / ri.jawPart, 0.0f, cfg.ringJawCap) : 0.0f;
			const float j1 = std::min(jaw, 1.0f), jz = std::max(jaw - 1.0f, 0.0f);
			want[0] = 100.0f * j1;
			want[1] = 0.0f; want[2] = 0.0f; want[kMouthWide] = 0.0f; want[kLowerRound] = 0.0f;   // (the ring shapes his opening)
			set(ri.iJawDrop, 100.0f * std::min(jz, 1.0f));
			if (g.debugLog && g_clock - r.ringLogAt > 2.0) {
				r.ringLogAt = g_clock;
				logs::info("DeepFit: lip ring - shaft at his lips {:.2f} x {:.2f} (straight cut {:.2f} x {:.2f}; middle {:.2f} across, {:.2f} up); his lower lip {:.2f} up, to drop {:.2f}; jaw {:.2f} (lips part {:.2f} with it at full), his jaw now {:.0f}, widen {:.0f}",
					2.0f * Rx, 2.0f * Rz, 2.0f * slabRx, 2.0f * slabRz, cx, cz, ri.lowerZ, drop, jaw, ri.jawPart, r.morph[0], r.morph[2]);
				logs::info("DeepFit: lip ring -   (pull-out hold {:.2f}, opening ease {:.2f}, jaw units {:.2f}, morph max {:.0f})", cfg.pullOutHold, cfg.openEase, cfg.jawUnits, cfg.morphMax);
				// (1.2.16z: a check on the outline - the shaft's own top and bottom straight across the middle of his lips this frame,
				// and the mouth's own reading - against the ring's (smoothed) top and bottom)
				{
					float mT = -1e9f, mB = 1e9f;
					for (auto& p : hs)
						if (std::fabs(p.x) < 0.75f * sc && std::fabs(p.y) < 0.75f * sc) { mT = std::max(mT, p.z / sc); mB = std::min(mB, p.z / sc); }
					logs::info("DeepFit: lip ring -   its top / bottom at the middle of his lips: ring {:+.2f} / {:+.2f}, the shaft there now {} , the mouth's reading {}",
						cz + Rz - margin, cz - Rz + margin, mT > mB ? std::format("{:+.2f} / {:+.2f}", mT, mB) : std::string("(none)"),
						r.measOk ? std::format("{:+.2f} / {:+.2f}", r.measZT / sc, r.measZB / sc) : std::string("(none)"));
				}
			}
			// (1.2.16z: from where his jaw really is - eased, and held open by other settings - not where it was asked to go: the
			// jaw sat at 90 while the ring took it as 44, and his lower lip hung under the shaft instead of on it)
			// (and a gag's extra drop, and after a finish - sent on top of it: his lips and lower teeth were left behind his jaw, like a breath)
			const float jNow = std::clamp((r.morph[0] + r.jawExtraNow) / 100.0f, 0.0f, 1.0f);
			const float jzNow = (ri.iJawDrop >= 0 && static_cast<std::size_t>(ri.iJawDrop) < r.ringVal.size()) ? std::clamp(r.ringVal[ri.iJawDrop] / 100.0f, 0.0f, 1.0f) : 0.0f;
			// each edge vertex's place on the outline (the lips' middles spread round its sides), and how far it has to go
			const int nE = static_cast<int>(ri.edge.size());
			std::vector<float> ex(nE), ez(nE);
			std::vector<float> txs(nE), tzs(nE);
			float lowLiftMost = 0.0f; int lowLiftN = 0;   // z69
			float upLiftMost = 0.0f; int upLiftN = 0;
			const float wNow = std::clamp(r.morph[2] / 100.0f, 0.0f, 1.0f);
			for (int e = 0; e < nE; ++e) {
				const bool  up = ri.ang[e] <= kRingPi + 1e-4f;
				const float t0 = up ? (kRingPi - ri.ang[e]) / kRingPi : (ri.ang[e] - kRingPi) / kRingPi;
				const float t1 = t0 - cfg.ringSpread * std::sin(2.0f * kRingPi * t0) / (2.0f * kRingPi);
				const float a = up ? kRingPi * (1.0f - t1) : kRingPi * (1.0f + t1);
				// (1.2.16z: squared off - "opening squareness" - and the corners stretched past the shaft's sides: a plain oval
				// left a V of a lower lip on this head and his corners right at the shaft's sides)
				const float ca = std::cos(a), sa = std::sin(a), pw = 2.0f / std::max(cfg.ringSquare, 2.0f);
				const float cc = std::copysign(std::pow(std::fabs(ca), pw), ca), ss = std::copysign(std::pow(std::fabs(sa), pw), sa);
				const float c4 = ca * ca * ca * ca;
				float tx = cx + (Rx + cfg.ringCornerOut * c4) * cc, tz = cz + Rz * ss;
				NiPoint3 cur = ri.edgeRest[e] + ri.jawEdge[e] * jNow + NiPoint3(0, 0, ri.jawEdge[e].z) * jzNow;
				if (e < static_cast<int>(ri.widenEdge.size())) cur += ri.widenEdge[e] * wNow;
				// z39: his lips' sides and corners never drawn in narrower than they are - pulled in to the shaft's width at his lips,
				// his corners cut into a shaft that is wider just behind them (a thick one's base), and it showed through his cheek
				// (z50: eased in from the sides, not switched on past a point - the switch left a kink in his upper lip's line)
				if (std::fabs(tx - cx) < std::fabs(cur.x - cx) && (tx - cx) * (cur.x - cx) >= 0.0f) {
					const float u = std::clamp((std::fabs(ca) - 0.3f) / 0.4f, 0.0f, 1.0f);
					tx += (cur.x - tx) * u * u * (3.0f - 2.0f * u);
				}
				// (his upper teeth hold his upper lip: past "upper lip rises at most" it gives only a third as much - a hard stop left
				// a thick shaft deep in going straight through his upper lip)
				// (1.2.16z: "upper lip rises at most" grows with the shaft - set for a man's, a horse's 7.5 units tall at his lips
				// and riding high left his upper lip two units short of it, the shaft through it)
				if (up) {
					const float kS = std::clamp(Rz / 2.3f, 1.0f, 3.0f);   // (z34: up to 3x - a very thick one still clipped at 2.2)
					const float cap = ri.edgeRest[e].z + cfg.ringUplift * kS;
					if (tz > cap) tz = cap + (tz - cap) * std::min(0.35f + 0.25f * (kS - 1.0f) / 1.2f, 0.8f);
				}
				// (1.2.16z: pressed onto it - his upper lip's edge a little inside the shaft's top (its middle most), his lower lip's
				// a touch: laid exactly on the outline, his upper lip turned out and full stood off a horse's shaft with a gap)
				{   // (z40: pressed in less on a thick one - none past 3 units half-height - and his upper lip never left under the
					// shaft's top by "upper lip rises at most": near the base of a big one it went through his upper lip and corners)
					const float press = up ? 0.3f * std::clamp((3.0f - Rz) / 0.7f, 0.0f, 1.0f) : -0.15f;
					tz -= press * sa * sa;
					if (up) tz = std::max(tz, cz + Rz * ss - press * sa * sa);
				}
				// z42: "upper lip stands off the shaft" - the line his lips meet along is the bottom of his upper lip's red; set on the
				// shaft's top, the red's fullness and roll hung below it into the shaft (it showed through at the top of the red)
				if (up) tz += std::clamp(cfg.ringUpperClear, -1.0f, 2.0f) * sa * sa;   // (z66: below 0 too - pressed onto it)
				// z69: his lower lip onto the shaft's underside where the lip itself is now - his open jaw swings it a unit or two back
				// into his mouth, where a shaft rising into his mouth is higher than at the middle of his lips (where the outline is
				// read): it sat under the shaft with a gap and the inside of his mouth showed between
				// (and his upper lip off the shaft's top where it is now - read at the middle of his lips, a shaft rising into his mouth
				// is higher where his upper lip's edge sits, and the lip went into it)
				if (up && !ri.snout) {
					const float cy = cur.y;
					float zt = -1e9f; int nt = 0;
					for (auto& p : hs) {
						const float py = p.y / sc, px = p.x / sc;
						if (std::fabs(py - cy) < 0.5f && std::fabs(px - tx) < 0.5f) { zt = std::max(zt, p.z / sc); ++nt; }
					}
					const float clear = std::max(std::clamp(cfg.ringUpperClear, -1.0f, 2.0f), 0.0f) * sa * sa;
					if (nt >= 2 && zt + clear > tz && zt + clear - tz < 2.0f) {
						const float side = std::clamp(1.0f - (std::fabs(tx - cx) - 0.6f * Rx) / std::max(0.4f * Rx, 0.1f), 0.0f, 1.0f);
						const float lift = (zt + clear - tz) * side;
						if (lift > 0.0f) { tz += lift; ++upLiftN; upLiftMost = std::max(upLiftMost, lift); }
					}
				}
				if (!up && !ri.snout) {
					const float cy = cur.y;
					float zb = 1e9f; int nb = 0;
					for (auto& p : hs) {
						const float py = p.y / sc, px = p.x / sc;
						if (std::fabs(py - cy) < 0.5f && std::fabs(px - tx) < 0.5f) { zb = std::min(zb, p.z / sc); ++nb; }
					}
					if (nb >= 2 && zb > tz && zb - tz < 3.0f) {
						const float side = std::clamp(1.0f - (std::fabs(tx - cx) - 0.6f * Rx) / std::max(0.4f * Rx, 0.1f), 0.0f, 1.0f);
						const float lift = (zb - 0.1f - tz) * side;
						if (lift > 0.0f) { tz += lift; ++lowLiftN; lowLiftMost = std::max(lowLiftMost, lift); }
					}
				}
				// 1.2.16z: a long snout - only the front of the mouth, across the shaft's width, closes round it (its edge over the
				// shaft's top or under its bottom, where it is at that point across), the rest of its line stays as the jaw puts it;
				// and the upper jaw is never drawn down (bone under the scales)
				if (ri.snout) {
					const float dx = ri.edgeRest[e].x - cx, half = Rx + 0.3f;
					const float u = std::fabs(dx) / half;
					const float fade = u <= 1.0f ? 1.0f : std::clamp(1.0f - (u - 1.0f) * half / 1.2f, 0.0f, 1.0f);
					const float arc = std::sqrt(std::max(0.0f, 1.0f - std::min(u, 1.0f) * std::min(u, 1.0f)));
					// (z31: a snout's upper jaw stands just off the shaft's top - pressed 0.3 into it, it clipped through a big one)
					float sz = up ? cz + Rz * arc + 0.25f * arc : cz - Rz * arc + 0.1f * arc;
					tx = cur.x;
					tz = cur.z + (sz - cur.z) * fade;
					if (up && tz < cur.z) tz = cur.z;
				}
				ex[e] = tx - cur.x; ez[e] = tz - cur.z;
				txs[e] = tx; tzs[e] = tz;
			}
			// his corners out to the shaft's sides with his widening shape (as far as it goes - the ring does the rest)
			if (!ri.snout && ri.widenPart > 0.05f && ri.cornerL >= 0 && ri.cornerR >= 0) {
				const float needR = txs[ri.cornerR] - ri.edgeRest[ri.cornerR].x, needL = ri.edgeRest[ri.cornerL].x - txs[ri.cornerL];
				want[2] = 100.0f * std::clamp(0.5f * (needR + needL) / ri.widenPart, 0.0f, 1.0f);
			}
			for (int k = 0; k < kRingK; ++k) {
				float ax = 0.0f, az = 0.0f;
				for (int e = 0; e < nE; ++e) { const float pv = ri.pinv[static_cast<std::size_t>(k) * nE + e]; ax += pv * ex[e]; az += pv * ez[e]; }
				for (int c = 0; c < 2; ++c) {
					const float a = c ? az : ax, n = std::clamp(a, -kRingNearUnits, kRingNearUnits), f = std::clamp((a - n) / kRingFarUnits, -1.0f, 1.0f);
					set(ri.iN[k][c][n >= 0 ? 0 : 1], 100.0f * std::fabs(n) / kRingNearUnits);
					set(ri.iF[k][c][f >= 0 ? 0 : 1], 100.0f * std::fabs(f));
				}
			}
			if (g.debugLog && r.ringLogAt == g_clock) {   // (the ring's own moves: how far his lips still had to go past the jaw and widening)
				auto eOf = [&](int v) { for (int e = 0; e < nE; ++e) if (ri.edge[e] == v) return e; return -1; };   // (the lips' middles are kept as vertices)
				auto at = [&](int e) { return (e >= 0 && e < nE) ? std::format("{:+.2f}/{:+.2f}", ex[e], ez[e]) : std::string("-"); };
				logs::info("DeepFit: lip ring -   lips onto the shaft where they are now: lower lip {} points lifted (at most {:.2f}), upper lip {} lifted off it (at most {:.2f})", lowLiftN, lowLiftMost, upLiftN, upLiftMost);   // z69
				logs::info("DeepFit: lip ring -   the ring moves (across/up): upper lip middle {}, lower lip middle {}, left corner {}, right corner {}",
					at(eOf(ri.upperMid)), at(eOf(ri.lowerMid)), at(ri.cornerL), at(ri.cornerR));
				// (1.2.16z: every point of his lips' line, left to right - where it is across, where it rests (up), and how far the
				// ring moves it (across / up): the horns at a woman's upper lip ends)
				for (int side = 0; side < 2; ++side) {
					std::vector<int> es;
					for (int e = 0; e < nE; ++e) if ((ri.ang[e] <= kRingPi + 1e-4f) == (side == 0)) es.push_back(e);
					std::sort(es.begin(), es.end(), [&](int a, int b) { return ri.edgeRest[a].x < ri.edgeRest[b].x; });
					std::string line;
					for (int e : es) line += std::format(" {:+.1f}@{:+.2f}:{:+.2f}/{:+.2f}", ri.edgeRest[e].x, ri.edgeRest[e].z, ex[e], ez[e]);
					logs::info("DeepFit: lip ring -   {} lip line (across@rest up: moves across/up):{}", side == 0 ? "upper" : "lower", line);
				}
			}
			// his cheeks: out where the shaft would be inside them (and their thickness)
			const float R = 0.5f * (Rx + Rz);
			for (int dpt = 0; dpt < 3; ++dpt)
				for (int a8 = 0; a8 < 8; ++a8) {
					const float aa = a8 * kRingPi / 4.0f;
					const float need = R + cfg.ringCheek + (std::cos(aa) * cx + std::sin(aa) * cz) - ri.cheekR[static_cast<std::size_t>(dpt * 8 + a8)];
					set(ri.iCheek[static_cast<std::size_t>(dpt * 8 + a8)], 100.0f * std::clamp(need / kRingCheekUnits, 0.0f, 1.0f));
				}
			set(ri.iFwd, ri.snout ? 0.0f : 100.0f * std::clamp(cfg.ringForward * (0.4f + 0.6f * jNow), 0.0f, 1.0f));
			set(ri.iCornerBack, ri.snout ? 0.0f : 100.0f * std::clamp(0.5f * cfg.ringCornerBack * (0.3f + 0.7f * jNow), 0.0f, 1.0f));   // z66
			set(ri.iBack, ri.snout ? 0.0f : 100.0f * std::clamp(-cfg.ringForward * (0.4f + 0.6f * jNow), 0.0f, 1.0f));   // z66: below 0 - drawn back   // (1.2.16z: not a snout's scaled lips)
			// (1.2.16z: his upper lip turned out further the higher the ring lifts it - lifted straight up under his nose it folded in
			// on itself and looked caved in; rolled out it lies forward over the top of the shaft)
			float lift = 0.0f;
			for (int e = 0; e < nE; ++e) if (ri.edge[e] == ri.upperMid) { lift = std::max(ez[e], 0.0f); break; }
			set(ri.iRollU, ri.snout ? 0.0f : 100.0f * std::clamp(cfg.ringRoll + 0.35f * std::max(lift - 0.3f, 0.0f), 0.0f, 1.0f));
			set(ri.iRollL, ri.snout ? 0.0f : 100.0f * cfg.ringRoll);
			// the inside of his mouth: each rim node as far as the lips' edge near it moves (the ring's shapes and the jaw's drop
			// past its full swing - the maw's own jaw shape does the rest)
			// (1.2.16z: in the same frame the ring is placed in - his mouth's across / forward / up, from his lip bones - and as far as
			// the ring's shapes really move his lips now (their eased values), not where they were asked to go: through the maw's
			// skin space the inside of his mouth came away from his lips)
			if (r.head && r.axesOk) {
				const NiTransform& HW = r.head->world;
				auto toBone = [&](const NiPoint3& m) { return HW.rotate.Transpose() * (r.fx * m.x + r.fy * m.y + r.fz * m.z); };
				if (r.ringRimKey != r.ringKey) {   // (which edge vertices are near each rim node: worked out once for his face)
					r.ringRimW.assign(kMouthRimN, {});
					for (int q = 0; q < kMouthRimN; ++q) {
						r.ringRimFall[q] = 0.0f;
						for (int i = 0; i < r.nspecs(); ++i)
							if (r.specs[i].name == kMouthRim[q] && r.bones[i].valid && r.bones[i].node && r.bones[i].parent) {
								const NiPoint3 t = (r.bones[i].parent->world * r.bones[i].restLocal - r.mouthC) * (1.0f / sc);
								const float    px = t.Dot(r.fx), pz = t.Dot(r.fz);
								std::vector<float> d(nE);
								float dmin = 1e9f;
								for (int e = 0; e < nE; ++e) { d[e] = std::hypot(px - ri.edgeRest[e].x, pz - ri.edgeRest[e].z); dmin = std::min(dmin, d[e]); }
								float sum = 0.0f;
								for (int e = 0; e < nE; ++e)
									if (const float w = std::exp(-(d[e] - dmin) * (d[e] - dmin) / (2.0f * 0.6f * 0.6f)); w > 0.05f) { r.ringRimW[q].push_back({ e, w }); sum += w; }
								for (auto& [e, w] : r.ringRimW[q]) w /= sum;
								r.ringRimFall[q] = std::clamp(1.0f - std::max(0.0f, dmin - 0.5f) / 3.0f, 0.0f, 1.0f);   // (his cheeks' and muzzle's: less, by how far from his lips)
								if (Config::get().debugLog)
									logs::info("DeepFit: lip ring - inner mouth {} {:.2f} from his lips ({} edge points, {:.0f}%)", kMouthRim[q], dmin, r.ringRimW[q].size(), r.ringRimFall[q] * 100.0f);
								break;
							}
					}
					if (std::any_of(r.ringRimW.begin(), r.ringRimW.end(), [](auto& w) { return !w.empty(); }))
						r.ringRimKey = r.ringKey;   // (else tried again next frame - his lip bones not found yet)
				}
				// each ring point's move now, from its shapes' values (near + far, out - back)
				float kx[kRingK], kz[kRingK];
				auto v = [&](int i) { return (i >= 0 && static_cast<std::size_t>(i) < r.ringVal.size()) ? r.ringVal[i] / 100.0f : 0.0f; };
				for (int k = 0; k < kRingK; ++k) {
					kx[k] = (v(ri.iN[k][0][0]) - v(ri.iN[k][0][1])) * kRingNearUnits + (v(ri.iF[k][0][0]) - v(ri.iF[k][0][1])) * kRingFarUnits;
					kz[k] = (v(ri.iN[k][1][0]) - v(ri.iN[k][1][1])) * kRingNearUnits + (v(ri.iF[k][1][0]) - v(ri.iF[k][1][1])) * kRingFarUnits;
				}
				const bool mawOwn = mawRingLive(ri.mawTri, ri.mawExt) ; // (z68: its own shapes again, at its rim)   // (its own ring shapes move it: the rim nodes only the jaw's drop)
				for (int q = 0; q < kMouthRimN; ++q) {
					NiPoint3 m;
					if (mawOwn)
						;   // (1.2.16z: its own copy of his face's shapes moves it - the jaw's drop past full too)
					else if (static_cast<std::size_t>(q) < r.ringRimW.size())
						for (auto& [e, w] : r.ringRimW[q]) {
							float dx = 0.0f, dz = 0.0f;
							for (int k = 0; k < kRingK; ++k) {
								const float sh = ri.share[static_cast<std::size_t>(e) * kRingK + k];
								dx += sh * kx[k];
								dz += sh * kz[k];
							}
							m += NiPoint3(dx, 0.0f, dz + ri.jawEdge[e].z * jzNow) * w;
						}
					r.ringRimTo[q] = toBone(m * r.ringRimFall[q]);
				}
				int lm = 0;   // (his lower lip's middle - kept as a vertex: its place among the edge's)
				for (int e = 0; e < nE; ++e) if (ri.edge[e] == ri.lowerMid) { lm = e; break; }
				// (1.2.16z: the whole of his jaw's move at his lower lip - its shape and its drop past full - for the inside of his mouth's
				// jaw nodes and his lower teeth: they have no jaw shape of their own and his jaw bones stand down with the ring, so the
				// lower gums and teeth stayed up while his jaw opened)
				// (down as his lower lip goes, but only a third of its swing back into his mouth: all of it pushed the floor of his mouth
				// back through his throat under his chin with a horse)
				const NiPoint3 jm = ri.jawEdge[lm];
				r.ringJawTo = nE ? toBone(NiPoint3(jm.x * jNow, jm.y * jNow * 0.33f, jm.z * jNow + jm.z * jzNow)) : NiPoint3();
				// z62: a human maw opens with its own jaw shape (DeepFit's DF_humanmaw.tri, as its teeth and gums do) - its jaw nodes add only
				// the drop past the jaw's full swing; given the whole swing as well, the floor of his mouth went down twice and his lower
				// teeth and gum floated above it
				std::string mawKind = ri.mawExt;
				for (auto& cc : mawKind) cc = static_cast<char>(std::tolower(static_cast<unsigned char>(cc)));
				// z68: every one of DeepFit's own maws (Argonian, Khajiit too) - their shape files (DF_argonianmaw.tri ...) open them with
				// PPA_JawWide as well: with the whole swing on the jaw nodes on top, an Argonian's whole inside of the mouth and lower
				// teeth dropped twice as far, out under his jaw, with the ring on
				const float jSw = (mawKind.find("humanmaw") != std::string::npos || mawKind.find("humanfemalemaw") != std::string::npos || isOwnMawName(ri.mawTri)) ? 0.0f : jNow;
				for (int k = 0; k < 3; ++k)
					r.ringJawN[k] = ri.jawNodeOk ? toBone(NiPoint3(ri.jawNode[k].x * jSw, ri.jawNode[k].y * jSw, ri.jawNode[k].z * (jSw + jzNow))) :
					                               r.ringJawTo * (k == 0 ? 1.0f : k == 1 ? 0.75f : 0.45f);
				// z38: and the ring's own pull on his lower lip past the jaw's (down onto the shaft's underside) - his lower teeth and
				// the front of the floor of his mouth hung in the middle of his open mouth while his lower lip went on down
				if (nE && lm < static_cast<int>(ez.size())) {
					const float extra = std::min(0.0f, ez[lm]);
					static const float kShare[3] = { 0.85f, 0.4f, 0.15f };
					for (int k = 0; k < 3; ++k) r.ringJawN[k] += toBone(NiPoint3(0.0f, 0.0f, extra * kShare[k]));
				}
			}
		}
		if (!r.ringActive) {
			for (auto& v : r.ringRimTo) v = NiPoint3();
			r.ringJawTo = NiPoint3();
		}
		for (int q = 0; q < kMouthRimN; ++q) r.ringRim[q] += (r.ringRimTo[q] - r.ringRim[q]) * 0.5f;
		r.ringJaw = r.ringJawTo;   // (1.2.16z: straight away - eased here and again on the nodes, the lower teeth lagged the gums)
		for (std::size_t i = 0; i < ns; ++i) r.ringVal[i] += (to[i] - r.ringVal[i]) * 0.5f;
	}

	// 1.2.16z: no shaft (or out of the scene): the ring and the inside of his mouth with it ease off
	void ringRelax(Receiver& r)
	{
		r.ringActive = false;
		for (auto& v : r.ringVal) v = v < 0.5f ? 0.0f : v * 0.75f;
		for (auto& v : r.ringRim) v = v * 0.75f;
		r.ringJaw = r.ringJaw * 0.75f;
	}
	bool ringIdle(const Receiver& r)
	{
		for (auto v : r.ringSent) if (v > 0) return false;
		for (auto& v : r.ringRim) if (v.Dot(v) > 1e-6f) return false;
		return r.ringJaw.Dot(r.ringJaw) <= 1e-6f;
	}

	void solve(Receiver& r, const std::vector<NiPoint3>& shaft, float delta, bool preview = false)
	{
		auto& cfg = cfgOf(r);
		r.full = false;

		// rest world position of every driven bone
		NiPoint3 rest[kMaxSpecs];
		for (int i = 0; i < r.nspecs(); ++i) {
			auto& b = r.bones[i];
			if (b.valid)
				rest[i] = b.parent->world * b.restLocal;
		}
		// 0.1.3: his face's own axes, from the mouth itself - right from corner to corner, forward towards the head's
		// magic node (in front of his face), up from the two. The head bone's axes are not right / forward / up
		// (0.1.2 pushed only the lower lip, always to its limit, and never the upper lip or the corners).
		{
			const NiTransform& H = r.head->world;
			NiPoint3 X = norm(H.rotate * NiPoint3(1, 0, 0));
			if (r.bones[7].valid && r.bones[6].valid) {
				const NiPoint3 across = rest[7] - rest[6];   // Corner Lip Right - Corner Lip Left
				if (len(across) > 0.05f)
					X = norm(across);
			}
			NiPoint3 F = r.hmag ? r.hmag->world.translate - H.translate : H.rotate * NiPoint3(0, 1, 0);
			F = F - X * dot(F, X);
			NiPoint3 Y = len(F) > 0.01f ? norm(F) : norm(H.rotate * NiPoint3(0, 1, 0));
			NiPoint3 Z = norm(NiPoint3(X.y * Y.z - X.z * Y.y, X.z * Y.x - X.x * Y.z, X.x * Y.y - X.y * Y.x));
			if (r.bones[kUpperCenter].valid && r.bones[kBottomCenter].valid && dot(rest[kUpperCenter] - rest[kBottomCenter], Z) < 0.0f) {
				X = X * -1.0f;   // corners the other way round: keep up pointing up
				Z = Z * -1.0f;
			}
			r.fx = X;
			r.fy = Y;
			r.fz = Z;
			r.axesOk = true;
			if (cfg.debugLog && !r.toldFrame) {
				r.toldFrame = true;
				const NiPoint3 hx = norm(H.rotate * NiPoint3(1, 0, 0)), hy = norm(H.rotate * NiPoint3(0, 1, 0)), hz = norm(H.rotate * NiPoint3(0, 0, 1));
				logs::info("DeepFit: face axes from the mouth (right/forward/up) against the head bone's x/y/z: right {:.2f}/{:.2f}/{:.2f}, forward {:.2f}/{:.2f}/{:.2f}, up {:.2f}/{:.2f}/{:.2f}",
					dot(X, hx), dot(X, hy), dot(X, hz), dot(Y, hx), dot(Y, hy), dot(Y, hz), dot(Z, hx), dot(Z, hy), dot(Z, hz));
			}
		}
		const NiPoint3 X = r.fx, Y = r.fy, Z = r.fz;
		const NiPoint3 C = (rest[kUpperCenter] + rest[kBottomCenter]) * 0.5f;
		r.mouthC = C;
		if (cfg.debugLog && r.head && r.toldMouthAt != r.beardHead.tri) {   // z32: for a PPA mouth override per race (PPA's own is a man's)
			r.toldMouthAt = r.beardHead.tri;
			const NiTransform& Hh = r.head->world;
			const float        hs = Hh.scale > 1e-6f ? Hh.scale : 1.0f;
			const NiPoint3     loc = Hh.rotate.Transpose() * ((C - Hh.translate) * (1.0f / hs));
			logs::info("DeepFit: his mouth sits at {:.2f}, {:.2f}, {:.2f} in his head bone's space ({}) - PPA's [Mouth.Position] Offset for this head",
				loc.x, loc.y, loc.z, r.beardHead.tri.empty() ? std::string("?") : r.beardHead.tri);
		}

		// shaft vertices in head space, relative to the mouth centre
		std::vector<NiPoint3> hs;
		hs.reserve(shaft.size());
		for (auto& v : shaft) {
			NiPoint3 p = v - C;
			hs.emplace_back(dot(p, X), dot(p, Y), dot(p, Z));
		}
		// 0.4.0: the test page - a made-up schlong straight into his mouth (no scene needed), with the chosen shape
		if (preview) {
			{   // 0.4.6: the jaw opens downward - centre it in the opening, not at the lips' middle at rest
				const float drop = headJawDrop(r);
				const float want = g_preview.autoCentre ? -0.5f * drop * std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f) : 0.0f;
				g_previewDrop += (want - g_previewDrop) * (1.0f - std::exp(-delta * 6.0f));
			}
			hs.clear();
			const auto& pv = g_preview;
			float D = std::max(pv.depth, 0.5f);
			if (pv.strokes) {   // in and out (0.4.1: its speed and length set on the test page)
				g_strokePhase += delta * std::clamp(pv.speed, 0.05f, 4.0f) * 6.2831853;
				const float L = std::clamp(pv.strokeLen, 0.0f, 0.9f);
				D *= 1.0f - L + L * std::sin(static_cast<float>(std::fmod(g_strokePhase, 6.2831853)));
			}
			float T = std::max(pv.thick, 0.2f), W = std::max(pv.width, 0.2f);
			int   pshape = pv.shape;
			if (pv.size >= 0) {   // 0.4.0: a TNG size - a plain, round schlong (1.3 half thickness at TNG's 1.0)
				const auto ts = DeepFit::GetTngSizes();
				const int  cat = pv.size == 5 ? (ts.mine >= 0 ? ts.mine : 2) : std::clamp(pv.size, 0, 4);
				T = W = 1.3f * ts.scale[cat];
				pshape = 0;
			}
			r.previewD = D;
			r.previewR = 0.5f * (T + W);
			r.previewShape = pshape;
			// 0.5.6: the rings counted back from the tip - counted from a fixed start, the last ring (its tip) moved in
			// 0.25 steps as it slid in and out, and the jaw, tongue, lips and his eyes stepped with it (a twitch at the
			// slow ends of a stroke)
			for (float sIn = D; sIn >= -3.0f; sIn -= 0.25f) {
				const float k = previewProfile(sIn, D, pshape);
				const float tipK = std::sqrt(std::clamp((D - sIn) / 0.8f, 0.0f, 1.0f));   // the rounded tip
				const float rz = T * k * std::max(tipK, 0.15f), rx = W * k * std::max(tipK, 0.15f);
				for (int a = 0; a < 16; ++a) {
					const float ang = a * 0.3926991f;
					hs.emplace_back(previewPlace(NiPoint3(rx * std::cos(ang), -sIn, rz * std::sin(ang))));
				}
			}
			r.shape = pshape == 3 ? 6 : pshape == 4 ? 7 : 0;
			r.shapeAt = g_clock;
		}

		{   // 0.5.9: the shaft's points (world) for the throat
			r.shaftWorld.clear();
			r.shaftWorld.reserve(hs.size());
			for (auto& q : hs)
				r.shaftWorld.push_back(C + X * q.x + Y * q.y + Z * q.z);
		}
		float target[kMaxSpecs] = {};
		// 0.1.4: is the shaft in his mouth at all (near the mouth centre, at the lips' depth)? Then every lip opens at least
		// MinOpen and the corners spread at least MinCorner, even where no shaft point falls in that lip's own lane
		bool inMouth = false;
		for (auto& p : hs) {
			if (std::fabs(p.y) < cfg.lipDepthSlab * 2.0f && p.x * p.x + p.z * p.z < 9.0f) {
				inMouth = true;
				break;
			}
		}
		// z99s: or deep in it - 8 units and more behind his lips, near his mouth's line (his lips at the shaft's base, where its
		// mesh ends, read nothing at his lips at the deepest part of a stroke)
		if (!inMouth && r.lastH > 0.5f)
			for (auto& p : hs)
				if (p.y < -8.0f && p.y > -40.0f && p.x * p.x + p.z * p.z < 25.0f) { inMouth = true; break; }
		// 1.2.16z: "Lips feel the shaft" - no fresh reading of his lips (the shaft out, or it off): the nudges ease away
		if (!Config::get().lipLoop) {
			r.loopU = r.loopL = r.loopC = 0.0f;
		} else if (!inMouth || g_clock - r.loopAt > 0.5) {
			const float ease = std::exp(-delta * 2.0f);
			r.loopU *= ease; r.loopL *= ease; r.loopC *= ease;
		}
		if (!preview)   // 1.2.15: the in-scene calibration watches him (when asked)
			if (auto a = r.actor.get()) {
				calibStep(r, a.get(), hs, inMouth, C, X, Y, Z, 0.0f);
				learnStep(r, a.get(), hs, inMouth, C, X, Y, Z);   // 1.2.16
			}
		// 0.2.0: the mouth opens to the shaft: its height and width where it passes the lips, and how deep the tip is
		float comp[kMaxSpecs] = {};   // how far the morphs already moved each lip (the bones then only make up the rest)
		if (DeepFit::MouthNow()) {
			float zTop = -1e9f, zBot = 1e9f, xL = 1e9f, xR = -1e9f, depth = 0.0f;
			// z78: the 6-unit window is round the shaft's own middle at his lips, not his mouth's - a horse goes in low in his
			// mouth, and a window round his mouth's centre cut off the lower half of the shaft (read 2.7 tall, 4.9 wide): the
			// jaw opened too little and the upper lip was pulled down into it
			float wcx = 0.0f, wcz = 0.0f;
			{
				float sx = 0.0f, sz = 0.0f; int sn = 0;
				for (auto& p : hs)
					if (std::fabs(p.y) < cfg.lipDepthSlab * 1.5f && p.x * p.x + p.z * p.z < 64.0f) { sx += p.x; sz += p.z; ++sn; }
				if (sn >= 8) { wcx = sx / sn; wcz = sz / sn; }
			}
			for (auto& p : hs) {
				if ((p.x - wcx) * (p.x - wcx) + (p.z - wcz) * (p.z - wcz) > 36.0f)
					continue;
				if (std::fabs(p.y) < cfg.lipDepthSlab * 1.5f) {
					zTop = std::max(zTop, p.z);
					zBot = std::min(zBot, p.z);
					xL = std::min(xL, p.x);
					xR = std::max(xR, p.x);
				}
				depth = std::max(depth, -p.y);   // into his mouth is backwards (-forward)
			}
			bool through = zTop > zBot;
			// 0.4.5: lost for a frame or two (a thin part, a gap in his mesh) - keep the mouth as it was for a moment instead
			// of letting it snap shut and open again
			// z99s: or the shaft's tip deep in him (over 8 units in) - at the deepest part of a climax his lips reached the shaft's
			// base, where its mesh ends: nothing to read at his lips, his mouth wasn't counted as having it, and his jaw snapped
			// between open and part-shut every stroke (the "chattering")
			if (!through && (inMouth || depth > 8.0f) && r.lastH > 0.5f && g_clock - r.lastThroughAt < 0.35) {
				through = true;
				zTop = 0.5f * r.lastH; zBot = -0.5f * r.lastH;
				xL = -0.5f * r.lastW; xR = 0.5f * r.lastW;
			}
			float height = through ? zTop - zBot : 0.0f;
			float width = through ? xR - xL : 0.0f;
			// 0.4.1: across the shaft, not straight up and down his face - a shaft that goes in at an angle cut straight
			// across looked much taller than it is, and the mouth opened far too wide for it
			if (through && cfg.lipsAlongShaft) {
				NiPoint3 m(0, 0, 0); int n = 0;
				for (auto& p : hs)
					if (p.y < 3.0f && p.y > -6.0f && (p.x - wcx) * (p.x - wcx) + (p.z - wcz) * (p.z - wcz) < 36.0f) { m = m + p; ++n; }
				if (n >= 24) {
					m = m * (1.0f / n);
					float cxx = 0, cxy = 0, cxz = 0, cyy = 0, cyz = 0, czz = 0;
					for (auto& p : hs)
						if (p.y < 3.0f && p.y > -6.0f && (p.x - wcx) * (p.x - wcx) + (p.z - wcz) * (p.z - wcz) < 36.0f) {
							const NiPoint3 d = p - m;
							cxx += d.x * d.x; cxy += d.x * d.y; cxz += d.x * d.z; cyy += d.y * d.y; cyz += d.y * d.z; czz += d.z * d.z;
						}
					NiPoint3 v(0.0f, -1.0f, 0.0f);
					for (int it = 0; it < 12; ++it) {
						NiPoint3 w(cxx * v.x + cxy * v.y + cxz * v.z, cxy * v.x + cyy * v.y + cyz * v.z, cxz * v.x + cyz * v.y + czz * v.z);
						const float lw = len(w);
						if (lw < 1e-6f) break;
						v = w * (1.0f / lw);
					}
					if (v.y > 0.0f) v = v * -1.0f;
					if (v.y < -0.5f) {
						const NiPoint3 org = m - v * (m.y / v.y);
						NiPoint3 ux = NiPoint3(1.0f, 0.0f, 0.0f) - v * v.x;
						ux = len(ux) > 1e-4f ? norm(ux) : NiPoint3(1.0f, 0.0f, 0.0f);
						const NiPoint3 uz(v.y * ux.z - v.z * ux.y, v.z * ux.x - v.x * ux.z, v.x * ux.y - v.y * ux.x);
						float zl = 1e9f, zh = -1e9f, xl = 1e9f, xh = -1e9f;
						int   cut = 0;
						for (auto& p : hs) {
							const NiPoint3 q = p - org;
							const float    s = dot(q, v);
							if (std::fabs(s) > cfg.lipDepthSlab * 1.5f)
								continue;
							const NiPoint3 d = q - v * s;
							const float    px = dot(d, ux), pz = dot(d, uz);
							if (px * px + pz * pz > 36.0f)
								continue;
							zl = std::min(zl, pz); zh = std::max(zh, pz); xl = std::min(xl, px); xh = std::max(xh, px);
							++cut;
						}
						// 0.5.3: only a real cut across the shaft - a slanted cut that caught a few points of one ring read the
						// shaft as under 1 unit tall for a moment (deep in his mouth) and the jaw jerked shut and open again
						if (zh > zl && cut >= 8 && zh - zl > 0.55f * height) {
							height = std::min(height, zh - zl);
							width = std::min(width, xh - xl);
						}
					}
				}
			}
			// 0.5.3: and a sudden drop to under half while the shaft is still well inside his mouth is a gap in the
			// shaft's mesh, not the shaft getting thinner: the last height is kept for a moment (a real pull-out still
			// closes - the tip comes out past the lips)
			if (through && zTop > zBot && depth > 3.0f && height < 0.5f * r.lastH && g_clock - r.lastThroughAt < 0.35) {
				height = r.lastH;
				width = std::max(width, r.lastW);
			} else if (through && zTop > zBot) {   // 0.4.5
				r.lastH = height;
				r.lastW = width;
				r.lastThroughAt = g_clock;
			}
			// 1.2.16z: kept for the lip ring - this reading leaves out what is not on the shaft's line (a horse's other parts by his
			// face) and cuts across a slanted shaft; the ring's own read a horse's shaft 7.5 tall with its middle 2 units low, and
			// dropped his jaw far below it
			// z77: a shaft is never much flatter than round - a slice across a slanted shaft (a horse going in at an angle)
			// caught too few of its points and read it half as tall as it is wide (2.5 x 4.8): the jaw opened half way and the
			// upper lip was pulled down into its middle (a W-shaped mouth). At least 80% of its width, never more than all the
			// shaft's points reach up and down at his lips.
			if (through && zTop > zBot && width > 0.0f && height < 0.8f * width)
				height = std::min(0.8f * width, zTop - zBot);
			r.measOk = through && zTop > zBot;
			r.measH = height; r.measW = width; r.measZT = zTop; r.measZB = zBot;
			const float restWidth = (r.bones[6].valid && r.bones[7].valid) ? len(rest[7] - rest[6]) : 4.0f;
			float want[kMorphs] = {};
			if (through || (inMouth && DeepFit::MegaMouthNow())) {   // 0.3.1: Mega mouth opens fully as soon as it is in his mouth
				// 0.4.4: a knotted schlong all the way in: the knot at his lips opens his mouth further
				const bool knotIn = (g_clock - r.shapeAt < 5.0 && r.shape == 4 && depth > cfg.throatFrom + cfg.autoDeep) || g_clock < r.tieUntil;   // 0.6.9k: or tied
				const float knotTo = knotIn ? cfg.shapeKnotOpen : g_clock < r.flareUntil ? 0.7f * cfg.shapeKnotOpen : 0.0f;   // 0.6.9k: a flare at the finish
				r.knotOpen += (knotTo - r.knotOpen) * (1.0f - std::exp(-delta * 4.0f));
				// 0.5.4: "Open the jaw to the shaft's underside" (snouts) - only the lower jaw opens, so it drops as far as the
				// shaft's underside is below the lower lip, not the shaft's whole height: a shaft riding high in a snout (on
				// the upper teeth) left the jaw hanging open far below it
				float body = height;
				if (cfg.jawToUnderside && r.bones[kBottomCenter].valid && zTop > zBot) {
					const float lowRest = dot(rest[kBottomCenter] - C, Z);
					const float under = std::max(zBot, zTop - height);   // (the along-the-shaft cut's height, when it read less)
					body = std::clamp(lowRest - under, 0.0f, height);
				}
				const float open = std::max(0.0f, body + cfg.mouthExtra + r.knotOpen - r.jawTrim);   // (1.2.16: less what his lower lip had to undo)
				r.dbgBody = body; r.dbgOpen = open;   // 1.2.17h
				want[0] = DeepFit::MegaMouthNow() ? cfg.morphMax : open / std::max(cfg.jawUnits, 0.1f) * 100.0f;
				want[1] = DeepFit::MegaMouthNow() ? cfg.morphMax * cfg.lipRound : open * 0.5f / std::max(cfg.lipUnits, 0.1f) * 100.0f * cfg.lipRound;
				// 0.3.8: the corners go out to the sides too - to the shaft's width (plus MouthExtra) and a share of how far
				// the jaw is open - so the mouth opens wide round it instead of pushing the lips forward into a pucker
				{
					const float out = std::max(0.0f, 0.5f * (width + cfg.mouthExtra) - 0.5f * restWidth) + cfg.cornerOpen * open;
					want[kMouthWide] = DeepFit::MegaMouthNow() ? 100.0f * cfg.mouthWideMax : 100.0f * std::clamp(out * cfg.mouthWideGain, 0.0f, cfg.mouthWideMax);
					// 0.4.4: the lower lip's sides rounded out as the jaw opens (a U, not a diamond pinched at its sides)
					want[kLowerRound] = 100.0f * cfg.lowerLipRound * std::clamp(want[0] / 100.0f, 0.0f, 1.0f);
					// 1.2.16b: a snout's lips wrap round the shaft (a ring its own size, the lip margin outside it) and zip
					// shut behind it with the jaw - coming in over the first 3 units of the shaft going in
					if (cfg.lipWrap > 0.0f || cfg.lipZip > 0.0f) {
						const float ins = std::clamp(depth / 3.0f, 0.0f, 1.0f);
						const float rad = 0.25f * (height + width) + cfg.lipMargin;
						const float wr = cfg.lipWrap * ins;
						want[kLipWrap] = 100.0f * wr;
						want[kLipWrapOut] = 100.0f * wr * rad / kWrapOutUnits;
						want[kLipZip] = cfg.lipZip * ins * std::clamp(want[0], 0.0f, 100.0f);
					}
					// 0.4.7: a snout's upper jaw comes down onto the shaft as the jaw opens (heads with DF_UpperJawDown)
					want[kUpperJaw] = 100.0f * cfg.upperJawDown * std::clamp(want[0] / 100.0f, 0.0f, 1.0f);
					// 1.2.16b: the front of a snout's lower lip raised onto the shaft ("Lower lip tip up"), coming in as the
					// shaft goes in and the jaw opens
					want[kLowerTip] = 100.0f * std::clamp(cfg.lowerLipTip / kLowerTipUnits, 0.0f, 1.0f) * std::clamp(depth / 3.0f, 0.0f, 1.0f) *
					                  std::clamp(want[0] / 50.0f, 0.0f, 1.0f);
					// 1.2.16b: "Upper teeth pushed back" - his upper teeth and gum drawn back behind his upper lip while it is
					// in his mouth (a Khajiit's stood out under his lip)
					want[kTeethBack] = 100.0f * std::clamp(cfg.upperTeethBack / kTeethBackUnits, 0.0f, 1.0f);
					// 1.2.16b: "Lower teeth pushed down" - his lower teeth and gum drawn down (and a little back) under his lower lip
					want[kTeethDown] = 100.0f * std::clamp(cfg.lowerTeethDown / kTeethBackUnits, 0.0f, 1.0f);
					// 1.2.16c: the Lip shaping section. Fullness: stretched over a thick shaft his lips went flat (the upper one had
					// no thickness at all); their red kept full and rounded - by how thick the shaft is at his lips and/or how far
					// his jaw is open ("Fullness follows thickness"), coming in as it goes in
					{
						// 1.2.16z: while the scene calibration watches him, his lips are left their own shape (no fullness, roll,
						// press, drag or creases): with them on, the full rolled-out lip read 1.2 into the shaft every run and
						// the calibration lifted his whole lip off it to make up for it (Upper lip down -0.5)
						// (1.2.16z: tried and dropped - his upper lip read the same with them off; it is the lip as it looks that has to
						// clear the shaft, so the calibration watches it with them on)
						constexpr bool calBare = false;
						const float ins = calBare ? 0.0f : std::clamp(depth / 3.0f, 0.0f, 1.0f);
						const float thickK = std::clamp((std::max(height, width) - 2.0f) / 4.0f, 0.0f, 1.0f);   // (2 units across: none, 6: all)
						const float jawK = std::clamp(want[0] / 40.0f, 0.0f, 1.0f);
						const float byT = std::clamp(cfg.lipFullByThick, 0.0f, 1.0f);
						const float stretch = (jawK + (thickK - jawK) * byT) * ins;
						// 1.2.16e: shared between the two looks - thickened in place (0) or full and rolled out (1)
						const float rolled = std::clamp(cfg.lipFullRolled, 0.0f, 1.0f);
						const float upFull = 100.0f * std::clamp(cfg.upperLipFull / kUpperFullUnits, 0.0f, 1.0f) * stretch;
						const float loFull = 100.0f * std::clamp(cfg.lowerLipFull / kLowerFullUnits, 0.0f, 1.0f) * stretch;
						want[kUpperFull] = upFull * rolled;
						want[kLowerFull] = loFull * rolled;
						want[kUpperThick] = upFull * (1.0f - rolled);
						want[kLowerThick] = loFull * (1.0f - rolled);
						// pressed onto it: their inner edges drawn in onto the shaft (no gap between lip and shaft)
						want[kLipPress] = calBare ? 0.0f : 100.0f * std::clamp(cfg.lipPress, 0.0f, 1.0f) * std::clamp(depth / 2.0f, 0.0f, 1.0f);
						// the upper lip drawn forward along the shaft as it pulls back (the lower lip already rolls out with it)
						want[kUpperDrag] = 100.0f * std::clamp(cfg.upperLipDrag, 0.0f, 1.0f) * ins *
						                   std::clamp(-r.vel / std::max(cfg.lipDragSpeed, 1.0f), 0.0f, 1.0f);
						// creases at the corners, as they are spread wide
						const float spreadK = std::clamp(std::max(want[2] / 100.0f, want[kMouthWide] / (100.0f * std::max(cfg.mouthWideMax, 0.1f))), 0.0f, 1.0f);
						want[kCornerStrain] = 100.0f * std::clamp(cfg.cornerStrain, 0.0f, 1.0f) * spreadK * ins;
					}
				}
				want[2] = DeepFit::MegaMouthNow() ? cfg.morphMax : std::max(0.0f, (width + cfg.mouthExtra - restWidth) * 0.5f) / std::max(cfg.widenUnits, 0.1f) * 100.0f;
				// 0.6.9k: his lips stretched wide round it (a big one, or a knot) - told once it has held a moment
				// (its width near his mouth's own width at rest, or TNG's XL / a beast)
				const bool wide = !DeepFit::MegaMouthNow() &&
				                  (r.knotOpen > 0.5f || width >= 0.8f * restWidth || giverSizeCat(r.giver) >= 4 || giverLoad(r.giver) > 1.5f);
				r.stretchT = wide ? r.stretchT + delta : 0.0f;
				r.stretchKnot = r.knotOpen > 0.5f;
			} else
				r.stretchT = 0.0f;
			if (cfg.throatMorphs && (through || inMouth)) {
				// 0.3.4: one smooth ridge instead of three lumps one after another. The three morphs overlap down his
				// throat (from the SMP Head tri): TH1 just under the chin (it pushes down), TH3 the middle, TH2 low by
				// the neck seam. They come out in that order as the tip goes deeper, overlapping, and stay out, each at
				// its own share so they add up to an even ridge - TH2 kept lower so there is no ledge at the neck seam.
				const float u = (depth - cfg.throatFrom) / std::max(cfg.throatFull - cfg.throatFrom, 0.5f);
				auto part = [&](float a, float b, float w) { return std::clamp((u - a) / (b - a), 0.0f, 1.0f) * w * cfg.throatMorphMax; };
				want[3] = part(0.0f, 0.45f, 0.5f);    // TH1
				want[5] = part(0.15f, 0.7f, 1.0f);    // TH3
				want[4] = part(0.35f, 1.0f, 0.7f);    // TH2
			}
			// 0.3.5: the throat follows the schlong's own shape: the shaft is measured every half unit along its length inside
			// his mouth (how thick it is there). Each band of his throat, from ThroatFrom deep on, is filled out to the line
			// once the shaft reaches it, and swells past it by how much thicker than an empty throat (ThroatRest) the part
			// passing it is - a flared head, a medial ring or a knot shows as it goes down
			if (cfg.throatShape && (through || inMouth)) {
				constexpr int kBins = 140;   // half-unit bins, 70 units (1.2.16e: was 40 - deep enough for his chest now)
				float zLo[kBins], zHi[kBins], xLo[kBins], xHi[kBins];
				for (int b = 0; b < kBins; ++b) { zLo[b] = xLo[b] = 1e9f; zHi[b] = xHi[b] = -1e9f; }
				// 0.4.0: measured along the shaft's own line, not straight back from his lips - a shaft that goes in at an angle
				// or bends read thicker than it is when sliced straight across his mouth. The line: the main direction of
				// the shaft points inside his mouth (or straight back when there are too few of them, or ThroatAxisFit is off)
				NiPoint3 ax(0.0f, -1.0f, 0.0f), org(0.0f, 0.0f, 0.0f);
				if (cfg.throatAxisFit) {
					NiPoint3 m(0, 0, 0); int n = 0;
					for (auto& p : hs)
						if (p.y < 0.5f && p.y > -40.0f && std::fabs(p.x) < 8.0f && std::fabs(p.z) < 8.0f) { m = m + p; ++n; }
					if (n >= 24) {
						m = m * (1.0f / n);
						float cxx = 0, cxy = 0, cxz = 0, cyy = 0, cyz = 0, czz = 0;
						for (auto& p : hs)
							if (p.y < 0.5f && p.y > -40.0f && std::fabs(p.x) < 8.0f && std::fabs(p.z) < 8.0f) {
								const NiPoint3 d = p - m;
								cxx += d.x * d.x; cxy += d.x * d.y; cxz += d.x * d.z; cyy += d.y * d.y; cyz += d.y * d.z; czz += d.z * d.z;
							}
						NiPoint3 v(0.0f, -1.0f, 0.0f);
						for (int it = 0; it < 12; ++it) {   // the main direction (power iteration)
							NiPoint3 w(cxx * v.x + cxy * v.y + cxz * v.z, cxy * v.x + cyy * v.y + cyz * v.z, cxz * v.x + cyz * v.y + czz * v.z);
							const float lw = len(w);
							if (lw < 1e-6f) break;
							v = w * (1.0f / lw);
						}
						if (v.y > 0.0f) v = v * -1.0f;
						if (v.y < -0.5f) {   // within ~60 degrees of straight back: use it
							ax = v;
							org = m - ax * (m.y / ax.y);   // where that line crosses his lips
						}
					}
				}
				// across the line: sideways (his right) and up, square to it
				NiPoint3 ux = NiPoint3(1.0f, 0.0f, 0.0f) - ax * ax.x;
				ux = len(ux) > 1e-4f ? norm(ux) : NiPoint3(1.0f, 0.0f, 0.0f);
				const NiPoint3 uz = norm(NiPoint3(ax.y * ux.z - ax.z * ux.y, ax.z * ux.x - ax.x * ux.z, ax.x * ux.y - ax.y * ux.x)) * -1.0f;
				for (auto& p : hs) {
					const NiPoint3 q = p - org;
					const float sAlong = dot(q, ax);
					const NiPoint3 d = q - ax * sAlong;
					const float px = dot(d, ux), pz = dot(d, uz);
					// not on the shaft's line (the balls, his partner's belly). 1.2.16e: further in, further off the line is
					// still the shaft (a long one curves away from the straight line through his lips - a horse's tip at 20
					// units was read as the end of it)
					const float rad = 8.0f + 0.3f * std::max(sAlong - 10.0f, 0.0f);
					if (px * px + pz * pz > rad * rad)
						continue;
					const int b = static_cast<int>(std::floor(sAlong * 2.0f));
					if (b < 0 || b >= kBins)
						continue;
					zLo[b] = std::min(zLo[b], pz); zHi[b] = std::max(zHi[b], pz);
					xLo[b] = std::min(xLo[b], px); xHi[b] = std::max(xHi[b], px);
				}
				// the shaft's half height (towards the front of his throat) and half width (across it) s units past the lips
				// 1.2.16e: read over a unit each way - a low-poly schlong (a horse's) has its rings of vertices a couple of
				// units apart, so a half-unit slice often held one or two vertices of a ring, or none: its thickness read
				// as almost nothing there and the throat stayed flat in the middle of a deep one
				auto halfH = [&](float s) {
					const int b = static_cast<int>(std::floor(s * 2.0f));
					if (b < 0 || b >= kBins)
						return 0.0f;
					float lo = 1e9f, hi = -1e9f;
					for (int q = std::max(b - 2, 0); q <= std::min(b + 2, kBins - 1); ++q)
						if (zHi[q] >= zLo[q]) { lo = std::min(lo, zLo[q]); hi = std::max(hi, zHi[q]); }
					return hi >= lo ? 0.5f * (hi - lo) : 0.0f;
				};
				auto halfW = [&](float s) {
					const int b = static_cast<int>(std::floor(s * 2.0f));
					if (b < 0 || b >= kBins)
						return 0.0f;
					float lo = 1e9f, hi = -1e9f;
					for (int q = std::max(b - 2, 0); q <= std::min(b + 2, kBins - 1); ++q)
						if (xHi[q] >= xLo[q]) { lo = std::min(lo, xLo[q]); hi = std::max(hi, xHi[q]); }
					return hi >= lo ? 0.5f * (hi - lo) : 0.0f;
				};
				float tip = -1.0f;   // how far in the tip is (the deepest bin with shaft in it)
				for (int b = kBins - 1; b >= 0; --b)
					if (zHi[b] >= zLo[b]) { tip = (b + 1) * 0.5f; break; }
				// 0.4.4: an extra push - the whole shaft read that much deeper, so the bulge goes further down his throat
				const float ex = tip > 0.0f ? r.extraCur : 0.0f;
				if (ex > 0.0f)
					tip += ex;
				float raw[kBands], reachK[kBands];
				for (int k = 0; k < kBands; ++k) {
					const float s = cfg.throatFrom + (k + 0.5f) * cfg.throatBand;
					const float lo = s - 0.25f * cfg.throatBand, hi = s + 0.25f * cfg.throatBand;
					const float lo2 = std::max(lo - ex, 0.25f), hi2 = std::max(hi - ex, 0.25f);
					const float rz = std::max(halfH(lo2), halfH(hi2)), rx = std::max(halfW(lo2), halfW(hi2));
					// eased in over the last three bands before the tip: a rounded end, not a cut-off (0.3.8: the swelling
					// tapers there too - it used to stay full right up to the tip, a spike in the middle of his throat)
					float reach = std::clamp((tip - (s - 0.5f * cfg.throatBand)) / (3.0f * cfg.throatBand), 0.0f, 1.0f);
					reach = reach * reach * (3.0f - 2.0f * reach);
					const bool here = rz > 0.0f && reach > 0.0f;
					want[kFill0 + k] = here ? 100.0f * cfg.throatFill * reach : 0.0f;
					raw[k] = here ? std::max((rz - cfg.throatRest) * cfg.throatShapeGain, 0.0f) : 0.0f;   // (1.2.16e: capped softly below)
					reachK[k] = here ? reach : 0.0f;
					// wider than it is tall: the bulge spreads sideways (not further out)
					want[kWide0 + k] = here ? 100.0f * reach * std::clamp(cfg.throatWideExtra + (rx - std::max(rz, cfg.throatRest)) / std::max(cfg.throatWideUnits, 0.1f), 0.0f, 1.0f) : 0.0f;
				}
				// 1.2.16z: every band the shaft has reached at least "Stays as full as the shaft" of how thick it is at his lips -
				// read only from the part in his throat, a horse's flared head swelled it as it came back out past his chin and the
				// thinner shaft behind left it flat as it went deep (the bulge ran the opposite way to the strokes)
				if (cfg.throatKeep > 0.0f) {
					const float lipHalf = std::max({ halfH(0.5f), halfH(1.5f), halfH(2.5f) });
					const float floorV = std::max(lipHalf * cfg.throatKeep - cfg.throatRest, 0.0f) * cfg.throatShapeGain;
					for (int k = 0; k < kBands; ++k)
						if (reachK[k] > 0.0f) raw[k] = std::max(raw[k], floorV);
				}
				// 0.3.5d: the shape stands out - each band's difference from the shaft's usual thickness (the middle value
				// of the bands it fills) is made ThroatDetail times bigger, so a flare, ring or knot reads clearly
				{
					float v[kBands]; int n = 0;
					for (int k = 0; k < kBands; ++k) if (raw[k] > 0.0f) v[n++] = raw[k];
					if (n > 0 && cfg.throatDetail != 1.0f) {
						std::sort(v, v + n);
						const float mid = v[n / 2];
						for (int k = 0; k < kBands; ++k)
							if (raw[k] > 0.0f) raw[k] = std::max(mid + (raw[k] - mid) * cfg.throatDetail, 0.0f);
					}
					// 1.2.16e: "Bulge, at most" as a soft limit - a big one (a horse's) used to hit it in every band and flatten into
					// one even tube; now it eases toward the limit, so its head, flare and thicker parts still show and travel
					// along his throat
					const float cap = std::max(cfg.throatShapeMax, 0.1f);
					for (int k = 0; k < kBands; ++k)
						if (raw[k] > 0.0f) raw[k] = cap * std::tanh(raw[k] / cap);
				}
				// 0.4.4: a horse's flared head shows down his throat even when his mesh does not read as flared (a shaft
				// built round his bones, a plain mesh): it swells just behind the tip
				if (g_clock - r.shapeAt < 5.0 && r.shape == 3 && cfg.shapeFlare > 0.0f && tip > 0.0f)
					for (int k = 0; k < kBands; ++k) {
						const float s = cfg.throatFrom + (k + 0.5f) * cfg.throatBand;
						const float d = tip - s;   // how far behind the tip
						if (reachK[k] > 0.0f)
							raw[k] = std::min(raw[k] + cfg.shapeFlare * std::exp(-std::pow((d - 0.9f) / 0.8f, 2.0f)), cfg.throatShapeMax + cfg.shapeFlare);
					}
				// 0.4.5: an extra push also swells the throat for a moment, so it shows even when the shaft already fills it
				if (r.extraCur > 0.0f && cfg.extraDepth > 0.0f)
					for (int k = 0; k < kBands; ++k)
						if (reachK[k] > 0.0f)
							raw[k] = std::min(raw[k] + cfg.extraSwell * (r.extraCur / cfg.extraDepth), cfg.throatShapeMax + cfg.extraSwell);
				// 1.2.16e: past the neck seam - Anatomica's body sliders carry the bulge on down his chest: eight segments 3.6 units
				// apart from just under the seam, each swelling by how thick the shaft is there (a horse's flared head just
				// behind the tip), rounded off over the last 3 units before the tip
				r.chestTip = tip;
				float chestReach[8] = {};   // 1.2.16z: how far the shaft is past each chest section (for the follow-on below)
				if (kChestBulgeOn && g_anatomica && cfg.chestBulge > 0.0f && tip > 0.0f) {
					const float seam = cfg.throatFrom + kBands * cfg.throatBand;
					const bool  flare = g_clock - r.shapeAt < 5.0 && r.shape == 3 && cfg.shapeFlare > 0.0f;
					for (int k = 0; k < 8; ++k) {
						const float s = seam + 1.2f + 3.6f * k;
						float       reach = std::clamp((tip - (s - 1.8f)) / 3.0f, 0.0f, 1.0f);
						reach = reach * reach * (3.0f - 2.0f * reach);
						float rz = 0.0f;
						for (float o = -1.5f; o <= 1.51f; o += 0.5f)
							rz = std::max(rz, halfH(std::max(s + o - ex, 0.25f)));
						// 1.2.16z: built the way the head's bands add up (fill 0.9 + the swelling, softly capped, + its spread) - it
						// read about a unit less than the last head band, so the chest dipped right under the neck seam
						float sh = std::max(rz - cfg.throatRest, 0.0f) * cfg.throatShapeGain;
						{ const float cap = std::max(cfg.throatShapeMax, 0.1f); sh = cap * std::tanh(sh / cap); }
						float u = rz > 0.0f ? 0.9f * cfg.throatFill + sh * (1.0f + 0.8f * cfg.throatWideExtra / 3.0f) : 0.0f;
						if (flare && rz > 0.0f)
							u += cfg.shapeFlare * std::exp(-std::pow((tip - s - 0.9f) / 1.6f, 2.0f));
						r.chestWant[k] = std::clamp(u * cfg.chestBulge, 0.0f, cfg.chestBulgeMax) * reach;
						chestReach[k] = rz > 0.0f ? reach : 0.0f;
					}
					r.chestWantAt = g_clock;
				}
				for (int k = 0; k < kBands; ++k)   // 0.3.8: tapered towards the tip (after the shape is brought out)
					raw[k] *= reachK[k];
				// 0.4.0: what measuring cannot see - a ridged schlong's ridge, a segmented one's knobs (Anatomica says which,
				// by mod event; the test page sets it too)
				const bool shapeFresh = g_clock - r.shapeAt < 5.0;
				for (int k = 0; k < kBands; ++k) {
					const float f = want[kFill0 + k] / 100.0f;
					want[kRidge0 + k] = (shapeFresh && r.shape == 6) ? 100.0f * cfg.shapeRidge * f : 0.0f;
					want[kKnob0 + k] = (shapeFresh && r.shape == 7 && (k % 2) == 0) ? 100.0f * cfg.shapeKnob * f : 0.0f;
				}
				for (int k = 0; k < kBands; ++k)   // a touch of blur along it, so a sudden step in the shaft is not a shelf
					want[kBand0 + k] = 100.0f * (0.1f * raw[std::max(k - 1, 0)] + 0.8f * raw[k] + 0.1f * raw[std::min(k + 1, kBands - 1)]);
				// 1.2.16e: the last band runs right onto the neck seam (the High Poly Head's round bands), so the top of his chest
				// must stand out as far there or a step shows: the first chest section follows it. No chest bulge to meet it
				// (no Anatomica, or it is off): the last band is kept low instead
				{
					// (1.2.16e: what the High Poly Head's seam row stands out by: the last swelling band (3 units at 100, sent as a
					// third), the last fill band (0.9 units at 100) and the swelling's spread across (0.8 units at 100, a third))
					const float wideT = want[kWide0 + kBands - 1] / 100.0f * want[kBand0 + kBands - 1];
					const float last = want[kBand0 + kBands - 1] / 100.0f + 0.9f * want[kFill0 + kBands - 1] / 100.0f + 0.8f * wideT / 300.0f;
					if (kChestBulgeOn && g_anatomica && cfg.chestBulge > 0.0f) {
						if (last > r.chestWant[0] || g_clock - r.chestWantAt > 0.25) {
							if (g_clock - r.chestWantAt > 0.25)
								for (float& c : r.chestWant) c = 0.0f;
							r.chestWant[0] = std::max(r.chestWant[0], std::min(last * 1.25f, cfg.chestBulgeMax + 1.0f));   // (a little more: the head's edge overlaps the body there - the body a touch fuller stays hidden under it, a touch less shows a gap, and the body follows a moment later)
							// 1.2.16z: down the chest it eases off from there (at most 15% a section while the shaft is in it) -
							// no hollow straight under the seam
							for (int k = 1; k < 8; ++k)
								if (chestReach[k] > 0.0f)
									r.chestWant[k] = std::max(r.chestWant[k], std::min(r.chestWant[k - 1] * 0.85f, cfg.chestBulgeMax) * chestReach[k]);
							r.chestWantAt = g_clock;
						}
					}   // (1.2.16z: no chest bulge - the head's shapes are pinned at the seam now, so the last bands stay full)
				}
				// 0.3.6: it keeps moving with every stroke, even when the throat is as full as it gets. 1.2.16z: swelling while the
				// shaft pushes in and easing off as it pulls out (a ripple tied to where the tip was went up and down out of step
				// with the strokes)
				if (cfg.throatMotion > 0.0f && tip > 0.0f) {
					const float push = 0.5f + 0.5f * std::clamp(r.vel / 6.0f, -1.0f, 1.0f);
					for (int k = 0; k < kBands; ++k)
						if (want[kFill0 + k] > 0.0f)
							want[kBand0 + k] += 100.0f * cfg.throatMotion * (want[kFill0 + k] / 100.0f) * push;
				}
				// 0.3.6: no band more than 0.45 units (0.3.8; was 0.7) above its neighbour - a big flare or knot rises over a couple of bands
				// instead of a spike (the head's mesh is too coarse there for a sudden step)
				for (int pass = 0; pass < 2; ++pass) {
					for (int k = 1; k < kBands; ++k) want[kBand0 + k] = std::min(want[kBand0 + k], want[kBand0 + k - 1] + 45.0f);
					for (int k = kBands - 2; k >= 0; --k) want[kBand0 + k] = std::min(want[kBand0 + k], want[kBand0 + k + 1] + 45.0f);
				}
				// 1.2.16z: thin just under his chin, full from the fourth band on - his jaw opening pulls the underside of his chin
				// down and back while the band below swelled out to its full size: a notch between them
				if (cfg.throatChinEase > 0.0f) {
					static constexpr float kChin[3] = {0.3f, 0.6f, 0.85f};
					for (int k = 0; k < 3 && k < kBands; ++k) {
						const float f = 1.0f - cfg.throatChinEase * (1.0f - kChin[k]);
						want[kBand0 + k] *= f;
						want[kFill0 + k] *= f;
						want[kWide0 + k] *= f;
					}
				}
				for (int k = 0; k < kBands; ++k)   // 0.3.6: the swelling spread across the wider tube as well (its width x its height)
					want[kWideT0 + k] = want[kWide0 + k] / 100.0f * want[kBand0 + k];
			}
			// 1.2.16z: what kind of oral OStim's scene is: deepthroating swells his throat more, licking (or rubbing on his face)
			// opens his mouth less - the same partner and depth read either way
			if (Config::get().sceneKinds) {
				const auto& gc = Config::get();
				if (r.sceneKind == 3 && gc.deepThroatK != 1.0f)
					for (int k = 0; k < kBands; ++k) {
						want[kBand0 + k] *= gc.deepThroatK;
						want[kWideT0 + k] *= gc.deepThroatK;
					}
				if (r.sceneKind == 1 && gc.lickOpenK != 1.0f)
					for (int m : { 0, 1, 2, kMouthWide })
						want[m] *= gc.lickOpenK;
			}
			// 0.4.0: the partner's race strength (the throat's fill to the line is kept as it is)
			if (r.raceK != 1.0f)
				for (int m = 0; m < kMorphs; ++m)
					if (m < kFill0 || m >= kFill0 + kBands)
						want[m] *= r.raceK;
			// 0.4.0: how the shaft moves in his mouth: in (+) or out (-), units a second
			r.full = through || inMouth;
			if (r.full) {
				if (r.depthPrev >= 0.0f && delta > 0.0f)
					r.vel += ((depth - r.depthPrev) / delta - r.vel) * (1.0f - std::exp(-delta * 12.0f));
				r.depthPrev = depth;
				if (!r.wasIn) {   // 0.6.9k: this time in
					r.inAt = g_clock;
					r.gagsIn = 0;
					r.deepT = 0.0f;
				}
				if (depth > cfg.throatFrom)
					r.deepT += delta;
				r.wasIn = true;
				r.leftJaw = r.morph[0];
				const float dk = std::clamp((depth - 2.0f) / std::max(cfg.throatFrom + 4.0f, 1.0f), 0.0f, 1.0f);
				r.depthK += (dk - r.depthK) * (1.0f - std::exp(-delta * 6.0f));
				// 0.4.4: an extra push - at the deepest point of a stroke (pushing in, then stopping), now and then (a chance
				// each stroke) it goes ExtraDepth further for a moment
				if (cfg.extraPush && r.prevVel > 3.0f && r.vel <= 0.5f && depth > cfg.throatFrom &&
					std::uniform_real_distribution<float>(0.0f, 1.0f)(g_rng) < cfg.extraChance)
					r.extraUntil = g_clock + cfg.extraHold;
				r.prevVel = r.vel;
				// a gag or a swallow by itself (Anatomica's own, when it sends them, come first)
				if (cfg.autoGagGulp && g_clock - r.extAt > 10.0) {
					const bool deep = depth > cfg.throatFrom + cfg.autoDeep;
					const float sk = sizeChance(r.giver);   // 0.6.9k: a bigger one more often (one roll a thrust)
					if (deep && r.vel > cfg.autoGagSpeed && g_clock - r.gagAt > cfg.autoGagCooldown / std::max(sk, 0.5f) && g_clock - r.gagMissAt > cfg.autoGagCooldown) {
						if (std::uniform_real_distribution<float>(0.0f, 1.0f)(g_rng) < std::min(sk, 1.0f)) {
							r.gagAt = g_clock;
							r.gagK = std::clamp(r.vel / std::max(cfg.autoGagSpeed, 1.0f) * 0.7f * std::sqrt(std::max(sk, 0.3f)), 0.5f, 1.8f);
						} else
							r.gagMissAt = g_clock;
					}
					if (deep && std::fabs(r.vel) < 4.0f) {
						r.holdT += delta;
						if (r.holdT > cfg.autoGulpHold && g_clock - r.gulpAt > cfg.autoGulpHold + 1.0) {
							r.gulpAt = g_clock;
							r.holdT = 0.0f;
						}
					} else
						r.holdT = 0.0f;
				}
			} else {
				r.depthPrev = -1.0f;
				r.vel *= std::exp(-delta * 6.0f);
				r.depthK *= std::exp(-delta * 4.0f);
			}
			// 0.4.0: after he pulls out (still close by) the mouth stays a little open for a moment, then he swallows
			if (!r.full) {
				if (r.wasIn) {
					r.wasIn = false;
					r.leftAt = g_clock;
					r.recoverGulped = false;
				}
				const double tl = g_clock - r.leftAt;
				if (cfg.recoverHold > 0.0f && tl < cfg.recoverHold)
					want[0] = std::max(want[0], r.leftJaw * cfg.recoverOpen);
				if (!r.recoverGulped && cfg.recoverGulp && tl > cfg.recoverHold * 0.6 && tl < 5.0) {
					r.recoverGulped = true;
					if (g_clock - r.gulpAt > 1.0)
						r.gulpAt = g_clock;
				}
			}
			{   // 0.4.4: the extra push eases in quickly and back out slowly
				// z99j: and ends as soon as he pulls back (and goes quickly then) - held for its whole time, the throat stayed
				// swollen that much deeper while the shaft was already on its way out
				if (r.vel < -2.0f) r.extraUntil = 0.0;
				const float to = (cfg.extraPush && r.full && g_clock < r.extraUntil) ? cfg.extraDepth : 0.0f;
				r.extraCur += (to - r.extraCur) * (1.0f - std::exp(-delta * (to > r.extraCur ? 10.0f : (r.vel < -2.0f ? 12.0f : 3.0f))));
				if (r.extraCur < 0.01f)
					r.extraCur = 0.0f;
			}
			// the lips drag with it: rolled out as he pulls back, tucked in as he pushes in
			r.dragWant = r.full ? std::clamp(-r.vel / std::max(cfg.lipDragSpeed, 1.0f), -1.0f, 1.0f) * cfg.lipDrag : 0.0f;
			// 1.2.16z: the lip ring - his jaw opened to the shaft's height (its swing back stopped past its own full range), his
			// lips' edge laid onto the shaft's outline at his lips (his upper lip rising at most "upper lip rises at most"), his
			// cheeks pushed out where the shaft is inside them. Worked out in his face's own space (the .tri's), set as shapes
			ringSolve(r, cfg, hs, want, inMouth || through);
			const float km = 1.0f - std::exp(-delta * 10.0f);
			for (int m = 0; m < kMorphs; ++m) {
				// (1.2.16d: the throat's swelling families by MFEE's Max - the real limit - not MorphMax, so a bigger bulge is possible)
				want[m] = std::clamp(want[m], 0.0f, throatScaled(m) ? mfeeMax() * kThroatScale : cfg.morphMax);
				// 0.5.2: "Pull-out hold" - the jaw and lip morphs close at most this fast (all the way in that many seconds):
				// as he pulls back, the thin tip at the lips no longer snaps the mouth shut and open again
				if (cfg.pullOutHold > 0.0f && (m == 0 || m == 1 || m == 2 || m == kMouthWide) && want[m] < r.morph[m])
					want[m] = std::max(want[m], r.morph[m] - 100.0f * delta / cfg.pullOutHold);
				// 0.5.4: "Opening ease" - the other way: as the tip goes in, the jaw opens no faster than this (all the way
				// in that many seconds), so it does not jump open in one frame
				if (cfg.openEase > 0.0f && (m == 0 || m == 1 || m == 2 || m == kMouthWide) && want[m] > r.morph[m])
					// 0.5.7: faster the further behind it is (a thick part arriving pushed through the lips while it eased)
					want[m] = std::min(want[m], r.morph[m] + 100.0f * delta / cfg.openEase * (1.0f + 3.0f * std::clamp((want[m] - r.morph[m]) / 100.0f, 0.0f, 1.0f)));
				r.morph[m] += (want[m] - r.morph[m]) * km;
			}
			r.teeth = cfg.teethOpen && (through || inMouth);
			// what the morphs did to each lip (their size at 100, from the SMP Head tri): the bones only make up the rest
			// 0.4.8: the lower lip and the corners by how far the head's morphs really move them (measured on the head), not by
			// JawUnits / WidenUnits - those set how wide the mouth opens (people tune them low for a wider mouth), and read as
			// sizes they made DeepFit think the lower lip had dropped less than it had (it stayed down, short of the shaft) and
			// the corners were further out than they were (pulled in ~2 units off the shaft's sides). The upper lip as before.
			const float round = r.morph[1] / 100.0f * cfg.lipUnits;
			const float j01 = std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f), r01 = std::clamp(r.morph[1] / 100.0f, 0.0f, 1.0f);
			const float w01 = std::clamp(r.morph[2] / 100.0f, 0.0f, 1.0f), mw01 = std::clamp(r.morph[kMouthWide] / 100.0f, 0.0f, 3.0f);
			const float drop = headJawDrop(r);   // the lower lip's drop with the jaw fully open (4.1 on the human head)
			for (int i = 0; i < r.nspecs(); ++i) {
				if (r.specs[i].kind == Kind::Lip) {
					const NiPoint3 d = norm(r.dir(i));
					comp[i] = d.z > 0 ? round * 0.5f : j01 * drop * (i == kBottomCenter ? 1.0f : 0.87f) * std::fabs(d.z);
				} else if (r.specs[i].kind == Kind::Corner)   // PPA_LipWiden 1.06 out, DF_MouthWide 1.0 out, the lip-round 0.87 in, the jaw 0.31 in
					comp[i] = std::max(0.0f, 1.06f * w01 + mw01 - 0.87f * r01 - 0.31f * j01);
			}
			if (cfg.debugLog && g_logTimer > 1.0f) {   // 0.2.2: where the shaft is, from his mouth (right / forward / up)
				const NiPoint3* nearest = nullptr;
				float           best = 1e9f;
				for (auto& p : hs) {
					const float d = p.x * p.x + p.y * p.y + p.z * p.z;
					if (d < best) {
						best = d;
						nearest = &p;
					}
				}
				if (nearest)
					logs::info("DeepFit: nearest shaft point {:.1f} from the mouth centre (right {:.1f}, forward {:.1f}, up {:.1f}); lips {:.1f} apart",
						std::sqrt(best), nearest->x, nearest->y, nearest->z,
						(r.bones[kUpperCenter].valid && r.bones[kBottomCenter].valid) ? len(rest[kUpperCenter] - rest[kBottomCenter]) : -1.0f);
			}
			if (cfg.debugLog && g_logTimer > 1.0f)
				logs::info("DeepFit: mouth - shaft {:.2f} tall, {:.2f} wide at the lips, tip {:.1f} deep | jaw {:.0f} round {:.0f} widen {:.0f} throat {:.0f}/{:.0f}/{:.0f} bands {:.0f}/{:.0f}/{:.0f}/{:.0f}/{:.0f}/{:.0f}/{:.0f}/{:.0f}/{:.0f}/{:.0f}{}",
					height, width, depth, r.morph[0], r.morph[1], r.morph[2], r.morph[3], r.morph[4], r.morph[5],
					r.morph[kBand0], r.morph[kBand0 + 1], r.morph[kBand0 + 2], r.morph[kBand0 + 3], r.morph[kBand0 + 4],
					r.morph[kBand0 + 5], r.morph[kBand0 + 6], r.morph[kBand0 + 7], r.morph[kBand0 + 8], r.morph[kBand0 + 9],
					DeepFit::MegaMouthNow() ? " (mega mouth)" : "");
			if (cfg.debugLog && g_logTimer > 1.0f)   // 1.2.17h: what the jaw is told
				logs::info("DeepFit: mouth - the jaw opens to {:.2f} (shaft {:.2f}, extra {:.2f}, less {:.2f} his lower lip undid; pull {:.2f}) at {:.2f} units a full jaw",
					r.dbgOpen, r.dbgBody, cfg.mouthExtra, r.jawTrim, r.jawTrimUp, cfg.jawUnits);
		}
		bool sideFree[kMaxSpecs] = {};
		// z69: the shaft's own middle height at his lips - his corners look for it there, not along his mouth's middle line: a
		// shaft riding a little low in his mouth had nothing within their band and the corners sat as if it were not there,
		// finding it only on a deep thrust (the thick base reaching up into the band)
		float cornerZMid = 0.0f;
		{
			float zl = 1e9f, zh = -1e9f;
			for (auto& p : hs)
				if (std::fabs(p.y) < cfg.lipDepthSlab * 1.5f && std::fabs(p.x) < 4.0f) { zl = std::min(zl, p.z); zh = std::max(zh, p.z); }
			if (zh > zl) cornerZMid = 0.5f * (zl + zh);
		}
		float upOverNow = 0.0f;   // z99z5
		for (int i = 0; i < r.nspecs(); ++i) {
			auto& b = r.bones[i];
			if (!b.valid)
				continue;
			const auto& spec = r.specs[i];
			NiPoint3    rel = rest[i] - C;
			NiPoint3    rh(dot(rel, X), dot(rel, Y), dot(rel, Z));

			if (spec.kind == Kind::Lip || spec.kind == Kind::Corner) {
				sideFree[i] = false;
				NiPoint3 d = norm(r.dir(i));
				NiPoint3 e(d.z, 0.0f, -d.x);  // across the lip, in the mouth plane
				float    sRest = rh.x * d.x + rh.z * d.z;
				float    sMax = -1e9f;
				const float mxLip = spec.kind == Kind::Corner ? cfg.cornerMax : (r.dir(i).z > 0 ? cfg.upperLipMax : cfg.lowerLipMax);
				// 0.4.5: a low-poly shaft (a werewolf's, ~200 vertices) has rings further apart than the slab: the lip's
				// highest point then jumped from ring to ring as it slid and the upper lip jittered. Few points found = look
				// wider (and the lips ease more slowly below)
				int hits = 0;
				auto scan = [&](float slab, float lane) {
					for (auto& p : hs) {
						// 0.5.1: the lower lip also feels the shaft a little further into the mouth ("Lower lip follows the shaft
						// in"): a shaft sloping down into the mouth then draws the front of the lower lip (and the jaw) down to it
						const float in = (d.z < 0.0f && spec.kind == Kind::Lip) ? cfg.lowerLipInward : 0.0f;
						// 1.2.16: the upper lip feels the shaft only from just behind its bone forward - a shaft rising into his
						// mouth stood higher there, and the whole upper lip was lifted to it, off the shaft at his lips
						const float back = (d.z > 0.0f && spec.kind == Kind::Lip) ? std::min(slab, 0.3f) : slab + in;
						if (p.y > rh.y + slab || p.y < rh.y - back)
							continue;
						const float pz = spec.kind == Kind::Corner ? p.z - cornerZMid : p.z;   // z69
						if (std::fabs(p.x * e.x + pz * e.z) > lane)
							continue;
						float s = p.x * d.x + p.z * d.z;
						if (s - sRest > mxLip * 2.0f + 1.0f)
							continue;   // 0.1.4: far past what this lip can reach (the shaft's base, the balls) - not round the lip
						++hits;
						if (s > sMax)
							sMax = s;
					}
				};
				scan(cfg.lipDepthSlab, cfg.lipLaneWidth);
				if (hits < 3) {
					hits = 0;
					sMax = -1e9f;
					scan(cfg.lipDepthSlab * 2.5f, cfg.lipLaneWidth * 2.0f);
				}
				sideFree[i] = sMax < -1e8f;   // 1.2.16: no shaft at this lip (for the side seal below)
				float mx = mxLip;
				if (DeepFit::MouthNow()) {   // 0.2.0: the morphs opened the mouth; the bones fit the lips to the shaft (out, or back in round a slim one)
					// (0.4.2: closing in round a slim shaft only when it is in his mouth - a shaft just under his chin pulled
					// his upper lip 5 units in)
					// 1.2.16z: his upper lip's skin hanging below its bones ("Upper lip: skin below its bones") - kept that much higher
					const float skin = lipNudge(r, cfg, spec, i);
					mx += std::max(skin, 0.0f);   // (and may go that much further)
					target[i] = sMax > -1e8f ? std::clamp(sMax + cfg.lipMargin + cfg.stretch + skin - sRest - comp[i], (DeepFit::MegaMouthNow() || !inMouth) ? 0.0f : -(spec.kind == Kind::Corner && cfg.cornerCloseMax >= 0.0f ? cfg.cornerCloseMax : cfg.lipCloseMax), mx) : 0.0f;
					r.surfT[i] = sMax > -1e8f ? sMax + skin - sRest - comp[i] : -1e9f;   // 1.2.16z
					// z99z5: the upper lip at its limit - what is left over is for his jaw, then his head and neck to give
					if (spec.kind == Kind::Lip && r.dir(i).z > 0.0f && inMouth && sMax > -1e8f)
						upOverNow = std::max(upOverNow, sMax + cfg.lipMargin + skin - sRest - comp[i] - mx);
					if (r.ringActive && (spec.kind == Kind::Lip || spec.kind == Kind::Corner)) {   // 1.2.16z: the ring places his lips
						target[i] = 0.0f;
						r.surfT[i] = -1e9f;
					}
					// 0.3.3: the lip-round morph peaks the middle of the upper lip up towards the nose - pull it back down
					// 0.4.5: the upper lip down onto a shaft that sits lower than it (the thin front of the shaft rides low in his
					// mouth on a shallow stroke) - harder, as its bones are only half weighted
					if (spec.kind == Kind::Lip && r.dir(i).z > 0.0f && inMouth && target[i] < 0.0f && cfg.upperLipClose != 1.0f)
						target[i] *= cfg.upperLipClose;
					// 0.4.9: and the lower lip up onto it (the jaw opened wider than the shaft - a gap stayed under a canine's)
					if (spec.kind == Kind::Lip && r.dir(i).z < 0.0f && inMouth && target[i] < 0.0f && cfg.lowerLipClose != 1.0f)
						target[i] *= cfg.lowerLipClose;
					// 0.5.2: and the corners in onto its sides (a cat's corner bones carry little of the mesh - the sides stayed open)
					if (spec.kind == Kind::Corner && inMouth && target[i] < 0.0f && cfg.cornerClose != 1.0f)
						target[i] *= cfg.cornerClose;
					// (0.4.7: below 0 lifts it instead - a cat's muzzle rises off the shaft as the jaw opens wide)
					// (0.4.9: a lift only while the shaft is under that lip, and as far as the jaw is open - pulling out, the lip stayed
					// lifted with nothing under it and folded up over an Argonian's snout)
					if (spec.kind == Kind::Lip && r.dir(i).z > 0.0f && inMouth && cfg.upperLipDown < 0.0f && sMax > -1e8f)
						target[i] = std::min(target[i] - cfg.upperLipDown * (i == kUpperCenter ? 1.0f : 0.6f) * std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f), mx - cfg.upperLipDown);
					else if (spec.kind == Kind::Lip && r.dir(i).z > 0.0f && inMouth && cfg.upperLipDown > 0.0f)
						target[i] = std::min(target[i] - cfg.upperLipDown * (i == kUpperCenter ? 1.0f : 0.6f), mx);
					// 0.4.1: and the lower lip up (the jaw morph drops it further than the shaft needs)
					// (1.2.16z: only as far as his jaw has really opened yet - it makes up for the jaw dropping the lip too far, and
					// pushed up in full while the jaw shape was still on its way, it pushed the lower lip into the shaft)
					if (spec.kind == Kind::Lip && r.dir(i).z < 0.0f && inMouth && cfg.lowerLipUp > 0.0f) {
						const float seenK = r.morph[0] > 1.0f ? std::clamp(r.jawSeen / r.morph[0], 0.0f, 1.0f) : 1.0f;
						// z75: only as far as the jaw is open (it makes up for the jaw shape dropping the lip too far): with the
						// jaw shut it pushed the lip up all the same, and that push counted as the lip hauling itself up - the
						// jaw then opened less, the push stayed, and the jaw ended up shut round a horse
						const float openK = std::clamp(r.morph[0] / 40.0f, 0.0f, 1.0f);
						const float push = cfg.lowerLipUp * (i == kBottomCenter ? 1.0f : 0.85f) * seenK * openK;   // (1.2.16: was 0.6 at the sides - the middle alone pushed up folded the lip)
						target[i] -= push;
						if (i == kBottomCenter) r.lowerUpPush = push;
					}
				} else {
					const float skin = lipNudge(r, cfg, spec, i);   // 1.2.16z
					mx += std::max(skin, 0.0f);
					target[i] = sMax > -1e8f ? std::clamp(sMax + cfg.lipMargin + cfg.stretch + skin - sRest, 0.0f, mx) : 0.0f;
					r.surfT[i] = sMax > -1e8f ? sMax + skin - sRest : -1e9f;   // 1.2.16z
					if (inMouth)
						target[i] = std::min(std::max(target[i], spec.kind == Kind::Corner ? cfg.minCorner : cfg.minOpen), mx);
				}
			} else if (spec.kind == Kind::Cheek) {
				// 0.4.0: a shaft pushed to his side of the mouth (at the cheek's depth) bulges that cheek out
				// 1.2.16c: both cheeks fill as his lip corners spread (CheekSpread) - round a big one the corners stretched
				// out past the hollow of his cheeks and the inside of his mouth showed behind them
				const float spreadPuff = cfg.cheekSpread > 0.0f ?
				                             cfg.cheekSpread * cfg.cheekMax *
				                                 std::clamp(std::max(r.morph[2] / 100.0f, r.morph[kMouthWide] / 100.0f / std::max(cfg.mouthWideMax, 0.1f)), 0.0f, 1.0f) :
				                             0.0f;
				if (cfg.cheekGain <= 0.0f) {
					target[i] = std::max(r.puff, spreadPuff);
					continue;
				}
				const float sgn = r.dir(i).x < 0.0f ? -1.0f : 1.0f;
				float sMax = 0.0f;
				for (auto& p : hs) {
					if (p.y > -0.5f || std::fabs(p.y - rh.y) > 2.5f || std::fabs(p.z - rh.z) > 2.5f)
						continue;   // inside his mouth, about as deep as the cheek
					sMax = std::max(sMax, p.x * sgn - cfg.cheekInner);
				}
				target[i] = std::clamp(sMax * cfg.cheekGain, 0.0f, cfg.cheekMax);
				target[i] = std::max({ target[i], r.puff, spreadPuff });   // 0.6.9i: his mouth full - both cheeks out
			} else if (spec.kind == Kind::Throat) {
				if (!cfg.throatEnabled)
					continue;
				float sMax = -1e9f;
				for (auto& p : hs) {
					if (std::fabs(p.z - rh.z) > cfg.throatSlabZ || std::fabs(p.x - rh.x) > cfg.throatSlabX)
						continue;
					float s = p.y - rh.y;
					if (s > sMax)
						sMax = s;
				}
				float raw = sMax > -1e8f ? (sMax - cfg.throatSkinOffset + cfg.throatMargin) : 0.0f;
				target[i] = std::clamp(raw * cfg.throatGain, 0.0f, cfg.throatMax);
			}
		}
		// z99z5: up at once, down slowly (not stroke by stroke)
		r.upOver = upOverNow > r.upOver ? r.upOver + (upOverNow - r.upOver) * 0.3f : r.upOver + (upOverNow - r.upOver) * 0.03f;
		// 0.4.9: each lip's bones smoothed against their neighbours along it - a snout has more lip bones than a man's mouth,
		// and one pushed further than the next made a spike at the side of the mouth (Argonian, Khajiit)
		if (cfg.lipSmooth > 0.0f) {
			for (int upper = 0; upper < 2; ++upper) {
				int   idx[kMaxSpecs];
				float xs[kMaxSpecs];
				int   n = 0;
				for (int i = 0; i < r.nspecs(); ++i) {
					if (!r.bones[i].valid || r.specs[i].kind != Kind::Lip || (r.dir(i).z > 0.0f) != (upper == 1))
						continue;
					idx[n] = i;
					xs[n] = dot(rest[i] - C, X);
					++n;
				}
				for (int a = 1; a < n; ++a)   // along the lip, left to right
					for (int b = a; b > 0 && xs[b] < xs[b - 1]; --b) {
						std::swap(xs[b], xs[b - 1]);
						std::swap(idx[b], idx[b - 1]);
					}
				if (n < 4) {
					// 1.2.16: people's lips (three bones each): the side bones eased toward halfway between the corner (which
					// does not open the lips) and the middle - pushed out far past both, the lips folded into a hard point just
					// in from each corner and the skin there stood off the shaft
					if (n == 3)
						for (const int k : { 0, 2 }) {
							const float t = target[idx[k]], mid = 0.5f * target[idx[1]];
							target[idx[k]] = t + (mid - t) * 0.5f * cfg.lipSmooth;
						}
					continue;
				}
				float sm[kMaxSpecs];
				for (int pass = 0; pass < 2; ++pass) {
					for (int k = 0; k < n; ++k) {
						const float t = target[idx[k]];
						const float l = target[idx[k > 0 ? k - 1 : k]], rr = target[idx[k < n - 1 ? k + 1 : k]];
						sm[k] = t + ((l + rr) * 0.5f - t) * 0.5f * cfg.lipSmooth;
					}
					for (int k = 0; k < n; ++k)
						target[idx[k]] = sm[k];
				}
			}
		}
		// 0.5.1: the whole lower jaw drops as far as the front of the lower lip has to go down (never up) - the jaw unhinges
		// a little for a shaft that slopes down into the mouth, instead of the lip alone stretching
		// (three bones along the jaw - front, middle, back - each as far as the length of its direction in the head profile
		// says: 1 at the front, less further back, so the jaw bends a little instead of dropping as one piece)
		for (int i = 0; i < r.nspecs(); ++i)
			if (r.specs[i].kind == Kind::Jaw && r.bones[i].valid) {
				const float share = std::clamp(len(r.specs[i].dir), 0.0f, 1.0f);
				// (0.5.2: up as well as down - the front of the jaw folds up onto the shaft's underside when the jaw opened
				// further than the shaft needs, instead of hanging below it)
				target[i] = (DeepFit::MouthNow() && r.bones[kBottomCenter].valid) ? std::clamp(target[kBottomCenter] * cfg.jawFollow, -cfg.jawFollowMax, cfg.jawFollowMax) * share : 0.0f;
				// 0.5.3: "Lower jaw fits the shaft's slope" - each jaw bone also finds the shaft's underside right above it
				// (at its own depth in the mouth) and goes to it: the front of the jaw bends up onto a shaft that slopes up
				// out of the mouth, the back stays down where the shaft is lower, instead of all three following the lip
				if (cfg.jawFitShaft > 0.0f && DeepFit::MouthNow() && inMouth) {
					const NiPoint3 rel = rest[i] - C;
					const NiPoint3 rh(dot(rel, X), dot(rel, Y), dot(rel, Z));
					float          zMin = 1e9f;
					int            hits = 0;
					float          tipY = 1e9f;   // 1.2.16: the deepest the shaft reaches in this jaw bone's lane
					for (auto& p : hs) {
						if (std::fabs(p.x - rh.x) > cfg.lipLaneWidth * 2.0f || p.z < rh.z - cfg.jawFollowMax - 6.0f)
							continue;
						tipY = std::min(tipY, p.y);
						if (std::fabs(p.y - rh.y) > cfg.lipDepthSlab * 2.5f)   // (0.5.5: wider - a ring of the shaft's mesh coming and going made the jaw flicker)
							continue;
						zMin = std::min(zMin, p.z);
						++hits;
					}
					// 1.2.16: the shaft pulled back past this bone (only its tip in his mouth): the jaw here closes up to the tip's
					// underside instead of hanging open where the shaft was - his lips and jaw follow it out
					if (hits < 2 && tipY < 1e8f && rh.y < tipY) {
						for (auto& p : hs)
							if (std::fabs(p.x - rh.x) <= cfg.lipLaneWidth * 2.0f && p.y < tipY + 1.5f && p.z >= rh.z - cfg.jawFollowMax - 6.0f) {
								zMin = std::min(zMin, p.z);
								++hits;
							}
					}
					if (hits >= 2) {
						const NiPoint3 dn = norm(r.specs[i].dir);
						// where the jaw morph left the floor of the mouth here, against the shaft's underside
						const float floorZ = rh.z - std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f) * headJawDrop(r) * share;
						const float down = floorZ - (zMin - cfg.lipMargin);   // > 0: the shaft is lower, the jaw goes down to it
						const float fit = std::clamp(down / std::max(std::fabs(dn.z), 0.3f), -cfg.jawFollowMax, cfg.jawFollowMax) * std::max(share, 0.5f);
						target[i] += (fit - target[i]) * std::clamp(cfg.jawFitShaft, 0.0f, 1.0f);
					}
				}
			}
		// 1.2.16: "Side lips close behind the shaft" - a snout's side lips (its Muzzle bones) where the shaft is not: the
		// upper one down and the lower one up, each half of how far the jaw (its shape and its bones) opened the mouth there,
		// so they meet along the jaw line behind the shaft instead of hanging open with the jaw
		if (cfg.sideSeal > 0.0f && DeepFit::MouthNow() && inMouth && !DeepFit::MegaMouthNow()) {
			float jawBones = 0.0f;
			for (int i = 0; i < r.nspecs(); ++i)
				if (r.specs[i].kind == Kind::Jaw && r.bones[i].valid)
					jawBones = std::max(jawBones, target[i]);
			const float open = std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f) * headJawDrop(r) * 0.87f + jawBones * 0.5f;
			for (int i = 0; i < r.nspecs(); ++i) {
				if (!r.bones[i].valid || r.specs[i].kind != Kind::Lip || !sideFree[i] || r.specs[i].name.rfind("Muzzle", 0) != 0)
					continue;
				const float shut = std::min(cfg.sideSeal * open * 0.5f, cfg.lipCloseMax);
				target[i] = std::max(target[i] - shut, -cfg.lipCloseMax);
			}
		}
		// 1.2.16: the jaw opened further than the shaft needs (it rides high in his mouth): his lower lip's bone hauled the lip
		// back up onto it - a lip pulled up several units while his chin stays down folds its middle up. The jaw opens that
		// much less instead (eased; half a unit of pull-up is left to the lip, as it closes onto the shaft)
		if (r.bones[kBottomCenter].valid && inMouth && DeepFit::MouthNow() && !DeepFit::MegaMouthNow()) {
			// (z75: "Lower lip pushed back up" is a setting, not the lip hauling itself up - left out; and the jaw always
			// opens at least half of what the shaft needs)
			const float up = (-target[kBottomCenter] - r.lowerUpPush) / std::max(cfg.lowerLipClose, 1.0f);   // (how far it pulls the lip up)
			// z99m: smoothed, with a dead band, and slower - it chased itself (the jaw opening less lowered the lip's pull, which opened
			// the jaw again...): a slow "breathing" of the lower lip on a vanilla woman's head, not in time with the strokes
			// 1.2.17h: slower still, a wider dead band, and at most a quarter of the shaft's height (half of it was taken on a COR woman's
			// head: her jaw opened a fraction of the shaft, her lower lip stayed shut under it, and the slow trim back and forth read as
			// her breathing)
			r.jawTrimUp += (up - r.jawTrimUp) * (1.0f - std::exp(-delta * 1.0f));
			float err = r.jawTrimUp - 0.5f;
			err = std::fabs(err) < 0.8f ? 0.0f : err - std::copysign(0.8f, err);
			r.jawTrim = std::clamp(r.jawTrim + err * (1.0f - std::exp(-delta * 0.4f)), 0.0f, std::min(2.0f, 0.25f * std::max(r.measH, 0.0f)));
			r.lowerUpPush = 0.0f;
		} else
			r.jawTrim *= std::exp(-delta * 2.0f);
		// 1.2.16: a thicker part passing his lips (a knot, a flared head, a ridge): how much thicker the shaft is at his lips than
		// it usually is (its middle thickness along what is in his mouth), as a spring (Lips bounce) - his lips bulge round it
		// (DF_LipBulge), roll out as it is dragged out and tuck in as it is pushed in (DF_LipRollOut / In), flutter as ridges
		// cross (Ripple); a big one popping out pops (the knot sound; OStrands strings his lips), a big one shoved in makes him
		// gag, one passing into his throat makes him swallow; tied, his cheeks fill. How much: the Schlong shaping row's Bulge /
		// Roll / Ripple.
		{
			static const Heads::Learned plainRow = Heads::KindDefaults("normal-plain");
			const Heads::Learned& row = r.learnClass.empty() ? plainRow : r.learnNow;
			constexpr int kNB = 32;   // (half-unit bins, from 1 unit outside his lips to 15 in)
			float zl[kNB], zh[kNB];
			for (int b = 0; b < kNB; ++b) { zl[b] = 1e9f; zh[b] = -1e9f; }
			for (auto& p : hs) {
				if (std::fabs(p.x) > 8.0f || std::fabs(p.z) > 8.0f)
					continue;
				const int b = static_cast<int>(std::floor((-p.y + 1.0f) * 2.0f));
				if (b < 0 || b >= kNB) continue;
				zl[b] = std::min(zl[b], p.z);
				zh[b] = std::max(zh[b], p.z);
			}
			auto thick = [&](int b) { return (b >= 0 && b < kNB && zh[b] > zl[b]) ? zh[b] - zl[b] : -1.0f; };
			float tLips = std::max(thick(1), thick(2));   // (from half a unit outside his lips to half a unit in)
			float v[kNB];
			int   n = 0;
			for (int b = 0; b < kNB; ++b) if (thick(b) > 0.0f) v[n++] = thick(b);
			float usual = 0.0f;
			if (n >= 3) {
				std::nth_element(v, v + n / 2, v + n);
				usual = v[n / 2];
			}
			const bool  in = inMouth && DeepFit::MouthNow() && tLips > 0.0f && usual > 0.3f;
			const float pass = in ? std::clamp((tLips - usual) / std::max(usual, 0.5f), 0.0f, 1.5f) : 0.0f;
			const float w = 12.0f, zeta = std::clamp(1.0f - 0.85f * cfg.lipBounce, 0.15f, 1.0f);
			for (int st = 0, steps = std::clamp(static_cast<int>(std::ceil(delta * w / 0.3f)), 1, 8); st < steps; ++st) {
				const float h = delta / steps;
				r.passV += (w * w * (pass - r.passK) - 2.0f * zeta * w * r.passV) * h;
				r.passK += r.passV * h;
			}
			r.passK = std::clamp(r.passK, -0.5f, 2.0f);
			// ridges crossing: each quick change of thickness at his lips is a flutter (decays fast)
			const float dT = (in && r.passPrevT > 0.0f) ? std::fabs(tLips - r.passPrevT) : 0.0f;
			r.passPrevT = in ? tLips : 0.0f;
			r.rippleK = std::max(r.rippleK * std::exp(-delta * 12.0f), std::clamp(dT / 0.15f, 0.0f, 1.0f) * row.ripple);
			const bool tiedNow = g_clock < r.tieUntil;
			float      bulge = 100.0f * std::max(r.passK, 0.0f) * row.bulge + 60.0f * r.rippleK;
			if (tiedNow) bulge = std::max(bulge, 80.0f * row.bulge);
			const float drag = std::clamp(std::fabs(r.vel) / 10.0f, 0.0f, 1.0f) * std::max(r.passK, 0.0f) * row.roll * 100.0f;
			const float km = 1.0f - std::exp(-delta * 15.0f);
			r.morph[kLipBulge] += (std::clamp(bulge, 0.0f, 100.0f) - r.morph[kLipBulge]) * km;
			r.morph[kLipRollOut] += (std::clamp(r.vel < -2.0f ? drag : 0.0f, 0.0f, 100.0f) - r.morph[kLipRollOut]) * km;
			r.morph[kLipRollIn] += (std::clamp(r.vel > 2.0f ? drag : 0.0f, 0.0f, 100.0f) - r.morph[kLipRollIn]) * km;
			// (the lips catch on a ridge, then slip: a nudge to each lip's ripple spring against the stroke - bones)
			if (r.rippleK > 0.3f && dT > 0.0f)
				for (int i = 0; i < r.nspecs() && i < 48; ++i)
					if (r.bones[i].valid && (r.specs[i].kind == Kind::Lip || r.specs[i].kind == Kind::Corner))
						r.waveVel[i] += (r.vel > 0.0f ? -1.0f : 1.0f) * r.rippleK * 2.0f;
			const bool shaped = g_clock - r.shapeAt < 5.0 && (r.shape == 3 || r.shape == 4);
			if (in && shaped && pass > 0.5f)
				r.passBig = true;
			if (r.passBig && pass < 0.15f) {   // it has left his lips
				r.passBig = false;
				if (r.vel < -2.0f && !tiedNow) {   // pulled out: a pop
					r.popAt = g_clock;
					if (auto a = r.actor.get())
						playSound("knot", a.get(), Config::get().soundGag * 0.6f);
				}
			}
			// a big part shoved in through his lips: he gags (as Anatomica's gags do)
			if (in && pass > 0.6f && r.vel > 3.0f && g_clock - r.gagAt > std::max(cfg.autoGagCooldown, 2.0f)) {
				r.gagAt = g_clock;
				r.gagK = std::clamp(pass, 0.6f, 1.2f);
			}
			// a knot / flared head going on into his throat: he swallows round it
			if (in && shaped && r.vel > 0.5f && g_clock - r.gulpAt > 2.0) {
				const int b = static_cast<int>(std::floor((cfg.throatFrom + 1.0f) * 2.0f));
				const float tt = std::max(thick(b), thick(b + 1));
				if (tt > 0.0f && (tt - usual) / std::max(usual, 0.5f) > 0.5f)
					r.gulpAt = g_clock;
			}
			// tied: his cheeks fill round the knot (cheek bones)
			if (tiedNow)
				r.puffWant = std::max(r.puffWant, 0.5f * cfg.cheekMax);
		}
		// 1.2.16: DF_CornerPull by how far his corners are meant to close in (the corner bones' pull inwards), "Corners pulled
		// forward" units at 100; eased
		{
			float in = 0.0f;
			for (int i : { 6, 7 })
				if (i < r.nspecs() && r.bones[i].valid)
					in += std::max(0.0f, -target[i]) * 0.5f;
			const float want = (cfg.cornerPull > 0.0f && DeepFit::MouthNow() && inMouth) ? std::clamp(100.0f * in * cfg.cornerPull * (r.mawKindC == 0 ? 1.0f - cfg.lipZip : 1.0f), 0.0f, 100.0f) : 0.0f;   // (1.2.16b: the zip does its job)
			r.morph[kCornerPull] += (want - r.morph[kCornerPull]) * (1.0f - std::exp(-delta * 8.0f));
			// 1.2.16b: DF_CornerFollow (a head with its own - the Khajiit's): the skin his corner bones leave behind follows
			// them in, 1:1 - so closing the corners never leaves the upper lip beside them standing out
			const float wantF = (DeepFit::MouthNow() && inMouth) ? std::clamp(100.0f * in / 3.0f, 0.0f, 100.0f) : 0.0f;   // (in: the two corners' pull, averaged; the shape is 3 units at 100)
			r.morph[kCornerFollow] += (wantF - r.morph[kCornerFollow]) * (1.0f - std::exp(-delta * 8.0f));
		}
		// z94: no V or peak in a lip - each lip's middle never closes further onto the shaft than its sides by more than 0.6
		// units (the middle takes the pull-downs / push-ups in full and the sides only part, and strong settings drew the
		// upper lip's middle down into a point and dragged the lower lip's middle up into a flap)
		if (DeepFit::MouthNow() && inMouth) {
			int ul = -1, ur = -1, bl = -1, br = -1;
			for (int i = 0; i < r.nspecs(); ++i) {
				const auto& n = r.specs[i].name;
				if (n == "Upper Lip Left") ul = i; else if (n == "Upper Lip Right") ur = i;
				else if (n == "Bottom Lip Left") bl = i; else if (n == "Bottom Lip Right") br = i;
			}
			// z96: tighter on the upper lip (its middle still caught on a calibrated High Poly Head at 0.6); the lower lip's middle
			// may wrap a little more round the shaft
			auto guard = [&](int c, int a, int b, float maxDip) {
				if (c < 0 || a < 0 || b < 0 || !r.bones[c].valid || !r.bones[a].valid || !r.bones[b].valid) return;
				const float side = std::min(target[a], target[b]);
				if (target[c] < side - maxDip) target[c] = side - maxDip;   // (closing onto the shaft is below 0)
			};
			guard(kUpperCenter, ul, ur, 0.3f);
			guard(kBottomCenter, bl, br, 0.45f);
		}
		// 0.5.4: the tongue (DeepFit's mouths): pushed down as far as the shaft's underside is below its top, between the
		// middle and the front of the lower jaw
		r.tongueWant = 0.0f;
		r.tongueLicks = false;
		if (cfg.tonguePush > 0.0f && DeepFit::MouthNow() && inMouth) {
			int jf = -1, jm = -1;
			for (int i = 0; i < r.nspecs(); ++i)
				if (r.specs[i].kind == Kind::Jaw && r.bones[i].valid) {
					if (r.specs[i].name == "Lower Jaw Front") jf = i;
					else if (r.specs[i].name == "Lower Jaw Mid") jm = i;
				}
			if (jf >= 0 && jm >= 0) {
				const NiPoint3 at = (rest[jf] + rest[jm]) * 0.5f - C;
				const NiPoint3 rh(dot(at, X), dot(at, Y), dot(at, Z));
				float          zMin = 1e9f;
				int            hits = 0;
				for (auto& p : hs)
					if (std::fabs(p.y - rh.y) < 2.0f && std::fabs(p.x - rh.x) < 1.5f && p.z > rh.z - 8.0f) {
						zMin = std::min(zMin, p.z);
						++hits;
					}
				if (hits >= 2) {
					// the floor here after the jaw morph and the jaw bones, and the tongue lying on it
					const float drop = std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f) * headJawDrop(r) * 0.75f + 0.5f * (target[jf] + target[jm]) * 0.9f;
					const float top = rh.z - drop + cfg.tongueHeight;
					// (0.5.5: and up to it, when the shaft is above it - the tongue stays on the shaft's underside)
					// (0.6.4: a DeepFit mouth's tongue only goes down - raised to meet the shaft it came up round it and through it,
					// and the floor of the mouth, which now makes room for it, came up with it)
					r.tongueWant = std::clamp((top - (zMin - cfg.lipMargin)) * cfg.tonguePush, 0.0f, cfg.tongueMax);
					r.tongueLicks = true;
				}
			}
		}
		// nose base follows the upper lip centre
		if (r.bones[8].valid)
			target[8] = std::clamp(target[kUpperCenter] * cfg.noseFollow, 0.0f, cfg.noseMax);

		// 1.2.16z: where the lips must be to clear the shaft, before any easing (see the smoothing below)
		float clearT[kMaxSpecs];
		// 1.2.16z: his jaw opens through a face shape that MFEE eases in (its blend time, after Papyrus has passed the call on -
		// 0.15-0.25 s all told), while his lip bones move at once. As a thicker part arrived the bones were placed for a jaw
		// that was not open yet: the lower lip went into the shaft until the jaw caught up (the clip on each stroke in). The
		// lower lip makes up the jaw's shortfall itself until it arrives
		{
			const auto& cj = cfgOf(r);
			const float tau = std::max(static_cast<float>(cj.morphLerpMs) / 1000.0f * 0.6f + (mfeeDirect() ? 0.01f : 0.08f), 0.02f);
			r.jawSeen += (r.morph[0] - r.jawSeen) * (1.0f - std::exp(-delta / tau));
			const float shortU = std::max(r.morph[0] - r.jawSeen, 0.0f) / 100.0f * std::max(cj.jawUnits, 0.1f);
			if (shortU > 0.02f && r.full && g_clock - r.inAt > 0.75)
				for (int i = 0; i < r.nspecs(); ++i) {
					const auto kd = r.specs[i].kind;
					if (!r.bones[i].valid || r.dir(i).z >= 0.0f || kd != Kind::Lip)
						continue;
					target[i] += shortU * (i == kBottomCenter ? 1.0f : 0.8f);
				}
		}
		// 1.2.16z: the ring places his lips and his jaw shape opens his mouth - his lip, corner and jaw bones all stand down (set
		// back here after everything above: a few of the steps put a little onto the lip bones again, and the jaw bones fitted
		// themselves to the shaft on top of the ring, out of step with it)
		if (r.ringActive)
			for (int i = 0; i < r.nspecs(); ++i) {
				const auto kd = r.specs[i].kind;
				if (kd == Kind::Lip || kd == Kind::Corner || kd == Kind::Jaw) target[i] = 0.0f;
			}
		std::copy(std::begin(target), std::end(target), std::begin(clearT));
		// 0.5.2: "Pull-out hold" - the lips, corners and jaw bones close in at most this fast (4 units in that many seconds);
		// they still open at once round a thicker part
		if (cfg.pullOutHold > 0.0f)
			for (int i = 0; i < r.nspecs(); ++i) {
				const auto kd = r.specs[i].kind;
				if (r.bones[i].valid && (kd == Kind::Lip || kd == Kind::Corner || kd == Kind::Jaw) && target[i] < r.bones[i].cur)
					target[i] = std::max(target[i], r.bones[i].cur - 4.0f * delta / cfg.pullOutHold);
			}
		// 0.5.4: and the jaw bones open no faster than "Opening ease"; 0.5.5: the lips and corners too - going back in, the
		// tip reaching his lips made every lip jump open to "Lips open at least" in one frame (the jerk at the start of each stroke)
		if (cfg.openEase > 0.0f)
			for (int i = 0; i < r.nspecs(); ++i) {
				const auto kd = r.specs[i].kind;
				if (r.bones[i].valid && (kd == Kind::Jaw || kd == Kind::Lip || kd == Kind::Corner) && target[i] > r.bones[i].cur)
					target[i] = std::min(target[i], r.bones[i].cur + 4.0f * delta / cfg.openEase * (1.0f + 1.5f * std::max(target[i] - r.bones[i].cur, 0.0f)));   // 0.5.7: catches up when far behind
			}
		// 1.2.16: "Sucking pulse when still" - held still or stroking slowly, his side lips (a snout's Muzzle bones), corners
		// and cheeks pull in onto the shaft and let go, every SuckRate seconds; eased in and out
		{
			const bool slow = r.full && std::fabs(r.vel) < 2.0f && DeepFit::MouthNow();   // (the tongue uses it too)
			r.stillT = slow ? r.stillT + delta : 0.0f;
			r.suckK += ((r.stillT > 0.6f ? 1.0f : 0.0f) - r.suckK) * (1.0f - std::exp(-delta * 3.0f));
			if (r.suckK > 0.01f && cfg.suckPulse > 0.0f) {
				r.suckPh = std::fmod(r.suckPh + delta / std::max(cfg.suckRate, 0.5f), 1.0f);
				const float pull = cfg.suckPulse * r.suckK * (0.5f - 0.5f * std::cos(6.2831853f * r.suckPh));
				for (int i = 0; i < r.nspecs(); ++i) {
					if (!r.bones[i].valid)
						continue;
					const auto kd = r.specs[i].kind;
					if (kd == Kind::Corner || (kd == Kind::Lip && r.specs[i].name.rfind("Muzzle", 0) == 0))
						target[i] = std::max(target[i] - pull, -cfg.lipCloseMax);
					else if (kd == Kind::Cheek)
						target[i] -= pull * 1.5f;   // (hollowed)
				}
			} else
				r.suckPh = 0.0f;
		}
		// 1.2.16: "Lips ripple along the jaw" / "Lips bounce" - each lip bone a small spring following the stroke (rolled out
		// pulling back, tucked in pushing in); the further back along the mouth, the slower it follows, so the movement runs
		// back along the jaw; underdamped by Bounce, so it overshoots and settles when the stroke turns
		float waveOff[kMaxSpecs] = {};
		if (cfg.lipWave > 0.0f || cfg.lipBounce > 0.0f) {
			float front = -1e9f, back = 1e9f;
			for (int i = 0; i < r.nspecs(); ++i)
				if (r.bones[i].valid && (r.specs[i].kind == Kind::Lip || r.specs[i].kind == Kind::Corner)) {
					const float f = dot(rest[i] - C, Y);
					front = std::max(front, f);
					back = std::min(back, f);
				}
			const float span = std::max(front - back, 1.0f);
			const float in = (r.full && DeepFit::MouthNow()) ? std::clamp(-r.vel / std::max(cfg.lipDragSpeed, 1.0f), -1.0f, 1.0f) * cfg.lipWave : 0.0f;
			const float zeta = std::clamp(1.0f - 0.85f * cfg.lipBounce, 0.15f, 1.0f);
			for (int i = 0; i < r.nspecs() && i < 48; ++i) {
				if (!r.bones[i].valid || (r.specs[i].kind != Kind::Lip && r.specs[i].kind != Kind::Corner))
					continue;
				const float lag = 0.03f + 0.25f * (front - dot(rest[i] - C, Y)) / span;   // seconds to follow (front fast, back slow)
				const float w = 1.0f / lag;
				const int   steps = std::clamp(static_cast<int>(std::ceil(delta * w / 0.3f)), 1, 8);
				const float h = delta / steps;
				for (int st = 0; st < steps; ++st) {
					const float acc = w * w * (in - r.wavePos[i]) - 2.0f * zeta * w * r.waveVel[i];
					r.waveVel[i] += acc * h;
					r.wavePos[i] += r.waveVel[i] * h;
				}
				r.wavePos[i] = std::clamp(r.wavePos[i], -2.0f, 2.0f);
				waveOff[i] = r.wavePos[i];
			}
		}
		// smooth + apply
		const float k = 1.0f - std::exp(-delta * cfg.smoothSpeed);
		// 0.4.5: a low-poly shaft: the lips ease more slowly (its few vertices step from frame to frame)
		const float kLip = hs.size() < 600 ? 1.0f - std::exp(-delta * cfg.smoothSpeed * 0.4f) : k;
		r.drag += (r.dragWant - r.drag) * (1.0f - std::exp(-delta * 8.0f));
		for (int i = 0; i < r.nspecs(); ++i) {
			auto& b = r.bones[i];
			if (!b.valid)
				continue;
			b.cur += (target[i] - b.cur) * ((r.specs[i].kind == Kind::Lip || r.specs[i].kind == Kind::Corner) ? kLip : k);
			// 1.2.16z: never behind the shaft - a thick part arriving on a fast stroke (the base at full insertion) went
			// through the lips while they eased open; they now open to clear it at once and only ease when closing in
			// (1.2.16z: not in the first moment of a go - as the scene starts the shaft swings in through his chin before PPA has
			// it aimed at his mouth, and snapping clear of that dropped his lower lip as far as it goes: a gaping face at the start
			// of every scene)
			if (cfg.lipsNoClip && r.full && g_clock - r.inAt > 0.75 && (r.specs[i].kind == Kind::Lip || r.specs[i].kind == Kind::Corner) && clearT[i] > b.cur)
				b.cur = clearT[i];
			// z99h: his lower lip's bones pulled down no further than "lower lip: pulled down at most" - a shaft riding 4-5 under
			// his mouth took them 5.5 down, the skin under them went too and his chin stood out like a duck's bill (the shaft wrap
			// keeps the lip itself on the outside of the shaft)
			if (cfg.lowerLipCap > 0.0f && r.specs[i].kind == Kind::Lip && r.dir(i).z < 0.0f && b.cur > cfg.lowerLipCap)
				b.cur = cfg.lowerLipCap;
			if (std::fabs(b.cur) < 1e-4f)
				b.cur = 0.0f;
			NiPoint3 d = norm(r.dir(i));
			NiPoint3 offWorld = (X * d.x + Y * d.y + Z * d.z) * b.cur;
			if (r.specs[i].kind == Kind::Lip || r.specs[i].kind == Kind::Corner)   // 0.4.0: the lips drag with the stroke
				offWorld = offWorld + Y * (r.drag * (r.specs[i].kind == Kind::Corner ? 0.4f : 1.0f));
			// 1.2.16z: "Upper lip: forward and down onto the shaft" - forced on top of the fitting (eased in with the depth)
			if ((cfg.upperLipOnto > 0.0f || cfg.upperLipOntoDown > 0.0f) && r.specs[i].kind == Kind::Lip && r.dir(i).z > 0.0f && r.full) {
				const float kOn = std::clamp(r.depthK * 2.0f, 0.0f, 1.0f) * (i == kUpperCenter ? 1.0f : 0.6f);
				float down = (cfg.upperLipOntoDown >= 0.0f ? cfg.upperLipOntoDown : 0.6f * cfg.upperLipOnto) * kOn;
				// (1.2.16z: down ONTO the shaft, never into it - no further than its surface under that lip. Forced the whole way,
				// at the base of the shaft - its thickest part - it pushed the upper lip a couple of units into it)
				if (r.surfT[i] > -1e8f)
					down = std::min(down, std::max(b.cur - r.surfT[i], 0.0f));
				offWorld = offWorld + Y * (cfg.upperLipOnto * kOn) - Z * down;
			}
			if (waveOff[i] != 0.0f)   // 1.2.16: the ripple - out along the mouth and a little out from the shaft (rolled)
				offWorld = offWorld + Y * waveOff[i] + (X * d.x + Y * d.y + Z * d.z) * (0.35f * waveOff[i]);
			const NiTransform& P = b.parent->world;
			NiPoint3 offLocal = P.rotate.Transpose() * offWorld;
			if (P.scale > 1e-6f)
				offLocal = offLocal * (1.0f / P.scale);
			// 1.2.19: own mode on real mouth bones - the bones left at rest, the mouth shapes alone open it (as on the player, whose
			// head DeepFit took for the game head after a race swap: its bones were plugin-only and moved nothing, and his mouth worked;
			// on an NPC the bones moved too and opened his lips 10-16 past the inside of his mouth)
			if (r.bonesRest) offLocal = NiPoint3(0, 0, 0);
			b.node->local.translate = b.restLocal + offLocal;
			b.node->world = P * b.node->local;
			// (1.2.17t: the first bones no longer moved with the copies - see syncMirror)
		}

		if (cfg.debugLog && g_logTimer > 1.0f) {
			logs::info("DeepFit: shaft verts {} | upper {:.2f} lower {:.2f} cornerL {:.2f} nose {:.2f} throat {:.2f}/{:.2f}/{:.2f} | lips as drawn off the shaft: upper {:.2f} lower {:.2f} corners {:.2f}, nudged {:+.2f} / {:+.2f} / {:+.2f}",
				shaft.size(), r.bones[0].cur, r.bones[3].cur, r.bones[6].cur, r.bones[8].cur, r.bones[9].cur, r.bones[10].cur, r.bones[11].cur,
				r.lastGapU, r.lastGapL, r.lastGapC, r.loopU, r.loopL, r.loopC);
		}
	}

	void relax(Receiver& r, float delta)
	{
		auto& cfg = cfgOf(r);
		r.full = false;
		ringRelax(r);   // 1.2.16z
		r.shaftWorld.clear();   // 0.5.9
		r.depthPrev = -1.0f;
		r.vel *= std::exp(-delta * 6.0f);
		r.depthK *= std::exp(-delta * 4.0f);
		r.dragWant = 0.0f;
		r.drag -= r.drag * (1.0f - std::exp(-delta * 8.0f));
		// 0.4.0: after he pulls out the mouth stays a little open for a moment, then he swallows
		if (r.wasIn) {
			r.wasIn = false;
			r.leftAt = g_clock;
			r.recoverGulped = false;
		}
		const double tl = g_clock - r.leftAt;
		const bool   holding = cfg.recoverHold > 0.0f && tl < cfg.recoverHold;
		if (!r.recoverGulped && cfg.recoverGulp && tl > cfg.recoverHold * 0.6 && tl < 5.0) {
			r.recoverGulped = true;
			if (g_clock - r.gulpAt > 1.0)
				r.gulpAt = g_clock;
		}
		{   // 0.2.0: no shaft: the mouth morphs ease back to nothing
			const float km = 1.0f - std::exp(-delta * 6.0f);
			for (int m = 0; m < kMorphs; ++m) {
				const float to = (m == 0 && holding) ? r.leftJaw * cfg.recoverOpen : 0.0f;
				r.morph[m] += (to - r.morph[m]) * (m == 0 && holding ? 1.0f - std::exp(-delta * 3.0f) : km);
			}
			r.teeth = false;
		}
		// no shaft nearby: ease every bone back to rest
		const float k = 1.0f - std::exp(-delta * Config::get().smoothSpeed);
		for (int i = 0; i < r.nspecs(); ++i) {
			auto& b = r.bones[i];
			if (!b.valid || (b.cur == 0.0f && r.drag == 0.0f && !(r.specs[i].kind == Kind::Cheek && r.puff > 0.0f)))
				continue;
			if (r.specs[i].kind == Kind::Cheek)   // 0.6.9i: his mouth full after a finish - the cheeks stay out
				b.cur += (r.puff - b.cur) * k;
			else
				b.cur *= (1.0f - k);
			if (std::fabs(b.cur) < 1e-4f)
				b.cur = 0.0f;
			if (std::fabs(r.drag) < 1e-4f)
				r.drag = 0.0f;
			NiPoint3 d = norm(r.dir(i));
			NiPoint3 offWorld = (r.fx * d.x + r.fy * d.y + r.fz * d.z) * b.cur;   // 0.1.3: the face's own axes
			if (r.specs[i].kind == Kind::Lip || r.specs[i].kind == Kind::Corner)
				offWorld = offWorld + r.fy * (r.drag * (r.specs[i].kind == Kind::Corner ? 0.4f : 1.0f));
			const NiTransform& P = b.parent->world;
			NiPoint3 offLocal = P.rotate.Transpose() * offWorld;
			if (P.scale > 1e-6f)
				offLocal = offLocal * (1.0f / P.scale);
			// 1.2.19: own mode on real mouth bones - the bones left at rest, the mouth shapes alone open it (as on the player, whose
			// head DeepFit took for the game head after a race swap: its bones were plugin-only and moved nothing, and his mouth worked;
			// on an NPC the bones moved too and opened his lips 10-16 past the inside of his mouth)
			if (r.bonesRest) offLocal = NiPoint3(0, 0, 0);
			b.node->local.translate = b.restLocal + offLocal;
			b.node->world = P * b.node->local;
			// (1.2.17t: the first bones no longer moved with the copies - see syncMirror)
		}
	}

	// ------------------------------------------------------------------ hook

	// 0.3.0: switched from outside (the key, other mods' mod events): -1 = as the setting says
	std::atomic<int> g_megaOverride{ -1 };
	std::atomic<int> g_mouthOverride{ -1 };

	void startFinish(Receiver& r, float loads);   // 0.6.9h (below)
	class ModEvents : public BSTEventSink<SKSE::ModCallbackEvent>
	{
	public:
		static ModEvents* Get()
		{
			static ModEvents m;
			return &m;
		}
		BSEventNotifyControl ProcessEvent(const SKSE::ModCallbackEvent* a_event, BSTEventSource<SKSE::ModCallbackEvent>*) override
		{
			if (!a_event)
				return BSEventNotifyControl::kContinue;
			const std::string_view name = a_event->eventName.c_str() ? a_event->eventName.c_str() : "";
			const int v = a_event->numArg < -0.5f ? -1 : (a_event->numArg > 0.5f ? 1 : 0);
			if (name == "DeepFit_MegaMouth") {
				g_megaOverride = v;
				logs::info("DeepFit: mega mouth {} (mod event)", v < 0 ? "back to the setting" : (v ? "on" : "off"));
			} else if (name == "DeepFit_Gulp" || name == "DeepFit_Gag" || name == "DeepFit_Shape") {   // 0.4.0: from Anatomica, sender = him
				auto* who = a_event->sender ? a_event->sender->As<Actor>() : nullptr;
				if (who) {
					auto& r = g_receivers[who->GetFormID()];
					if (name != "DeepFit_Shape")
						r.extAt = g_clock;   // 0.4.0: Anatomica sends them - DeepFit's own wait
					if (name == "DeepFit_Gulp")
						r.gulpAt = g_clock;
					else if (name == "DeepFit_Gag") {
						r.gagAt = g_clock;
						r.gagK = std::clamp(a_event->numArg, 0.3f, 2.0f);
					} else {
						r.shape = static_cast<int>(a_event->numArg + 0.5f);
						r.shapeAt = g_clock;
						r.shapeFromAnatomica = true;
					}
				}
			} else if (name == "ostim_thread_scenechanged" || name == "ostim_scenechanged") {
				// 1.2.16z: a scene changed - each fitted man in a scene asks what kind of oral it is now (once, not every few seconds)
				g_sceneGen.fetch_add(1, std::memory_order_relaxed);
			} else if (name == "ostim_actor_orgasm" || name == "ostim_orgasm" || name == "DeepFit_Finish") {
				// 0.6.9h: a finish. OStim's: sender = the man who comes - a finish in the mouth of whoever has his shaft in it
				// (or had it a moment ago). DeepFit_Finish (another mod): sender = the one it is in, numArg = loads
				auto* who = a_event->sender ? a_event->sender->As<Actor>() : nullptr;
				if (who && name == "DeepFit_Finish") {
					if (auto it = g_receivers.find(who->GetFormID()); it != g_receivers.end())
						startFinish(it->second, a_event->numArg > 0.0f ? a_event->numArg : 1.0f);
				} else if (who && Config::get().finishOn) {
					for (auto& [id, r] : g_receivers)
						if (r.giver == who->GetFormID() && g_clock - r.giverAt < 2.0 && (r.full || g_clock - r.leftAt < 1.0))
							startFinish(r, 1.0f);
				}
			} else if (name == "DeepFit_Mouth") {
				g_mouthOverride = v;
				logs::info("DeepFit: opening the mouth {} (mod event)", v < 0 ? "back to the setting" : (v ? "on" : "off"));
			}
			return BSEventNotifyControl::kContinue;
		}
	};

	// 0.4.4: sounds - a swallow, a gag, a breath after he pulls out. WAV / XWM files in Data\\Sound\\Fx\\DeepFit\\<gulp / gag /
	// gasp> (any number, one picked at random); with none for swallows, Anatomica's gulps are used
	struct SoundKind
	{
		std::vector<std::string> files;
		int                      last = -1;
		bool                     looked = false;
	};
	std::unordered_map<std::string, SoundKind> g_sounds;
	std::mutex                                 g_soundLock;   // (the menu counts the files too)

	SoundKind& lookSounds(const std::string& kind)
	{
		auto& k = g_sounds[kind];
		if (k.looked)
			return k;
		k.looked = true;
		auto scan = [&](const char* dirName) {
			std::error_code ec;
			const std::filesystem::path dir = std::filesystem::path("Data/Sound/Fx") / dirName / kind;
			for (auto it = std::filesystem::directory_iterator(dir, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
				if (!it->is_regular_file(ec))
					continue;
				std::string ext = it->path().extension().string();
				for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (ext == ".wav" || ext == ".xwm")
					k.files.push_back(std::string("Sound\\Fx\\") + dirName + "\\" + kind + "\\" + it->path().filename().string());
			}
		};
		scan("DeepFit");
		if (k.files.empty() && (kind == "gulp" || kind == "gag"))   // 0.6.9l: Anatomica's gag sounds too, when DeepFit has none
			scan("Anatomica");
		std::sort(k.files.begin(), k.files.end());
		logs::info("DeepFit: {} sound file(s) for \"{}\"", k.files.size(), kind);
		return k;
	}

	// (CommonLibSSE-NG 3.7 has neither of these two: the game's own functions, called directly)
	void idFromPath(BSResource::ID& a_id, const char* a_path)
	{
		using func_t = void (*)(BSResource::ID*, const char*);
		static REL::Relocation<func_t> func{ RELOCATION_ID(68635, 69979) };
		func(&a_id, a_path);
	}

	void soundHandleByFile(BSAudioManager* a_am, BSSoundHandle& a_handle, const BSResource::ID& a_file, std::uint32_t a_flags, std::uint32_t a_priority)
	{
		using func_t = void (*)(BSAudioManager*, BSSoundHandle&, const BSResource::ID&, std::uint32_t, std::uint32_t);
		static REL::Relocation<func_t> func{ RELOCATION_ID(66402, 67664) };
		func(a_am, a_handle, a_file, a_flags, a_priority);
	}

	void playSound(const char* kind, Actor* a, float volume)
	{
		auto* am = BSAudioManager::GetSingleton();
		if (!a || !am || volume <= 0.0f)
			return;
		std::string file;
		{
			std::lock_guard lk(g_soundLock);
			auto& k = lookSounds(kind);
			if (k.files.empty())
				return;
			int i = std::uniform_int_distribution<int>(0, static_cast<int>(k.files.size()) - 1)(g_rng);
			if (k.files.size() > 1 && i == k.last)
				i = (i + 1) % static_cast<int>(k.files.size());
			k.last = i;
			file = k.files[static_cast<std::size_t>(i)];
		}
		BSResource::ID id;
		idFromPath(id, file.c_str());
		BSSoundHandle h;
		soundHandleByFile(am, h, id, 0x1A, 0);
		if (!h.IsValid())
			return;
		auto* root = a->Get3D(false);
		if (auto* at = root ? root->GetObjectByName("NPC Head [Head]") : nullptr)
			h.SetObjectToFollow(at);
		else
			h.SetPosition(a->GetPosition());
		h.SetVolume(std::clamp(volume, 0.0f, 2.0f));
		h.SetFrequency(std::uniform_real_distribution<float>(0.94f, 1.06f)(g_rng));
		h.Play();
	}

	// each new swallow / gag / pull-out once (Anatomica's own swallows and gags are left to it unless asked)
	void soundsFor(Receiver& r, Actor* a)
	{
		const auto& cfg = cfgOf(r);
		auto own = [&](double at) { return std::fabs(at - r.extAt) > 1e-6; };
		if (r.gulpAt > r.gulpSounded) {
			r.gulpSounded = r.gulpAt;
			if (g_clock - r.gulpAt < 0.5 && (own(r.gulpAt) || !cfg.soundOwnOnly))
				playSound("gulp", a, cfg.soundGulp);
		}
		if (r.gagAt > r.gagSounded) {
			r.gagSounded = r.gagAt;
			// 0.6.9l: every gag, Anatomica's too (Anatomica 2.7e stays quiet when DeepFit is installed - DeepFit plays it)
			if (g_clock - r.gagAt < 0.5)
				playSound("gag", a, cfg.soundGag * std::clamp(0.7f + 0.3f * r.gagK, 0.7f, 1.3f));
		}
		if (r.coughAt > r.coughSounded && g_clock >= r.coughAt) {   // 0.6.9i: a cough (Sound\Fx\DeepFit\cough, else a gag sound)
			r.coughSounded = r.coughAt;
			if (g_clock - r.coughAt < 0.5)
			{
				bool none;
				{
					std::lock_guard lk(g_soundLock);
					none = lookSounds("cough").files.empty();
				}
				playSound(none ? "gag" : "cough", a, cfg.soundGag);
			}
		}
		if (r.leftAt > r.gaspSounded) {
			r.gaspSounded = r.leftAt;
			if (g_clock - r.leftAt < 0.5)
				playSound("gasp", a, cfg.soundGasp);
		}
	}

	// 0.4.2: what his face should show (eyes / brows), per actor; set by the frame task, put on in the animation update
	struct FaceWant
	{
		float want[8] = {};
		float teeth = -1.0f;   // 1.2.7: the teeth-open modifier (12) held at this (-1: left to the game / OStim)
		bool  holdMouth = false;   // 1.2.16z: the phonemes (lip sync, the scene's breathing) held off his face
	};
	struct FaceState
	{
		float want[8] = {}, base[8] = {}, sent[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
		bool  on = false, wanted = false;
		int   ph = -1;                                // 0.4.5: his jaw opened with a phoneme (a head without DeepFit's morphs)
		float phWant = 0.0f, phBase = 0.0f, phSent = -1.0f;
		float teeth = 0.0f;   // 1.2.7
		bool  teethOn = false;
		double teethAt = -1e9;   // (when it was last asked for - not fitted for a second: given back)
		double holdAt = -1e9;    // 1.2.16z: holdMouth last asked for
		float  held = 0.0f;      // 1.2.16z: how far the phonemes are held off (eased in and out)
		double toldAt = -1e9;   // 1.2.16z: last debug line about his face
	};
	std::mutex                              g_faceLock;
	std::unordered_map<FormID, FaceState>   g_face;
	std::atomic<int>                        g_faceN{ 0 };

	void setFaceWant(FormID id, const FaceWant& fw)
	{
		bool any = false;
		for (float w : fw.want)
			any |= w > 0.01f;
		std::lock_guard lk(g_faceLock);
		auto it = g_face.find(id);
		if (it == g_face.end()) {
			if (!any && fw.teeth < 0.0f && !fw.holdMouth)
				return;
			it = g_face.emplace(id, FaceState{}).first;
			g_faceN = static_cast<int>(g_face.size());
		}
		std::copy(std::begin(fw.want), std::end(fw.want), it->second.want);
		it->second.wanted = any;
		it->second.teethOn = fw.teeth >= 0.0f;   // 1.2.7
		if (fw.holdMouth)
			it->second.holdAt = g_clock;
		if (fw.teeth >= 0.0f) {
			it->second.teeth = fw.teeth;
			it->second.teethAt = g_clock;
		}
	}

	// 0.4.5: his jaw by a phoneme (0-1), for a head whose profile names one (its own morphs are not there)
	void setJawWant(FormID id, int ph, float v)
	{
		std::lock_guard lk(g_faceLock);
		auto it = g_face.find(id);
		if (it == g_face.end()) {
			if (v <= 0.005f)
				return;
			it = g_face.emplace(id, FaceState{}).first;
			g_faceN = static_cast<int>(g_face.size());
		}
		it->second.ph = ph;
		it->second.phWant = v;
	}

	// right after the game poses him: over whatever OStim's expression / the blinking set (never below it)
	void applyFace(Actor* a)
	{
		if (g_faceN.load(std::memory_order_relaxed) == 0 || !a)
			return;
		std::lock_guard lk(g_faceLock);
		auto it = g_face.find(a->GetFormID());
		if (it == g_face.end())
			return;
		auto& f = it->second;
		auto* fg = a->GetFaceGenAnimationData();
		if (!fg || !fg->modifierKeyFrame.values || fg->modifierKeyFrame.count < 8)
			return;
		auto* vals = fg->modifierKeyFrame.values;
		for (std::uint32_t i = 0; i < 8; ++i) {
			if (i == 2 || i == 3)
				continue;
			const float cur = vals[i];
			// (0.6.4: only a real change counts as someone else's - the game eases these values between frames, and taking
			// each small step as the new base made the eyes creep and jump)
			if (std::fabs(cur - f.sent[i]) > 0.08f)
				f.base[i] = cur;   // someone else set it since: that is what we go over
			const float out = f.wanted ? std::max(f.base[i], f.want[i]) : f.base[i];
			fg->modifierKeyFrame.SetValue(i, out);
			f.sent[i] = out;
		}
		if (f.ph >= 0 && fg->phenomeKeyFrame.values && static_cast<std::uint32_t>(f.ph) < fg->phenomeKeyFrame.count) {
			const float cur = fg->phenomeKeyFrame.values[f.ph];
			if (std::fabs(cur - f.phSent) > 1e-3f)
				f.phBase = cur;   // the lip sync / OStim's expression set it since
			// 0.4.7: while DeepFit holds his jaw, its own value alone - the scene's expression animates the same phoneme and
			// going over it made the jaw twitch
			const float out = f.phWant > 0.005f ? f.phWant : f.phBase;
			fg->phenomeKeyFrame.SetValue(f.ph, out);
			f.phSent = out;
			if (f.phWant <= 0.005f)
				f.ph = -1;   // given back
		}
		if (f.teethOn && g_clock - f.teethAt > 0.25) {   // no longer asked for (out of the scene): eased shut, then given back
			f.teeth = std::max(0.0f, f.teeth - 0.08f);
			if (f.teeth <= 0.0f)
				f.teethOn = false;
		}
		if (f.teethOn && fg->modifierKeyFrame.count > 12)   // 1.2.7: the teeth-open modifier, held while he is fitted in a scene
			fg->modifierKeyFrame.SetValue(12, f.teeth);
		// 1.2.16z: while his mouth is full, the phonemes (lip sync, the scene's breathing) eased off his face - they move his lips
		// under DeepFit's fitting (the lower lip went into the shaft on a breath)
		f.held = std::clamp(f.held + (g_clock - f.holdAt < 0.25 ? 0.15f : -0.05f), 0.0f, 1.0f);
		// 1.2.16z: what else moves his mouth while it is full (debug log, at most once a second): the phonemes (lip sync, a
		// breath in an expression) and the expression itself - to find the "breath" that put his lower lip into the shaft
		if (Config::get().debugLog && g_clock - f.holdAt < 0.25 && g_clock - f.toldAt > 1.0) {
			std::string seen;
			if (fg->phenomeKeyFrame.values)
				for (std::uint32_t i = 0; i < fg->phenomeKeyFrame.count; ++i)
					if (static_cast<int>(i) != f.ph && fg->phenomeKeyFrame.values[i] > 0.1f)
						seen += std::format(" phoneme {} = {:.2f};", i, fg->phenomeKeyFrame.values[i]);
			if (fg->expressionKeyFrame.values)
				for (std::uint32_t i = 0; i < fg->expressionKeyFrame.count; ++i)
					if (fg->expressionKeyFrame.values[i] > 0.1f)
						seen += std::format(" expression {} = {:.2f};", i, fg->expressionKeyFrame.values[i]);
			if (!seen.empty()) {
				logs::info("DeepFit: {:08X}'s face while his mouth is full -{} (phonemes {})", a->GetFormID(), seen,
					Config::get().holdMouth ? "held off" : "left on - Hold his mouth is off");
				f.toldAt = g_clock;
			}
		}
		if (f.held > 0.0f && fg->phenomeKeyFrame.values)
			for (std::uint32_t i = 0; i < fg->phenomeKeyFrame.count; ++i)
				if (static_cast<int>(i) != f.ph)
					fg->phenomeKeyFrame.SetValue(i, fg->phenomeKeyFrame.values[i] * (1.0f - f.held));
		// 1.2.16z: and the expressions that open the mouth (fear, surprise, the shout - OStim switches his mood every few seconds,
		// and Surprise at 0.6 opened his lips off the shaft) kept to a quarter; the others (happy, sad...) left as they are
		if (f.held > 0.0f && fg->expressionKeyFrame.values)
			for (std::uint32_t i : { 1u, 4u, 9u, 12u, 16u })
				if (i < fg->expressionKeyFrame.count)
					fg->expressionKeyFrame.SetValue(i, fg->expressionKeyFrame.values[i] * (1.0f - 0.75f * f.held));
		f.on = f.wanted || f.ph >= 0 || f.teethOn || f.held > 0.0f;
		if (!f.on) {   // given back: forget him
			g_face.erase(it);
			g_faceN = static_cast<int>(g_face.size());
		}
	}

	// 0.6.9g: OStrands (the build from the Anatomica installer) draws strands hanging from a point of his face: drool from
	// the corners of his mouth while he is sucking (more the deeper it goes, a burst with a gag) and a strand left on his
	// lower lip when the shaft comes out. Placed at his lip bones as DeepFit has moved them (the real edge of the open mouth)
	using OSFaceStrandFn = bool (*)(Actor*, const float*, float, float, float, const float*);
	OSFaceStrandFn osFaceStrand()
	{
		static bool           tried = false;
		static OSFaceStrandFn fn = nullptr;
		if (!tried) {
			tried = true;
			if (auto m = dfwin::Module(L"0_OStrands.dll"))
				fn = reinterpret_cast<OSFaceStrandFn>(dfwin::Proc(m, "OStrands_FaceStrand"));
			logs::info("DeepFit: OStrands {}", fn ? "found - it draws his drool" : "(0.8.0.9e or newer, the build from the DeepFit or Anatomica installer) not found - no drool");
		}
		return fn;
	}
	NiPoint3 lipAt(const Receiver& r, std::initializer_list<int> tryIdx)
	{
		for (int i : tryIdx)
			if (i >= 0 && i < kMaxSpecs && r.bones[i].valid && r.bones[i].node)
				return r.bones[i].node->world.translate;
		return r.mouthC;
	}
	// 0.6.9h: OStrands' particles (they run down the skin and drip) - for a spill out of his mouth
	using OSEmitFn = bool (*)(Actor*, std::uint32_t, const float*, const float*, int, const float*);
	OSEmitFn osEmit()
	{
		static bool     tried = false;
		static OSEmitFn fn = nullptr;
		if (!tried) {
			tried = true;
			if (auto m = dfwin::Module(L"0_OStrands.dll"))
				fn = reinterpret_cast<OSEmitFn>(dfwin::Proc(m, "OStrands_Emit"));
		}
		return fn;
	}
	// the giver's cum colour as Anatomica has it (its export for OStrands), else OStrands' own off-white
	void cumColourOf(FormID giver, float rgb[3])
	{
		using Fn = bool (*)(Actor*, float*);
		static bool tried = false;
		static Fn   fn = nullptr;
		if (!tried) {
			tried = true;
			if (auto m = dfwin::Module(L"AnatomicaMenu.dll"))
				fn = reinterpret_cast<Fn>(dfwin::Proc(m, "Anatomica_CumColour"));
		}
		rgb[0] = 0.925f;
		rgb[1] = 0.914f;
		rgb[2] = 0.871f;
		auto* a = giver ? TESForm::LookupByID<Actor>(giver) : nullptr;
		float c[3];
		if (fn && a && fn(a, c))
			for (int k = 0; k < 3; ++k)
				rgb[k] = std::isfinite(c[k]) ? std::clamp(c[k], 0.0f, 1.0f) : rgb[k];
	}
	// 0.6.9i: how practised he is (Anatomica's oral experience; 0.6 without it)
	float oralExpK(Actor* a)
	{
		using Fn = float (*)(Actor*);
		static bool tried = false;
		static Fn   fn = nullptr;
		if (!tried) {
			tried = true;
			if (auto m = dfwin::Module(L"AnatomicaMenu.dll"))
				fn = reinterpret_cast<Fn>(dfwin::Proc(m, "Anatomica_OralExpK"));
		}
		const float k = (fn && a) ? fn(a) : 0.6f;
		return std::isfinite(k) ? std::clamp(k, 0.1f, 1.0f) : 0.6f;
	}
	// 0.6.9i: a beast gives more - a werewolf / werebear / Vampire Lord 2.5 times a man's load, other creatures twice
	float giverLoadUncached(FormID giver);
	float giverLoad(FormID giver)   // 0.6.9l: remembered for each partner and race
	{
		static std::unordered_map<FormID, std::pair<float, const TESRace*>> cache;
		auto*          a = giver ? TESForm::LookupByID<Actor>(giver) : nullptr;
		const TESRace* race = a ? a->GetRace() : nullptr;
		if (!race)
			return 1.0f;
		if (auto it = cache.find(giver); it != cache.end() && it->second.second == race)
			return it->second.first;
		const float k = giverLoadUncached(giver);
		cache[giver] = { k, race };
		return k;
	}
	float giverLoadUncached(FormID giver)
	{
		auto* a = giver ? TESForm::LookupByID<Actor>(giver) : nullptr;
		auto* race = a ? a->GetRace() : nullptr;
		if (!race)
			return 1.0f;
		std::string ed = race->GetFormEditorID() ? race->GetFormEditorID() : "";
		for (auto& c : ed)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (ed.find("werewolf") != std::string::npos || ed.find("werebear") != std::string::npos || ed.find("vampirelord") != std::string::npos)
			return 2.5f;
		if (const auto ci = critOf(giver); ci.kind != Crit::None && Config::get().critLoads) {   // 0.6.9k: by kind (More Nasty Critters)
			switch (ci.kind) {
			case Crit::Horse: return 4.0f;
			case Crit::Dragon: return 3.5f;
			case Crit::Big: return 3.0f;
			case Crit::Bug: return 2.5f;
			case Crit::Sabre: return 2.0f;
			case Crit::Canine: return 1.5f;
			case Crit::Undead: return 1.5f;
			case Crit::Small: return 0.8f;
			default: return 2.0f;
			}
		}
		if (race->HasKeywordString("ActorTypeCreature") || race->HasKeywordString("ActorTypeAnimal"))
			return 2.0f;
		return 1.0f;
	}
	bool partnerRadius(FormID giver, float& out)   // 0.6.9k: his shaft's thickness as DeepFit read it (false: not read)
	{
		auto it = g_partners.find(giver);
		if (it == g_partners.end() || it->second.shapes.empty())
			return false;
		out = it->second.radius;
		return true;
	}
	// a finish starts (from the event handler: on the game thread; the frame work does the rest)
	void startFinish(Receiver& r, float loads)
	{
		const auto& cfg = Config::get();
		if (!cfg.finishOn)
			return;
		if (g_clock - r.finishAt < 3.0) {   // the same finish told twice (OStim and Anatomica): only the amount
			r.finishLoads = std::max(r.finishLoads, std::clamp(loads, 0.2f, 8.0f));
			return;
		}
		auto uni = [](float a, float b) { return std::uniform_real_distribution<float>(a, b)(g_rng); };
		auto act = r.actor.get();
		const float before = r.fullness;
		r.finishAt = g_clock;
		r.finishLoads = std::clamp(loads * (cfg.finishBySize ? giverLoad(r.giver) : 1.0f), 0.2f, 8.0f);
		r.fullness += r.finishLoads;
		r.expK = cfg.finishPractice ? oralExpK(act.get()) : 0.6f;
		r.finishDeep = r.full && r.depthK > 0.6f;
		r.finishStrands = true;
		r.spillAt = r.dribbleAt = -1e9;
		r.outDuringFinish = -1e9;
		r.showGulped = r.choked = false;
		r.toldSpit = r.toldShow = r.toldSwallow = r.toldNose = false;   // 0.6.9k
		cumColourOf(r.giver, r.cumRgb);
		// in pulses: 3 to 6, a bigger load more of them
		r.pulsesLeft = std::clamp(3 + static_cast<int>(uni(0.0f, 2.0f) + r.finishLoads), 3, 6);
		r.pulseK = r.finishLoads / static_cast<float>(r.pulsesLeft);
		r.pulseNextAt = g_clock;
		r.gulpScale = std::clamp(0.8f + 0.35f * r.finishLoads, 1.0f, 2.5f);
		// how it goes: spat out (not deep), shown first, or choked on (deep and too much: more so new to it or already full)
		r.spit = !r.finishDeep && uni(0.0f, 1.0f) < cfg.finishSpitChance;
		r.show = !r.spit && !r.finishDeep && uni(0.0f, 1.0f) < cfg.finishShowChance;
		const float chokeK = cfg.finishChoke * r.expK * (0.4f + 0.3f * r.finishLoads + 0.35f * before) * sizeChance(r.giver);   // 0.6.9k: by size
		r.choke = r.finishDeep && uni(0.0f, 1.0f) < chokeK;
		r.chokeAt = r.choke ? g_clock + uni(0.6f, 1.2f) : -1e9;
		// 0.6.9k: More Nasty Critters - a knot ties his jaw open, a flare seals his lips, his belly, the cum's thickness
		{
			const auto ci = critOf(r.giver);
			r.cumThick = 1.0f;
			if (ci.kind != Crit::None) {
				r.critFull += r.finishLoads;
				if (cfg.critThick)
					r.cumThick = ci.kind == Crit::Bug ? 1.6f : (ci.kind == Crit::Horse || ci.kind == Crit::Big || ci.kind == Crit::Dragon) ? 1.4f :
					             ci.kind == Crit::Small ? 0.7f : ci.kind == Crit::Canine ? 0.8f : 1.0f;
			}
			const bool knotted = mncOn() && (ci.kind == Crit::Canine || (g_clock - r.shapeAt < 5.0 && r.shape == 4));
			const bool flared = mncOn() && (ci.kind == Crit::Horse || (g_clock - r.shapeAt < 5.0 && r.shape == 3));
			if (cfg.critKnotTie && knotted && r.full && r.depthK > 0.5f) {
				r.tieUntil = g_clock + cfg.critTieSecs;
				r.tied = true;
				if (act)
					playSound("knot", act.get(), cfg.soundGag);   // 0.6.9l: Sound\Fx\DeepFit\knot (the optional sound pack)
				if (act)
					snSend("DeepFitSN_Tied", act.get(), std::format("{}'s knot swells behind {}'s lips, tying his jaw open round it.", giverName(r.giver), nameOf(act.get())), cfg.critTieSecs);
			}
			if (cfg.critFlareSeal && flared && r.full) {
				r.flareUntil = g_clock + 4.0;
				r.spit = false;
				r.show = false;
			}
		}
		r.gulpsLeft = 0;
		if (cfg.finishGulps && !r.spit && !g_anatomica) {   // with Anatomica its own gulps come (DeepFit_Gulp)
			r.gulpsLeft = std::clamp(static_cast<int>(std::lround(r.finishLoads * (r.finishDeep ? 3.0f : 1.5f))), 1, 6);
			r.gulpNextAt = g_clock + (r.finishDeep ? 0.5 : (r.show ? 6.0 : 1.8));
		}
		if (act) {   // 0.6.9k: told (SkyrimNet)
			const std::string who = nameOf(act.get());
			std::string fin = r.finishDeep ? std::format("{} takes {}'s load straight down his throat", who, giverName(r.giver))
			                               : std::format("{} gets a mouthful of {}'s load", who, giverName(r.giver));
			if (g_clock < r.flareUntil)   // 0.6.9k
				fin += " - the flare seals his lips, so he has to swallow it all";
			else if (r.finishLoads >= 3.0f)
				fin += " - far more than a man's";
			snSend("DeepFitSN_Finish", act.get(), fin + ".", r.finishLoads);
			if (r.fullness >= 3.0f && g_clock - r.lastFullAt > 60.0) {
				r.lastFullAt = g_clock;
				snSend("DeepFitSN_Full", act.get(), std::format("{} has swallowed so much his belly feels full of it.", who), r.fullness);
			}
		}
		if (cfg.debugLog)
			logs::info("DeepFit: a finish in his mouth ({:.1f} loads in {} pulses, {}{}{}{}; full {:.1f}, practice {:.2f})", r.finishLoads, r.pulsesLeft,
				r.finishDeep ? "deep - down his throat" : "in his mouth", r.spit ? ", spat out" : "", r.show ? ", shown first" : "", r.choke ? ", he chokes" : "",
				r.fullness, r.expK);
	}
	// 0.6.9k: More Nasty Critters - his belly swells with many big loads (RaceMenu's NiOverride body morph), and goes down again
	void bellyFor(Receiver& r, Actor* act, float delta)
	{
		const auto& cfg = Config::get();
		r.critFull = std::max(0.0f, r.critFull - delta / 180.0f);
		if (!act || !mncOn() || (!cfg.critBelly && r.bellySent <= 0.0f) || g_clock - r.bellyAt < 1.0)
			return;
		const float want = cfg.critBelly ? std::clamp((r.critFull - 2.0f) / 6.0f, 0.0f, 1.0f) * cfg.critBellyMax : 0.0f;
		if (std::fabs(want - r.bellySent) < 0.02f && !(want == 0.0f && r.bellySent > 0.0f))
			return;
		r.bellyAt = g_clock;
		r.bellySent = want;
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm || cfg.critBellyMorph.empty())
			return;
		BSTSmartPointer<BSScript::IStackCallbackFunctor> none;
		if (scriptFunc("NiOverride", "SetBodyMorph", 4) == 1)   // (1.1.1)
			vm->DispatchStaticCall("NiOverride", "SetBodyMorph",
			MakeFunctionArguments(static_cast<TESObjectREFR*>(act), BSFixedString(cfg.critBellyMorph.c_str()), BSFixedString("DeepFit"), static_cast<float>(want)), none);
		if (scriptFunc("NiOverride", "UpdateModelWeight", 1) == 1)
			vm->DispatchStaticCall("NiOverride", "UpdateModelWeight", MakeFunctionArguments(static_cast<TESObjectREFR*>(act)), none);
	}
	// 1.2.16e: the chest bulge sent as Anatomica's body sliders (RaceMenu's NiOverride body morphs, key "DeepFit"; 1 = 3 units),
	// eased, a few times a second (each send rebuilds his body), and let go when the shaft is out
	void chestFor(Receiver& r, Actor* act, float delta)
	{
		const auto& cfg = Config::get();
		const bool  live = g_clock - r.chestWantAt < 0.3;
		bool        any = false;
		if (cfg.debugLog && live && g_clock - r.chestLogAt > 1.0) {
			r.chestLogAt = g_clock;
			logs::info("DeepFit: chest - tip {:.1f} deep (neck seam at {:.1f}) | {:.2f}/{:.2f}/{:.2f}/{:.2f}/{:.2f}/{:.2f}/{:.2f}/{:.2f} units", r.chestTip,
				cfg.throatFrom + kBands * cfg.throatBand, r.chestCur[0], r.chestCur[1], r.chestCur[2], r.chestCur[3], r.chestCur[4], r.chestCur[5], r.chestCur[6], r.chestCur[7]);
		}
		// 1.2.16z: the chest bulge is off by default now - one saved on his body by an earlier version (the morphs are kept with
		// the save) is cleared once, the first time he is fitted
		if (!r.chestCleared && act && g_anatomica && (!kChestBulgeOn || cfg.chestBulge <= 0.0f)) {
			r.chestCleared = true;
			for (float& c : r.chestSent) c = 1.0f;   // (sent as 0 below, once)
			any = true;
		}
		for (int k = 0; k < 8; ++k) {
			const float want = live ? r.chestWant[k] : 0.0f;
			r.chestCur[k] += (want - r.chestCur[k]) * std::clamp(delta * (k == 0 ? 14.0f : 6.0f), 0.0f, 1.0f);   // (the top section keeps up with the head's last band)
			any = any || r.chestCur[k] > 0.01f || r.chestSent[k] > 0.0f;
		}
		if (!act || !any || !g_anatomica || g_clock - r.chestAt < 0.1)
			return;
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm || scriptFunc("NiOverride", "SetBodyMorph", 4) != 1)
			return;
		BSTSmartPointer<BSScript::IStackCallbackFunctor> none;
		bool sent = false;
		for (int k = 0; k < 8; ++k) {
			float v = r.chestCur[k] / 3.0f;
			if (v < 0.005f) v = 0.0f;
			if (std::fabs(v - r.chestSent[k]) < 0.03f && !(v == 0.0f && r.chestSent[k] > 0.0f))
				continue;
			r.chestSent[k] = v;
			const std::string name = std::format("Anatomica Oral Bulge {}", k + 1);
			vm->DispatchStaticCall("NiOverride", "SetBodyMorph",
				MakeFunctionArguments(static_cast<TESObjectREFR*>(act), BSFixedString(name.c_str()), BSFixedString("DeepFit"), static_cast<float>(v)), none);
			sent = true;
		}
		if (!sent)
			return;
		r.chestAt = g_clock;
		if (scriptFunc("NiOverride", "UpdateModelWeight", 1) == 1)
			vm->DispatchStaticCall("NiOverride", "UpdateModelWeight", MakeFunctionArguments(static_cast<TESObjectREFR*>(act)), none);
		(void)cfg;
	}
	void finishFor(Receiver& r, Actor* act, float delta)
	{
		const auto& cfg = Config::get();
		if (delta <= 0.0f)
			return;
		r.fullness = std::max(0.0f, r.fullness - delta / 180.0f);   // a load every three minutes goes down
		const double t = g_clock - r.finishAt;
		const double tl = g_clock - r.leftAt;   // since the shaft came out
		const bool   outAfter = r.leftAt > r.finishAt;   // it came out after the finish began
		// eased: the cheeks, the jaw held open after
		{
			float want = 0.0f;
			if (t >= 0.0 && t < 30.0 && !r.finishDeep && cfg.finishPuff > 0.0f) {
				const float held = (r.show && outAfter && tl < cfg.finishShowHold) || (r.pulsesLeft > 0) ? 1.0f : 0.0f;
				want = cfg.finishPuff * std::min(1.0f, 0.4f + 0.3f * r.finishLoads) * std::max(held, std::clamp(1.0f - static_cast<float>(t - 3.0) / 3.0f, 0.0f, 1.0f));
				if (r.spit && outAfter)
					want *= std::clamp(1.0f - static_cast<float>(tl) / 1.5f, 0.0f, 1.0f);
			}
			want = std::max(want, r.puffWant);   // (1.2.16: tied round a knot)
			{   // 1.2.16d: OStrands says how full his mouth is - his cheeks fill with it (and go down as it spills or he swallows)
				std::lock_guard lk(g_mouthFrameLock);
				if (auto it = g_osMouthFull.find(act->GetFormID()); it != g_osMouthFull.end() && g_clock - it->second.second < 1.0)
					want = std::max(want, std::clamp(it->second.first, 0.0f, 1.2f) * std::max(cfg.finishPuff, 0.3f));
			}
			r.puffWant = 0.0f;
			r.puff += (want - r.puff) * (1.0f - std::exp(-delta * (want > r.puff ? 8.0f : 2.0f)));
			float jaw = 0.0f;
			if (t >= 0.0 && t < 40.0 && outAfter && cfg.finishOn) {
				if (r.spit && tl < 2.2)
					jaw = 45.0f;   // open, it pours out
				else if (r.show && tl < cfg.finishShowHold)
					jaw = 40.0f;   // shown on his tongue
				else if (r.show && tl > cfg.finishShowHold + 0.8 && tl < cfg.finishShowHold + 2.0)
					jaw = 35.0f;   // swallowed - and open again, empty
				else if (cfg.finishParted && t < 25.0)
					jaw = 7.0f;    // his lips stay parted a while
			}
			r.jawExtra += (jaw - r.jawExtra) * (1.0f - std::exp(-delta * 4.0f));
			r.gulpScale = (t >= 0.0 && t < 40.0) ? r.gulpScale : 1.0f;
		}
		if (t < 0.0 || t > 40.0 || !act)
			return;
		// shown: he swallows when the show is over
		if (r.show && outAfter && !r.toldShow && tl > 0.3) {   // 0.6.9k
			r.toldShow = true;
			snSend("DeepFitSN_Show", act, std::format("{} opens his mouth to show the load on his tongue before swallowing.", nameOf(act)), r.finishLoads);
		}
		if (r.show && outAfter && !r.showGulped && tl > cfg.finishShowHold) {
			r.showGulped = true;
			r.gulpAt = g_clock;
		}
		if (!r.spit && !r.toldSwallow && r.gulpAt > r.finishAt + 0.2) {   // 0.6.9k: the first swallow after it
			r.toldSwallow = true;
			snSend("DeepFitSN_Swallow", act, std::format("{} swallows it down.", nameOf(act)), r.finishLoads);
		}
		if (r.spit && outAfter && !r.toldSpit && tl > 0.3) {
			r.toldSpit = true;
			snSend("DeepFitSN_Spit", act, std::format("{} spits the load back out over his lip.", nameOf(act)), r.finishLoads);
		}
		// the gulps (DeepFit's swallow down his throat)
		if (r.gulpsLeft > 0 && g_clock >= r.gulpNextAt && !(r.show && outAfter && tl < cfg.finishShowHold)) {
			r.gulpAt = g_clock;
			--r.gulpsLeft;
			r.gulpNextAt = g_clock + 0.9 + std::uniform_real_distribution<float>(0.0f, 0.4f)(g_rng);
		}
		// 0.6.9i: OStrands alone draws the cum (its own amounts) unless DeepFit's own is asked for - the face still shows it
		auto* strand = cfg.ownFluids ? osFaceStrand() : nullptr;
		auto* emit = cfg.ownFluids ? osEmit() : nullptr;
		auto  uni = [](float a, float b) { return std::uniform_real_distribution<float>(a, b)(g_rng); };
		const float* rgb = r.cumRgb;
		// how much comes back out: deep less, practised less, already full more
		const float spill = cfg.finishSpill * (r.finishDeep ? 0.25f : 1.0f) * (0.4f + 0.6f * r.expK) * (1.0f + 0.4f * std::clamp(r.fullness - r.finishLoads, 0.0f, 3.0f));
		auto put = [&](const NiPoint3& p, const NiPoint3& v, int n) {
			if (!emit || n <= 0)
				return;
			const float pp[3] = { p.x, p.y, p.z }, vv[3] = { v.x, v.y, v.z };
			emit(act, 0, pp, vv, std::min(static_cast<int>(std::lround(n * r.cumThick)), 40), rgb);   // 0.6.9k: by kind
		};
		auto hang = [&](const NiPoint3& p, float scale, float life, float length) {
			if (!strand)
				return;
			const float pp[3] = { p.x, p.y, p.z };
			strand(act, pp, scale * r.cumThick, life * std::sqrt(r.cumThick), length * (2.0f - r.cumThick * 0.7f), rgb);   // thick: shorter, slower
		};
		const NiPoint3 lowLip = lipAt(r, { kBottomCenter });
		const NiPoint3 chin = lowLip - r.fz * 1.6f + r.fy * 0.5f;
		// the pulses
		if (r.pulsesLeft > 0 && g_clock >= r.pulseNextAt) {
			--r.pulsesLeft;
			r.pulseNextAt = g_clock + uni(0.5f, 0.8f);
			if (r.full) {
				// in his mouth: a little wells out of a corner with each pulse
				const float k = spill * r.pulseK;
				if (k > 0.02f) {
					const bool     left = uni(0.0f, 1.0f) < 0.5f;
					const NiPoint3 c = lipAt(r, { left ? 6 : 7, left ? 16 : 17, kBottomCenter }) + r.fy * 0.2f;
					put(c, r.fy * uni(3.0f, 8.0f) + r.fx * (left ? -1.0f : 1.0f) * uni(1.0f, 4.0f) - r.fz * uni(2.0f, 6.0f), static_cast<int>(std::lround(8.0f * k)) + 1);
					if (uni(0.0f, 1.0f) < 0.6f)
						hang(c, uni(0.45f, 0.75f), uni(20.0f, 40.0f), cfg.droolLength * uni(0.8f, 1.5f));
				}
			} else if (cfg.finishFacePulse && r.tipOk) {
				// out of his mouth before it was done: the pulse lands on his lips, chin and tongue
				if (r.outDuringFinish < 0.0)
					r.outDuringFinish = g_clock;
				const NiPoint3 aim = lowLip + r.fz * uni(-1.2f, 0.6f) + r.fx * uni(-0.8f, 0.8f) - r.fy * 0.3f;
				NiPoint3       dir = aim - r.tipPos;
				const float    l = len(dir);
				if (l > 0.05f)
					put(r.tipPos, dir * (uni(2.5f, 3.5f) / l) * 10.0f + r.fz * 1.5f, static_cast<int>(std::lround(14.0f * r.pulseK)) + 3);
			}
		}
		// he chokes: a gag and a cough, some sprays out of his mouth, and with a big one out of his nose
		if (r.choke && !r.choked && g_clock >= r.chokeAt) {
			r.choked = true;
			r.gagAt = g_clock;
			r.gagToldAt = g_clock;   // 0.6.9k: told as a choke, not a gag
			snSend("DeepFitSN_Choke", act, std::format("{} chokes on {}'s load, coughing{}.", nameOf(act), giverName(r.giver),
			                                         cfg.finishNose && r.finishLoads >= 1.0f ? " - some of it comes out of his nose" : ""), r.finishLoads);
			r.gagK = 1.5f;
			r.coughAt = g_clock + 0.15;
			const NiPoint3 m = (lipAt(r, { kUpperCenter }) + lowLip) * 0.5f + r.fy * 0.3f;
			for (int i = 0; i < 3; ++i)
				put(m, r.fy * uni(25.0f, 45.0f) + r.fx * uni(-8.0f, 8.0f) + r.fz * uni(-4.0f, 6.0f), static_cast<int>(std::lround(6.0f * r.finishLoads)) + 2);
			if (cfg.finishNose && r.finishLoads >= 1.0f) {
				const NiPoint3 nose = lipAt(r, { 8, kUpperCenter }) + r.fz * 0.6f + r.fy * 0.4f;
				for (int sd = -1; sd <= 1; sd += 2) {
					put(nose + r.fx * (0.35f * static_cast<float>(sd)), r.fy * uni(6.0f, 12.0f) - r.fz * 3.0f, static_cast<int>(std::lround(3.0f * r.finishLoads)) + 1);
					hang(nose + r.fx * (0.35f * static_cast<float>(sd)), uni(0.35f, 0.55f), uni(20.0f, 40.0f), cfg.droolLength * uni(0.6f, 1.0f));
				}
			}
		}
		// a very big load, deep: some comes out of his nose even without choking
		if (cfg.finishNose && r.finishDeep && !r.choke && r.finishLoads >= 2.5f && t > 1.5 && t < 1.5 + delta * 1.5) {
			const NiPoint3 nose = lipAt(r, { 8, kUpperCenter }) + r.fz * 0.6f + r.fy * 0.4f;
			for (int sd = -1; sd <= 1; sd += 2)
				hang(nose + r.fx * (0.35f * static_cast<float>(sd)), uni(0.3f, 0.5f), uni(20.0f, 35.0f), cfg.droolLength * uni(0.5f, 0.9f));
		}
		// spat out: it pours over his lower lip in one stream
		if (r.spit && outAfter && tl > 0.3 && tl < 1.8 && g_clock - r.spillAt > 0.08) {
			r.spillAt = g_clock;
			if (!r.ropeId)
				r.ropeId = 0x5D000000u + (static_cast<std::uint32_t>(g_clock * 10.0) & 0xFFFFFu);
			const float pp[3] = { lowLip.x + r.fy.x * 0.3f, lowLip.y + r.fy.y * 0.3f, lowLip.z + r.fy.z * 0.3f };
			const NiPoint3 v = r.fy * uni(4.0f, 7.0f) - r.fz * uni(2.0f, 4.0f);
			const float    vv[3] = { v.x, v.y, v.z };
			if (emit)
				emit(act, r.ropeId, pp, vv, std::clamp(static_cast<int>(std::lround(3.0f * r.finishLoads)), 2, 12), rgb);
		}
		if (!(r.spit && outAfter && tl < 1.8))
			r.ropeId = 0;
		// after: a dribble from his lower lip now and then (it runs down his chin onto his chest), for a while
		if (spill > 0.0f && !r.full && !r.spit && t < 6.0 + 10.0 * std::min(spill * r.finishLoads, 2.0f) && g_clock - r.dribbleAt > 2.5 / std::max(spill * r.finishLoads, 0.3f) &&
			!(r.show && outAfter && tl < cfg.finishShowHold)) {
			r.dribbleAt = g_clock;
			const NiPoint3 p = lowLip + r.fy * 0.25f - r.fz * 0.1f + r.fx * uni(-0.5f, 0.5f);
			hang(p, uni(0.4f, 0.7f), uni(15.0f, 30.0f), cfg.droolLength * uni(0.8f, 1.4f));
			if (cfg.finishChest)
				put(chin + r.fx * uni(-0.4f, 0.4f), r.fy * 1.0f - r.fz * 2.0f, 3);   // runs down his chin and neck onto his chest
		}
		// strings inside his mouth: once the shaft is out and his mouth is open, from the inside of his upper lip / palate
		// down towards his tongue (as long as his mouth stays open)
		if (strand && cfg.finishStrands && r.finishStrands && !r.full && !r.spit && t < 15.0 && r.bones[kUpperCenter].valid && r.bones[kBottomCenter].valid &&
			r.bones[kUpperCenter].node && r.bones[kBottomCenter].node) {
			const NiPoint3 up = r.bones[kUpperCenter].node->world.translate, lo = r.bones[kBottomCenter].node->world.translate;
			const float    gap = len(up - lo);
			if (gap > 0.8f) {   // open enough to see in
				r.finishStrands = false;
				const int n = std::clamp(static_cast<int>(std::lround(2.0f + 2.0f * std::min(r.finishLoads, 2.0f))), 2, 6);
				const float life = r.show ? cfg.finishShowHold + 1.0f : cfg.finishStrandLife;
				for (int i = 0; i < n; ++i) {
					const float    x = (static_cast<float>(i) + 0.5f) / static_cast<float>(n) * 2.0f - 1.0f;   // across his mouth
					const NiPoint3 p = up - r.fy * uni(0.4f, 1.2f) - r.fz * 0.15f + r.fx * (x * gap * 0.35f);
					hang(p, uni(0.2f, 0.4f), life * uni(0.8f, 1.2f), gap * uni(0.8f, 1.05f));
				}
			}
		}
	}
	void droolFor(Receiver& r, Actor* act, float delta)
	{
		const auto& cfg = Config::get();
		if (!act || !cfg.ownFluids || (!cfg.drool && !cfg.pullStrand) || delta <= 0.0f)   // 0.6.9i: OStrands alone unless asked
			return;
		auto* fn = osFaceStrand();
		if (!fn)
			return;
		float saliva[3] = { 0.86f, 0.89f, 0.93f };
		if (act->IsPlayerRef()) {   // 0.6.9h: his teeth's look tints it (venom: green-yellow, bloodstained: pink)
			if (cfg.teethLook == 16) { saliva[0] = 0.78f; saliva[1] = 0.9f; saliva[2] = 0.55f; }
			else if (cfg.teethLook == 10) { saliva[0] = 0.93f; saliva[1] = 0.72f; saliva[2] = 0.72f; }
		}
		const float mega = DeepFit::MegaMouthNow() ? 1.5f : 1.0f;   // 0.6.9h: stretched wide, messier
		auto uni = [](float a, float b) { return std::uniform_real_distribution<float>(a, b)(g_rng); };
		// a little out from the lip, so it hangs on the skin and not inside the mouth
		auto out = [&](NiPoint3 p) { return p + r.fy * 0.25f - r.fz * 0.1f; };
		if (cfg.drool && r.full) {
			r.droolT += delta * cfg.droolAmount * mega * (0.04f + 0.22f * r.depthK);   // strands a second
			if (r.gagAt > r.droolGagAt && g_clock - r.gagAt < 0.5) {   // a gag: a burst
				r.droolGagAt = r.gagAt;
				r.droolT += 1.0f + cfg.droolAmount;
			}
			while (r.droolT >= 1.0f) {
				r.droolT -= 1.0f;
				if (g_clock - r.droolAt < 0.6)
					continue;
				r.droolAt = g_clock;
				const float  pick = uni(0.0f, 1.0f);
				// the corners mostly (where it runs out round the shaft), now and then the middle of his lower lip
				const NiPoint3 p = pick < 0.42f ? lipAt(r, { 6, 16, 4, kBottomCenter }) : pick < 0.84f ? lipAt(r, { 7, 17, 5, kBottomCenter }) : lipAt(r, { kBottomCenter });
				const float  q[3] = { out(p).x, out(p).y, out(p).z };
				fn(act, q, uni(0.3f, 0.55f), uni(18.0f, 35.0f), cfg.droolLength * mega * uni(0.5f, 1.2f) * (0.7f + 0.6f * r.depthK), saliva);
			}
		} else
			r.droolT = 0.0f;
		// the shaft has just come out: a strand on his lower lip (and one at a corner after a deep one)
		if (cfg.pullStrand && r.leftAt > r.strandAt && g_clock - r.leftAt < 0.4) {
			r.strandAt = r.leftAt;
			const NiPoint3 p = out(lipAt(r, { kBottomCenter }));
			const float    q[3] = { p.x, p.y, p.z };
			const bool   cum = g_clock - r.finishAt < 20.0;   // 0.6.9h: after a finish the strand is his cum
			const float* col = cum ? r.cumRgb : saliva;
			fn(act, q, cum ? 0.8f : 0.6f, 30.0f, cfg.droolLength * (cum ? 1.8f : 1.4f), col);
			// 0.6.9i: a string from his lip to the tip as it comes away - a rope of drops (one stream) that sags and breaks
			if (auto* em = osEmit(); em && cfg.finishRope && r.tipOk && len(r.tipPos - p) > 0.3f && len(r.tipPos - p) < 12.0f) {
				static std::uint32_t next = 0;
				const std::uint32_t  id = 0x5E000000u + (++next & 0xFFFFFu);
				const int            n = 7;
				const float          zero[3] = { 0.0f, 0.0f, 0.0f };
				for (int i = 0; i <= n; ++i) {
					const NiPoint3 at = p + (r.tipPos - p) * (static_cast<float>(i) / static_cast<float>(n));
					const float    pp[3] = { at.x, at.y, at.z };
					em(act, id, pp, zero, 2, col);
				}
			}
			if (r.leftJaw > 40.0f) {
				const NiPoint3 c = out(lipAt(r, { uni(0.0f, 1.0f) < 0.5f ? 6 : 7, 16, kBottomCenter }));
				const float    q2[3] = { c.x, c.y, c.z };
				fn(act, q2, 0.45f, 25.0f, cfg.droolLength, col);
			}
		}
	}

	// 0.2.0: hand the mouth morphs to MFEE (its Papyrus function, on the game thread we run on) and the teeth modifier
	// to the face; only when a value has really changed, at most 20 times a second
	std::string       lowerPath(std::string s);                      // (below)
	std::vector<char> readGameFile(const std::string& relToMeshes);   // (below)

	// 1.2.12: how far a .tri's morph moves its furthest vertex (0: not there / not readable)
	float triMorphReach(const std::string& rel, const char* morph)
	{
		const std::vector<char> b = readGameFile(lowerPath(rel));
		if (b.size() < 64 || std::memcmp(b.data(), "FRTRI003", 8) != 0)
			return 0.0f;
		auto i32 = [&](std::size_t o) { std::int32_t v = 0; std::memcpy(&v, b.data() + o, 4); return v; };
		const std::int32_t nv = i32(8), nt = i32(12), nuv = i32(28), fl = i32(32), nm = i32(36), nmv = i32(44);
		if (nv <= 0 || nv > 200000 || nt < 0 || nm < 0 || nm > 4000 || nmv < 0)
			return 0.0f;
		std::size_t o = 64 + static_cast<std::size_t>(nv) * 12 + static_cast<std::size_t>(nmv) * 12 + static_cast<std::size_t>(nt) * 12;
		if (fl & 1)
			o += static_cast<std::size_t>(std::max(nuv, 0)) * 8 + static_cast<std::size_t>(nt) * 12;
		for (std::int32_t m = 0; m < nm; ++m) {
			if (o + 4 > b.size())
				break;
			const std::int32_t l = i32(o);
			if (l <= 0 || l > 512 || o + 4 + l + 4 + static_cast<std::size_t>(nv) * 6 > b.size())
				break;
			std::string name(b.data() + o + 4, b.data() + o + 4 + l);
			while (!name.empty() && name.back() == '\0')
				name.pop_back();
			o += 4 + l;
			float k = 0.0f;
			std::memcpy(&k, b.data() + o, 4);
			o += 4;
			if (name == morph) {
				float mx = 0.0f;
				for (std::int32_t j = 0; j < nv; ++j) {
					std::int16_t q[3];
					std::memcpy(q, b.data() + o + static_cast<std::size_t>(j) * 6, 6);
					mx = std::max(mx, std::sqrt(static_cast<float>(q[0]) * q[0] + static_cast<float>(q[1]) * q[1] + static_cast<float>(q[2]) * q[2]) * std::fabs(k));
				}
				return mx;
			}
			o += static_cast<std::size_t>(nv) * 6;
		}
		return 0.0f;
	}

	// 1.2.12: does his mouth open its teeth with the teeth-open modifier (12, SquintLeft)? DeepFit's mouths and the game's
	// do; a head's own mouth may not (COR's has no SquintLeft at all) - held there it only squinted his left eye and brow
	// for the whole scene. 1 yes (or not known - as before), 0 no
	int mouthOpensTeeth(Actor* act)
	{
		auto* base = act ? act->GetActorBase() : nullptr;
		auto* hp = base ? base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kMisc) : nullptr;
		if (!hp)
			return 1;
		bool any = false;
		auto look = [&](BGSHeadPart* p) {
			if (!p)
				return false;
			const char* t = p->morphs[RE::BGSHeadPart::MorphIndex::kDefaultMorph].GetModel();
			if (!t || !*t || lowerPath(t).find("mouth") == std::string::npos)
				return false;   // (only his mouth's own .tri counts - not a scar or other Misc part)
			any = true;
			return triMorphReach(t, "SquintLeft") > 0.05f;
		};
		if (look(hp))
			return 1;
		for (auto* x : hp->extraParts)
			if (look(x))
				return 1;
		return any ? 0 : 1;
	}

	// 1.2.16z: the lip ring's shapes - 30 times a second at most (MFEE blends between them), and only those that changed
	void ringSend(Receiver& r, Actor* act, BSScript::Internal::VirtualMachine* vm, std::int32_t lerp)
	{
		if (!act || !vm || r.ringKey.empty() || g_clock - r.ringSendAt < 1.0 / 30.0)
			return;
		r.ringSendAt = g_clock;
		auto rit = g_ringInfo.find(r.ringKey);
		if (rit == g_ringInfo.end() || !rit->second.ok || r.ringVal.size() != rit->second.names.size())
			return;
		for (std::size_t i = 0; i < r.ringVal.size(); ++i) {
			const int v = std::clamp(static_cast<int>(std::lround(r.ringVal[i])), 0, 100);
			if (r.ringSent[i] >= 0 && std::abs(v - r.ringSent[i]) < 2 && !(v == 0 && r.ringSent[i] != 0))
				continue;
			if (r.ringSent[i] < 0 && v == 0) { r.ringSent[i] = 0; continue; }
			r.ringSent[i] = v;
			mfeeSet(vm, act, rit->second.names[i].c_str(), v, lerp);
		}
	}
	// 1.2.17 stage 1 of DeepFit without MFEE: a rigged face's mouth shapes (DeepFit's own and the rig's), put on by DeepFit itself
	// in the face's own update - after the game and MFEE have drawn the face, before the shaft wrap - so nothing overwrites them
	// before the face is drawn (the uneven opening on COR's High Poly COTR head: MFEE wrote the face after the wrap on some
	// frames), and with no blend lag. What the face was drawn with underneath (other mods' expressions) is kept: the shapes
	// go on top of it, and come off the same way
	struct OwnLayer { NiPointer<BSGeometry> geo; std::vector<NiPoint3> base, pre, fin; bool have = false; };
	struct OwnFace
	{
		NiPointer<BSGeometry>                                      face;   // (1.2.17d: held - a raw pointer was read after his face was freed: a crash on switching heads)
		std::vector<OwnLayer>                                      layers;   // the face and each copy drawn over it (overlays, PPA's fluid)
		std::vector<std::uint32_t>                                 verts;    // the vertices any shape moves
		std::vector<std::vector<std::pair<std::uint32_t, NiPoint3>>> shapes; // per shape: (place in verts, its move at 1)
		std::vector<float>                                         w;        // each shape's value now (0-100)
		std::vector<int>                                           ofMorph;  // kMorphNames index -> shape
		std::size_t                                                nMorph = 0;   // then the rig's, 6 per bone
		std::uint32_t                                              nv = 0;
		double                                                     at = 0.0;
		// 1.2.17c: the face's base shape (FaceGen's "FOD" - what the game rebuilds the face from, with every expression on it):
		// the shapes go into it too, so a rebuild of the face after DeepFit's pass (which wiped them every frame on COR's head)
		// carries them
		NiPointer<BSFaceGenBaseMorphExtraData>                     fod;
		std::vector<NiPoint3>                                      fodOrig, fodAcc;   // (per vertex in verts)
		long                                                       nPass = 0, nRebuilt = 0;   // (the log)
		double                                                     logAt = 0.0;
	};
	std::mutex                            g_ownLock;
	std::unordered_map<FormID, OwnFace>   g_own;
	std::atomic<int>                      g_ownCount{ 0 };
	double ownNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	// (g_ownLock held) his face's shapes, read once per face from what DeepFit already read of its .tri files
	OwnFace* ownFor(Receiver& r, Actor* act)
	{
		auto* g = r.beardHead.geo.get();
		if (!g || !act)
			return nullptr;
		auto& o = g_own[act->GetFormID()];
		if (o.face.get() == g)
			return o.verts.empty() ? nullptr : &o;
		o = OwnFace{};
		o.face = NiPointer<BSGeometry>(g);
		auto* d = g->AsDynamicTriShape();
		const std::uint32_t nv = d ? d->GetDynamicTrishapeRuntimeData().dataSize / 16 : 0;
		if (!nv)
			return nullptr;
		o.nv = nv;
		std::vector<int> slot(nv, -1);
		auto add = [&](const std::vector<NiPoint3>* dv) {
			std::vector<std::pair<std::uint32_t, NiPoint3>> sh;
			if (dv && dv->size() == nv)
				for (std::uint32_t i = 0; i < nv; ++i) {
					const NiPoint3& q = (*dv)[i];
					if (std::fabs(q.x) + std::fabs(q.y) + std::fabs(q.z) < 1e-5f)
						continue;
					if (slot[i] < 0) { slot[i] = static_cast<int>(o.verts.size()); o.verts.push_back(i); }
					sh.emplace_back(static_cast<std::uint32_t>(slot[i]), q * 0.01f);
				}
			o.shapes.push_back(std::move(sh));
		};
		o.ofMorph.assign(kMorphs, -1);
		for (int m = 0; m < kMorphs; ++m) {
			o.ofMorph[m] = static_cast<int>(o.shapes.size());
			add(&r.beardHead.morph[m]);
		}
		o.nMorph = o.shapes.size();
		for (std::size_t k = 0; k < r.rig.size(); ++k)
			for (int q = 0; q < 6; ++q) {
				char nm[16];
				std::snprintf(nm, sizeof(nm), "DFRig%02d%c%c", static_cast<int>(k), "XYZ"[q / 2], (q & 1) ? 'N' : 'P');
				const std::vector<NiPoint3>* dv = nullptr;
				for (auto& rm : r.beardHead.rigMorph)
					if (rm.first == nm) { dv = &rm.second; break; }
				add(dv);
			}
		o.w.assign(o.shapes.size(), 0.0f);
		if (o.verts.empty())
			return nullptr;
		if (auto* ed = g->GetExtraData("FOD"))   // 1.2.17c
			if (auto* fd = netimmerse_cast<BSFaceGenBaseMorphExtraData*>(ed); fd && fd->vertexData && fd->vertexCount == nv) {
				o.fod = NiPointer<BSFaceGenBaseMorphExtraData>(fd);
				o.fodOrig.resize(o.verts.size());
				for (std::size_t j = 0; j < o.verts.size(); ++j) o.fodOrig[j] = fd->vertexData[o.verts[j]];
				o.fodAcc.assign(o.verts.size(), NiPoint3(0, 0, 0));
			}
		std::unordered_set<const void*> seenData;
		if (auto* root = act->Get3D(false))
			traverse(root, [&](NiAVObject* x) {
				auto* gg = x ? x->AsGeometry() : nullptr;
				auto* dd = gg ? gg->AsDynamicTriShape() : nullptr;
				if (!dd) return;
				auto& rd = dd->GetDynamicTrishapeRuntimeData();
				if (!rd.dynamicData || rd.dataSize / 16 != nv || !seenData.insert(rd.dynamicData).second) return;
				OwnLayer L;
				L.geo = NiPointer<BSGeometry>(gg);
				o.layers.push_back(std::move(L));
			});
		g_ownCount = static_cast<int>(g_own.size());
		if (Config::get().debugLog)
			logs::info("DeepFit: {:08X} - his mouth's shapes put on by DeepFit itself ({} shapes, {} vertices, {} layers of his face; his face's base shape {}) - MFEE no longer moves them",
				act->GetFormID(), o.shapes.size(), o.verts.size(), o.layers.size(), o.fod ? "found - the shapes go into it too" : "not found");
		return &o;
	}
	OwnFace* ownOf(BSFaceGenNiNode* n, FormID& id)   // (g_ownLock held)
	{
		TESObjectREFR* ref = nullptr;
		for (NiAVObject* x = n; x && !ref; x = x->parent)
			ref = x->GetUserData();
		if (!ref)
			return nullptr;
		id = ref->GetFormID();
		auto it = g_own.find(id);
		if (it == g_own.end() || it->second.verts.empty())
			return nullptr;
		bool mine = false;
		for (const NiAVObject* x = it->second.face.get(); x && !mine; x = x->parent)
			mine = x == n;
		return mine ? &it->second : nullptr;
	}
	// the face's update: the shapes on (before the wrap)
	void ownBegin(BSFaceGenNiNode* n)
	{
		std::lock_guard lk(g_ownLock);
		FormID   id = 0;
		OwnFace* o = ownOf(n, id);
		if (!o)
			return;
		const bool stale = ownNow() - o->at > 1.0;   // (not fitted for a second: his face as drawn, and let go)
		std::vector<NiPoint3> acc(o->verts.size(), NiPoint3(0, 0, 0));
		if (!stale)
			for (std::size_t sh = 0; sh < o->shapes.size(); ++sh) {
				const float wv = o->w[sh];
				if (wv < 0.5f)
					continue;
				for (auto& [j, dd] : o->shapes[sh])
					acc[j] += dd * wv;
			}
		auto same = [](const NiPoint3& a, const NiPoint3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
		// 1.2.17c: into his face's base shape (a rebuild of the face carries them); what was in it until now is taken off a
		// rebuilt face below, so they are never on twice
		std::vector<NiPoint3> prevFod;
		if (o->fod && o->fod->vertexData && o->fod->vertexCount == o->nv && o->fodOrig.size() == o->verts.size()) {
			prevFod = o->fodAcc;
			for (std::size_t j = 0; j < o->verts.size(); ++j)
				o->fod->vertexData[o->verts[j]] = o->fodOrig[j] + acc[j];
			o->fodAcc = acc;
		}
		++o->nPass;
		bool rebuilt = false;
		for (auto& L : o->layers) {
			const bool isFace = L.geo.get() == o->face.get();
			auto* d = L.geo ? L.geo->AsDynamicTriShape() : nullptr;
			if (!d)
				continue;
			auto& rd = d->GetDynamicTrishapeRuntimeData();
			if (!rd.dynamicData || rd.dataSize / 16 != o->nv)
				continue;
			BSSpinLockGuard dl(rd.lock);
			float*          v = static_cast<float*>(rd.dynamicData);
			if (L.base.size() != o->verts.size()) {
				L.base.assign(o->verts.size(), NiPoint3());
				L.pre = L.base;
				L.fin = L.base;
				L.have = false;
			}
			for (std::size_t j = 0; j < o->verts.size(); ++j) {
				float*         q = v + static_cast<std::size_t>(o->verts[j]) * 4;
				const NiPoint3 cur(q[0], q[1], q[2]);
				// (still as DeepFit left it - after the wrap, or before it: the face's base is the one under it; else the game
				// or MFEE drew the face again, and that is the base now)
				const bool     ours = L.have && (same(cur, L.fin[j]) || same(cur, L.pre[j]));
				if (!ours && isFace && L.have) rebuilt = true;
				const NiPoint3 b = ours ? L.base[j] : (isFace && !prevFod.empty() ? cur - prevFod[j] : cur);   // (1.2.17c: a rebuilt face holds the base shape's)
				const NiPoint3 out = b + acc[j];
				q[0] = out.x;
				q[1] = out.y;
				q[2] = out.z;
				L.base[j] = b;
				L.pre[j] = out;
				L.fin[j] = out;
			}
			L.have = true;
		}
		if (rebuilt) ++o->nRebuilt;
		if (Config::get().debugLog && ownNow() - o->logAt > 5.0 && o->nPass > 0) {
			logs::info("DeepFit: {:08X} - own shapes: {} passes, his face rebuilt by the game between them on {:.0f}% (the base shape {})", id, o->nPass,
				100.0 * o->nRebuilt / o->nPass, o->fod ? "carries them" : "not found - only DeepFit's pass does");
			o->logAt = ownNow();
			o->nPass = o->nRebuilt = 0;
		}
		if (stale) {
			if (o->fod && o->fod->vertexData && o->fod->vertexCount == o->nv && o->fodOrig.size() == o->verts.size())   // (his base shape as it was)
				for (std::size_t j = 0; j < o->verts.size(); ++j) o->fod->vertexData[o->verts[j]] = o->fodOrig[j];
			g_own.erase(id);
			g_ownCount = static_cast<int>(g_own.size());
		}
	}
	// ... and as the wrap left it (so the next update knows it is still DeepFit's)
	void ownEnd(BSFaceGenNiNode* n)
	{
		std::lock_guard lk(g_ownLock);
		FormID   id = 0;
		OwnFace* o = ownOf(n, id);
		if (!o)
			return;
		for (auto& L : o->layers) {
			auto* d = L.geo ? L.geo->AsDynamicTriShape() : nullptr;
			if (!d || L.fin.size() != o->verts.size())
				continue;
			auto& rd = d->GetDynamicTrishapeRuntimeData();
			if (!rd.dynamicData || rd.dataSize / 16 != o->nv)
				continue;
			BSSpinLockGuard dl(rd.lock);
			const float*    v = static_cast<const float*>(rd.dynamicData);
			for (std::size_t j = 0; j < o->verts.size(); ++j) {
				const float* q = v + static_cast<std::size_t>(o->verts[j]) * 4;
				L.fin[j] = NiPoint3(q[0], q[1], q[2]);
			}
		}
	}

	void sendMouth(Receiver& r, float delta)
	{
		auto& cfg = cfgOf(r);
		if (!DeepFit::MouthNow())
			return;
		auto act = r.actor.get();
		if (!act)
			return;
		{   // 0.4.5: a head profile that opens the jaw with a phoneme (no DeepFit morphs in that head)
			auto& hs = Heads::All();
			if (r.profile >= 0 && r.profile < static_cast<int>(hs.size()) && hs[r.profile].jawPhoneme >= 0)
				setJawWant(act->GetFormID(), hs[r.profile].jawPhoneme, std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f));
		}
		// 0.4.0: his face reacts - eyes close and brows lift the deeper it goes, eyes clench and brows knit in a gag.
		// 0.4.2: worked out here, put on his face in the game's animation update (setFace); written from here they were
		// overwritten by OStim's expressions / blinking in some frames and not others - the eyes and brows flickered
		{
			FaceWant fw;
			// 1.2.7: the teeth-open modifier (12, the game's SquintLeft) - DeepFit's mouth parts open the teeth with it,
			// and a head's own SquintLeft squints the left eye a little. Set from here it fought OStim's expressions (which
			// set SquintLeft too) frame by frame: the eye twitched and the teeth jumped; left to OStim, its expressions
			// swung the inside of his mouth back and forth. While he is fitted in a scene DeepFit now holds it, in the
			// animation update after OStim, eased: open while the mouth is full (if "Teeth part" is on), else shut
			{
				// 1.2.10: as far as his jaw is open (not on / off as the shaft went in and out with each stroke - on the game's
				// own mouth the teeth-open shape moves its whole inside back and up, and it pumped back and forth)
				if (r.mouthSquint < 0) {   // 1.2.12
					r.mouthSquint = mouthOpensTeeth(act.get());
					if (r.mouthSquint == 0)
						logs::info("DeepFit: {:08X} - his mouth does not open its teeth with SquintLeft: it is left to the game (his left eye and brow no longer squinted)", act->GetFormID());
				}
				if (r.mouthSquint == 0) {
					fw.teeth = -1.0f;
					r.teethOpenCur = 0.0f;
				} else {
				const float tgt = cfg.teethOpen && r.inScene ? std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f) : 0.0f;
				r.teethOpenCur += (tgt - r.teethOpenCur) * (1.0f - std::exp(-delta * 8.0f));
				// (after the scene it is eased shut first, then given back - let go while open, it stayed open)
				fw.teeth = (r.inScene || r.teethOpenCur > 0.01f) ? std::clamp(r.teethOpenCur, 0.0f, 1.0f) : -1.0f;
				}
			}
			if (cfg.faceReact) {
				const double tk = g_clock - r.gagAt;
				const float  gag = (cfg.gagTime > 0.0f && tk >= 0.0 && tk < cfg.gagTime) ? std::sin(3.14159f * static_cast<float>(tk / cfg.gagTime)) * std::min(r.gagK, 1.0f) : 0.0f;
				// 0.6.4: eased over about half a second - following the depth stroke by stroke, the eyelids fluttered
				// open and shut with every thrust (the eyes "twitched"); a gag still shuts them quickly
				// 0.6.9q: they follow the strokes' peaks (let go of over about four seconds), not each stroke - eased toward
				// the depth itself they still half-opened and shut again with every thrust (a small twitch)
				r.faceDepthPeak = std::max(std::clamp(r.depthK, 0.0f, 1.0f), r.faceDepthPeak - delta * 0.25f);
				const float ease = 1.0f - std::exp(-delta * 2.0f);
				r.faceEyesCur += (std::clamp(cfg.faceEyes * r.faceDepthPeak, 0.0f, 1.0f) - r.faceEyesCur) * ease;
				r.faceBrowsCur += (std::clamp(cfg.faceBrows * r.faceDepthPeak, 0.0f, 1.0f) - r.faceBrowsCur) * ease;
				float        eyes = std::clamp(r.faceEyesCur + cfg.faceGag * gag, 0.0f, 1.0f);
				// 0.6.9i: after a deep finish his eyes squeeze shut, then he blinks them open
				if (const double tf = g_clock - r.finishAt; Config::get().finishEyes && r.finishDeep && tf >= 0.0 && tf < 3.5) {
					if (tf < 1.3)
						eyes = 1.0f;
					else
						eyes = std::max(eyes, 0.15f + 0.75f * std::max(0.0f, std::sin(static_cast<float>(tf - 1.3) * 6.0f)) * static_cast<float>((3.5 - tf) / 2.2));   // 0.6.9q: slow blinks, fading (was a hard flicker)
				}
				fw.want[0] = fw.want[1] = eyes;                                                       // blink left / right
				fw.want[4] = fw.want[5] = std::clamp(cfg.faceGag * gag * 0.8f, 0.0f, 1.0f);           // brows in
				fw.want[6] = fw.want[7] = std::clamp(r.faceBrowsCur * (1.0f - gag), 0.0f, 1.0f);   // brows up
			}
			// 1.2.17i: and through a blowjob scene between strokes (the shaft out for a moment) - held only while his mouth was full, the
			// scene's breathing opened and shut her mouth each time it came out (a COR woman's head has the full set of mouth shapes)
			fw.holdMouth = cfg.holdMouth && (r.full || (r.inScene && r.sceneKind >= 2));   // 1.2.16z
			setFaceWant(act->GetFormID(), fw);
		}
		r.sendTimer -= delta;
		if (r.sendTimer > 0.0f)
			return;
		r.sendTimer = mfeeDirect() ? 0.0f : 0.05f;   // (1.2.16z: called directly - every frame; through Papyrus - 20 a second, as before)
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm)
			return;
		if (scriptFunc("MuFacialExpressionExtended", "SetExpressionByNameEx", 4) != 1)   // 1.1.1: an MFEE without it - nothing sent
			return;
		// 0.4.0: a swallow running down his throat, and a gag (the jaw drops a little, the throat tightens)
		float extra[kMorphs] = {};
		r.jawExtraNow = r.jawExtra;
		const double tg = g_clock - r.gulpAt, tk = g_clock - r.gagAt;
		const float gTime = cfg.gulpTime * std::sqrt(r.gulpScale);   // 0.6.9i: a big load - a bigger, slower swallow
		if (cfg.gulpSize > 0.0f && tg >= 0.0 && tg < gTime) {
			const float pos = static_cast<float>(tg / gTime) * (kBands + 2) - 1.0f;
			for (int k = 0; k < kBands; ++k)
				extra[kBand0 + k] += 100.0f * cfg.gulpSize * r.gulpScale * std::exp(-std::pow((k - pos) / (1.1f * std::sqrt(r.gulpScale)), 2.0f));
		}
		extra[0] += r.jawExtra;   // 0.6.9i: held open after a finish (spitting it out, showing it, lips parted)
		if (cfg.gagTime > 0.0f && tk >= 0.0 && tk < cfg.gagTime) {
			const float env = std::sin(3.14159f * static_cast<float>(tk / cfg.gagTime)) * r.gagK;
			extra[0] += cfg.gagJaw * env;
			r.jawExtraNow += cfg.gagJaw * env;   // 1.2.16z: (the ring and the inside of his mouth follow it too)
			// (1.2.16z: only where the shaft is not - squeezed round it, his throat went flat with every hard thrust)
			for (int k = 0; k < kBands; ++k)
				if (r.morph[kFill0 + k] <= 1.0f)
					extra[kBand0 + k] -= r.morph[kBand0 + k] * std::min(1.0f, cfg.gagSqueeze * env);
		}
		// 1.2.17: a rigged face (no beard following through MFEE yet): its shapes put on by DeepFit itself (ownBegin)
		OwnFace*                     own = nullptr;
		std::unique_lock<std::mutex> ownLk(g_ownLock, std::defer_lock);
		// (1.2.17b: a real beard only - COR's eyelashes are listed with the beards (they "follow the mouth"), and kept her face
		// on MFEE; nothing of them is near the mouth)
		// 1.2.19a: a beard DeepFit hides (shaved in the menu, or the player's "shave for the scene") doesn't count - hidden, it
		// needn't follow the mouth, and a shaved NPC stayed on MFEE
		const bool beardNow = std::any_of(r.beards.begin(), r.beards.end(), [](const auto& bd) {
			if (bd.culled) return false;
			std::string nm = bd.name;
			for (auto& ch : nm) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return nm.find("beard") != std::string::npos;
		});
		// 1.2.19b: back onto MFEE only after his beard has been shown for 1.5 s - a hidden beard read as shown for a pass now and then
		// (when his face was rebuilt and his beards read again), and his mouth swapped between DeepFit's own shapes and MFEE's and back
		// within 0.1 s: the mouth jumped open for a frame (the log: "put on by DeepFit itself", then "through MFEE", 50 ms apart)
		if (!beardNow) r.beardOffAt = g_clock;
		const bool mouthBeard = beardNow && g_clock - r.beardOffAt > 1.5;
		// 1.2.19: own mode for High Poly Head kinds too (real mouth bones), not only the game-head rig - the player's head works this
		// way now (Compare: "Human (vanilla)", the rig, his mouth shapes put on by DeepFit itself in his face's own update), and his
		// mouth works; an NPC's went through MFEE, the game rebuilt his face from it on ~88% of passes and his mouth jittered. Same
		// rule for beards as before (a face with a real beard stays on MFEE - its beard follows the mouth through MFEE)
		constexpr bool kOwnRealBones = true;
		const int ownWas = r.ownLogged;   // 1.2.19a: which way his mouth's shapes go, logged when it changes
		r.ownReal = false;
		// 1.2.19c: a High Poly Head face's real mouth bones left at rest, whichever way its shapes go - as the player's head was while it
		// worked (DeepFit took it for the game head: its bones were plugin-only and moved nothing, his mouth opened by the shapes alone).
		// Once his head was taken for what it is (real bones) his mouth jumped as Hrolf's always had: the bones are posed in the game's
		// own update, the wrap moves his lips from where they were - a frame apart, the lips popped
		const bool kRestRealBones = cfg.wrapBonesRest;   // (the menu's test switch, under Shaft wrap - per head)
		if (const bool br = kRestRealBones && r.rig.empty() && r.found > 0; br != r.bonesRest) {
			r.bonesRest = br;
			logs::info("DeepFit: {:08X} - his real mouth bones {}", act->GetFormID(), br ? "left at rest (his mouth opened by DeepFit's shapes alone - 1.2.19c)" : "moved by DeepFit");
		}
		{
			const int now = !Config::get().ownShapes ? 1 : (r.rig.empty() && r.found <= 0) ? 2 : mouthBeard ? 3 : 4;
			if (now != ownWas) {
				r.ownLogged = now;
				static const char* kWhy[] = {"", "through MFEE (own shapes are off in the settings)", "through MFEE (no DeepFit mouth bones or rig on his face)",
				                             "through MFEE (a beard he wears follows his mouth - hide it in the Beards page to move him onto DeepFit's own)",
				                             "put on by DeepFit itself (no MFEE)"};
				logs::info("DeepFit: {:08X} - his mouth's shapes {}{}", act->GetFormID(), kWhy[now],
				           now == 4 ? (r.rig.empty() ? ", his real mouth bones" : ", his rig") : "");
			}
		}
		if (Config::get().ownShapes && (!r.rig.empty() || (kOwnRealBones && r.found > 0)) && !mouthBeard) {
			ownLk.lock();
			own = ownFor(r, act.get());
			r.ownReal = own && r.rig.empty();   // 1.2.19
			if (own) {
				own->at = ownNow();
				// 1.2.17d: the game redraws a face only when something on it changes - with MFEE given nothing to do, her face was
				// never rebuilt (0% in the log) and DeepFit's shapes, in its data and its base shape, never reached the screen. A
				// one-point flicker of the deepest throat band (1 of 100, nowhere near the mouth) keeps it redrawn every frame; the
				// rebuild carries DeepFit's shapes from the base shape
				static std::unordered_map<FormID, bool> nudge;
				bool& nb = nudge[act->GetFormID()];
				nb = !nb;
				mfeeSet(vm, act.get(), kMorphNames[kBand0 + kBands - 1], nb ? 1 : 0, 0);
			}
		}
		// 1.2.18: an NPC with DeepFit's inside of the mouth and real mouth bones (a High Poly Head kind, not the game-head rig) works
		// his mouth through the bones alone, like the player: no mouth shapes (jaw, lip stretch / widen, DeepFit's lip and corner
		// shapes) - the throat, teeth and the rest as before. FaceGen rebuilds an NPC's face on ~88% of passes and put those shapes
		// on top of the bones every time (his lips opened 10-16 off the inside of his mouth, and jittered 1.3 a rebuild); the player's
		// face is rebuilt on ~10%, so his were barely ever seen - and his mouth worked. Both checks (the inside of the mouth and the
		// bones) keep a head this is not meant for from being switched over by mistake
		constexpr bool kBonesOnlyNpc = false;   // (1.2.18a: off - without the shapes his mouth did not open at all)
		const bool bonesOnly = kBonesOnlyNpc && act.get() != RE::PlayerCharacter::GetSingleton() && r.rig.empty() && r.found > 0 &&
		                       Config::get().mawOn && Config::get().npcMaws && r.mawKindC > 0;
		if (bonesOnly && Config::get().debugLog) {
			static std::unordered_set<FormID> told;
			if (told.insert(act->GetFormID()).second)
				logs::info("DeepFit: {:08X}'s mouth works through its bones alone (DeepFit's inside of the mouth and real mouth bones) - no mouth shapes, as on the player (1.2.18)", act->GetFormID());
		}
		static const auto isMouthShape = [](int m) {
			const std::string_view n = kMorphNames[m];
			return n.starts_with("PPA_Jaw") || n.starts_with("PPA_Lip") || n.starts_with("DF_MouthWide") || n.starts_with("DF_Lip") ||
			       n.starts_with("DF_Lower") || n.starts_with("DF_Upper") || n.starts_with("DF_Corner");
		};
		for (int m = 0; m < kMorphs; ++m) {
			// (0.4.4: the swelling families are 3 units at 100 in the head - a third of the value, so they stay under MFEE's 100)
			const float raw = (bonesOnly && isMouthShape(m)) ? 0.0f : (r.morph[m] + extra[m]) / (throatScaled(m) ? kThroatScale : 1.0f);   // (1.2.18)
			const int   v = std::max(0, static_cast<int>(std::lround(raw)));
			if (own) {   // (and MFEE's own value of it back to 0, once)
				if (own->ofMorph[m] >= 0 && static_cast<std::size_t>(own->ofMorph[m]) < own->w.size())
					own->w[own->ofMorph[m]] = static_cast<float>(v);   // (the value MFEE would have been given)
				if (r.sent[m] != 0) {
					r.sent[m] = 0;
					mfeeSet(vm, act.get(), kMorphNames[m], 0, 0);
				}
				continue;
			}
			if (r.sent[m] >= 0 && std::abs(v - r.sent[m]) < 2 && !(v == 0 && r.sent[m] != 0))
				continue;
			r.sent[m] = v;
			mfeeSet(vm, act.get(), kMorphNames[m], v, static_cast<std::int32_t>(cfg.morphLerpMs));
			if (!r.toldMouth && cfg.debugLog) {
				r.toldMouth = true;
				logs::info("DeepFit: driving the mouth morphs through MFEE ({}...)", kMorphNames[m]);
			}
		}
		ringSend(r, act.get(), vm, static_cast<std::int32_t>(cfg.morphLerpMs));   // 1.2.16z
		// 0.5.4: his beards over the lip bones, as far as each bone moved (out or in)
		if (r.beardBones && Config::get().beardFollow && Config::get().beardBones)
			for (int sp = 0; sp < r.nspecs() && sp < kMaxSpecs; ++sp) {
				if (!(r.beardBones & (1ull << sp)))
					continue;
				const float cur = r.bones[sp].valid ? r.bones[sp].cur : 0.0f;
				for (int in = 0; in < 2; ++in) {
					const float raw = (in ? -cur : cur) / kBeardBoneUnits * 100.0f;
					const int   v = std::clamp(static_cast<int>(std::lround(raw)), 0, 100);
					int&        last = r.beardSent[sp * 2 + in];
					if (last >= 0 && std::abs(v - last) < 2 && !(v == 0 && last != 0))
						continue;
					last = v;
					mfeeSet(vm, act.get(), beardBoneName(sp, in == 1).c_str(), v, static_cast<std::int32_t>(cfg.morphLerpMs));
				}
			}
		// 1.1: a rigged head (no mouth bones of its own): each of DeepFit's bones' move off its rest place (head-bone space),
		// as its six rig morphs - out and back along each axis, Units units at 100
		for (std::size_t k = 0; k < r.rig.size(); ++k) {
			auto& rn = r.rig[k];
			if (!rn.node)
				continue;
			const NiPoint3 off = rn.node->local.translate - rn.rest;
			const float    comp[3] = { off.x, off.y, off.z };
			for (int a = 0; a < 3; ++a)
				for (int in = 0; in < 2; ++in) {
					// 1.2.14: a corner's morphs carry only about a quarter of its bone at their peak (High Poly Head's own weights) -
					// "Rig: corner strength" makes them follow it further
					const float raw = (in ? -comp[a] : comp[a]) / r.rigUnits * 100.0f * (rn.corner ? std::max(cfg.rigCornerGain, 0.0f) : 1.0f);
					const int   v = std::clamp(static_cast<int>(std::lround(raw)), 0, 100);
					int&        last = rn.sent[a * 2 + in];
					if (own) {   // 1.2.17
						const std::size_t sh = own->nMorph + k * 6 + static_cast<std::size_t>(a * 2 + in);
						if (sh < own->w.size())
							own->w[sh] = static_cast<float>(v);
						if (last != 0) {
							last = 0;
							char nm0[16];
							std::snprintf(nm0, sizeof(nm0), "DFRig%02d%c%c", static_cast<int>(k), "XYZ"[a], in ? 'N' : 'P');
							mfeeSet(vm, act.get(), nm0, 0, 0);
						}
						continue;
					}
					if (last >= 0 && std::abs(v - last) < 2 && !(v == 0 && last != 0))
						continue;
					if (last < 0 && v == 0) {   // (never sent and nothing to send: the face is as made)
						last = 0;
						continue;
					}
					last = v;
					char name[16];
					std::snprintf(name, sizeof(name), "DFRig%02d%c%c", static_cast<int>(k), "XYZ"[a], in ? 'N' : 'P');
					mfeeSet(vm, act.get(), name, v, static_cast<std::int32_t>(cfg.morphLerpMs));
				}
		}
		// 1.2.12: (debug) the rig morphs as held, every 2 seconds while any is on - which bone moves the face how far
		if (cfg.debugLog && !r.rig.empty() && g_clock - r.rigLogAt > 2.0) {
			std::string held;
			for (std::size_t k = 0; k < r.rig.size(); ++k)
				for (int q = 0; q < 6; ++q)
					if (r.rig[k].sent[q] > 0)
						held += std::format(" {:02d}{}{}={}", k, "XYZ"[q / 2], (q & 1) ? 'N' : 'P', r.rig[k].sent[q]);
			if (!held.empty()) {
				r.rigLogAt = g_clock;
				logs::info("DeepFit: {:08X} rig morphs held:{}", act->GetFormID(), held);
			}
		}
	}

	// 0.4.0: the teeth moved a little down / back. Their weights on his head bone are hung on a node of DeepFit's own under
	// it ("DeepFit Teeth"), so they follow his head exactly and only that node is moved. The game rebuilding the face puts
	// them back on the head bone: they are checked every second and hung on it again. Mode 1 while the mouth is full,
	// mode 2 always (only the actors DeepFit fits, and only when chosen).
	// 0.4.6: his teeth and mouth parts (TeethParts) hidden while he is in a scene - on a beast head the jaw drops past them
	// (they follow only its own jaw shape) - and shown again after
	// 0.5.4: DeepFit's rigged mouths - their bones 2-4 hang on nodes that copy how far his three lower jaw bones moved (so
	// the gums and floor of his mouth go down and fold with the jaw, no gap under the lips), bone 5 on one the shaft pushes
	// down (the tongue). The nodes sit at his head bone, as the mouth's own bones do, so nothing moves while DeepFit is idle
	void rigMouth(Receiver& r, Actor* act, float delta)
	{
		auto* headNode = r.head ? r.head->AsNode() : nullptr;
		if (!headNode)
			return;
		for (auto& n : r.mouthNodes)
			if (!n || n->parent != headNode) {
				n = NiPointer<NiNode>(NiNode::Create(0));
				n->name = "DF Mouth Rig";
				n->local = NiTransform();
				// 1.2.8: updated by the game with his skeleton every frame, as DeepFit Teeth is. Without these the node was only
				// moved when DeepFit's frame ran - his head moved on after it in the same frame (a scene's head bobbing), and
				// the inside of his mouth trailed behind it, stretched to the back of his head and came back
				n->GetFlags().set(NiAVObject::Flag::kSelectiveUpdate, NiAVObject::Flag::kSelectiveUpdateTransforms,
					NiAVObject::Flag::kSelectiveUpdateController);
				headNode->AttachChild(n.get(), true);
			}
		// 1.2.3: on a rigged head (the game's own heads) the face follows DeepFit's bones through morphs - eased in by MFEE
		// and only part of the way (its skin weights) - while these nodes moved at once and all the way: the teeth and
		// mouth inside jittered against the face. There they follow at the face's pace and about half as far
		const bool  rigFace = !r.rig.empty();
		const float rigTau = std::max(static_cast<float>(cfgOf(r).morphLerpMs) / 1000.0f * 0.5f, 0.05f);
		auto setMouth = [&](int k, const NiPoint3& want) {
			NiPoint3 to = want;
			if (rigFace && !(r.ringActive && (k <= 2 || k == kTeethLowerNode))) {   // (1.2.16z: with the ring the jaw's own nodes go at once - the face's jaw shape does)
				const NiPoint3 cur = r.mouthNodes[k]->local.translate;
				to = cur + (want * 0.5f - cur) * (1.0f - std::exp(-delta / rigTau));
			} else if (rigFace)
				to = want * 0.5f;   // (the same half of it, at once)
			r.mouthNodes[k]->local = NiTransform();
			r.mouthNodes[k]->local.translate = to;
		};
		// where each lower jaw bone is against its rest, in his head bone's space (its parents only move, never turn)
		static const char* kJaw[3] = { "Lower Jaw Front", "Lower Jaw Mid", "Lower Jaw Back" };
		for (int k = 0; k < 3; ++k) {
			NiPoint3 d;
			for (int i = 0; i < r.nspecs(); ++i)
				if (r.specs[i].name == kJaw[k] && r.bones[i].valid && r.bones[i].node) {
					d = r.bones[i].node->local.translate - r.bones[i].restLocal;
					break;
				}
			setMouth(k, d + (r.ringActive ? r.ringJawN[k] : r.ringJaw * (k == 0 ? 1.0f : k == 1 ? 0.75f : 0.45f)) * (rigFace ? 2.0f : 1.0f));   // (1.2.16z: + the ring's jaw move - less further back: his jaw swings from its hinge)
		}
		// 1.2.16z: the lip ring moves his lips by shapes (his lip bones stand down): the maw's rim nodes as far as it moves them
		const float ringMul = rigFace ? 2.0f : 1.0f;   // (setMouth halves on a rigged face - the ring's shapes move his face all the way)
		auto ringAvg = [&](std::initializer_list<int> qs) { NiPoint3 m; for (int q : qs) m += r.ringRim[q]; return m * (ringMul / static_cast<float>(qs.size())); };
		// 0.5.5: the edges of the palate and the floor of his mouth follow his upper and lower lips (they were left behind
		// when the lip bones pushed the lips out - a see-through gap between the lips and the inside of the mouth)
		{
			static const char* kUp[] = { "Upper Lip Center", "Upper Lip Left", "Upper Lip Right", "Muzzle Upper Left", "Muzzle Upper Right" };
			static const char* kLo[] = { "Bottom Lip Center", "Bottom Lip Left", "Bottom Lip Right", "Muzzle Lower Left", "Muzzle Lower Right", "Muzzle Jaw Left", "Muzzle Jaw Right" };
			// 1.2.16: where each lip bone is DRAWN against its rest, in his head bone's space - a physics mod (SMP Head) moves
			// the face's lip bones after DeepFit, a little behind it: the inside of his mouth, copying DeepFit's own values,
			// arrived first and the top of it stood apart from his upper lip until the lip caught up
			const NiTransform& HW = r.head->world;
			const float        hsc = HW.scale > 1e-6f ? HW.scale : 1.0f;
			// 1.2.16b: drawn for the upper lip only - the one that lagged. His lower lip, corners and cheeks are drawn steadily
			// about 0.8 off DeepFit's own values (not a lag), and switching between the two made the maw's sides and corners jump
			if (r.mawKindC == -2 || g_clock - r.mawKindAt > 5.0) {
				r.mawKindC = act ? mawKind(act->GetActorBase()) : -1;
				r.mawKindAt = g_clock;
			}
			const bool manMaw = r.mawKindC == 1 || r.mawKindC == 2;   // (1.2.16b: drawn for a man's maw only - a snout's tore at its sides)
			auto avg = [&](const char* const* names, std::size_t n, bool drawnOk = false) {
				NiPoint3 sum;
				int      k = 0;
				for (std::size_t q = 0; q < n; ++q)
					for (int i = 0; i < r.nspecs(); ++i)
						if (r.specs[i].name == names[q] && r.bones[i].valid && r.bones[i].node) {
							const auto& b = r.bones[i];
							const NiPoint3 set = b.node->local.translate - b.restLocal;
							NiPoint3       use = set;
							if (b.parent && drawnOk && manMaw) {
								// 1.2.16b: drawn - but only while it stays near what DeepFit set (a physics lag is a fraction of a
								// unit). Further off, the drawn bone is not the one his face's skin follows (an Argonian's inner
								// mouth tore along its sides): DeepFit's own value is used, and it is logged
								const NiPoint3 drawn = (HW.rotate.Transpose() * (b.node->world.translate - b.parent->world * b.restLocal)) * (1.0f / hsc);
								const float    off = len(drawn - set);
								// (1.2.16b: blended, not switched - his upper lip is drawn a steady 0.75 or so off and a hard limit
								// there flipped the maw between the two every frame)
								const float w = std::clamp((1.5f - off) / 0.75f, 0.0f, 1.0f);
								use = set + (drawn - set) * w;
								if (w < 1.0f && Config::get().debugLog && g_clock - r.mawOffLogAt > 2.0) {
									r.mawOffLogAt = g_clock;
									logs::info("DeepFit: inner mouth - {} drawn {:.2f} off where DeepFit set it - {:.0f}% of the drawn place used", names[q], off, w * 100.0f);
								}
							}
							sum += use;
							++k;
							break;
						}
				return k ? sum * (1.0f / static_cast<float>(k)) : NiPoint3();
			};
			// 1.2.16b: the top of the maw raised toward his upper lip as his jaw opens ("top raised") - along his own mouth's
			// up (bottom lip to upper lip), so it hides a gap between them however his head is turned
			NiPoint3    lift, drop;
			const float openK = std::clamp(r.morph[0] / 50.0f, 0.0f, 1.0f);
			const float tl = cfgOf(r).mawTopLift * openK, bd = cfgOf(r).mawBottomDrop * openK;   // (1.2.16b: bd - its bottom lowered the same way)
			if (tl > 0.0f || bd > 0.0f) {
				const DrivenBone *ub = nullptr, *bb = nullptr;
				for (int i = 0; i < r.nspecs(); ++i)
					if (r.bones[i].valid && r.bones[i].node) {
						if (r.specs[i].name == "Upper Lip Center") ub = &r.bones[i];
						else if (r.specs[i].name == "Bottom Lip Center") bb = &r.bones[i];
					}
				if (ub && bb) {
					NiPoint3    up = HW.rotate.Transpose() * (ub->node->world.translate - bb->node->world.translate);
					const float ul = len(up);
					if (ul > 0.01f) {
						lift = up * (tl / ul);
						drop = up * (-bd / ul);
					}
				}
			}
			setMouth(4, avg(kUp, std::size(kUp), true) + lift + ringAvg({ 0, 1, 2, 8, 9 }));
			setMouth(5, avg(kLo, std::size(kLo)) + drop + ringAvg({ 3, 4, 5, 10, 11, 12, 13 }));
			// 1.2.16: the maw's corners drawn in toward the middle of his mouth as his jaw opens - his face's skin folds in at its
			// corners, the maw's lining did not, and its corners poked out past his
			// 1.2.16b: a man's maw only (its corners follow these nodes about 28%). An Argonian's lining is weighted fully to
			// them and sat right already - drawn in, its side walls folded in on themselves and stood apart from his lips.
			// A Khajiit's: moved by the tuck itself (not made up for), its side lips left alone
			const float tuckFollow = 1.0f;   // (1.2.16b: tested - the man's maw corners follow these nodes fully, not 28%: made up for, 0.3 pulled them in a whole unit and the maw went round)
			// 1.2.16c: + drawn in further as his lip corners spread wide (MawCornerSpread at their full spread) - a wide mouth
			// (low Corners spread units) carried the maw's corners out past his lips, through his cheeks
			const float spread01 = std::clamp(r.morph[2] / 100.0f, 0.0f, 1.0f);
			// 1.2.16z: + as far as "Corners drawn in round the shaft" draws his face's corners in (DF_CornerPull: 1 unit at 100) -
			// the maw's corners stayed where they were and its lining stuck out past his lips as flaps
			const float tuck = (r.mawKindC == 0 || r.ringActive) ? 0.0f :   // (1.2.16z: not with the ring - the inside of his mouth follows his face's own shapes then)
			                                                   cfgOf(r).mawCornerTuck * std::clamp(r.morph[0] / 25.0f, 0.0f, 1.0f) + cfgOf(r).mawCornerSpread * spread01 * spread01 +
			                                             std::clamp(r.morph[kCornerPull] / 100.0f, 0.0f, 1.0f);   // (1.2.16b: all of it by a quarter open - his corners close in on the shaft however wide his jaw is)
			const DrivenBone* cornerB[2] = { nullptr, nullptr };
			for (int i = 0; i < r.nspecs(); ++i)
				if (r.bones[i].valid && r.bones[i].node) {
					if (r.specs[i].name == "Corner Lip Left") cornerB[0] = &r.bones[i];
					else if (r.specs[i].name == "Corner Lip Right") cornerB[1] = &r.bones[i];
				}
			for (int q = 0; q < kMouthRimN; ++q) {   // 0.5.6: each of his lip bones on its own
				NiPoint3 off = avg(&kMouthRim[q], 1, q <= 2 || q == 8 || q == 9);   // (the upper lip's and a snout's upper muzzle)
				if (q <= 2 || q == 8 || q == 9)
					off += lift;
				else if ((q >= 3 && q <= 5) || q == 10 || q == 11)   // (his bottom lip's and a snout's lower muzzle)
					off += drop;
				// (1.2.16b: the side lips' nodes too, at 40% - the maw's side walls stood out past his cheeks between the corners
				// and the middle; each side drawn toward the other corner)
				const int side = (q == 6 || q == 14) ? 0 : (q == 7 || q == 15) ? 1 : -1;
				const float part = (q == 6 || q == 7 || q == 14 || q == 15) ? 1.0f : 0.0f;   // (1.2.16b: + his cheeks' nodes - the maw's side poked out through his cheek just behind the corner)
				if (tuck > 0.0f && part > 0.0f && side >= 0 && cornerB[0] && cornerB[1]) {
					const NiPoint3 me = cornerB[side]->node->world.translate, other = cornerB[1 - side]->node->world.translate;
					NiPoint3       in = (other - me);
					const float    l = len(in);
					if (l > 0.01f) {
						const float hs = r.head->world.scale > 1e-6f ? r.head->world.scale : 1.0f;
						// (its corner vertices follow this node about 28% - as his face's follow its corner bone - so it moves that much further)
						off += (r.head->world.rotate.Transpose() * (in * (part * tuck / (tuckFollow * l)))) * (1.0f / hs);
					}
				}
				setMouth(6 + q, off + r.ringRim[q] * ringMul);
			}
			// 0.6.0: the lower teeth with his bottom lip itself (they were on the front of his jaw, which went further down
			// than the lip - the lower teeth poked out through the bottom lip)
			static const char* kBot[] = { "Bottom Lip Center", "Bottom Lip Left", "Bottom Lip Right" };
			// 0.6.1: ... and the front of his jaw, as the gums round them move (about half the bottom lip and a quarter of
			// the jaw - on the lip alone they stayed up in the air over the gums when the jaw dropped)
			setMouth(kTeethLowerNode, rigFace ? avg(kBot, std::size(kBot)) * 0.55f + r.mouthNodes[0]->local.translate * 0.5f   // (node 0 already halved)
			                                  : avg(kBot, std::size(kBot)) * 0.55f + r.mouthNodes[0]->local.translate * 0.25f);
			// 1.2.16z: (+ the rest of the ring's jaw drop - his lower teeth's own jaw shape stops at its full swing)
			if (r.ringActive || r.ringJaw.Dot(r.ringJaw) > 1e-6f)   // (with the ring: with the front of his jaw, all the way - his lower lip bones stand down)
				r.mouthNodes[kTeethLowerNode]->local.translate = r.mouthNodes[0]->local.translate;
		}
		// the tongue: on the shaft's underside (down, or up to it), and - 0.5.5 - licking forward along it now and then
		r.tongueCur += (r.tongueWant - r.tongueCur) * (1.0f - std::exp(-delta * 10.0f));
		{
			const auto& cfgT = cfgOf(r);
			// 1.2.16: held still or stroking slowly (the sucking pulse's own "slow"), he licks harder and his tongue rises
			// onto the shaft's underside
			const float slowK = r.tongueLicks ? r.suckK : 0.0f;
			// (1.2.16: at most a quarter further than before when slow - pushed up to 1.8 times as far, the front of an
			// Argonian's tongue pulled away from its back half, which stays with the floor of his mouth)
			const float want = r.tongueLicks && cfgT.tongueLick > 0.0f ?
			                       cfgT.tongueLick * 0.5f * (1.0f + 0.25f * slowK) * (1.0f + std::sin(static_cast<float>(g_clock) * 2.0f * 3.14159f * cfgT.tongueLickRate)) : 0.0f;
			r.tongueFwd += (want - r.tongueFwd) * (1.0f - std::exp(-delta * 8.0f));
			const NiTransform& H = r.head->world;
			const float        hs = H.scale > 1e-6f ? H.scale : 1.0f;
			r.mouthNodes[3]->local = NiTransform();
			// 0.5.9: on top of where the middle of his lower jaw went (the tongue lies on the floor of his mouth - the
			// tongue alone was pushed while the floor went with the jaw, and they went through each other)
			// (0.6.2: the push alone again - the tongue's own weights already carry it with the jaw; 0.5.9's throat mouth had
			// put the whole floor of the mouth on the tongue's bone, and adding the jaw dropped tongue and all through his chin)
			r.mouthNodes[3]->local.translate = (H.rotate.Transpose() * (r.fz * (-r.tongueCur + 0.15f * slowK * cfgT.tongueLick) + r.fy * r.tongueFwd)) * (1.0f / hs);
		}
		for (auto& n : r.mouthNodes)
			n->world = r.head->world * n->local;
		// 0.5.9: the throat: each throat bone goes to the middle of the shaft where it passes that part of the throat, and
		// widens round it; back to rest when nothing is there
		for (auto& n : r.throatNodes)
			if (!n || n->parent != headNode) {
				n = NiPointer<NiNode>(NiNode::Create(0));
				n->name = "DF Throat Rig";
				n->local = NiTransform();
				// 1.2.8: updated by the game with his skeleton every frame, as DeepFit Teeth is. Without these the node was only
				// moved when DeepFit's frame ran - his head moved on after it in the same frame (a scene's head bobbing), and
				// the inside of his mouth trailed behind it, stretched to the back of his head and came back
				n->GetFlags().set(NiAVObject::Flag::kSelectiveUpdate, NiAVObject::Flag::kSelectiveUpdateTransforms,
					NiAVObject::Flag::kSelectiveUpdateController);
				headNode->AttachChild(n.get(), true);
			}
		if (r.throatSet) {
			// 0.6.0: measured across the shaft, not across the throat. The throat bends down his neck and the shaft goes on
			// straight, so a slice across the throat cut the shaft lengthways: it read as many times wider than it is and
			// off to one side, and the throat swelled up to 3x and out through his jaw and neck. Now: the shaft's own line
			// (its main direction near his mouth), the slice of it at each throat ring's depth along that line, and the ring
			// turned square to the shaft, moved onto that slice (a little - at most 3) and widened round it (at most 2.2x),
			// only where the shaft is near that ring at all
			const NiTransform& H = r.head->world;
			const float        hsc = H.scale > 1e-6f ? H.scale : 1.0f;
			std::vector<NiPoint3> pts;
			pts.reserve(r.shaftWorld.size());
			for (auto& p : r.shaftWorld) {
				const NiPoint3 q = H.rotate.Transpose() * (p - H.translate) * (1.0f / hsc);
				if (len(q - r.throatC[0]) < 16.0f)
					pts.push_back(q);
			}
			NiPoint3 M, D;
			bool     line = pts.size() >= 24;
			if (line) {
				for (auto& p : pts)
					M += p;
				M = M * (1.0f / static_cast<float>(pts.size()));
				float C[3][3] = {};
				for (auto& p : pts) {
					const float v[3] = { p.x - M.x, p.y - M.y, p.z - M.z };
					for (int i = 0; i < 3; ++i)
						for (int j = 0; j < 3; ++j)
							C[i][j] += v[i] * v[j];
				}
				NiPoint3 d(0.3f, -1.0f, -0.2f);
				for (int it = 0; it < 24; ++it) {   // its main direction (power iteration)
					const NiPoint3 e(C[0][0] * d.x + C[0][1] * d.y + C[0][2] * d.z, C[1][0] * d.x + C[1][1] * d.y + C[1][2] * d.z,
						C[2][0] * d.x + C[2][1] * d.y + C[2][2] * d.z);
					if (len(e) < 1e-8f)
						break;
					d = norm(e);
				}
				D = d;
				if (dot(D, r.throatC[1] - r.throatC[0]) < 0.0f)   // into him
					D = D * -1.0f;
				line = len(D) > 0.5f;
			}
			auto turn = [](NiPoint3 from, NiPoint3 to) {   // the rotation taking one direction onto another
				NiMatrix3      R;
				const NiPoint3 ax(from.y * to.z - from.z * to.y, from.z * to.x - from.x * to.z, from.x * to.y - from.y * to.x);
				const float    sn = len(ax), cs = dot(from, to);
				if (sn < 1e-5f) {
					R.entry[0][0] = R.entry[1][1] = R.entry[2][2] = 1.0f;
					R.entry[0][1] = R.entry[0][2] = R.entry[1][0] = R.entry[1][2] = R.entry[2][0] = R.entry[2][1] = 0.0f;
					return R;
				}
				const NiPoint3 u = ax * (1.0f / sn);
				const float    t = 1.0f - cs;
				R.entry[0][0] = cs + u.x * u.x * t;       R.entry[0][1] = u.x * u.y * t - u.z * sn; R.entry[0][2] = u.x * u.z * t + u.y * sn;
				R.entry[1][0] = u.y * u.x * t + u.z * sn; R.entry[1][1] = cs + u.y * u.y * t;       R.entry[1][2] = u.y * u.z * t - u.x * sn;
				R.entry[2][0] = u.z * u.x * t - u.y * sn; R.entry[2][1] = u.z * u.y * t + u.x * sn; R.entry[2][2] = cs + u.z * u.z * t;
				return R;
			};
			const float k = 1.0f - std::exp(-delta * 10.0f);
			for (int q = 0; q < kThroatN; ++q) {
				const NiPoint3 c = r.throatC[q];
				const float    rq = std::max(r.throatR[q], 0.1f);
				NiPoint3       t = r.throatC[std::min(q + 1, kThroatN - 1)] - r.throatC[std::max(q - 1, 0)];
				t = len(t) > 1e-4f ? norm(t) : NiPoint3(0, -1, 0);
				NiPoint3 wantOff, wantDir = t;
				float    wantK = 1.0f;
				if (line) {
					const float at = dot(c - M, D);
					NiPoint3    m;
					int         cnt = 0;
					for (auto& p : pts)
						if (std::fabs(dot(p - M, D) - at) < 0.8f) {
							m += p;
							++cnt;
						}
					if (cnt >= 10) {
						m = m * (1.0f / static_cast<float>(cnt));
						float rad = 0.0f;
						for (auto& p : pts)
							if (std::fabs(dot(p - M, D) - at) < 0.8f) {
								NiPoint3 e = p - m;
								e = e - D * dot(e, D);
								rad = std::max(rad, len(e));
							}
						NiPoint3 off = m - c;
						off = off - D * dot(off, D);
						const float apart = len(off);
						if (apart < rq * 2.0f + 3.0f) {   // the shaft goes through (or close by) this ring
							wantOff = apart > 3.0f ? off * (3.0f / apart) : off;
							wantK = std::clamp((rad + 0.15f) / rq, 1.0f, 2.2f);
							wantDir = D;
						}
					}
				}
				r.throatOff[q] += (wantOff - r.throatOff[q]) * k;
				r.throatK[q] += (wantK - r.throatK[q]) * k;
				NiPoint3& cd = r.throatDir[q];
				if (len(cd) < 0.5f)
					cd = t;
				cd = norm(cd + (wantDir - cd) * k);
				auto& n = r.throatNodes[q];
				n->local = NiTransform();
				n->local.translate = c + r.throatOff[q];
				n->local.rotate = turn(t, cd);
				n->local.scale = rq * r.throatK[q];
				n->world = H * n->local;
			}
		}
		// 0.6.1: DeepFit's human mouth (an extra part of the human mouth, made hidden): shown only in scenes - the human
		// mouth's own teeth are hidden then (TeethHide), and outside scenes his own mouth is the one seen
		if (r.dfMouth && !r.dfMouth->parent)
			r.dfMouth.reset();
		if (r.dfMouth)
			r.dfMouth->SetAppCulled(!r.inScene);
		// hang the rigged mouths' bones on them (again after the face is rebuilt)
		r.mouthScan -= delta;
		if (r.mouthScan > 0.0f)
			return;
		r.mouthScan = 1.0f;
		auto* root = act ? act->Get3D(false) : nullptr;
		if (!root)
			return;
		{   // 0.6.3: why DeepFit's human mouth is not on a man (once each): his face's parts, and his mouth's extra parts
			static std::unordered_set<FormID> told;
			auto* base = act->GetActorBase();
			auto* mhp = base ? base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kMisc) : nullptr;
			if (Config::get().debugLog && !r.dfMouth && base && base->GetSex() == SEX::kMale && told.insert(act->GetFormID()).second) {
				std::string parts, geos;
				if (base->headParts)
					for (std::uint8_t i = 0; i < base->numHeadParts; ++i)
						if (auto* hp = base->headParts[i]) {
							parts += std::string(hp->formEditorID.c_str() ? hp->formEditorID.c_str() : "?") + " (" + std::to_string(hp->extraParts.size()) + " extra), ";
							for (auto* x : hp->extraParts)
								if (x)
									parts += std::string("  + ") + (x->formEditorID.c_str() ? x->formEditorID.c_str() : "?") + ", ";
						}
				traverse(root, [&](NiAVObject* o) {
					if (auto* g = o ? o->AsGeometry() : nullptr; g && g->name.c_str() && g->parent && g->parent->name.c_str() &&
						std::strstr(g->parent->name.c_str(), "FaceGen"))
						geos += std::string(g->name.c_str()) + ", ";
				});
				logs::info("DeepFit: {:08X}'s head parts: {}| his face's meshes: {}", act->GetFormID(), parts, geos);
				(void)mhp;
			}
		}
		traverse(faceRoot(root), [&](NiAVObject* o) {   // 0.6.5: his face's meshes only
			auto* geo = o ? o->AsGeometry() : nullptr;
			auto* si = geo ? geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
			const std::uint32_t nb = si && si->skinData ? si->skinData->bones : 0;
			if (geo && geo->name.c_str() && std::strcmp(geo->name.c_str(), kHumanMouthName) == 0 && r.dfMouth.get() != geo) {
				r.dfMouth = NiPointer<BSGeometry>(geo);
				geo->SetAppCulled(!r.inScene);
				if (Config::get().debugLog)
					logs::info("DeepFit: DeepFit's human mouth found on him ({} bones) - shown in scenes only", nb);
			}
			if (!si || !si->skinData || !si->bones || !si->boneWorldTransforms || !rigMouthBones(nb))
				return;
			// 1.2.16b: DeepFit's own mouths only. Their bones past the first are his head bone (the game hangs bones it cannot
			// find there), DeepFit's own nodes, or DeepFit's mouth bones - named in one of its families below, maybe behind a
			// physics mod's rename ("hdtSSEPhysics_AutoRename_Head_00000002 DF Teeth Only"). A hair with the same number of
			// bones (6 or 8, the first his head) was taken for one - its bones swapped for DeepFit's mouth nodes and the hair
			// vanished (KS Hairdos, the game's HairMaleNord07). A new kind of mouth bone: add its family here
			{
				static constexpr const char* kFamilies[] = { "DF Rim ", "DF Mouth ", "DF Teeth ", "DF Tongue", "DF Throat " };
				auto ourBone = [&](const char* bn) {
					if (!bn)
						return false;
					if (std::strcmp(bn, "NPC Head [Head]") == 0 || std::strncmp(bn, "DeepFit", 7) == 0)
						return true;
					for (const char* at = std::strstr(bn, "DF "); at; at = std::strstr(at + 1, "DF ")) {
						if (at != bn && at[-1] != ' ')
							continue;   // (only a name, or one behind a rename - never "...XDF ...")
						for (auto* fam : kFamilies)
							if (std::strncmp(at, fam, std::strlen(fam)) == 0)
								return true;
					}
					return false;
				};
				const char* odd = nullptr;
				for (std::uint32_t i = 1; i < nb && !odd; ++i) {
					const NiAVObject* b = si->bones[i];
					if (!b || b == r.head.get())
						continue;
					// (DeepFit's own rig nodes - "DF Mouth Rig", "DF Throat Rig", "DF Teeth Hidden" - are in the families too)
					if (!ourBone(b->name.c_str()))
						odd = b->name.c_str() ? b->name.c_str() : "(unnamed)";
				}
				if (odd) {
					static std::unordered_set<std::string> told;
					const std::string gn = geo->name.c_str() ? geo->name.c_str() : "?";
					if (Config::get().debugLog && told.insert(gn).second)
						logs::info("DeepFit: {} has a DeepFit mouth's bone count ({}) but its bone \"{}\" is not one of DeepFit's - left alone (not a DeepFit mouth)", gn, nb, odd);
					return;
				}
			}
			auto onHead = [&](NiAVObject* b) {
				return b && (b == r.head.get() || (b->name.c_str() && std::strcmp(b->name.c_str(), "NPC Head [Head]") == 0));
			};
			if (!onHead(si->bones[0]))
				return;
			if (nb >= static_cast<std::uint32_t>(8 + kMouthRimN)) {   // 1.2.16z: (the ring moves its rim nodes in his head bone's space)
				r.mawS2B = si->skinData->boneData[0].skinToBone;
				r.mawS2BOk = true;
				if (!r.mawJawNodeFromMesh)   // (z33: not over the lining's own places - its teeth and tongue came after it and put the bind back)
					for (int k = 0; k < 3; ++k) r.mawJawNodeRest[k] = si->skinData->boneData[2 + k].skinToBone.Invert().translate;
				r.mawJawNodeOk = true;
				// 1.2.16z: the lining's own share on his jaw nodes, vertex by vertex - its ring shapes copy his face's jaw drop only
				// for what the jaw nodes don't already carry (both, and its floor, gums and teeth went down twice, out under his chin)
				std::string gn = geo->name.c_str() ? geo->name.c_str() : "";
				for (auto& ch : gn) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				if (gn.find("maw") != std::string::npos && gn.find("teeth") == std::string::npos && gn.find("tongue") == std::string::npos)
					if (auto* sp = si->skinPartition.get(); sp && sp->numPartitions >= 1 && sp->partitions[0].buffData && sp->partitions[0].buffData->rawVertexData) {
						auto& part = sp->partitions[0];
						if ((part.vertexDesc.GetFlags() & BSGraphics::Vertex::VF_SKINNED)) {
							const std::uint32_t vSize = part.vertexDesc.GetSize(), skinOff = part.vertexDesc.GetAttributeOffset(BSGraphics::Vertex::VA_SKINNING);
							const std::uint8_t* data = part.buffData->rawVertexData;
							std::vector<float> jw(sp->vertexCount, 0.0f);
							std::vector<float> nw(static_cast<std::size_t>(sp->vertexCount) * 3, 0.0f);
							std::vector<float> tw(static_cast<std::size_t>(sp->vertexCount) * 2, 0.0f);
							// z32: where each jaw node's own part of the lining is (the middle of the vertices it carries) - its
							// nodes are all bound at his head's pivot, so their own rest place said nothing (z31 read all three
							// 8 units behind his lips, and his lower teeth and gums barely went down)
							// (z35: full or half precision by the size of the position block, as the shaft reading does - the flag
							// test read half floats as floats: every place came out NaN)
							std::uint32_t posBytes = vSize;
							for (std::uint8_t at = BSGraphics::Vertex::VA_TEXCOORD0; at < BSGraphics::Vertex::VA_COUNT; ++at)
								if (part.vertexDesc.HasFlag(static_cast<BSGraphics::Vertex::Flags>(1u << at)))
									posBytes = std::min(posBytes, part.vertexDesc.GetAttributeOffset(static_cast<BSGraphics::Vertex::Attribute>(at)));
							const bool fullP = posBytes >= 12;
							NiPoint3   cs[3];
							float      cw[3] = { 0.0f, 0.0f, 0.0f };
							for (std::uint32_t j = 0; j < sp->vertexCount; ++j) {
								const std::uint8_t*  v = data + static_cast<std::size_t>(j) * vSize;
								const std::uint16_t* hw = reinterpret_cast<const std::uint16_t*>(v + skinOff);
								const std::uint8_t*  bi = reinterpret_cast<const std::uint8_t*>(hw + 4);
								NiPoint3 pos;
								if (fullP) { const float* f = reinterpret_cast<const float*>(v); pos = NiPoint3(f[0], f[1], f[2]); }
								else { const std::uint16_t* h = reinterpret_cast<const std::uint16_t*>(v); pos = NiPoint3(half2float(h[0]), half2float(h[1]), half2float(h[2])); }
								float tot = 0.0f, jaw = 0.0f;
								for (int k = 0; k < 4; ++k) {
									const float w = half2float(hw[k]);
									if (!(w > 0.0f)) continue;
									tot += w;
									if ((bi[k] >= 2 && bi[k] <= 4) || bi[k] == kTeethLowerSlot) jaw += w;
									if (bi[k] >= 2 && bi[k] <= 4) nw[static_cast<std::size_t>(j) * 3 + (bi[k] - 2)] += w;
									if (bi[k] == 1) tw[static_cast<std::size_t>(j) * 2] += w;
									if (bi[k] == kTeethLowerSlot) tw[static_cast<std::size_t>(j) * 2 + 1] += w;
									if (bi[k] >= 2 && bi[k] <= 4 && std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z)) { cs[bi[k] - 2] += pos * w; cw[bi[k] - 2] += w; }
								}
								jw[j] = tot > 0.0f ? jaw / tot : 0.0f;
								if (tot > 0.0f) { tw[static_cast<std::size_t>(j) * 2] /= tot; tw[static_cast<std::size_t>(j) * 2 + 1] /= tot; }
							}
							int got = 0;
							for (int k = 0; k < 3; ++k)
								if (cw[k] > 1.0f) { const NiPoint3 c = cs[k] * (1.0f / cw[k]); if (std::isfinite(c.x) && std::isfinite(c.y) && std::isfinite(c.z) && c.Length() < 300.0f) ++got; }   // (z37: logged only - the places come from its .tri now)
							r.mawJawNodeFromMesh = false; (void)got;
							static std::unordered_set<const void*> jawTold;   // z99zc: once per mesh (it was logged every second)
							if (Config::get().debugLog && jawTold.insert(geo).second)
								logs::info("DeepFit: {} - its jaw nodes' parts sit at {:.1f},{:.1f},{:.1f} / {:.1f},{:.1f},{:.1f} / {:.1f},{:.1f},{:.1f} ({:.0f} / {:.0f} / {:.0f} weight)",
									geo->name.c_str() ? geo->name.c_str() : "?", r.mawJawNodeRest[0].x, r.mawJawNodeRest[0].y, r.mawJawNodeRest[0].z,
									r.mawJawNodeRest[1].x, r.mawJawNodeRest[1].y, r.mawJawNodeRest[1].z, r.mawJawNodeRest[2].x, r.mawJawNodeRest[2].y, r.mawJawNodeRest[2].z, cw[0], cw[1], cw[2]);
							if (r.mawJawW.size() != jw.size() && Config::get().debugLog)
								logs::info("DeepFit: {} - {} of its {} vertices on his jaw nodes", geo->name.c_str() ? geo->name.c_str() : "?",
									std::count_if(jw.begin(), jw.end(), [](float x) { return x > 0.5f; }), jw.size());
							if (Config::get().debugLog) {
								int up = 0, low = 0;
								for (std::size_t j = 0; j + 1 < tw.size(); j += 2) { up += tw[j] > 0.05f; low += tw[j + 1] > 0.05f; }
								static std::unordered_map<std::string, int> toldTeeth;   // z69: when it changes (it was written hundreds of times)
								const std::string tk = geo->name.c_str() ? geo->name.c_str() : "?";
								if (auto [it, fresh] = toldTeeth.try_emplace(tk, up * 100000 + low); fresh || it->second != up * 100000 + low) {
									it->second = up * 100000 + low;
									logs::info("DeepFit: {} - {} of its vertices on its upper teeth, {} on its lower teeth (its gums)", tk, up, low);
								}
							}
							r.mawJawW.swap(jw);
							r.mawNodeW.swap(nw);
							r.mawTeethW.swap(tw);
						}
					}
			}
			for (std::uint32_t i = 1; i < nb; ++i) {
				// 0.5.9: its teeth: the upper ones (bone 1) on his head - the snout's own morph moves them with it; on the
				// upper lip (0.5.8) they followed the lip pressing down onto the shaft and hung in it. A 25-bone mouth's
				// lower teeth (bone 24) go with the front of his lower jaw. While hidden for a scene both stay on the
				// hiding node
				const bool teethSlot = i == 1 || static_cast<int>(i) == kTeethLowerSlot;
				if (teethSlot && r.teethHideNode && si->bones[i] == r.teethHideNode.get())
					continue;
				const int ti = static_cast<int>(i) - kThroatSlot0;
				if (ti >= 0 && ti < kThroatN && !r.throatSet) {   // its throat bones' rest (from its skin: centre, 1/radius)
					const auto& s0 = si->skinData->boneData[0].skinToBone;
					for (int q = 0; q < kThroatN; ++q) {
						const auto& sq = si->skinData->boneData[kThroatSlot0 + q].skinToBone;
						const float rq = sq.scale > 1e-6f ? 1.0f / sq.scale : 1.0f;
						r.throatR[q] = rq;
						r.throatC[q] = s0.translate - sq.translate * rq;
						r.throatOff[q] = NiPoint3();
						r.throatDir[q] = NiPoint3();
						r.throatK[q] = 1.0f;
					}
					r.throatSet = true;
					if (Config::get().debugLog)
						logs::info("DeepFit: {} - its throat follows the shaft ({} bones, from {:.1f}/{:.1f}/{:.1f})", geo->name.c_str() ? geo->name.c_str() : "?", kThroatN,
							r.throatC[0].x, r.throatC[0].y, r.throatC[0].z);
				}
				NiNode* want = (ti >= 0 && ti < kThroatN) ? r.throatNodes[ti].get() :
				               i == 1 ? headNode : static_cast<int>(i) == kTeethLowerSlot ? r.mouthNodes[kTeethLowerNode].get() : r.mouthNodes[i - 2].get();
				if (si->bones[i] == want)
					continue;
				r.mouthSlots.push_back({ NiPointer<BSGeometry>(geo), i, NiPointer<NiAVObject>(si->bones[i]) });
				si->bones[i] = want;
				si->boneWorldTransforms[i] = &want->world;
				if (Config::get().debugLog && i == 2)
					logs::info("DeepFit: {} - its lower gums follow his jaw bones and its tongue the shaft", geo->name.c_str() ? geo->name.c_str() : "?");
			}
		});
	}

	// 0.5.5: a head with a skeleton jaw bone: the bone turned open as far as DeepFit's jaw opening says (at 100: its
	// head profile's JawBoneDeg), on top of where the animation put it this frame; which way opens is found once (the
	// way that takes the front of the jaw down)
	void turnJaw(Receiver& r)
	{
		auto* jaw = r.jawBone.get();
		if (!jaw || !jaw->parent || !r.head)
			return;
		// the animation's own pose this frame (it may not set the jaw every frame - then ours is still there)
		if (!r.jawSetValid || !(jaw->local.rotate == r.jawSet))
			r.jawBase = jaw->local.rotate;
		const float open = std::clamp(r.morph[0] / 100.0f, 0.0f, 1.5f) * r.jawBoneDeg * 0.0174533f;
		auto turned = [&](float a) {
			// about his face's right axis, in the jaw bone's parent space
			const NiMatrix3& PR = jaw->parent->world.rotate;
			NiPoint3         ax = PR.Transpose() * r.fx;
			ax = norm(ax);
			const float c = std::cos(a), s = std::sin(a), t = 1.0f - c;
			NiMatrix3   R;
			R.entry[0][0] = t * ax.x * ax.x + c;        R.entry[0][1] = t * ax.x * ax.y - s * ax.z; R.entry[0][2] = t * ax.x * ax.z + s * ax.y;
			R.entry[1][0] = t * ax.x * ax.y + s * ax.z; R.entry[1][1] = t * ax.y * ax.y + c;        R.entry[1][2] = t * ax.y * ax.z - s * ax.x;
			R.entry[2][0] = t * ax.x * ax.z - s * ax.y; R.entry[2][1] = t * ax.y * ax.z + s * ax.x; R.entry[2][2] = t * ax.z * ax.z + c;
			return R * r.jawBase;
		};
		if (r.jawSign == 0.0f) {   // which way is open: the jaw's front (towards his lips) goes down
			const NiPoint3 lips = r.bones[kBottomCenter].valid ? r.bones[kBottomCenter].parent->world * r.bones[kBottomCenter].restLocal : r.head->world.translate;
			const NiPoint3 local = jaw->world.rotate.Transpose() * (lips - jaw->world.translate) * (1.0f / std::max(jaw->world.scale, 1e-6f));
			const NiTransform& P = jaw->parent->world;
			auto frontZ = [&](float a) {
				NiTransform t = jaw->local;
				t.rotate = turned(a);
				const NiTransform w = P * t;
				return dot(w * local, r.fz);
			};
			r.jawSign = frontZ(0.3f) < frontZ(-0.3f) ? 1.0f : -1.0f;
		}
		jaw->local.rotate = turned(open * r.jawSign);
		r.jawSet = jaw->local.rotate;
		r.jawSetValid = true;
		NiUpdateData ud{};
		jaw->Update(ud);
	}

	// 1.2.14: a failsafe - his brows and lashes hidden while he is in a scene ("Hide his brows and lashes during a scene"),
	// for a head whose brows break there (COR's man: dragged down over his eyes, cause not found yet)
	void hideBrows(Receiver& r, Actor* act, float delta)
	{
		const auto& cfg = cfgOf(r);
		if (!(cfg.browsHide && r.inScene)) {
			for (auto& o : r.browsCulled)
				if (o)
					o->SetAppCulled(false);
			r.browsCulled.clear();
			r.browsScan = 0.0f;
			return;
		}
		r.browsScan -= delta;
		if (r.browsScan > 0.0f && !r.browsCulled.empty()) {
			for (auto& o : r.browsCulled)   // (kept hidden - the game may show them again)
				if (o)
					o->SetAppCulled(true);
			return;
		}
		r.browsScan = 2.0f;
		auto* root = act ? act->Get3D(false) : nullptr;
		if (!root)
			return;
		traverse(root, [&](NiAVObject* o) {
			auto* g = o ? o->AsGeometry() : nullptr;
			if (!g || !g->name.c_str())
				return;
			std::string lo = g->name.c_str();
			for (auto& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (lo.find("brows") == std::string::npos && lo.find("eyebrow") == std::string::npos && lo.find("lash") == std::string::npos)
				return;   // ("brows", not "brow": "..._Brownbloodshot" eyes stay)
			if (std::find_if(r.browsCulled.begin(), r.browsCulled.end(), [&](auto& x) { return x.get() == o; }) == r.browsCulled.end()) {
				r.browsCulled.emplace_back(o);
				if (cfg.debugLog)
					logs::info("DeepFit: {:08X} - {} hidden for the scene (Hide his brows and lashes)", act->GetFormID(), g->name.c_str());
			}
			o->SetAppCulled(true);
		});
	}

	void hideTeeth(Receiver& r, Actor* act, float delta)
	{
		const auto& cfg = cfgOf(r);
		const bool  hide = cfg.teethHide && r.inScene;
		if (!hide) {
			for (auto& o : r.mawTeethCulled)   // 0.6.9h
				if (o)
					o->SetAppCulled(false);
			r.mawTeethCulled.clear();
			for (auto& o : r.teethHidden)
				if (o)
					o->SetAppCulled(false);
			r.teethHidden.clear();
			for (auto& h : r.teethSlots) {   // 0.5.2: the teeth back on the bone they hung on
				auto* si = h.geo ? h.geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
				if (si && si->bones && si->skinData && h.idx < si->skinData->bones && si->bones[h.idx] == r.teethHideNode.get() && h.orig) {
					si->bones[h.idx] = h.orig.get();
					si->boneWorldTransforms[h.idx] = &h.orig->world;
				}
			}
			r.teethSlots.clear();
			for (auto& b : r.teethBones)
				if (b) {
					b->local.scale = 1.0f;
					if (b->parent)
						b->world = b->parent->world * b->local;
					else if (r.head)
						b->world = r.head->world;
				}
			r.teethBones.clear();
			return;
		}
		for (auto& b : r.teethBones)   // 0.4.7: shrunk to nothing every frame (the teeth only)
			if (b) {
				b->local.scale = 0.001f;
				if (b->parent)   // (as the mouth bones: its world set here too - the game may not update it)
					b->world = b->parent->world * b->local;
				else if (r.head) {   // not in the scene graph: at his head bone, shrunk
					b->world = r.head->world;
					b->world.scale *= 0.001f;
				}
			}
		r.hideScan -= delta;
		auto* root = act ? act->Get3D(false) : nullptr;
		// 0.6.9l: looked through again every five seconds (it was every second), and at once when his 3D is rebuilt
		if (r.hideScan > 0.0f && root == r.hideRoot && (!r.teethHidden.empty() || !r.teethBones.empty()))
			return;
		r.hideScan = 5.0f;
		r.hideRoot = root;
		if (!root)
			return;
		// 0.6.9h: DeepFit's maw teeth hidden whole (their lower teeth ride his jaw bones, not the teeth bone; the gums are in
		// the maw itself and stay)
		traverse(root, [&](NiAVObject* o) {
			auto* g = o ? o->AsGeometry() : nullptr;
			const char* nm = g ? g->name.c_str() : nullptr;
			if (!nm || std::strncmp(nm, "DF_", 3) != 0 || !std::strstr(nm, "MawTeeth"))
				return;
			if (std::find_if(r.mawTeethCulled.begin(), r.mawTeethCulled.end(), [&](auto& x) { return x.get() == o; }) == r.mawTeethCulled.end()) {
				r.mawTeethCulled.emplace_back(o);
				if (cfg.debugLog)
					logs::info("DeepFit: {} hidden for the scene", nm);
			}
			o->SetAppCulled(true);
		});
		// 0.4.7: a mouth whose teeth hang on their own bone (DeepFit's Argonian mouth): only that bone is shrunk - his
		// tongue and gums stay
		r.teethBones.clear();
		traverse(root, [&](NiAVObject* o) {
			if (!o)
				return;
			auto add = [&](NiAVObject* b) {
				if (b && std::find_if(r.teethBones.begin(), r.teethBones.end(), [&](auto& x) { return x.get() == b; }) == r.teethBones.end()) {
					b->local.scale = 0.001f;
					r.teethBones.emplace_back(b);
				}
			};
			if (!o->AsGeometry() && o->name.c_str() && std::strcmp(o->name.c_str(), "DF Teeth Only") == 0)
				add(o);
			if (auto* geo = o->AsGeometry()) {   // (and through the mouth's own skin)
				auto* si = geo->GetGeometryRuntimeData().skinInstance.get();
				if (si && si->bones && si->skinData)
					for (std::uint32_t i = 0; i < si->skinData->bones; ++i)
						if (si->bones[i] && si->bones[i]->name.c_str() && std::strcmp(si->bones[i]->name.c_str(), "DF Teeth Only") == 0)
							add(si->bones[i]);
			}
		});
		// 0.5.2: the game hangs a head part's bones on his skeleton by name when the face is built; "DF Teeth Only" is not
		// in the skeleton, so it was hung on his head bone and could not be found by name - the whole mouth was hidden
		// (tongue and all). DeepFit's mouths put the teeth on the mouth's second bone: a mouth part (TeethParts) whose later
		// bone is his head bone again is that one - it is hung on a node of DeepFit's own, shrunk to nothing
		if (r.teethBones.empty()) {
			std::vector<std::string> tp;
			{
				std::string cur;
				for (char c : Config::get().teethParts + ",") {
					if (c == ',') {
						while (!cur.empty() && cur.back() == ' ') cur.pop_back();
						if (!cur.empty()) tp.push_back(cur);
						cur.clear();
					} else if (!(cur.empty() && c == ' '))
						cur += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				}
			}
			auto* headNode = r.head ? r.head->AsNode() : nullptr;
			if (headNode && (!r.teethHideNode || r.teethHideNode->parent != headNode)) {
				r.teethHideNode = NiPointer<NiNode>(NiNode::Create(0));
				r.teethHideNode->name = "DF Teeth Hidden";
				r.teethHideNode->local = NiTransform();
				r.teethHideNode->local.scale = 0.001f;
				r.teethHideNode->GetFlags().set(NiAVObject::Flag::kSelectiveUpdate, NiAVObject::Flag::kSelectiveUpdateTransforms,
					NiAVObject::Flag::kSelectiveUpdateController);
				headNode->AttachChild(r.teethHideNode.get(), true);
			}
			if (r.teethHideNode) {
				r.teethHideNode->local.scale = 0.001f;
				r.teethHideNode->world = r.head->world * r.teethHideNode->local;
				traverse(root, [&](NiAVObject* o) {
					auto* geo = o ? o->AsGeometry() : nullptr;
					auto* si = geo ? geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
					if (!si || !si->skinData || !si->bones || !si->boneWorldTransforms || si->skinData->bones < 2)
						return;
					std::string lo = geo->name.c_str() ? geo->name.c_str() : "";
					for (auto& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					bool match = false;
					for (auto& pt : tp) match |= lo.find(pt) != std::string::npos;
					if (!match)
						return;
					auto onHead = [&](NiAVObject* b) {
						return b && (b == r.head.get() || b == r.teethNode.get() || (b->name.c_str() && std::strcmp(b->name.c_str(), "NPC Head [Head]") == 0));
					};
					// 0.5.3: DeepFit's mouths have exactly two bones (his head, then the teeth): the teeth's one is re-hung
					// whatever the game made of it (on the Argonian's it was neither his head bone nor found by name - the
					// whole mouth, tongue and all, was hidden again)
					const bool rig = rigMouthBones(si->skinData->bones);   // 0.5.4: a rigged mouth - only its teeth slot (1) here
					const bool ours = si->skinData->bones == 2 || rig;
					if (cfg.debugLog) {
						std::string names;
						for (std::uint32_t i = 0; i < si->skinData->bones; ++i)
							names += std::string(i ? ", " : "") + (si->bones[i] ? (si->bones[i]->name.c_str() ? si->bones[i]->name.c_str() : "(unnamed)") : "(none)");
						logs::info("DeepFit: {} - its bones: {}", geo->name.c_str() ? geo->name.c_str() : "?", names);
					}
					if (!ours && !onHead(si->bones[0]))
						return;
					for (std::uint32_t i = 1; i < si->skinData->bones; ++i) {
						if (si->bones[i] == r.teethHideNode.get())
							continue;   // ours already
						if (rig && i != 1 && static_cast<int>(i) != kTeethLowerSlot)
							continue;
						if (!ours && !onHead(si->bones[i]))
							continue;
						r.teethSlots.push_back({ NiPointer<BSGeometry>(geo), i, NiPointer<NiAVObject>(si->bones[i]) });
						si->bones[i] = r.teethHideNode.get();
						si->boneWorldTransforms[i] = &r.teethHideNode->world;
						if (cfg.debugLog)
							logs::info("DeepFit: {} - its teeth (bone {}) hidden for the scene - the tongue stays", geo->name.c_str() ? geo->name.c_str() : "?", i);
					}
				});
				for (auto& h : r.teethSlots)
					if (h.geo)
						r.teethBones.emplace_back(r.teethHideNode.get());
				if (!r.teethSlots.empty() && r.teethBones.size() > 1)
					r.teethBones.resize(1);
			}
		}
		if (!r.teethBones.empty()) {
			if (cfg.debugLog && r.teethHidden.empty())
				logs::info("DeepFit: his teeth hidden for the scene (their own bone - the tongue stays)");
			for (auto& o : r.teethHidden)   // (a part hidden before the bone was found)
				if (o)
					o->SetAppCulled(false);
			r.teethHidden.clear();
			return;
		}
		std::vector<std::string> parts;
		{
			std::string cur;
			for (char c : Config::get().teethParts + ",") {
				if (c == ',') {
					while (!cur.empty() && cur.back() == ' ') cur.pop_back();
					if (!cur.empty()) parts.push_back(cur);
					cur.clear();
				} else if (!(cur.empty() && c == ' '))
					cur += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			}
		}
		traverse(root, [&](NiAVObject* o) {
			auto* geo = o ? o->AsGeometry() : nullptr;
			if (!geo || geo->GetAppCulled())
				return;
			std::string lo = geo->name.c_str() ? geo->name.c_str() : "";
			for (auto& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			bool match = false;
			for (auto& pt : parts) match |= lo.find(pt) != std::string::npos;
			if (!match)
				return;
			geo->SetAppCulled(true);
			r.teethHidden.emplace_back(geo);
			if (cfg.debugLog)
				logs::info("DeepFit: {} hidden for the scene", geo->name.c_str() ? geo->name.c_str() : "?");
		});
	}

	void updateTeeth(Receiver& r, Actor* act, float delta)
	{
		auto& cfg = cfgOf(r);
		// 0.4.2: only in a scene - 1 while his mouth is full, 2 while a partner's schlong is near him; otherwise they go
		// back to his head bone exactly as the game has them
		// 1.2.9: "while the mouth is full" follows how far his jaw is open (DeepFit's jaw morph), not on / off with each
		// stroke - on the game's own mouth (teeth, tongue and the inside of the mouth are one mesh) the whole inside of his
		// mouth went back and forth with every stroke. Now it goes down and back as his lips open and comes up as they close
		const bool  wantOn = (cfg.teethMove == 2 && r.inScene) || (cfg.teethMove == 1 && r.inScene && r.morph[0] > 0.5f);
		const float to = cfg.teethMove == 2 ? (r.inScene ? 1.0f : 0.0f) : (r.inScene ? std::clamp(r.morph[0] / 100.0f, 0.0f, 1.0f) : 0.0f);
		r.teethK += (to - r.teethK) * (1.0f - std::exp(-delta * 6.0f));
		if (std::fabs(r.teethK - to) < 1e-3f)
			r.teethK = to;
		const bool moving = cfg.teethMove > 0 && (std::fabs(cfg.teethDown) > 1e-3f || std::fabs(cfg.teethBack) > 1e-3f);
		if (!moving || (r.teethK == 0.0f && !wantOn)) {
			if (!r.teethHooks.empty()) {   // not in use: back on his head bone, exactly where the game puts them
				for (auto& h : r.teethHooks) {
					auto* si = h.geo ? h.geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
					if (si && si->bones && h.idx < si->skinData->bones && si->bones[h.idx] == r.teethNode.get() && h.orig) {
						si->bones[h.idx] = h.orig.get();
						si->boneWorldTransforms[h.idx] = &h.orig->world;
					}
				}
				r.teethHooks.clear();
			}
			if (r.teethNode) {
				r.teethNode->local.translate = NiPoint3(0, 0, 0);
				if (r.teethNode->parent)   // 0.4.2: it follows his head again at once (not left where it last was)
					r.teethNode->world = r.teethNode->parent->world * r.teethNode->local;
			}
			return;
		}
		auto* root = act->Get3D(false);
		if (!root || !r.head)
			return;
		auto* headNode = r.head->AsNode();
		if (!headNode)
			return;
		if (!r.teethNode || r.teethNode->parent != headNode) {
			r.teethHooks.clear();
			r.teethNode = NiPointer<NiNode>(NiNode::Create(0));
			r.teethNode->name = "DeepFit Teeth";
			r.teethNode->local = NiTransform();
			// 0.4.2: the game updates it with his skeleton every frame (a node made without these was only ever moved
			// by DeepFit - between DeepFit's updates it stayed where it was, and his teeth hung outside his head)
			r.teethNode->GetFlags().set(NiAVObject::Flag::kSelectiveUpdate, NiAVObject::Flag::kSelectiveUpdateTransforms,
				NiAVObject::Flag::kSelectiveUpdateController);
			headNode->AttachChild(r.teethNode.get(), true);
			r.teethScan = 0.0f;
		}
		r.teethScan -= delta;
		if (r.teethScan <= 0.0f) {
			r.teethScan = 1.0f;
			std::vector<std::string> parts;
			{
				std::string cur;
				for (char c : Config::get().teethParts + ",") {
					if (c == ',') {
						while (!cur.empty() && cur.back() == ' ') cur.pop_back();
						if (!cur.empty()) parts.push_back(cur);
						cur.clear();
					} else if (!(cur.empty() && c == ' '))
						cur += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				}
			}
			std::string seen;
			traverse(root, [&](NiAVObject* o) {
				auto* geo = o ? o->AsGeometry() : nullptr;
				if (!geo)
					return;
				auto* si = geo->GetGeometryRuntimeData().skinInstance.get();
				if (!si || !si->skinData || !si->bones || !si->boneWorldTransforms)
					return;
				std::string nm = geo->name.c_str() ? geo->name.c_str() : "";
				std::string lo = nm;
				for (auto& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				bool match = false;
				for (auto& pt : parts) match |= lo.find(pt) != std::string::npos;
				const std::uint32_t nb = si->skinData->bones;
				for (std::uint32_t i = 0; i < nb; ++i) {
					auto* b = si->bones[i];
					if (!match || !b)
						continue;
					// 0.5.8: a rigged mouth's head slot is the roof of his mouth and its edge on his lips - it stays on his
					// head. Hung on the teeth node it went down and back with "Teeth down / back" and the palate came away
					// from his upper lip (the gap under the upper lip); its teeth have their own slot
					if ((i <= 1 || static_cast<int>(i) == kTeethLowerSlot) && rigMouthBones(nb))
						continue;   // (its teeth: rigMouth)
					if (b == r.teethNode.get())
						continue;   // still ours
					const std::string_view bn(b->name.c_str() ? b->name.c_str() : "");
					const bool stale = bn == "DeepFit Teeth";   // 0.4.2: hung on an older node of ours (his face found again since)
					if (!stale && b != r.head.get() && bn != "NPC Head [Head]")
						continue;   // only what hangs on his head bone
					r.teethHooks.push_back({ NiPointer<BSGeometry>(geo), i, NiPointer<NiAVObject>(stale ? r.head.get() : b) });
					si->bones[i] = r.teethNode.get();
					si->boneWorldTransforms[i] = &r.teethNode->world;
				}
				if (cfg.debugLog && !r.teethTold && si->skinData->bones > 0)
					seen += (seen.empty() ? "" : ", ") + nm + (match ? " (teeth)" : "");
			});
			if (cfg.debugLog && !r.teethTold) {
				r.teethTold = true;
				logs::info("DeepFit: {:08X} skinned parts: {} - {} teeth weights moved to DeepFit Teeth", act->GetFormID(), seen, r.teethHooks.size());
			}
		}
		// down and back in his face's own axes, as his head bone's local offset
		const NiTransform& H = r.head->world;
		const NiPoint3 fy = r.axesOk ? r.fy : norm(H.rotate * NiPoint3(0, 1, 0)), fz = r.axesOk ? r.fz : norm(H.rotate * NiPoint3(0, 0, 1));
		const NiPoint3 offWorld = (fz * -cfg.teethDown + fy * -cfg.teethBack) * r.teethK;
		NiPoint3 off = H.rotate.Transpose() * offWorld;
		if (H.scale > 1e-6f)
			off = off * (1.0f / H.scale);
		r.teethNode->local.translate = off;
		r.teethNode->world = H * r.teethNode->local;
	}

	// 0.4.0: TNG's sizes, asked through its Papyrus functions (TNG_PapyrusUtil): the player's size category, and the scale
	// of each of the five categories as set in TNG's MCM
	std::mutex            g_tngLock;
	DeepFit::TngSizes     g_tng;
	std::atomic<bool>     g_tngAsk{ true };

	class PapyrusResult : public BSScript::IStackCallbackFunctor
	{
	public:
		explicit PapyrusResult(std::function<void(const BSScript::Variable&)> a_f) : f(std::move(a_f)) {}
		void operator()(BSScript::Variable a_result) override { if (f) f(a_result); }
		void SetObject(const BSTSmartPointer<BSScript::Object>&) override {}
		std::function<void(const BSScript::Variable&)> f;
	};

	// 0.6.9k: TNG's size category for one partner (once each; -1 if TNG has none for him)
	// 1.1.1: TNG's Papyrus functions only when they are really there, with the arguments DeepFit sends: a save loading,
	// or a TNG whose TNG_PapyrusUtil has no such function (or other arguments), crashed the game inside the VM
	// ("askTng" in a crash log on loading a save)
	// 1.1.1: a Papyrus global function DeepFit calls, only when it is really there with that many arguments. Calling one a
	// mod does not have (TNG missing, an older MFEE without RegisterNewMorphData...) crashed the game inside its script
	// machine (SkyrimSE.exe+125AC81 - askTng, mfeeRegister in crash logs). Known answers are kept; "not there" is looked
	// at again now and then (a script can load later)
	int scriptFunc(const char* cls, const char* name, std::uint32_t nargs, int argKind)   // argKind 1: an Actor first, 2: an Int first
	{
		static std::unordered_map<std::string, std::pair<int, double>> known;
		const std::string key = std::string(cls) + "." + name;
		if (auto it = known.find(key); it != known.end() && (it->second.first == 1 || g_clock - it->second.second < 30.0))
			return it->second.first;
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm)
			return -1;
		int ok = 0;
		BSTSmartPointer<BSScript::ObjectTypeInfo> info;
		// 1.1.2: the "no load" look-up only finds a script something has already used - MFEE's script is used by DeepFit
		// alone, so it was never loaded yet, "not found" for good, and no mouth morph was sent at all. Load it like the call
		// itself would (a script that isn't installed still just answers "not there")
		bool have = vm->GetScriptObjectTypeNoLoad1(BSFixedString(cls), info) && info;
		if (!have)
			have = vm->GetScriptObjectType1(BSFixedString(cls), info) && info;
		if (have) {
			auto* f = info->GetGlobalFuncIter();
			for (std::uint32_t i = 0; f && i < info->GetNumGlobalFuncs(); ++i) {
				auto* fn = f[i].func.get();
				if (!fn || !fn->GetName().c_str() || _stricmp(fn->GetName().c_str(), name) != 0)
					continue;
				ok = fn->GetParamCount() == nargs ? 1 : 0;
				if (ok && argKind && nargs > 0) {
					BSFixedString pn;
					BSScript::TypeInfo pt;
					fn->GetParam(0, pn, pt);
					ok = (argKind == 1 ? pt.IsObject() : pt.IsInt()) ? 1 : 0;
				}
				break;
			}
		}
		const auto it = known.find(key);
		if (it == known.end() || it->second.first != ok)
			logs::info("DeepFit: {} ({} argument(s)) {}", key, nargs, ok ? "found" : "not found (that mod is not installed, or another version) - not called");
		known[key] = { ok, g_clock };
		return ok;
	}
	int tngFunc(const char* name, bool actorArg) { return scriptFunc("TNG_PapyrusUtil", name, 1, actorArg ? 1 : 2); }
	bool gameSettled();
	bool tngReady()
	{
		static int ok[2] = { -1, -1 };   // GetActorSize(Actor), GetFloatValue(int)
		// (1.1.1: and only well after a save or new game has finished loading - the scripts' own start-up done - not at
		// the main menu, and not before any game is loaded at all)
		if (g_gameLoading.load() || g_loadedAt < -1e8 || !gameSettled() || g_clock - g_loadedAt < 15.0 || g_clock - g_loadScreenAt < 5.0)
			return false;   // (1.1.1: and 5 s after any loading screen - a door, fast travel)
		auto* pc = PlayerCharacter::GetSingleton();
		if (!pc || !pc->Get3D(false))
			return false;
		for (int k = 0; k < 2; ++k)
			if (ok[k] < 0) {
				ok[k] = tngFunc(k ? "GetFloatValue" : "GetActorSize", k == 0);
				if (ok[k] >= 0)
					logs::info("DeepFit: TNG's {} {}", k ? "GetFloatValue(Int)" : "GetActorSize(Actor)", ok[k] ? "found - sizes from TNG" : "not found (TNG not installed, or another version) - not asked");
			}
		return ok[0] == 1;
	}
	bool tngFloatsOk()
	{
		return tngReady() && tngFunc("GetFloatValue", false) == 1;
	}
	void askGiverSize(FormID giver)
	{
		{
			std::lock_guard lk(g_sizeLock);
			if (g_giverSize.contains(giver))
				return;
			g_giverSize[giver] = -2;
		}
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		auto* a = TESForm::LookupByID<Actor>(giver);
		if (!vm || !a || !tngReady()) {   // (1.1.1)
			std::lock_guard lk(g_sizeLock);
			g_giverSize[giver] = -1;
			return;
		}
		BSTSmartPointer<BSScript::IStackCallbackFunctor> cb(new PapyrusResult([giver](const BSScript::Variable& v) {
			std::lock_guard lk(g_sizeLock);
			const int s = v.IsInt() ? v.GetSInt() : -1;
			g_giverSize[giver] = (s >= 0 && s <= 4) ? s : -1;
		}));
		vm->DispatchStaticCall("TNG_PapyrusUtil", "GetActorSize", MakeFunctionArguments(static_cast<Actor*>(a)), cb);
	}
	// 1.2.16z: MFEE's SetExpressionByNameEx called straight from C++ - not queued through Papyrus (the game's script machine
	// is often busy: each mouth shape arrived a frame or several late, and with MFEE's own blend the jaw opened 0.15-0.25 s
	// after the lip bones had moved for it - the lower lip clipped into the shaft on each stroke in). MFEE has no C++
	// interface of its own, so its registered Papyrus function is called directly: found in the script machine as the
	// game registered it, checked to be MFEE's native function with the four arguments DeepFit sends (Actor, String, Int,
	// Int), and called through the callback it was registered with. Anything not as expected: back to Papyrus, as before
	static_assert(sizeof(RE::BSScript::NF_util::NativeFunctionBase) == 0x50);
	const std::function<MfeeSetFn>* mfeeDirect()
	{
		static int                                         state = 0;   // 0 not looked, 1 ok, -1 not usable
		static BSTSmartPointer<BSScript::IFunction>        keep;
		static const std::function<MfeeSetFn>*             stub = nullptr;
		if (!Config::get().mfeeDirect)
			return nullptr;
		if (state != 0)
			return state == 1 ? stub : nullptr;
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm)
			return nullptr;
		state = -1;
		BSTSmartPointer<BSScript::ObjectTypeInfo> info;
		if (!(vm->GetScriptObjectTypeNoLoad1(BSFixedString("MuFacialExpressionExtended"), info) && info) &&
			!(vm->GetScriptObjectType1(BSFixedString("MuFacialExpressionExtended"), info) && info)) {
			logs::info("DeepFit: MFEE's script not found - its shapes go through Papyrus");
			return nullptr;
		}
		auto* f = info->GetGlobalFuncIter();
		for (std::uint32_t i = 0; f && i < info->GetNumGlobalFuncs(); ++i) {
			auto* fn = f[i].func.get();
			if (!fn || !fn->GetName().c_str() || _stricmp(fn->GetName().c_str(), "SetExpressionByNameEx") != 0)
				continue;
			bool ok = fn->GetIsNative() && fn->GetParamCount() == 4;
			if (ok) {
				BSFixedString pn;
				BSScript::TypeInfo pt[4];
				for (std::uint32_t k = 0; k < 4; ++k) fn->GetParam(k, pn, pt[k]);
				ok = pt[0].IsObject() && pt[1].IsString() && pt[2].IsInt() && pt[3].IsInt() && fn->GetReturnType().IsNoneObject();
			}
			auto* nb = static_cast<BSScript::NF_util::NativeFunctionBase*>(fn);
			if (ok && nb->HasStub()) {
				keep.reset(fn);
				stub = reinterpret_cast<const std::function<MfeeSetFn>*>(reinterpret_cast<const std::byte*>(fn) + sizeof(BSScript::NF_util::NativeFunctionBase));
				ok = static_cast<bool>(*stub);
			} else
				ok = false;
			state = ok ? 1 : -1;
			logs::info("DeepFit: MFEE's SetExpressionByNameEx {}", ok ? "called directly (not through Papyrus) - the mouth's shapes arrive the same frame" : "not as expected - its shapes go through Papyrus");
			break;
		}
		return state == 1 ? stub : nullptr;
	}
	void mfeeSet(BSScript::Internal::VirtualMachine* vm, Actor* act, const char* name, std::int32_t v, std::int32_t lerp)
	{
		if (auto* d = mfeeDirect()) {
			(*d)(nullptr, act, BSFixedString(name), v, lerp);
			return;
		}
		BSTSmartPointer<BSScript::IStackCallbackFunctor> cb;
		auto* args = MakeFunctionArguments(static_cast<Actor*>(act), BSFixedString(name), static_cast<std::int32_t>(v), static_cast<std::int32_t>(lerp));
		vm->DispatchStaticCall("MuFacialExpressionExtended", "SetExpressionByNameEx", args, cb);
	}

	// 1.2.16z: what kind of oral his OStim scene is - OActor.GetThreadID, then OThread.GetScene, then OMetadata.GetActionTypes
	// (Papyrus, answered later): "deepthroating", "blowjob", or licking / rubbing on his face. Asked every 2 s while he is in a
	// scene; a SexLab scene (or no OStim) stays "not known" and nothing changes
	void askSceneKind(Receiver& r, Actor* act)
	{
		{
			std::lock_guard lk(g_kindLock);
			if (auto it = g_kindOf.find(act->GetFormID()); it != g_kindOf.end())
				r.sceneKind = it->second;
		}
		// 1.2.16z: asked when he enters a scene and after each OStim scene change (its mod event) - not every few seconds. A
		// moment after the change, so OStim has the new scene in place
		const int gen = g_sceneGen.load(std::memory_order_relaxed);
		if (!Config::get().sceneKinds || gen == r.sceneGen)
			return;
		if (r.sceneGen >= 0) {   // (a scene change: a moment's wait, so OStim has the new scene in place)
			if (r.sceneAskAt < 0.0) { r.sceneAskAt = g_clock; return; }
			if (g_clock - r.sceneAskAt < 0.3) return;
		}
		r.sceneGen = gen;
		r.sceneAskAt = -1e9;
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm || scriptFunc("OActor", "GetThreadID", 1, 1) != 1 || scriptFunc("OThread", "GetScene", 1, 2) != 1 || scriptFunc("OMetadata", "GetActionTypes", 1) != 1)
			return;
		const FormID id = act->GetFormID();
		BSTSmartPointer<BSScript::IStackCallbackFunctor> cb(new PapyrusResult([id](const BSScript::Variable& v) {
			const int tid = v.IsInt() ? v.GetSInt() : -1;
			{
				std::lock_guard lk(g_kindLock);
				g_threadOf[id] = tid;
			}
			auto* vm2 = BSScript::Internal::VirtualMachine::GetSingleton();
			if (tid < 0 || !vm2) {
				std::lock_guard lk(g_kindLock);
				g_kindOf[id] = 0;
				return;
			}
			BSTSmartPointer<BSScript::IStackCallbackFunctor> cb2(new PapyrusResult([id](const BSScript::Variable& v2) {
				const std::string scene = v2.IsString() ? std::string(v2.GetString()) : std::string();
				auto* vm3 = BSScript::Internal::VirtualMachine::GetSingleton();
				if (scene.empty() || !vm3)
					return;
				BSTSmartPointer<BSScript::IStackCallbackFunctor> cb3(new PapyrusResult([id, scene](const BSScript::Variable& v3) {
					int kind = 0;
					if (v3.IsArray())
						if (auto arr = v3.GetArray())
							for (auto& e : *arr) {
								if (!e.IsString())
									continue;
								std::string t(e.GetString());
								for (auto& ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
								if (t == "deepthroating") kind = std::max(kind, 3);
								else if (t == "blowjob") kind = std::max(kind, 2);
								else if (t == "penilelicking" || t == "testicularlicking" || t == "rubbingpenisagainstface") kind = std::max(kind, 1);
							}
					std::lock_guard lk(g_kindLock);
					auto& was = g_kindOf[id];
					if (was != kind && Config::get().debugLog)
						logs::info("DeepFit: {:08X}'s scene {} - {}", id, scene, kind == 3 ? "deepthroating" : kind == 2 ? "blowjob" : kind == 1 ? "licking / on his face" : "no oral action of his");
					was = kind;
				}));
				vm3->DispatchStaticCall("OMetadata", "GetActionTypes", MakeFunctionArguments(BSFixedString(scene.c_str())), cb3);
			}));
			vm2->DispatchStaticCall("OThread", "GetScene", MakeFunctionArguments(static_cast<std::int32_t>(tid)), cb2);
		}));
		vm->DispatchStaticCall("OActor", "GetThreadID", MakeFunctionArguments(static_cast<Actor*>(act)), cb);
	}

	void askTng()
	{
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		auto* pc = PlayerCharacter::GetSingleton();
		if (!vm || !pc || !tngReady())
			return;
		{
			BSTSmartPointer<BSScript::IStackCallbackFunctor> cb(new PapyrusResult([](const BSScript::Variable& v) {
				if (!v.IsInt())
					return;
				std::lock_guard lk(g_tngLock);
				const int s = v.GetSInt();
				g_tng.mine = (s >= 0 && s <= 4) ? s : -1;
				g_tng.fromTng = true;
			}));
			auto* args = MakeFunctionArguments(static_cast<Actor*>(pc));
			vm->DispatchStaticCall("TNG_PapyrusUtil", "GetActorSize", args, cb);
		}
		for (int i = 0; tngFloatsOk() && i < 5; ++i) {
			BSTSmartPointer<BSScript::IStackCallbackFunctor> cb(new PapyrusResult([i](const BSScript::Variable& v) {
				if (!v.IsFloat())
					return;
				const float k = v.GetFloat();
				if (k > 0.05f && k < 5.0f) {
					std::lock_guard lk(g_tngLock);
					g_tng.scale[i] = k;
				}
			}));
			auto* args = MakeFunctionArguments(static_cast<std::int32_t>(i));
			vm->DispatchStaticCall("TNG_PapyrusUtil", "GetFloatValue", args, cb);
		}
	}

	// 0.4.0: the test schlong made visible - a plain round one, built from short pieces of DeepFit's own mesh (Data/meshes/
	// DeepFit\TestShaft.nif and TestShaftTip.nif) hung on the player's head, along his mouth
	NiPointer<NiNode>  g_testRoot, g_testSeg, g_testTip;
	std::vector<NiPointer<NiAVObject>> g_testPieces;
	NiPointer<NiAVObject> g_testTipPiece;
	bool               g_testLoadTried = false;

	void hideTestShaft()
	{
		if (g_testRoot && g_testRoot->parent)
			g_testRoot->parent->DetachChild(g_testRoot.get());
	}

	void updateTestShaft(Receiver& r)
	{
		const auto& pv = g_preview;
		if (!pv.on || !pv.show || !r.head) {
			hideTestShaft();
			return;
		}
		if (!g_testLoadTried) {
			g_testLoadTried = true;
			// 0.4.2: tried with and without "meshes\\" in front (the model database wants the full path), and the error said
			BSModelDB::DBTraits::ArgsType args{};
			auto load = [&](const char* name, NiPointer<NiNode>& out) {
				int e1 = -1, e2 = -1;
				for (const char* pre : { "meshes\\", "Meshes\\", "" }) {
					const std::string path = std::string(pre) + name;
					out.reset();
					const auto e = BSModelDB::Demand(path.c_str(), out, args);
					if (e == BSResource::ErrorCode::kNone && out)
						return true;
					(e1 < 0 ? e1 : e2) = static_cast<int>(e);
				}
				std::error_code ec;
				const bool      seen = std::filesystem::exists(std::string("Data/meshes/") + name, ec);
				logs::warn("DeepFit: the test schlong's mesh meshes\\{} did not load (errors {} / {}; 1 = the game cannot find the file - in MO2, refresh (F5) after files were added while it was open). The file is {}seen in Data\\meshes.", name, e1, e2, seen ? "" : "NOT ");
				return false;
			};
			NiPointer<NiNode> a, b;
			if (load("DeepFit\\TestShaft.nif", a) && load("DeepFit\\TestShaftTip.nif", b)) {
				g_testSeg = a;
				g_testTip = b;
				logs::info("DeepFit: the test schlong's meshes loaded");
			}
		}
		if (!g_testSeg || !g_testTip)
			return;
		auto* head = r.head->AsNode();
		if (!head)
			return;
		if (!g_testRoot) {
			g_testRoot = NiPointer<NiNode>(NiNode::Create(0));
			g_testRoot->name = "DeepFit TestShaft";
			g_testRoot->GetFlags().set(NiAVObject::Flag::kSelectiveUpdate, NiAVObject::Flag::kSelectiveUpdateTransforms,
				NiAVObject::Flag::kSelectiveUpdateController);   // 0.4.2: moves with his head every frame
			if (auto* t = static_cast<NiAVObject*>(g_testTip->Clone())) {
				g_testTipPiece = NiPointer<NiAVObject>(t);
				g_testRoot->AttachChild(t, true);
			}
		}
		if (g_testRoot->parent != head) {
			hideTestShaft();
			head->AttachChild(g_testRoot.get(), true);
		}
		// its frame: x his left, y into his mouth, z up, from the middle of his lips
		// (0.4.1: placed and angled as the test page says - the same as the points the lips fit)
		const NiPoint3 o0 = previewPlace(NiPoint3(0, 0, 0));
		auto toWorld = [&](const NiPoint3& f) { const NiPoint3 g = previewPlace(f) - o0; return r.fx * g.x + r.fy * g.y + r.fz * g.z; };
		const NiPoint3 ax = toWorld(NiPoint3(-1, 0, 0)), ay = toWorld(NiPoint3(0, -1, 0)), az = toWorld(NiPoint3(0, 0, 1));
		const NiPoint3 origin = r.mouthC + r.fx * o0.x + r.fy * o0.y + r.fz * o0.z;
		NiMatrix3      W;
		for (int i = 0; i < 3; ++i) {
			const float a[3] = { ax.x, ax.y, ax.z }, b[3] = { ay.x, ay.y, ay.z }, c[3] = { az.x, az.y, az.z };
			W.entry[i][0] = a[i];
			W.entry[i][1] = b[i];
			W.entry[i][2] = c[i];
		}
		const NiTransform& H = head->world;
		const float        inv = H.scale > 1e-6f ? 1.0f / H.scale : 1.0f;
		g_testRoot->local.rotate = H.rotate.Transpose() * W;
		g_testRoot->local.translate = (H.rotate.Transpose() * (origin - H.translate)) * inv;
		g_testRoot->local.scale = inv;
		// the pieces: from 3 units in front of his lips to the tip (a rounded end)
		const float rad = std::max(r.previewR, 0.2f), D = std::max(r.previewD, 0.5f);
		const float start = -3.0f, tipAt = std::max(D - rad, start);
		// pieces as long as they are thick, each as thick as the shape is there (0.4.1: a horse's flare and ring, a knot,
		// a bump show too)
		std::vector<std::pair<float, float>> at;   // where each piece starts, its thickness
		for (float y = start; y < tipAt - 0.05f && at.size() < 96;) {
			const float rr = rad * std::clamp(previewProfile(y + 0.5f * rad, D, r.previewShape), 0.3f, 3.0f);
			at.emplace_back(std::min(y, tipAt - rr), rr);
			y += std::max(rr * 0.8f, 0.1f);
		}
		const int need = std::max(static_cast<int>(at.size()), 1);
		while (static_cast<int>(g_testPieces.size()) < need) {
			auto* c = static_cast<NiAVObject*>(g_testSeg->Clone());
			if (!c)
				break;
			g_testPieces.emplace_back(c);
			g_testRoot->AttachChild(c, true);
		}
		for (int k = 0; k < static_cast<int>(g_testPieces.size()); ++k) {
			auto* p = g_testPieces[k].get();
			const bool use = k < need;
			p->SetAppCulled(!use);
			if (!use)
				continue;
			p->local = NiTransform();
			if (k < static_cast<int>(at.size())) {
				p->local.translate = NiPoint3(0.0f, at[k].first, 0.0f);
				p->local.scale = at[k].second;
			} else
				p->SetAppCulled(true);
		}
		if (g_testTipPiece) {
			g_testTipPiece->local = NiTransform();
			g_testTipPiece->local.translate = NiPoint3(0.0f, tipAt, 0.0f);
			g_testTipPiece->local.scale = rad * std::clamp(previewProfile(tipAt, D, r.previewShape), 0.3f, 3.0f);
		}
		NiUpdateData ud{};
		g_testRoot->Update(ud);
	}

	// 0.4.1: the test page tilts the player's head back (chin up) so his throat is easier to see.
	// 0.4.2: done in the game's own animation update, right after it poses him (DeepFit's frame task ran at another point
	// of the frame, so some frames were drawn with the tilt and some without - his head jittered up and down)
	std::atomic<float> g_tiltDeg{ 0.0f };

	void tiltNow(Actor* a, float deg)
	{
		auto* root = a ? a->Get3D(false) : nullptr;
		auto* h = root ? root->GetObjectByName("NPC Head [Head]") : nullptr;
		auto* par = h ? h->parent : nullptr;
		if (!par)
			return;
		const NiMatrix3 world = par->world.rotate * h->local.rotate;
		NiPoint3        u(world.entry[0][0], world.entry[1][0], world.entry[2][0]);   // his head's own right
		const float     lu = len(u);
		if (lu < 1e-4f)
			return;
		u = u * (1.0f / lu);
		const float a2 = deg * 0.01745329f, c = std::cos(a2), s = std::sin(a2), t = 1.0f - c;
		NiMatrix3   R;
		R.entry[0][0] = c + u.x * u.x * t;       R.entry[0][1] = u.x * u.y * t - u.z * s; R.entry[0][2] = u.x * u.z * t + u.y * s;
		R.entry[1][0] = u.y * u.x * t + u.z * s; R.entry[1][1] = c + u.y * u.y * t;       R.entry[1][2] = u.y * u.z * t - u.x * s;
		R.entry[2][0] = u.z * u.x * t - u.y * s; R.entry[2][1] = u.z * u.y * t + u.x * s; R.entry[2][2] = c + u.z * u.z * t;
		h->local.rotate = par->world.rotate.Transpose() * (R * world);
		NiUpdateData ud{};
		h->Update(ud);
	}

	// 1.2.16: his head turned so his mouth faces along the shaft. Some animations tip the head off the line PPA aims along
	// (Billyy's horse facefuck, stages 2-3: the shaft came down onto his nose and upper lip at a steep angle, while 4-5 went
	// straight in). The fitting works out how far (headAimFor), the animation update turns his neck and head by it, right
	// after the game poses him (as the test page's tilt) - a rotation about the same axis, shared between the two bones.
	struct HeadTurnNow
	{
		NiPoint3 rv{};          // rotation vector in his upper spine's (the neck's parent's) frame
		float    neck = 0.35f;  // share his neck takes
		double   at = -1e9;     // when the fitting last set it
	};
	std::mutex                                        g_headTurnLock;
	std::unordered_map<RE::FormID, HeadTurnNow>       g_headTurn;

	NiMatrix3 axisAngle(NiPoint3 u, float a)
	{
		const float c = std::cos(a), s = std::sin(a), t = 1.0f - c;
		NiMatrix3   R;
		R.entry[0][0] = c + u.x * u.x * t;       R.entry[0][1] = u.x * u.y * t - u.z * s; R.entry[0][2] = u.x * u.z * t + u.y * s;
		R.entry[1][0] = u.y * u.x * t + u.z * s; R.entry[1][1] = c + u.y * u.y * t;       R.entry[1][2] = u.y * u.z * t - u.x * s;
		R.entry[2][0] = u.z * u.x * t - u.y * s; R.entry[2][1] = u.z * u.y * t + u.x * s; R.entry[2][2] = c + u.z * u.z * t;
		return R;
	}

	// 1.2.16 (z30): the turn is put on top of the bone's pose AS THE ANIMATION LEFT IT, never on top of last frame's turn. In
	// OStim scenes the game does not set his neck and head bones again every frame, so turning what was there piled the turn
	// up frame after frame (his head went round a full 180). What was written is remembered: a bone still holding it was
	// not posed again, and gets its remembered pose plus this frame's turn; when the turn ends it is given its pose back.
	struct HeadWrite
	{
		NiMatrix3 baseH, wroteH, baseN, wroteN;
		bool      haveH = false, haveN = false;
		int       gen = 0;   // the reset count it was made under
		NiPoint3  rv{};      // z31: the turn written (his upper spine's frame) - the fitting takes it back off to see his pose
	};
	std::atomic<int>    g_headResetGen{ 0 };      // 1.2.16: "Put his head back" (the menu) / the safety stop
	std::atomic<double> g_headResetUntil{ -1e9 }; // ... no turning until then
	std::unordered_map<RE::FormID, HeadWrite> g_headWrite;   // (the animation update only - the main thread)
	std::recursive_mutex                      g_headWriteLock;
	std::atomic<bool>                         g_headTurnAny{ false };   // z51: any head turned or still to be put back (his face's update looks then)   // z51: (now also from his face's own update, which may run off the main thread)

	bool sameM(const NiMatrix3& a, const NiMatrix3& b)
	{
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j)
				if (std::fabs(a.entry[i][j] - b.entry[i][j]) > 1e-5f)
					return false;
		return true;
	}

	// the bone's pose this frame (the animation's), remembering it
	const NiMatrix3& poseOf(NiAVObject* n, NiMatrix3& base, const NiMatrix3& wrote, bool& have)
	{
		if (!have || !sameM(n->local.rotate, wrote))
			base = n->local.rotate;   // posed again (or first time): that is the animation's
		have = true;
		return base;
	}

	// give the bone its pose back if it still holds what was written
	// z53: a node's own world place again from its parent's - not its children's. Update() redid every child under his head
	// from its resting place too, and SMP's hair bones (it sets them itself) snapped back to rest each time: the hair jitter
	void refreshWorld(NiAVObject* n)
	{
		if (n && n->parent)
			n->world = n->parent->world * n->local;
	}

	void restorePose(NiAVObject* n, const NiMatrix3& base, const NiMatrix3& wrote, bool& have)
	{
		if (have && n && sameM(n->local.rotate, wrote)) {
			n->local.rotate = base;
			refreshWorld(n);
		}
		have = false;
	}

	// set a node to its pose turned by W (world frame) about its own origin
	void turnNodeWorld(NiAVObject* n, const NiMatrix3& pose, const NiMatrix3& W, NiMatrix3& wrote)
	{
		auto* par = n ? n->parent : nullptr;
		if (!par)
			return;
		const NiMatrix3& P = par->world.rotate;
		n->local.rotate = P.Transpose() * (W * (P * pose));
		wrote = n->local.rotate;
		refreshWorld(n);
	}

	void headTurnNow(Actor* a)
	{
		if (!a)
			return;
		std::lock_guard hwl(g_headWriteLock);
		const RE::FormID id = a->GetFormID();
		auto*            root = a->Get3D(false);
		auto*            h = root ? root->GetObjectByName("NPC Head [Head]") : nullptr;
		auto*            neck = h ? h->parent : nullptr;
		auto*            spine = neck ? neck->parent : nullptr;
		HeadTurnNow      t;
		bool             on = false;
		{
			std::lock_guard lk(g_headTurnLock);
			if (auto it = g_headTurn.find(id); it != g_headTurn.end()) {
				if (g_clock - it->second.at > 0.5)   // not set for a while (out of the fitting): let go
					g_headTurn.erase(it);
				else {
					t = it->second;
					on = true;
				}
			}
		}
		auto wit = g_headWrite.find(id);
		const int gen = g_headResetGen.load();
		if (wit != g_headWrite.end() && wit->second.gen != gen) {   // reset: his pose back whatever the bones hold now
			auto& w = wit->second;
			if (spine) {
				if (w.haveN) { neck->local.rotate = w.baseN; refreshWorld(neck); }
				if (w.haveH) { h->local.rotate = w.baseH; refreshWorld(h); }
			}
			g_headWrite.erase(wit);
			wit = g_headWrite.end();
			std::lock_guard lk(g_headTurnLock);
			g_headTurn.erase(id);
			on = false;
		}
		if (g_clock < g_headResetUntil.load())
			on = false;
		const float ang = on ? len(t.rv) : 0.0f;
		if (!spine || ang < 0.002f) {   // nothing to turn: his pose back, if a bone still holds the turn
			if (wit != g_headWrite.end()) {
				if (spine) {
					restorePose(neck, wit->second.baseN, wit->second.wroteN, wit->second.haveN);
					restorePose(h, wit->second.baseH, wit->second.wroteH, wit->second.haveH);
				}
				g_headWrite.erase(wit);
			}
			if (g_headWrite.empty()) {   // z51: (nothing turned or to put back: his face's update stops looking)
				std::lock_guard lk(g_headTurnLock);
				if (g_headTurn.empty())
					g_headTurnAny = false;
			}
			return;
		}
		auto& w = g_headWrite[id];
		w.gen = gen;
		w.rv = t.rv;
		NiPoint3 u = spine->world.rotate * (t.rv * (1.0f / ang));
		const float lu = len(u);
		if (lu < 1e-4f)
			return;
		u = u * (1.0f / lu);
		const float sn = std::clamp(t.neck, 0.0f, 1.0f);
		{   // neck first (the head hangs on it)
			const NiMatrix3 pose = poseOf(neck, w.baseN, w.wroteN, w.haveN);
			turnNodeWorld(neck, pose, axisAngle(u, ang * sn), w.wroteN);
		}
		{
			const NiMatrix3 pose = poseOf(h, w.baseH, w.wroteH, w.haveH);
			turnNodeWorld(h, pose, axisAngle(u, ang * (1.0f - sn)), w.wroteH);
		}
	}

	// ------------------------------------------------------------------ 0.5.0: beards follow the mouth
	// A beard is its own mesh, hung on the head bone only: it did not move with the lips DeepFit moves or the jaw it opens.
	// Each beard vertex is matched (once) to the nearest few points of the face under it, and every frame it is moved as
	// far as those face points are moved by DeepFit - its morphs (read from the same MFEE extension .tri files MFEE uses)
	// and its lip / jaw bones. Only DeepFit's own movement: the beard's own expressions and lip sync play as before.
	// A beard the game animates is a BSDynamicTriShape (its vertices on the CPU); a static beard (BSTriShape, no
	// expressions of its own) cannot be moved this way and is left alone (the menu says so).

	struct TriMorphs
	{
		std::uint32_t                                            nv = 0;
		std::unordered_map<std::string, std::vector<NiPoint3>>   d;   // DeepFit's morphs only: name -> delta per vertex at 100
		float                                                    squintLeft = 0.0f;   // 1.2.7: the most its SquintLeft moves a vertex
	};

	std::string lowerPath(std::string s)
	{
		for (auto& c : s) {
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (c == '/')
				c = '\\';
		}
		while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
			s.erase(s.begin());
		while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
			s.pop_back();
		if (s.rfind("meshes\\", 0) == 0)
			s = s.substr(7);
		return s;
	}

	// 0.5.2: a file as the game sees it - loose, or packed in a BSA (vanilla beards' .tri files are in Skyrim - Meshes)
	bool g_looseFilesOnly = false;   // 1.2.16d: at the plugin's load the game's file reader is not up yet - loose files only
	std::vector<char> readGameFile(const std::string& relToMeshes)
	{
		std::vector<char> out;
		if (g_looseFilesOnly) {
			std::ifstream in("Data\\meshes\\" + relToMeshes, std::ios::binary);
			if (in)
				out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			return out;
		}
		BSResourceNiBinaryStream st(("meshes\\" + relToMeshes).c_str());
		static char buf[65536];
		for (; st.good();) {   // (the last piece is short: how much came is told by where the stream now is)
			const std::uint32_t at = st.tell();
			const bool          full = st.read(buf, static_cast<std::uint32_t>(sizeof(buf)));
			const std::uint32_t n = std::min<std::uint32_t>(st.tell() - at, static_cast<std::uint32_t>(sizeof(buf)));
			out.insert(out.end(), buf, buf + n);
			if (!full || n == 0 || out.size() > (64u << 20))
				break;
		}
		if (out.empty()) {   // a loose file the plain way, if the game's reader gave nothing
			std::ifstream in("Data\\meshes\\" + relToMeshes, std::ios::binary);
			if (in)
				out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		}
		return out;
	}

	// 0.6.0: a .tri file's own vertices (the mesh with no expression / morph on it)
	std::vector<NiPoint3> triBase(const std::string& rel)
	{
		std::vector<NiPoint3> out;
		std::vector<char>     b = readGameFile(lowerPath(rel));
		if (b.size() < 64 || std::memcmp(b.data(), "FRTRI003", 8) != 0)
			return out;
		std::int32_t nv = 0;
		std::memcpy(&nv, b.data() + 8, 4);
		if (nv <= 0 || nv > 200000 || 64 + static_cast<std::size_t>(nv) * 12 > b.size())
			return out;
		out.resize(nv);
		for (std::int32_t i = 0; i < nv; ++i) {
			float f[3];
			std::memcpy(f, b.data() + 64 + static_cast<std::size_t>(i) * 12, 12);
			out[i] = NiPoint3(f[0], f[1], f[2]);
		}
		return out;
	}

	// 0.6.2: a .tri's own vertices are not always where the mesh's are (KL's MaleHead.tri sits 120 units lower than the
	// head mesh: the beard was "over" none of his face and did not follow at all) - moved onto the mesh by how far most of
	// its vertices are from the mesh's (the median: the few an expression has moved do not count)
	void alignBase(std::vector<NiPoint3>& base, const std::vector<NiPoint3>& live)
	{
		if (base.size() != live.size() || base.empty())
			return;
		std::vector<float> d[3];
		for (std::size_t i = 0; i < base.size(); ++i) {
			d[0].push_back(live[i].x - base[i].x);
			d[1].push_back(live[i].y - base[i].y);
			d[2].push_back(live[i].z - base[i].z);
		}
		float m[3];
		for (int k = 0; k < 3; ++k) {
			std::nth_element(d[k].begin(), d[k].begin() + d[k].size() / 2, d[k].end());
			m[k] = d[k][d[k].size() / 2];
		}
		// 0.6.9o: only a real offset (KL's 120 units) - a few units is an expression on the mesh, not an offset. A beard
		// that is almost all whiskers and chin pieces moves mostly with his mouth: read while he talked or had his jaw
		// open, the median was his open jaw, the beard was taken as sitting lower, and whiskers rooted at his upper lip
		// were matched to his lower jaw (they dropped with the jaw and left the upper lip - "stuck")
		if (m[0] * m[0] + m[1] * m[1] + m[2] * m[2] < 10.0f * 10.0f)
			return;
		for (auto& p : base)
			p += NiPoint3(m[0], m[1], m[2]);
	}

	float triSquintLeft(const TriMorphs& t) { return t.squintLeft; }

	// a .tri file (FRTRI003): its morphs that DeepFit drives
	std::shared_ptr<TriMorphs> loadTri(const std::string& rel)
	{
		static std::unordered_map<std::string, std::shared_ptr<TriMorphs>> cache;
		const std::string key = lowerPath(rel);
		if (auto it = cache.find(key); it != cache.end())
			return it->second;
		auto& out = cache[key];
		std::vector<char> b = readGameFile(key);   // (0.5.2: loose or in a BSA)
		auto i32 = [&](std::size_t o) { std::int32_t v = 0; if (o + 4 <= b.size()) std::memcpy(&v, b.data() + o, 4); return v; };
		if (b.size() < 64 || std::memcmp(b.data(), "FRTRI003", 8) != 0)
			return out;
		const std::int32_t nv = i32(8), nt = i32(12), nuv = i32(28), fl = i32(32), nm = i32(36), nmv = i32(44);
		if (nv <= 0 || nv > 200000 || nm < 0 || nm > 4000)
			return out;
		std::size_t o = 64 + static_cast<std::size_t>(nv) * 12 + static_cast<std::size_t>(std::max(nmv, 0)) * 12 + static_cast<std::size_t>(std::max(nt, 0)) * 12;
		if (fl & 1)
			o += static_cast<std::size_t>(std::max(nuv, 0)) * 8 + static_cast<std::size_t>(std::max(nt, 0)) * 12;
		static const std::unordered_set<std::string> ours = [] {
			std::unordered_set<std::string> s;
			for (auto* n : kMorphNames)
				s.insert(n);
			return s;
		}();
		auto t = std::make_shared<TriMorphs>();
		t->nv = static_cast<std::uint32_t>(nv);
		for (std::int32_t m = 0; m < nm; ++m) {
			const std::int32_t l = i32(o);
			if (l <= 0 || l > 512 || o + 4 + l + 4 + static_cast<std::size_t>(nv) * 6 > b.size())
				break;
			std::string name(b.data() + o + 4, b.data() + o + 4 + l);
			while (!name.empty() && name.back() == '\0')
				name.pop_back();
			o += 4 + l;
			float k = 0.0f;
			std::memcpy(&k, b.data() + o, 4);
			o += 4;
			if (name == "SquintLeft")   // 1.2.7
				for (std::int32_t j = 0; j < nv; ++j) {
					std::int16_t q[3];
					std::memcpy(q, b.data() + o + static_cast<std::size_t>(j) * 6, 6);
					for (auto c : q)
						t->squintLeft = std::max(t->squintLeft, std::fabs(c * k));
				}
			if (ours.contains(name) || name.rfind("DFRig", 0) == 0) {   // (1.1: and a rigged head's rig morphs)
				auto& v = t->d[name];
				v.resize(nv);
				for (std::int32_t j = 0; j < nv; ++j) {
					std::int16_t s[3];
					std::memcpy(s, b.data() + o + static_cast<std::size_t>(j) * 6, 6);
					v[j] = NiPoint3(s[0] * k, s[1] * k, s[2] * k);
				}
			}
			o += static_cast<std::size_t>(nv) * 6;
		}
		out = t;
		return out;
	}

	// MFEE's ExtensionFile lines: a head's own .tri -> the .tri files that add morphs to it
	const std::unordered_map<std::string, std::vector<std::string>>& mfeeExtensions()
	{
		static std::unordered_map<std::string, std::vector<std::string>> map;
		static bool                                                     read = false;
		if (read)
			return map;
		read = true;
		std::error_code ec;
		for (auto& e : std::filesystem::directory_iterator("Data\\SKSE\\Plugins\\MuFacialExpressionExtended", ec)) {
			if (!e.is_regular_file(ec) || e.path().extension() != ".ini")
				continue;
			std::ifstream in(e.path());
			std::string   line;
			while (std::getline(in, line)) {
				const auto eq = line.find('=');
				if (eq == std::string::npos || lowerPath(line.substr(0, eq)) != "extensionfile")
					continue;
				const std::string rest = line.substr(eq + 1);
				const auto        comma = rest.find(',');
				if (comma == std::string::npos)
					continue;
				map[lowerPath(rest.substr(0, comma))].push_back(lowerPath(rest.substr(comma + 1)));
			}
		}
		return map;
	}

	// a mesh's point in his head bone's space, and its rotation / scale there (both meshes are skinned to that bone)
	bool headBind(BSGeometry* g, NiTransform& out)
	{
		auto* si = g ? g->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		if (!si || !si->skinData || !si->bones || !si->skinData->boneData)
			return false;
		const std::uint32_t nb = si->skinData->bones;
		for (std::uint32_t i = 0; i < nb; ++i)
			if (si->bones[i] && si->bones[i]->name == "NPC Head [Head]") {
				out = si->skinData->boneData[i].skinToBone;
				return true;
			}
		return false;
	}

	// a dynamic mesh's vertices as they are now (its CPU copy)
	bool dynVerts(BSGeometry* g, std::vector<NiPoint3>& out)
	{
		auto* d = g ? g->AsDynamicTriShape() : nullptr;
		if (!d)
			return false;
		auto& rd = d->GetDynamicTrishapeRuntimeData();
		if (!rd.dynamicData || rd.dataSize < 16)
			return false;
		BSSpinLockGuard lk(rd.lock);
		const std::uint32_t n = rd.dataSize / 16;
		const float*        v = static_cast<const float*>(rd.dynamicData);
		out.resize(n);
		for (std::uint32_t i = 0; i < n; ++i)
			out[i] = NiPoint3(v[i * 4], v[i * 4 + 1], v[i * 4 + 2]);
		return true;
	}

	void mfeeRegister(const std::string& base, const std::string& ext, Actor* act);   // (below)
	// the face mesh his lips are on, and its DeepFit morphs / bone weights - read once per face
	bool readHeadForBeards(Receiver& r, Actor* act, NiAVObject* root)
	{
		auto& hb = r.beardHead;
		hb = Receiver::BeardHead{};
		auto* base = act->GetActorBase();
		auto* hp = base ? base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace) : nullptr;
		if (!hp)
			return false;
		auto* o = root->GetObjectByName(hp->formEditorID);
		auto* g = o ? o->AsGeometry() : nullptr;
		if (!g || !headBind(g, hb.bind) || !dynVerts(g, hb.rest))
			return false;
		hb.geo = NiPointer<BSGeometry>(g);
		// 0.5.1: its expression .tri (MaleHead.tri - what MFEE's ExtensionFile lines name) is the head part's second one;
		// 0.5.0 looked only at the first (its race morphs, MaleHeadRaces.tri) and found none of DeepFit's morphs, so the
		// beard did not follow the jaw
		{
			auto& ext = mfeeExtensions();
			std::vector<std::string> files;
			for (auto mi : { BGSHeadPart::MorphIndex::kDefaultMorph, BGSHeadPart::MorphIndex::kRaceMorph, BGSHeadPart::MorphIndex::kChargenMorph }) {
				const char* tri = hp->morphs[mi].GetModel();
				if (!tri || !*tri)
					continue;
				if (hb.tri.empty())
					hb.tri = tri;
				files.push_back(lowerPath(tri));
				if (auto it = ext.find(lowerPath(tri)); it != ext.end())
					files.insert(files.end(), it->second.begin(), it->second.end());
			}
			// 1.2.4: a High Poly Head copy DeepFit added (its profile names its rig .tri): read from there too - MFEE's lines
			// were read at the game's start, before it was added - and handed to MFEE now (no restart), once per game
			if (r.profile >= 0 && r.profile < static_cast<int>(Heads::All().size()) && !hb.tri.empty()) {
				const auto& prof = Heads::All()[r.profile];
				if (!prof.rigTri.empty() && std::find(files.begin(), files.end(), lowerPath(prof.rigTri)) == files.end()) {
					files.push_back(lowerPath(prof.rigTri));
					static std::unordered_set<std::string> handed;
					if (handed.insert(lowerPath(hb.tri)).second) {
						logs::info("DeepFit: {} - its High Poly Head rig ({}) handed to MFEE now", hb.tri, prof.rigTri);
						mfeeRegister(hb.tri, prof.rigTri, act);
					}
				}
			}
			for (auto& f : files) {
				auto t = loadTri(f);
				if (!t || t->nv != hb.rest.size())
					continue;
				for (int m = 0; m < kMorphs; ++m)
					if (auto mi = t->d.find(kMorphNames[m]); mi != t->d.end() && hb.morph[m].empty())
						hb.morph[m] = mi->second;
				for (auto& [nm, dv] : t->d)   // 1.1
					if ((nm.rfind("DFRig", 0) == 0 || nm.rfind("DF_Ring", 0) == 0) && std::none_of(hb.rigMorph.begin(), hb.rigMorph.end(), [&](const auto& e) { return e.first == nm; }))
						hb.rigMorph.emplace_back(nm, dv);
			}
			std::sort(hb.rigMorph.begin(), hb.rigMorph.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		}
		// 0.6.0: the face as made (its .tri's vertices), not as it is when looked at - the mesh's vertices carry whatever
		// expression / open mouth he has at that moment (in a scene: his jaw open round the shaft), so the beard was matched
		// to a different face every time, and to the wrong part of it with his mouth open (beard pulled into his mouth)
		hb.base = hb.tri.empty() ? std::vector<NiPoint3>{} : triBase(hb.tri);
		if (hb.base.size() != hb.rest.size())
			hb.base = hb.rest;
		else
			alignBase(hb.base, hb.rest);   // 0.6.2
		// his DeepFit bones' weights on each face vertex (the skin's vertex data; bones numbered over the whole mesh or
		// within each partition - whichever puts the vertices on their own bones)
		auto* si = g->GetGeometryRuntimeData().skinInstance.get();
		auto* sd = si ? si->skinData.get() : nullptr;
		auto* sp = si ? si->skinPartition.get() : nullptr;
		if (!sd || !sp || sp->numPartitions == 0 || !si->bones || !sd->boneData)
			return true;
		const std::uint32_t nb = sd->bones;
		std::vector<int>    specOf(nb, -1);
		for (std::uint32_t b = 0; b < nb; ++b)
			for (int i = 0; i < r.nspecs(); ++i)
				if (r.bones[i].valid && si->bones[b] == r.bones[i].node.get())
					specOf[b] = i;
		auto& part = sp->partitions[0];
		if (!part.buffData || !part.buffData->rawVertexData || !(part.vertexDesc.GetFlags() & BSGraphics::Vertex::VF_SKINNED))
			return true;
		const std::uint32_t vSize = part.vertexDesc.GetSize();
		const std::uint32_t skinOff = part.vertexDesc.GetAttributeOffset(BSGraphics::Vertex::VA_SKINNING);
		const std::uint32_t nv = std::min<std::uint32_t>(sp->vertexCount, static_cast<std::uint32_t>(hb.rest.size()));
		std::vector<std::int16_t> partOf;
		if (sp->numPartitions > 1) {
			partOf.assign(sp->vertexCount, -1);
			for (std::uint32_t pi = 0; pi < sp->numPartitions; ++pi) {
				auto&                pp = sp->partitions[pi];
				const std::uint16_t* idx = (pp.buffData && pp.buffData->rawIndexData) ? pp.buffData->rawIndexData : pp.triList;
				if (!idx)
					continue;
				for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(pp.triangles) * 3u; ++t)
					if (idx[t] < sp->vertexCount && partOf[idx[t]] < 0)
						partOf[idx[t]] = static_cast<std::int16_t>(pi);
			}
		}
		auto boneOf = [&](std::uint32_t j, std::uint8_t raw, bool local) -> std::uint32_t {
			if (local && !partOf.empty() && partOf[j] >= 0) {
				auto& pp = sp->partitions[partOf[j]];
				return (pp.bones && raw < pp.numBones) ? pp.bones[raw] : 0xFFFFu;
			}
			return raw;
		};
		// which numbering: the median distance from each vertex to its main bone's rest place (mesh space)
		auto offBones = [&](bool local) {
			std::vector<float> dd;
			for (std::uint32_t j = 0; j < nv; j += std::max<std::uint32_t>(1, nv / 200)) {
				const std::uint8_t*  v = part.buffData->rawVertexData + static_cast<std::size_t>(j) * vSize;
				const std::uint16_t* hw = reinterpret_cast<const std::uint16_t*>(v + skinOff);
				const std::uint8_t*  bi = reinterpret_cast<const std::uint8_t*>(hw + 4);
				int                  kb = 0;
				for (int k = 1; k < 4; ++k)
					if (half2float(hw[k]) > half2float(hw[kb])) kb = k;
				const std::uint32_t b = boneOf(j, bi[kb], local);
				if (b >= nb)
					continue;
				const NiTransform inv = sd->boneData[b].skinToBone.Invert();
				dd.push_back(len(hb.rest[j] - inv.translate));
			}
			if (dd.empty())
				return 1e9f;
			std::nth_element(dd.begin(), dd.begin() + dd.size() / 2, dd.end());
			return dd[dd.size() / 2];
		};
		const bool local = !partOf.empty() && offBones(true) < offBones(false) * 0.7f;
		hb.bw.assign(nv, {});
		int weighted = 0;
		for (std::uint32_t j = 0; j < nv; ++j) {
			const std::uint8_t*  v = part.buffData->rawVertexData + static_cast<std::size_t>(j) * vSize;
			const std::uint16_t* hw = reinterpret_cast<const std::uint16_t*>(v + skinOff);
			const std::uint8_t*  bi = reinterpret_cast<const std::uint8_t*>(hw + 4);
			float                tot = 0.0f;
			for (int k = 0; k < 4; ++k)
				tot += std::max(half2float(hw[k]), 0.0f);
			if (tot <= 0.0f)
				continue;
			auto& e = hb.bw[j];
			for (int k = 0; k < 4; ++k) {
				const float         w = std::max(half2float(hw[k]), 0.0f) / tot;
				const std::uint32_t b = boneOf(j, bi[k], local);
				if (w > 0.001f && b < nb && specOf[b] >= 0) {
					e.spec[e.n] = static_cast<std::int8_t>(specOf[b]);
					e.w[e.n] = w;
					++e.n;
				}
			}
			if (e.n)
				++weighted;
		}
		hb.weighted = weighted;
		if (Config::get().debugLog)
			logs::info("DeepFit: beards - {:08X}'s face {} ({} vertices): {} DeepFit morphs found in its .tri files ({}), {} vertices on DeepFit's bones",
				act->GetFormID(), g->name.c_str() ? g->name.c_str() : "?", hb.rest.size(),
				std::count_if(std::begin(hb.morph), std::end(hb.morph), [](auto& v) { return !v.empty(); }), hb.tri, weighted);
		return true;
	}

	// 0.5.2: the beard is moved by MFEE, together with his face. 0.5.0/0.5.1 wrote the moved beard into its vertices every
	// frame, but the game put its own back after that every frame (the log: "rewrote it" on every other update), so it never
	// showed. Now each beard gets an MFEE extension .tri of its own - DeepFit's morphs as the face under each beard point
	// moves with them - and an ExtensionFile line in DeepFit_Beards.ini. MFEE reads its ini when the game starts: a beard
	// DeepFit has not seen before follows the mouth from the next game start on.
	constexpr const char* kBeardIni = "Data\\SKSE\\Plugins\\MuFacialExpressionExtended\\DeepFit_Beards.ini";


	// the beards MFEE was told about when the game started (read once, before DeepFit adds any)
	const std::unordered_set<std::string>& beardsAtStart()
	{
		static std::unordered_set<std::string> s;
		static bool                            read = false;
		if (!read) {
			read = true;
			std::ifstream in(kBeardIni);
			std::string   line;
			while (std::getline(in, line)) {
				const auto eq = line.find('='), comma = line.find(',');
				if (eq != std::string::npos && comma != std::string::npos && comma > eq && lowerPath(line.substr(0, eq)) == "extensionfile")
					s.insert(lowerPath(line.substr(eq + 1, comma - eq - 1)));
			}
		}
		return s;
	}

	// 1.2.16z: the faces whose line already named their lip ring file when the game started (MFEE has its shapes), and the
	// files MFEE took while the game runs - the ring only takes over his lips once MFEE has its shapes (before, his lip bones
	// stood down with nothing moving his lips: the mouth stayed shut round the shaft)
	const std::unordered_set<std::string>& ringsAtStart()
	{
		static std::unordered_set<std::string> s;
		static bool                            read = false;
		if (!read) {
			read = true;
			std::ifstream in(kBeardIni);
			std::string   line;
			while (std::getline(in, line)) {
				const auto eq = line.find('='), comma = line.find(',');
				if (eq != std::string::npos && comma != std::string::npos && comma > eq && lowerPath(line.substr(0, eq)) == "extensionfile" &&
					(lowerPath(line.substr(comma + 1)).find("generated\\liprings\\") != std::string::npos || lowerPath(line.substr(comma + 1)).find("generated\\mawrings\\") != std::string::npos))
					s.insert(lowerPath(line.substr(eq + 1, comma - eq - 1)));
			}
		}
		return s;
	}
	std::mutex                      g_takenLock;
	std::unordered_set<std::string> g_mfeeTaken;   // (extension files, lower case)
	bool mawRingLive(const std::string& mawTri, const std::string& mawExt)
	{
		if (mawTri.empty() || mawExt.empty())
			return false;
		if (ringsAtStart().contains(mawTri))
			return true;
		std::lock_guard lk(g_takenLock);
		return g_mfeeTaken.contains(lowerPath(mawExt));
	}
	bool ringLive(const std::string& tri)
	{
		if (ringsAtStart().contains(tri))
			return true;
		std::lock_guard lk(g_takenLock);
		return g_mfeeTaken.contains(lowerPath("DeepFit\\Generated\\LipRings\\" + lipShapesName(tri)));
	}

	// DeepFit_Beards.ini: the line for this beard's .tri put in (or taken out)
	void beardIniLine(const std::string& baseTri, const std::string& ourTri, bool want)
	{
		std::vector<std::string> lines;
		{
			std::ifstream in(kBeardIni);
			std::string   line;
			while (std::getline(in, line)) {
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				lines.push_back(line);
			}
		}
		const std::string key = lowerPath(baseTri);
		bool              has = false, changed = false;
		for (auto it = lines.begin(); it != lines.end();) {
			const auto eq = it->find('='), comma = it->find(',');
			const bool ours = eq != std::string::npos && comma != std::string::npos && comma > eq && lowerPath(it->substr(eq + 1, comma - eq - 1)) == key;
			if (ours && !want) {
				it = lines.erase(it);
				changed = true;
				continue;
			}
			has |= ours;
			++it;
		}
		if (want && !has) {
			if (lines.empty())
				lines.push_back("; DeepFit 0.5.2: beards follow the mouth - written by DeepFit (one line per beard it has seen)");
			lines.push_back("ExtensionFile = " + baseTri + ", " + ourTri);
			changed = true;
		}
		if (!changed)
			return;
		std::error_code ec;
		std::filesystem::create_directories(std::filesystem::path(kBeardIni).parent_path(), ec);
		std::ofstream out(kBeardIni, std::ios::binary | std::ios::trunc);
		for (auto& l : lines)
			out << l << "\r\n";
	}

	// 1.2.14: his face's other parts (brows, lashes, eyes, scars, hair lines...) guarded against MFEE's "by vertex count": a part
	// with none of DeepFit's morphs took them from any .tri with its vertex count - COR's brows (141 vertices) took the game
	// mouth's PPA_JawWide and were dragged down over his eyes. Each such part gets a guard .tri (its own shape, DeepFit's
	// morphs all zero), handed to MFEE now and listed in DeepFit_Beards.ini for the next game start
	bool staticVerts(BSGeometry* g, std::vector<NiPoint3>& out, std::vector<std::uint16_t>& tris, std::vector<float>& uv);   // (below)
	constexpr const char* kStaticListPath = "Data/SKSE/Plugins/DeepFit/StaticBeards.txt";   // (kStaticList, below - the parts named their own .tri at the game's start)
	// 1.2.16c: a part with no .tri of its own (custom follower eyes, a tester's CS Visions ones) took DeepFit's mouth morphs
	// through MFEE's "by vertex count" - her irises were smeared out sideways with the corners. It gets a guard of its own: a
	// .tri made from its mesh with DeepFit's morphs all zero, named in the head part from the next game start (as a static
	// beard's: the game cannot open a file made while it runs under MO2)
	void guardNoTri(BGSHeadPart* hp, Actor* act, const std::vector<std::string>& names)
	{
		static std::unordered_set<const BGSHeadPart*> done;
		if (!hp || !act || !done.insert(hp).second)
			return;
		const auto type = hp->type.get();
		if (type != BGSHeadPart::HeadPartType::kEyes && type != BGSHeadPart::HeadPartType::kEyebrows && type != BGSHeadPart::HeadPartType::kMisc &&
			type != BGSHeadPart::HeadPartType::kScar)
			return;   // (hair is left alone - its physics)
		const char* edid = hp->formEditorID.c_str();
		auto*       root = act->Get3D(false);
		auto*       o = (root && edid && *edid) ? root->GetObjectByName(hp->formEditorID) : nullptr;
		auto*       g = o ? o->AsGeometry() : nullptr;
		std::vector<NiPoint3>      pts;
		std::vector<std::uint16_t> tris;
		std::vector<float>         uv;
		if (!g || !staticVerts(g, pts, tris, uv)) {
			if (Config::get().debugLog)
				logs::info("DeepFit: guard - {} has no .tri and its mesh could not be read - not guarded", edid && *edid ? edid : "?");
			return;
		}
		std::string n = edid;
		for (auto& c : n)
			if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
				c = '_';
		const std::string  rel = "DeepFit\\Guards\\NoTri\\" + n + ".tri";
		const std::int32_t nv = static_cast<std::int32_t>(pts.size()), nt = static_cast<std::int32_t>(tris.size() / 3), nm = static_cast<std::int32_t>(names.size());
		std::vector<char>  out(64, 0);
		std::memcpy(out.data(), "FRTRI003", 8);
		const std::int32_t hdr[10] = { nv, nt, 0, 0, 0, nv, 1, nm, 0, 0 };
		std::memcpy(out.data() + 8, hdr, sizeof(hdr));
		auto put = [&](const void* q, std::size_t sz) { out.insert(out.end(), static_cast<const char*>(q), static_cast<const char*>(q) + sz); };
		for (auto& q : pts) {
			const float f[3] = { q.x, q.y, q.z };
			put(f, 12);
		}
		for (auto t : tris) {
			const std::int32_t q = t;
			put(&q, 4);
		}
		put(uv.data(), uv.size() * sizeof(float));
		for (auto t : tris) {
			const std::int32_t q = t;
			put(&q, 4);
		}
		const float             k = 1e-6f;
		const std::vector<char> zeros(static_cast<std::size_t>(nv) * 6, 0);
		for (auto& name : names) {
			const std::string  nb = name + '\0';
			const std::int32_t l = static_cast<std::int32_t>(nb.size());
			put(&l, 4);
			put(nb.data(), nb.size());
			put(&k, 4);
			put(zeros.data(), zeros.size());
		}
		const std::filesystem::path path = std::filesystem::path("Data\\meshes") / rel;
		std::error_code             ec;
		std::filesystem::create_directories(path.parent_path(), ec);
		{
			std::ofstream f(path, std::ios::binary | std::ios::trunc);
			f.write(out.data(), static_cast<std::streamsize>(out.size()));
		}
		auto* file = hp->GetFile(0);
		if (!file)
			return;
		const std::string key = std::format("{}|{:X}", file->GetFilename(), hp->GetLocalFormID());
		bool              listed = false;
		{
			std::ifstream in(kStaticListPath);
			std::string   line;
			while (std::getline(in, line))
				listed |= line.rfind(key + "=", 0) == 0;
		}
		if (!listed) {
			std::filesystem::create_directories(std::filesystem::path(kStaticListPath).parent_path(), ec);
			std::ofstream f(kStaticListPath, std::ios::app);
			f << key << "=" << rel << "\n";
		}
		if (Config::get().debugLog)
			logs::info("DeepFit: guard - {} has no .tri of its own: a guard made from its mesh ({} vertices){}", edid, nv,
				listed ? " (named at the game's start)" : " - it takes effect from the next game start");
	}

	void guardFaceParts(Receiver& r, Actor* act)
	{
		if (r.guarded || !act)
			return;
		r.guarded = true;
		auto* base = act->GetActorBase();
		if (!base || !base->headParts)
			return;
		static std::unordered_set<std::string> done;   // (each .tri once a game)
		static const std::vector<std::string> names(std::begin(kMorphNames), std::end(kMorphNames));
		std::vector<BGSHeadPart*> parts;
		for (std::uint8_t i = 0; i < base->numHeadParts; ++i)
			if (auto* hp = base->headParts[i]) {
				parts.push_back(hp);
				for (auto* x : hp->extraParts)
					if (x)
						parts.push_back(x);
			}
		for (auto* hp : parts) {
			const auto type = hp->type.get();
			if (type == BGSHeadPart::HeadPartType::kFace || type == BGSHeadPart::HeadPartType::kFacialHair)
				continue;
			const char* t = hp->morphs[RE::BGSHeadPart::MorphIndex::kDefaultMorph].GetModel();
			if (!t || !*t) {
				guardNoTri(hp, act, names);   // 1.2.16c
				continue;
			}
			const std::string tri = lowerPath(t);
			if (tri.find("mouth") != std::string::npos || tri.find("deepfit") != std::string::npos || tri.find("beard") != std::string::npos)
				continue;   // (his mouth and DeepFit's own parts take DeepFit's morphs; beards are handled as beards)
			if (!done.insert(tri).second)
				continue;
			std::string safe = tri;
			for (auto& c : safe)
				if (c == '\\' || c == '/' || c == ' ' || c == ',' || c == ':')
					c = '_';
			const std::string ext = "DeepFit\\Guards\\" + safe;
			if (!DeepFit::WriteGuardTri(tri, ext, names)) {
				if (Config::get().debugLog)
					logs::info("DeepFit: guard - {} could not be read", tri);
				continue;
			}
			beardIniLine(tri, ext, true);
			const bool atStart = beardsAtStart().contains(lowerPath(tri));
			if (!atStart)
				mfeeRegister(tri, ext, act);
			if (Config::get().debugLog)
				logs::info("DeepFit: guard - {} ({}) kept out of DeepFit's morphs{}", hp->formEditorID.c_str() ? hp->formEditorID.c_str() : "?", tri,
					atStart ? " (already at the game's start)" : " - handed to MFEE now");
		}
	}

	void makeCornerPull(Receiver& r, Actor* act);   // 1.2.16 (below, with the .tri reading)
	void makeLipShapes(Receiver& r, Actor* act);    // 1.2.16 (below)
	void askSceneKind(Receiver& r, Actor* act);     // 1.2.16z (below)

	// the beard's own extension .tri: its expression .tri's vertices / triangles / UVs and DeepFit's morphs
	// 0.6.4: MFEE reads its extension files once, at the game's start - a beard's file made later is handed to it now
	// (its RegisterNewMorphData, then InitialMorphData on him so his face takes it), no restart
	std::unordered_map<std::string, std::size_t> g_beardGiven;   // each beard file handed to MFEE: its size + a light checksum
	bool g_beardForce = false;                                    // the Beards page's button: hand them over even if MFEE has them

	bool gameSettled();
	struct MfeePending
	{
		std::string base, ext;
		ActorHandle actor;
	};
	std::vector<MfeePending> g_mfeePending;   // 1.1.1: beard files waiting for the game to settle before MFEE is asked
	void mfeeRegister(const std::string& base, const std::string& ext, Actor* act)
	{
		auto* vm = BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm || !act)
			return;
		// 1.1.1: never while a save loads or right after (its scripts start up then), and only with an MFEE that has it
		if (!gameSettled()) {
			if (std::none_of(g_mfeePending.begin(), g_mfeePending.end(), [&](const MfeePending& p) { return p.ext == ext && p.base == base; }))
				g_mfeePending.push_back({ base, ext, act->GetHandle() });
			return;
		}
		if (scriptFunc("MuFacialExpressionExtended", "RegisterNewMorphData", 2) != 1)
			return;
		const ActorHandle h = act->GetHandle();
		const std::string what = ext;
		BSTSmartPointer<BSScript::IStackCallbackFunctor> cb(new PapyrusResult([h, what](const BSScript::Variable& v) {
			const bool ok = v.IsBool() && v.GetBool();
			if (ok) {
				std::lock_guard lk(g_takenLock);
				g_mfeeTaken.insert(lowerPath(what));
			}
			if (Config::get().debugLog)
				logs::info("DeepFit: beards - {} handed to MFEE now: {}", what, ok ? "taken" : "not taken (it follows from the next game start)");
			auto* vm2 = BSScript::Internal::VirtualMachine::GetSingleton();
			auto  a = h.get();
			if (!vm2 || !a)
				return;
			BSTSmartPointer<BSScript::IStackCallbackFunctor> none;
			if (scriptFunc("MuFacialExpressionExtended", "InitialMorphData", 1) == 1)
				vm2->DispatchStaticCall("MuFacialExpressionExtended", "InitialMorphData", MakeFunctionArguments(static_cast<Actor*>(a.get())), none);
		}));
		vm->DispatchStaticCall("MuFacialExpressionExtended", "RegisterNewMorphData", MakeFunctionArguments(BSFixedString(base.c_str()), BSFixedString(ext.c_str())), cb);
	}

	// 0.6.9g: a horn, tusk, hook or spike worn in the beard slot is solid: bent by the face under it, it warped (a jaw
	// hook folded in a scene). Each separate piece of such a part moves as one - turned and moved as the face under it
	// moves on the whole (a best fit over its vertices, weighted by how near the face each one is) - not bent vertex by vertex
	bool rigidPart(const BGSHeadPart* hp)
	{
		if (!hp)
			return false;
		std::string n = std::string(hp->GetModel() ? hp->GetModel() : "") + "|" + (hp->formEditorID.c_str() ? hp->formEditorID.c_str() : "") + "|" + (hp->GetFullName() ? hp->GetFullName() : "");
		for (auto& c : n)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		for (const char* w : { "horn", "tusk", "hook", "spike", "spine", "stud", "fang", "mandible", "antler", "piercing" })
			if (n.find(w) != std::string::npos)
				return true;
		return false;
	}
	struct RigidPieces
	{
		std::vector<int>      comp;   // each vertex's piece
		int                   n = 0;
		std::vector<NiPoint3> rest;
	};
	RigidPieces rigidPieces(const std::vector<NiPoint3>& rest, const std::vector<std::uint32_t>& tris)
	{
		RigidPieces      rp;
		const int        nv = static_cast<int>(rest.size());
		std::vector<int> up(nv);
		for (int i = 0; i < nv; ++i)
			up[i] = i;
		std::function<int(int)> root = [&](int x) { while (up[x] != x) x = up[x] = up[up[x]]; return x; };
		for (std::size_t t = 0; t + 2 < tris.size(); t += 3)
			for (int k = 0; k < 2; ++k)
				if (tris[t + k] < static_cast<std::uint32_t>(nv) && tris[t + k + 1] < static_cast<std::uint32_t>(nv))
					up[root(static_cast<int>(tris[t + k]))] = root(static_cast<int>(tris[t + k + 1]));
		// a seam (a UV or smoothing split) leaves two vertices at one place: both are one piece (split, each side of the seam
		// moved on its own and the horn folded there)
		std::unordered_map<std::uint64_t, int> at;
		for (int i = 0; i < nv; ++i) {
			auto q = [](float v) { return static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(v * 200.0f)) & 0x1FFFFF); };
			const std::uint64_t key = q(rest[i].x) | (q(rest[i].y) << 21) | (q(rest[i].z) << 42);
			const auto [it, fresh] = at.try_emplace(key, i);
			if (!fresh)
				up[root(i)] = root(it->second);
		}
		std::unordered_map<int, int> id;
		rp.comp.resize(nv);
		for (int i = 0; i < nv; ++i) {
			const int r0 = root(i);
			const int fresh = static_cast<int>(id.size());
			rp.comp[i] = id.try_emplace(r0, fresh).first->second;
		}
		rp.n = static_cast<int>(id.size());
		rp.rest = rest;
		return rp;
	}
	// d: each vertex's move for one morph; w: how much each vertex's own move counts (near the face = more)
	// 0.6.9n: each solid piece weighted to its own root - the part of it that grows out of the skin (its points nearest the
	// face), fading with distance along the piece. A whisker rooted at his upper lip that hangs down along his lower jaw was
	// fitted to the jaw skin it lies on (most of it) and dropped with the jaw, pulled off its root
	void rootWeights(const RigidPieces& rp, const std::vector<float>& dist, std::vector<float>& rw)
	{
		const int nv = static_cast<int>(rp.comp.size());
		if (nv == 0 || static_cast<int>(dist.size()) != nv || static_cast<int>(rw.size()) != nv)
			return;
		for (int c = 0; c < rp.n; ++c) {
			float mind = 1e30f;
			for (int i = 0; i < nv; ++i)
				if (rp.comp[i] == c)
					mind = std::min(mind, dist[i]);
			if (mind > 1e29f)
				continue;
			NiPoint3 a;
			float    k = 0.0f;
			for (int i = 0; i < nv; ++i)
				if (rp.comp[i] == c && dist[i] <= mind + 0.1f) {
					a += rp.rest[i];
					k += 1.0f;
				}
			if (k <= 0.0f)
				continue;
			a = a * (1.0f / k);
			float span = 0.0f;
			for (int i = 0; i < nv; ++i)
				if (rp.comp[i] == c)
					span = std::max(span, (rp.rest[i] - a).Length());
			const float fall = std::max(0.6f, span * 0.25f);   // the root quarter of the piece (at least 0.6)
			for (int i = 0; i < nv; ++i)
				if (rp.comp[i] == c)
					rw[i] *= std::exp(-(rp.rest[i] - a).Length() / fall);
		}
	}
	void rigidApply(const RigidPieces& rp, std::vector<NiPoint3>& d, const std::vector<float>& w, float follow = 1.0f)
	{
		const int nv = static_cast<int>(rp.comp.size());
		if (nv == 0 || static_cast<int>(d.size()) != nv)
			return;
		for (int c = 0; c < rp.n; ++c) {
			double sw = 0, cp[3]{}, cq[3]{};
			for (int i = 0; i < nv; ++i) {
				if (rp.comp[i] != c || w[i] <= 0.0f)
					continue;
				const double p[3] = { rp.rest[i].x, rp.rest[i].y, rp.rest[i].z }, q[3] = { p[0] + d[i].x, p[1] + d[i].y, p[2] + d[i].z };
				sw += w[i];
				for (int k = 0; k < 3; ++k) {
					cp[k] += w[i] * p[k];
					cq[k] += w[i] * q[k];
				}
			}
			if (sw <= 1e-9) {   // none of it near the face: it stays
				for (int i = 0; i < nv; ++i)
					if (rp.comp[i] == c)
						d[i] = NiPoint3();
				continue;
			}
			for (int k = 0; k < 3; ++k) {
				cp[k] /= sw;
				cq[k] /= sw;
			}
			double M[3][3]{};
			for (int i = 0; i < nv; ++i) {
				if (rp.comp[i] != c || w[i] <= 0.0f)
					continue;
				const double p[3] = { rp.rest[i].x - cp[0], rp.rest[i].y - cp[1], rp.rest[i].z - cp[2] };
				const double q[3] = { rp.rest[i].x + d[i].x - cq[0], rp.rest[i].y + d[i].y - cq[1], rp.rest[i].z + d[i].z - cq[2] };
				for (int a = 0; a < 3; ++a)
					for (int b2 = 0; b2 < 3; ++b2)
						M[a][b2] += w[i] * q[a] * p[b2];
			}
			// its turn: the rotation that best carries the piece onto where the face takes it (Horn's quaternion fit -
			// it holds for flat pieces too)
			double S[3][3];
			for (int a = 0; a < 3; ++a)
				for (int b2 = 0; b2 < 3; ++b2)
					S[a][b2] = M[b2][a];   // S[a][b] = sum p_a q_b
			const double N[4][4] = {
				{ S[0][0] + S[1][1] + S[2][2], S[1][2] - S[2][1], S[2][0] - S[0][2], S[0][1] - S[1][0] },
				{ S[1][2] - S[2][1], S[0][0] - S[1][1] - S[2][2], S[0][1] + S[1][0], S[2][0] + S[0][2] },
				{ S[2][0] - S[0][2], S[0][1] + S[1][0], -S[0][0] + S[1][1] - S[2][2], S[1][2] + S[2][1] },
				{ S[0][1] - S[1][0], S[2][0] + S[0][2], S[1][2] + S[2][1], -S[0][0] - S[1][1] + S[2][2] }
			};
			double shift = 0;
			for (int a = 0; a < 4; ++a)
				for (int b2 = 0; b2 < 4; ++b2)
					shift += std::fabs(N[a][b2]);
			double qv[4] = { 1, 0, 0, 0 };
			if (shift > 1e-12)
				for (int it = 0; it < 200; ++it) {   // the largest eigenvector, by repeated multiplying (shifted to be positive)
					double nq[4];
					for (int a = 0; a < 4; ++a) {
						nq[a] = shift * qv[a];
						for (int b2 = 0; b2 < 4; ++b2)
							nq[a] += N[a][b2] * qv[b2];
					}
					const double l = std::sqrt(nq[0] * nq[0] + nq[1] * nq[1] + nq[2] * nq[2] + nq[3] * nq[3]);
					if (l < 1e-30)
						break;
					for (int a = 0; a < 4; ++a)
						qv[a] = nq[a] / l;
				}
			// 0.6.9i: only half the turn - turned fully the horn twisted on its root and its open base showed
			if (qv[0] < 0)
				for (auto& q : qv)
					q = -q;
			{
				const double kTurn = 0.5;
				qv[0] = (1.0 - kTurn) + kTurn * qv[0];
				for (int a = 1; a < 4; ++a)
					qv[a] *= kTurn;
				const double l = std::sqrt(qv[0] * qv[0] + qv[1] * qv[1] + qv[2] * qv[2] + qv[3] * qv[3]);
				for (auto& q : qv)
					q /= l;
			}
			const double w0 = qv[0], x = qv[1], y = qv[2], z = qv[3];
			const double R[3][3] = {
				{ w0 * w0 + x * x - y * y - z * z, 2 * (x * y - w0 * z), 2 * (x * z + w0 * y) },
				{ 2 * (x * y + w0 * z), w0 * w0 - x * x + y * y - z * z, 2 * (y * z - w0 * x) },
				{ 2 * (x * z - w0 * y), 2 * (y * z + w0 * x), w0 * w0 - x * x - y * y + z * z }
			};
			for (int i = 0; i < nv; ++i) {
				if (rp.comp[i] != c)
					continue;
				const double p[3] = { rp.rest[i].x - cp[0], rp.rest[i].y - cp[1], rp.rest[i].z - cp[2] };
				double       q[3];
				for (int a = 0; a < 3; ++a)
					q[a] = R[a][0] * p[0] + R[a][1] * p[1] + R[a][2] * p[2] + cq[a];
				// 0.6.9k: its root goes all the way with the skin it grows from; only the rest of it (its swing) follows less - all
				// of it at "Solid parts follow" lagged at the root too, and a chin horn's buried root came up into his open mouth
				const double t[3] = { cq[0] - cp[0], cq[1] - cp[1], cq[2] - cp[2] };
				d[i] = NiPoint3(static_cast<float>(t[0] + follow * (q[0] - rp.rest[i].x - t[0])), static_cast<float>(t[1] + follow * (q[1] - rp.rest[i].y - t[1])),
					static_cast<float>(t[2] + follow * (q[2] - rp.rest[i].z - t[2])));
			}
		}
	}

	void makeBeardTri(Receiver& r, BGSHeadPart* hp, Receiver::Beard& b, Actor* act)
	{
		const auto& cfg = Config::get();
		const char* tri = hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].GetModel();
		if (!tri || !*tri) {
			b.state = "no expression .tri - it cannot move";
			return;
		}
		std::string name = lowerPath(tri);
		for (auto& c : name)
			if (c == '\\' || c == ':' || c == ' ')
				c = '_';
		const std::string ourRel = "DeepFit\\Beards\\" + name;
		if (!cfg.beardFollow) {
			beardIniLine(tri, ourRel, false);
			b.state = "following is off";
			return;
		}
		std::vector<char> src = readGameFile(lowerPath(tri));
		auto i32 = [&](std::size_t o) { std::int32_t v = 0; if (o + 4 <= src.size()) std::memcpy(&v, src.data() + o, 4); return v; };
		if (src.size() < 64 || std::memcmp(src.data(), "FRTRI003", 8) != 0) {
			b.state = "its .tri could not be found - it cannot move";
			return;
		}
		const std::int32_t nv = i32(8), nt = i32(12), nuv = i32(28), fl = i32(32), nmv = i32(44);
		if (nv <= 0 || static_cast<std::uint32_t>(nv) != b.n) {
			b.state = "its .tri does not match the mesh - it cannot move";
			return;
		}
		const std::size_t vBytes = static_cast<std::size_t>(nv) * 12, mvBytes = static_cast<std::size_t>(std::max(nmv, 0)) * 12;
		const std::size_t restBytes = static_cast<std::size_t>(std::max(nt, 0)) * 12 + ((fl & 1) ? static_cast<std::size_t>(std::max(nuv, 0)) * 8 + static_cast<std::size_t>(std::max(nt, 0)) * 12 : 0);
		if (64 + vBytes + mvBytes + restBytes > src.size()) {
			b.state = "its .tri could not be read - it cannot move";
			return;
		}
		const auto&       hb = r.beardHead;
		// 0.5.6: his face read before the game had hung its skin on his bones ("0 vertices on DeepFit's bones" in the log,
		// every other read): a .tri made then has none of the lip bones' morphs, and the file went back and forth between
		// the two each time - whichever was there at the game start was the one used (a beard that stayed shut over his
		// mouth). Not written until his face's bones are there
		// 1.1.3: not on a face DeepFit moves through rig morphs (the game's own head with a pre-made face) - it never has
		// bones of DeepFit's, so its beards waited for ever and never followed. Its rig morphs carry the bones' part
		if (cfg.beardBones && hb.weighted == 0 && r.found > 0 && (r.rig.empty() || hb.rigMorph.empty())) {
			b.state = "waiting for his face's bones";
			return;
		}
		const float       reach = std::max(cfg.beardReach, 0.1f);
		std::vector<char> out(src.begin(), src.begin() + 64);
		out.insert(out.end(), src.begin() + 64, src.begin() + 64 + vBytes);                                  // vertices
		out.insert(out.end(), src.begin() + 64 + vBytes + mvBytes, src.begin() + 64 + vBytes + mvBytes + restBytes);   // triangles, UVs
		std::int32_t nm = 0;
		std::vector<NiPoint3> d(nv);
		// 0.6.9g: a solid part (horn, hook...) moves piece by piece, not bent
		const bool         rigid = rigidPart(hp);
		RigidPieces        rp;
		std::vector<float> rw;
		if (rigid) {
			std::vector<NiPoint3>      rest(nv);
			std::vector<std::uint32_t> tt;
			for (std::int32_t i = 0; i < nv; ++i)
				std::memcpy(&rest[i].x, src.data() + 64 + static_cast<std::size_t>(i) * 12, 12);
			for (std::int32_t t = 0; t < nt * 3; ++t)
				tt.push_back(static_cast<std::uint32_t>(i32(64 + vBytes + mvBytes + static_cast<std::size_t>(t) * 4)));
			rp = rigidPieces(rest, tt);
			rw.resize(nv);
			// 0.6.9i: weighted to its root (the vertices nearest the face) - it turns about where it grows from, which stays on the skin
			for (std::int32_t i = 0; i < nv; ++i)
				rw[i] = std::clamp(2.0f - b.dist[i] / reach, 0.0f, 1.0f) * std::exp(-b.dist[i] / 0.4f);
			rootWeights(rp, b.dist, rw);   // 0.6.9n
		}
		// (1.1: and a rigged head's rig morphs, so the beard follows DeepFit's own bones on a face without lip bones)
		std::vector<std::pair<std::string, const std::vector<NiPoint3>*>> srcM;
		for (int m = 0; m < kMorphs; ++m)
			if (!hb.morph[m].empty())
				srcM.emplace_back(kMorphNames[m], &hb.morph[m]);
		for (auto& [rn, rv] : hb.rigMorph)
			srcM.emplace_back(rn, &rv);
		for (auto& [srcName, srcMorph] : srcM) {
			float mx = 0.0f;
			for (std::int32_t i = 0; i < nv; ++i) {
				const float fade = std::clamp(2.0f - b.dist[i] / reach, 0.0f, 1.0f);
				NiPoint3    h;
				if (fade > 0.0f)
					for (int k = 0; k < 3; ++k) {
						const std::uint32_t j = b.hv[i * 3 + k];
						if (j < srcMorph->size())
							h += (*srcMorph)[j] * b.hw[i * 3 + k];
					}
				d[i] = (b.toBeard * h) * (b.toBeardK * cfg.beardStrength * fade);
				mx = std::max({ mx, std::fabs(d[i].x), std::fabs(d[i].y), std::fabs(d[i].z) });
			}
			if (rigid && mx >= 1e-4f) {
				rigidApply(rp, d, rw, cfg.beardSolidFollow);   // 0.6.9j: a solid part follows less (all the way, it stood off his lip)
				mx = 0.0f;
				for (const auto& q : d)
					mx = std::max({ mx, std::fabs(q.x), std::fabs(q.y), std::fabs(q.z) });
			}
			if (mx < 1e-4f)
				continue;   // nothing of the beard is over this part of the face
			const float          k = mx / 32767.0f;
			const std::string    mn = srcName;
			const std::int32_t   len = static_cast<std::int32_t>(mn.size() + 1);
			auto put = [&](const void* p, std::size_t n) { out.insert(out.end(), static_cast<const char*>(p), static_cast<const char*>(p) + n); };
			put(&len, 4);
			put(mn.c_str(), mn.size() + 1);
			put(&k, 4);
			for (std::int32_t i = 0; i < nv; ++i) {
				const std::int16_t s[3] = { static_cast<std::int16_t>(std::lround(d[i].x / k)), static_cast<std::int16_t>(std::lround(d[i].y / k)),
					static_cast<std::int16_t>(std::lround(d[i].z / k)) };
				put(s, 6);
			}
			++nm;
		}
		// 0.5.4: the lip bones' morphs (see kBeardBoneUnits)
		if (cfg.beardBones && !hb.bw.empty() && r.head) {
			const NiTransform& H = r.head->world;
			const float        hs = H.scale > 1e-6f ? H.scale : 1.0f;
			// (0.5.5: his face's axes worked out here from his head, as the fitting does - r.fx/fy/fz are only set once the
			// mouth has been fitted, and before that pointed the world's way: each game start wrote a different .tri, so the
			// beard always waited for "the next game start" and moved the wrong way meanwhile)
			NiPoint3 FX = norm(H.rotate * NiPoint3(1, 0, 0));
			if (r.bones[6].valid && r.bones[7].valid) {
				const NiPoint3 across = (r.bones[7].parent->world * r.bones[7].restLocal) - (r.bones[6].parent->world * r.bones[6].restLocal);
				if (len(across) > 0.05f)
					FX = norm(across);
			}
			NiPoint3 FF = r.hmag ? r.hmag->world.translate - H.translate : H.rotate * NiPoint3(0, 1, 0);
			FF = FF - FX * dot(FF, FX);
			const NiPoint3 FY = len(FF) > 0.01f ? norm(FF) : norm(H.rotate * NiPoint3(0, 1, 0));
			NiPoint3       FZ = norm(NiPoint3(FX.y * FY.z - FX.z * FY.y, FX.z * FY.x - FX.x * FY.z, FX.x * FY.y - FX.y * FY.x));
			if (r.bones[kUpperCenter].valid && r.bones[kBottomCenter].valid &&
				dot((r.bones[kUpperCenter].parent->world * r.bones[kUpperCenter].restLocal) - (r.bones[kBottomCenter].parent->world * r.bones[kBottomCenter].restLocal), FZ) < 0.0f) {
				FX = FX * -1.0f;
				FZ = FZ * -1.0f;
			}
			for (int sp = 0; sp < r.nspecs() && sp < kMaxSpecs; ++sp) {
				const auto kd = r.specs[sp].kind;
				if (kd != Kind::Lip && kd != Kind::Corner && kd != Kind::Jaw)
					continue;
				const NiPoint3 dn = norm(r.specs[sp].dir);
				const NiPoint3 world = FX * dn.x + FY * dn.y + FZ * dn.z;
				NiPoint3       headDir = (H.rotate.Transpose() * world) * (1.0f / hs);   // 1 unit in the world, in head-bone space
				// (rounded: the face axes wobble a hair from frame to frame - the .tri would differ every time it is made)
				headDir = NiPoint3(std::round(headDir.x * 50.0f) / 50.0f, std::round(headDir.y * 50.0f) / 50.0f, std::round(headDir.z * 50.0f) / 50.0f);
				// head bone -> beard mesh: the beard's own bind (as toBeard, which also carries the face mesh's into head space)
				const NiPoint3 beardDir = b.toBeardRot * headDir * b.toBeardHeadK;
				float          mx = 0.0f;
				for (std::int32_t i = 0; i < nv; ++i) {
					const float fade = std::clamp(2.0f - b.dist[i] / reach, 0.0f, 1.0f);
					float       w = 0.0f;
					if (fade > 0.0f)
						for (int k = 0; k < 3; ++k) {
							const std::uint32_t j = b.hv[i * 3 + k];
							if (j < hb.bw.size())
								for (int q = 0; q < hb.bw[j].n; ++q)
									if (hb.bw[j].spec[q] == sp)
										w += hb.bw[j].w[q] * b.hw[i * 3 + k];
						}
					d[i] = beardDir * (w * fade * cfg.beardStrength * kBeardBoneUnits);
					mx = std::max({ mx, std::fabs(d[i].x), std::fabs(d[i].y), std::fabs(d[i].z) });
				}
				if (rigid && mx >= 1e-3f) {
					rigidApply(rp, d, rw, cfg.beardSolidFollow);
					mx = 0.0f;
					for (const auto& q : d)
						mx = std::max({ mx, std::fabs(q.x), std::fabs(q.y), std::fabs(q.z) });
				}
				if (mx < 1e-3f)
					continue;
				const float k = mx / 32767.0f;
				auto put = [&](const void* p, std::size_t n) { out.insert(out.end(), static_cast<const char*>(p), static_cast<const char*>(p) + n); };
				for (int in = 0; in < 2; ++in) {
					const std::string& mn = beardBoneName(sp, in == 1);
					const std::int32_t len = static_cast<std::int32_t>(mn.size() + 1);
					put(&len, 4);
					put(mn.c_str(), mn.size() + 1);
					put(&k, 4);
					const float sg = in ? -1.0f : 1.0f;
					for (std::int32_t i = 0; i < nv; ++i) {
						const std::int16_t sv[3] = { static_cast<std::int16_t>(std::lround(sg * d[i].x / k)), static_cast<std::int16_t>(std::lround(sg * d[i].y / k)),
							static_cast<std::int16_t>(std::lround(sg * d[i].z / k)) };
						put(sv, 6);
					}
					++nm;
				}
				r.beardBones |= (1ull << sp);
			}
		}
		const std::int32_t zero = 0;
		std::memcpy(out.data() + 36, &nm, 4);     // morphs: DeepFit's
		std::memcpy(out.data() + 40, &zero, 4);   // no modifiers ...
		std::memcpy(out.data() + 44, &zero, 4);   // ... nor their vertices
		const std::filesystem::path path = std::filesystem::path("Data\\meshes") / ourRel;
		bool same = false;
		{
			std::ifstream old(path, std::ios::binary);
			if (old) {
				std::vector<char> o((std::istreambuf_iterator<char>(old)), std::istreambuf_iterator<char>());
				same = o == out;
				// 0.6.0: or near enough - the same morphs, none of its moves more than a few hundredths apart (his face's
				// axes wobble a hair each time they are worked out; the file was rewritten for nothing, and the beard
				// waited for "the next game start" forever)
				const std::size_t m0 = 64 + vBytes + restBytes;
				if (!same && o.size() == out.size() && o.size() >= m0 && std::memcmp(o.data(), out.data(), m0) == 0) {
					bool        alike = true;
					std::size_t at = m0;
					for (std::int32_t m = 0; m < nm && alike; ++m) {
						std::int32_t l = 0;
						std::memcpy(&l, out.data() + at, 4);
						if (l <= 0 || at + 8 + l + static_cast<std::size_t>(nv) * 6 > out.size() || std::memcmp(o.data() + at, out.data() + at, 4 + l) != 0) {
							alike = false;
							break;
						}
						at += 4 + l;
						float ka = 0.0f, kb = 0.0f;
						std::memcpy(&ka, o.data() + at, 4);
						std::memcpy(&kb, out.data() + at, 4);
						at += 4;
						for (std::int32_t i = 0; i < nv * 3 && alike; ++i) {
							std::int16_t a = 0, c = 0;
							std::memcpy(&a, o.data() + at + i * 2, 2);
							std::memcpy(&c, out.data() + at + i * 2, 2);
							alike = std::fabs(a * ka - c * kb) < 0.03f;
						}
						at += static_cast<std::size_t>(nv) * 6;
					}
					same = alike && at == out.size();
				}
			}
		}
		if (!same) {
			std::error_code ec;
			std::filesystem::create_directories(path.parent_path(), ec);
			std::ofstream f(path, std::ios::binary | std::ios::trunc);
			f.write(out.data(), static_cast<std::streamsize>(out.size()));
		}
		const bool live = beardsAtStart().contains(lowerPath(tri));
		beardIniLine(tri, ourRel, true);
		// 0.6.4: a new or changed file handed to MFEE now (once each per game)
		bool handed = false;
		if (nm && (!(live && same) || (g_beardForce && act && act->IsPlayerRef()))) {
			std::size_t sum = out.size();
			for (std::size_t q = 0; q < out.size(); q += 97)
				sum = sum * 131 + static_cast<unsigned char>(out[q]);
			auto& g = g_beardGiven[ourRel];
			if (g != sum) {
				g = sum;
				mfeeRegister(tri, ourRel, act);
			}
			handed = true;
		}
		b.state = !nm ? "nothing of it is over the moving part of the face" :
		          live && same ? "follows the mouth (through MFEE)" :
		          handed       ? "follows the mouth - handed to MFEE now (if MFEE takes it no restart is needed)" :
		          live         ? "follows the mouth - its new settings after the next game start" :
		                         "ready - follows the mouth from the next game start";
	}

	// ------------------------------------------------------------------ 0.6.6: static beard parts given their own .tri
	// A facial hair part with no expression .tri is built static by the game: it never moves (not with talking, MFEE or
	// DeepFit), while the rest of the beard does - braids or a moustache left hanging in the air. DeepFit writes one for it
	// (its own vertices, and his face's expressions carried onto it the way a beard follows the face) and names it in the
	// head part when the game's data is loaded: from the next game start the part is animated like the rest of the beard
	// (MO2 does not let the game open a file made while it runs). The parts are listed in DeepFit\StaticBeards.txt.
	constexpr const char* kStaticList = "Data/SKSE/Plugins/DeepFit/StaticBeards.txt";
	std::string staticRel(const BGSHeadPart* hp)
	{
		std::string n = hp && hp->formEditorID.c_str() ? hp->formEditorID.c_str() : "part";
		for (auto& c : n)
			if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
				c = '_';
		return "DeepFit\\Beards\\Static\\" + n + ".tri";
	}
	std::string staticKey(const BGSHeadPart* hp)
	{
		auto* f = hp ? hp->GetFile(0) : nullptr;
		return f ? std::format("{}|{:X}", f->GetFilename(), hp->GetLocalFormID()) : std::string();
	}
	// 0.6.9l: a solid part (horn, tusk...) that has its own expression .tri: its talking shapes made solid too (the author's
	// bent it vertex by vertex - a whisker horn kinked in the middle as he spoke). Written to DeepFit\Beards\Solid and named in
	// the head part at the next game start (SolidBeards.txt: plugin|ID=ours|its own)
	constexpr const char* kSolidList = "Data/SKSE/Plugins/DeepFit/SolidBeards.txt";
	std::string solidRel(const BGSHeadPart* hp) { auto r = staticRel(hp); return r.replace(r.find("Static"), 6, "Solid"); }
	void makeSolidOwnTri(BGSHeadPart* hp, const Receiver::Beard& b)
	{
		const char* cur = hp ? hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].GetModel() : nullptr;
		if (!cur || !*cur)
			return;
		const std::string ours = solidRel(hp), key = staticKey(hp);
		std::string       orig = cur;
		if (lowerPath(orig) == lowerPath(ours)) {   // already ours: its own is in the list
			std::ifstream in(kSolidList);
			std::string   line;
			orig.clear();
			while (std::getline(in, line))
				if (line.rfind(key + "=", 0) == 0)
					if (const auto bar = line.rfind('|'); bar != std::string::npos && bar > key.size())
						orig = line.substr(bar + 1);
			while (!orig.empty() && (orig.back() == '\r' || orig.back() == ' '))
				orig.pop_back();
			if (orig.empty())
				return;
		}
		std::vector<char> src = readGameFile(lowerPath(orig));
		auto i32 = [&](std::size_t o) { std::int32_t v = 0; if (o + 4 <= src.size()) std::memcpy(&v, src.data() + o, 4); return v; };
		if (src.size() < 64 || std::memcmp(src.data(), "FRTRI003", 8) != 0)
			return;
		const std::int32_t nv = i32(8), nt = i32(12), nuv = i32(28), fl = i32(32), nm = i32(36), nmv = i32(44);
		if (nv <= 0 || static_cast<std::uint32_t>(nv) != b.n || b.dist.size() != b.n)
			return;
		const std::size_t vEnd = 64 + static_cast<std::size_t>(nv) * 12, tOff = vEnd + static_cast<std::size_t>(std::max(nmv, 0)) * 12;
		const std::size_t mStart = tOff + static_cast<std::size_t>(std::max(nt, 0)) * 12 + ((fl & 1) ? static_cast<std::size_t>(std::max(nuv, 0)) * 8 + static_cast<std::size_t>(std::max(nt, 0)) * 12 : 0);
		if (mStart > src.size())
			return;
		std::vector<NiPoint3>      rest(nv);
		std::vector<std::uint32_t> tt;
		for (std::int32_t i = 0; i < nv; ++i)
			std::memcpy(&rest[i].x, src.data() + 64 + static_cast<std::size_t>(i) * 12, 12);
		for (std::int32_t t = 0; t < nt * 3; ++t)
			tt.push_back(static_cast<std::uint32_t>(i32(tOff + static_cast<std::size_t>(t) * 4)));
		const RigidPieces  rp = rigidPieces(rest, tt);
		const float        reach = std::max(Config::get().beardReach, 0.1f);
		std::vector<float> rw(nv);
		for (std::int32_t i = 0; i < nv; ++i)
			rw[i] = std::clamp(2.0f - b.dist[i] / reach, 0.0f, 1.0f) * std::exp(-b.dist[i] / 0.4f);
		rootWeights(rp, b.dist, rw);   // 0.6.9n
		std::vector<char> out(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(mStart));
		std::size_t       at = mStart;
		std::vector<NiPoint3> d(nv);
		for (std::int32_t m = 0; m < nm; ++m) {
			const std::int32_t l = i32(at);
			if (l <= 0 || at + 8 + l + static_cast<std::size_t>(nv) * 6 > src.size())
				return;
			float sc = 0.0f;
			std::memcpy(&sc, src.data() + at + 4 + l, 4);
			const std::int16_t* dl = reinterpret_cast<const std::int16_t*>(src.data() + at + 8 + l);
			for (std::int32_t i = 0; i < nv; ++i)
				d[i] = NiPoint3(dl[i * 3] * sc, dl[i * 3 + 1] * sc, dl[i * 3 + 2] * sc);
			rigidApply(rp, d, rw, Config::get().beardSolidFollow);
			float mx = 1e-6f;
			for (const auto& q : d)
				mx = std::max({ mx, std::fabs(q.x), std::fabs(q.y), std::fabs(q.z) });
			const float k = mx / 32767.0f;
			out.insert(out.end(), src.begin() + static_cast<std::ptrdiff_t>(at), src.begin() + static_cast<std::ptrdiff_t>(at + 4 + l));   // its length and name
			out.insert(out.end(), reinterpret_cast<const char*>(&k), reinterpret_cast<const char*>(&k) + 4);
			for (std::int32_t i = 0; i < nv; ++i) {
				const std::int16_t sv[3] = { static_cast<std::int16_t>(std::lround(d[i].x / k)), static_cast<std::int16_t>(std::lround(d[i].y / k)),
					static_cast<std::int16_t>(std::lround(d[i].z / k)) };
				out.insert(out.end(), reinterpret_cast<const char*>(sv), reinterpret_cast<const char*>(sv) + 6);
			}
			at += 8 + l + static_cast<std::size_t>(nv) * 6;
		}
		out.insert(out.end(), src.begin() + static_cast<std::ptrdiff_t>(at), src.end());   // (its modifiers, as they were)
		const std::filesystem::path path = std::filesystem::path("Data\\meshes") / ours;
		std::error_code             ec;
		bool                        same = false;
		if (std::filesystem::exists(path, ec)) {
			std::ifstream     in(path, std::ios::binary);
			std::vector<char> old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			same = old == out;
		}
		if (!same) {
			std::filesystem::create_directories(path.parent_path(), ec);
			std::ofstream f(path, std::ios::binary | std::ios::trunc);
			f.write(out.data(), static_cast<std::streamsize>(out.size()));
		}
		bool listed = false;
		{
			std::ifstream in(kSolidList);
			std::string   line;
			while (std::getline(in, line))
				listed |= line.rfind(key + "=", 0) == 0;
		}
		if (!listed && !key.empty()) {
			std::ofstream f(kSolidList, std::ios::app);
			f << key << "=" << ours << "|" << orig << "\n";
			logs::info("DeepFit: beards - {} is solid: its talking shapes made solid too (from the next game start)", hp->formEditorID.c_str() ? hp->formEditorID.c_str() : "?");
		}
	}
	// a static mesh's vertices (from its skin's vertex buffer, in its own mesh space) and triangles
	bool staticVerts(BSGeometry* g, std::vector<NiPoint3>& out, std::vector<std::uint16_t>& tris, std::vector<float>& uv)
	{
		auto* si = g ? g->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		auto* sp = si ? si->skinPartition.get() : nullptr;
		if (!sp || sp->numPartitions == 0 || sp->vertexCount == 0)
			return false;
		auto& p0 = sp->partitions[0];
		if (!p0.buffData || !p0.buffData->rawVertexData)
			return false;
		const std::uint32_t vs = p0.vertexDesc.GetSize();
		const bool          full = p0.vertexDesc.HasFlag(BSGraphics::Vertex::VF_FULLPREC);
		if (vs < (full ? 12u : 6u))
			return false;
		out.resize(sp->vertexCount);
		const bool          hasUV = p0.vertexDesc.HasFlag(BSGraphics::Vertex::VF_UV);
		const std::uint32_t uvOff = hasUV ? p0.vertexDesc.GetAttributeOffset(BSGraphics::Vertex::VA_TEXCOORD0) : 0;
		uv.assign(static_cast<std::size_t>(sp->vertexCount) * 2, 0.0f);
		for (std::uint32_t j = 0; j < sp->vertexCount; ++j) {
			const std::uint8_t* v = p0.buffData->rawVertexData + static_cast<std::size_t>(j) * vs;
			if (hasUV && uvOff + 4 <= vs) {
				std::uint16_t t[2];
				std::memcpy(t, v + uvOff, 4);
				uv[j * 2] = half2float(t[0]);
				uv[j * 2 + 1] = half2float(t[1]);
			}
			if (full) {
				float f[3];
				std::memcpy(f, v, 12);
				out[j] = NiPoint3(f[0], f[1], f[2]);
			} else {
				std::uint16_t h[3];
				std::memcpy(h, v, 6);
				out[j] = NiPoint3(half2float(h[0]), half2float(h[1]), half2float(h[2]));
			}
		}
		tris.clear();
		for (std::uint32_t pi = 0; pi < sp->numPartitions; ++pi) {
			auto&                pp = sp->partitions[pi];
			const std::uint16_t* idx = (pp.buffData && pp.buffData->rawIndexData) ? pp.buffData->rawIndexData : pp.triList;
			if (!idx)
				continue;
			for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(pp.triangles) * 3u; ++t)
				if (idx[t] < sp->vertexCount)
					tris.push_back(idx[t]);
		}
		tris.resize(tris.size() / 3 * 3);
		return !tris.empty();
	}
	void makeStaticBeardTri(Receiver& r, BGSHeadPart* hp, Receiver::Beard& b, const std::vector<NiPoint3>& pts, const std::vector<std::uint16_t>& tris, const std::vector<float>& uv)
	{
		const auto& cfg = Config::get();
		const auto& hb = r.beardHead;
		// his face's expressions (all of them - talking, blinking, moods): its expression .tri
		std::vector<char> src = hb.tri.empty() ? std::vector<char>() : readGameFile(lowerPath(hb.tri));
		auto i32 = [&](std::size_t o) { std::int32_t v = 0; if (o + 4 <= src.size()) std::memcpy(&v, src.data() + o, 4); return v; };
		if (src.size() < 64 || std::memcmp(src.data(), "FRTRI003", 8) != 0 || static_cast<std::size_t>(i32(8)) != hb.rest.size()) {
			b.state = "static - his face's expressions could not be read, so it cannot be made to move";
			return;
		}
		const std::int32_t fnv = i32(8), fnt = i32(12), fnuv = i32(28), ffl = i32(32), fnm = i32(36), fnmv = i32(44);
		std::size_t        at = 64 + static_cast<std::size_t>(fnv) * 12 + static_cast<std::size_t>(std::max(fnmv, 0)) * 12 + static_cast<std::size_t>(std::max(fnt, 0)) * 12 +
		                 ((ffl & 1) ? static_cast<std::size_t>(std::max(fnuv, 0)) * 8 + static_cast<std::size_t>(std::max(fnt, 0)) * 12 : 0);
		const std::int32_t nv = static_cast<std::int32_t>(pts.size()), nt = static_cast<std::int32_t>(tris.size() / 3);
		std::vector<char>  out(64, 0);
		std::memcpy(out.data(), "FRTRI003", 8);
		const std::int32_t hdr[10] = { nv, nt, 0, 0, 0, nv, 1, 0, 0, 0 };   // its UVs too, as the game's own .tri files
		std::memcpy(out.data() + 8, hdr, sizeof(hdr));
		auto put = [&](const void* p, std::size_t n) { out.insert(out.end(), static_cast<const char*>(p), static_cast<const char*>(p) + n); };
		for (auto& p : pts) {
			const float f[3] = { p.x, p.y, p.z };
			put(f, 12);
		}
		for (auto t : tris) {
			const std::int32_t q = t;
			put(&q, 4);
		}
		put(uv.data(), uv.size() * sizeof(float));
		for (auto t : tris) {
			const std::int32_t q = t;
			put(&q, 4);
		}
		const float           reach = std::max(cfg.beardReach, 0.1f);
		std::int32_t          nm = 0;
		std::vector<NiPoint3> d(nv);
		// 0.6.9l: a solid part (a horn, tusk, hook...) moves as one piece when he talks too - bent vertex by vertex, a whisker
		// horn kinked in the middle as he spoke
		const bool         rigid = rigidPart(hp);
		RigidPieces        rp;
		std::vector<float> rw;
		if (rigid) {
			std::vector<std::uint32_t> tt(tris.begin(), tris.end());
			rp = rigidPieces(pts, tt);
			rw.resize(nv);
			for (std::int32_t i = 0; i < nv; ++i)
				rw[i] = std::clamp(2.0f - b.dist[i] / reach, 0.0f, 1.0f) * std::exp(-b.dist[i] / 0.4f);
			rootWeights(rp, b.dist, rw);   // 0.6.9n
		}
		for (std::int32_t m = 0; m < fnm && at + 4 <= src.size(); ++m) {
			const std::int32_t l = i32(at);
			if (l <= 0 || at + 8 + l + static_cast<std::size_t>(fnv) * 6 > src.size())
				break;
			const std::string name(src.data() + at + 4, src.data() + at + 4 + l - 1);
			float             sc = 0.0f;
			std::memcpy(&sc, src.data() + at + 4 + l, 4);
			const std::int16_t* dl = reinterpret_cast<const std::int16_t*>(src.data() + at + 8 + l);
			at += 8 + l + static_cast<std::size_t>(fnv) * 6;
			float mx = 0.0f;
			for (std::int32_t i = 0; i < nv; ++i) {
				const float fade = std::clamp(2.0f - b.dist[i] / reach, 0.0f, 1.0f);
				NiPoint3    h;
				if (fade > 0.0f)
					for (int k = 0; k < 3; ++k) {
						const std::uint32_t j = b.hv[i * 3 + k];
						if (j < static_cast<std::uint32_t>(fnv))
							h += NiPoint3(dl[j * 3] * sc, dl[j * 3 + 1] * sc, dl[j * 3 + 2] * sc) * b.hw[i * 3 + k];
					}
				d[i] = (b.toBeard * h) * (b.toBeardK * fade);
				mx = std::max({ mx, std::fabs(d[i].x), std::fabs(d[i].y), std::fabs(d[i].z) });
			}
			if (rigid && mx >= 1e-4f) {
				rigidApply(rp, d, rw, cfg.beardSolidFollow);
				mx = 0.0f;
				for (const auto& q : d)
					mx = std::max({ mx, std::fabs(q.x), std::fabs(q.y), std::fabs(q.z) });
			}
			if (mx < 1e-4f)
				continue;
			const float        k = mx / 32767.0f;
			const std::int32_t len = l;
			put(&len, 4);
			put(name.c_str(), name.size() + 1);
			put(&k, 4);
			for (std::int32_t i = 0; i < nv; ++i) {
				const std::int16_t sv[3] = { static_cast<std::int16_t>(std::lround(d[i].x / k)), static_cast<std::int16_t>(std::lround(d[i].y / k)),
					static_cast<std::int16_t>(std::lround(d[i].z / k)) };
				put(sv, 6);
			}
			++nm;
		}
		std::memcpy(out.data() + 36, &nm, 4);
		const std::string           rel = staticRel(hp);
		const std::filesystem::path path = std::filesystem::path("Data\\meshes") / rel;
		std::error_code             ec;
		bool                        same = false;   // 0.6.9l: written again when it changed (a solid part's, made before 0.6.9l, bent)
		if (std::filesystem::exists(path, ec)) {
			std::ifstream     in(path, std::ios::binary);
			std::vector<char> old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			same = old == out;
		}
		if (!same) {
			std::filesystem::create_directories(path.parent_path(), ec);
			std::ofstream f(path, std::ios::binary | std::ios::trunc);
			f.write(out.data(), static_cast<std::streamsize>(out.size()));
		}
		// listed, so it is named in the head part at the next game start
		const std::string key = staticKey(hp);
		bool              listed = false;
		{
			std::ifstream in(kStaticList);
			std::string   line;
			while (std::getline(in, line))
				listed |= line.rfind(key + "=", 0) == 0;
		}
		if (!listed && !key.empty()) {
			std::filesystem::create_directories(std::filesystem::path(kStaticList).parent_path(), ec);
			std::ofstream f(kStaticList, std::ios::app);
			f << key << "=" << rel << "\n";
			logs::info("DeepFit: beards - {} is static: its own expression file made ({} vertices, {} expressions) - it moves from the next game start", b.name, nv, nm);
		}
		b.state = "static - made to move: it follows from the next game start";
	}

	// his beard meshes (facial hair head parts, and their extra parts), matched to his face
	void findBeards(Receiver& r, Actor* act, NiAVObject* root)
	{
		r.beards.clear();
		auto* base = act->GetActorBase();
		if (!base || !r.beardHead.geo)
			return;
		std::vector<BGSHeadPart*> parts;
		std::function<void(BGSHeadPart*)> add = [&](BGSHeadPart* hp) {
			if (!hp || std::find(parts.begin(), parts.end(), hp) != parts.end())
				return;
			parts.push_back(hp);
			for (auto* x : hp->extraParts)
				add(x);
		};
		if (base->headParts)
			for (std::uint8_t i = 0; i < base->numHeadParts; ++i)
				if (auto* hp = base->headParts[i]; hp && hp->type.get() == BGSHeadPart::HeadPartType::kFacialHair)
					add(hp);
		if (auto* hp = base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFacialHair))
			add(hp);
		const auto&       hb = r.beardHead;
		const NiTransform headInv = hb.bind;   // face mesh -> head bone
		const auto&           facePts = hb.base.size() == hb.rest.size() ? hb.base : hb.rest;   // 0.6.0
		std::vector<NiPoint3> headPts(facePts.size());
		for (std::size_t j = 0; j < facePts.size(); ++j)
			headPts[j] = headInv * facePts[j];
		// 0.5.8: which face points belong to his lower jaw (they move with the jaw-open morph): the main direction the
		// morph moves things, and the points that move at least a quarter of the most along it
		std::vector<bool> lowerFace;
		if (!hb.morph[0].empty() && hb.morph[0].size() == hb.rest.size()) {
			NiPoint3 dir;
			float    mx = 0.0f;
			for (auto& v : hb.morph[0])
				mx = std::max(mx, len(v));
			for (auto& v : hb.morph[0])
				if (len(v) > 0.5f * mx)
					dir += v;
			if (mx > 1e-4f && len(dir) > 1e-6f) {
				dir = norm(dir);
				float top = 0.0f;
				for (auto& v : hb.morph[0])
					top = std::max(top, dot(v, dir));
				lowerFace.resize(hb.rest.size());
				for (std::size_t j = 0; j < hb.rest.size(); ++j)
					lowerFace[j] = dot(hb.morph[0][j], dir) > 0.25f * top;
			}
		}
		for (auto* hp : parts) {
			auto* o = root->GetObjectByName(hp->formEditorID);
			auto* g = o ? o->AsGeometry() : nullptr;
			Receiver::Beard b;
			b.name = hp->formEditorID.c_str() ? hp->formEditorID.c_str() : "?";
			if (!g) {
				b.state = "not on him";
				r.beards.push_back(std::move(b));
				continue;
			}
			b.geo = NiPointer<BSGeometry>(g);
			std::vector<NiPoint3> pts;
			NiTransform           bind;
			std::vector<std::uint16_t> staticTris;
			std::vector<float>         staticUV;
			bool                       isStatic = false;
			if (!g->AsDynamicTriShape() || !dynVerts(g, pts)) {
				// 0.6.6: a static part with no expression .tri of its own: made to move (see makeStaticBeardTri)
				const char* own = hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].GetModel();
				if (g->AsDynamicTriShape() || (own && *own) || !Config::get().beardFollow || !staticVerts(g, pts, staticTris, staticUV)) {
					b.state = "static - it cannot move";
					r.beards.push_back(std::move(b));
					continue;
				}
				isStatic = true;
			}
			if (!headBind(g, bind)) {
				b.state = "not on his head bone";
				r.beards.push_back(std::move(b));
				continue;
			}
			// 0.6.0: the beard as made too (its own expression .tri's vertices), not as it is now
			if (const char* bt = hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].GetModel(); bt && *bt && !isStatic) {
				auto bp = triBase(bt);
				if (bp.size() == pts.size()) {
					alignBase(bp, pts);   // 0.6.2
					pts = std::move(bp);
				}
			}
			// face-mesh moves into the beard's mesh space: beard <- head bone <- face
			const NiTransform beardInv = bind.Invert();
			b.toBeard = beardInv.rotate * hb.bind.rotate;
			b.toBeardK = beardInv.scale * hb.bind.scale;
			b.toBeardRot = beardInv.rotate;
			b.toBeardHeadK = beardInv.scale;
			b.n = static_cast<std::uint32_t>(pts.size());
			b.hv.assign(b.n * 3, 0);
			b.hw.assign(b.n * 3, 0.0f);
			b.dist.assign(b.n, 1e9f);
			for (std::uint32_t i = 0; i < b.n; ++i) {
				const NiPoint3 p = bind * pts[i];
				// 0.5.8: the 6 nearest face points, then only those on one side of his mouth (the side most of them are
				// on): a beard point at his mouth line took the upper and the lower lip half each and stayed in the
				// middle when the mouth opened - a curtain of beard across the open mouth
				constexpr int  K = 6;
				std::uint32_t  cand[K] = {};
				float          cd[K];
				std::fill(std::begin(cd), std::end(cd), 1e30f);
				for (std::uint32_t j = 0; j < headPts.size(); ++j) {
					const NiPoint3 d = headPts[j] - p;
					const float    q = d.x * d.x + d.y * d.y + d.z * d.z;
					if (q >= cd[K - 1])
						continue;
					int k = K - 1;
					while (k > 0 && q < cd[k - 1]) {
						cd[k] = cd[k - 1];
						cand[k] = cand[k - 1];
						--k;
					}
					cd[k] = q;
					cand[k] = j;
				}
				bool lowerSide = false;
				if (!lowerFace.empty()) {
					float vote = 0.0f;
					for (int k = 0; k < K; ++k)
						if (cd[k] < 1e29f)
							vote += (lowerFace[cand[k]] ? 1.0f : -1.0f) / (std::sqrt(cd[k]) + 0.05f);
					lowerSide = vote > 0.0f;
				}
				std::uint32_t best[3] = { cand[0], cand[0], cand[0] };
				float         bd[3] = { cd[0], cd[0], cd[0] };
				{
					int got = 0;
					for (int k = 0; k < K && got < 3; ++k)
						if (cd[k] < 1e29f && (lowerFace.empty() || lowerFace[cand[k]] == lowerSide)) {
							best[got] = cand[k];
							bd[got] = cd[k];
							++got;
						}
					for (int k = got; k < 3 && got > 0; ++k) {   // fewer than three on that side: repeat the nearest one
						best[k] = best[0];
						bd[k] = bd[0];
					}
				}
				float tot = 0.0f, w[3];
				for (int k = 0; k < 3; ++k) {
					w[k] = 1.0f / (std::sqrt(bd[k]) + 0.05f);
					tot += w[k];
				}
				for (int k = 0; k < 3; ++k) {
					b.hv[i * 3 + k] = best[k];
					b.hw[i * 3 + k] = w[k] / tot;
				}
				b.dist[i] = std::sqrt(bd[0]);
			}
			if (isStatic)
				makeStaticBeardTri(r, hp, b, pts, staticTris, staticUV);   // 0.6.6
			else {
				makeBeardTri(r, hp, b, act);   // 0.5.2
				if (rigidPart(hp))
					makeSolidOwnTri(hp, b);   // 0.6.9l
			}
			r.beards.push_back(std::move(b));
		}
		if (Config::get().debugLog)
			for (auto& b : r.beards)
				logs::info("DeepFit: beards - {:08X}'s {} ({} vertices): {}", act->GetFormID(), b.name, b.n, b.state);
		if (act->IsPlayerRef())
			g_beardForce = false;   // 0.6.4: the button's hand-over done
	}

	int         beardHidden(const std::string& face, const char* beard);   // 0.6.9p (1.2.5: 0 no, 1 in scenes, 2 always)
	std::string beardFaceKey(Actor* act);
	void        hiddenBeardMeshes(Actor* act, std::vector<std::string>& out);
	void beardsFor(Receiver& r, Actor* act, float delta)
	{
		const auto& cfg = Config::get();
		auto*       root = act->Get3D(false);
		// shaved for the scene (the player only)
		const bool shave = cfg.beardShave && act->IsPlayerRef() && r.inScene;
		r.beardScan -= delta;
		if (!root)
			return;
		if (r.beardScan <= 0.0f || (r.beardHead.geo && !r.beardHead.geo->parent)) {   // every few seconds, and when his face is rebuilt
			r.beardScan = 4.0f;
			auto* base = act->GetActorBase();
			auto* fhp = base ? base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace) : nullptr;
			auto* fo = fhp ? root->GetObjectByName(fhp->formEditorID) : nullptr;
			// (0.5.1: also when it was read before his mouth bones were found - none of its vertices on them)
			int morphs = 0;   // (0.5.2: read again while none of DeepFit's morphs were found in its .tri files)
			for (auto& m : r.beardHead.morph)
				morphs += m.empty() ? 0 : 1;
			// 0.6.9l: a face with none of DeepFit's morphs (a werewolf's) is read three times, not every four seconds for good
			if (fo != r.beardTriedGeo) {
				r.beardTriedGeo = fo;
				r.beardTries = 0;
			}
			const bool retry = morphs == 0 && r.beardTries < 3 && r.rig.empty();   // z99zc: (a rigged face moves through its rig morphs - none of DeepFit's own are in its .tri: it was read again 3 times, 37-48 ms each)
			if (!r.beardHead.geo || fo != r.beardHead.geo.get() || retry) {
				if (morphs == 0)
					++r.beardTries;
				for (auto& b : r.beards)
					if (b.geo && b.culled)
						b.geo->SetAppCulled(false);
				if (readHeadForBeards(r, act, root))
					findBeards(r, act, root);
				else
					r.beards.clear();
			} else {   // a beard put on or taken off?
				std::size_t now = 0;
				if (base && base->headParts)
					for (std::uint8_t i = 0; i < base->numHeadParts; ++i)
						if (auto* hp = base->headParts[i]; hp && hp->type.get() == BGSHeadPart::HeadPartType::kFacialHair)
							++now;
				bool gone = false;
				for (auto& b : r.beards)
					if (b.geo && !b.geo->parent)
						gone = true;
				if (gone || (now > 0) != !r.beards.empty())
					findBeards(r, act, root);
			}
		}
		std::vector<std::string> hidden;   // 0.6.9p: beards hidden one by one (the menu)
		hiddenBeardMeshes(act, hidden);
		for (auto& b : r.beards) {
			if (!b.geo)
				continue;
			const bool want = shave || std::find(hidden.begin(), hidden.end(), b.name) != hidden.end();
			if (want != b.culled) {
				b.geo->SetAppCulled(want);
				b.culled = want;
			}
		}
	}

	// his beards given back as they were (his head let go of)
	void dropBeards(Receiver& r)
	{
		for (auto& b : r.beards)
			if (b.geo && b.culled) {
				b.geo->SetAppCulled(false);
				b.culled = false;
			}
	}

	struct AnimHook
	{
		static void Player(PlayerCharacter* a, float dt)
		{
			g_playerAnim(a, dt);
			const float deg = g_tiltDeg.load(std::memory_order_relaxed);
			headTurnNow(a);   // 1.2.16 (before the test page's tilt, which goes on top)
			if (a && deg > 0.01f)
				tiltNow(a, deg);
			applyFace(a);   // 0.4.2
		}
		static void Char(Character* a, float dt)
		{
			g_charAnim(a, dt);
			headTurnNow(a);   // 1.2.16
			applyFace(a);   // 0.4.2: men other than the player
		}
		static inline REL::Relocation<decltype(Player)> g_playerAnim;
		static inline REL::Relocation<decltype(Char)>   g_charAnim;
		static void Install()
		{
			REL::Relocation<std::uintptr_t> vp{ PlayerCharacter::VTABLE[0] };
			REL::Relocation<std::uintptr_t> vc{ Character::VTABLE[0] };
			g_playerAnim = vp.write_vfunc(0x7D, Player);
			g_charAnim = vc.write_vfunc(0x7D, Char);
			logs::info("DeepFit: hooked the player's animation update (the test page's head tilt)");
		}
	};

	// 0.4.3: PPA bends the partner's schlong into his mouth after DeepFit has read it (it reads the animation's pose), so
	// when the animation leaves it a few units off - under his chin - the mouth never opened although on screen it was
	// in. When the shaft's line passes close by his lips, it is turned about its base onto them, the way PPA aims it.
	void aimAtMouth(std::vector<NiPoint3>& pts, const Partner& p, const NiPoint3& C, const Config& cfg)
	{
		// z53: removed (always off) - the shaft is read where PPA draws it ("read after PPA"); turned onto the middle of his lips
		// as well, it was read centred on them, too high: his upper lip lifted off it and his corners followed it about
		(void)pts; (void)p; (void)C; (void)cfg;
		return;
		if (!cfg.followAim || p.chain.size() < 2 || !p.chain.front() || !p.chain.back())
			return;
		// z52: not when his shaft is read as the last frame ended (after PPA bent it - "read after PPA"): it is already where PPA
		// put it, and turned again onto the middle of his lips it was read centred on the line his lips meet along - half its
		// thickness above it - while it really went in lower: his upper lip was lifted off it, up towards his nose, all the time
		if (g_useSnap)
			return;
		// 0.4.5: why it was not turned (debug log, once a second) - a canine read 25 units off his lips was never aimed
		static double toldAt = -1e9;
		auto why = [&](const char* r, float a, float b) {
			if (cfg.debugLog && g_clock - toldAt > 1.0) {
				toldAt = g_clock;
				logs::info("DeepFit: not aimed at his lips - {} ({:.1f} / {:.1f})", r, a, b);
			}
		};
		const NiPoint3 B = wP(p, p.chain.front().get()).translate, T = wP(p, p.chain.back().get()).translate;
		const NiPoint3 d = T - B, v = C - B;
		const float    L = len(d), lv = len(v);
		if (L < 1.0f || lv < 1.0f || lv > L * 1.8f + 4.0f)
			return why("his lips are too far from the base of his schlong (distance / its length)", lv, L);
		const float t = dot(v, d) / (L * L);
		if (t < 0.15f)
			return why("his lips are behind or beside the base of his schlong (share along it)", t, 0.15f);
		const NiPoint3 perpV = v - d * t;
		if (len(perpV) > cfg.aimRadius)
			return why("its line passes too far from his lips (units / \"Aim when it passes within\")", len(perpV), cfg.aimRadius);
		// 0.5.6: how much of the turn it gets fades in and out near each limit - it was all or nothing, and deep in (his
		// lips near the base: the share along it about 0.3) it switched on and off from frame to frame: the schlong jumped
		// between the animation's aim and his lips, and his lips opened and snapped shut with it
		auto ramp = [](float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); };
		float share = ramp((t - 0.15f) / 0.2f) * ramp((cfg.aimRadius - len(perpV)) / std::max(cfg.aimRadius * 0.25f, 0.1f));
		const NiPoint3 a = norm(d), b = norm(v);
		NiPoint3       ax(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
		const float    s = len(ax), c = dot(a, b);
		const float    ang = std::atan2(s, c);
		if (ang > cfg.aimMaxDeg * 0.01745329f)
			return why("it would have to turn too far (degrees / \"Turn it at most\")", ang * 57.29578f, cfg.aimMaxDeg);
		{
			const float maxR = cfg.aimMaxDeg * 0.01745329f;
			share *= ramp((maxR - ang) / std::max(maxR * 0.25f, 0.01f));
		}
		if (s < 1e-5f || ang * share < 0.003f)
			return;
		ax = ax * (1.0f / s);
		const float cs = std::cos(ang * share), sn = std::sin(ang * share);
		for (auto& q : pts) {   // Rodrigues, about B
			const NiPoint3 r = q - B;
			const NiPoint3 k(ax.y * r.z - ax.z * r.y, ax.z * r.x - ax.x * r.z, ax.x * r.y - ax.y * r.x);
			q = B + r * cs + k * sn + ax * (dot(ax, r) * (1.0f - cs));
		}
	}

	// 1.2.16: how far to turn his head so his mouth faces along the shaft - the line from a point just behind his lips (the
	// lips, or the middle of his mouth) back to the base of the shaft, which is where PPA aims it from. Measured on his head as
	// last frame left it (already turned), so the turn is what it has plus what is still missing; with "strength" below 1 it
	// stops at that share of the whole miss. Only while the shaft is at his lips; eased back to none when it is not.
	void headAimFor(Receiver& r, Actor* recv, Partner* p, const std::vector<NiPoint3>& shaft, float dt, bool preview)
	{
		const auto& cfg = cfgOf(r);
		NiAVObject* neck = r.head ? r.head->parent : nullptr;
		NiAVObject* spine = neck ? neck->parent : nullptr;
		NiPoint3    target{};
		float       missDeg = 0.0f;
		const char* why = nullptr;
		bool        active = false;
		if (!cfg.headAim) why = "off";
		else if (preview) why = "the test page";
		else if (!spine || !r.axesOk) why = "no neck";
		else if (!p || p->chain.size() < 2 || !p->chain.front()) why = "no shaft";
		else {
			float nearD = 1e9f;
			for (auto& q : shaft)
				nearD = std::min(nearD, len(q - r.mouthC));
			if (nearD > cfg.headAimNear)
				why = "not at his lips";
			else {
				// (z31: his face as the animation has it - last frame's turn taken back off when his bones still hold it. z30
				// read it as drawn and added the miss to the turn it had: on frames the game had posed him again the turn
				// was counted twice, and it crept up to the limit (45 degrees, his face pushed off the shaft) and jittered)
				const NiMatrix3& S = spine->world.rotate;
				NiPoint3 Y = r.fy, X = r.fx, Z = r.fz, C = r.mouthC;
				float    heldDeg = 0.0f;
				NiMatrix3 Run;   // z99e: (last frame's turn taken back off - for the middle of his mouth too)
				bool      haveRun = false;
				NiPoint3  pivotRun{};
				std::unique_lock hwl(g_headWriteLock);
				if (auto wit = g_headWrite.find(recv->GetFormID()); wit != g_headWrite.end() && wit->second.haveH &&
																	  sameM(r.head->local.rotate, wit->second.wroteH)) {
					const NiPoint3 rvW = S * wit->second.rv;
					const float    ang = len(rvW);
					if (ang > 1e-4f) {
						const NiMatrix3 Ri = axisAngle(rvW * (1.0f / ang), -ang);
						const NiPoint3  pivot = neck->world.translate;
						Y = Ri * Y;
						X = Ri * X;
						Z = Ri * Z;
						C = pivot + Ri * (C - pivot);
						heldDeg = ang * 57.29578f;
						Run = Ri; haveRun = true; pivotRun = pivot;
					}
				}
				// z33: along the shaft where it goes in - the line of its own piece nearest his lips (as PPA bends it), not the
				// line back to its base: an Argonian's long snout read 65-90 degrees off that way, and his head was dragged
				// down to the limit and set at a wrong angle
				NiPoint3 B = wP(*p, p->chain.front().get()).translate;
				NiPoint3 segA{}, segB{};   // z98: (the piece of the shaft at his lips - where it passes through his mouth)
				bool     haveSeg = false;
				{
					float best = 1e9f;
					int   bi = -1;
					for (std::size_t i = 0; i + 1 < p->chain.size(); ++i) {
						if (!p->chain[i] || !p->chain[i + 1]) continue;
						const NiPoint3 a = wP(*p, p->chain[i].get()).translate, b = wP(*p, p->chain[i + 1].get()).translate;
						const NiPoint3 ab = b - a;
						const float    l2 = ab.Dot(ab);
						if (l2 < 1e-4f) continue;
						const float    t = std::clamp((C - a).Dot(ab) / l2, 0.0f, 1.0f);
						const float    d = len(a + ab * t - C);
						if (d < best) { best = d; bi = static_cast<int>(i); }
					}
					if (bi >= 0) {   // a point back along that piece's line, as far as the base is
						const NiPoint3 a = wP(*p, p->chain[bi].get()).translate, b = wP(*p, p->chain[bi + 1].get()).translate;
						segA = a; segB = b; haveSeg = true;
						B = C + norm(a - b) * std::max(len(B - C), 6.0f);
					}
				}
				// z99t: no bone piece at his lips (a horse: its shaft's bones are not where its mesh is, or too few to give a
				// piece) - the line of the shaft's own mesh where it passes his mouth: its points within 10 of his lips, their
				// middle and the way they run. Without it his mouth was never centred on a horse (his head turned 0-1 degrees
				// and an HPH Argonian's snout missed it)
				if (!haveSeg && shaft.size() >= 24) {
					NiPoint3 m(0, 0, 0); int n = 0;
					for (const auto& q : shaft) if (len(q - C) < 10.0f) { m += q; ++n; }
					if (n >= 24) {
						m = m * (1.0f / static_cast<float>(n));
						float cxx = 0, cxy = 0, cxz = 0, cyy = 0, cyz = 0, czz = 0;
						for (const auto& q : shaft)
							if (len(q - C) < 10.0f) {
								const NiPoint3 d = q - m;
								cxx += d.x * d.x; cxy += d.x * d.y; cxz += d.x * d.z; cyy += d.y * d.y; cyz += d.y * d.z; czz += d.z * d.z;
							}
						NiPoint3 ax = norm(B - C);
						if (!(len(ax) > 0.5f)) ax = NiPoint3(0, 1, 0);
						for (int it = 0; it < 12; ++it) {
							const NiPoint3 w2(cxx * ax.x + cxy * ax.y + cxz * ax.z, cxy * ax.x + cyy * ax.y + cyz * ax.z, cxz * ax.x + cyz * ax.y + czz * ax.z);
							const float lw = len(w2);
							if (lw < 1e-6f) break;
							ax = w2 * (1.0f / lw);
						}
						if (dot(ax, B - C) < 0.0f) ax = ax * -1.0f;   // (pointing back out of his mouth, towards its base)
						// z99u: held steady - read stroke by stroke, the points near his lips change as the shaft slides (more of its
						// head, then more of its length) and its line swung: an HPH Argonian's head pitched up and down with every
						// stroke. Eased over about a second and a half; taken fresh after a break
						if (g_clock - r.meshAt > 1.0 || len(r.meshAx) < 0.5f) { r.meshAx = ax; r.meshM = m; }
						else {
							const float k = 1.0f - std::exp(-dt / 1.5f);
							r.meshAx = norm(r.meshAx + (ax - r.meshAx) * k);
							r.meshM = r.meshM + (m - r.meshM) * k;
						}
						r.meshAt = g_clock;
						ax = r.meshAx; m = r.meshM;
						segA = m + ax * 5.0f; segB = m - ax * 5.0f; haveSeg = true;   // (as the bones' piece: segA nearer the base)
						B = C + ax * std::max(len(B - C), 6.0f);
					}
				}
				// z35: aimed through the middle of his mouth - the middle of his four lip points (upper, lower, both corners) -
				// then "aim point behind his lips" further in. On a snout the corners sit far back, so it is well inside the
				// snout, not at its tip
				NiPoint3 mid = C;
				{
					const int spec[4] = { kUpperCenter, kBottomCenter, 6, 7 };
					NiPoint3  acc;
					int       n = 0;
					for (int q : spec)
						if (q < r.nspecs() && r.bones[q].valid && r.bones[q].parent) { acc += r.bones[q].parent->world * r.bones[q].restLocal; ++n; }
					if (n == 4) mid = acc * 0.25f;
					if (n == 4 && haveRun) mid = pivotRun + Run * (mid - pivotRun);   // z99e: (as the animation has it, like C)
				}
				// z99m: centred on the middle of his lips' FRONT (upper and lower middle) - with the corners in, a snout's middle sat
				// 4-5 units back and up inside it: an Argonian's head was nodded 13 degrees down onto the shaft, its upper snout
				// through it (on a human face the two are the same place)
				NiPoint3 midC = mid;
				if (kUpperCenter < r.nspecs() && kBottomCenter < r.nspecs() && r.bones[kUpperCenter].valid && r.bones[kBottomCenter].valid &&
					r.bones[kUpperCenter].parent && r.bones[kBottomCenter].parent) {
					const NiPoint3 U0 = r.bones[kUpperCenter].parent->world * r.bones[kUpperCenter].restLocal;
					const NiPoint3 B0 = r.bones[kBottomCenter].parent->world * r.bones[kBottomCenter].restLocal;
					midC = (U0 + B0) * 0.5f;
					// z99n: the middle of his mouth as it is OPEN - up and down, where his lips are now (his jaw dropped, his upper lip
					// lifted). His lips' rest places are his mouth shut: on a game head the rig opens it with shapes, not its bones' parents,
					// so the shut middle sat high above the open mouth the shaft was in, and centring nodded his head DOWN onto it (an
					// Argonian's upper snout through the shaft). Across and along are kept from rest (they follow the shaft as it fits)
					// z99o: game heads only (the rig) - on a High Poly Head his lip bones' offsets aren't his mouth opening (they carry the
					// fit's own moves): his mouth's middle read ~6 high, and his head was turned 20-24 degrees up and off the shaft
					if (!r.rig.empty() && r.bones[kUpperCenter].node && r.bones[kBottomCenter].node) {
						const NiPoint3 Uc = r.bones[kUpperCenter].parent->world * r.bones[kUpperCenter].node->local.translate;
						const NiPoint3 Bc = r.bones[kBottomCenter].parent->world * r.bones[kBottomCenter].node->local.translate;
						const float    dz = 0.5f * (dot(Uc - U0, r.fz) + dot(Bc - B0, r.fz));
						if (std::isfinite(dz)) midC += r.fz * std::clamp(dz, -8.0f, 4.0f);
					} else if (r.rig.empty() && r.headThick > 0.5f) {
						// z99p: a High Poly Head - his upper lip rests on the shaft's top: the shaft's middle belongs half its height under
						// his upper lip, not at his shut lips' middle (the shaft 2.3 under that, and his head nodded 12-13 degrees down onto
						// it). Only ever lowered - never raised above his shut mouth
						const float dz = dot(U0 - midC, r.fz) - 0.5f * std::clamp(r.headThick, 1.0f, 10.0f);
						if (std::isfinite(dz)) midC += r.fz * std::clamp(dz, -5.0f, 0.0f);
					}
					if (haveRun) midC = pivotRun + Run * (midC - pivotRun);
				}
				const NiPoint3 P = mid - Y * cfg.headAimInset;
				const NiPoint3 toB = B - P;
				if (len(toB) < 3.0f || dot(toB, Y) <= 0.0f)
					why = "the shaft's base is behind his face";
				else {
					const NiPoint3 g = norm(toB);
					NiPoint3       ax(Y.y * g.z - Y.z * g.y, Y.z * g.x - Y.x * g.z, Y.x * g.y - Y.y * g.x);
					const float    sAx = len(ax), e = std::atan2(sAx, dot(Y, g));
					NiPoint3 raw{};
					if (sAx > 1e-5f)
						raw = ax * (e / sAx);   // the whole miss, as the animation has his head
					missDeg = len(raw) * 57.29578f;
					(void)heldDeg;
					if (missDeg > std::clamp(cfg.headAimMaxDeg, 0.0f, 90.0f) + 60.0f) {   // safety: his head far round from the shaft - stop, pose back
						logs::info("DeepFit: head aim - {:08X}'s head reads {:.0f} degrees off the shaft - stopped and his head put back (safety)", recv->GetFormID(), missDeg);
						r.headRv = {};
						r.headHoldAt = -1e9;
						g_headResetUntil = g_clock + 3.0;
						++g_headResetGen;
						return;
					}
					NiPoint3 t = raw * std::clamp(cfg.headAimStrength, 0.0f, 1.0f);
					{   // 1.2.17i: only what is past 10 degrees off is taken out (faded in over 10-14) - it is for an animation that has his head
						// well off the shaft; a small miss turned his head down a little every scene where the animation was nearly right
						// (it was 2-6 degrees, the whole miss past it)
						constexpr float kFrom = 10.0f;
						const float keep = missDeg > 1e-3f ? std::max(0.0f, missDeg - kFrom) / missDeg : 0.0f;
						const float x = std::clamp((missDeg - kFrom) / 4.0f, 0.0f, 1.0f);
						t = t * (keep * x * x * (3.0f - 2.0f * x));
					}
					// z99e: and his mouth brought onto the shaft's middle line - turned only to face along it, a shaft the animation
					// has low in his mouth (a horse ran 1.2-2 units under its middle) stayed low: his upper lip hung open over it,
					// his lower lip and jaw were pushed out round it (the "duck bill") and his cheeks could not close on it. The
					// turn about his neck that moves the middle of his mouth across onto the line (its part off the line, across
					// the shaft - not along it), at most 12 degrees, with "keep his mouth on the middle of it" as its share
					r.headCentre = 0.0f;
					r.headMesh = false;
					bool     cOk = false;   // z99l: (kept for the check below, once every turn is added)
					NiPoint3 cQ{}, cU{}, cPivot{};
					if (haveSeg && cfg.headAimCentre > 0.0f) {
						const NiPoint3 ab = segB - segA;
						const float    l2 = ab.Dot(ab);
						if (l2 > 1e-6f) {
							const NiPoint3 u = ab * (1.0f / std::sqrt(l2));
							NiPoint3 Q = segA + ab * ((midC - segA).Dot(ab) / l2);   // (on the line, not clamped to the piece)
							// z99g: the middle of the shaft as it is drawn there - the ring of its mesh in a thin slice across it at his
							// mouth. Its bone line is not where it is drawn: a horse's mesh hung 2-3 units under its bones, so his mouth
							// was centred on the bones (1.0-1.3 off) while the shaft ran 3.6 under its middle - his jaw dropped to 105%
							// round it, his upper lip hung 3.6 over it and the inside of his mouth parted from his lower lip
							{
								NiPoint3 acc{};
								int      n = 0;
								for (const auto& q : shaft) {
									const NiPoint3 dq = q - Q;
									const float    al = dot(dq, u);
									if (std::fabs(al) > 0.75f) continue;
									if (len(dq - u * al) > 8.0f) continue;
									acc += q - u * dot(q - Q, u);   // (onto the slice's plane)
									++n;
								}
								if (n >= 16) {
									const NiPoint3 cm = acc * (1.0f / static_cast<float>(n));
									if (len(cm - Q) < 6.0f) { Q = cm; r.headMesh = true; }
								}
							}
							// z99z: his mouth's middle aimed a little ABOVE the shaft (about a third of its height, at most 2.5): centred
							// on it exactly, his upper lip stretched as far as his lower and clipped over a thick one, while it is his lower
							// jaw that opens - with the shaft lower in his mouth his jaw drops round it and his upper lip rests on its top
							const float    jawBias = 0.0f;   // (z99z5: off - the upper lip's limit below decides how far his head gives way instead)
							Q = Q + Z * jawBias;
							NiPoint3       off = Q - midC;
							off = off - u * dot(off, u);
							const float lo = len(off);
							r.headOffUp = dot(off, Z); r.headOffSide = dot(off, X); r.headCentre0 = lo;   // z99n
							// z99f: the turn's pivot - his neck's share of it there, his head's at his head bone - and only how far his
							// mouth sits from it along the shaft moves it across the shaft (z99e used the whole distance: his neck is
							// mostly under his mouth, so a shaft 2 units low got 1-2 degrees and his mouth stayed where it was)
							const float    nk = std::clamp(cfg.headAimNeck, 0.0f, 1.0f);
							const NiPoint3 pivot = neck->world.translate * nk + r.head->world.translate * (1.0f - nk);
							cOk = true; cQ = Q; cU = u; cPivot = pivot;
							const NiPoint3 lev = midC - pivot;
							const float    la = dot(lev, u);
							if (lo > 0.25f && lo < cfg.headAimNear + 2.0f && std::fabs(la) > 2.0f) {
								const NiPoint3 offE = off * ((lo - 0.25f) / lo);   // (a quarter of a unit is left as it is)
								// w x lev has offE as its part across the shaft: w = (u x offE) / (u . lev)
								NiPoint3 w(u.y * offE.z - u.z * offE.y, u.z * offE.x - u.x * offE.z, u.x * offE.y - u.y * offE.x);
								w = w * (std::clamp(cfg.headAimCentre, 0.0f, 1.0f) / la);
								const float lw = len(w), mxw = 15.0f * 0.01745329f;   // (z99g: 15 - a 3.6 offset needs more than 12)
								if (lw > mxw) w = w * (mxw / lw);
								t = t + w;
								r.headCentre = lo;
							}
						}
					}
					// z31: his chin up a little more while the shaft is in - his upper lip lifted off its top (a thick one clipped
					// through it on a thrust): about his face's right axis, forward turned towards up
					{   // z34: and more for a thick one - past 4 units tall at his lips, this many degrees a unit (a big one went
						// through his upper lip on deep strokes; chin up, his upper lip rides over it and the shaft sits lower in his mouth)
						// (z36: held near its largest for a couple of seconds - read stroke by stroke it nodded his head with every one)
						r.headThick = r.lastH >= r.headThick ? r.headThick + (r.lastH - r.headThick) * std::min(1.0f, dt * 4.0f)
						                                     : r.headThick + (r.lastH - r.headThick) * std::min(1.0f, dt * 0.4f);
						const float thick = std::max(0.0f, r.headThick - 4.0f);
						float lift = std::clamp(cfg.headAimLipLift, 0.0f, 15.0f) + std::clamp(cfg.headAimThickLift, 0.0f, 10.0f) * thick;
						// z98: only while the shaft rides high in his mouth. Where a scene has it low (through his lower lip - a
						// horse in the hay scene ran 2-3 units under his mouth's middle) the chin-up lifted his mouth further off
						// it, his lower lip was pushed out round it and his mouth spread wide at the corners. There: no lift,
						// and his chin tipped down a little (up to 8 degrees) to bring his mouth onto it
						if (haveSeg) {
							const NiPoint3 ab = segB - segA;
							const float    l2 = ab.Dot(ab);
							const float    tt = l2 > 1e-6f ? std::clamp((midC - segA).Dot(ab) / l2, 0.0f, 1.0f) : 0.0f;
							const float    up = dot(segA + ab * tt - midC, Z);   // (z99m: from his lips' front middle)   // (+ above his mouth's middle, - below)
							r.headLow += (up - r.headLow) * std::min(1.0f, dt * 2.0f);   // (eased - not stroke by stroke)
							lift *= std::clamp((r.headLow + 1.0f) / 1.5f, 0.0f, 1.0f);
							if (r.headLow < -1.5f && cfg.headAimCentre <= 0.0f) lift -= std::min((-r.headLow - 1.5f) * 3.0f, 6.0f);   // (z99b: gentler - from 1.5 under, at most 6 degrees; z99e: only with the centring off - it moves his mouth onto it now)
						}
						// z99z5: what can't be stopped moves the weakest part - his jaw opens first (the fit does), and only what his upper
						// lip can't reach after that turns his head chin-up (and his neck, its share): about 6 degrees a unit past it
						lift += std::min(std::max(r.upOver, 0.0f) * 6.0f * std::clamp(cfg.headAimCentre, 0.0f, 1.0f), 20.0f);
						if (std::fabs(lift) > 0.0f)
							t = t + X * (std::clamp(lift, -8.0f, 30.0f) * 0.01745329f);
					}
					// z99l: then checked: where his mouth's middle ends up with all of it (the turn to face along the shaft, the
					// centring, the chin lift) - each worked out from the animation's pose on its own, they could undo each other (a
					// COR woman: 10 degrees off, turned 2, her mouth's middle 1-2 off the shaft and it went in at her lip's corner).
					// What is still off is turned across, a few times over, so his mouth ends up on the shaft's middle line
					if (cOk) {
						for (int it = 0; it < 8; ++it) {   // (z99w: 8 - four stopped 1-2 short on a snout with a horse)
							const float tl = len(t);
							const NiPoint3 mid2 = tl > 1e-6f ? cPivot + axisAngle(t * (1.0f / tl), tl) * (midC - cPivot) : midC;
							NiPoint3 off = cQ - mid2;
							off = off - cU * dot(off, cU);
							const float lo = len(off);
							if (lo < 0.2f || lo > cfg.headAimNear + 12.0f) break;   // (z99y: + 12 - the turn to face along a horse's shaft swung an
							// Argonian's snout 8-10 off it, past the old + 2, and nothing brought it back: his head pushed about, his mouth off it)
							const NiPoint3 lev2 = mid2 - cPivot;
							float la = dot(lev2, cU);
							if (std::fabs(la) < 3.0f) la = la < 0.0f ? -3.0f : 3.0f;   // (a short lever: gently, not a jump)
							const NiPoint3 offE = off * ((lo - 0.15f) / lo);
							NiPoint3 w(cU.y * offE.z - cU.z * offE.y, cU.z * offE.x - cU.x * offE.z, cU.x * offE.y - cU.y * offE.x);
							w = w * (std::clamp(cfg.headAimCentre, 0.0f, 1.0f) / la);
							const float lw = len(w), mxw = 8.0f * 0.01745329f;
							if (lw > mxw) w = w * (mxw / lw);
							t = t + w;
							r.headCentre = lo;
						}
						{   // z99w: what is really left after the last step (the log read the step before it)
							auto leftOf = [&](const NiPoint3& tt) {
								const float tl = len(tt);
								const NiPoint3 mid2 = tl > 1e-6f ? cPivot + axisAngle(tt * (1.0f / tl), tl) * (midC - cPivot) : midC;
								NiPoint3 off = cQ - mid2;
								off = off - cU * dot(off, cU);
								return len(off);
							};
							r.headCentre = leftOf(t);
							// z99y: and never worse than the animation had it - if every turn together still leaves his mouth further off the
							// shaft than it was, the turn is cut back (halved, a few times) until it isn't
							const float was = leftOf(NiPoint3(0, 0, 0));
							// (z99z: only when it is really worse - 1.5 past the animation and over 2.5 in all. At + 0.3 a turn of 24 degrees
							// that left his mouth 0.9 off instead of the animation's 0.5 was halved four times to 3 degrees: no head aim at all)
							for (int cut = 0; cut < 4 && r.headCentre > was + 1.5f && r.headCentre > 2.5f; ++cut) {
								t = t * 0.5f;
								r.headCentre = leftOf(t);
							}
						}
					}
					const float mx = std::clamp(cfg.headAimMaxDeg, 0.0f, 90.0f) * 0.01745329f, lt = len(t);
					if (lt > mx && lt > 1e-5f)
						t = t * (mx / lt);
					target = S.Transpose() * t;
					active = true;
				}
			}
		}
		if (active) {
			r.headHold = target;
			r.headHoldAt = g_clock;
		} else if (cfg.headAim && !preview && g_clock - r.headHoldAt < 0.8)   // a stroke out past "within": kept, not bobbing
			target = r.headHold;
		const float k = std::min(1.0f, dt * std::max(cfg.headAimSpeed, 0.1f));
		r.headRv = r.headRv + (target - r.headRv) * k;
		if (!active && len(r.headRv) < 0.003f)
			r.headRv = {};
		{
			std::lock_guard lk(g_headTurnLock);
			if (len(r.headRv) > 0.0f) {
				g_headTurnAny = true;
				auto& h = g_headTurn[recv->GetFormID()];
				h.rv = r.headRv;
				h.neck = cfg.headAimNeck;
				h.at = g_clock;
			} else
				g_headTurn.erase(recv->GetFormID());
		}
		if (cfg.debugLog) {
			const bool on = len(r.headRv) > 0.01f;
			if (active && g_clock - r.headToldAt > 2.0) {
				r.headToldAt = g_clock;
				r.headOn = true;
				logs::info("DeepFit: head aim - {:08X}'s head turned {:.0f} degrees to face along the shaft (as the animation has it, {:.0f} off; at most {:.0f}, strength {:.2f}, aimed {:.1f} behind his lips, upper lip over its reach {:.2f}, neck {:.0f}%; his mouth's middle {:.1f} off the shaft's ({}), as the animation has it; z99n: the animation had the shaft {:.1f} {} and {:.1f} to his {} of his lips' front middle, still {:.1f} off after the turns)",
					recv->GetFormID(), len(r.headRv) * 57.29578f, missDeg, cfg.headAimMaxDeg, cfg.headAimStrength, cfg.headAimInset, r.upOver, cfg.headAimNeck * 100.0f, r.headCentre0, r.headMesh ? "its mesh" : "its bones",
					std::fabs(r.headOffUp), r.headOffUp >= 0.0f ? "above" : "below", std::fabs(r.headOffSide), r.headOffSide >= 0.0f ? "right" : "left", r.headCentre);
			} else if (!active && r.headOn && !on) {
				r.headOn = false;
				logs::info("DeepFit: head aim - {:08X}'s head let go ({})", recv->GetFormID(), why ? why : "?");
			}
		}
	}

	// 0.4.4: his schlong's shape, found by DeepFit itself when Anatomica is not installed (Anatomica's own detection - its
	// compatibility files, menu choices, More Nasty Critters - is fuller, and when it is there it tells DeepFit instead).
	// In order: a keyword on his schlong (DeepFit_Shape_<kind> or Anatomica_Shape_<kind>), the schlong's name (a worn
	// one, or TNG's add-on he has), then his race. Kinds: 3 flared, 4 knotted, 5 tentacle, 6 ridged, 7 segmented, 0 plain.

	bool hasW(const std::string& n, std::initializer_list<const char*> ws)
	{
		for (auto* w : ws)
			if (n.find(w) != std::string::npos)
				return true;
		return false;
	}

	int kindFromWord(const std::string& raw)
	{
		std::string n = " " + raw + " ";
		for (auto& c : n)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (hasW(n, { "canine", "knot", "dog", "wolf", "fox", "husky" })) return 4;
		if (hasW(n, { "horse", "equine", "flare", "centaur", "ungulate" })) return 3;
		if (hasW(n, { "tentacle" })) return 5;
		if (hasW(n, { "segment", "insect", "chitin", "plated" })) return 7;
		if (hasW(n, { "argonian", "croc", "drake", "wyvern", "serpent", "reptil", "dragon", "ridge", "lizard", "shark", "khajiit", "feline", "barb", "sabre", "cat " })) return 6;
		if (hasW(n, { "uncut", "circumcis", "human", "regular", "muscular" })) return 0;
		return -1;
	}

	int kindFromKeywords(TESObjectARMO* armo)
	{
		if (!armo)
			return -1;
		for (std::uint32_t i = 0; i < armo->numKeywords; ++i) {
			auto* kw = armo->keywords[i];
			std::string e = kw && kw->formEditorID.c_str() ? kw->formEditorID.c_str() : "";
			for (auto& c : e)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			for (const char* pre : { "deepfit_shape_", "anatomica_shape_" })
				if (e.rfind(pre, 0) == 0) {
					const std::string k = e.substr(std::strlen(pre));
					if (k == "plain" || k == "uncut" || k == "cut") return 0;
					if (k == "flared" || k == "horse") return 3;
					if (k == "knotted" || k == "knot") return 4;
					if (k == "tentacle") return 5;
					if (k == "ridged" || k == "barbed") return 6;
					if (k == "segmented") return 7;
				}
		}
		return -1;
	}

	std::unordered_map<TESObjectARMA*, TESObjectARMO*> g_schlongByArma;   // every schlong armour (slot 52) by its armatures
	bool                                               g_schlongIndexed = false;

	int findKind(Actor* a, std::string& why)
	{
		why.clear();
		if (!a)
			return -1;
		if (!g_schlongIndexed) {
			g_schlongIndexed = true;
			if (auto* dh = TESDataHandler::GetSingleton())
				for (auto* armo : dh->GetFormArray<TESObjectARMO>()) {
					if (!armo || !armo->HasPartOf(BGSBipedObjectForm::BipedObjectSlot::kModPelvisSecondary) || armo->HasPartOf(BGSBipedObjectForm::BipedObjectSlot::kBody))
						continue;
					for (auto* arma : armo->armorAddons)
						if (arma && !g_schlongByArma.contains(arma))
							g_schlongByArma[arma] = armo;
				}
			logs::info("DeepFit: {} schlong armatures indexed (his shape)", g_schlongByArma.size());
		}
		auto byArmour = [&](TESObjectARMO* armo) -> int {
			if (!armo)
				return -1;
			const std::string nm = armo->GetName() ? armo->GetName() : "";
			if (int k = kindFromKeywords(armo); k >= 0) { why = "its keyword (" + nm + ")"; return k; }
			if (int k = kindFromWord(nm); k >= 0) { why = "its name (" + nm + ")"; return k; }
			return -1;
		};
		if (auto* worn = a->GetWornArmor(BGSBipedObjectForm::BipedObjectSlot::kModPelvisSecondary); worn && !worn->HasPartOf(BGSBipedObjectForm::BipedObjectSlot::kBody))
			if (int k = byArmour(worn); k >= 0)
				return k;
		if (auto* skin = a->GetSkin())
			for (auto* arma : skin->armorAddons)
				if (auto it = g_schlongByArma.find(arma); it != g_schlongByArma.end())
					if (int k = byArmour(it->second); k >= 0)
						return k;
		if (auto* race = a->GetRace()) {
			const std::string ed = race->GetFormEditorID() ? race->GetFormEditorID() : "";
			const std::string nm = race->GetName() ? race->GetName() : "";
			int k = kindFromWord(ed);
			if (k < 0) k = kindFromWord(nm);
			if (k < 0 && (ed.find("Werewolf") != std::string::npos || ed.find("werewolf") != std::string::npos)) k = 4;
			if (k > 0) { why = "his race (" + (nm.empty() ? ed : nm) + ")"; return k; }
		}
		why = "nothing says - plain";
		return 0;
	}

	const char* kindName(int k)
	{
		switch (k) {
		case 3: return "flared";
		case 4: return "knotted";
		case 5: return "tentacle";
		case 6: return "ridged";
		case 7: return "segmented";
		default: return "plain";
		}
	}

	// 0.4.0: what DeepFit found, for the menu
	struct StatusData
	{
		std::string text, race;
		double      at = -1e9;
	};
	StatusData g_status;
	std::mutex g_statusLock;

	// 0.1.2: driven from the input-event queue (sent every frame) through the SKSE task queue,
	// the way OStrands does it. PlayerCharacter::Update is not called while OStim has the player
	// in a scene (0.1.1 logged nothing from a scene's start to its end), so the mouth never moved.
	// 0.4.5: called at the start of every frame (input), before the game animates anyone: every bone a partner's shaft is
	// read from, as last frame ended (with PPA's aim)
	// 1.2.16b: the snapshot is built aside and only then swapped in, under g_snapLock (held by the frame's fitting): a crash
	// report (1.2.3, Riften) read a freed snapshot - rebuilt by an input event from another thread while the frame was
	// reading it. Each bone read under a guard (a mesh being swapped frees its bones); any read failing, or the frame still
	// fitting, keeps the last snapshot - it need not be exact, a frame old is fine
	std::mutex g_snapLock;
	bool snapRead(const NiAVObject* b, NiTransform& out)
	{
		__try {
			out = b->world;
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}
	bool snapReadT(NiSkinInstance* si, std::uint32_t i, std::uint32_t nb, const NiTransform*& key, NiTransform& out)
	{
		__try {
			key = nullptr;
			if (!si->boneWorldTransforms || i >= nb)
				return true;
			key = si->boneWorldTransforms[i];
			if (key)
				out = *key;
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			key = nullptr;
			return false;
		}
	}
	std::uint32_t snapBoneCount(NiSkinInstance* si)
	{
		__try {
			return (si && si->bones && si->skinData) ? si->skinData->bones : 0u;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return 0u;
		}
	}
	void snapPartners()
	{
		std::unique_lock lk(g_snapLock, std::try_to_lock);
		if (!lk.owns_lock())
			return;   // (the frame is being fitted: it keeps reading the last snapshot)
		if (!Config::get().readAfterPpa) {
			g_useSnap = false;
			return;
		}
		std::unordered_map<const NiAVObject*, NiTransform>  snap;
		std::unordered_map<const NiTransform*, NiTransform> snapT;
		snap.reserve(g_snap.size() + 16);
		snapT.reserve(g_snapT.size() + 16);
		std::vector<NiAVObject*> bones(512);
		NiTransform              w;
		for (auto& [id, p] : g_partners) {
			for (auto& c : p.chain)
				if (c) {
					if (!snapRead(c.get(), w))
						return;   // (keep the last one)
					snap[c.get()] = w;
				}
			for (auto& sh : p.shapes) {
				auto* geom = sh.geom.get();
				if (!geom)
					continue;
				auto* si = geom->GetGeometryRuntimeData().skinInstance.get();
				const std::uint32_t nb = snapBoneCount(si);
				if (!nb)
					continue;
				const int n = readSkinBones(si, bones.data(), static_cast<int>(bones.size()));
				for (int i = 0; i < n; ++i) {
					if (!snapRead(bones[i], w))
						return;
					snap[bones[i]] = w;
				}
				for (std::uint32_t i = 0; i < nb; ++i) {
					const NiTransform* key = nullptr;
					if (!snapReadT(si, i, nb, key, w))
						return;
					if (key)
						snapT[key] = w;
				}
			}
		}
		g_snap.swap(snap);
		g_snapT.swap(snapT);
		g_useSnap = true;
	}

	// ------------------------------------------------------------------ z43: the shaft wrap
	// The lip ring and the lip shapes give his mouth its shape from morphs - a frame behind the shaft, and only as close as
	// its shapes can reach. This last pass runs as his face's own update ends (after MFEE's and DeepFit's shapes are on it):
	// any of his mouth's vertices inside the shaft are pushed out onto its surface, and his lips' meeting line is held onto
	// it. The shaft is one smooth tube along its bones (no seams between its parts), its thickness learned from its mesh.

	// the tube, learned from his shaft's points as they are read (eased: it settles in a second and follows a size change)
	void learnTube(Partner& p)
	{
		const std::size_t m = p.chain.size();
		if (m < 2 || p.world.size() < 20)
			return;
		std::vector<NiTransform> T(m);
		std::vector<NiPoint3>    B(m);
		for (std::size_t k = 0; k < m; ++k) {
			if (!p.chain[k])
				return;
			T[k] = wP(p, p.chain[k].get());
			B[k] = T[k].translate;
		}
		if (p.tubeR.size() != m + 1) {
			p.tubeLocal.assign(m + 1, NiPoint3(0, 0, 0));
			p.tubeR.assign(m + 1, p.radius);
			p.tubeN = 0;
			p.tubeTold = false;
		}
		const float                        farD = std::max(6.0f, p.radius * 4.0f);
		std::vector<std::vector<NiPoint3>> bin(m + 1);
		std::vector<float>                 beyond;
		const std::size_t                  stride = std::max<std::size_t>(1, p.world.size() / 1500);
		for (std::size_t i = 0; i < p.world.size(); i += stride) {
			const NiPoint3& q = p.world[i];
			float           bd = 1e30f, bt = 0.0f;
			std::size_t     bk = 0;
			for (std::size_t k = 0; k + 1 < m; ++k) {
				const NiPoint3 ab = B[k + 1] - B[k];
				const float    l2 = dot(ab, ab);
				if (l2 < 1e-6f)
					continue;
				const float    t = dot(q - B[k], ab) / l2;
				const NiPoint3 d = q - (B[k] + ab * std::clamp(t, 0.0f, 1.0f));
				const float    dd = dot(d, d);
				if (dd < bd) { bd = dd; bt = t; bk = k; }
			}
			if (bk + 2 == m && bt > 1.0f) {   // past his last bone: his tip
				const NiPoint3 ab = B[m - 1] - B[m - 2];
				const float    l = len(ab);
				const float    out = (bt - 1.0f) * l;
				const NiPoint3 d = q - B[m - 1];
				const NiPoint3 perp = d - ab * (dot(d, ab) / std::max(1e-6f, l * l));
				if (out > 25.0f || len(perp) > farD)
					continue;
				bin[m].push_back(q);
				beyond.push_back(out);
				continue;
			}
			if (bd > farD * farD || (bk == 0 && bt < -0.2f))   // (not his shaft - his body behind its base, or something else)
				continue;
			bin[bt < 0.5f ? bk : bk + 1].push_back(q);
		}
		const float a = std::max(0.04f, 1.0f / static_cast<float>(p.tubeN + 1));
		const float thick = Config::get().boneShaftThick;
		for (std::size_t b = 0; b <= m; ++b) {
			auto& pts = bin[b];
			if (pts.size() < 6) {
				if (p.tubeN == 0) {
					p.tubeLocal[b] = NiPoint3(0, 0, 0);
					p.tubeR[b] = (p.method == 1 && thick > 0.1f) ? thick * 0.5f : p.radius;
				}
				continue;
			}
			const std::size_t kb = std::min(b, m - 1);
			const NiPoint3    dir = norm(b + 1 < m ? B[b + 1] - B[b] : B[m - 1] - B[m - 2]);
			NiPoint3          c(0, 0, 0);
			for (auto& q : pts)
				c += q;
			c = c * (1.0f / static_cast<float>(pts.size()));
			std::vector<float> rr;
			rr.reserve(pts.size());
			for (auto& q : pts) {
				const NiPoint3 d = q - c;
				rr.push_back(len(d - dir * dot(d, dir)));
			}
			const std::size_t at = rr.size() * 6 / 10;
			std::nth_element(rr.begin(), rr.begin() + at, rr.end());
			float          R = rr[at];
			const NiPoint3 off = (c - B[kb]) - dir * dot(c - B[kb], dir);   // the middle of it, beside the bone (not along it)
			if (b == m) {   // his tip: a round end, short of the furthest of it by its own thickness
				const std::size_t f = beyond.size() * 9 / 10;
				std::nth_element(beyond.begin(), beyond.begin() + f, beyond.end());
				R = std::max(0.3f, R * 0.8f);
				c = B[m - 1] + off + dir * std::max(0.0f, beyond[f] - R);
			} else
				c = B[b] + off;
			const NiPoint3 loc = T[kb].Invert() * c;
			p.tubeLocal[b] = p.tubeN == 0 ? loc : p.tubeLocal[b] + (loc - p.tubeLocal[b]) * a;
			p.tubeR[b] = p.tubeN == 0 ? R : p.tubeR[b] + (R - p.tubeR[b]) * a;
		}
		if (m >= 2 && p.tubeR.size() > 1)   // z45: his base no thicker than just past it (his body / balls read as shaft swelled it - his nose was pushed off it)
			p.tubeR[0] = std::min(p.tubeR[0], p.tubeR[1] * 1.15f);
		if (p.tubeN < 1000000)
			++p.tubeN;
		if (!p.tubeTold && p.tubeN >= 60 && Config::get().debugLog) {
			p.tubeTold = true;
			std::string rs, os;
			for (std::size_t b = 0; b <= m; ++b) {
				rs += std::format("{}{:.2f}", b ? " / " : "", p.tubeR[b] * 2.0f);
				os += std::format("{}{:.1f}", b ? " / " : "", len(p.tubeLocal[b]));
			}
			logs::info("DeepFit: shaft wrap - his shaft learned along its {} bones and tip: {} across (its middle {} off each bone)", m, rs, os);
		}
	}

	struct WrapSel
	{
		std::uint32_t i = 0;
		LmSkin        k;
		float         grip = 0.0f;   // on his lips' meeting line (1) - off it (0)
		float         push = 1.0f;   // z44: pushed out (1) - his mouth's lining well behind his lips (0: pushed out, it came through his cheeks)
		float         behind = 0.0f, dLine = 0.0f;   // z52: how far behind his lips' line, and from it
		bool          outer = false, cheek = false;  // z52: his face's outside (not his mouth's lining) - and his cheeks and jaw behind his corners
		NiPoint3      base, wrote;   // his face's own position (as FaceGen left it) and what the pass wrote
		bool          have = false;
		NiPoint3      disp{ 0, 0, 0 };   // z46: the move on it now (its mesh) - eased, not jumped
		NiPoint3      hold{ 0, 0, 0 };   // 1.2.17e: the move also in its piece's base shape (FOD) - in any rebuild of it until the next pass
		int           follow[2]{ -1, -1 };   // z62: his lower lip's red: the two nearest points of his lips' line on it (in sel) ...
		float         followW = 0.0f;        // ... and how much of their grip it takes (the whole red seals on the shaft, not the line alone)
		float         cornerK = 1.0f;        // z64: less grip right at his lip corners (pulled tight onto the shaft they pinched in: a notch in his lips' side)
	};
	struct WrapState
	{
		NiPointer<BSGeometry>              geo;   // his face
		NiPointer<BSGeometry>              maw;   // z52: the inside of his mouth (DeepFit's lining) - kept inside his face
		std::vector<WrapSel>               mawSel;
		bool                               teethOn = false;   // z99m: DeepFit's teeth carried with his lips ...
		std::vector<WrapSel>               teethSel;          // ... its vertices ...
		std::vector<std::array<int, 4>>    teethA;            // ... the points of his lips' line each rides on (in sel) ...
		std::vector<std::array<float, 4>>  teethW;
		std::vector<NiPoint3>              teethSet, lineSet;   // ... and where they all were when it was set up (lineSet by sel)
		std::vector<NiPointer<BSGeometry>> beardG;     // z99l: his beard (and anything else lying on his face round his mouth) ...
		std::vector<std::vector<WrapSel>>  beardSel;   // ... its vertices there ...
		std::vector<std::vector<int>>      beardK;     // ... and the point of his face each one rides on (in sel)
		std::vector<std::vector<NiPoint3>> beardRest, beardFaceRest;
		std::vector<std::vector<std::vector<std::uint32_t>>> beardNb;   // z99z: per beard, per beard vertex: his face's vertices under it (within 1.6)
		std::vector<std::vector<std::vector<float>>>         beardNbW;  // z99z8: ... and how much each counts (the nearer, the more)
		std::vector<NiPoint3>              faceRestAll;                 // z99z: his whole face as it was when the beard was bound (its own space)
		// z99z: the beard's base shape (FaceGen's "FOD" extra data - what the game rebuilds the beard from with its expressions) and
		// DeepFit's offsets put into it: as it was, the offset now, and the game's own latest result without DeepFit's offset
		std::vector<NiPointer<BSFaceGenBaseMorphExtraData>> beardFod;   // (z99z4: held - a raw pointer was written through after the beard was freed)
		std::vector<std::vector<NiPoint3>>        fodOrig, fodOff, fodRaw;
		// 1.2.17e: his face's and the inside of his mouth's base shapes (FOD): the wrap's moves put in them too. An NPC whose
		// expression changes every frame had his face rebuilt after DeepFit's pass on some frames (91% of passes rebuilt): those
		// frames showed his face unfitted and the inside of his mouth fitted - it jittered. A rebuild now carries the last fit
		NiPointer<BSFaceGenBaseMorphExtraData> faceFod, mawFod, teethFod;   // (1.2.17h: its teeth too)
		std::vector<NiPoint3>                  teethFodOrig;
		bool                                   nearOn = false;   // 1.2.17f: the shaft at his mouth last pass (to let go a little further out than it takes hold)
		std::vector<NiPoint3>                  faceFodOrig, mawFodOrig;
		struct BeardFar { std::uint32_t bi = 0, fi = 0; NiPoint3 rest{}, faceRest{}; LmSkin k{}; bool have = false; NiPoint3 wrote{}; float w = 1.0f; };   // (z99z6: w - less the further it hangs off his face)
		std::vector<std::vector<BeardFar>> beardFar;   // z99u: the rest of the beard on his face (his cheeks, jaw, chin past the wrap's reach)
		NiTransform                        teethX;     // z99s: his face's space turned into its teeth's (the game's mouth piece sits in its own)   // z99q: each beard vertex and the face point it rides on, as both were when chosen
		std::vector<NiTransform>           beardX;     // z99n: ... and his face's space turned into the beard's (a beard made for the game's head on a High Poly Head)
		struct GumLink { int sel = -1; std::uint32_t t = 0; LmSkin tk; NiPoint3 off; float g = 0.0f; bool up = false; };
		std::vector<std::vector<int>>      mawNbr;   // z55: the inside of his mouth's neighbours (in mawSel) - its gums' moves spread into the lining round them
		NiPoint3                           gumSumU, gumSumL;   // z55: (for the log - the gums' pull, in his head's right / forward / up)
		int                                gumNU = 0, gumNL = 0;
		NiPointer<BSGeometry>              teeth;   // z53: its teeth - its gums welded to them
		std::vector<GumLink>               gums;
		int                                gumMoved = 0;
		std::vector<float>                 binExcS;   // z54
		std::vector<float>                 lipRestR, lipOpenS;
		double                             idleAt = -1.0;    // z99d: the shaft left his lips at (his face put back; what was read of it kept a while)
		double                             fullAt = 0.0;     // z99c: when the last full pass ran (a second pass on the same frame only puts its result back)
		long                               replays = 0;
		bool                               selBad = false;   // z98: his face read mid-rebuild (a handful of his lips found) - read again shortly
		double                             selAt = 0.0;
		int                                selTries = 0;   // z97: his lips' own distance from his mouth's middle (round it), and how far open they are now (eased)
		// z57: the inside of his mouth attached - its rim to his lips as drawn, its gums to their teeth, its deep part on its bones,
		// everything between spread smoothly from those (one rule for all of it, in place of the shapes, weld and spreading)
		std::vector<NiPoint3>              mawRest;     // (its own vertices as made - on its bones alone)
		std::vector<int>                   mawRim;      // (the face point each rim point is stuck to, in sel; -1 none)
		std::vector<NiPoint3>              mawRimOff;   // (and how far off it, in his head's frame)
		std::vector<NiPoint3>              dbgXf0, dbgXb0;   // 1.2.17s: (the log - each rim point's lip and its own place on its bones, in his head's frame, the first pass)
		float dbgLipMost = 0.0f, dbgBoneMost = 0.0f, dbgUpMost = 0.0f, dbgLowMost = 0.0f; int dbgWorstUp = -1;
		std::vector<int>                   mawGum;      // (its gum link, in gums; -1 none)
		std::vector<char>                  mawByTeeth;  // z71: (right by its teeth - its gums: never pulled in on their own)
		std::vector<NiPoint3>              mawD;        // (each one's move off its bones - kept from pass to pass)
		bool                               mawDInit = false;
		// z58: and the rest of it to his face round it (the balloon's two walls) - each point keeps its place by its three nearest
		// face points, as his face is drawn; on its own bones its back came out through his jaw as his jaw opened
		std::vector<std::uint32_t>         shellV;      // (the face points used, by vertex)
		std::vector<LmSkin>                shellK;
		std::vector<std::array<int, 3>>    mawShell;    // (per mawSel: into shellV; -1 none)
		std::vector<std::array<float, 3>>  mawShellW;
		std::vector<NiPoint3>              mawShellOff; // (head frame)
		int                                mawRimN = 0, mawPinN = 0;
		float                              mawRimMost = 0.0f, mawRimRaw = 0.0f;   // (1.2.17p: and before scaling back)
		float                              gumMost = 0.0f;
		NiPointer<NiAVObject>              headNode;
		// 1.2.17x: (the log) a trace of the last passes, written out round a jump: each pass - when (ms), whether FaceGen rebuilt his
		// face, how far FaceGen moved his face under DeepFit, how far DeepFit moved it and his beard, his head bone's move, the shaft
		struct TraceRow { double t; bool rebuilt; float fgMove, faceOut, beardOut, headMove, shaftRel, mD; bool atMouth; float ph, ex, md; int phI, exI; };   // (1.2.19d: ph / ex / md - his face's lip-sync, expression and modifier values at the pass)   // (not "near" - a Windows macro)
		std::deque<TraceRow>               trace;
		TraceRow                           tr{};
		NiPoint3                           trHead{ 0, 0, 0 };
		int                                trAfter = -1;   // (passes still to write after a jump; -1 none)
		double                             trAt = -1e9;
		NiPoint3                           mouthLocal, fwdLocal, upLocal;   // (his mouth's middle and axes in his head bone's space)
		float                              cheekMax = 0.0f;
		bool                               cheekFill = true;   // z88: (Quick Tuning: cheeks fill round a thick shaft)
		float                              big = 1.0f;         // z88: (Quick Tuning: big-partner stretch)
		float                              bdWrap = 0.0f, bdShape = 0.0f, bdBone = 0.0f, bdRewrote = 0.0f;   // z99v: (the log - the beard's largest moves, and how far it was off what DeepFit wrote)
		long                               bdN = 0, bdOver = 0;
		float                              bdGuard = 0.0f;   // z99z: the most the guard lifted a beard point over his face
		int                                cheekN = 0, mawPulled = 0, mawFront = 0;   // (z99i: mawFront - kept behind his lips' front)
		float                              cheekMost = 0.0f, mawMost = 0.0f, mawFrontMost = 0.0f;
		std::vector<WrapSel>               sel;
		std::vector<std::vector<int>>      nbr;   // z47: each one's neighbours on his face (its triangles), in sel
		float                              selReach = 0.0f;
		// the tube (from the frame)
		std::vector<NiPointer<NiAVObject>> bones;
		std::vector<const NiAVObject*>     boneKey;
		std::vector<const NiTransform*>    drawnKey;
		std::vector<NiTransform>           fallback;
		std::vector<NiPoint3>              local;
		std::vector<float>                 rad;
		NiPoint3                           mouthC;
		NiPoint3                           up{ 0, 0, 1 };   // z45: his face's up (world)
		float                              upperReach = 0.0f, upperClear = 0.0f;
		float                              pad = 0, maxPush = 3, grip = 0, gripDist = 1, shift = 0, drag = 0, ripple = 0, lead = 1, thick = 1;
		float                              upperGrip = 0;   // z99h
		double                             published = 0.0;
		bool                               on = false;
		// the pass's own
		std::vector<NiPoint3>              prevNode;
		std::vector<NiPoint3>              leadV;   // z49: its motion per frame (from the last snapshot that changed)
		double                             prevAt = 0.0;
		float                              prevS = 0.0f, sVel = 0.0f, dragX = 0.0f, dragV = 0.0f;
		bool                               haveS = false;
		// for the log
		int                                passes = 0, rewrote = 0, pushed = 0, gripped = 0, fcChanged = 0, away = 0;
		NiPoint3                           dbgAt[2], dbgMC[2];   // 1.2.17n: (for the jump log - the shaft's middle at his mouth and his mouth's centre, this pass and the last)
		float                              dbgR[2]{}, dbgD[2]{};
		int                                lineOff = 0, lineIn = 0, lineNear = 0, lineFar = 0, lineFarUp = 0;   // z55: (for the log - his lips' line: past the shaft's part at his lips, in it, in grip reach, further)
		float                              lineFarMin = 1e9f;
		float                              deepest = 0.0f, mostDrag = 0.0f;
		std::uint32_t                      lastFc = 0;
		double                             toldAt = 0.0;
	};
	std::mutex                             g_wrapLock;
	std::unordered_map<FormID, WrapState>  g_wrap;
	std::atomic<int>                       g_wrapCount{ 0 };
	double steadyNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	inline bool samePt(const NiPoint3& a, const NiPoint3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

	bool inv3(const NiMatrix3& m, NiMatrix3& out)
	{
		const auto& e = m.entry;
		const float c00 = e[1][1] * e[2][2] - e[1][2] * e[2][1], c01 = e[1][2] * e[2][0] - e[1][0] * e[2][2], c02 = e[1][0] * e[2][1] - e[1][1] * e[2][0];
		const float det = e[0][0] * c00 + e[0][1] * c01 + e[0][2] * c02;
		if (std::fabs(det) < 1e-8f)
			return false;
		const float k = 1.0f / det;
		out.entry[0][0] = c00 * k;
		out.entry[0][1] = (e[0][2] * e[2][1] - e[0][1] * e[2][2]) * k;
		out.entry[0][2] = (e[0][1] * e[1][2] - e[0][2] * e[1][1]) * k;
		out.entry[1][0] = c01 * k;
		out.entry[1][1] = (e[0][0] * e[2][2] - e[0][2] * e[2][0]) * k;
		out.entry[1][2] = (e[0][2] * e[1][0] - e[0][0] * e[1][2]) * k;
		out.entry[2][0] = c02 * k;
		out.entry[2][1] = (e[0][1] * e[2][0] - e[0][0] * e[2][1]) * k;
		out.entry[2][2] = (e[0][0] * e[1][1] - e[0][1] * e[1][0]) * k;
		return true;
	}

	// 1.2.17e: a piece's base shape (FOD), if it has one of its size
	BSFaceGenBaseMorphExtraData* fodOf(BSGeometry* g)
	{
		auto* d = g ? g->AsDynamicTriShape() : nullptr;
		if (!d)
			return nullptr;
		auto& rd = d->GetDynamicTrishapeRuntimeData();
		auto* ed = g->GetExtraData("FOD");
		auto* fd = ed ? netimmerse_cast<BSFaceGenBaseMorphExtraData*>(ed) : nullptr;
		if (!fd || !fd->vertexData || rd.dataSize < 16 || fd->vertexCount != rd.dataSize / 16)
			return nullptr;
		return fd;
	}
	// 1.2.17r: each base shape (FOD) as it was the first time DeepFit saw it - every later set-up starts from that, not from what is
	// in it then. Set up again mid-scene (his face looked at again: 7 times in a scene's first seconds), the shape read then still had
	// the wrap's last moves in it, and they became part of his face for good: his lips stood 8 units off the inside of his mouth
	// (12 at most) - on NPCs, whose faces FaceGen rebuilds nearly every pass
	std::mutex g_fodMx;
	std::unordered_map<const void*, std::pair<NiPointer<NiExtraData>, std::vector<NiPoint3>>> g_fodPristine;
	float fodPristine(BSFaceGenBaseMorphExtraData* fd, std::vector<NiPoint3>& out)   // (returns how far it is from that now)
	{
		out.clear();
		if (!fd || !fd->vertexData || fd->vertexCount == 0)
			return 0.0f;
		std::lock_guard l(g_fodMx);
		auto it = g_fodPristine.find(fd);
		if (it == g_fodPristine.end() || it->second.second.size() != fd->vertexCount) {
			if (g_fodPristine.size() > 400)   // (forget the ones only this list still holds)
				for (auto i = g_fodPristine.begin(); i != g_fodPristine.end();)
					i = (i->second.first && i->second.first->GetRefCount() <= 1) ? g_fodPristine.erase(i) : std::next(i);
			auto& e = g_fodPristine[fd];
			e.first = NiPointer<NiExtraData>(fd);
			e.second.assign(fd->vertexData, fd->vertexData + fd->vertexCount);
			out = e.second;
			return 0.0f;
		}
		out = it->second.second;
		float most = 0.0f;
		for (std::uint32_t i = 0; i < fd->vertexCount; ++i)
			most = std::max(most, len(fd->vertexData[i] - out[i]));
		if (most > 0.001f)   // (put back as it was)
			for (std::uint32_t i = 0; i < fd->vertexCount; ++i)
				fd->vertexData[i] = out[i];
		return most;
	}
	// ... the move on one vertex put in it (its own place there + the move)
	// 1.2.17v: TEST - the base-shape hold off. On an NPC his face is rebuilt on ~86% of passes, and his lips stood 10-16 units off
	// where the scene began (his upper lip too - the wrap's own pushes are 1.4 at most): if a rebuild leaves the hold out, the next
	// pass reads his face 'minus the hold' and adds it again - it grows until its cap (20). Your character's face is rebuilt on ~8%
	// of passes, so it never ran away there
	// 1.2.17w: back on, the runaway fixed - a rebuild's new base is read as 'what is drawn minus the hold' only when that lands
	// nearer where its base was than 'what is drawn' does. A rebuild that left the hold out (NPCs: 86% of passes are rebuilds)
	// read as 'minus the hold' took it off twice, and the next move was added on top of the last: his lips reached 10-16 off
	constexpr bool kFodHold = false;   // (1.2.17z: off again - with it on the inner mouth broke again even with rebuiltBase) (1.2.17y: on again with rebuiltBase - the jump trace: FaceGen rebuilds his face on 88% of passes, each one ~1.26 off what DeepFit wrote; a rebuild landing after the pass showed his face without the wrap for a frame)
	inline NiPoint3 rebuiltBase(const NiPoint3& cur, const NiPoint3& hold, const NiPoint3& oldBase, bool haveOld)
	{
		if (!haveOld || (hold.x == 0.0f && hold.y == 0.0f && hold.z == 0.0f))
			return cur - hold;
		const NiPoint3 a = cur - hold;
		return (len(a - oldBase) <= len(cur - oldBase)) ? a : cur;
	}
	void selHold(BSFaceGenBaseMorphExtraData* fd, const std::vector<NiPoint3>& orig, WrapSel& s)
	{
		if (!kFodHold || !fd || !fd->vertexData || s.i >= orig.size() || s.i >= fd->vertexCount) {
			s.hold = NiPoint3(0, 0, 0);
			return;
		}
		NiPoint3 h = s.disp;
		if (const float hl = len(h); !std::isfinite(hl)) h = NiPoint3(0, 0, 0); else if (hl > 20.0f) h = h * (20.0f / hl);   // (1.2.17g: held, not dropped)
		s.hold = h;
		fd->vertexData[s.i] = orig[s.i] + h;
	}
	// ... and taken off again: its base shape as it was, and off the piece as drawn if a rebuild carried it
	void selUnhold(BSFaceGenBaseMorphExtraData* fd, const std::vector<NiPoint3>& orig, std::vector<WrapSel>& sel, float* v, std::uint32_t n)
	{
		if (fd && fd->vertexData)
			for (auto& s : sel)
				if (s.i < orig.size() && s.i < fd->vertexCount) fd->vertexData[s.i] = orig[s.i];
		for (auto& s : sel) {
			if (v && s.have && s.i < n && !samePt(s.hold, NiPoint3(0, 0, 0))) {
				float* q = v + static_cast<std::size_t>(s.i) * 4;
				if (!samePt(NiPoint3(q[0], q[1], q[2]), s.wrote)) { q[0] -= s.hold.x; q[1] -= s.hold.y; q[2] -= s.hold.z; }
			}
			s.hold = NiPoint3(0, 0, 0);
		}
	}
	// his face as FaceGen left it, where the pass's own positions are still on it
	void wrapRestoreSel(BSGeometry* g, std::vector<WrapSel>& sel, BSFaceGenBaseMorphExtraData* fd = nullptr, const std::vector<NiPoint3>* orig = nullptr)
	{
		auto* d = g ? g->AsDynamicTriShape() : nullptr;
		if (d) {
			auto& rd = d->GetDynamicTrishapeRuntimeData();
			if (rd.dynamicData && rd.dataSize >= 16) {
				BSSpinLockGuard     lk(rd.lock);
				const std::uint32_t n = rd.dataSize / 16;
				float*              v = static_cast<float*>(rd.dynamicData);
				if (orig) selUnhold(fd, *orig, sel, v, n);   // 1.2.17e
				for (auto& s : sel) {
					if (!s.have || s.i >= n)
						continue;
					float* q = v + static_cast<std::size_t>(s.i) * 4;
					if (samePt(NiPoint3(q[0], q[1], q[2]), s.wrote)) {
						q[0] = s.base.x; q[1] = s.base.y; q[2] = s.base.z;
					}
				}
			}
		}
		for (auto& s : sel) {
			s.have = false;
			s.disp = NiPoint3(0, 0, 0);
		}
	}
	// z99z: the beards' base shapes put back as they were (a scene's end, the wrap set up again)
	void fodRestore(WrapState& w)
	{
		for (std::size_t b = 0; b < w.beardFod.size() && b < w.fodOrig.size(); ++b) {
			auto* fd = w.beardFod[b].get();
			if (!fd || !fd->vertexData) continue;
			const std::size_t n = std::min<std::size_t>(fd->vertexCount, w.fodOrig[b].size());
			for (std::size_t i = 0; i < n; ++i) fd->vertexData[i] = w.fodOrig[b][i];
			// z99z5: and the offset taken off the beard as it is drawn now - once his face holds still after the scene the game
			// stops rebuilding the beard, and the last one it built (with DeepFit's offset in it) stayed on him, torn at the chin
			if (b < w.beardG.size() && b < w.fodOff.size())
				if (auto* bd = w.beardG[b] ? w.beardG[b]->AsDynamicTriShape() : nullptr) {
					auto& brd = bd->GetDynamicTrishapeRuntimeData();
					if (brd.dynamicData && brd.dataSize >= 16) {
						BSSpinLockGuard     bl(brd.lock);
						const std::size_t   bnv = std::min<std::size_t>(brd.dataSize / 16, w.fodOff[b].size());
						float*              bvv = static_cast<float*>(brd.dynamicData);
						for (std::size_t i = 0; i < bnv; ++i) {
							const NiPoint3& o2 = w.fodOff[b][i];
							if (o2.x == 0.0f && o2.y == 0.0f && o2.z == 0.0f) continue;
							float* q = bvv + i * 4;
							q[0] -= o2.x; q[1] -= o2.y; q[2] -= o2.z;
						}
					}
				}
			if (b < w.fodOff.size()) std::fill(w.fodOff[b].begin(), w.fodOff[b].end(), NiPoint3(0, 0, 0));
		}
	}
	void wrapRestore(WrapState& w)
	{
		fodRestore(w);   // z99z
		wrapRestoreSel(w.maw.get(), w.mawSel, w.mawFod.get(), &w.mawFodOrig);   // z52 (1.2.17e: and its base shape)
		if (w.teethOn) { wrapRestoreSel(w.teeth.get(), w.teethSel, w.teethFod.get(), &w.teethFodOrig); for (auto& ts : w.teethSel) { ts.have = false; ts.disp = NiPoint3(0, 0, 0); } }   // z99m (1.2.17h: and its base shape)
		for (std::size_t b = 0; b < w.beardG.size() && b < w.beardSel.size(); ++b) {   // z99l
			wrapRestoreSel(w.beardG[b].get(), w.beardSel[b]);
			for (auto& bs : w.beardSel[b]) { bs.have = false; bs.disp = NiPoint3(0, 0, 0); }
			if (b < w.beardFar.size())   // z99u: (the rest of it back where it was, unless something else wrote it since)
				if (auto* bd = w.beardG[b] ? w.beardG[b]->AsDynamicTriShape() : nullptr) {
					auto& brd = bd->GetDynamicTrishapeRuntimeData();
					if (brd.dynamicData && brd.dataSize >= 16) {
						BSSpinLockGuard     bl(brd.lock);
						const std::uint32_t bnv = brd.dataSize / 16;
						float*              bvv = static_cast<float*>(brd.dynamicData);
						for (auto& f : w.beardFar[b]) {
							if (!f.have || f.bi >= bnv) continue;
							float* q = bvv + static_cast<std::size_t>(f.bi) * 4;
							if (samePt(NiPoint3(q[0], q[1], q[2]), f.wrote)) { q[0] = f.rest.x; q[1] = f.rest.y; q[2] = f.rest.z; }
							f.have = false;
						}
					}
				}
		}
		auto* d = w.geo ? w.geo->AsDynamicTriShape() : nullptr;
		if (d) {
			auto& rd = d->GetDynamicTrishapeRuntimeData();
			if (rd.dynamicData && rd.dataSize >= 16) {
				BSSpinLockGuard     lk(rd.lock);
				const std::uint32_t n = rd.dataSize / 16;
				float*              v = static_cast<float*>(rd.dynamicData);
				selUnhold(w.faceFod.get(), w.faceFodOrig, w.sel, v, n);   // 1.2.17e
				for (auto& s : w.sel) {
					if (!s.have || s.i >= n)
						continue;
					float* q = v + static_cast<std::size_t>(s.i) * 4;
					if (samePt(NiPoint3(q[0], q[1], q[2]), s.wrote)) {
						q[0] = s.base.x; q[1] = s.base.y; q[2] = s.base.z;
					}
				}
			}
		}
		for (auto& s : w.sel) {
			s.have = false;
			s.disp = NiPoint3(0, 0, 0);
		}
		w.prevNode.clear();
		w.haveS = false;
		w.dragX = w.dragV = w.sVel = 0.0f;
	}

	// his face's vertices near his mouth (once a face), with their skin and how near his lips' meeting line each is
	std::string mawTriOf(Actor* act);   // (below)
	// z54: where a vertex of a skinned mesh is drawn now, and how a move in its mesh moves it in the world (A)
	bool skinnedNow(BSGeometry* g, const NiPoint3& meshP, const LmSkin& k, NiPoint3& X, NiMatrix3& A)
	{
		auto* si = g ? g->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		auto* sd = si ? si->skinData.get() : nullptr;
		if (!sd || !si->bones || !sd->boneData || !k.ok)
			return false;
		X = NiPoint3(0, 0, 0);
		for (auto& row : A.entry) for (float& e : row) e = 0.0f;
		float wt = 0.0f;
		for (int c = 0; c < 4; ++c) {
			const std::uint16_t b = k.bone[c];
			if (k.w[c] <= 0.0f || b >= sd->bones || !si->bones[b]) continue;
			const NiTransform& bw = (si->boneWorldTransforms && si->boneWorldTransforms[b]) ? *si->boneWorldTransforms[b] : si->bones[b]->world;
			const NiTransform  M = bw * sd->boneData[b].skinToBone;
			X += (M * meshP) * k.w[c];
			for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) A.entry[i][j] += M.rotate.entry[i][j] * M.scale * k.w[c];
			wt += k.w[c];
		}
		return wt > 0.5f;
	}
	// z99r: a skinned piece's mesh -> world through his head bone alone (how a beard, skinned to his head only, is drawn)
	NiTransform headXf(BSGeometry* x)
	{
		NiTransform t;
		if (!x) return t;
		auto* si = x->GetGeometryRuntimeData().skinInstance.get();
		auto* sd = si ? si->skinData.get() : nullptr;
		if (si && sd && si->bones && sd->boneData && sd->bones > 0) {
			std::uint32_t k = 0;
			for (std::uint32_t i = 0; i < sd->bones; ++i) {
				auto* b = si->bones[i];
				if (b && b->name.c_str() && std::strstr(b->name.c_str(), "NPC Head")) { k = i; break; }
			}
			if (auto* b = si->bones[k]) {
				const NiTransform& bw = (si->boneWorldTransforms && si->boneWorldTransforms[k]) ? *si->boneWorldTransforms[k] : b->world;
				return bw * sd->boneData[k].skinToBone;
			}
		}
		return x->world;
	}
	// z55: a skinned mesh's bone list read as one list, or per partition - the way that puts it on his head bone (the inside
	// of his mouth and its teeth were read as one list only: with more than one partition each vertex got another one's
	// bones, the gums' weld aimed at teeth "drawn" 4 units off, and his upper gums were dragged into the middle of his mouth)
	bool skinReadLocal(BSGeometry* g, const std::vector<NiPoint3>& mv, float& errG, float& errL, int& parts)
	{
		errG = errL = -1.0f;
		parts = 0;
		auto* si = g ? g->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		auto* sd = si ? si->skinData.get() : nullptr;
		auto* sp = si ? si->skinPartition.get() : nullptr;
		if (!sd || !sp || !si->bones || !sd->boneData || mv.empty())
			return false;
		parts = static_cast<int>(sp->numPartitions);
		int hb = -1;
		for (std::uint32_t b = 0; b < sd->bones && hb < 0; ++b)
			if (si->bones[b] && si->bones[b]->name.c_str()) {
				std::string nm = si->bones[b]->name.c_str();
				for (auto& cc : nm) cc = static_cast<char>(std::tolower(static_cast<unsigned char>(cc)));
				if (nm.find("npc head") != std::string::npos) hb = static_cast<int>(b);
			}
		if (hb < 0) {   // (no head bone: the old rule)
			LmSkin a, b2;
			const auto m0 = static_cast<std::uint32_t>(mv.size() / 2);
			return vertSkin(g, m0, true, b2) && !vertSkin(g, m0, false, a);
		}
		const NiTransform& hw = (si->boneWorldTransforms && si->boneWorldTransforms[hb]) ? *si->boneWorldTransforms[hb] : si->bones[hb]->world;
		const NiTransform  HM = hw * sd->boneData[hb].skinToBone;
		double sG = 0.0, sL = 0.0;
		int    nG = 0, nL = 0;
		const std::size_t step = std::max<std::size_t>(1, mv.size() / 300);
		for (std::size_t i = 0; i < mv.size(); i += step) {
			const NiPoint3 ref = HM * mv[i];
			LmSkin k; NiPoint3 X; NiMatrix3 A;
			if (vertSkin(g, static_cast<std::uint32_t>(i), false, k) && skinnedNow(g, mv[i], k, X, A)) { sG += len(X - ref); ++nG; }
			if (vertSkin(g, static_cast<std::uint32_t>(i), true, k) && skinnedNow(g, mv[i], k, X, A)) { sL += len(X - ref); ++nL; }
		}
		if (nG) errG = static_cast<float>(sG / nG);
		if (nL) errL = static_cast<float>(sL / nL);
		if (nL == 0) return false;
		if (nG == 0) return true;
		return errL < errG * 0.7f;
	}
	// z99zc: points sorted into cubes - "which points are near this one" without trying every point (the wrap's set-up tried
	// every point of a 12,206-vertex face for each of a face layer's 12,206: 237 ms in one frame)
	struct PtGrid
	{
		float cs = 1.0f;
		std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> m;
		static std::uint64_t key(int x, int y, int z) { return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x) & 0x1FFFFF) << 42) | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y) & 0x1FFFFF) << 21) | static_cast<std::uint64_t>(static_cast<std::uint32_t>(z) & 0x1FFFFF); }
		int cell(float v) const { return static_cast<int>(std::floor(v / cs)); }
		void add(const NiPoint3& p, std::uint32_t id) { m[key(cell(p.x), cell(p.y), cell(p.z))].push_back(id); }
		template <class F>
		void within(const NiPoint3& p, float r, F&& f) const
		{
			const int R = std::max(1, static_cast<int>(std::ceil(r / cs)));
			const int x = cell(p.x), y = cell(p.y), z = cell(p.z);
			for (int dx = -R; dx <= R; ++dx)
				for (int dy = -R; dy <= R; ++dy)
					for (int dz = -R; dz <= R; ++dz)
						if (auto it = m.find(key(x + dx, y + dy, z + dz)); it != m.end())
							for (auto id : it->second) f(id);
		}
	};

	void wrapSelect(Receiver& r, WrapState& w, const Config& c)
	{
		std::vector<NiPoint3> v;
		auto*                 g = r.beardHead.geo.get();
		if (!g || !r.head || !dynVerts(g, v) || v.empty())
			return;
		const NiTransform&         H = r.head->world;
		// z63: his lips' line, lining and lower lip's red told from his face as made (its .tri), not as drawn now - looked for again
		// with his mouth open round the shaft, his lips' line ran through the open air between his lips (32 points on it, not 125,
		// none on his lower lip - nothing of it was gripped and its gap stayed)
		std::vector<NiPoint3> vRest;
		{
			TriFull                               ftf;
			static const std::vector<std::string> noneF;
			if (!r.beardHead.tri.empty() && readTriFull(r.beardHead.tri, ftf, &noneF) && ftf.nv == static_cast<std::int32_t>(v.size()))
				vRest = std::move(ftf.base);
		}
		const std::vector<NiPoint3>& vg = vRest.empty() ? v : vRest;
		std::vector<std::uint32_t> idx;
		for (std::uint32_t i = 0; i < v.size(); ++i)
			if (len(H * (r.beardHead.bind * v[i]) - r.mouthC) < std::max(c.wrapReach, 8.0f))   // (z53: 8 for his cheeks and jaw round the inside of his mouth - the rest only near his lips)
				idx.push_back(i);
		if (idx.empty())
			return;
		// the skin read as one list, or per partition: the way that lands on his face as it is drawn
		const std::uint32_t i0 = idx[idx.size() / 2];
		LmSkin              ka, kb;
		const bool          okA = vertSkin(g, i0, false, ka), okB = vertSkin(g, i0, true, kb);
		auto                off = [&](const LmSkin& k) { return len(drawnAt(r, v[i0], k) - H * (r.beardHead.bind * v[i0])); };
		const bool          local = okB && (!okA || off(kb) < off(ka) * 0.7f);
		int                 lm[4]{ -1, -1, -1, -1 };
		bool                haveLm = stableLandmarks(r, r.beardHead.tri, lm);
		for (int q = 0; q < 4; ++q)
			if (lm[q] < 0 || static_cast<std::size_t>(lm[q]) >= v.size())
				haveLm = false;
		// z55: his lip points kept by head (.tri) from the last time they were found - looked for again later in a scene they
		// were sometimes not found, nothing was gripped for the rest of it and his lower lip stood off the shaft
		bool lmKept = false;
		{
			static std::mutex                                                  lmMx;
			static std::unordered_map<std::string, std::pair<std::size_t, std::array<int, 4>>> lmOf;
			std::lock_guard                                                    lk(lmMx);
			if (haveLm)
				lmOf[r.beardHead.tri] = { v.size(), { lm[0], lm[1], lm[2], lm[3] } };
			else if (auto f = lmOf.find(r.beardHead.tri); f != lmOf.end() && f->second.first == v.size()) {
				for (int q = 0; q < 4; ++q) lm[q] = f->second.second[q];
				haveLm = lmKept = true;
			}
		}
		auto segP = [](const NiPoint3& p, const NiPoint3& a, const NiPoint3& b) {
			const NiPoint3 ab = b - a;
			const float    l2 = dot(ab, ab);
			const float    t = l2 > 1e-8f ? std::clamp(dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
			return a + ab * t;
		};
		// z44: his face's forward, in its mesh - how far behind his lips each vertex is
		const NiTransform HB = H * r.beardHead.bind;
		const NiPoint3    fwd = norm(HB.rotate.Transpose() * r.fy);
		const NiPoint3    mid = HB.Invert() * r.mouthC;
		int onLine = 0, lining = 0;
		for (auto i : idx) {
			WrapSel s;
			s.i = i;
			if (!vertSkin(g, i, local, s.k))
				continue;
			NiPoint3 nearL = mid;
			float    dLine = len(vg[i] - mid) - 1.5f;   // (no lip points: round his mouth's middle)
			if (haveLm) {
				const NiPoint3 &U = vg[lm[0]], &D = vg[lm[1]], &A = vg[lm[2]], &Bc = vg[lm[3]];
				float           dl = 1e30f;
				for (const NiPoint3& c : { segP(vg[i], A, U), segP(vg[i], U, Bc), segP(vg[i], A, D), segP(vg[i], D, Bc) })
					if (const float e = len(vg[i] - c); e < dl) { dl = e; nearL = c; dLine = e; }
				s.grip = std::clamp(1.0f - dl / 0.45f, 0.0f, 1.0f);   // (z44: the line itself - 1.0 took the whole upper lip's red and pulled it in)
				if (s.grip > 0.5f)
					++onLine;
			}
			// z44: behind his lips' line (into his mouth) more than 0.8: his mouth's own lining - left to the lip ring
			const float behind = -dot(vg[i] - nearL, fwd);
			s.behind = behind;
			s.dLine = dLine;
			s.push = std::clamp(1.0f - (behind - 0.8f) / 0.8f, 0.0f, 1.0f);
			// z45: only his lips and round them - his nose and chin are not pushed (it looked unnatural, his nose moving)
			s.push *= std::clamp(1.0f - (dLine - 0.6f) / 0.6f, 0.0f, 1.0f);   // (z46: his lips only - 1.2 + 1 stretched his chin)
			if (s.push < 0.5f)
				++lining;
			w.sel.push_back(s);
		}
		// z56: his lips' line as wide as his face's vertices are apart there - on the game's own heads they sit 0.6 to 1 apart
		// round the lips, and a 0.45 band held 11 of them (his lips stood off the shaft wherever none were)
		float lineBand = 0.45f;
		if (haveLm) {
			std::vector<NiPoint3> nearPts;
			for (auto& s2 : w.sel)
				if (s2.dLine < 1.0f) nearPts.push_back(vg[s2.i]);
			std::vector<float> gaps;
			for (std::size_t a = 0; a < nearPts.size(); ++a) {
				float bd2 = 1e9f;
				for (std::size_t b = 0; b < nearPts.size(); ++b)
					if (a != b) bd2 = std::min(bd2, len(nearPts[a] - nearPts[b]));
				if (bd2 < 1e8f) gaps.push_back(bd2);
			}
			if (gaps.size() >= 5) {
				std::nth_element(gaps.begin(), gaps.begin() + gaps.size() / 2, gaps.end());
				lineBand = std::clamp(1.1f * gaps[gaps.size() / 2], 0.45f, 1.2f);
			}
			if (lineBand > 0.45f) {
				onLine = 0;
				for (auto& s2 : w.sel) {
					s2.grip = std::clamp(1.0f - s2.dLine / lineBand, 0.0f, 1.0f);
					if (s2.grip > 0.5f) ++onLine;
				}
			}
		}
		// z62: his lower lip's red goes with its line onto the shaft (the line alone was gripped - the red below it hung open:
		// the gap under the shaft)
		int redN = 0;
		if (haveLm) {
			const NiPoint3 &U = vg[lm[0]], &D = vg[lm[1]], &A = vg[lm[2]], &Bc = vg[lm[3]];
			auto lowerSeg = [&](const NiPoint3& p, float& dl) {   // (nearest of his lips' four half-lines is one of the lower two)
				float best = 1e30f; int bi = -1, c = 0;
				for (const NiPoint3& q : { segP(p, A, U), segP(p, U, Bc), segP(p, A, D), segP(p, D, Bc) }) {
					if (const float e = len(p - q); e < best) { best = e; bi = c; }
					++c;
				}
				dl = best;
				return bi >= 2;
			};
			std::vector<int> lowLine;
			for (std::size_t k = 0; k < w.sel.size(); ++k) {
				float dl;
				if (w.sel[k].grip > 0.5f && lowerSeg(vg[w.sel[k].i], dl)) lowLine.push_back(static_cast<int>(k));
			}
			if (lowLine.size() >= 2)
				for (std::size_t k = 0; k < w.sel.size(); ++k) {
					auto& s2 = w.sel[k];
					float dl;
					if (s2.grip > 0.5f || !lowerSeg(vg[s2.i], dl) || dl > 1.2f || s2.behind > 0.3f) continue;
					int b0 = -1, b1 = -1; float d0 = 1e30f, d1 = 1e30f;
					for (int o : lowLine) {
						const float d = len(vg[s2.i] - vg[w.sel[static_cast<std::size_t>(o)].i]);
						if (d < d0) { d1 = d0; b1 = b0; d0 = d; b0 = o; } else if (d < d1) { d1 = d; b1 = o; }
					}
					if (b1 < 0) continue;
					s2.follow[0] = b0; s2.follow[1] = b1;
					s2.followW = std::clamp(1.0f - (dl - lineBand) / 0.9f, 0.0f, 1.0f);
					if (s2.followW > 0.0f) ++redN;
				}
		}
		if (haveLm) {
			const NiPoint3 &A = vg[lm[2]], &Bc = vg[lm[3]];
			for (auto& s2 : w.sel) {
				const float dc = std::min(len(vg[s2.i] - A), len(vg[s2.i] - Bc));
				const float t = std::clamp(dc / 1.4f, 0.0f, 1.0f);
				s2.cornerK = 0.3f + 0.7f * t * t * (3.0f - 2.0f * t);
			}
		}
		if (Config::get().debugLog)
			logs::info("DeepFit: shaft wrap - his face: {} points of his lower lip's red go with its line onto the shaft", redN);
		// z98: read while his face was being rebuilt (SMP renaming his head's bones, FaceGen redoing it) only a handful of his lips
		// came out (5 on the line, not 189) and nothing was gripped or pushed - his cheeks never moved for the whole scene. Kept
		// against the best read of this head; a poor one is read again half a second later (a few times)
		{
			static std::mutex                           bestMx;
			static std::unordered_map<std::string, int> bestOn;
			std::lock_guard                             lk(bestMx);
			int&                                        best = bestOn[r.beardHead.tri];
			best = std::max(best, onLine);
			// (z99b: only against this head's own best, and only a big drop - a fixed "at least 15" took a head with 12-28 points
			// on its lips' line as read badly every time, and its face was put back and read again twice a second all scene)
			w.selBad = best >= 20 && onLine < best * 0.3f;
			w.selAt = g_clock;
			if (w.selBad)
				logs::info("DeepFit: shaft wrap - his face read badly ({} of his lips' line found, {} before) - read again shortly", onLine, best);
		}
		if (Config::get().debugLog)
			logs::info("DeepFit: shaft wrap - his face ({}): {} vertices within {:.1f} of his mouth watched, {} along his lips' meeting line (within {:.2f} of it), {} his mouth's lining (not pushed){} (skin read {})",
				r.beardHead.tri, w.sel.size(), c.wrapReach, onLine, lineBand, lining, haveLm ? (lmKept ? " - his lip points as found before" : "") : " - his lip points were not found, so nothing is gripped", local ? "by part" : "as one list");
		// z47: his face's triangles between them - each move is smoothed with its neighbours' (moved one by one, his lips tore
		// and single vertices shot out in spikes)
		w.nbr.assign(w.sel.size(), {});
		std::unordered_map<std::uint32_t, int> at;
		for (std::size_t k = 0; k < w.sel.size(); ++k)
			at[w.sel[k].i] = static_cast<int>(k);
		int links = 0;
		auto* si = g->GetGeometryRuntimeData().skinInstance.get();
		auto* sp = si ? si->skinPartition.get() : nullptr;
		if (sp)
			for (std::uint32_t q = 0; q < sp->numPartitions; ++q) {
				auto&                pp = sp->partitions[q];
				const std::uint16_t* idx = (pp.buffData && pp.buffData->rawIndexData) ? pp.buffData->rawIndexData : pp.triList;
				if (!idx)
					continue;
				for (std::uint32_t t = 0; t + 2 < static_cast<std::uint32_t>(pp.triangles) * 3u; t += 3)
					for (int e = 0; e < 3; ++e) {
						auto a = at.find(idx[t + e]), b = at.find(idx[t + (e + 1) % 3]);
						if (a == at.end() || b == at.end())
							continue;
						auto& na = w.nbr[a->second];
						if (std::find(na.begin(), na.end(), b->second) == na.end()) {
							na.push_back(b->second);
							w.nbr[b->second].push_back(a->second);
							++links;
						}
					}
			}
		if (Config::get().debugLog)
			logs::info("DeepFit: shaft wrap - his face: {} links between them (for smoothing){}", links, links ? "" : " - none found: each moves alone");
		// z52: which of them are his face's outside (its normal facing away from his mouth's middle line) and which his mouth's
		// lining (facing in) - and of the outside, his cheeks and jaw behind his corners
		{
			std::vector<NiPoint3> nrm(w.sel.size(), NiPoint3(0, 0, 0));
			if (sp)
				for (std::uint32_t q = 0; q < sp->numPartitions; ++q) {
					auto&                pp = sp->partitions[q];
					const std::uint16_t* idx = (pp.buffData && pp.buffData->rawIndexData) ? pp.buffData->rawIndexData : pp.triList;
					if (!idx)
						continue;
					for (std::uint32_t t = 0; t + 2 < static_cast<std::uint32_t>(pp.triangles) * 3u; t += 3) {
						const std::uint16_t a0 = idx[t], a1 = idx[t + 1], a2 = idx[t + 2];
						if (a0 >= v.size() || a1 >= v.size() || a2 >= v.size())
							continue;
						const NiPoint3 e1 = v[a1] - v[a0], e2 = v[a2] - v[a0];
						const NiPoint3 fn(e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x);
						for (std::uint16_t a : { a0, a1, a2 })
							if (auto f = at.find(a); f != at.end()) nrm[f->second] += fn;
					}
				}
			// (the way his triangles wind: the skin in front of his lips' line faces forward)
			float sgn = 0.0f;
			for (std::size_t k = 0; k < w.sel.size(); ++k)
				if (w.sel[k].behind < -0.3f) sgn += dot(norm(nrm[k]), fwd);
			const float flip = sgn < 0.0f ? -1.0f : 1.0f;
			int nOut = 0, nCheek = 0;
			for (std::size_t k = 0; k < w.sel.size(); ++k) {
				auto&          s = w.sel[k];
				const NiPoint3 n = norm(nrm[k] * flip);
				NiPoint3       rr = v[s.i] - mid;
				rr = rr - fwd * dot(rr, fwd);
				const NiPoint3 away = len(rr) > 0.3f ? norm(rr) : fwd;
				s.outer = dot(n, away) > 0.1f || (s.behind < 0.0f && dot(n, fwd) > 0.3f);
				s.cheek = s.outer && s.behind > 0.5f && s.dLine > 0.8f;
				nOut += s.outer;
				nCheek += s.cheek;
			}
			if (Config::get().debugLog)
				logs::info("DeepFit: shaft wrap - his face: {} of them his face's outside, {} his cheeks and jaw (they swell to cover the inside of his mouth)", nOut, nCheek);
		}
		// z99l: his beard rides on his face - it followed his face's shapes and bones but not the wrap's moves (pushed out round the
		// shaft, his cheeks swelled), so his face came out through it and it tore at his mouth's corners. Each of its vertices
		// within 1.2 of his face round his mouth takes the move of the point of his face it sits on
		// z99z4: the beards' base shapes put back FIRST, while the beards are still held - z99z put them back after letting go of the
		// beards, and wrote into freed memory when his face had just been rebuilt (crashes later, wherever that memory was used next)
		fodRestore(w);
		w.beardFod.clear(); w.fodOrig.clear(); w.fodOff.clear(); w.fodRaw.clear();
		w.beardG.clear(); w.beardSel.clear(); w.beardK.clear(); w.beardX.clear(); w.beardRest.clear(); w.beardFaceRest.clear(); w.beardFar.clear();
		w.beardNb.clear(); w.beardNbW.clear(); w.faceRestAll.clear();   // z99z
		{
			// z99n: each piece's vertices are in its own space - a game-head beard on a High Poly Head sat ~120 apart from the face's
			// numbers and nothing was found within 1.2 (his beard never rode on the wrap and tore at his mouth). Both are read into
			// his skeleton's space (the space each piece's skin is built from) before they are compared
			// z99o: through his head bone, as each piece is skinned to it (the skeleton's root space read from each piece's skin data
			// put every beard ~108 away - even the ones that matched before)
			auto toRoot = [](RE::BSGeometry* x) {
				NiTransform t;   // (identity)
				if (!x) return t;
				auto* si = x->GetGeometryRuntimeData().skinInstance.get();
				auto* sd = si ? si->skinData.get() : nullptr;
				if (si && sd && si->bones && sd->boneData && sd->bones > 0) {
					std::uint32_t k = 0;
					for (std::uint32_t i = 0; i < sd->bones; ++i) {
						auto* b = si->bones[i];
						const char* nm = b && b->name.c_str() ? b->name.c_str() : "";
						if (std::strstr(nm, "NPC Head")) { k = i; break; }
					}
					if (auto* b = si->bones[k]) {
						const NiTransform* dt = si->boneWorldTransforms ? si->boneWorldTransforms[k] : nullptr;
						t = (dt ? tOf(dt) : wOf(b)) * sd->boneData[k].skinToBone;
						return t;
					}
				}
				return x->world;
			};
			std::vector<NiPoint3> fv;
			const NiTransform fX = toRoot(g);
			if (dynVerts(g, fv) && !fv.empty() && g->parent) {
				const std::vector<NiPoint3> fvRaw = fv;   // z99q
				for (auto& p : fv) p = fX * p;
				for (auto& ch : g->parent->GetChildren()) {
					auto* bg = ch ? ch->AsGeometry() : nullptr;
					if (!bg || bg == g) continue;
					std::string nm = bg->name.c_str() ? bg->name.c_str() : "";
					for (auto& cc : nm) cc = static_cast<char>(std::tolower(static_cast<unsigned char>(cc)));
					// 1.2.16: not on a rigged face (the game's own heads, COR / High Poly COTR): there the face's lips and jaw move by its
					// rig shapes and the beard follows them by its own through MFEE; carried on the wrap as well it was put where the
					// face points took it and the game's own beard result thrown away ("found moved by something else after DeepFit wrote
					// it 90% of the time") - on High Poly COTR's face it tore into dark shards round his mouth. Turning the wrap off
					// stopped it. Riding stays for High Poly Head's faces (moved by real bones), where it was made for.
					if (!r.rig.empty() && nm.find("beard") != std::string::npos) {
						if (Config::get().debugLog)
							logs::info("DeepFit: shaft wrap - his face: {} not carried on the wrap (a rigged face - it follows through MFEE)", bg->name.c_str());
						continue;
					}
					if (!bg->AsDynamicTriShape()) {
						if (nm.find("beard") != std::string::npos && Config::get().debugLog)   // z99n
							logs::info("DeepFit: shaft wrap - his face: {} can't ride on it (not a shape the game lets change)", bg->name.c_str());
						continue;
					}
					// (1.2.16: the game's mouth piece never rides on the wrap - High Poly COTR's sits right behind his lips' lining, 5,960
					// of its 8,973 vertices were within reach and took his cheeks' swelling and his lips' push: its teeth and gums came
					// out through his face. With "TeethOnLips" it rides with his lips' line, as before.)
					if (nm.find("mouth") != std::string::npos ||   // z99n: (the game's teeth and tongue - they ride with his lips' line instead)
						nm.find("maw") != std::string::npos || nm.find("teeth") != std::string::npos || nm.find("tongue") != std::string::npos ||
						nm.find("eye") != std::string::npos || nm.find("brow") != std::string::npos || nm.find("hair") != std::string::npos || nm.find("lash") != std::string::npos)
						continue;
					std::vector<NiPoint3> bv;
					if (!dynVerts(bg, bv) || bv.empty()) continue;
					const std::vector<NiPoint3> bvRaw = bv;   // z99q
					const NiTransform bX = toRoot(bg);
					for (auto& p : bv) p = bX * p;
					std::vector<WrapSel> bs; std::vector<int> bk;
					std::vector<WrapState::BeardFar> farB;   // z99u
					float nearest = 1e30f;
					const float reachB = nm.find("beard") != std::string::npos ? 2.0f : 1.2f;   // z99q: (a beard sits a little off his skin)
					PtGrid selG; selG.cs = reachB;   // z99zc
					for (std::size_t k = 0; k < w.sel.size(); ++k)
						if (w.sel[k].i < fv.size()) selG.add(fv[w.sel[k].i], static_cast<std::uint32_t>(k));
					PtGrid faceG; faceG.cs = 1.6f;   // z99zc: (his whole face - built only for a beard)
					if (nm.find("beard") != std::string::npos)
						for (std::uint32_t f = 0; f < fv.size(); ++f) faceG.add(fv[f], f);
					for (std::uint32_t i = 0; i < bv.size(); ++i) {
						float best = reachB * reachB; int bi = -1;
						selG.within(bv[i], reachB, [&](std::uint32_t k) {
							const NiPoint3 d = bv[i] - fv[w.sel[k].i];
							const float dd = dot(d, d);
							nearest = std::min(nearest, dd);
							if (dd < best || (dd == best && static_cast<int>(k) < bi)) { best = dd; bi = static_cast<int>(k); }
						});
						if (bi < 0) {   // z99u: past the wrap's reach - on the nearest point of his whole face, if near one
							if (nm.find("beard") == std::string::npos) continue;
							// z99z6: out to 6 (the back of the beard under his jaw hangs past 2 off his face - it stayed where it was while his
							// jaw dropped, and his chin came out of it at the bottom), following less the further off it hangs
							float bf = 6.0f * 6.0f; int fi = -1;
							faceG.within(bv[i], 6.0f, [&](std::uint32_t f) {   // z99zc
								const NiPoint3 d = bv[i] - fv[f];
								const float dd = dot(d, d);
								if (dd < bf || (dd == bf && static_cast<int>(f) < fi)) { bf = dd; fi = static_cast<int>(f); }
							});
							if (fi >= 0) {
								WrapState::BeardFar bf2;
								bf2.bi = i; bf2.fi = static_cast<std::uint32_t>(fi); bf2.rest = bvRaw[i]; bf2.faceRest = fvRaw[static_cast<std::size_t>(fi)];
								bf2.w = std::clamp((6.0f - std::sqrt(bf)) / (6.0f - reachB), 0.0f, 1.0f);   // z99z6
								vertSkin(g, bf2.fi, false, bf2.k);
								farB.push_back(bf2);
							}
							continue;
						}
						WrapSel x; x.i = i;
						bs.push_back(x); bk.push_back(bi);
					}
					if (bs.size() < 8 && farB.size() < 8) {
						if (Config::get().debugLog)   // z99n
							logs::info("DeepFit: shaft wrap - his face: {} ({} vertices) not on his face round his mouth - {} of them within 1.2, nearest {:.1f} away",
								bg->name.c_str() ? bg->name.c_str() : "?", bv.size(), bs.size(), std::sqrt(nearest));
						continue;
					}
					if (Config::get().debugLog)
						logs::info("DeepFit: shaft wrap - his face: {} ({} of its {} vertices) rides on it round his mouth, {} more on the rest of his face", bg->name.c_str() ? bg->name.c_str() : "?", bs.size(), bv.size(), farB.size());
					{   // z99q
						std::vector<NiPoint3> br, fr;
						for (std::size_t j = 0; j < bs.size(); ++j) {
							br.push_back(bvRaw[bs[j].i]);
							fr.push_back(fvRaw[w.sel[static_cast<std::size_t>(bk[j])].i]);
						}
						w.beardRest.push_back(std::move(br)); w.beardFaceRest.push_back(std::move(fr));
					}
					w.beardG.emplace_back(bg); w.beardSel.push_back(std::move(bs)); w.beardK.push_back(std::move(bk));
					w.beardX.push_back(bX.Invert() * fX);
					{   // z99z: its base shape (FOD), if it has one of the same size
						BSFaceGenBaseMorphExtraData* fd = nullptr;
						if (auto* ed = bg->GetExtraData("FOD"))
							fd = netimmerse_cast<BSFaceGenBaseMorphExtraData*>(ed);
						if (fd && (!fd->vertexData || fd->vertexCount != bv.size())) fd = nullptr;
						w.beardFod.emplace_back(fd);
						std::vector<NiPoint3> orig;
						if (fd) {
							const float drift = fodPristine(fd, orig);   // 1.2.17r
							if (Config::get().debugLog && drift > 0.01f)
								logs::info("DeepFit: shaft wrap - his face: {} - its base shape still had {:.2f} of an earlier move in it - put back (1.2.17r)", bg->name.c_str() ? bg->name.c_str() : "?", drift);
						}
						w.fodOff.emplace_back(orig.size(), NiPoint3(0, 0, 0));
						w.fodRaw.emplace_back(bvRaw.begin(), bvRaw.end());
						w.fodOrig.push_back(std::move(orig));
						if (Config::get().debugLog)
							logs::info("DeepFit: shaft wrap - his face: {} - its base shape {}", bg->name.c_str() ? bg->name.c_str() : "?", fd ? "found (DeepFit's moves go into it too)" : "not found (written as it is drawn only)");
					}
					w.beardFar.push_back(std::move(farB));   // z99u
					{   // z99z: the face vertices under each beard vertex (the nearest, up to 10, within 1.6) - the guard below keeps the beard
						// over all of them, not only over the one it rides on: between two beard points his face bulged out through it
						std::vector<std::vector<std::uint32_t>> nb(bv.size());
						std::vector<std::vector<float>>         nbw(bv.size());   // z99z8
						if (nm.find("beard") != std::string::npos) {
							std::vector<std::pair<float, std::uint32_t>> cand;
							for (std::uint32_t i = 0; i < bv.size(); ++i) {
								cand.clear();
								faceG.within(bv[i], 1.6f, [&](std::uint32_t f) {   // z99zc
									const NiPoint3 d = bv[i] - fv[f];
									const float    dd = dot(d, d);
									if (dd < 1.6f * 1.6f) cand.emplace_back(dd, f);
								});
								if (cand.size() > 10) {
									std::partial_sort(cand.begin(), cand.begin() + 10, cand.end());
									cand.resize(10);
								}
								for (auto& [dd, f] : cand) { nb[i].push_back(f); nbw[i].push_back(1.0f / (std::sqrt(dd) + 0.25f)); }
							}
						}
						w.beardNb.push_back(std::move(nb));
						w.beardNbW.push_back(std::move(nbw));   // z99z8
						if (w.faceRestAll.empty()) w.faceRestAll = fvRaw;
					}
				}
			}
		}
		// z52: the inside of his mouth (DeepFit's lining - not its teeth or tongue) beside his face: kept inside it
		w.maw.reset();
		w.mawSel.clear();
		w.mawFod.reset();   // 1.2.17e (put back by wrapRestore before this)
		w.mawFodOrig.clear();
		if (auto* fn = g->parent)
			for (auto& ch : fn->GetChildren()) {
				auto* mg = ch ? ch->AsGeometry() : nullptr;
				if (!mg || !mg->AsDynamicTriShape())
					continue;
				std::string nm = mg->name.c_str() ? mg->name.c_str() : "";
				for (auto& cc : nm) cc = static_cast<char>(std::tolower(static_cast<unsigned char>(cc)));
				if (nm.find("maw") == std::string::npos || nm.find("teeth") != std::string::npos || nm.find("tongue") != std::string::npos)
					continue;
				std::vector<NiPoint3> mv;
				if (!dynVerts(mg, mv) || mv.empty())
					continue;
				float      meG = 0.0f, meL = 0.0f;
				int        mParts = 0;
				const bool ml = skinReadLocal(mg, mv, meG, meL, mParts);
				if (Config::get().debugLog)
					logs::info("DeepFit: shaft wrap - the inside of his mouth's skin read {} ({} parts; off his head bone {:.2f} as one list, {:.2f} per part)", ml ? "per part" : "as one list", mParts, meG, meL);
				for (std::uint32_t i = 0; i < mv.size(); ++i) {
					WrapSel s;
					s.i = i;
					if (vertSkin(mg, i, ml, s.k))
						w.mawSel.push_back(s);
				}
				w.maw.reset(mg);
				if (auto* mfd = fodOf(mg)) {   // 1.2.17e
					w.mawFod.reset(mfd);
					const float drift = fodPristine(mfd, w.mawFodOrig);   // 1.2.17r
					if (Config::get().debugLog && drift > 0.01f)
						logs::info("DeepFit: shaft wrap - the inside of his mouth: its base shape still had {:.2f} of an earlier move in it - put back (1.2.17r)", drift);
				}
				if (Config::get().debugLog)
					logs::info("DeepFit: shaft wrap - the inside of his mouth: its base shape {}", w.mawFod ? "found (the wrap's moves go into it too - 1.2.17e)" : "not found");
				{   // z55: its neighbours
					std::unordered_map<std::uint32_t, int> mi;
					for (std::size_t j = 0; j < w.mawSel.size(); ++j) mi[w.mawSel[j].i] = static_cast<int>(j);
					w.mawNbr.assign(w.mawSel.size(), {});
					auto* msi2 = mg->GetGeometryRuntimeData().skinInstance.get();
					auto* msp = msi2 ? msi2->skinPartition.get() : nullptr;
					if (msp)
						for (std::uint32_t q = 0; q < msp->numPartitions; ++q) {
							auto&                pp = msp->partitions[q];
							const std::uint16_t* idx = (pp.buffData && pp.buffData->rawIndexData) ? pp.buffData->rawIndexData : pp.triList;
							if (!idx) continue;
							for (std::uint32_t t = 0; t + 2 < static_cast<std::uint32_t>(pp.triangles) * 3u; t += 3)
								for (int e = 0; e < 3; ++e) {
									auto a = mi.find(idx[t + e]), b = mi.find(idx[t + (e + 1) % 3]);
									if (a == mi.end() || b == mi.end()) continue;
									auto& na = w.mawNbr[a->second];
									if (std::find(na.begin(), na.end(), b->second) == na.end()) { na.push_back(b->second); w.mawNbr[b->second].push_back(a->second); }
								}
						}
				}
				if (Config::get().debugLog)
					logs::info("DeepFit: shaft wrap - the inside of his mouth ({}): {} of its {} vertices kept inside his face", mg->name.c_str(), w.mawSel.size(), mv.size());
				break;
			}
		// z53: its gums welded to its teeth - each gum point (the lining within 0.85 of a tooth, by its own .tri files) keeps
		// its place by the nearest tooth, whatever else moves it (its bones and shapes dragged the gums out with his lips)
		w.teeth.reset();
		w.gums.clear();
		if (w.maw)
			if (auto* fn = g->parent)
				for (auto& ch : fn->GetChildren()) {
					auto* tg = ch ? ch->AsGeometry() : nullptr;
					if (!tg || !tg->AsDynamicTriShape()) continue;
					std::string nm = tg->name.c_str() ? tg->name.c_str() : "";
					for (auto& cc : nm) cc = static_cast<char>(std::tolower(static_cast<unsigned char>(cc)));
					if (nm.find("maw") == std::string::npos || nm.find("teeth") == std::string::npos) continue;
					const std::string mawT = mawTriOf(r.actor.get() ? r.actor.get()->As<Actor>() : nullptr);
					if (mawT.empty()) break;
					// z69: its own teeth's .tri - the set it wears (DF_ArgonianMawTeethTegu: ...mawteethtegu.tri). The plain set's was
					// read for every set, and the tegu teeth sat 2 units off it: 800 of the Argonian's 1002 gum points left unwelded
					const std::string tSuffix = nm.substr(nm.find("teeth") + 5);
					auto teethName = [&](const std::string& suf) {
						std::string t = mawT;
						if (const auto at2 = t.rfind(".tri"); at2 != std::string::npos) t.insert(at2, "teeth" + suf);
						return t;
					};
					std::string teethT = teethName(tSuffix);
					TriFull mtf, ttf;
					static const std::vector<std::string> noneT;
					bool teethRead = readTriFull(teethT, ttf, &noneT) && ttf.nv > 0;
					if (!teethRead && !tSuffix.empty()) {
						teethT = teethName("");
						teethRead = readTriFull(teethT, ttf, &noneT) && ttf.nv > 0;
					}
					if (!readTriFull(mawT, mtf, &noneT) || !teethRead || mtf.nv <= 0) {
						if (Config::get().debugLog) logs::info("DeepFit: shaft wrap - its gums not welded to its teeth ({} / {} not read)", mawT, teethT);
						break;
					}
					std::unordered_map<std::uint32_t, int> selOf;
					for (std::size_t j = 0; j < w.mawSel.size(); ++j) selOf[w.mawSel[j].i] = static_cast<int>(j);
					std::vector<NiPoint3> tvS;
					float      teG = 0.0f, teL = 0.0f;
					int        tParts = 0;
					const bool tl = dynVerts(tg, tvS) && skinReadLocal(tg, tvS, teG, teL, tParts);
					if (Config::get().debugLog)
						logs::info("DeepFit: shaft wrap - its teeth's skin read {} ({} parts; off his head bone {:.2f} as one list, {:.2f} per part)", tl ? "per part" : "as one list", tParts, teG, teL);
					float zMidT = 0.0f;   // (its upper teeth above this, lower below)
					for (int j = 0; j < ttf.nv; ++j) zMidT += ttf.base[j].z;
					zMidT /= static_cast<float>(ttf.nv);
					for (int i = 0; i < mtf.nv; ++i) {
						auto f = selOf.find(static_cast<std::uint32_t>(i));
						if (f == selOf.end()) continue;
						float bd = 1e9f; int bj = -1;
						for (int j = 0; j < ttf.nv; ++j)
							if (const float d = (mtf.base[i] - ttf.base[j]).Length(); d < bd) { bd = d; bj = j; }
						if (bj < 0 || bd > 0.85f) continue;
						WrapState::GumLink gl;
						gl.sel = f->second;
						gl.t = static_cast<std::uint32_t>(bj);
						gl.off = mtf.base[i] - ttf.base[bj];
						gl.g = std::clamp(1.0f - (bd - 0.35f) / 0.5f, 0.0f, 1.0f);
						gl.up = ttf.base[bj].z >= zMidT;
						if (gl.g > 0.0f && vertSkin(tg, gl.t, tl, gl.tk)) w.gums.push_back(gl);
					}
					// z54: each gum's place by its tooth taken from where both are drawn now (as his mouth starts to open), in the
					// tooth's own frame - from the .tri files it read 4 units off on this mouth (its files and the game's meshes do
					// not sit in the same place), and the gums were thrown 4 units every frame
					{
						std::vector<NiPoint3> gv, tv2;
						int bad = 0;
						std::vector<float> errs;
						if (dynVerts(w.maw.get(), gv) && dynVerts(tg, tv2)) {
							std::vector<WrapState::GumLink> kept;
							for (auto& gl : w.gums) {
								const auto& ms = w.mawSel[static_cast<std::size_t>(gl.sel)];
								if (ms.i >= gv.size() || gl.t >= tv2.size()) { ++bad; continue; }
								NiPoint3 Xg, Xt; NiMatrix3 Ag, At, Ati;
								if (!skinnedNow(w.maw.get(), gv[ms.i], ms.k, Xg, Ag) || !skinnedNow(tg, tv2[gl.t], gl.tk, Xt, At) || !inv3(At, Ati)) { ++bad; continue; }
								const NiPoint3 offNow = Ati * (Xg - Xt);
								errs.push_back(len(offNow - gl.off));
								if (len(Xg - Xt) > 1.5f) { ++bad; continue; }   // (not right by its tooth now - left alone)
								gl.off = offNow;
								kept.push_back(gl);
							}
							w.gums.swap(kept);
						} else
							w.gums.clear();
						float med = 0.0f;
						if (!errs.empty()) { std::nth_element(errs.begin(), errs.begin() + errs.size() / 2, errs.end()); med = errs[errs.size() / 2]; }
						if (Config::get().debugLog)
							logs::info("DeepFit: shaft wrap - its gums: {} points welded to its teeth ({}; {} left alone; its files sat {:.2f} off the game's meshes)", w.gums.size(), tg->name.c_str(), bad, med);
					}
					w.teeth.reset(tg);
					break;
				}
		// z57: the inside of his mouth's attachment (see WrapState)
		w.mawRest.clear(); w.mawRim.clear(); w.mawRimOff.clear(); w.mawGum.clear(); w.mawD.clear(); w.dbgXf0.clear(); w.dbgXb0.clear();
		w.mawDInit = false;
		w.mawRimN = 0;
		if (w.maw && !w.mawSel.empty() && r.head) {
			const std::size_t     nM = w.mawSel.size();
			std::vector<NiPoint3> gv;
			if (dynVerts(w.maw.get(), gv)) {
				w.mawRest.resize(nM);
				w.mawRim.assign(nM, -1);
				w.mawRimOff.assign(nM, NiPoint3(0, 0, 0));
				w.mawGum.assign(nM, -1);
				w.mawD.assign(nM, NiPoint3(0, 0, 0));
				TriFull                               mtf;
				static const std::vector<std::string> none3;
				const std::string                     mawT = mawTriOf(r.actor.get() ? r.actor.get()->As<Actor>() : nullptr);
				const bool triOk = !mawT.empty() && readTriFull(mawT, mtf, &none3) && mtf.nv == static_cast<std::int32_t>(gv.size());
				for (std::size_t j = 0; j < nM; ++j) {
					const auto i = w.mawSel[j].i;
					w.mawRest[j] = i < gv.size() ? (triOk ? mtf.base[i] : gv[i]) : NiPoint3(0, 0, 0);
				}
				std::vector<NiPoint3> fX(w.sel.size());
				std::vector<char>     fOk(w.sel.size(), 0);
				for (std::size_t k = 0; k < w.sel.size(); ++k) {
					NiMatrix3 A;
					if (w.sel[k].i < v.size()) fOk[k] = skinnedNow(g, v[w.sel[k].i], w.sel[k].k, fX[k], A);
				}
				const NiMatrix3 HtR = r.head->world.rotate.Transpose();
				// z65: its rim is built on his face's own inner lip edge - the same points, vertex for vertex, in both .tri files: each
				// rim point stuck to its twin with no gap (found by nearness while his mouth was open, they took the next face point
				// along and kept the gap between: the triangles at his lip corners and the lining poking out by them)
				int twinN = 0;
				if (triOk && !vRest.empty()) {
					std::vector<std::pair<NiPoint3, int>> lipRest;
					for (std::size_t k = 0; k < w.sel.size(); ++k)
						if (w.sel[k].dLine < 1.5f && w.sel[k].i < vRest.size()) lipRest.emplace_back(vRest[w.sel[k].i], static_cast<int>(k));
					for (std::size_t j = 0; j < nM; ++j) {
						float bd2 = 0.02f; int bk2 = -1;
						for (auto& [p2, k2] : lipRest)
							if (const float d2 = len(w.mawRest[j] - p2); d2 < bd2) { bd2 = d2; bk2 = k2; }
						if (bk2 >= 0) { w.mawRim[j] = bk2; w.mawRimOff[j] = NiPoint3(0, 0, 0); ++twinN; ++w.mawRimN; }
					}
				}
				// z67: a snout's maw - its rim found from where both are made (at rest), not where they stand now: read with his mouth open
				// round the shaft, 1300 of its 1900 points were within reach of his long lips' line and stuck to them - the lining stood
				// out of his muzzle. (A human maw keeps the nearness - it fits)
				bool restRim = false;
				{
					std::string mk = mawT;
					for (auto& c : mk) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					restRim = triOk && !vRest.empty() && mk.find("humanmaw") == std::string::npos && mk.find("humanfemalemaw") == std::string::npos;
				}
				if (restRim) {
					const NiMatrix3& bR = r.beardHead.bind.rotate;
					const float      bS = r.beardHead.bind.scale;
					// z99m: not its gums (welded to its teeth), and nearer his lips' line (0.4 of a point within 0.6 of it, was 0.6 of
					// one within 1.0) - a Khajiit's maw had 760 of its 1428 points stuck to his lips: the lining followed his upper lip
					// up through it as it rode over the shaft, and its gums were dragged up over his teeth
					std::vector<char> gumNow(nM, 0);
					for (const auto& gl : w.gums)
						if (gl.g > 0.5f && gl.sel >= 0 && static_cast<std::size_t>(gl.sel) < nM) gumNow[static_cast<std::size_t>(gl.sel)] = 1;
					for (std::size_t j = 0; j < nM; ++j) {
						if (w.mawRim[j] >= 0 || gumNow[j]) continue;
						float bd = 0.4f; int bk = -1;
						for (std::size_t k = 0; k < w.sel.size(); ++k)
							if (w.sel[k].dLine < 0.6f && w.sel[k].i < vRest.size())
								if (const float d = len(w.mawRest[j] - vRest[w.sel[k].i]); d < bd) { bd = d; bk = static_cast<int>(k); }
						if (bk >= 0) {
							w.mawRim[j] = bk;
							w.mawRimOff[j] = bR * ((w.mawRest[j] - vRest[w.sel[static_cast<std::size_t>(bk)].i]) * bS);
							++w.mawRimN;
						}
					}
				}
				for (std::size_t j = 0; j < nM && !restRim; ++j) {
					if (w.mawRim[j] >= 0) continue;
					const auto i = w.mawSel[j].i;
					NiPoint3   Xm; NiMatrix3 Am;
					if (i >= gv.size() || !skinnedNow(w.maw.get(), gv[i], w.mawSel[j].k, Xm, Am)) continue;
					float bd = 0.8f; int bk = -1;   // (its rim: the lining within 0.8 of his lips - z60: 0.35 of any face point found 52, and the rest of
					                                // its rim stayed where it was made while his lips opened round the shaft)
					for (std::size_t k = 0; k < fX.size(); ++k)
						if (fOk[k] && w.sel[k].dLine < 1.0f) if (const float d = len(Xm - fX[k]); d < bd) { bd = d; bk = static_cast<int>(k); }
					if (bk >= 0) {
						w.mawRim[j] = bk;
						w.mawRimOff[j] = HtR * (Xm - fX[static_cast<std::size_t>(bk)]);
						++w.mawRimN;
					}
				}
				// z58: the rest to his face round it
				w.shellV.clear(); w.shellK.clear();
				w.mawShell.assign(nM, { -1, -1, -1 });
				w.mawShellW.assign(nM, { 0.0f, 0.0f, 0.0f });
				w.mawShellOff.assign(nM, NiPoint3(0, 0, 0));
				int shN = 0;
				{
					const NiTransform& Hb = r.head->world;
					std::vector<std::uint32_t> cand;
					std::vector<NiPoint3>      cX;
					std::vector<LmSkin>        cK;
					for (std::uint32_t i = 0; i < v.size(); ++i) {
						if (len(Hb * (r.beardHead.bind * v[i]) - r.mouthC) > 12.0f) continue;
						LmSkin k; NiPoint3 X; NiMatrix3 A;
						if (!vertSkin(g, i, local, k) || !skinnedNow(g, v[i], k, X, A)) continue;
						cand.push_back(i); cX.push_back(X); cK.push_back(k);
					}
					std::unordered_map<std::uint32_t, int> slot;
					for (std::size_t j = 0; j < nM; ++j) {
						if (w.mawRim[j] >= 0) continue;
						const auto i = w.mawSel[j].i;
						NiPoint3   Xm; NiMatrix3 Am;
						if (i >= gv.size() || !skinnedNow(w.maw.get(), gv[i], w.mawSel[j].k, Xm, Am)) continue;
						int   bi[3] = { -1, -1, -1 };
						float bd[3] = { 1e9f, 1e9f, 1e9f };
						for (std::size_t c = 0; c < cX.size(); ++c) {
							const float d = len(Xm - cX[c]);
							if (d >= bd[2]) continue;
							int at = 2;
							while (at > 0 && d < bd[at - 1]) { bd[at] = bd[at - 1]; bi[at] = bi[at - 1]; --at; }
							bd[at] = d; bi[at] = static_cast<int>(c);
						}
						if (bi[2] < 0 || bd[0] > 4.0f) continue;
						float ws = 0.0f, wv[3];
						NiPoint3 Xf(0, 0, 0);
						for (int q = 0; q < 3; ++q) { wv[q] = 1.0f / std::max(bd[q], 0.05f); ws += wv[q]; }
						for (int q = 0; q < 3; ++q) {
							wv[q] /= ws;
							Xf += cX[static_cast<std::size_t>(bi[q])] * wv[q];
							const std::uint32_t fv = cand[static_cast<std::size_t>(bi[q])];
							auto f = slot.find(fv);
							int  sl;
							if (f == slot.end()) { sl = static_cast<int>(w.shellV.size()); slot[fv] = sl; w.shellV.push_back(fv); w.shellK.push_back(cK[static_cast<std::size_t>(bi[q])]); }
							else sl = f->second;
							w.mawShell[j][q] = sl;
							w.mawShellW[j][q] = wv[q];
						}
						w.mawShellOff[j] = HtR * (Xm - Xf);
						++shN;
					}
				}
				int gN = 0;
				w.mawByTeeth.assign(nM, 0);
				for (const auto& gl : w.gums)
					if (gl.g > 0.5f && gl.sel >= 0 && static_cast<std::size_t>(gl.sel) < nM) w.mawByTeeth[static_cast<std::size_t>(gl.sel)] = 1;
				for (std::size_t q = 0; q < w.gums.size(); ++q)
					// z68: off - its gums stay with the lining round them (his face's shell), not pulled onto the teeth: the teeth are moved
					// on their own (teeth sliders, their open shape) and the gums were dragged 2.5 - 6 units after them, off the lining
					if (false && w.gums[q].g > 0.95f && w.gums[q].sel >= 0 && static_cast<std::size_t>(w.gums[q].sel) < nM && w.mawRim[w.gums[q].sel] < 0) {   // z59: (only the gum itself - right on the teeth: 0.5 took 644 points, two thirds of the lining, onto the teeth)
						w.mawGum[w.gums[q].sel] = static_cast<int>(q);
						++gN;
					}
				if (Config::get().debugLog)
					logs::info("DeepFit: shaft wrap - the inside of his mouth attached: {} rim points to his lips ({} on their twin), {} gum points to their teeth, {} to his face round it ({} face points), the rest spread between (its own shape {})", w.mawRimN, twinN, gN, shN, w.shellV.size(), triOk ? "from its .tri" : "as drawn now - its .tri not read");
			}
		}
		// z99m: "Teeth ride with his lips" - each of DeepFit's teeth's vertices rides on the four nearest points of his lips' line on
		// its own side (upper teeth on his upper lip, lower on his lower), by how far those have moved since now: a vanilla
		// Argonian's teeth followed their own shapes and floated off his jaw as it opened
		w.teethOn = false;
		w.teethSel.clear(); w.teethA.clear(); w.teethW.clear(); w.teethSet.clear(); w.lineSet.clear();
		w.teethFod.reset(); w.teethFodOrig.clear();   // 1.2.17h (put back by wrapRestore before this)
		// z99n: a head without DeepFit's own mouth (a vanilla Argonian) - its teeth are the game's mouth piece (MaleMouthArgonian:
		// its teeth and tongue): no teeth were found, the option did nothing (and the piece rode on his face as a beard instead)
		if (c.teethOnLips && !w.teeth && g->parent)
			for (auto& ch : g->parent->GetChildren()) {
				auto* tg = ch ? ch->AsGeometry() : nullptr;
				if (!tg || tg == g || !tg->AsDynamicTriShape()) continue;
				std::string nm = tg->name.c_str() ? tg->name.c_str() : "";
				for (auto& cc : nm) cc = static_cast<char>(std::tolower(static_cast<unsigned char>(cc)));
				if (nm.find("mouth") != std::string::npos && nm.find("maw") == std::string::npos) { w.teeth.reset(tg); break; }
			}
		if (c.teethOnLips && !w.teeth && Config::get().debugLog)
			logs::info("DeepFit: shaft wrap - its teeth ride with his lips: no (no teeth found on this head)");
		if (c.teethOnLips && w.teeth && !haveLm && Config::get().debugLog)
			logs::info("DeepFit: shaft wrap - its teeth ride with his lips: no (his lip points aren't known)");
		if (c.teethOnLips && w.teeth && haveLm) {
			std::vector<NiPoint3> tv;
			if (dynVerts(w.teeth.get(), tv) && !tv.empty()) {
				// z99s: read in his face's space - the game's mouth piece (a vanilla Argonian's) keeps its vertices in its own: none
				// was within 3 of his lips' line ("0 of their 478 vertices") and the option did nothing
				const std::vector<NiPoint3> tvRaw = tv;
				const NiTransform tF = headXf(g).Invert() * headXf(w.teeth.get());
				for (auto& p : tv) p = tF * p;
				w.teethX = tF.Invert();
				const NiPoint3 &U = v[lm[0]], &D = v[lm[1]], &A = v[lm[2]], &Bc = v[lm[3]];
				// z99x: upper or lower by which side of his mouth's closing line it lies - the plane through his lips' corners and the
				// middle of his lips' front, facing up his face (the side his eyes are). The nearest-half-line test put most of a
				// snout's teeth with his upper lip (117 upper, 27 lower), and the lower teeth floated over his dropped jaw. Each tooth
				// rides on the four nearest points of his face on its own side - not only his lips' line: his lower jaw's inside too,
				// so the lower teeth go down with his jaw
				const NiPoint3 Mf = (U + D) * 0.5f, Mc = (A + Bc) * 0.5f;
				NiPoint3       fwdF = Mf - Mc;
				NiPoint3       acr = Bc - A;
				NiPoint3       upF(acr.y * fwdF.z - acr.z * fwdF.y, acr.z * fwdF.x - acr.x * fwdF.z, acr.x * fwdF.y - acr.y * fwdF.x);
				if (len(upF) < 1e-4f) upF = NiPoint3(0, 0, 1);
				upF = norm(upF);
				{   // (pointing up his face: the most of his face lies that way)
					float sgn = 0.0f;
					for (std::size_t q2 = 0; q2 < v.size(); q2 += 7) sgn += dot(v[q2] - Mf, upF);
					if (sgn < 0.0f) upF = upF * -1.0f;
				}
				auto lower = [&](const NiPoint3& p) { return dot(p - Mf, upF) < 0.0f; };
				std::vector<int> upA, loA;
				w.lineSet.assign(w.sel.size(), NiPoint3(0, 0, 0));
				for (std::size_t k = 0; k < w.sel.size(); ++k) {
					if (w.sel[k].i >= v.size()) continue;
					w.lineSet[k] = v[w.sel[k].i];
					(lower(v[w.sel[k].i]) ? loA : upA).push_back(static_cast<int>(k));
				}
				float nearSum = 0.0f; int nn = 0;
				if (upA.size() >= 4 && loA.size() >= 4)
					for (std::uint32_t i = 0; i < tv.size(); ++i) {
						const auto& pool = lower(tv[i]) ? loA : upA;
						std::array<int, 4> bi{ -1, -1, -1, -1 }; std::array<float, 4> bd{ 1e9f, 1e9f, 1e9f, 1e9f };
						for (int k : pool) {
							const float d = len(tv[i] - w.lineSet[static_cast<std::size_t>(k)]);
							if (d >= bd[3]) continue;
							int at = 3;
							while (at > 0 && d < bd[at - 1]) { bd[at] = bd[at - 1]; bi[at] = bi[at - 1]; --at; }
							bd[at] = d; bi[at] = k;
						}
						if (bi[3] < 0) continue;
						if (bd[0] > 5.0f) continue;   // z99n: (deep in his mouth - his tongue and back teeth stay as they are; z99t: 5 - a snout's teeth sit further from its lips)
						std::array<float, 4> wt{}; float ws = 0.0f;
						for (int q = 0; q < 4; ++q) { wt[q] = 1.0f / (bd[q] + 0.3f); ws += wt[q]; }
						for (auto& x : wt) x /= ws;
						WrapSel ts; ts.i = i;
						w.teethSel.push_back(ts); w.teethA.push_back(bi); w.teethW.push_back(wt); w.teethSet.push_back(tvRaw[i]);
						nearSum += bd[0]; ++nn;
					}
				// (the same space as his face - his teeth within a few units of his lips' line - else left alone)
				w.teethOn = nn > 20 && nearSum / static_cast<float>(nn) < 4.0f;
				w.teethFod.reset(); w.teethFodOrig.clear();   // 1.2.17h: its base shape - rebuilt after DeepFit's pass (his expression changing every frame) its
				                                              // teeth showed where the game had them that frame: they flicked out through his lips' corners
				if (w.teethOn)
					if (auto* tfd = fodOf(w.teeth.get())) { w.teethFod.reset(tfd); fodPristine(tfd, w.teethFodOrig); }   // (1.2.17r)
				if (Config::get().debugLog)
					logs::info("DeepFit: shaft wrap - its teeth ride with his lips: {} ({} of their {} vertices, {:.1f} from his lips' line on average; his lips' line {} upper / {} lower points)", w.teethOn ? "yes" : "no (not near his lips' line)", nn, tv.size(), nn ? nearSum / static_cast<float>(nn) : 0.0f, upA.size(), loA.size());
				if (!w.teethOn) { w.teethSel.clear(); w.teethA.clear(); w.teethW.clear(); w.teethSet.clear(); }
			}
		}
	}

	// the frame's part: the tube and settings handed to the pass (or it is told to put his face back)
	void wrapPublish(Receiver& r, Actor* recv, Partner* p, bool inMouth)
	{
		if (!recv)
			return;
		const Config&   c = cfgOf(r);
		const FormID    id = recv->GetFormID();
		std::lock_guard lk(g_wrapLock);
		auto            it = g_wrap.find(id);
		// z99d: what was read of a face kept 15 s after the shaft leaves his lips (his face is put back at once) - read again each
		// time it came back, a group scene's mouths set it up again on every stroke (spikes of 14-23 ms)
		{
			static double sweepAt = 0.0;
			if (g_clock - sweepAt > 5.0) {
				sweepAt = g_clock;
				for (auto s2 = g_wrap.begin(); s2 != g_wrap.end();)
					if (s2->second.idleAt > 0.0 && g_clock - s2->second.idleAt > 15.0) { wrapRestore(s2->second); s2 = g_wrap.erase(s2); }
					else ++s2;
				it = g_wrap.find(id);
			}
		}
		if (!c.wrapOn || !p || !inMouth || !r.head || !r.beardHead.geo || p->chain.size() < 2 || p->tubeN < 3 || p->tubeR.size() != p->chain.size() + 1) {
			if (it != g_wrap.end()) {
				auto& w0 = it->second;
				if (!c.wrapOn || !r.beardHead.geo || w0.geo.get() != r.beardHead.geo.get()) {   // (off, or his face is another one now: let go)
					wrapRestore(w0);
					g_wrap.erase(it);
				} else if (w0.idleAt < 0.0) {
					wrapRestore(w0);
					w0.on = false;
					w0.idleAt = g_clock;
				}
				g_wrapCount = static_cast<int>(g_wrap.size());
			}
			return;
		}
		auto& w = g_wrap[id];
		w.idleAt = -1.0;
		g_wrapCount = static_cast<int>(g_wrap.size());
		// z98 (z99b: a few tries per head a minute at most - the wrap is made again each time the shaft comes back to his lips, and
		// its tries started again with it)
		static std::unordered_map<std::string, std::pair<double, int>> triesOf;   // (this head: the minute's start, its tries)
		auto& tm = triesOf[r.beardHead.tri];
		if (g_clock - tm.first > 60.0) tm = { g_clock, 0 };
		const bool again = w.selBad && w.selTries < 4 && tm.second < 6 && g_clock - w.selAt > 0.5;
		if (again) ++tm.second;
		if (w.geo.get() != r.beardHead.geo.get()) w.selTries = 0;
		if (w.geo.get() != r.beardHead.geo.get() || std::fabs(w.selReach - c.wrapReach) > 0.01f || again) {
			if (again) ++w.selTries;
			wrapRestore(w);
			w.geo = r.beardHead.geo;
			w.sel.clear();
			w.faceFod.reset();   // 1.2.17e: his face's base shape (not on a rigged face DeepFit moves itself - that one writes it)
			w.faceFodOrig.clear();
			if (!(Config::get().ownShapes && (!r.rig.empty() || r.ownReal)))   // (1.2.19a: only a face DeepFit shapes itself - a bearded High Poly Head face stays on MFEE)
				if (auto* ffd = fodOf(w.geo.get())) {
					w.faceFod.reset(ffd);
					const float drift = fodPristine(ffd, w.faceFodOrig);   // 1.2.17r
					if (c.debugLog && drift > 0.01f)
						logs::info("DeepFit: shaft wrap - his face: its base shape still had {:.2f} of an earlier move in it - put back as it first was (1.2.17r)", drift);
				}
			if (c.debugLog)
				logs::info("DeepFit: shaft wrap - his face: its base shape {}", w.faceFod ? "found (the wrap's moves go into it too - 1.2.17e)" : "not found");
			w.selReach = c.wrapReach;
			wrapSelect(r, w, c);
		}
		const std::size_t m = p->chain.size();
		w.bones.assign(p->chain.begin(), p->chain.end());
		w.boneKey.resize(m);
		w.drawnKey.assign(m, nullptr);
		w.fallback.resize(m);
		for (std::size_t k = 0; k < m; ++k) {
			const NiAVObject* o = p->chain[k].get();
			w.boneKey[k] = o;
			if (auto d = p->drawnBy.find(o); d != p->drawnBy.end())
				w.drawnKey[k] = d->second;
			w.fallback[k] = o ? wP(*p, o) : NiTransform();
		}
		w.local = p->tubeLocal;
		w.rad = p->tubeR;
		w.mouthC = r.mouthC;
		w.pad = c.wrapPad;
		w.maxPush = c.wrapMaxPush;
		w.grip = c.wrapGrip;
		w.gripDist = c.wrapGripDist;
		w.upperGrip = c.wrapUpperGrip;
		w.shift = c.wrapShift;
		w.drag = c.wrapDrag;
		w.ripple = c.wrapRipple;
		w.lead = c.wrapLead;
		w.thick = c.wrapThick;
		w.upperReach = c.wrapUpperReach;
		w.cheekMax = c.wrapCheek;
		w.cheekFill = !DeepFit::Simple().cheekFillOff;   // z88
		w.big = std::clamp(DeepFit::Simple().big, 0.5f, 2.0f);
		w.headNode = r.head;
		{
			const NiTransform Hinv = r.head->world.Invert();
			w.mouthLocal = Hinv * r.mouthC;
			w.fwdLocal = norm(r.head->world.rotate.Transpose() * r.fy);
			w.upLocal = norm(r.head->world.rotate.Transpose() * r.fz);
		}
		w.upperClear = (Config::get().ringOn && c.ringHead) ? std::max(std::clamp(c.ringUpperClear, -1.0f, 2.0f) + 0.3f, 0.0f) : 0.0f;   // (no ring: nothing keeps it up)
		w.up = r.fz;
		w.published = steadyNow();
		w.on = true;
	}

	// the pass itself: as his face's update ends
	// z99: what each part of DeepFit's frame takes (the General page's "What each part takes") - once a minute in the log
	namespace Prof {
		enum S { Start, Maw, Gather, Idle, Find, Solve, Send, Aim, WrapPub, Effects, Shapes, Rig, Beards, Tail, Wrap, N };
		const char* const kName[N] = { "menu requests and beard hiding", "maws (yours, NPCs', the selected one)", "finding who is loaded",
			"mouths not in a scene (kept rigged, beards)", "finding the shaft", "fitting the mouth (jaw, lips, corners)", "sending the shapes",
			"head aim", "shaft wrap set-up (reading his face)", "sounds, drool, finish, belly, chest", "teeth, brows, lip and ring shapes",
			"mouth rig", "beards", "the rest", "shaft wrap (his face pushed round it, in his face's update)" };
		std::array<double, N> us{}, frame{}, most{};
		long frames = 0, recvs = 0, wraps = 0, actors = 0;
		double from = -1.0;
		std::mutex mx;
		inline bool On() { return Config::get().timingLog; }
		inline void Add(int s, double v) { std::lock_guard lk(mx); us[s] += v; frame[s] += v; }
		FormID who = 0;   // z99d: (whose mouth the frame's part was for)
		void Slow(int s, double v) {   // z99d: one part over 10 ms in one frame - named in the log, with whose mouth
			static double toldAt = -100.0;
			if (v < 10000.0 || g_clock - toldAt < 5.0) return;
			toldAt = g_clock;
			auto* a = who ? TESForm::LookupByID<Actor>(who) : nullptr;
			logs::info("DeepFit timing: one slow part - {} took {:.1f} ms in one frame ({})", kName[s], v / 1000.0,
				a ? std::format("{} {:08X}", a->GetDisplayFullName() ? a->GetDisplayFullName() : "?", who) : std::string("-"));
		}
		struct Lap {
			bool on; std::chrono::steady_clock::time_point t; int cur;
			explicit Lap(int c) : on(On()), cur(c) { if (on) t = std::chrono::steady_clock::now(); }
			void mark(int n) {
				if (!on) return;
				const auto x = std::chrono::steady_clock::now();
				const double v = std::chrono::duration<double, std::micro>(x - t).count();
				Add(cur, v); Slow(cur, v);
				t = x; cur = n;
			}
			~Lap() { if (on) { const double v = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count(); Add(cur, v); Slow(cur, v); } }
		};
		void EndFrame(std::size_t nAct) {
			if (!On()) return;
			std::lock_guard lk(mx);
			for (int i = 0; i < N; ++i) { most[i] = std::max(most[i], frame[i]); frame[i] = 0.0; }
			++frames; actors += static_cast<long>(nAct);
			if (from < 0.0) from = g_clock;
			if (g_clock - from < 60.0) return;
			const double f = static_cast<double>(std::max(frames, 1L));
			double total = 0.0;
			for (int i = 0; i < N; ++i) total += us[i];
			auto part = [&](int a, int b) {
				std::string o;
				for (int i = a; i <= b; ++i) {
					if (us[i] / f < 1.0 && most[i] < 5.0) continue;   // (under a microsecond a frame: left out)
					o += std::format("{}{} {:.3f} ms ({:.2f} at most)", o.empty() ? "" : ", ", kName[i], us[i] / f / 1000.0, most[i] / 1000.0);
				}
				return o.empty() ? std::string("-") : o;
			};
			const auto& c = Config::get();
			logs::info("DeepFit timing (last {:.0f} s, {} frames): {:.3f} ms a frame on average, all parts together | {:.1f} actors looked at, {:.2f} mouths fitted a frame, {:.2f} shaft wraps a frame",
				g_clock - from, frames, total / f / 1000.0, static_cast<double>(actors) / f, static_cast<double>(recvs) / f, static_cast<double>(wraps) / f);
			logs::info("DeepFit timing - every frame: {}", part(Start, Idle));
			logs::info("DeepFit timing - each mouth in a scene: {}", part(Find, Tail));
			logs::info("DeepFit timing - in his face's update: {}", part(Wrap, Wrap));
			logs::info("DeepFit timing - setup: shaft wrap {} | head aim {} | maw {} (NPCs {}) | beards follow {} | scenes only {} | far update past {:.0f}",
				c.wrapOn ? "on" : "off", c.headAim ? "on" : "off", c.mawOn ? "on" : "off", c.npcMaws ? "on" : "off", c.beardFollow ? "on" : "off",
				c.sceneOnly ? "yes" : "no", c.farUpdate);
			us.fill(0.0); most.fill(0.0); frames = recvs = wraps = actors = 0; from = g_clock;
		}
	}

	void wrapPass(BSFaceGenNiNode* n)
	{
		// z99: (timed as a whole - every way out)
		struct WrapT {
			bool on = Prof::On(); std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
			~WrapT() { if (on) { Prof::Add(Prof::Wrap, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count()); std::lock_guard lk(Prof::mx); ++Prof::wraps; } }
		} wrapT;
		TESObjectREFR* ref = nullptr;
		for (NiAVObject* o = n; o && !ref; o = o->parent)
			ref = o->GetUserData();
		if (!ref)
			return;
		std::lock_guard lk(g_wrapLock);
		auto            it = g_wrap.find(ref->GetFormID());
		if (it == g_wrap.end())
			return;
		auto& w = it->second;
		if (!w.geo || w.sel.empty())
			return;
		bool mine = false;   // (his face is under this node - not his beard's or another face's)
		for (NiAVObject* o = w.geo.get(); o && !mine; o = o->parent)
			mine = o == n;
		if (!mine)
			return;
		const double now = steadyNow();
		if (!w.on || now - w.published > 0.5) {   // (not fitted for a while: his face back as FaceGen has it)
			wrapRestore(w);
			w.on = false;
			return;
		}
		const std::size_t m = w.bones.size();
		if (m < 2 || w.local.size() != m + 1 || w.rad.size() != m + 1)
			return;
		// his shaft's bones as the last frame ended (after PPA bent it - the snapshot), else as the frame had them
		std::vector<NiTransform> T(w.fallback);
		{
			std::unique_lock sl(g_snapLock, std::try_to_lock);
			if (sl.owns_lock() && g_useSnap)
				for (std::size_t k = 0; k < m; ++k) {
					if (w.drawnKey[k]) {
						if (auto f = g_snapT.find(w.drawnKey[k]); f != g_snapT.end()) { T[k] = f->second; continue; }
					} else if (auto f = g_snap.find(w.boneKey[k]); f != g_snap.end())
						T[k] = f->second;
				}
			else if (!g_useSnap)
				for (std::size_t k = 0; k < m; ++k)
					if (!w.drawnKey[k] && w.bones[k])
						T[k] = w.bones[k]->world;
		}
		std::vector<NiPoint3> P(m + 1);
		std::vector<float>    R(m + 1);
		for (std::size_t b = 0; b < m; ++b)
			P[b] = T[b] * w.local[b];
		P[m] = T[m - 1] * w.local[m];
		for (std::size_t b = 0; b <= m; ++b)
			R[b] = std::max(0.1f, w.rad[b] * w.thick);
		// read ahead by its motion since the last pass (it is a frame old)
		const float dt = static_cast<float>(std::clamp(now - w.prevAt, 0.0, 0.1));
		const bool  moving = w.prevNode.size() == m + 1 && now - w.prevAt < 0.1;
		// (z49: its motion kept from frame to frame - the pass runs twice a frame on the same snapshot, and the second pass read
		// no motion at all and wrote his face with no read-ahead: that one is what was drawn)
		bool changed = !moving;
		if (moving)
			for (std::size_t b = 0; b <= m && !changed; ++b)
				changed = !samePt(P[b], w.prevNode[b]);
		if (!moving || w.leadV.size() != m + 1)
			w.leadV.assign(m + 1, NiPoint3(0, 0, 0));
		else if (changed)
			for (std::size_t b = 0; b <= m; ++b)
				w.leadV[b] = P[b] - w.prevNode[b];
		std::vector<NiPoint3> raw = P;
		if (w.lead > 0.0f)
			for (std::size_t b = 0; b <= m; ++b) {
				NiPoint3    dv = w.leadV[b] * w.lead;
				const float l = len(dv);
				if (l > 3.0f)
					dv = dv * (3.0f / l);
				P[b] += dv;
			}
		w.prevNode = raw;
		w.prevAt = now;
		// z99c: the pass runs about twice a frame on the same snapshot (FaceGen writes his face again between them). A second
		// pass with his shaft where it was moments ago only puts the moves it worked out back on (over FaceGen's new face),
		// instead of working them all out again - the whole of it took 1.8 ms a frame
		if (moving && !changed && w.fullAt > 0.0 && now - w.fullAt < 0.03) {
			auto* d0 = w.geo->AsDynamicTriShape();
			if (d0) {
				auto& rd0 = d0->GetDynamicTrishapeRuntimeData();
				if (rd0.dynamicData && rd0.dataSize >= 16) {
					BSSpinLockGuard     dl0(rd0.lock);
					const std::uint32_t nv0 = rd0.dataSize / 16;
					float*              v0 = static_cast<float*>(rd0.dynamicData);
					for (auto& s : w.sel) {
						if (!s.have || s.i >= nv0 || !s.k.ok) continue;
						float*         q = v0 + static_cast<std::size_t>(s.i) * 4;
						const NiPoint3 cur(q[0], q[1], q[2]);
						if (samePt(cur, s.wrote)) continue;   // (still ours)
						s.base = rebuiltBase(cur, s.hold, s.base, s.have);                 // (FaceGen's new face under it - 1.2.17e: without the move it carried; 1.2.17w)
						const NiPoint3 out = s.base + s.disp;
						q[0] = out.x; q[1] = out.y; q[2] = out.z;
						s.wrote = out;
					}
				}
			}
			if (auto* md0 = w.maw ? w.maw->AsDynamicTriShape() : nullptr) {
				auto& mrd0 = md0->GetDynamicTrishapeRuntimeData();
				if (mrd0.dynamicData && mrd0.dataSize >= 16) {
					BSSpinLockGuard     ml0(mrd0.lock);
					const std::uint32_t mnv0 = mrd0.dataSize / 16;
					float*              mv0 = static_cast<float*>(mrd0.dynamicData);
					for (auto& s : w.mawSel) {
						if (!s.have || s.i >= mnv0) continue;
						float*         q = mv0 + static_cast<std::size_t>(s.i) * 4;
						const NiPoint3 cur(q[0], q[1], q[2]);
						if (samePt(cur, s.wrote)) continue;
						s.base = rebuiltBase(cur, s.hold, s.base, s.have);   // (1.2.17w)
						const NiPoint3 out = s.base + s.disp;
						q[0] = out.x; q[1] = out.y; q[2] = out.z;
						s.wrote = out;
					}
				}
			}
			++w.replays;
			return;
		}
		std::size_t nn = m + 1;
		if (len(P[m] - P[m - 1]) < 0.05f)
			nn = m;   // (no tip past his last bone)
		// one smooth tube through them (a curve, its thickness eased between them - its parts never fight at a bend)
		std::vector<NiPoint3> Q;
		std::vector<float>    QR, QS;
		constexpr int         kSub = 4;
		for (std::size_t j = 0; j + 1 < nn; ++j) {
			const NiPoint3& p0 = P[j ? j - 1 : 0];
			const NiPoint3& p1 = P[j];
			const NiPoint3& p2 = P[j + 1];
			const NiPoint3& p3 = P[std::min(j + 2, nn - 1)];
			for (int s = 0; s < kSub; ++s) {
				const float t = static_cast<float>(s) / kSub, t2 = t * t, t3 = t2 * t;
				Q.push_back((p1 * 2.0f + (p2 - p0) * t + (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * t2 + (p1 * 3.0f - p0 - p2 * 3.0f + p3) * t3) * 0.5f);
				QR.push_back(R[j] + (R[j + 1] - R[j]) * t);
			}
		}
		Q.push_back(P[nn - 1]);
		QR.push_back(R[nn - 1]);
		QS.assign(Q.size(), 0.0f);
		for (std::size_t j = 1; j < Q.size(); ++j)
			QS[j] = QS[j - 1] + len(Q[j] - Q[j - 1]);
		if (std::fabs(w.shift) > 0.01f) {   // its shape slid along it
			std::vector<float> R2(QR.size());
			for (std::size_t j = 0; j < Q.size(); ++j) {
				const float s = std::clamp(QS[j] - w.shift, 0.0f, QS.back());
				std::size_t k = 0;
				while (k + 2 < QS.size() && QS[k + 1] < s) ++k;
				const float span = QS[k + 1] - QS[k];
				const float t = span > 1e-5f ? std::clamp((s - QS[k]) / span, 0.0f, 1.0f) : 0.0f;
				R2[j] = QR[k] + (QR[k + 1] - QR[k]) * t;
			}
			QR.swap(R2);
		}
		// the tube's surface nearest a point: how far from its middle, its thickness there, its middle and its line there
		auto tube = [&](const NiPoint3& X, NiPoint3& at, NiPoint3& along, float& rad, float& sAt) {
			float best = 1e30f, bestD = 0.0f;
			for (std::size_t j = 0; j + 1 < Q.size(); ++j) {
				const NiPoint3 ab = Q[j + 1] - Q[j];
				const float    l2 = dot(ab, ab);
				const float    t = l2 > 1e-8f ? std::clamp(dot(X - Q[j], ab) / l2, 0.0f, 1.0f) : 0.0f;
				const NiPoint3 c = Q[j] + ab * t;
				const float    d = len(X - c);
				const float    r = QR[j] + (QR[j + 1] - QR[j]) * t;
				if (d - r < best) {
					best = d - r;
					bestD = d;
					at = c;
					along = l2 > 1e-8f ? ab * (1.0f / std::sqrt(l2)) : NiPoint3(0, 0, 1);
					rad = r;
					sAt = QS[j] + (QS[j + 1] - QS[j]) * t;
				}
			}
			return bestD;
		};
		{   // 1.2.17x: the last pass's row kept (20 at most), and written out 10 passes after a jump
			if (w.passes > 0) {
				w.trace.push_back(w.tr);
				if (w.trace.size() > 20) w.trace.pop_front();
				if (w.trAfter == 0) {
					std::string rows;
					const double t0 = w.trace.empty() ? 0.0 : w.trace.front().t;
					for (auto& q : w.trace)
						rows += std::format("\n    {:7.1f} ms {} FaceGen moved {:5.2f} | face out {:5.2f} beard out {:5.2f} | head {:5.2f} | shaft at mouth {:5.2f} (off its surface {:5.2f}{}) | lip sync {:4.2f} (#{}) expression {:4.2f} (#{}) modifiers {:4.2f}",
							(q.t - t0) * 1000.0, q.rebuilt ? "REBUILT" : "   -   ", q.fgMove, q.faceOut, q.beardOut, q.headMove, q.shaftRel, q.mD, q.atMouth ? "" : ", away", q.ph, q.phI, q.ex, q.exI, q.md);
					logs::info("DeepFit: jump trace - {:08X}: the 20 passes round a jump (each: FaceGen's move on his face under DeepFit, DeepFit's largest move of a face / beard point, his head bone's move, the shaft's move at his mouth against it){}", ref->GetFormID(), rows);
					w.trAfter = -1;
				} else if (w.trAfter > 0)
					--w.trAfter;
			}
			w.tr = {};
			w.tr.t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
			w.tr.phI = w.tr.exI = -1;
			if (auto* ac = ref->As<Actor>())   // 1.2.19d: what his face is being told by the lip sync / the scene's expression at this pass
				if (auto* fg = ac->GetFaceGenAnimationData()) {
					auto top = [](const auto& kf, float& v, int& at) {
						if (!kf.values) return;
						for (std::uint32_t i = 0; i < kf.count; ++i) if (kf.values[i] > v) { v = kf.values[i]; at = static_cast<int>(i); }
					};
					top(fg->phenomeKeyFrame, w.tr.ph, w.tr.phI);
					top(fg->expressionKeyFrame, w.tr.ex, w.tr.exI);
					int mi = -1; top(fg->modifierKeyFrame, w.tr.md, mi);
				}
			if (w.headNode) {
				const NiPoint3 hp = w.headNode->world.translate;
				w.tr.headMove = w.passes > 0 ? len(hp - w.trHead) : 0.0f;
				w.trHead = hp;
			}
		}
		++w.passes;
		NiPoint3    mAt, mAlong;
		float       mR = 0.0f, sM = 0.0f;
		const float mD = tube(w.mouthC, mAt, mAlong, mR, sM);
		w.dbgAt[1] = w.dbgAt[0]; w.dbgMC[1] = w.dbgMC[0]; w.dbgR[1] = w.dbgR[0]; w.dbgD[1] = w.dbgD[0];   // 1.2.17n
		w.dbgAt[0] = mAt; w.dbgMC[0] = w.mouthC; w.dbgR[0] = mR; w.dbgD[0] = mD;
		w.tr.shaftRel = len((w.dbgAt[0] - w.dbgMC[0]) - (w.dbgAt[1] - w.dbgMC[1]));   // 1.2.17x
		// (the shaft at his mouth at all - 1.2.17f: let go 2 further out than it takes hold: its tip at his lips on each stroke went
		// in and out of reach every few passes, and his lips snapped back and forth - the quick jitter)
		const bool  nearM = mD - mR < w.gripDist + (w.nearOn ? 6.0f : 4.0f);
		w.tr.atMouth = nearM; w.tr.mD = mD - mR;   // 1.2.17x
		w.nearOn = nearM;
		if (!nearM) {
			++w.away;
			w.haveS = false;
		} else {
			// his lips dragged along with it: its surface's speed through his lips, into a spring (the ripple: how far it overshoots)
			if (w.haveS && dt > 1e-4f) {
				const float v = std::clamp((sM - w.prevS) / dt, -300.0f, 300.0f);
				w.sVel += (v - w.sVel) * std::min(1.0f, dt * 20.0f);
			}
			w.prevS = sM;
			w.haveS = true;
			const float most = 1.0f * w.drag;
			const float target = std::clamp(-w.sVel * w.drag * 0.05f, -most, most);
			const float kS = 250.0f, zeta = 1.0f - 0.85f * std::clamp(w.ripple, 0.0f, 1.0f), cS = 2.0f * zeta * std::sqrt(kS);
			for (float left = dt; left > 1e-5f; left -= 1.0f / 240.0f) {
				const float h = std::min(left, 1.0f / 240.0f);
				w.dragV += (kS * (target - w.dragX) - cS * w.dragV) * h;
				w.dragX += w.dragV * h;
			}
			w.dragX = std::clamp(w.dragX, -1.5f, 1.5f);
			w.mostDrag = std::max(w.mostDrag, std::fabs(w.dragX));
		}
		auto* d = w.geo->AsDynamicTriShape();
		auto* si = d ? d->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		auto* sd = si ? si->skinData.get() : nullptr;
		if (!d || !sd || !si->bones || !sd->boneData)
			return;
		auto& rd = d->GetDynamicTrishapeRuntimeData();
		if (!rd.dynamicData || rd.dataSize < 16)
			return;
		// each of his face's bones: its mesh -> world
		const std::uint32_t      nb = sd->bones;
		std::vector<NiTransform> M(nb);
		std::vector<char>        okM(nb, 0);
		for (std::uint32_t b = 0; b < nb; ++b) {
			if (!si->bones[b])
				continue;
			const NiTransform& bw = (si->boneWorldTransforms && si->boneWorldTransforms[b]) ? *si->boneWorldTransforms[b] : si->bones[b]->world;
			M[b] = bw * sd->boneData[b].skinToBone;
			okM[b] = 1;
		}
		BSSpinLockGuard     dl(rd.lock);
		const std::uint32_t nv = rd.dataSize / 16;
		float*              v = static_cast<float*>(rd.dynamicData);
		if (rd.frameCount != w.lastFc)
			++w.fcChanged;
		w.lastFc = rd.frameCount;
		bool              rewrote = false;
		const std::size_t nS = w.sel.size();
		std::vector<NiPoint3>  want(nS, NiPoint3(0, 0, 0));
		std::vector<NiMatrix3> Ainv(nS);
		std::vector<char>      okA(nS, 0), hard(nS, 0);
		std::vector<NiPoint3>  outN(nS, NiPoint3(0, 0, 0));   // (a pushed one's way out, its mesh)
		std::vector<float>     outD(nS, 0.0f);                 // (... and how far it must go)
		std::vector<NiPoint3>  Xw(nS, NiPoint3(0, 0, 0));      // z52: (where each is drawn)
		for (std::size_t k = 0; k < nS; ++k) {
			auto& s = w.sel[k];
			if (s.i >= nv || !s.k.ok)
				continue;
			float*         q = v + static_cast<std::size_t>(s.i) * 4;
			const NiPoint3 cur(q[0], q[1], q[2]);
			if (!(s.have && samePt(cur, s.wrote))) {
				if (s.have) { w.tr.rebuilt = true; w.tr.fgMove = std::max(w.tr.fgMove, len(cur - s.wrote)); }   // 1.2.17x
				if (s.have)
					rewrote = true;
				s.base = rebuiltBase(cur, s.hold, s.base, s.have);   // (1.2.17e: a rebuild carries the last move - taken off; 1.2.17w)
			}
			if (!nearM)
				continue;
			// where it is drawn, and how a move in the world moves it in its mesh
			NiPoint3  X(0, 0, 0);
			NiMatrix3 A;
			for (auto& row : A.entry)
				for (float& e : row) e = 0.0f;
			float wt = 0.0f;
			for (int c = 0; c < 4; ++c) {
				const std::uint16_t b = s.k.bone[c];
				if (s.k.w[c] <= 0.0f || b >= nb || !okM[b])
					continue;
				const NiTransform& Mb = M[b];
				X += (Mb * s.base) * s.k.w[c];
				for (int i2 = 0; i2 < 3; ++i2)
					for (int j2 = 0; j2 < 3; ++j2)
						A.entry[i2][j2] += Mb.rotate.entry[i2][j2] * Mb.scale * s.k.w[c];
				wt += s.k.w[c];
			}
			if (wt <= 0.5f || !inv3(A, Ainv[k]))
				continue;
			okA[k] = 1;
			Xw[k] = X;
			NiPoint3    at, along;
			float       rad = 0.0f, sAt = 0.0f;
			const float dist = tube(X, at, along, rad, sAt);
			// z85: his cheeks and jaw (his face's outside behind his lip corners) where the shaft would come through them - a very
			// thick one, deep in his mouth: swelled out round it, as far as it needs (the shaft showed through his jaw, and the
			// inside of his mouth with it; the cheek cover only answered the lining, at most 2 units)
			if (s.cheek && w.cheekFill && dist > 1e-4f) {
				const float penC = rad + w.pad + 0.15f - dist;
				// (z86: not near the shaft's middle line - which way is out is guesswork there, and one vertex of a Nord's lower lip
				// was thrown out into a long point; and never more than 2.5 at once)
				if (penC > 0.0f && dist > rad * 0.4f && penC < rad * 1.6f + 1.0f) {   // (past that: the shaft's far side - another part of his face)
					const NiPoint3 outC = (X - at) * (1.0f / dist);
					const float pc = std::min(penC, 2.5f);
					want[k] = Ainv[k] * (outC * pc);
					hard[k] = 1;
					const NiPoint3 mo = Ainv[k] * outC;
					if (const float ml = len(mo); ml > 1e-6f) { outN[k] = mo * (1.0f / ml); outD[k] = pc * ml; }
					++w.cheekN;
					w.cheekMost = std::max(w.cheekMost, pc);
					continue;
				}
			}
			// z47: only the shaft where it passes his lips (his base or tip further along it pulled single lip vertices out to it)
			if (dist <= 1e-4f || std::fabs(sAt - sM) > 2.5f) {
				if (s.grip > 0.5f) ++w.lineOff;
				continue;
			}
			NiPoint3       move(0, 0, 0);
			float          contact = 0.0f;
			const NiPoint3 outDir = (X - at) * (1.0f / dist);
			const float    pen = rad + w.pad - dist;
			// z55: his lower lip's line reaches 1.5 further for the shaft (his jaw opens wider than it, and the gap under it was
			// past the grip's reach - nothing at all was gripped)
			// z99h: and his upper lip's "upper lip reaches down" further (a shaft riding low: his upper lip stood 2-4 off it and the
			// inside of his mouth showed above the shaft), the pull eased in over that extra reach so it does not snap down
			const float upOut = dot(outDir, w.up);
			const float reachK = w.gripDist + (upOut < -0.2f ? 1.5f : 0.0f) + (upOut > 0.2f ? w.upperGrip : 0.0f);
			if (s.grip > 0.5f) {
				if (pen > 0.0f) ++w.lineIn;
				else if (-pen < reachK) ++w.lineNear;
				else { ++w.lineFar; w.lineFarMin = std::min(w.lineFarMin, -pen); if (dot(outDir, w.up) > 0.0f) ++w.lineFarUp; }
			}
			if (pen > 0.0f && s.push > 0.0f) {   // inside it: out onto it
				const float f = s.push * (pen <= w.maxPush ? 1.0f : std::clamp(1.0f - (pen - w.maxPush) / w.maxPush, 0.0f, 1.0f));
				move = outDir * (pen * f);
				contact = f;
				if (f > 0.0f) {
					++w.pushed;
					w.deepest = std::max(w.deepest, pen);
					hard[k] = 1;
					const NiPoint3 mo = Ainv[k] * outDir;
					const float    ml = len(mo);
					if (ml > 1e-6f) { outN[k] = mo * (1.0f / ml); outD[k] = pen * f * ml; }
				}
			} else if (pen <= 0.0f && s.grip > 0.0f && w.grip > 0.0f && -pen < reachK) {   // his lips' line off it: onto it
				// z49: his upper lip's line only down to where the ring keeps it (its red hangs below the line) - pulled right onto
				// the shaft, the middle of his upper lip folded down over it
				const float upK0 = std::clamp((dot(outDir, w.up) - 0.2f) / 0.4f, 0.0f, 1.0f);
				const float gap = std::max(0.0f, -pen - w.upperClear * upK0);
				float kk = w.grip * s.grip * s.cornerK * std::clamp((reachK - gap) / 0.3f, 0.0f, 1.0f);
				if (upOut > 0.2f && w.upperGrip > 0.0f && gap > w.gripDist)   // z99h: (the further reach pulls a little softer)
					kk *= 1.0f - 0.4f * std::clamp((gap - w.gripDist) / w.upperGrip, 0.0f, 1.0f);
				move = outDir * (-gap * kk);
				contact = kk;
				++w.gripped;
				// z52: kept after the smoothing too (as a push out is) - on a low-detail face only a few vertices lie on his lips'
				// line, the smoothing with their neighbours took most of the pull back off, and his lower lip and corners stood off it
				if (gap * kk > 0.01f) {
					const NiPoint3 mo = Ainv[k] * (outDir * -1.0f);
					const float    ml = len(mo);
					if (ml > 1e-6f) { outN[k] = mo * (1.0f / ml); outD[k] = gap * kk * ml * 0.9f; hard[k] = 1; }
				}
			}
			// z45: his upper lip reaches out along the shaft (out of his mouth)
			if (contact > 0.0f && w.upperReach > 0.0f)
				if (const float upK = std::clamp((dot(outDir, w.up) - 0.2f) / 0.4f, 0.0f, 1.0f); upK > 0.0f)
					move += along * (-w.upperReach * contact * upK * (0.4f + 0.6f * s.grip));
			if (contact > 0.0f && std::fabs(w.dragX) > 1e-3f)
				move += along * (w.dragX * contact * (0.4f + 0.6f * s.grip));
			want[k] = Ainv[k] * move;
		}
		// z52: the inside of his mouth kept inside his face - where it would come through his cheeks or jaw, they swell out over
		// it (at most "cheeks cover the inside of his mouth"), and it is pulled in for whatever is left
		std::vector<NiPoint3> mawMove;   // (world, per mawSel)
		std::vector<NiPoint3> mawX;
		std::vector<NiMatrix3> mawAi;
		std::vector<char>     mawOk;
		std::vector<float>    gumHard;   // z55: (how much of each one's move is its gum weld - kept through the spreading)
		auto* md = w.maw ? w.maw->AsDynamicTriShape() : nullptr;
		if (md && !w.mawSel.empty() && w.headNode) {   // z65: (not only with the shaft at his mouth - all through the scene: as the shaft left, its lining went back to its own shapes and away from his lips)
			const NiTransform& Hh = w.headNode->world;
			const NiPoint3     C = Hh * w.mouthLocal;
			const NiPoint3     f = norm(Hh.rotate * w.fwdLocal), u0 = norm(Hh.rotate * w.upLocal);
			const NiPoint3     rg = norm(NiPoint3(f.y * u0.z - f.z * u0.y, f.z * u0.x - f.x * u0.z, f.x * u0.y - f.y * u0.x));
			const NiPoint3     u = norm(NiPoint3(rg.y * f.z - rg.z * f.y, rg.z * f.x - rg.x * f.z, rg.x * f.y - rg.y * f.x));
			// z68: from 1.2 in front of his lips' middle - the lining's edge on his lips (at and over their front) was never looked
			// at, and showed through his upper lip's middle (a Khajiit's) and its sides behind the shaft (an Argonian's)
			// z69: and as far forward as his lips' line itself reaches (a snout's runs a few units past its middle - the lining
			// showed through the front of an Argonian's lower jaw), to 6 behind
			constexpr float kDy = 0.6f;
			float yFront = 1.2f;
			for (std::size_t k = 0; k < nS && k < w.sel.size(); ++k)
				if (okA[k] && w.sel[k].dLine < 1.0f) yFront = std::max(yFront, dot(Xw[k] - C, f) + 0.3f);
			const float kY0 = std::min(yFront, 5.0f);
			constexpr int kA = 24;
			// z97: back 9 units (was 6) - round a very thick shaft (a horse's) the inside of a woman's mouth spread out past her cheeks
			// further back than 6, where it was never looked at
			const int     kD = static_cast<int>(std::ceil((kY0 + 9.0f) / kDy));   // (z64: from his lips' middle back - his lip corners sit a unit or two back, and the inside of his mouth came out just behind them)
			auto binOf = [&](const NiPoint3& P, float& r, NiPoint3& dir, bool deepToo = false) {
				const NiPoint3 dd = P - C;
				const float    y = dot(dd, f);
				if (y > kY0 || (!deepToo && y < kY0 - kD * kDy)) return -1;   // (z97: the inside of his mouth further back still is held by the last ring)
				const float x = dot(dd, rg), z = dot(dd, u);
				r = std::sqrt(x * x + z * z);
				if (r < 0.2f) return -1;
				dir = (rg * x + u * z) * (1.0f / r);
				int ia = static_cast<int>(std::floor((std::atan2(z, x) + kRingPi) / (2.0f * kRingPi) * kA));
				ia = (ia % kA + kA) % kA;
				const int id = std::clamp(static_cast<int>((kY0 - y) / kDy), 0, kD - 1);
				return id * kA + ia;
			};
			// his face's outside: in each part round his mouth's middle line, the furthest of his face from it (z53: the outermost
			// layer - read by which way they faced, nearly all his mouth's lining counted as outside and his cheeks swelled
			// everywhere)
			std::vector<float> skinR(kA * kD, 1e9f), skinMax(kA * kD, -1.0f);
			std::vector<int>   fBin(nS, -1);
			std::vector<float> fR(nS, 0.0f);
			std::vector<NiPoint3> fDir(nS);
			for (std::size_t k = 0; k < nS; ++k) {
				if (!okA[k]) continue;
				float r; NiPoint3 dir;
				if (const int b = binOf(Xw[k], r, dir); b >= 0) { skinMax[b] = std::max(skinMax[b], r); fBin[k] = b; fR[k] = r; fDir[k] = dir; }
			}
			for (int b = 0; b < kA * kD; ++b)
				if (skinMax[b] > 0.0f) skinR[b] = skinMax[b];
			// z97: a part with none of his face's outside in it (few vertices there - a woman's smaller head, or past what is watched)
			// takes its neighbours' (round, then from in front): the inside of his mouth there was never held in, and came out
			// through her cheeks as a fin
			for (int pass = 0; pass < 4; ++pass) {
				std::vector<float> nx = skinR;
				for (int id = 0; id < kD; ++id)
					for (int ia = 0; ia < kA; ++ia) {
						const int b = id * kA + ia;
						if (skinR[b] < 1e8f) continue;
						float best = 1e9f;
						for (int da = -2; da <= 2; ++da) {
							const int j = id * kA + ((ia + da) % kA + kA) % kA;
							if (skinR[j] < 1e8f) best = std::min(best, skinR[j]);
						}
						if (best > 1e8f && id > 0 && skinR[b - kA] < 1e8f) best = skinR[b - kA];
						nx[b] = best;
					}
				skinR.swap(nx);
			}
			// the inside of his mouth now (drawn), and how far past his face each part of it is
			auto* msi = md->GetGeometryRuntimeData().skinInstance.get();
			auto* msd = msi ? msi->skinData.get() : nullptr;
			auto& mrd = md->GetDynamicTrishapeRuntimeData();
			if (msd && msi->bones && msd->boneData && mrd.dynamicData && mrd.dataSize >= 16) {
				const std::uint32_t      mnb = msd->bones;
				std::vector<NiTransform> MM(mnb);
				std::vector<char>        okMM(mnb, 0);
				for (std::uint32_t b = 0; b < mnb; ++b) {
					if (!msi->bones[b]) continue;
					const NiTransform& bw = (msi->boneWorldTransforms && msi->boneWorldTransforms[b]) ? *msi->boneWorldTransforms[b] : msi->bones[b]->world;
					MM[b] = bw * msd->boneData[b].skinToBone;
					okMM[b] = 1;
				}
				const std::size_t nM = w.mawSel.size();
				mawMove.assign(nM, NiPoint3(0, 0, 0));
				mawX.assign(nM, NiPoint3(0, 0, 0));
				mawAi.resize(nM);
				mawOk.assign(nM, 0);
				gumHard.assign(nM, 0.0f);
				std::vector<float> exc(nM, 0.0f), binExc(kA * kD, 0.0f);
				if (w.binExcS.size() != static_cast<std::size_t>(kA * kD)) w.binExcS.assign(kA * kD, 0.0f);
				std::vector<int>   mb(nM, -1);
				std::vector<NiPoint3> mdir(nM);
				const bool            att = w.mawRest.size() == nM && w.mawD.size() == nM && w.mawRim.size() == nM && w.mawGum.size() == nM && w.mawNbr.size() == nM;
				std::vector<NiPoint3> Xb(nM), tgt(nM);
				{
					BSSpinLockGuard     ml(mrd.lock);
					const std::uint32_t mnv = mrd.dataSize / 16;
					const float*        mvv = static_cast<const float*>(mrd.dynamicData);
					for (std::size_t j = 0; j < nM; ++j) {
						auto& s = w.mawSel[j];
						if (s.i >= mnv) continue;
						const float*   q = mvv + static_cast<std::size_t>(s.i) * 4;
						const NiPoint3 cur(q[0], q[1], q[2]);
						if (!(s.have && samePt(cur, s.wrote))) s.base = rebuiltBase(cur, s.hold, s.base, s.have);   // (1.2.17e; 1.2.17w)
						NiPoint3  X(0, 0, 0), XB(0, 0, 0);
						NiMatrix3 A;
						for (auto& row : A.entry) for (float& e : row) e = 0.0f;
						float wt = 0.0f;
						for (int c = 0; c < 4; ++c) {
							const std::uint16_t b = s.k.bone[c];
							if (s.k.w[c] <= 0.0f || b >= mnb || !okMM[b]) continue;
							X += (MM[b] * s.base) * s.k.w[c];
							if (att) XB += (MM[b] * w.mawRest[j]) * s.k.w[c];
							for (int i2 = 0; i2 < 3; ++i2)
								for (int j2 = 0; j2 < 3; ++j2) A.entry[i2][j2] += MM[b].rotate.entry[i2][j2] * MM[b].scale * s.k.w[c];
							wt += s.k.w[c];
						}
						if (wt <= 0.5f || !inv3(A, mawAi[j])) continue;
						mawOk[j] = 1;
						mawX[j] = X;
						Xb[j] = att ? XB : X;
					}
				}
				// z57: where each part of it belongs now - its rim on his lips (as his face is drawn, with this pass's moves), its gums on
				// their teeth, its deep part on its bones, the rest spread smoothly between (no part can step off its neighbours)
				if (att) {
					std::vector<char>     pin(nM, 0);
					std::vector<NiPoint3> Dp(nM);
					int                   nPin = 0;
					for (std::size_t j = 0; j < nM; ++j) {
						const int k = w.mawRim[j];
						if (!mawOk[j] || k < 0 || static_cast<std::size_t>(k) >= nS) continue;
						const auto& fs = w.sel[static_cast<std::size_t>(k)];
						const NiPoint3 Pm = fs.base + fs.disp;
						NiPoint3 Xf(0, 0, 0);
						float    wt = 0.0f;
						for (int c = 0; c < 4; ++c) {
							const std::uint16_t b = fs.k.bone[c];
							if (fs.k.w[c] <= 0.0f || b >= nb || !okM[b]) continue;
							Xf += (M[b] * Pm) * fs.k.w[c];
							wt += fs.k.w[c];
						}
						if (wt <= 0.5f) continue;
						Dp[j] = Xf + Hh.rotate * w.mawRimOff[j] - Xb[j];
						pin[j] = 1; ++nPin;
						{   // 1.2.17s: (the log) which moved - his lip, or the inside of his mouth on its bones - since the first pass, in his head's frame
							if (w.dbgXf0.size() != nM) { w.dbgXf0.assign(nM, NiPoint3(1e9f, 0, 0)); w.dbgXb0.assign(nM, NiPoint3(1e9f, 0, 0)); }
							const NiTransform Hi = Hh.Invert();
							const NiPoint3    lf = Hi * Xf, lb = Hi * Xb[j];
							if (w.dbgXf0[j].x > 1e8f) { w.dbgXf0[j] = lf; w.dbgXb0[j] = lb; }
							const float dl = len(lf - w.dbgXf0[j]), db = len(lb - w.dbgXb0[j]);
							if (len(Dp[j]) > 4.0f && std::max(dl, db) > std::max(w.dbgLipMost, w.dbgBoneMost)) w.dbgWorstUp = (lf.z > w.dbgXf0[j].z - 50.0f && Pm.z >= 0.0f) ? 1 : 0;
							w.dbgLipMost = std::max(w.dbgLipMost, dl);
							w.dbgBoneMost = std::max(w.dbgBoneMost, db);
						}
					}
					// 1.2.17p: its rim kept within 4 of its bones as a whole - all of it scaled back by the same amount, not each point cut
					// off at 4 by itself (1.2.17i): with his lips 4+ off (his face's shapes open his mouth further than its bones), the
					// points at the cap and those just under it pointed different ways, and the inside of his mouth tore into shards and
					// dragged down between them
					// 1.2.17u: the upper and lower rim each scaled by itself, and at most 12 (was 4 for the whole rim): his lips opened up to
					// 11.6 from where the scene began (the log) while the inside of his mouth, on its bones, followed 2.4 of it - held to 4,
					// the lower rim could not follow his lower lip, and scaled as one with it, the upper rim was drawn down off his upper lip
					{
						const NiPoint3 up = Hh.rotate * NiPoint3(0, 0, 1);
						float most[2] = { 0.0f, 0.0f };
						std::vector<char> low(nM, 0);
						for (std::size_t j = 0; j < nM; ++j)
							if (pin[j]) {
								low[j] = dot(Xb[j] - w.mouthC, up) < 0.0f ? 1 : 0;
								most[low[j]] = std::max(most[low[j]], len(Dp[j]));
							}
						const float kS[2] = { most[0] > 4.0f ? 4.0f / most[0] : 1.0f, most[1] > 4.0f ? 4.0f / most[1] : 1.0f };   // (1.2.17v: back to 4 - at 12 the lower rim came out in front of his lower lip)
						for (std::size_t j = 0; j < nM; ++j) if (pin[j]) { Dp[j] = Dp[j] * kS[low[j]]; w.mawRimMost = std::max(w.mawRimMost, len(Dp[j])); }
						w.mawRimRaw = std::max(w.mawRimRaw, std::max(most[0], most[1]));
						w.dbgUpMost = std::max(w.dbgUpMost, most[0]);
						w.dbgLowMost = std::max(w.dbgLowMost, most[1]);
					}
					std::vector<NiPoint3> shT(nM);
					std::vector<char>     shOk(nM, 0);
					// z58: the rest by his face round it, as drawn now (his face's own buffer - with this pass's earlier moves in it)
					if (w.mawShell.size() == nM && !w.shellV.empty()) {
						std::vector<NiPoint3> sX(w.shellV.size());
						std::vector<char>     sOk(w.shellV.size(), 0);
						for (std::size_t q = 0; q < w.shellV.size(); ++q) {
							const std::uint32_t fv = w.shellV[q];
							if (fv >= nv) continue;
							const NiPoint3 Pm(v[fv * 4], v[fv * 4 + 1], v[fv * 4 + 2]);
							const auto&    k = w.shellK[q];
							NiPoint3       X(0, 0, 0);
							float          wt = 0.0f;
							for (int c = 0; c < 4; ++c) {
								const std::uint16_t b = k.bone[c];
								if (k.w[c] <= 0.0f || b >= nb || !okM[b]) continue;
								X += (M[b] * Pm) * k.w[c];
								wt += k.w[c];
							}
							if (wt > 0.5f) { sX[q] = X; sOk[q] = 1; }
						}
						for (std::size_t j = 0; j < nM; ++j) {
							if (pin[j] || !mawOk[j] || w.mawShell[j][0] < 0) continue;
							NiPoint3 Xf(0, 0, 0);
							bool     ok = true;
							for (int q = 0; q < 3 && ok; ++q) {
								const int sl = w.mawShell[j][q];
								ok = sl >= 0 && sOk[static_cast<std::size_t>(sl)];
								if (ok) Xf += sX[static_cast<std::size_t>(sl)] * w.mawShellW[j][q];
							}
							if (!ok) continue;
							shT[j] = Xf + Hh.rotate * w.mawShellOff[j];
							shOk[j] = 1;
							if (w.mawGum[j] >= 0) continue;   // (z60: a gum - placed with its tooth below)
							Dp[j] = shT[j] - Xb[j];
							pin[j] = 1; ++nPin;
						}
					}
					// its gums on their teeth, as the teeth are drawn now (their bones and your teeth settings)
					auto* td = w.teeth ? w.teeth->AsDynamicTriShape() : nullptr;
					auto* tsi = td ? td->GetGeometryRuntimeData().skinInstance.get() : nullptr;
					auto* tsd = tsi ? tsi->skinData.get() : nullptr;
					if (td && tsd && tsi->bones && tsd->boneData && !w.gums.empty()) {
						auto& trd = td->GetDynamicTrishapeRuntimeData();
						if (trd.dynamicData && trd.dataSize >= 16) {
							const std::uint32_t      tnb = tsd->bones;
							std::vector<NiTransform> TM(tnb);
							std::vector<char>        okT(tnb, 0);
							for (std::uint32_t b = 0; b < tnb; ++b) {
								if (!tsi->bones[b]) continue;
								const NiTransform& bw = (tsi->boneWorldTransforms && tsi->boneWorldTransforms[b]) ? *tsi->boneWorldTransforms[b] : tsi->bones[b]->world;
								TM[b] = bw * tsd->boneData[b].skinToBone;
								okT[b] = 1;
							}
							BSSpinLockGuard     tl(trd.lock);
							const std::uint32_t tnv = trd.dataSize / 16;
							const float*        tv = static_cast<const float*>(trd.dynamicData);
							for (std::size_t j = 0; j < nM; ++j) {
								const int gq = w.mawGum[j];
								if (gq < 0 || pin[j] || !mawOk[j]) continue;
								const auto& gl = w.gums[static_cast<std::size_t>(gq)];
								if (gl.t >= tnv) continue;
								const NiPoint3 tp(tv[gl.t * 4], tv[gl.t * 4 + 1], tv[gl.t * 4 + 2]);
								NiPoint3  Xt(0, 0, 0);
								NiMatrix3 At;
								for (auto& row : At.entry) for (float& e : row) e = 0.0f;
								float wt = 0.0f;
								for (int c = 0; c < 4; ++c) {
									const std::uint16_t b = gl.tk.bone[c];
									if (gl.tk.w[c] <= 0.0f || b >= tnb || !okT[b]) continue;
									Xt += (TM[b] * tp) * gl.tk.w[c];
									for (int i2 = 0; i2 < 3; ++i2)
										for (int j2 = 0; j2 < 3; ++j2) At.entry[i2][j2] += TM[b].rotate.entry[i2][j2] * TM[b].scale * gl.tk.w[c];
									wt += gl.tk.w[c];
								}
								if (wt <= 0.5f) continue;
								NiPoint3 T = Xt + At * gl.off;
								// z60: no further than half a unit off where his face round it would put it - its teeth parted ~4 units
								// (the teeth-open shape) and the gums went with them, tearing the lining off his face
								if (shOk[j]) {
									const NiPoint3 dd = T - shT[j];
									const float    ld = len(dd);
									if (ld > 0.5f) T = shT[j] + dd * (0.5f / ld);
								}
								Dp[j] = T - Xb[j];
								pin[j] = 1; ++nPin;
								const float lmv = len(T - mawX[j]);
								if (lmv > 0.02f) { ++w.gumMoved; w.gumMost = std::max(w.gumMost, lmv); }
								const NiPoint3 hv = Hh.rotate.Transpose() * (T - mawX[j]);
								if (gl.up) { w.gumSumU += hv; ++w.gumNU; } else { w.gumSumL += hv; ++w.gumNL; }
							}
						}
					}
					w.mawPinN += nPin;
					auto& D = w.mawD;
					for (std::size_t j = 0; j < nM; ++j)
						if (pin[j]) D[j] = Dp[j];
					const int iters = w.mawDInit ? 12 : 300;   // (kept from pass to pass: a few steps a pass follow it)
					for (int it = 0; it < iters; ++it)
						for (std::size_t j = 0; j < nM; ++j) {
							if (pin[j] || !mawOk[j] || w.mawNbr[j].empty()) continue;
							NiPoint3 a(0, 0, 0);
							int      na = 0;
							for (int o : w.mawNbr[j]) if (mawOk[static_cast<std::size_t>(o)]) { a += D[static_cast<std::size_t>(o)]; ++na; }
							if (na) D[j] = a * (1.0f / static_cast<float>(na));
						}
					w.mawDInit = true;
					for (std::size_t j = 0; j < nM; ++j) tgt[j] = Xb[j] + D[j];
				} else
					tgt = mawX;
				// how far past his face each part of it would be
				for (std::size_t j = 0; j < nM; ++j) {
					if (!mawOk[j]) continue;
					mawMove[j] = tgt[j] - mawX[j];
					// z71: its gums stay with their teeth - pulled in on their own (a snout's lower jaw front) they went up over his teeth
					if (j < w.mawByTeeth.size() && w.mawByTeeth[j]) continue;
					float r; NiPoint3 dir;
					const int b = binOf(tgt[j], r, dir, true);
					if (b < 0 || skinR[b] > 1e8f) continue;
					const bool  deep = dot(tgt[j] - C, f) < kY0 - kD * kDy;   // z97: (past the last ring: his head widens back there - a unit of leeway)
					const float e = r - (skinR[b] - 0.25f) - (deep ? 1.0f : 0.0f);   // (kept a quarter of a unit inside his skin)
					if (e <= 0.0f) {
						// z99m: close under his skin (within 0.75): his cheek swells a little there anyway - a margin, so the lining
						// moved about later in the pass (behind his lips, pulled down onto the shaft) does not come through it
						const float nearE = r - (skinR[b] - 0.75f) - (deep ? 1.0f : 0.0f);
						if (nearE > 0.0f) binExc[b] = std::max(binExc[b], 0.6f * std::min(nearE, 0.5f));
						continue;
					}
					if (e > 6.0f) {   // z84 (z85: past 6 - his cheeks now cover up to 4): far past his face (a very thick shaft spread it): not one for his cheek to cover - pulled straight back inside (it was left poking out through his jaw)
						mawMove[j] += dir * (-e);
						++w.mawPulled;
						w.mawMost = std::max(w.mawMost, e);
						continue;
					}
					exc[j] = e; mb[j] = b; mdir[j] = dir;
					binExc[b] = std::max(binExc[b], e);
				}
				// (z54: eased over time - read frame by frame, his cheeks jiggled as the inside of his mouth moved past part edges)
				for (int b = 0; b < kA * kD; ++b) {
					const float tau = binExc[b] > w.binExcS[b] ? 0.08f : 0.4f;
					w.binExcS[b] += (binExc[b] - w.binExcS[b]) * (1.0f - std::exp(-dt / tau));
					binExc[b] = w.binExcS[b];
				}
				// his cheeks and jaw out over it (at most "cheeks cover ...")
				// z85: a thick shaft fills his cheeks out further (60% of its own thickness at his lips) - they swell with his lips
				// instead of the inside of his mouth showing past them
				const float cmax = std::clamp(std::max(w.cheekMax, (nearM && w.cheekFill) ? mR * 0.6f * w.big : 0.0f), 0.0f, 4.0f * std::max(w.big, 1.0f));
				int nC = 0;
				if (cmax > 0.0f)
					for (std::size_t k = 0; k < nS; ++k) {
						const auto& sk = w.sel[k];
						if (!okA[k] || fBin[k] < 0 || sk.behind < 0.5f || sk.dLine < 0.8f) continue;
						const int b = fBin[k];
						if (fR[k] < skinR[b] - 0.4f) continue;   // (his face's outside only - the outermost of it there)
						const NiPoint3 dir = fDir[k];
						float e = 0.0f;   // (the most in its part and the ones beside it, eased off with distance round)
						const int id = b / kA, ia = b % kA;
						for (int dd = -1; dd <= 1; ++dd)
							for (int da = -1; da <= 1; ++da) {
								const int j = std::clamp(id + dd, 0, kD - 1) * kA + ((ia + da) % kA + kA) % kA;
								e = std::max(e, binExc[j] * ((dd == 0 && da == 0) ? 1.0f : 0.6f));
							}
						e = std::min(e, cmax);
						if (e > 0.01f) {
							want[k] += Ainv[k] * (dir * e);
							++nC;
							w.cheekMost = std::max(w.cheekMost, e);
						}
					}
				w.cheekN += nC;
				// and the rest of it pulled in
				for (std::size_t j = 0; j < nM; ++j)
					if (exc[j] > 0.0f) {
						const float pull = exc[j] - std::min(binExc[mb[j]], cmax) * 0.8f;
						if (pull > 0.0f) {
							mawMove[j] += mdir[j] * (-pull);
							++w.mawPulled;
							w.mawMost = std::max(w.mawMost, pull);
						}
					}
				// z70: and just behind his lips, inside their line. Above his upper lip there is more of his face further out (his
				// nose, a muzzle's split lip), so the outermost-skin test above let the lining's top just behind the lip come
				// through the middle of a Khajiit's upper lip as it was pulled down onto the shaft; the same under his lower lip
				{
					std::array<float, kA> lipR, lipY;
					lipR.fill(1e9f); lipY.fill(0.0f);
					std::array<int, kA> lipN{};
					for (std::size_t k = 0; k < nS && k < w.sel.size(); ++k) {
						if (!okA[k] || w.sel[k].dLine > 0.45f) continue;
						const NiPoint3 dd = Xw[k] - C;
						const float x = dot(dd, rg), z = dot(dd, u), r = std::sqrt(x * x + z * z);
						if (r < 0.2f) continue;
						int ia = static_cast<int>(std::floor((std::atan2(z, x) + kRingPi) / (2.0f * kRingPi) * kA));
						ia = (ia % kA + kA) % kA;
						lipR[ia] = std::min(lipR[ia], r);
						lipY[ia] += dot(dd, f);
						++lipN[ia];
					}
					for (int a = 0; a < kA; ++a) if (lipN[a]) lipY[a] /= static_cast<float>(lipN[a]);
					for (std::size_t j = 0; j < nM; ++j) {
						if (!mawOk[j] || (att && w.mawRim[j] >= 0) || (j < w.mawByTeeth.size() && w.mawByTeeth[j])) continue;   // (its rim stays on his lips; z71: its gums by their teeth - pulled in, they rode up over his lower teeth)
						const NiPoint3 P = mawX[j] + mawMove[j];
						const NiPoint3 dd = P - C;
						const float x = dot(dd, rg), z = dot(dd, u), r = std::sqrt(x * x + z * z);
						if (r < 0.2f) continue;
						int ia = static_cast<int>(std::floor((std::atan2(z, x) + kRingPi) / (2.0f * kRingPi) * kA));
						ia = (ia % kA + kA) % kA;
						float lr = 1e9f, ly = 0.0f;
						for (int da = -1; da <= 1; ++da) {
							const int a = ((ia + da) % kA + kA) % kA;
							if (lipN[a] && lipR[a] < lr) { lr = lipR[a]; ly = lipY[a]; }
						}
						if (lr > 1e8f) continue;
						const float y = dot(dd, f);
						// z71: only at his lips' own depth (full from 0.2 behind their line, none past 0.5) and at most 0.6. To a unit behind
						// it took the lining that rises behind his lips into his gums (inside his face, further out than his lips' edge) and
						// pulled it down to their edge - up to 4 units: the inside of his mouth came off his upper lip (a Khajiit's)
						const float t = std::clamp((y - (ly - 0.5f)) / 0.3f, 0.0f, 1.0f);
						const float e = (r - lr) * t;
						if (e <= 0.0f) continue;
						mawMove[j] += (rg * x + u * z) * (-std::min(e, 0.6f) / r);
						++w.mawPulled;
						w.mawMost = std::max(w.mawMost, e);
					}
					// z99i: and never in front of his lips. The tests above look outward from his mouth's middle line (through his
					// cheeks and jaw, past his lips' edge); where his lower lip rolls out round the shaft its front faces forward, and
					// the lining stretched from its pinned edge (up to 5 units off its bones) came through the front of the lip - grey
					// patches over his lower lip and flaps at its corners. Each part round his lips (angle and distance from the
					// middle line): how far forward his face's front reaches there; the lining is kept 0.25 behind it
					constexpr int kRB = 40;   // (0.3 units each, out to 12)
					std::vector<float> frontY(static_cast<std::size_t>(kA) * kRB, -1e9f);
					for (std::size_t k = 0; k < nS && k < w.sel.size(); ++k) {
						if (!okA[k] || w.sel[k].dLine > 3.0f) continue;
						const NiPoint3 dd = Xw[k] - C;
						const float x = dot(dd, rg), z = dot(dd, u), r = std::sqrt(x * x + z * z);
						if (r < 0.2f) continue;
						int ia = static_cast<int>(std::floor((std::atan2(z, x) + kRingPi) / (2.0f * kRingPi) * kA));
						ia = (ia % kA + kA) % kA;
						const int rb = static_cast<int>(r / 0.3f);
						if (rb >= kRB) continue;
						float& fy = frontY[static_cast<std::size_t>(ia) * kRB + rb];
						fy = std::max(fy, dot(dd, f));
					}
					for (std::size_t j = 0; j < nM; ++j) {
						if (!mawOk[j] || (j < w.mawByTeeth.size() && w.mawByTeeth[j])) continue;
						const NiPoint3 P = mawX[j] + mawMove[j];
						const NiPoint3 dd = P - C;
						const float x = dot(dd, rg), z = dot(dd, u), r = std::sqrt(x * x + z * z);
						if (r < 0.2f) continue;
						int ia = static_cast<int>(std::floor((std::atan2(z, x) + kRingPi) / (2.0f * kRingPi) * kA));
						ia = (ia % kA + kA) % kA;
						float lr = 1e9f, ly = 0.0f;
						for (int da = -1; da <= 1; ++da) {
							const int a = ((ia + da) % kA + kA) % kA;
							if (lipN[a] && lipR[a] < lr) { lr = lipR[a]; ly = lipY[a]; }
						}
						if (lr > 1e8f || r < lr - 0.2f || r > lr + 4.0f) continue;   // (round his lips only - not in the mouth's opening)
						const float y = dot(dd, f);
						if (y < ly - 1.5f) continue;   // (deep inside: not near his lips' front)
						const int rb = static_cast<int>(r / 0.3f);
						if (rb >= kRB) continue;
						float fy = -1e9f;   // (its part and those beside it - the front's lowest there, to be safe at their edges)
						int   nF = 0;
						for (int da = -1; da <= 1; ++da)
							for (int dr = -1; dr <= 1; ++dr) {
								const int a = ((ia + da) % kA + kA) % kA, b2 = rb + dr;
								if (b2 < 0 || b2 >= kRB) continue;
								const float v = frontY[static_cast<std::size_t>(a) * kRB + b2];
								if (v < -1e8f) continue;
								fy = nF ? std::min(fy, v) : v;
								++nF;
							}
						if (!nF) continue;
						const float e = y - (fy - 0.25f);
						if (e <= 0.0f) continue;
						// z99s: a little only - lining far in front of his lips' front there is a snout's own (an Argonian's opens
						// long and wide): pulled back up to 5 units it came away from his jaw and teeth (the inside of his mouth hung
						// apart from them). What comes through a lip is a little in front of it
						// 1.2.17j: faded out from 1.5 to 3 in front, not cut at 1.5 - a point crossing 1.5 jumped between pulled back and left
						// out in front, pass to pass: the inside of his mouth flashed open and shut over his lips
						if (e > 3.0f) continue;
						const float keepF = e <= 1.5f ? 1.0f : (3.0f - e) / 1.5f;
						mawMove[j] += f * (-std::min(e, 2.0f) * keepF);
						// z99m: moved back, it can come out through his cheek behind his lip's corner (his face is narrower there and
						// the cheek test above has already run - a patch of the lining showed on a woman's cheek): kept inside his
						// face's outside there too
						{
							float r2; NiPoint3 dir2;
							const int b2 = binOf(mawX[j] + mawMove[j], r2, dir2, true);
							if (b2 >= 0 && skinR[b2] < 1e8f) {
								const float out2 = r2 - (skinR[b2] - 0.25f);
								if (out2 > 0.0f) mawMove[j] += dir2 * (-std::min(out2, 2.0f));
							}
						}
						++w.mawFront;
						w.mawFrontMost = std::max(w.mawFrontMost, e);
					}
				}
			}
		}
		// z97: his cheeks follow his lips open - as his lips spread round the shaft (his jaw and lip bones, the rig's shapes, the
		// push above) the face round them goes out with them, most at his lips and less further off, most at his cheeks (the sides)
		// - his cheeks stayed where they were and the inside of his mouth showed past them (a woman's most)
		if (w.cheekFill && w.headNode && nS) {   // (his lips' own place read all through the scene; his cheeks pushed with the shaft at his mouth)
			constexpr int kA2 = 24;
			const NiTransform& Hh = w.headNode->world;
			const NiPoint3     C = Hh * w.mouthLocal;
			const NiPoint3     f = norm(Hh.rotate * w.fwdLocal), u0 = norm(Hh.rotate * w.upLocal);
			const NiPoint3     rg = norm(NiPoint3(f.y * u0.z - f.z * u0.y, f.z * u0.x - f.x * u0.z, f.x * u0.y - f.y * u0.x));
			const NiPoint3     u = norm(NiPoint3(rg.y * f.z - rg.z * f.y, rg.z * f.x - rg.x * f.z, rg.x * f.y - rg.y * f.x));
			auto angOf = [&](float x, float z) {
				int ia = static_cast<int>(std::floor((std::atan2(z, x) + kRingPi) / (2.0f * kRingPi) * kA2));
				return (ia % kA2 + kA2) % kA2;
			};
			std::array<float, kA2> now{};
			std::array<int, kA2>   nN{};
			for (std::size_t k = 0; k < nS; ++k) {   // his lips' line now, round his mouth
				if (!okA[k] || w.sel[k].dLine > 0.45f) continue;
				const NiPoint3 dd = Xw[k] - C;   // (his face as the game has it - his bones and shapes, not this pass's push)
				const float x = dot(dd, rg), z = dot(dd, u), r = std::sqrt(x * x + z * z);
				if (r < 0.1f) continue;
				const int a = angOf(x, z);
				now[a] += r; ++nN[a];
			}
			if (w.lipRestR.size() != kA2) { w.lipRestR.assign(kA2, 1e9f); w.lipOpenS.assign(kA2, 0.0f); }
			std::array<float, kA2> open{};
			for (int a = 0; a < kA2; ++a) {
				if (!nN[a]) continue;
				const float r = now[a] / static_cast<float>(nN[a]);
				// his lips' own place: the closest they have been (it creeps out very slowly, in case that was a squeeze)
				w.lipRestR[a] = std::min(w.lipRestR[a] + 0.02f * dt, r);
				open[a] = std::max(r - w.lipRestR[a], 0.0f);
			}
			// filled round (a part with none of his lips' line in it takes its neighbours') and eased
			for (int a = 0; a < kA2; ++a) {
				float o = open[a];
				if (!nN[a]) { const int l = (a + kA2 - 1) % kA2, rr = (a + 1) % kA2; o = 0.5f * (open[l] + open[rr]); }
				w.lipOpenS[a] += (o - w.lipOpenS[a]) * (1.0f - std::exp(-dt / 0.12f));
			}
			const float gain = 0.75f * std::clamp(w.big, 0.5f, 2.0f);
			int nF = 0;
			for (std::size_t k = 0; nearM && k < nS; ++k) {
				const auto& sk = w.sel[k];
				if (!okA[k] || !sk.outer || sk.dLine <= 0.45f || sk.dLine > 6.0f) continue;   // (his face's outside round his lips - not his lips' line, not his mouth's lining)
				const NiPoint3 dd = Xw[k] - C;
				const float y = dot(dd, f);
				if (y < -7.0f || y > 3.0f) continue;
				const float x = dot(dd, rg), z = dot(dd, u), r = std::sqrt(x * x + z * z);
				if (r < 0.3f) continue;
				const int a = angOf(x, z);
				const float o = 0.25f * w.lipOpenS[(a + kA2 - 1) % kA2] + 0.5f * w.lipOpenS[a] + 0.25f * w.lipOpenS[(a + 1) % kA2];
				if (o < 0.02f) continue;
				const float fall = std::exp(-(sk.dLine - 0.45f) / 2.2f);   // (most next to his lips, half about 1.5 units off)
				const float side = 0.15f + 0.85f * std::fabs(x) / r;        // (most at his cheeks; little above and below - his nose and chin stay)
				const float e = std::min(o * gain * fall * side, 3.0f * std::max(w.big, 1.0f));
				if (e < 0.01f) continue;
				const NiPoint3 dir = (rg * x + u * z) * (1.0f / r);
				want[k] += Ainv[k] * (dir * e);
				++nF;
				w.cheekMost = std::max(w.cheekMost, e);
			}
			w.cheekN += nF;
		}
		// z47: smoothed with its neighbours (no tears, no spikes) - a pushed-out one still ends at least out of the shaft
		if (nearM && w.nbr.size() == nS) {
			std::vector<NiPoint3> sm2 = want, nx(nS);
			for (int it2 = 0; it2 < 4; ++it2) {
				for (std::size_t k = 0; k < nS; ++k) {
					const auto& nb2 = w.nbr[k];
					if (nb2.empty()) { nx[k] = sm2[k]; continue; }
					NiPoint3 avg(0, 0, 0);
					for (int o : nb2) avg += sm2[o];
					avg = avg * (1.0f / static_cast<float>(nb2.size()));
					nx[k] = want[k] * 0.4f + avg * 0.6f;
				}
				sm2.swap(nx);
			}
			for (std::size_t k = 0; k < nS; ++k)
				if (hard[k]) {
					const float d0 = dot(sm2[k], outN[k]);
					if (d0 < outD[k])
						sm2[k] += outN[k] * (outD[k] - d0);
				}
			// z62: his lower lip's red takes its line's grip (at least that much of it - smoothed, it lost most of it)
			for (std::size_t k = 0; k < nS; ++k) {
				const auto& s3 = w.sel[k];
				if (s3.followW <= 0.0f || s3.follow[1] < 0 || hard[k]) continue;
				const NiPoint3 g = (sm2[static_cast<std::size_t>(s3.follow[0])] + sm2[static_cast<std::size_t>(s3.follow[1])]) * (0.5f * s3.followW);
				const float    lg = len(g);
				if (lg > 1e-4f) {
					const NiPoint3 gn = g * (1.0f / lg);
					const float    have = dot(sm2[k], gn);
					if (have < lg) sm2[k] += gn * (lg - have);
				}
			}
			want.swap(sm2);
		}
		// z99: his chin keeps its round shape - below his lower lip and towards the middle, the moves above (the lower lip pushed
		// out round a thick shaft and smoothed into what is next to it, his jaw swelled over the inside of his mouth, his cheeks
		// following his lips) are let through only in part. All of them together pulled his chin forward into a ridge (a duck's bill)
		if (w.headNode && nS) {
			const NiTransform& Hh = w.headNode->world;
			const NiPoint3     C = Hh * w.mouthLocal;
			const NiPoint3     f = norm(Hh.rotate * w.fwdLocal), u0 = norm(Hh.rotate * w.upLocal);
			const NiPoint3     rg = norm(NiPoint3(f.y * u0.z - f.z * u0.y, f.z * u0.x - f.x * u0.z, f.x * u0.y - f.y * u0.x));
			const NiPoint3     u = norm(NiPoint3(rg.y * f.z - rg.z * f.y, rg.z * f.x - rg.x * f.z, rg.x * f.y - rg.y * f.x));
			float zLow = 1e9f;   // his lower lip's line at its middle (as the game has his face)
			for (std::size_t k = 0; k < nS; ++k) {
				if (!okA[k] || w.sel[k].dLine > 0.45f) continue;
				const NiPoint3 dd = Xw[k] - C;
				if (std::fabs(dot(dd, rg)) < 1.2f) zLow = std::min(zLow, dot(dd, u));
			}
			if (zLow < 1e8f)
				for (std::size_t k = 0; k < nS; ++k) {
					if (!okA[k] || w.sel[k].dLine <= 0.45f) continue;   // (his lips themselves move as they did)
					const NiPoint3 dd = Xw[k] - C;
					const float below = zLow - dot(dd, u);              // (how far under his lower lip)
					const float x = std::fabs(dot(dd, rg));
					const float tb = std::clamp((below - 0.6f) / 1.2f, 0.0f, 1.0f), tx = std::clamp(1.0f - (x - 1.5f) / 2.0f, 0.0f, 1.0f);
					const float chin = tb * tb * (3.0f - 2.0f * tb) * tx;
					if (chin > 0.0f) want[k] = want[k] * (1.0f - 0.8f * chin);
				}
		}
		for (std::size_t k = 0; k < nS; ++k) {
			auto& s = w.sel[k];
			if (s.i >= nv || !s.k.ok)
				continue;
			float*         q = v + static_cast<std::size_t>(s.i) * 4;
			const NiPoint3 cur(q[0], q[1], q[2]);
			NiPoint3       out = s.base;
			if (nearM && okA[k]) {
				// z46: eased onto it (out quickly, back slowly)
				// 1.2.17h: his cheeks eased more slowly both ways - out at 0.02 s they took every stroke's change of the shaft in his mouth at
				// once and pumped in and out (the cheek jitter); his lips keep the quick grip
				const bool  outw = dot(want[k], want[k]) > dot(s.disp, s.disp);
				const float tau = s.cheek ? (outw ? 0.10f : 0.25f) : (outw ? 0.05f : 0.12f);   // (1.2.18b: his lips out in 0.05 s, was 0.02 - at 0.02 they took every pass's small change at once: a slight shake)
				s.disp += (want[k] - s.disp) * (1.0f - std::exp(-dt / tau));
				out = s.base + s.disp;
			} else {   // 1.2.17f: eased back (it was put straight back - a snap each time the shaft left his lips)
				s.disp = s.disp * std::exp(-dt / 0.12f);
				if (len(s.disp) < 1e-3f) s.disp = NiPoint3(0, 0, 0);
				out = s.base + s.disp;
			}
			if (s.have) { w.tr.faceOut = std::max(w.tr.faceOut, len(out - s.wrote)); if (len(out - s.wrote) > 1.5f && g_clock - w.trAt > 3.0 && w.trAfter < 0) { w.trAfter = 10; w.trAt = g_clock; } }   // 1.2.17x
			if (s.have && Config::get().debugLog && len(out - s.wrote) > 1.5f) {   // 1.2.17k: (for the log - a face point jumping in one pass)
				static double jAt3 = 0.0;
				if (g_clock - jAt3 > 0.5) {
					jAt3 = g_clock;
					logs::info("DeepFit: face jump - {:08X}: a point of his face moved {:.2f} in one pass (the wrap's move on it {:.2f}, its own place moved {:.2f}; found drawn {:.2f} from what DeepFit wrote last, base shape held {:.2f})",
						ref->GetFormID(), len(out - s.wrote), len(s.disp), len((out - s.disp) - (s.wrote - s.hold)), len(cur - s.wrote), len(s.hold));
				}
			}
			selHold(w.faceFod.get(), w.faceFodOrig, s);   // 1.2.17e
			if (!samePt(out, cur)) {
				q[0] = out.x; q[1] = out.y; q[2] = out.z;
			}
			s.wrote = out;
			s.have = true;
		}
		// z99m: its teeth carried with his lips' line (eased in as the shaft comes to his mouth, back to their own place as it leaves)
		if (w.teethOn && w.teeth) {
			auto* td = w.teeth->AsDynamicTriShape();
			if (td && td->GetDynamicTrishapeRuntimeData().dynamicData && td->GetDynamicTrishapeRuntimeData().dataSize >= 16) {
				auto& trd = td->GetDynamicTrishapeRuntimeData();
				BSSpinLockGuard     tl(trd.lock);
				const std::uint32_t tnv = trd.dataSize / 16;
				float*              tvv = static_cast<float*>(trd.dynamicData);
				const NiTransform   tFHx = headXf(w.geo.get());               // z99y
				const NiTransform   tTHi = headXf(w.teeth.get()).Invert();
				for (std::size_t j = 0; j < w.teethSel.size(); ++j) {
					auto& ts = w.teethSel[j];
					if (ts.i >= tnv) continue;
					float*         q = tvv + static_cast<std::size_t>(ts.i) * 4;
					const NiPoint3 cur(q[0], q[1], q[2]);
					if (!(ts.have && samePt(cur, ts.wrote))) ts.base = rebuiltBase(cur, ts.hold, ts.base, ts.have);   // (1.2.17w)   // (1.2.17h: a rebuild carries the last move - taken off)
					NiPoint3 want(0, 0, 0);
					if (nearM) {
						NiPoint3 mv(0, 0, 0), bw(0, 0, 0);
						for (int a = 0; a < 4; ++a) {
							const int k = w.teethA[j][a];
							if (k < 0 || static_cast<std::size_t>(k) >= nS || w.sel[static_cast<std::size_t>(k)].i >= nv) continue;
							const auto&  fs = w.sel[static_cast<std::size_t>(k)];
							const float* fq = v + static_cast<std::size_t>(fs.i) * 4;
							const NiPoint3 fNow(fq[0], fq[1], fq[2]);
							mv += (fNow - w.lineSet[static_cast<std::size_t>(k)]) * w.teethW[j][a];
							// z99y: and what his face's bones do to that point - on a High Poly Head his jaw drops by DeepFit's bones, not
							// shapes: his lower teeth saw nothing of it and hung in his open mouth
							if (fs.k.ok) {
								NiPoint3 X; NiMatrix3 A;
								if (skinnedNow(w.geo.get(), fNow, fs.k, X, A)) {
									const NiPoint3 d = X - tFHx * fNow;
									if (std::isfinite(d.x) && len(d) < 15.0f) bw += d * w.teethW[j][a];
								}
							}
						}
						want = (w.teethSet[j] + (w.teethX.rotate * mv) * w.teethX.scale + (tTHi.rotate * bw) * tTHi.scale) - ts.base;   // (z99s: in its own space)
					}
					const float tau = dot(want, want) > dot(ts.disp, ts.disp) ? 0.05f : 0.15f;
					ts.disp += (want - ts.disp) * (1.0f - std::exp(-dt / tau));
					const NiPoint3 out = ts.base + ts.disp;
					selHold(w.teethFod.get(), w.teethFodOrig, ts);   // 1.2.17h
					if (!samePt(out, cur)) { q[0] = out.x; q[1] = out.y; q[2] = out.z; }
					ts.wrote = out;
					ts.have = true;
				}
			}
		}
		// z99l: his beard written with the points of his face it rides on
		for (std::size_t b = 0; b < w.beardG.size() && b < w.beardSel.size() && b < w.beardK.size(); ++b) {
			auto* bd = w.beardG[b] ? w.beardG[b]->AsDynamicTriShape() : nullptr;
			if (!bd || !w.beardG[b]->parent) continue;
			auto& brd = bd->GetDynamicTrishapeRuntimeData();
			if (!brd.dynamicData || brd.dataSize < 16) continue;
			BSSpinLockGuard     bl(brd.lock);
			const std::uint32_t bnv = brd.dataSize / 16;
			// z99r: his face's bones' share - on a High Poly Head his lips and jaw move by DeepFit's bones, not shapes; the beard
			// (on his head bone only) stayed put and his lips came out over it. What those bones add to each face point is added
			const NiTransform fHx = headXf(w.geo.get());
			const NiTransform bHi = headXf(w.beardG[b].get()).Invert();
			float*              bvv = static_cast<float*>(brd.dynamicData);
			// z99z: a beard's vertices are far fewer than his face's - between two of them his swelled cheek bulged out past the
			// straight line the beard's triangle drew, and came out through it in patches (with beard-follow off too: the beard
			// was where DeepFit put it). Every move outward is taken a third further (at most 1 unit more), so the beard rides
			// over the bulge between its points. Outward: away from the middle of the beard's own rest shape (inside his head)
			NiPoint3 bCen(0, 0, 0);
			if (b < w.beardRest.size() && !w.beardRest[b].empty()) {
				for (const auto& p0 : w.beardRest[b]) bCen += p0;
				bCen = bCen * (1.0f / static_cast<float>(w.beardRest[b].size()));
			}
			auto overRide = [&](const NiPoint3& rest0, NiPoint3 d) {
				const NiPoint3 outDir = rest0 - bCen;
				const float    od = len(outDir);
				if (od < 1e-4f) return d;
				const float along = dot(d, outDir) / od;   // (how far it moves outward)
				if (along <= 0.0f) return d;
				return d + outDir * (std::min(along * 0.2f, 0.6f) / od);   // (z99z7: 0.2, at most 0.6 - the guard below keeps it over the bulge now)
			};
			// z99z: the beard kept over every face vertex under it - how far each has come out past the beard point since it was bound
			// (its move against the beard point's own, along the beard's outward facing there), the most of them added outward (at
			// most 2). The beard is far coarser than his face: its points followed the face points they ride on, and the face between
			// them still bulged out through it in patches
			auto guard = [&](std::uint32_t bvi, const NiPoint3& rest0, const NiPoint3& out, const NiPoint3& boneD) {
				if (b >= w.beardNb.size() || bvi >= w.beardNb[b].size() || w.beardNb[b][bvi].empty() || b >= w.beardX.size()) return out;
				NiPoint3    outDir = rest0 - bCen;
				const float od = len(outDir);
				if (od < 1e-4f) return out;
				outDir = outDir * (1.0f / od);
				const NiPoint3 mine = out - rest0 - boneD;   // (the beard point's own move, without his face bones' share - the face's numbers have none)
				// z99z8: the face under it on AVERAGE (the nearer the point, the more it counts), not its single highest point - one lip
				// point pushed out round the shaft lifted the beard on his chin that far, and the chin beard stood off his chin
				float sumW = 0.0f, sumR = 0.0f;
				const auto& nbList = w.beardNb[b][bvi];
				const std::vector<float>* nbW = (b < w.beardNbW.size() && bvi < w.beardNbW[b].size()) ? &w.beardNbW[b][bvi] : nullptr;
				for (std::size_t q = 0; q < nbList.size(); ++q) {
					const auto f = nbList[q];
					if (f >= nv || f >= w.faceRestAll.size()) continue;
					const float*   fq = v + static_cast<std::size_t>(f) * 4;
					const NiPoint3 fm = (w.beardX[b].rotate * (NiPoint3(fq[0], fq[1], fq[2]) - w.faceRestAll[f])) * w.beardX[b].scale;
					const float    wq = nbW && q < nbW->size() ? (*nbW)[q] : 1.0f;
					sumW += wq;
					sumR += wq * std::max(0.0f, dot(fm - mine, outDir));
				}
				const float most = sumW > 0.0f ? std::min(sumR / sumW, 1.0f) : 0.0f;
				if (!(most > 0.0f)) return out;
				w.bdGuard = std::max(w.bdGuard, most);
				return out + outDir * most;
			};
			// z99z: the move also put in the beard's base shape (FOD) - the game rebuilt the beard from it after DeepFit had written it
			// (97% of passes) and drew its own: its result without DeepFit's offset is kept, and the offset made what DeepFit wants
			BSFaceGenBaseMorphExtraData* fod = (Config::get().beardHold && b < w.beardFod.size()) ? w.beardFod[b].get() : nullptr;
			auto hold = [&](std::uint32_t bvi, const NiPoint3& cur, bool sameAsWrote, const NiPoint3& out) {
				if (!fod || b >= w.fodOrig.size() || bvi >= w.fodOrig[b].size() || bvi >= fod->vertexCount) return;
				auto& off = w.fodOff[b][bvi];
				auto& raw = w.fodRaw[b][bvi];
				if (!sameAsWrote) raw = cur - off;   // (the game's own, without DeepFit's offset)
				NiPoint3 want = out - raw;
				// 1.2.17g: held to 20 (along its way) - over 6 it was dropped to nothing: his beard is moved up to ~11 by his face's shapes
				// and ~5 by its bones in a scene, so the rebuilds (45% of passes) drew it without DeepFit's move: torn off his chin for a frame
				if (const float wl = len(want); !std::isfinite(wl)) want = NiPoint3(0, 0, 0); else if (wl > 20.0f) want = want * (20.0f / wl);
				off = want;
				fod->vertexData[bvi] = w.fodOrig[b][bvi] + off;
			};
			for (std::size_t j = 0; j < w.beardSel[b].size(); ++j) {
				auto& bs = w.beardSel[b][j];
				const int k = w.beardK[b][j];
				if (bs.i >= bnv || k < 0 || static_cast<std::size_t>(k) >= nS) continue;
				float*         q = bvv + static_cast<std::size_t>(bs.i) * 4;
				const NiPoint3 cur(q[0], q[1], q[2]);
				if (!(bs.have && samePt(cur, bs.wrote))) bs.base = cur;   // (FaceGen / MFEE wrote it again: its own place now)
				const auto& fs = w.sel[static_cast<std::size_t>(k)];
				if (bs.have) { const float off = len(cur - bs.wrote); if (off > 1e-4f) { ++w.bdOver; w.bdRewrote = std::max(w.bdRewrote, off); } }   // z99v
				++w.bdN;
				w.bdWrap = std::max(w.bdWrap, len(fs.disp));
				bs.disp = fs.disp;
				// z99q: and every other move of the face point it sits on since it was chosen (his cheeks' shapes, his jaw's and lips'
				// shapes): the beard took only the wrap's pushes, and his swelled cheeks came out through it - the beard went by its
				// own shapes (through MFEE, which doesn't always take it on a High Poly Head). It is put where its face point took it
				const bool rest = b < w.beardRest.size() && j < w.beardRest[b].size() && b < w.beardFaceRest.size() && j < w.beardFaceRest[b].size();
				if (rest && fs.have) { bs.disp = bs.disp + (fs.base - w.beardFaceRest[b][j]); w.bdShape = std::max(w.bdShape, len(fs.base - w.beardFaceRest[b][j])); }
				if (b < w.beardX.size()) bs.disp = (w.beardX[b].rotate * bs.disp) * w.beardX[b].scale;   // z99n: (his face's move in the beard's own space)
				NiPoint3 boneD(0, 0, 0);   // z99z
				if (rest && fs.have && fs.k.ok) {   // z99r
					NiPoint3 X; NiMatrix3 A;
					const NiPoint3 mp = fs.base + fs.disp;
					if (skinnedNow(w.geo.get(), mp, fs.k, X, A)) {
						const NiPoint3 d = X - fHx * mp;
						if (std::isfinite(d.x) && len(d) < 15.0f) { boneD = (bHi.rotate * d) * bHi.scale; bs.disp = bs.disp + boneD; w.bdBone = std::max(w.bdBone, len(d)); }
					}
				}
				// (z99z7: the overshoot on his face's shapes only, not on his jaw's bones - his chin and jaw move by their bones and the
				// beard stood off them, puffed out round the parts that barely stretch)
				NiPoint3 out = rest && fs.have ? w.beardRest[b][j] + overRide(w.beardRest[b][j], bs.disp - boneD) + boneD : bs.base + bs.disp;   // (z99z: over the bulge)
				if (rest && fs.have) out = guard(bs.i, w.beardRest[b][j], out, boneD);   // z99z
				if (bs.have) { w.tr.beardOut = std::max(w.tr.beardOut, len(out - bs.wrote)); if (len(out - bs.wrote) > 1.5f && g_clock - w.trAt > 3.0 && w.trAfter < 0) { w.trAfter = 10; w.trAt = g_clock; } }   // 1.2.17x
				if (bs.have && Config::get().debugLog && len(out - bs.wrote) > 1.5f) {   // 1.2.17k: (for the log)
					static double jAt2 = 0.0;
					if (g_clock - jAt2 > 0.5) {
						jAt2 = g_clock;
						logs::info("DeepFit: beard jump - {:08X}: a point at his mouth moved {:.2f} in one pass (the wrap's move on it {:.2f}, his face's bones {:.2f}; found drawn {:.2f} from what DeepFit wrote last)",
							ref->GetFormID(), len(out - bs.wrote), len(bs.disp), len(boneD), len(cur - bs.wrote));
						// 1.2.17n: and what the shaft did at his mouth since the last pass (its middle there moving against his mouth's centre,
						// its thickness there, how far its middle is from his mouth's centre)
						logs::info("DeepFit: beard jump - {:08X}: the shaft's middle at his mouth moved {:.2f} against his mouth (it moved {:.2f}, his mouth {:.2f}); its thickness there {:.2f} -> {:.2f}; from his mouth's centre {:.2f} -> {:.2f}",
							ref->GetFormID(), len((w.dbgAt[0] - w.dbgMC[0]) - (w.dbgAt[1] - w.dbgMC[1])), len(w.dbgAt[0] - w.dbgAt[1]), len(w.dbgMC[0] - w.dbgMC[1]),
							w.dbgR[1] * 2.0f, w.dbgR[0] * 2.0f, w.dbgD[1], w.dbgD[0]);
					}
				}
				// 1.2.17o: a beard point moves at most 0.6 a pass (1.2 a frame). His face's own shape came now and then 1.6-1.9 off for a
				// frame or two (FaceGen - the shaft held still, the log showed), and his beard, laid over his face (the bulge guard and
				// overshoot on top), went 4-5 down and back: the "teleport". His real moves are far slower than this
				if (bs.have) {
					const NiPoint3 st = out - bs.wrote;
					const float    sl = len(st);
					if (sl > 0.6f) out = bs.wrote + st * (0.6f / sl);
				}
				hold(bs.i, cur, bs.have && samePt(cur, bs.wrote), out);   // z99z
				if (!samePt(out, cur)) { q[0] = out.x; q[1] = out.y; q[2] = out.z; }
				bs.wrote = out;
				bs.have = true;
			}
			// z99u: the rest of the beard - on his cheeks, jaw and chin past the wrap's reach, where his cheeks swell by their own
			// shape: each vertex put where the face point under it went (its shapes and its bones), as the ones round his mouth
			if (b < w.beardFar.size())
				for (auto& f : w.beardFar[b]) {
					if (f.bi >= bnv || f.fi >= nv) continue;
					float*         q = bvv + static_cast<std::size_t>(f.bi) * 4;
					const NiPoint3 cur(q[0], q[1], q[2]);
					const float*   fq = v + static_cast<std::size_t>(f.fi) * 4;
					const NiPoint3 fNow(fq[0], fq[1], fq[2]);
					NiPoint3       d = fNow - f.faceRest;
					if (b < w.beardX.size()) d = (w.beardX[b].rotate * d) * w.beardX[b].scale;
					NiPoint3 boneD(0, 0, 0);   // z99z
					if (f.k.ok) {
						NiPoint3 X; NiMatrix3 A;
						if (skinnedNow(w.geo.get(), fNow, f.k, X, A)) {
							const NiPoint3 bd2 = X - fHx * fNow;
							if (std::isfinite(bd2.x) && len(bd2) < 15.0f) { boneD = (bHi.rotate * bd2) * bHi.scale; d = d + boneD; }
						}
					}
					if (!(len(d) < 20.0f)) continue;
					d = d * f.w; boneD = boneD * f.w;   // z99z6
					NiPoint3 out = guard(f.bi, f.rest, f.rest + overRide(f.rest, d - boneD) + boneD, boneD);   // (z99z; z99z7: not on the bones' share)
					if (f.have && Config::get().debugLog && len(out - f.wrote) > 1.5f) {   // 1.2.17k: (for the log - a beard point jumping in one pass)
						static double jAt = 0.0;
						if (g_clock - jAt > 0.5) {
							jAt = g_clock;
							logs::info("DeepFit: beard jump - {:08X}: a point past his mouth moved {:.2f} in one pass (his face point moved {:.2f} since it was bound, his face's bones {:.2f}; found drawn {:.2f} from what DeepFit wrote last)",
								ref->GetFormID(), len(out - f.wrote), len(fNow - f.faceRest), len(boneD), len(cur - f.wrote));
						}
					}
					if (f.have) {   // 1.2.17o: at most 0.6 a pass (see the beard at his mouth below)
						const NiPoint3 st = out - f.wrote;
						const float    sl = len(st);
						if (sl > 0.6f) out = f.wrote + st * (0.6f / sl);
					}
					hold(f.bi, cur, f.have && samePt(cur, f.wrote), out);   // z99z
					if (!samePt(out, cur)) { q[0] = out.x; q[1] = out.y; q[2] = out.z; }
					f.wrote = out;
					f.have = true;
				}
		}
		// z52: the inside of his mouth's moves written (eased, as his face's)
		if (md && !mawMove.empty()) {
			auto& mrd = md->GetDynamicTrishapeRuntimeData();
			if (mrd.dynamicData && mrd.dataSize >= 16) {
				BSSpinLockGuard     ml(mrd.lock);
				const std::uint32_t mnv = mrd.dataSize / 16;
				float*              mvv = static_cast<float*>(mrd.dynamicData);
				for (std::size_t j = 0; j < w.mawSel.size() && j < mawMove.size(); ++j) {
					auto& s = w.mawSel[j];
					if (s.i >= mnv || !mawOk[j]) continue;
					float*         q = mvv + static_cast<std::size_t>(s.i) * 4;
					const NiPoint3 cur(q[0], q[1], q[2]);
					const NiPoint3 wantM = len(mawMove[j]) > 1e-4f ? mawAi[j] * mawMove[j] : NiPoint3(0, 0, 0);
					// 1.2.17i: eased both ways at a tenth of a second or more - out at 0.02 s it followed each stroke's quick pull on his lips
					// at once and the inside of his mouth flashed open and shut over 2-5 frames
					const float    tau = dot(wantM, wantM) > dot(s.disp, s.disp) ? 0.10f : 0.15f;
					s.disp += (wantM - s.disp) * (1.0f - std::exp(-dt / tau));
					const NiPoint3 out = s.base + s.disp;
					selHold(w.mawFod.get(), w.mawFodOrig, s);   // 1.2.17e
					if (!samePt(out, cur)) { q[0] = out.x; q[1] = out.y; q[2] = out.z; }
					s.wrote = out;
					s.have = true;
				}
			}
		} else if (md && !nearM) {
			// 1.2.17f: eased back as his face is, then let go (it was put straight back)
			bool left = false;
			auto& mrd = md->GetDynamicTrishapeRuntimeData();
			if (mrd.dynamicData && mrd.dataSize >= 16) {
				BSSpinLockGuard     ml(mrd.lock);
				const std::uint32_t mnv = mrd.dataSize / 16;
				float*              mvv = static_cast<float*>(mrd.dynamicData);
				for (auto& s : w.mawSel) {
					if (!s.have || s.i >= mnv) continue;
					float*         q = mvv + static_cast<std::size_t>(s.i) * 4;
					const NiPoint3 cur(q[0], q[1], q[2]);
					if (!samePt(cur, s.wrote)) s.base = rebuiltBase(cur, s.hold, s.base, s.have);   // (1.2.17w)
					s.disp = s.disp * std::exp(-dt / 0.12f);
					if (len(s.disp) < 1e-3f) s.disp = NiPoint3(0, 0, 0); else left = true;
					const NiPoint3 out = s.base + s.disp;
					selHold(w.mawFod.get(), w.mawFodOrig, s);
					if (!samePt(out, cur)) { q[0] = out.x; q[1] = out.y; q[2] = out.z; }
					s.wrote = out;
				}
			}
			if (!left)
				wrapRestoreSel(md, w.mawSel, w.mawFod.get(), &w.mawFodOrig);
		}
		if (rewrote)
			++w.rewrote;
		w.fullAt = now;   // z99c
		if (Config::get().debugLog && now - w.toldAt > 5.0 && w.passes > 0) {
			std::string rs;
			for (std::size_t b = 0; b < nn; ++b)
				rs += std::format("{}{:.2f}", b ? "/" : "", R[b] * 2.0f);
			logs::info("DeepFit: shaft wrap - {:08X}: {} passes, his face rewritten by FaceGen on {:.0f}% of them (its frame mark changed on {:.0f}%); per pass {:.1f} vertices pushed out (deepest {:.2f}), {:.1f} gripped; drag at most {:.2f}; shaft away {} times; tube {} across; cheeks out {:.1f} a pass (at most {:.2f}), the inside of his mouth pulled in {:.1f} a pass (at most {:.2f}), its gums onto its teeth {:.1f} a pass (at most {:.2f}; upper on average {:+.2f}/{:+.2f}/{:+.2f}, lower {:+.2f}/{:+.2f}/{:+.2f} right/forward/up)",
				ref->GetFormID(), w.passes, 100.0f * w.rewrote / w.passes, 100.0f * w.fcChanged / w.passes, static_cast<float>(w.pushed) / w.passes, w.deepest,
				static_cast<float>(w.gripped) / w.passes, w.mostDrag, w.away, rs, static_cast<float>(w.cheekN) / w.passes, w.cheekMost, static_cast<float>(w.mawPulled) / w.passes, w.mawMost, static_cast<float>(w.gumMoved) / w.passes, w.gumMost,
				w.gumNU ? w.gumSumU.x / w.gumNU : 0.0f, w.gumNU ? w.gumSumU.y / w.gumNU : 0.0f, w.gumNU ? w.gumSumU.z / w.gumNU : 0.0f,
				w.gumNL ? w.gumSumL.x / w.gumNL : 0.0f, w.gumNL ? w.gumSumL.y / w.gumNL : 0.0f, w.gumNL ? w.gumSumL.z / w.gumNL : 0.0f);
			logs::info("DeepFit: shaft wrap - {:08X}: his lips' line per pass: {:.1f} off the shaft's part at his lips, {:.1f} in the shaft, {:.1f} within grip reach, {:.1f} further ({:.1f} of them his upper lip; nearest {:.2f}); grip {:.2f}, reach {:.2f} (his lower lip's +1.5)",
				ref->GetFormID(), static_cast<float>(w.lineOff) / w.passes, static_cast<float>(w.lineIn) / w.passes, static_cast<float>(w.lineNear) / w.passes,
				static_cast<float>(w.lineFar) / w.passes, static_cast<float>(w.lineFarUp) / w.passes, w.lineFar ? w.lineFarMin : 0.0f, w.grip, w.gripDist);
			logs::info("DeepFit: shaft wrap - {:08X}: the inside of his mouth: {:.0f} points held a pass (its rim on his lips, its gums on their teeth, its deep part on its bones); its rim off its bones (wanted {:.2f}; since the scene's first pass his lips moved {:.2f}, its rim on its bones {:.2f}; upper rim wanted {:.2f}, lower {:.2f}) at most {:.2f}; kept behind his lips' front {:.1f} a pass (at most {:.2f})",
				ref->GetFormID(), static_cast<float>(w.mawPinN) / w.passes, w.mawRimRaw, w.dbgLipMost, w.dbgBoneMost, w.dbgUpMost, w.dbgLowMost, w.mawRimMost, static_cast<float>(w.mawFront) / w.passes, w.mawFrontMost);
			if (!w.beardG.empty())   // z99v
				logs::info("DeepFit: shaft wrap - {:08X}: his beard ({} vertices a pass): moved at most {:.2f} by the wrap, {:.2f} by his face's shapes, {:.2f} by his face's bones; found moved by something else after DeepFit wrote it {:.0f}% of the time (by up to {:.2f}); lifted over his face at most {:.2f} (z99z)",
					ref->GetFormID(), w.passes ? w.bdN / w.passes : 0, w.bdWrap, w.bdShape, w.bdBone, w.bdN ? 100.0f * static_cast<float>(w.bdOver) / static_cast<float>(w.bdN) : 0.0f, w.bdRewrote, w.bdGuard);
			w.bdWrap = w.bdShape = w.bdBone = w.bdRewrote = w.bdGuard = 0.0f; w.bdN = w.bdOver = 0;
			w.mawFront = 0;
			w.mawFrontMost = 0.0f;
			w.mawPinN = 0;
			w.mawRimMost = 0.0f;
			w.mawRimRaw = 0.0f;
			w.dbgLipMost = w.dbgBoneMost = w.dbgUpMost = w.dbgLowMost = 0.0f;
			w.lineOff = w.lineIn = w.lineNear = w.lineFar = w.lineFarUp = 0;
			w.lineFarMin = 1e9f;
			w.gumSumU = w.gumSumL = NiPoint3(0, 0, 0);
			w.gumNU = w.gumNL = 0;
			w.cheekN = w.mawPulled = w.gumMoved = 0;
			w.cheekMost = w.mawMost = w.gumMost = 0.0f;
			w.toldAt = now;
			w.passes = w.rewrote = w.pushed = w.gripped = w.fcChanged = w.away = 0;
			w.deepest = w.mostDrag = 0.0f;
		}
	}

	struct FaceHook
	{
		static void Update(BSFaceGenNiNode* a, NiUpdateData& a_data, std::uint32_t a_arg2)
		{
			g_orig(a, a_data, a_arg2);
			// z51: his head's turn (head aim) set again here, after his pose for this frame is final. Set only in the animation
			// update and the frame's task, some frames his pose was made after both (his head drawn unturned that frame) - his
			// head flicked between the two and SMP hair, following it, reset itself and jittered
			if (a)
				if (g_headTurnAny.load(std::memory_order_relaxed)) {
					TESObjectREFR* ref = nullptr;
					for (NiAVObject* o = a; o && !ref; o = o->parent)
						ref = o->GetUserData();
					if (auto* act = ref ? ref->As<Actor>() : nullptr)
						headTurnNow(act);
				}
			if (a && g_ownCount.load(std::memory_order_relaxed) > 0)   // 1.2.17
				ownBegin(a);
			if (a && g_wrapCount.load(std::memory_order_relaxed) > 0)
				wrapPass(a);
			if (a && g_ownCount.load(std::memory_order_relaxed) > 0)
				ownEnd(a);
		}
		static inline REL::Relocation<decltype(Update)> g_orig;
		static void Install()
		{
			REL::Relocation<std::uintptr_t> vt{ RE::VTABLE_BSFaceGenNiNode[0] };
			g_orig = vt.write_vfunc(0x2C, Update);
			logs::info("DeepFit: hooked faces' own update (the shaft wrap - z43)");
		}
	};

	class FrameDriver : public BSTEventSink<InputEvent*>
	{
	public:
		static FrameDriver* Get()
		{
			static FrameDriver d;
			return &d;
		}
		BSEventNotifyControl ProcessEvent(InputEvent* const* a_events, BSTEventSource<InputEvent*>*) override
		{
			// 0.3.0: the Mega mouth key (0.3.1: a combination - Shift / Ctrl / Alt held with it - and set in the menu by pressing it)
			if (a_events) {
				for (auto* e = *a_events; e; e = e->next) {
					auto* b = e->AsButtonEvent();
					if (!b || b->GetDevice() != INPUT_DEVICE::kKeyboard)
						continue;
					const int code = static_cast<int>(b->GetIDCode());
					const int mod = (code == 42 || code == 54) ? 1 : (code == 29 || code == 157) ? 2 : (code == 56 || code == 184) ? 4 : 0;
					if (mod) {
						if (b->IsPressed()) g_mods |= mod; else g_mods &= ~mod;
						continue;
					}
					if (!b->IsDown())
						continue;
					auto& cfg = Config::get();
					if (g_capture) {
						g_capture = false;
						if (code != 1) {   // Esc: leave it as it was
							cfg.megaKey = code;
							cfg.megaKeyMods = g_mods;
							cfg.save();
							logs::info("DeepFit: Mega mouth key set to {}", DeepFit::KeyText(code, g_mods));
						}
						continue;
					}
					if (cfg.megaKey <= 0 || code != cfg.megaKey || g_mods != cfg.megaKeyMods)
						continue;
					auto* ui = UI::GetSingleton();
					// (no typing check: CommonLibSSE-NG 3.7 has no ControlMap::GetRuntimeData; the console and paused menus cover it)
					if (ui && (ui->IsMenuOpen(Console::MENU_NAME) || ui->GameIsPaused()))
						continue;
					const bool on = !DeepFit::MegaMouthNow();
					DeepFit::SetMegaOverride(on ? 1 : 0);
					if (auto* vmn = BSScript::Internal::VirtualMachine::GetSingleton()) {   // 1.2.1: Debug.Notification (the newer CommonLib has no RE::DebugNotification)
						BSTSmartPointer<BSScript::IStackCallbackFunctor> none;
						vmn->DispatchStaticCall("Debug", "Notification", MakeFunctionArguments(BSFixedString(on ? "DeepFit: mega mouth on" : "DeepFit: mega mouth off")), none);
					}
					logs::info("DeepFit: mega mouth {} (key)", on ? "on" : "off");
				}
			}
			if (_queued.exchange(true))
				return BSEventNotifyControl::kContinue;
			snapPartners();   // 0.4.5: before the animation update (the task below runs after it)
			if (auto* t = SKSE::GetTaskInterface()) {
				t->AddTask([this]() {
					auto* ui = UI::GetSingleton();
					if (!(ui && (ui->GameIsPaused() || ui->IsMenuOpen(MainMenu::MENU_NAME)))) {
						std::lock_guard lk(g_snapLock);   // 1.2.16b: the snapshot is not rebuilt while it is read (see snapPartners)
						DeepFit::OnFrame(GetSecondsSinceLastFrame());
					}
					_queued = false;   // (1.2.16b: after the frame, not before - the next snapshot waits for it)
				});
			} else
				_queued = false;
			return BSEventNotifyControl::kContinue;
		}

	private:
		std::atomic<bool> _queued{ false };
	};
}

// ---------------------------------------------------------------------------------------------

void DeepFit::ResetHeadTurn()   // 1.2.16: the menu's "Put his head back"
{
	g_headResetUntil = g_clock + 3.0;
	++g_headResetGen;
	logs::info("DeepFit: head aim - reset from the menu: every turned head put back (no turning for 3 seconds)");
}

bool DeepFit::MegaMouthNow()
{
	const int o = g_megaOverride.load();
	return o < 0 ? Config::get().megaMouth : o == 1;
}

bool DeepFit::MouthNow()
{
	const int o = g_mouthOverride.load();
	return o < 0 ? Config::get().mouthMorphs : o == 1;
}

void DeepFit::SetMegaOverride(int a_value)
{
	g_megaOverride = a_value;
}

void DeepFit::Install()
{
	{   // 0.4.4: is Anatomica installed? (then it tells DeepFit the schlong's shape, and DeepFit's own detection stays off)
		std::error_code ec;
		g_anatomica = std::filesystem::exists("Data/SKSE/Plugins/AnatomicaMenu.dll", ec);
		logs::info("DeepFit: Anatomica {}", g_anatomica ? "found - it tells DeepFit the schlong's shape" : "not found - DeepFit finds the schlong's shape itself");
	}
	static bool events = false;
	if (!events) {
		if (auto* src = SKSE::GetModCallbackEventSource()) {
			src->AddEventSink(ModEvents::Get());
			events = true;
		}
	}
	static bool hooked = false;
	if (!hooked) {
		hooked = true;
		AnimHook::Install();
		FaceHook::Install();   // z43
	}
	static bool done = false;
	if (done)
		return;
	if (auto* input = BSInputDeviceManager::GetSingleton()) {
		input->AddEventSink(FrameDriver::Get());
		done = true;
		logs::info("DeepFit: frame driver registered (runs during OStim scenes too)");
	}
}

namespace
{
	std::atomic<bool> g_reloadHeads{ false };
	std::atomic<bool> g_hphScan{ false };       // 1.2.4
	std::atomic<bool> g_hphScanning{ false };
	std::atomic<bool> g_hphScanAdd{ false };     // 1.2.4: the menu's "Check now" adds the new copies too
	std::atomic<bool> g_refreshPlayer{ false };
	std::atomic<bool> g_beardHandOver{ false };   // 0.6.4

	// ------------------------------------------------------------------ 0.6.5: DeepFit's own Argonian maw (DeepFit.esp)
	// Its head parts (the inside of the mouth, its teeth and three tongues) take the place of his own mouth on the player,
	// and his face is built again. The inside and the tongue are drawn with the skin-tint shader: DeepFit sets their colour.
	std::atomic<bool> g_mawDirty{ true };   // the menu changed something - looked at again next frame
	NiAVObject*       g_mawRoot = nullptr;   // the player's 3D it was last looked at on
	double            g_mawTintAt = -1e9;
	std::mutex        g_mawLock;
	std::string       g_mawText = "Not looked at yet (load a game).";
	constexpr const char* kMawPlugin = "DeepFit.esp";
	constexpr int     kMawKinds = 5;   // 0.6.9l: + the Khajiit woman (kind 4); Argonian women wear the Argonian maw (kind 0 - their mouths are the same)
	BGSHeadPart*      g_mawParts[kMawKinds * 5]{};   // per maw (Argonian, human man, human woman, Khajiit man - 0.6.8, Khajiit woman - 0.6.9l): the maw, its teeth, the normal / long / forked tongue
	bool              g_mawSet[kMawKinds]{};
	const char* const kMawNames[kMawKinds] = { "Argonian", "human", "human (women's)", "Khajiit", "Khajiit (women's)" };
	const char* const kTongueNames[7] = { "normal", "long", "forked", "broad", "pointed", "thick", "serpent" };
	// 0.6.7: the textures (DeepFit.esp's texture sets) - 0.6.8: 6 for the inside of the mouth, 5 for the tongue (its own choice)
	BGSTextureSet*    g_mawTex[8]{};      // 0.6.8: + dragon (0.6.9: + human)
	BGSTextureSet*    g_tongueTex[8]{};   // 0.6.8: + ridged, two-tone, dragon
	bool              g_mawTexSet = false;
	const char* const kStyleNames[8] = { "natural", "ribbed", "soft", "pebbled", "veined", "reptile", "dragon", "human" };
	BGSHeadPart*      g_tongueAlt[kMawKinds * 4]{};   // 0.6.8: per maw, its broad and pointed tongue (0.6.8: and thick, serpent)
	BGSHeadPart*      g_tongueTip[kMawKinds * 7]{};   // 0.6.8: per maw and tongue, the tip colour (a see-through layer over its tip)
	BGSHeadPart*      g_mawTeethAlt[kMawKinds * 12]{};   // 0.6.8: per maw, its other teeth (0.6.9e: + extra fangs, brutal; 0.6.9f: + shark, serpent, tusks, werewolf, filed; 1.2.16: + human, hybrid, tegu - 12 a maw)
	const char* const kTeethNames[13] = { "", " (thick teeth)", " (fangs)", " (extra fangs)", " (brutal fangs)", " (shark teeth)", " (serpent fangs)", " (tusks)", " (werewolf teeth)", " (filed teeth)", " (human teeth)", " (hybrid teeth)", " (tegu teeth)" };
	constexpr int     kTeethKinds = 13;
	BGSHeadPart*      g_mawGum[kMawKinds]{};         // 0.6.9f: each maw's gum (its own part - in the mouth's colour)
	constexpr int     kLooks = 17;
	BGSTextureSet*    g_teethTex[3 * kLooks]{};   // 0.6.9f: the teeth's looks per teeth texture (human, cat, Argonian) - 0.6.9g: 17 of them
	const char* const kTeethLooks[kLooks] = { "clean", "dirty", "worn", "gold", "gappy", "ivory", "bone", "pearl", "nicotine", "rotten", "bloodstained", "obsidian", "silver", "jewelled", "tribal", "glowing", "venom" };
	BGSHeadPart* mawGum(int kind)
	{
		auto*& p = g_mawGum[kind];
		if (!p && kind < 4)   // (0.6.9l: the Khajiit woman's gum is in her maw only)
			if (auto* dh = TESDataHandler::GetSingleton())
				p = dh->LookupForm<BGSHeadPart>(0x8A9 + kind, kMawPlugin);
		return p;
	}
	BGSTextureSet* teethTex(int kind, int look, int teethV = 0)   // nullptr: an older DeepFit.esp
	{
		// (1.2.16: an Argonian's human and hybrid teeth (10, 11) are a man's teeth laid along his snout - the human texture)
		const int race = (kind == 0 && (teethV == 10 || teethV == 11)) ? 0 : kind == 0 ? 2 : (kind == 3 || kind == 4) ? 1 : 0;
		const int lk = std::clamp(look, 0, kLooks - 1), i = race * kLooks + lk;
		if (!g_teethTex[i])
			if (auto* dh = TESDataHandler::GetSingleton())
				g_teethTex[i] = dh->LookupForm<BGSTextureSet>(lk < 5 ? 0x8C4 + race * 5 + lk : 0x8D3 + race * 12 + lk - 5, kMawPlugin);
		return g_teethTex[i] ? g_teethTex[i] : lk ? teethTex(kind, 0, teethV) : nullptr;   // (an older DeepFit.esp: clean)
	}
	BGSTextureSet* mawTexOr(int style)   // 0.6.9: the chosen texture set (the natural one if this DeepFit.esp lacks it)
	{
		const int i = std::clamp(style, 0, 7);
		return g_mawTex[i] ? g_mawTex[i] : g_mawTex[0];
	}
	// 0.6.9: a vampire's teeth - the menu's "Vampires' teeth", over everything else (-1: as everyone else)
	bool isVampireRace(const TESRace* r)
	{
		if (!r)
			return false;
		if (r->HasKeywordString("Vampire"))
			return true;
		const char* e = r->GetFormEditorID();
		return e && std::strstr(e, "Vampire") != nullptr;
	}
	// 0.6.9f: vampires get one of the teeth ticked for them (none ticked: as everyone else); the one chosen when it is ticked,
	// otherwise one of the ticked (r01: an NPC's own pick; the player gets the first)
	int teethFor(const TESRace* r, int v, float r01 = 0.0f)
	{
		v = std::clamp(v, 0, kTeethKinds - 1);
		const int mask = Config::get().vampTeeth & ((1 << kTeethKinds) - 1);
		if (!mask || !isVampireRace(r) || ((mask >> v) & 1))
			return v;
		int on[kTeethKinds], c = 0;
		for (int i = 0; i < kTeethKinds; ++i)
			if ((mask >> i) & 1)
				on[c++] = i;
		return on[std::min(static_cast<int>(r01 * c), c - 1)];
	}
	BGSHeadPart* mawTeeth(int kind, int v)   // 0 as made (the maw's own), 1 thick, 2 fangs, 3 extra fangs, 4 brutal (0.6.9e)
	{
		// 1.2.16: human (10) and hybrid (11) teeth - the Argonian and Khajiit maws' own (a human maw's are human as made);
		// tegu (12) - the Argonian maw's alone (a lizard's)
		if (v <= 0 || v >= kTeethKinds || (v >= 10 && kind != 0 && kind != 3 && kind != 4) || (v == 12 && kind != 0))
			return g_mawParts[kind * 5 + 1];
		auto*& p = g_mawTeethAlt[kind * 12 + v - 1];
		if (!p)
			if (auto* dh = TESDataHandler::GetSingleton())
				p = dh->LookupForm<BGSHeadPart>(v == 12 ? 0x91F : v >= 10 ? (kind == 0 ? 0x919 : kind == 3 ? 0x91A : 0x91B) + (v - 10) * 3 : kind == 4 ? 0x910 + v - 1 : v < 3 ? 0x830 + kind * 2 + v - 1 : v < 5 ? 0x8A1 + kind * 2 + v - 3 : 0x8B0 + kind * 5 + v - 5, kMawPlugin);   // (0.6.9l: the Khajiit woman's block)
		return p ? p : g_mawParts[kind * 5 + 1];
	}
	bool mawTexFound()
	{
		if (!g_mawTexSet)
			if (auto* dh = TESDataHandler::GetSingleton()) {
				bool all = true;
				for (int i = 0; i < 8; ++i)   // (0.6.9: the 8th - human - only in a 0.6.9 DeepFit.esp; the first 7 are enough)
					if ((g_mawTex[i] = dh->LookupForm<BGSTextureSet>(0x840 + i, kMawPlugin)) == nullptr && i < 7)
						all = false;
				for (int i = 0; i < 8; ++i)
					all &= (g_tongueTex[i] = dh->LookupForm<BGSTextureSet>(0x850 + i, kMawPlugin)) != nullptr;
				g_mawTexSet = all;
			}
		return g_mawTexSet;
	}
	BGSHeadPart* mawTongue(int kind, int t)   // 0 normal, 1 long, 2 forked (the maw's own three), 3 broad, 4 pointed, 5 thick, 6 serpent
	{
		if (t < 3)
			return g_mawParts[kind * 5 + 2 + t];
		auto*& p = g_tongueAlt[kind * 4 + t - 3];
		if (!p)
			if (auto* dh = TESDataHandler::GetSingleton())
				p = dh->LookupForm<BGSHeadPart>(kind == 4 ? 0x902 + t : kind == 3 ? 0x88C + t - 3 : t < 5 ? 0x860 + kind * 2 + t - 3 : 0x866 + kind * 2 + t - 5, kMawPlugin);   // (0.6.8: the Khajiit's four together)
		return p ? p : g_mawParts[kind * 5 + 2];
	}
	BGSHeadPart* mawTip(int kind, int t)   // 0.6.8: the tip colour layer for that tongue (nullptr: an older DeepFit.esp)
	{
		auto*& p = g_tongueTip[kind * 7 + t];
		if (!p)
			if (auto* dh = TESDataHandler::GetSingleton())
				p = dh->LookupForm<BGSHeadPart>(kind == 4 ? 0x909 + t : kind == 3 ? 0x885 + t : 0x870 + kind * 7 + t, kMawPlugin);
		return p;
	}
	bool isTip(const BGSHeadPart* hp)
	{
		for (auto* p : g_tongueTip)
			if (hp && p == hp)
				return true;
		return false;
	}

	void mawSay(std::string t)
	{
		std::lock_guard lk(g_mawLock);
		if (t != g_mawText && Config::get().debugLog)
			logs::info("DeepFit: maw - {}", t);
		g_mawText = std::move(t);
	}
	// 0.6.8b: the game leaves a head part off a face unless its list of races has the face's race (DeepFit.esp's DF_MawRaces -
	// the human and Khajiit maws had none and were never drawn). Races not in it (custom races) are added here, for this session.
	BGSListForm* g_mawRaces = nullptr;
	void allowMawRace(TESRace* race)
	{
		if (!race)
			return;
		if (!g_mawRaces)
			if (auto* dh = TESDataHandler::GetSingleton())
				g_mawRaces = dh->LookupForm<BGSListForm>(0x8A0, kMawPlugin);
		if (!g_mawRaces)
			return;
		for (auto* f : g_mawRaces->forms)
			if (f == race)
				return;
		g_mawRaces->forms.push_back(race);
		logs::info("DeepFit: maw - race {} ({:08X}) added to DeepFit's maw races", race->GetFormEditorID() ? race->GetFormEditorID() : "?", race->GetFormID());
	}
	bool mawFound(int kind)   // 0 Argonian, 1 human man, 2 human woman, 3 Khajiit man (0.6.8)
	{
		if (!g_mawSet[kind])
			if (auto* dh = TESDataHandler::GetSingleton()) {
				bool all = true;
				for (int i = 0; i < 5; ++i)
					all &= (g_mawParts[kind * 5 + i] = dh->LookupForm<BGSHeadPart>(kind == 4 ? 0x900 + i : 0x800 + kind * 5 + i, kMawPlugin)) != nullptr;   // (0.6.9l: maw, teeth, normal / long / forked tongue at 0x900)
				g_mawSet[kind] = all;
			}
		return g_mawSet[kind];
	}
	// 0.6.9l: the maws for men (human, Khajiit), for women (human, Khajiit) and for both (Argonian)
	// 1.2.4: the maw goes by his face (each kind is one face mesh - a man's or a woman's), not by his record: a woman's face
	// on a record set to male (a futa or sex-swap mod) took no maw at all
	bool mawSexOk(int, bool) { return true; }
	// which maw fits his head: his face's mesh (High Poly Head's Argonian man, or its human man - also the elves)
	int mawKind(TESNPC* base)
	{
		auto* hp = base ? base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace) : nullptr;
		if (!hp || !hp->GetModel())
			return -1;
		std::string m = hp->GetModel();
		for (auto& ch : m)
			ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (m.find("high poly head") == std::string::npos) {   // built round High Poly Head's mouths only (the game's own heads: later)
			// 1.2.4: ... and another mod's copy of one (CoDB's and the like - the same vertices, so the same mouth): its head
			// profile's rig .tri says which High Poly Head it copies
			std::string race;
			if (auto* rc = base->GetRace(); rc && rc->GetFormEditorID())
				race = rc->GetFormEditorID();
			const bool fem = base->GetSex() == SEX::kFemale || (hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale));
			const int  pi = Heads::Find(race, hp->GetModel(), fem);
			if (pi < 0 || pi >= static_cast<int>(Heads::All().size()) || Heads::All()[pi].rigTri.empty())
				return -1;
			std::string t = Heads::All()[pi].rigTri;
			for (auto& ch : t)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			if (t.find("hphrig") == std::string::npos)   // 1.2.5: a copy of the game's own heads - no maw for those yet
				return -1;
			const bool female = t.find("_female") != std::string::npos;
			if (t.find("argonian") != std::string::npos)
				return 0;
			if (t.find("khajiit") != std::string::npos)
				return female ? 4 : 3;
			if (t.find("human") != std::string::npos)
				return female ? 2 : 1;
			return -1;
		}
		if (m.find("maleheadargonian") != std::string::npos && m.find("female") == std::string::npos)
			return 0;
		if (m.size() >= 12 && m.compare(m.size() - 12, 12, "malehead.nif") == 0 && m.find("female") == std::string::npos)
			return 1;
		if (m.size() >= 14 && m.compare(m.size() - 14, 14, "femalehead.nif") == 0)   // 0.6.6: High Poly Head's woman (DeepFit's)
			return 2;
		if (m.find("maleheadkhajiit") != std::string::npos && m.find("female") == std::string::npos)   // 0.6.8: its Khajiit man
			return 3;
		if (m.find("femaleheadargonian") != std::string::npos)   // 0.6.9l: its Argonian woman - her mouth is the man's (the Argonian maw)
			return 0;
		if (m.find("femaleheadkhajiit") != std::string::npos)   // 0.6.9l: its Khajiit woman - her own maw
			return 4;
		return -1;
	}
	bool isMawPart(const BGSHeadPart* hp)
	{
		for (auto* p : g_mawParts)
			if (hp && p == hp)
				return true;
		for (auto* p : g_mawTeethAlt)
			if (hp && p == hp)
				return true;
		for (auto* p : g_mawGum)
			if (hp && p == hp)
				return true;
		for (auto* p : g_tongueAlt)
			if (hp && p == hp)
				return true;
		return isTip(hp);
	}
	bool isMouthPart(const BGSHeadPart* hp)   // his own mouth (and its teeth): a "misc" part with mouth or teeth in its mesh
	{
		if (!hp || isMawPart(hp) || hp->type.get() != BGSHeadPart::HeadPartType::kMisc || !hp->GetModel())
			return false;
		std::string m = hp->GetModel();
		for (auto& ch : m)
			ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		return m.find("mouth") != std::string::npos || m.find("teeth") != std::string::npos;
	}
	std::string partKey(const BGSHeadPart* hp)
	{
		auto* f = hp ? hp->GetFile(0) : nullptr;
		return f ? std::format("{}|{:X}", f->GetFilename(), hp->GetLocalFormID()) : std::string();
	}
	BGSHeadPart* partFromKey(const std::string& k)
	{
		auto bar = k.find('|');
		auto* dh = TESDataHandler::GetSingleton();
		if (bar == std::string::npos || !dh)
			return nullptr;
		try {
			return dh->LookupForm<BGSHeadPart>(static_cast<FormID>(std::stoul(k.substr(bar + 1), nullptr, 16)), k.substr(0, bar));
		} catch (...) {
			return nullptr;
		}
	}
	// 0.6.9f: DeepFit's maw parts' meshes loaded before his face is built with them (and kept loaded): a part whose mesh was
	// not loaded yet was left off his face - every newer teeth shape and the gum were missing
	std::unordered_map<std::string, NiPointer<NiNode>> g_mawPreload;
	void preloadParts(const std::vector<BGSHeadPart*>& parts)
	{
		BSModelDB::DBTraits::ArgsType args{};
		for (auto* hp : parts) {
			if (!hp || !isMawPart(hp) || !hp->GetModel() || !*hp->GetModel())
				continue;
			std::string path = std::string("meshes\\") + hp->GetModel();
			if (g_mawPreload.contains(path))
				continue;
			NiPointer<NiNode> out;
			const auto e = BSModelDB::Demand(path.c_str(), out, args);
			if (e == BSResource::ErrorCode::kNone && out)
				g_mawPreload.emplace(path, out);
			else if (Config::get().debugLog) {
				logs::info("DeepFit: maw - {} did not load (error {})", path, static_cast<int>(e));
				// 0.6.9g: what the game's Data folder (as MO2 shows it to the game) holds there
				static std::unordered_set<std::string> told;
				if (told.insert(path).second) {
					std::error_code ec;
					const std::filesystem::path full = std::filesystem::path("Data") / path;
					const bool seen = std::filesystem::exists(full, ec);
					const std::uintmax_t size = seen ? std::filesystem::file_size(full, ec) : 0;
					std::string nearList;
					int n = 0;
					std::error_code ec2;
					for (std::filesystem::directory_iterator it(full.parent_path(), ec2), end; !ec2 && it != end; it.increment(ec2)) {
						const auto nm = it->path().filename().string();
						if (nm.find("teeth") != std::string::npos && nm.ends_with(".nif") && n++ < 40)
							nearList += nm + " ";
					}
					logs::info("DeepFit: maw -   the file is {}seen in Data ({} bytes){}; teeth meshes the game sees there: {}", seen ? "" : "NOT ", size,
						ec2 ? std::string(" - folder error: ") + ec2.message() : std::string(), nearList.empty() ? "none" : nearList);
					{   // the game's own file reader (loose or packed), as the mesh loader uses it
						const auto bytes = readGameFile(hp->GetModel());
						logs::info("DeepFit: maw -   the game's file reader gives {} bytes{}", bytes.size(), bytes.size() >= 20 ? std::string(" - starts \"") + std::string(bytes.data(), 20) + "\"" : std::string());
					}
					for (const char* other : { "meshes\\actors\\character\\character assets\\DeepFit\\humanmawtongueserpenttip.nif", "meshes\\actors\\character\\character assets\\DeepFit\\khajiitmawtonguebroadtip.nif", "meshes\\DeepFit\\TestShaft.nif" }) {   // meshes no face has used yet: can the loader load anything new now?
						NiPointer<NiNode> o3;
						const auto e3 = BSModelDB::Demand(other, o3, args);
						logs::info("DeepFit: maw -   another mesh, {}: error {}{}", other, static_cast<int>(e3), o3 ? " (loaded)" : "");
					}
					// the same mesh asked for as the head part names it (no "meshes\\" in front), and in lower case
					std::string low = path;
					std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
					for (const std::string& alt : { std::string(hp->GetModel()), low }) {
						NiPointer<NiNode> o2;
						const auto e2 = BSModelDB::Demand(alt.c_str(), o2, args);
						logs::info("DeepFit: maw -   asked for as {}: error {}{}", alt, static_cast<int>(e2), o2 ? " (loaded)" : "");
					}
				}
			}
		}
	}
	// on or off, and which tongue, as the settings say (only a man of an Argonian race for now); true = his face changed
	bool applyMaw(PlayerCharacter* pc)
	{
		auto& cfg = Config::get();
		auto* base = pc ? pc->GetActorBase() : nullptr;
		if (!base)
			return false;
		for (int k = 0; k < kMawKinds; ++k)   // 0.6.8: every maw's other teeth and tongues known (so a part on him from a save is recognised)
			if (mawFound(k))
			{
				for (int v = 1; v < kTeethKinds; ++v)
					mawTeeth(k, v);
				mawGum(k);
				for (int t = 0; t < 7; ++t) {
					mawTongue(k, t);
					mawTip(k, t);
				}
			}
		const int  kind = mawKind(base);
		const bool found = kind >= 0 && mawFound(kind);
		const bool male = base->GetSex() == SEX::kMale;
		std::vector<BGSHeadPart*> cur;
		for (std::int8_t i = 0; base->headParts && i < base->numHeadParts; ++i)
			if (base->headParts[i])
				cur.push_back(base->headParts[i]);
		bool have = false;
		for (auto* hp : cur)
			have |= isMawPart(hp);
		const bool sexOk = mawSexOk(kind, male);
		const bool want = cfg.mawOn && found && sexOk;
		std::vector<BGSHeadPart*> next;
		if (want) {
			std::string restore;
			for (auto* hp : cur) {
				if (isMouthPart(hp)) {
					restore += (restore.empty() ? "" : ",") + partKey(hp);
					if (cfg.mawSceneOnly)
						next.push_back(hp);   // 0.6.9j: kept - shown outside scenes, DeepFit's maw in them
					continue;
				}
				if (!isMawPart(hp))
					next.push_back(hp);
			}
			if (!have && !restore.empty() && restore != cfg.mawRestore) {   // the mouth he had, given back when it is switched off
				cfg.mawRestore = restore;
				cfg.save();
			}
			// 0.6.9j: only in scenes - his own mouth back on (from the "always" setting it had been taken off) for outside them
			if (cfg.mawSceneOnly && std::none_of(next.begin(), next.end(), [](BGSHeadPart* hp) { return isMouthPart(hp); })) {
				std::size_t start = 0;
				const std::string& keys = cfg.mawRestore;
				while (start <= keys.size() && !keys.empty()) {
					auto end = keys.find(',', start);
					if (auto* hp = partFromKey(keys.substr(start, end == std::string::npos ? std::string::npos : end - start)); hp && isMouthPart(hp))
						next.push_back(hp);
					if (end == std::string::npos)
						break;
					start = end + 1;
				}
				if (std::none_of(next.begin(), next.end(), [](BGSHeadPart* hp) { return isMouthPart(hp); }))
					if (auto* rc = pc->GetRace(); rc && rc->faceRelatedData[base->GetSex() == SEX::kFemale ? 1 : 0])
						if (auto* list = rc->faceRelatedData[base->GetSex() == SEX::kFemale ? 1 : 0]->headParts)
							for (auto* hp : *list)
								if (isMouthPart(hp))
									next.push_back(hp);
			}
			allowMawRace(pc->GetRace());
			allowMawRace(base->GetRace());
			next.push_back(g_mawParts[kind * 5]);
			const int teethV = teethFor(pc->GetRace(), cfg.mawTeeth);   // 0.6.9: a vampire's own choice
			next.push_back(mawTeeth(kind, teethV));
			// (0.6.9h: the gum is part of the maw's own mesh now - as a part of its own the game left it off his face)
			const int tg = std::clamp(cfg.mawTongue, 0, 6);
			next.push_back(mawTongue(kind, tg));
			BGSHeadPart* tip = cfg.tipOn ? mawTip(kind, tg) : nullptr;   // 0.6.8: the tip colour
			if (tip)
				next.push_back(tip);
			mawSay(std::format("On: DeepFit's {} maw with the {} tongue{}{}.", kMawNames[kind], kTongueNames[tg], kTeethNames[teethV], tip ? ", a coloured tip" : cfg.tipOn ? " (no tip colour: an older DeepFit.esp)" : ""));
		} else {
			if (kind < 0 || !sexOk)
				mawSay("Not on this character: DeepFit's maws are for High Poly Head's Argonian, Khajiit and human men and women.");
			else if (!found)
				mawSay("DeepFit.esp is not in your load order (or is an old one) - switch it on to use DeepFit's maw.");
			else
				mawSay("Off: your own mouth.");
			if (!have)
				return false;
			for (auto* hp : cur)
				if (!isMawPart(hp))
					next.push_back(hp);
			std::vector<BGSHeadPart*> back;   // his old mouth (or his race's)
			std::size_t start = 0;
			const std::string& keys = cfg.mawRestore;
			while (start <= keys.size() && !keys.empty()) {
				auto end = keys.find(',', start);
				if (auto* hp = partFromKey(keys.substr(start, end == std::string::npos ? std::string::npos : end - start))) {
					std::string m = hp->GetModel() ? hp->GetModel() : "";
					for (auto& ch : m)
						ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					const bool argMouth = m.find("argonian") != std::string::npos || m.find("degenmaw") != std::string::npos;
					if (kind < 0 || argMouth == (kind == 0))
						back.push_back(hp);
				}
				if (end == std::string::npos)
					break;
				start = end + 1;
			}
			if (back.empty())
				if (auto* rc = pc->GetRace(); rc && rc->faceRelatedData[base->GetSex() == SEX::kFemale ? 1 : 0])
					if (auto* list = rc->faceRelatedData[base->GetSex() == SEX::kFemale ? 1 : 0]->headParts)
						for (auto* hp : *list)
							if (isMouthPart(hp))
								back.push_back(hp);
			next.insert(next.end(), back.begin(), back.end());
		}
		// 0.6.7: its textures as the Mouth colour page says (the head parts' texture sets - the face is built with them)
		bool texChanged = false;
		if (want && mawTexFound()) {
			auto set = [&](BGSHeadPart* hp, BGSTextureSet* ts) {
				if (hp && ts && hp->textureSet != ts) {
					hp->textureSet = ts;
					texChanged = have;   // (not on him yet: the new parts are built with it anyway)
				}
			};
			set(g_mawParts[kind * 5], mawTexOr(cfg.mawStyle));
			for (int v = 0; v < kTeethKinds; ++v)   // 0.6.9f: the teeth's look
				set(mawTeeth(kind, v), teethTex(kind, cfg.teethLook, v));
			for (int t = 0; t < 7; ++t) {   // (the tip layer wears the tongue's texture)
				set(mawTongue(kind, t), g_tongueTex[std::clamp(cfg.mawTongueTex, 0, 7)]);
				set(mawTip(kind, t), g_tongueTex[std::clamp(cfg.mawTongueTex, 0, 7)]);
			}
		}
		if (next == cur) {
			if (texChanged)
				logs::info("DeepFit: maw texture \"{}\" - his face is built again", kStyleNames[std::clamp(cfg.mawStyle, 0, 7)]);
			return texChanged;
		}
		preloadParts(next);   // 0.6.9f
		auto* arr = RE::calloc<BGSHeadPart*>(next.size());
		std::copy(next.begin(), next.end(), arr);
		auto* old = base->headParts;
		base->headParts = arr;
		base->numHeadParts = static_cast<std::int8_t>(next.size());
		if (old)
			RE::free(old);
		logs::info("DeepFit: maw {} on the player ({} head parts) - his face is built again", want ? "put" : "taken off", next.size());
		return true;
	}
	// hue turned round the colour wheel by deg, given at least some colour, at this brightness
	NiColor turnHue(float r, float g, float b, float deg, float val)
	{
		const float mx = std::max({ r, g, b }), mn = std::min({ r, g, b }), d = mx - mn;
		float       h = 0.0f;
		if (d > 1e-5f)
			h = mx == r ? std::fmod((g - b) / d, 6.0f) : mx == g ? (b - r) / d + 2.0f : (r - g) / d + 4.0f;
		h = std::fmod(h * 60.0f + deg + 720.0f, 360.0f);
		const float s = std::clamp(mx > 1e-5f ? d / mx : 0.0f, 0.45f, 0.85f);
		const float c = val * s, x = c * (1.0f - std::fabs(std::fmod(h / 60.0f, 2.0f) - 1.0f)), m = val - c;
		float       rr = 0, gg = 0, bb = 0;
		if (h < 60) rr = c, gg = x;
		else if (h < 120) rr = x, gg = c;
		else if (h < 180) gg = c, bb = x;
		else if (h < 240) gg = x, bb = c;
		else if (h < 300) rr = x, bb = c;
		else rr = c, bb = x;
		return NiColor(rr + m, gg + m, bb + m);
	}
	NiColor mawColour(TESNPC* base, int part)   // 0 the inside of the mouth, 1 the tongue, 2 its tip (0.6.8)
	{
		const auto& cfg = Config::get();
		if (cfg.mawSkinSmart && g_anatomica && base) {   // from his skin (Anatomica installed)
			const auto& sk = base->bodyTintColor;
			if (sk.red + sk.green + sk.blue > 0)
				return turnHue(sk.red / 255.0f, sk.green / 255.0f, sk.blue / 255.0f, part == 2 ? cfg.tipHueShift : part == 1 ? cfg.tongueHueShift : cfg.mawHueShift,
					part == 2 ? 0.5f : part == 1 ? 0.75f : 0.55f);
		}
		const float* c = part == 2 ? cfg.tipColour : part == 1 ? cfg.tongueColour : cfg.mawColour;
		return NiColor(c[0], c[1], c[2]);
	}
	// the maw's colours and shine on this 3D (0.6.8: anyone's - the player's from the settings, an NPC's its own)
	// 0.6.8: another texture set on this one geometry only (an NPC's own maw textures - the head parts' sets are shared by all)
	void swapTextures(BSGeometry* g, BSLightingShaderProperty* lsp, BSTextureSet* ts)
	{
		auto* mat = static_cast<BSLightingShaderMaterialBase*>(lsp->material);
		auto* nm = mat ? static_cast<BSLightingShaderMaterialBase*>(mat->Create()) : nullptr;
		if (!nm)
			return;
		nm->CopyMembers(mat);
		nm->ClearTextures();
		nm->OnLoadTextureSet(0, ts);
		if (nm->textureSet.get() != ts)
			nm->textureSet = NiPointer<BSTextureSet>(ts);
		lsp->SetMaterial(nm, true);
		lsp->SetupGeometry(g);
		lsp->FinishSetupGeometry(g);
		nm->~BSLightingShaderMaterialBase();
		RE::free(nm);
	}
	void tintMawOn(NiAVObject* root, const std::function<NiColor(int)>& colour, float tipA, BSTextureSet* mawTs = nullptr, BSTextureSet* tongueTs = nullptr, BSTextureSet* teethTs = nullptr,
		float bright = 1.0f, float wet = -1.0f)   // 0.6.9k: an NPC's own brightness (times the menu's) and wetness
	{
		if (!root || !(g_mawSet[0] || g_mawSet[1] || g_mawSet[2] || g_mawSet[3] || g_mawSet[4]))
			return;
		traverse(faceRoot(root), [&](NiAVObject* o) {
			auto* g = o ? o->AsGeometry() : nullptr;
			if (!g || !o->name.c_str())
				return;
			bool tongue = false, mine = false, teeth = false, tip = false, gum = false;
			for (auto* t : g_mawGum)   // 0.6.9f: the gum - coloured as the inside of the mouth, its own texture kept
				if (t && t->formEditorID.c_str() && std::strcmp(o->name.c_str(), t->formEditorID.c_str()) == 0) {
					mine = true;
					gum = true;
				}
			for (auto* t : g_tongueTip)
				if (t && t->formEditorID.c_str() && std::strcmp(o->name.c_str(), t->formEditorID.c_str()) == 0) {
					mine = true;
					tip = true;
				}
			for (auto* t : g_mawTeethAlt)
				if (t && t->formEditorID.c_str() && std::strcmp(o->name.c_str(), t->formEditorID.c_str()) == 0) {
					mine = true;
					teeth = true;
				}
			for (auto* t : g_tongueAlt)
				if (t && t->formEditorID.c_str() && std::strcmp(o->name.c_str(), t->formEditorID.c_str()) == 0) {
					mine = true;
					tongue = true;
				}
			for (int i = 0; i < kMawKinds * 5; ++i)   // (0.6.9m: all five maws - the Khajiit woman's was never coloured: white)
				if (g_mawParts[i] && g_mawParts[i]->formEditorID.c_str() && std::strcmp(o->name.c_str(), g_mawParts[i]->formEditorID.c_str()) == 0) {
					mine = true;
					tongue = i % 5 >= 2;
					teeth = i % 5 == 1;
				}
			if (!mine)
				return;
			auto* lsp = netimmerse_cast<BSLightingShaderProperty*>(effectProperty(g));
			if (!lsp || !lsp->material)
				return;
			if (BSTextureSet* want = gum ? nullptr : teeth ? teethTs : (tongue || tip) ? tongueTs : mawTs;
				want && static_cast<BSLightingShaderMaterialBase*>(lsp->material)->textureSet.get() != want) {
				swapTextures(g, lsp, want);
				if (!lsp->material)
					return;
			}
			if (!teeth && lsp->material->GetFeature() == BSShaderMaterial::Feature::kFaceGenRGBTint)
			{
				const NiColor c = colour(tip ? 2 : tongue ? 1 : 0);
				const float   k = std::clamp(Config::get().mawBright * bright, 0.1f, 3.0f);   // 0.6.9j: brighter / darker
				static_cast<BSLightingShaderMaterialFacegenTint*>(lsp->material)->tintColor = NiColor(std::min(c.red * k, 1.0f), std::min(c.green * k, 1.0f), std::min(c.blue * k, 1.0f));
			}
			// 0.6.7: how wet it looks - its shine (the teeth a little less)
			// 0.6.9: wetness 0 is no shine at all on the mouth and tongue (a little was always left - a glare with it off);
			// the teeth keep a faint enamel sheen
			const float w   = std::clamp(wet >= 0.0f ? wet : Config::get().mawWet, 0.0f, 1.0f);
			auto*       mat = static_cast<BSLightingShaderMaterialBase*>(lsp->material);
			mat->specularPower = teeth ? 30.0f + 60.0f * w * w : 20.0f + 100.0f * w * w;   // 0.6.8b: a tighter, softer shine (wetness 1 glowed white)
			mat->specularColorScale = teeth ? 0.04f + 0.3f * w : 0.9f * w;
			mat->specularColor = NiColor(1.0f, 1.0f, 1.0f);
			if (tip)   // 0.6.8: how strong the tip colour is (its layer's see-through-ness)
				mat->materialAlpha = std::clamp(tipA, 0.0f, 1.0f);
		});
	}
	void tintMaw(PlayerCharacter* pc)
	{
		auto* base = pc ? pc->GetActorBase() : nullptr;
		tintMawOn(pc ? pc->Get3D(false) : nullptr, [&](int part) { return mawColour(base, part); }, Config::get().tipStrength);
	}

	// ------------------------------------------------------------------ 0.6.8: DeepFit's maws on NPCs, each its own
	// Only NPCs whose face the game builds in game (no pre-made FaceGen face - those ignore head parts). Each face gets its
	// tongue, teeth, tip and colours from its own plugin and ID, so it is the same every time (nothing kept in the save).
	// The colours come from its skin, as "Match my skin" does, each turned a little differently.
	struct NpcMaw
	{
		int     tongue = 0, teeth = 0, mawTex = 0, tongueTex = 0, look = 0;
		bool    tip = false;
		float   tipA = 0.8f;
		NiColor col[3];
		float   bright = 1.0f;    // 0.6.9k: times the menu's Brightness
		float   wet = -1.0f;      // 0.6.9k: its own wetness (below 0: the menu's)
	};
	std::unordered_map<TESNPC*, std::vector<BGSHeadPart*>> g_npcOrig;      // the head parts it had before
	std::unordered_map<TESNPC*, bool>                      g_npcFaceGen;   // has a pre-made FaceGen face (looked at once)
	std::unordered_map<FormID, NiAVObject*>                g_npcBuilt;     // NPCs (refs) whose 3D was built again with it
	double                                                 g_npcAt = -1e9;
	bool                                                   g_npcWasOn = false;
	std::uint64_t mix64(std::uint64_t x)
	{
		x += 0x9E3779B97F4A7C15ull;
		x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
		x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
		return x ^ (x >> 31);
	}
	std::uint64_t faceSeed(TESNPC* face)   // its plugin and its ID there (not its load order)
	{
		auto*         f = face->GetFile(0);
		std::uint64_t h = 1469598103934665603ull;
		for (const char* c = f ? f->GetFilename().data() : ""; c && *c; ++c)
			h = (h ^ static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(*c)))) * 1099511628211ull;
		return mix64(h ^ (static_cast<std::uint64_t>(f ? face->GetLocalFormID() : face->GetFormID()) << 1));
	}
	bool hasFaceGen(TESNPC* face)
	{
		auto it = g_npcFaceGen.find(face);
		if (it != g_npcFaceGen.end())
			return it->second;
		bool  has = true;   // (not sure: leave it alone)
		auto* f = face->GetFile(0);
		if (f) {
			const auto path = std::format("Meshes\\Actors\\Character\\FaceGenData\\FaceGeom\\{}\\{:08X}.nif", f->GetFilename(), face->GetLocalFormID());
			RE::BSResourceNiBinaryStream stream(path);
			has = stream.good();
		}
		g_npcFaceGen[face] = has;
		return has;
	}
	NpcMaw randomMaw(TESNPC* face, int kind, std::uint64_t s)   // one picked for it (from the menu's ticks)
	{
		const auto& cfg = Config::get();
		auto rnd = [&]() { s = mix64(s); return static_cast<float>((s >> 11) * (1.0 / 9007199254740992.0)); };
		auto pick = [&](int mask, int n, int fallback) {   // one of the options ticked for this head
			int on[32], c = 0;
			for (int i = 0; i < n; ++i)
				if (mask & (1 << i))
					on[c++] = i;
			const float r = rnd();
			return c ? on[std::min(static_cast<int>(r * c), c - 1)] : fallback;
		};
		NpcMaw m;
		m.tongue = pick(cfg.npcTongues[kind], 7, std::clamp(cfg.mawTongue, 0, 6));
		m.mawTex = pick(cfg.npcMawTex[kind], g_mawTex[7] ? 8 : 7, std::clamp(cfg.mawStyle, 0, g_mawTex[7] ? 7 : 6));
		m.tongueTex = pick(cfg.npcTongueTex[kind], 8, std::clamp(cfg.mawTongueTex, 0, 7));
		const float t = rnd();
		m.teeth = teethFor(face->GetRace(), t < 0.6f ? 0 : t < 0.85f ? 1 : 2, rnd());   // 0.6.9: vampires as the menu says
		const float lk = rnd();
		m.look = cfg.npcTeethLooks[kind] ? pick(cfg.npcTeethLooks[kind], kLooks, 0) : (lk < 0.7f ? 0 : lk < 0.9f ? 1 : 2);   // 0.6.9g: one of the looks ticked for this head
		m.tip = rnd() < 0.35f;
		m.tipA = 0.55f + 0.45f * rnd();
		const auto& sk = face->bodyTintColor;
		const float base[3] = { cfg.mawHueShift, cfg.tongueHueShift, cfg.tipHueShift };
		const float val[3] = { 0.55f, 0.75f, 0.5f };
		const int pr = std::min(static_cast<int>(rnd() * kMawPresetCount), kMawPresetCount - 1);   // 0.6.8b: or a preset
		for (int p = 0; p < 3; ++p) {
			const float j = (rnd() - 0.5f) * 80.0f, v = val[p] * (0.85f + 0.3f * rnd());
			if (cfg.npcPresets && p < 2) {
				const float* c = p == 1 ? kMawPresets[pr].tongue : kMawPresets[pr].maw;
				m.col[p] = turnHue(c[0], c[1], c[2], j * 0.15f, std::max({ c[0], c[1], c[2] }) * (0.9f + 0.2f * rnd()));
			} else if (sk.red + sk.green + sk.blue > 0)
				m.col[p] = turnHue(sk.red / 255.0f, sk.green / 255.0f, sk.blue / 255.0f, base[p] + j, v);
			else {
				const float* c = p == 2 ? cfg.tipColour : p == 1 ? cfg.tongueColour : cfg.mawColour;
				m.col[p] = turnHue(c[0], c[1], c[2], j * 0.5f, std::max({ c[0], c[1], c[2] }));
			}
		}
		return m;
	}
	// ------------------------------------------------------------------ 0.6.9k: maws chosen by hand
	// For one NPC (the menu's "Selected NPC" page, on the NPC picked in the console - by its plugin and its ID there, not its
	// load order) in Data/SKSE/Plugins/DeepFit_NPCs.ini; for a race (the "Race defaults" page - each race starts with one
	// close to its lore) in DeepFit_Races.ini; named maws (presets, for anyone) in DeepFit_MawPresets.ini.
	// An NPC gets: its own chosen maw, else its race's, else one picked for it. "Keep their own mouth": none at all
	std::mutex                              g_npcPickLock;
	std::unordered_map<std::string, NpcMaw> g_npcPick;      // by face
	std::unordered_set<std::string>         g_npcOwn;       // by face: keeps its own mouth
	std::unordered_map<std::string, NpcMaw> g_racePick;     // by race (edited in the menu)
	std::unordered_map<std::string, std::string> g_raceLabel;
	std::map<std::string, NpcMaw>           g_presets;      // by name
	bool                                    g_raceOn = true;
	bool                                    g_npcPickRead = false;
	int                                     g_pickDirty = 0;   // 1 NPCs, 2 races, 4 presets
	double                                  g_npcPickSaveAt = 0.0;
	constexpr const char*                   kNpcPickFile = "Data/SKSE/Plugins/DeepFit_NPCs.ini";
	constexpr const char*                   kRaceFile = "Data/SKSE/Plugins/DeepFit_Races.ini";
	constexpr const char*                   kPresetFile = "Data/SKSE/Plugins/DeepFit_MawPresets.ini";
	std::string faceKey(TESNPC* face)
	{
		auto* f = face->GetFile(0);
		return f ? std::format("{}|{:06X}", f->GetFilename(), face->GetLocalFormID()) : std::format("?|{:08X}", face->GetFormID());
	}
	// ------------------------------------------------------------------ 0.6.9p: beards hidden one by one
	// "faceKey#beard editor ID" - that beard (and its extra parts) hidden on that character only, in his scenes; his other beards stay
	// 1.2.5: "... = always" - hidden all the time, not only in scenes
	std::mutex                                   g_beardHideLock;
	std::unordered_map<std::string, int>         g_beardHide;
	bool                            g_beardHideRead = false;
	constexpr const char*           kBeardHideFile = "Data/SKSE/Plugins/DeepFit_HiddenBeards.ini";
	void beardHideRead()   // (under g_beardHideLock)
	{
		if (g_beardHideRead)
			return;
		g_beardHideRead = true;
		std::ifstream in(kBeardHideFile);
		std::string   l;
		while (std::getline(in, l)) {
			if (!l.empty() && l.back() == '\r')
				l.pop_back();
			if (l.empty() || l[0] == ';' || l.find('#') == std::string::npos)
				continue;
			int mode = 1;
			if (auto eq = l.find('='); eq != std::string::npos) {
				std::string v = l.substr(eq + 1);
				for (auto& c : v)
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				mode = v.find("always") != std::string::npos ? 2 : 1;
				l = l.substr(0, eq);
				while (!l.empty() && l.back() == ' ')
					l.pop_back();
			}
			g_beardHide[l] = mode;
		}
	}
	void beardHideSave()   // (under g_beardHideLock)
	{
		std::ofstream out(kBeardHideFile, std::ios::trunc);
		out << "; DeepFit 0.6.9p: beards hidden one by one (the menu's Beards and Selected NPC pages) - face (plugin|ID)#beard\n"
		    << "; hidden in scenes only; \"= always\" after it (1.2.5): hidden all the time\n";
		std::vector<std::pair<std::string, int>> v(g_beardHide.begin(), g_beardHide.end());
		std::sort(v.begin(), v.end());
		for (auto& [k, m] : v)
			out << k << (m == 2 ? " = always" : "") << "\n";
	}
	int beardHidden(const std::string& face, const char* beard)
	{
		if (!beard || !*beard)
			return 0;
		std::lock_guard lk(g_beardHideLock);
		beardHideRead();
		auto it = g_beardHide.find(face + "#" + beard);
		return it == g_beardHide.end() ? 0 : it->second;
	}
	std::vector<BGSHeadPart*> facialHair(Actor* act)   // his beards (not their extra parts)
	{
		std::vector<BGSHeadPart*> v;
		auto* base = act ? act->GetActorBase() : nullptr;
		if (!base)
			return v;
		if (base->headParts)
			for (std::uint8_t i = 0; i < base->numHeadParts; ++i)
				if (auto* hp = base->headParts[i]; hp && hp->type.get() == BGSHeadPart::HeadPartType::kFacialHair && std::find(v.begin(), v.end(), hp) == v.end())
					v.push_back(hp);
		if (auto* hp = base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFacialHair); hp && std::find(v.begin(), v.end(), hp) == v.end())
			v.push_back(hp);
		return v;
	}
	std::string beardFaceKey(Actor* act);
	std::vector<std::pair<std::string, int>> beardsListed(Actor* act)
	{
		std::vector<std::pair<std::string, int>> v;
		const std::string face = beardFaceKey(act);
		for (auto* hp : facialHair(act))
			if (const char* e = hp->formEditorID.c_str(); e && *e)
				v.emplace_back(e, beardHidden(face, e));
		return v;
	}
	// which of his beards' meshes are hidden by the list (a beard's extra parts go with it)
	void hiddenBeardMeshes(Actor* act, std::vector<std::string>& out)
	{
		const bool        scene = inSexScene(act);   // "in scenes": only in his scenes (outside them shown, as the shave); 1.2.5: "always" too
		const std::string face = beardFaceKey(act);
		std::function<void(BGSHeadPart*)> add = [&](BGSHeadPart* hp) {
			if (!hp || !hp->formEditorID.c_str())
				return;
			out.emplace_back(hp->formEditorID.c_str());
			for (auto* x : hp->extraParts)
				add(x);
		};
		for (auto* hp : facialHair(act))
			if (const int m = beardHidden(face, hp->formEditorID.c_str()); m == 2 || (m == 1 && scene))
				add(hp);
	}
	std::string beardFaceKey(Actor* act)
	{
		auto* base = act ? act->GetActorBase() : nullptr;
		auto* face = base ? base->GetRootFaceNPC() : nullptr;
		return face ? faceKey(face) : std::string{};
	}
	std::string raceKey(const TESRace* r)   // its editor ID, lower case, without "vampire" (a vampire Nord is a Nord)
	{
		std::string k = r && r->formEditorID.c_str() ? r->formEditorID.c_str() : "";
		for (auto& c : k)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (const auto v = k.find("vampire"); v != std::string::npos)
			k.erase(v, 7);
		return k;
	}
	NpcMaw mawOf(int tongue, int teeth, int look, int mawTex, int tongueTex, std::array<float, 3> mc, std::array<float, 3> tc)
	{
		NpcMaw m;
		m.tongue = tongue;
		m.teeth = teeth;
		m.look = look;
		m.mawTex = mawTex;
		m.tongueTex = tongueTex;
		m.col[0] = NiColor(mc[0], mc[1], mc[2]);
		m.col[1] = NiColor(tc[0], tc[1], tc[2]);
		m.col[2] = NiColor(0.35f, 0.12f, 0.3f);
		return m;
	}
	// each race's maw, as close to its lore as DeepFit's parts allow (tongue, teeth, teeth look, mouth texture, tongue
	// texture, mouth colour, tongue colour)
	struct LoreMaw
	{
		const char* key;
		const char* label;
		NpcMaw      m;
	};
	const std::vector<LoreMaw>& loreMaws()
	{
		static const std::vector<LoreMaw> v = {
			// hardy, mead and cold: a plain human mouth, teeth a little stained
			{ "nordrace", "Nord", mawOf(0, 0, 1, 7, 0, { 0.62f, 0.30f, 0.32f }, { 0.72f, 0.36f, 0.40f }) },
			// the Empire's well-kept citizens: clean, smooth
			{ "imperialrace", "Imperial", mawOf(0, 0, 0, 7, 2, { 0.64f, 0.32f, 0.34f }, { 0.74f, 0.38f, 0.42f }) },
			// part elven: paler, pearly teeth
			{ "bretonrace", "Breton", mawOf(0, 0, 7, 7, 0, { 0.70f, 0.38f, 0.40f }, { 0.80f, 0.44f, 0.48f }) },
			// darker rose, ivory teeth
			{ "redguardrace", "Redguard", mawOf(0, 0, 5, 7, 0, { 0.52f, 0.24f, 0.26f }, { 0.62f, 0.30f, 0.34f }) },
			// High Elves: refined - a pointed elven tongue, pearl teeth, a pale golden mouth
			{ "highelfrace", "High Elf", mawOf(4, 0, 7, 2, 2, { 0.74f, 0.46f, 0.38f }, { 0.82f, 0.52f, 0.46f }) },
			// Wood Elves: the Green Pact's meat-eaters - filed teeth, bone-coloured, an earthy mouth
			{ "woodelfrace", "Wood Elf", mawOf(4, 9, 6, 0, 1, { 0.58f, 0.30f, 0.26f }, { 0.66f, 0.34f, 0.30f }) },
			// Dark Elves: ash-grey skin - thick jewelled teeth, a slightly purple mouth
			{ "darkelfrace", "Dark Elf", mawOf(0, 1, 13, 0, 1, { 0.50f, 0.26f, 0.40f }, { 0.56f, 0.28f, 0.46f }) },
			// Orcs: tusks, worn teeth, a thick tongue, a dark mouth
			{ "orcrace", "Orc", mawOf(5, 7, 2, 1, 3, { 0.48f, 0.26f, 0.24f }, { 0.56f, 0.30f, 0.30f }) },
			// Argonians: a forked tongue, scaled and dark blue, a reptile's pale mouth
			{ "argonianrace", "Argonian", mawOf(2, 0, 6, 5, 4, { 0.70f, 0.52f, 0.50f }, { 0.24f, 0.28f, 0.48f }) },
			// Khajiit: a cat's fangs and barbed (rough) tongue, a pink mouth
			{ "khajiitrace", "Khajiit", mawOf(0, 2, 0, 0, 3, { 0.62f, 0.30f, 0.36f }, { 0.80f, 0.46f, 0.52f }) },
		};
		return v;
	}
	bool readMawLine(std::istringstream& v, NpcMaw& m)
	{
		int tip = 0;
		if (!(v >> m.tongue >> m.teeth >> m.mawTex >> m.tongueTex >> m.look >> tip >> m.tipA))
			return false;
		m.tip = tip != 0;
		for (auto& c : m.col)
			v >> c.red >> c.green >> c.blue;
		float b = 1.0f, w = -1.0f;
		if (v >> b >> w) {
			m.bright = std::clamp(b, 0.2f, 2.0f);
			m.wet = std::clamp(w, -1.0f, 1.0f);
		}
		m.tongue = std::clamp(m.tongue, 0, 6);
		m.teeth = std::clamp(m.teeth, 0, 12);
		m.mawTex = std::clamp(m.mawTex, 0, 7);
		m.tongueTex = std::clamp(m.tongueTex, 0, 7);
		m.look = std::clamp(m.look, 0, kLooks - 1);
		return true;
	}
	std::string mawLine(const NpcMaw& m)
	{
		std::string o = std::format("{} {} {} {} {} {} {:.3f}", m.tongue, m.teeth, m.mawTex, m.tongueTex, m.look, m.tip ? 1 : 0, m.tipA);
		for (const auto& c : m.col)
			o += std::format(" {:.4f} {:.4f} {:.4f}", c.red, c.green, c.blue);
		return o + std::format(" {:.3f} {:.3f}", m.bright, m.wet);
	}
	void readKeyed(const char* file, const std::function<void(const std::string&, std::istringstream&)>& each)
	{
		std::ifstream in(file);
		std::string   l;
		while (std::getline(in, l)) {
			if (!l.empty() && l.back() == '\r')
				l.pop_back();
			const auto eq = l.rfind('=');
			if (l.empty() || l[0] == ';' || l[0] == '#' || eq == std::string::npos)
				continue;
			std::string k = l.substr(0, eq);
			while (!k.empty() && (k.back() == ' ' || k.back() == '\t'))
				k.pop_back();
			std::istringstream v(l.substr(eq + 1));
			each(k, v);
		}
	}
	void npcPickRead()   // (under g_npcPickLock)
	{
		if (g_npcPickRead)
			return;
		g_npcPickRead = true;
		readKeyed(kNpcPickFile, [](const std::string& k, std::istringstream& v) {
			std::string w;
			const auto  at = v.tellg();
			if (v >> w && w == "own") {
				g_npcOwn.insert(k);
				return;
			}
			v.clear();
			v.seekg(at);
			NpcMaw m;
			if (readMawLine(v, m))
				g_npcPick[k] = m;
		});
		readKeyed(kRaceFile, [](const std::string& k, std::istringstream& v) {
			if (k == "enabled") {
				int on = 1;
				v >> on;
				g_raceOn = on != 0;
				return;
			}
			std::string label;   // "race | label = ..."
			std::string key = k;
			if (const auto bar = k.find('|'); bar != std::string::npos) {
				key = k.substr(0, bar);
				label = k.substr(bar + 1);
				while (!key.empty() && key.back() == ' ')
					key.pop_back();
				while (!label.empty() && label.front() == ' ')
					label.erase(0, 1);
			}
			NpcMaw m;
			if (readMawLine(v, m)) {
				g_racePick[key] = m;
				if (!label.empty())
					g_raceLabel[key] = label;
			}
		});
		readKeyed(kPresetFile, [](const std::string& k, std::istringstream& v) {
			NpcMaw m;
			if (readMawLine(v, m))
				g_presets[k] = m;
		});
	}
	void npcPickSave()   // (under g_npcPickLock)
	{
		if (g_pickDirty & 1) {
			std::ofstream out(kNpcPickFile, std::ios::trunc);
			out << "; DeepFit: maws chosen by hand for NPCs (the menu's Selected NPC page). One line each:\n";
			out << "; plugin|ID = tongue teeth mouth-texture tongue-texture teeth-look tip tip-strength, mouth / tongue / tip colours (r g b, 0-1), brightness, wetness (-1: the menu's)\n";
			out << "; plugin|ID = own  (keeps its own mouth)\n";
			for (const auto& [k, m] : g_npcPick)
				out << k << " = " << mawLine(m) << "\n";
			for (const auto& k : g_npcOwn)
				out << k << " = own\n";
		}
		if (g_pickDirty & 2) {
			std::ofstream out(kRaceFile, std::ios::trunc);
			out << "; DeepFit: each race's maw (the menu's Race defaults page) - races not here use DeepFit's own (lore) ones\n";
			out << "enabled = " << (g_raceOn ? 1 : 0) << "\n";
			for (const auto& [k, m] : g_racePick) {
				const auto lb = g_raceLabel.find(k);
				out << k << (lb != g_raceLabel.end() ? " | " + lb->second : std::string()) << " = " << mawLine(m) << "\n";
			}
		}
		if (g_pickDirty & 4) {
			std::ofstream out(kPresetFile, std::ios::trunc);
			out << "; DeepFit: named maws (the menu's maw presets)\n";
			for (const auto& [k, m] : g_presets)
				out << k << " = " << mawLine(m) << "\n";
		}
		g_pickDirty = 0;
	}
	const NpcMaw* raceMawLocked(const std::string& key)   // (under g_npcPickLock) the race's maw: edited, else its lore one
	{
		if (auto it = g_racePick.find(key); it != g_racePick.end())
			return &it->second;
		for (const auto& l : loreMaws())
			if (key == l.key)
				return &l.m;
		return nullptr;
	}
	bool npcKeepsOwn(TESNPC* face)
	{
		std::lock_guard lk(g_npcPickLock);
		npcPickRead();
		return g_npcOwn.contains(faceKey(face));
	}
	// where an NPC's maw comes from: 2 chosen by hand, 1 its race's, 0 picked for it
	NpcMaw npcMawFor(TESNPC* face, int kind, int* from = nullptr)
	{
		const std::uint64_t seed = faceSeed(face);
		NpcMaw              m = randomMaw(face, kind, seed);
		int                 src = 0;
		{
			std::lock_guard lk(g_npcPickLock);
			npcPickRead();
			if (auto it = g_npcPick.find(faceKey(face)); it != g_npcPick.end()) {
				m = it->second;
				src = 2;
			} else if (const NpcMaw* r = g_raceOn ? raceMawLocked(raceKey(face->GetRace())) : nullptr) {
				const NpcMaw pick = m;
				m = *r;
				src = 1;
				// each one a little different (the same every time)
				std::uint64_t s2 = mix64(seed ^ 0x5bd1e995ull);
				auto rnd = [&]() { s2 = mix64(s2); return static_cast<float>((s2 >> 11) * (1.0 / 9007199254740992.0)); };
				for (auto& c : m.col) {
					const float mx = std::max({ c.red, c.green, c.blue });
					c = turnHue(c.red, c.green, c.blue, (rnd() - 0.5f) * 14.0f, mx * (0.92f + 0.16f * rnd()));
				}
				if (isVampireRace(face->GetRace()) && (Config::get().vampTeeth & ((1 << kTeethKinds) - 1)))
					m.teeth = pick.teeth;   // vampires: the menu's vampire teeth
			}
		}
		if (m.mawTex == 7 && !g_mawTex[7])
			m.mawTex = 6;
		if (from)
			*from = src;
		return m;
	}
	// ------------------------------------------------------------------ 0.6.9k: SkyrimNet - what a maw looks like, in words
	// (the decorator deepfit_maw(actorUUID) - DeepFitNative.MawText; written on the game's thread, read on Papyrus's)
	std::mutex                                g_descLock;
	std::unordered_map<FormID, std::string>   g_mawDesc;
	std::string colourWord(const NiColor& c)
	{
		const float mx = std::max({ c.red, c.green, c.blue }), mn = std::min({ c.red, c.green, c.blue });
		const float l = (mx + mn) * 0.5f, d = mx - mn;
		if (d < 0.06f)
			return l < 0.2f ? "black" : l < 0.45f ? "dark grey" : l < 0.75f ? "grey" : "pale grey";
		float h;
		if (mx == c.red)
			h = 60.0f * std::fmod((c.green - c.blue) / d, 6.0f);
		else if (mx == c.green)
			h = 60.0f * ((c.blue - c.red) / d + 2.0f);
		else
			h = 60.0f * ((c.red - c.green) / d + 4.0f);
		if (h < 0.0f)
			h += 360.0f;
		const float sat = d / std::max(1e-4f, 1.0f - std::fabs(2.0f * l - 1.0f));
		std::string n = h < 12 ? "red" : h < 35 ? "orange-red" : h < 50 ? "amber" : h < 70 ? "yellow" : h < 160 ? "green" : h < 200 ? "teal" : h < 250 ? "blue" : h < 290 ? "violet" : h < 330 ? "purple" : h < 350 ? "pink" : "red";
		if ((n == "red" || n == "orange-red") && l > 0.45f && sat < 0.75f)
			n = "pink";
		if (n == "amber" && l > 0.45f)
			n = "golden";
		std::string pre = l < 0.3f ? "dark " : l > 0.62f ? "pale " : "";
		if (sat < 0.35f && pre.empty())
			pre = "dusky ";
		return pre + n;
	}
	std::string mawDescribe(const NpcMaw& m, int kind)
	{
		static const char* const tongue[7] = { "an ordinary", "a long", "a forked", "a broad, flat", "a pointed", "a thick", "a long, thin, deeply forked serpent's" };
		static const char* const tTex[8] = { "", "velvety", "smooth", "rough, barbed", "scaled", "ridged", "two-toned", "hard-scaled" };
		static const char* const teeth[13] = { "sharp", "thick, sturdy", "long-fanged", "double-fanged", "brutal, jagged", "rows of serrated shark", "serpent-fanged", "tusked", "heavy werewolf", "filed, pointed", "human-like", "half-human, half-beast", "lizard-like, blunt-backed" };
		static const char* const look[kLooks] = { "clean", "slightly stained", "worn and chipped", "gold-capped", "gappy", "ivory", "bone-coloured", "pearly white", "nicotine-yellow", "rotten", "bloodstained", "glossy black", "silver-capped", "jewelled", "tribal-etched", "glowing-tipped", "venom-green" };
		static const char* const mTex[8] = { "", "ribbed", "soft", "pebbled", "veined", "reptilian", "draconic, ridged", "human-like" };
		const auto  clamp = [](int v, int n) { return std::clamp(v, 0, n - 1); };
		std::string t = std::string(tongue[clamp(m.tongue, 7)]) + " " + colourWord(m.col[1]);
		if (*tTex[clamp(m.tongueTex, 8)])
			t += std::string(", ") + tTex[clamp(m.tongueTex, 8)];
		t += " tongue";
		if (m.tip)
			t += " fading to " + colourWord(m.col[2]) + " at the tip";
		std::string mouth = colourWord(m.col[0]);
		if (*mTex[clamp(m.mawTex, 8)])
			mouth = std::string(mTex[clamp(m.mawTex, 8)]) + ", " + mouth;
		const int tv = clamp(m.teeth, 13);
		// (as made: an Argonian's are sharp, a Khajiit's a cat's, a human's plain)
		const char*       t0 = tv ? teeth[tv] : kind == 0 ? "sharp" : kind == 3 ? "cat's" : "";
		const std::string tt = tv == 5 ? std::format("{} teeth ({})", teeth[tv], look[clamp(m.look, kLooks)]) :
		                                 std::format("{}{}{} teeth", look[clamp(m.look, kLooks)], *t0 ? " " : "", t0);
		return std::format("The inside of {} mouth is {}, with {} and {}.", kind == 2 ? "her" : "his", mouth, t, tt);
	}
	void setMawDesc(FormID id, std::string text)
	{
		std::lock_guard lk(g_descLock);
		if (text.empty())
			g_mawDesc.erase(id);
		else
			g_mawDesc[id] = std::move(text);
	}
	std::string SNMawText(RE::StaticFunctionTag*, RE::Actor* a)
	{
		if (!a || isChildActor(a))   // (1.2.16c)
			return {};
		std::lock_guard lk(g_descLock);
		auto it = g_mawDesc.find(a->GetFormID());
		return it == g_mawDesc.end() ? std::string{} : it->second;
	}
	// its maw on (or its own mouth back); true = its head parts changed
	bool applyNpcMaw(TESNPC* face, int kind, const NpcMaw* m)
	{
		std::vector<BGSHeadPart*> cur;
		for (std::int8_t i = 0; face->headParts && i < face->numHeadParts; ++i)
			if (face->headParts[i])
				cur.push_back(face->headParts[i]);
		std::vector<BGSHeadPart*> next;
		if (m) {
			if (!g_npcOrig.contains(face))
				g_npcOrig[face] = cur;
			for (auto* hp : cur)
				if ((!isMouthPart(hp) || Config::get().mawSceneOnly) && !isMawPart(hp))
					next.push_back(hp);
			if (Config::get().mawSceneOnly && g_npcOrig[face].size())   // 0.6.9j: his own mouth kept for outside scenes
				for (auto* hp : g_npcOrig[face])
					if (isMouthPart(hp) && std::find(next.begin(), next.end(), hp) == next.end())
						next.push_back(hp);
			allowMawRace(face->GetRace());
			next.push_back(g_mawParts[kind * 5]);
			next.push_back(mawTeeth(kind, m->teeth));
			// (0.6.9h: the gum is in the maw's own mesh)
			next.push_back(mawTongue(kind, m->tongue));
			if (m->tip)
				if (auto* tp = mawTip(kind, m->tongue))
					next.push_back(tp);
		} else {
			auto it = g_npcOrig.find(face);
			if (it == g_npcOrig.end())
				return false;
			next = it->second;
			g_npcOrig.erase(it);
		}
		if (next == cur)
			return false;
		preloadParts(next);   // 0.6.9f: its maw's meshes loaded first
		auto* arr = RE::calloc<BGSHeadPart*>(next.size());
		std::copy(next.begin(), next.end(), arr);
		auto* old = face->headParts;
		face->headParts = arr;
		face->numHeadParts = static_cast<std::int8_t>(next.size());
		if (old)
			RE::free(old);
		return true;
	}
	// 0.6.9j: "only in scenes" - his own mouth and DeepFit's maw are both on his face; one is shown, the other hidden
	bool isMawGeom(const char* n)
	{
		if (!n)
			return false;
		auto is = [&](const BGSHeadPart* hp) { return hp && hp->formEditorID.c_str() && std::strcmp(n, hp->formEditorID.c_str()) == 0; };
		for (auto* t : g_mawParts)
			if (is(t))
				return true;
		for (auto* t : g_mawTeethAlt)
			if (is(t))
				return true;
		for (auto* t : g_tongueAlt)
			if (is(t))
				return true;
		for (auto* t : g_tongueTip)
			if (is(t))
				return true;
		for (auto* t : g_mawGum)
			if (is(t))
				return true;
		return false;
	}
	bool isMawTeethGeom(const char* n)
	{
		auto is = [&](const BGSHeadPart* hp) { return hp && n && hp->formEditorID.c_str() && std::strcmp(n, hp->formEditorID.c_str()) == 0; };
		for (auto* t : g_mawTeethAlt)
			if (is(t))
				return true;
		for (int k = 0; k < kMawKinds; ++k)
			if (is(g_mawParts[k * 5 + 1]))
				return true;
		return false;
	}
	void showMaw(NiAVObject* root, TESNPC* face, bool maw)
	{
		if (!root || !face)
			return;
		std::vector<std::string> mouth;
		for (std::int8_t i = 0; face->headParts && i < face->numHeadParts; ++i)
			if (auto* hp = face->headParts[i]; hp && isMouthPart(hp) && hp->formEditorID.c_str())
				mouth.emplace_back(hp->formEditorID.c_str());
		const bool keepTeethHidden = maw && Config::get().teethHide;   // (the scene's "hide teeth" keeps its say over them)
		traverse(faceRoot(root), [&](NiAVObject* o) {
			auto* g = o ? o->AsGeometry() : nullptr;
			if (!g || !o->name.c_str())
				return;
			if (isMawGeom(o->name.c_str())) {
				if (!(keepTeethHidden && isMawTeethGeom(o->name.c_str())))
					o->SetAppCulled(!maw);
			} else
				for (auto& m : mouth)
					if (m == o->name.c_str())
						o->SetAppCulled(maw);
		});
	}
	NiAVObject* g_mawShownRoot = nullptr;
	int         g_mawShown = -1;   // the player: 1 maw shown, 0 his own mouth, -1 not set
	std::unordered_map<FormID, std::pair<NiAVObject*, int>> g_npcShown;

	// once a second: NPCs near the player
	std::atomic<bool> g_npcRedo{ false };   // the per-head choices changed - looked at again at once
	struct NpcLook { std::uint64_t hash = 0; const NiAVObject* root = nullptr; double tintAt = -1e9; };   // 0.6.9l
	std::unordered_map<FormID, NpcLook> g_npcLook;
	void updateNpcMaws()
	{
		if (g_npcRedo.exchange(false))
			g_npcAt = -1e9;
		if (g_clock - g_npcAt < 1.0)
			return;
		g_npcAt = g_clock;
		const auto& cfg = Config::get();
		const bool  on = cfg.npcMaws && cfg.mawOn;
		auto*       pl = ProcessLists::GetSingleton();
		if (!pl || (!on && !g_npcWasOn))
			return;
		if (auto* ui = UI::GetSingleton(); ui && ui->IsMenuOpen("RaceSex Menu"))
			return;
		int resets = 0;
		for (auto& h : pl->highActorHandles) {
			auto  a = h.get();
			auto* actor = a.get();
			if (!actor || actor->IsPlayerRef() || !actor->Get3D(false) || isChildActor(actor))   // (1.2.16c: never a child)
				continue;
			auto* base = actor->GetActorBase();
			auto* face = base ? base->GetRootFaceNPC() : nullptr;
			if (!face)
				continue;
			const int  kind = mawKind(face);
			const bool male = face->GetSex() == SEX::kMale;
			if (kind < 0 || !mawFound(kind) || !mawSexOk(kind, male))
				continue;
			if (on && hasFaceGen(face))
				continue;
			const NpcMaw m = npcMawFor(face, kind);
			const bool   own = on && npcKeepsOwn(face);   // 0.6.9k: "Keep their own mouth"
			// 0.6.9l: what it looks like - only worked out again when it changes (it was every second for every NPC)
			std::uint64_t look = 1469598103934665603ull;
			{
				auto mixIn = [&](const void* p, std::size_t n) { for (std::size_t q = 0; q < n; ++q) look = (look ^ static_cast<const std::uint8_t*>(p)[q]) * 1099511628211ull; };
				const int iv[] = { m.tongue, m.teeth, m.mawTex, m.tongueTex, m.look, m.tip ? 1 : 0, kind, on && !own ? 1 : 0 };
				const float fv[] = { m.tipA, m.bright, m.wet, cfg.mawBright, cfg.mawWet, m.col[0].red, m.col[0].green, m.col[0].blue, m.col[1].red, m.col[1].green, m.col[1].blue,
					m.col[2].red, m.col[2].green, m.col[2].blue };
				mixIn(iv, sizeof(iv));
				mixIn(fv, sizeof(fv));
			}
			auto& lk = g_npcLook[actor->GetFormID()];
			const bool lookChanged = lk.hash != look;
			if (lookChanged) {
				setMawDesc(actor->GetFormID(), on && !own ? mawDescribe(m, kind) : std::string());   // 0.6.9k: SkyrimNet
				lk.hash = look;
			}
			if (own) {
				if (applyNpcMaw(face, kind, nullptr) && resets < 2) {
					++resets;
					g_npcBuilt.erase(actor->GetFormID());
					g_npcShown.erase(actor->GetFormID());
					actor->DoReset3D(false);
				}
				continue;
			}
			if (on)
				allowMawRace(actor->GetRace());
			bool changed = applyNpcMaw(face, kind, on ? &m : nullptr);
			auto* root = actor->Get3D(false);
			auto  it = g_npcBuilt.find(actor->GetFormID());
			if (changed || (on && it == g_npcBuilt.end())) {   // built again with it (or without), at most a few a second
				if (resets >= 2)
					continue;
				++resets;
				g_npcBuilt[actor->GetFormID()] = nullptr;
				actor->DoReset3D(false);
				if (cfg.debugLog)
					logs::info("DeepFit: maw {} NPC {:08X} ({} {} tongue{}{}, {} mouth)", on ? "on" : "off", actor->GetFormID(), kMawNames[kind], kTongueNames[m.tongue], kTeethNames[m.teeth], m.tip ? ", coloured tip" : "", kStyleNames[m.mawTex]);
				continue;
			}
			if (on && cfg.mawSceneOnly) {   // 0.6.9j: his maw only in a scene
				const int want = inSexScene(actor) ? 1 : 0;
				auto&     st = g_npcShown[actor->GetFormID()];
				if (st.first != root || st.second != want) {
					st = { root, want };
					showMaw(root, face, want == 1);
				}
			}
			if (on) {
				g_npcBuilt[actor->GetFormID()] = root;
				// 0.6.9l: coloured when its maw or its 3D changed (and every 15 s, in case the game put its own back) - not every
				// second for every NPC
				if (lookChanged || lk.root != root || g_clock - lk.tintAt > 15.0) {
					lk.root = root;
					lk.tintAt = g_clock;
					const bool tx = mawTexFound();   // its own textures, on its geometry only
					tintMawOn(root, [&](int part) { return m.col[part]; }, m.tipA, tx ? g_mawTex[m.mawTex] : nullptr, tx ? g_tongueTex[m.tongueTex] : nullptr, teethTex(kind, m.look, m.teeth), m.bright, m.wet);
				}
			}
		}
		if (!on && g_npcOrig.empty()) {
			g_npcBuilt.clear();
		}
		g_npcWasOn = on || !g_npcOrig.empty();
	}
	// 0.6.9k: the NPC picked in the console, looked at on the game's thread for the menu
	std::mutex           g_selLock;
	DeepFit::SelectedNpc g_sel;
	double               g_selAt = -1e9;
	std::string          g_rerollKey;   // (under g_selLock) the menu's "Re-roll"
	DeepFit::NpcMawChoice choiceOf(const NpcMaw& m)
	{
		DeepFit::NpcMawChoice c;
		c.tongue = m.tongue;
		c.teeth = m.teeth;
		c.mawTex = m.mawTex;
		c.tongueTex = m.tongueTex;
		c.look = m.look;
		c.tip = m.tip;
		c.tipA = m.tipA;
		c.bright = m.bright;
		c.wet = m.wet;
		for (int p = 0; p < 3; ++p) {
			c.col[p][0] = m.col[p].red;
			c.col[p][1] = m.col[p].green;
			c.col[p][2] = m.col[p].blue;
		}
		return c;
	}
	NpcMaw mawOfChoice(const DeepFit::NpcMawChoice& c)
	{
		NpcMaw m;
		m.tongue = std::clamp(c.tongue, 0, 6);
		m.teeth = std::clamp(c.teeth, 0, 9);
		m.mawTex = std::clamp(c.mawTex, 0, 7);
		m.tongueTex = std::clamp(c.tongueTex, 0, 7);
		m.look = std::clamp(c.look, 0, kLooks - 1);
		m.tip = c.tip;
		m.tipA = std::clamp(c.tipA, 0.0f, 1.0f);
		m.bright = std::clamp(c.bright, 0.2f, 2.0f);
		m.wet = std::clamp(c.wet, -1.0f, 1.0f);
		for (int p = 0; p < 3; ++p)
			m.col[p] = NiColor(std::clamp(c.col[p][0], 0.0f, 1.0f), std::clamp(c.col[p][1], 0.0f, 1.0f), std::clamp(c.col[p][2], 0.0f, 1.0f));
		return m;
	}
	void pickChanged(int what)   // (under g_npcPickLock) written a second after the last change; NPCs looked at again
	{
		g_pickDirty |= what;
		g_npcPickSaveAt = g_clock;
		g_npcRedo = true;
	}
	void updateSelectedNpc()
	{
		{   // the hand-picked maws written (a second after the last change - not every frame of a colour drag)
			std::lock_guard lk(g_npcPickLock);
			if (g_pickDirty && g_clock - g_npcPickSaveAt > 1.0)
				npcPickSave();
		}
		if (g_clock - g_selAt < 0.25)
			return;
		g_selAt = g_clock;
		const auto& cfg = Config::get();
		static double playerDescAt = -1e9;
		if (auto* pc = PlayerCharacter::GetSingleton(); pc && g_clock - playerDescAt > 1.0) {   // 0.6.9k: the player's maw in words (SkyrimNet) - 0.6.9l: once a second
			playerDescAt = g_clock;
			auto*     pb = pc->GetActorBase();
			auto*     pf = pb ? pb->GetRootFaceNPC() : nullptr;
			const int pk = pf ? mawKind(pf) : -1;
			std::string d;
			if (cfg.mawOn && pk >= 0 && mawFound(pk)) {
				NpcMaw pm;
				pm.tongue = cfg.mawTongue;
				pm.teeth = cfg.mawTeeth;
				pm.look = cfg.teethLook;
				pm.mawTex = cfg.mawStyle;
				pm.tongueTex = cfg.mawTongueTex;
				pm.tip = cfg.tipOn;
				for (int p = 0; p < 3; ++p)
					pm.col[p] = mawColour(pb, p);
				d = mawDescribe(pm, pk);
			}
			setMawDesc(pc->GetFormID(), d);
		}
		DeepFit::SelectedNpc s;
		auto                 ref = RE::Console::GetSelectedRef();
		auto*                actor = ref ? ref->As<Actor>() : nullptr;
		s.any = static_cast<bool>(ref);
		if (!ref) {
		} else if (!actor) {
			s.name = ref->GetName() ? ref->GetName() : "";
			s.why = "That is not a character.";
		} else if (isChildActor(actor)) {   // 1.2.16c
			s.name = actor->GetName() ? actor->GetName() : "";
			s.why = "DeepFit does not work on children.";
		} else if (actor->IsPlayerRef()) {
			s.name = actor->GetName() ? actor->GetName() : "";
			s.why = "That is you - your own maw is on the \"Tongue, teeth & mouth look\" page.";
		} else {
			s.name = actor->GetName() ? actor->GetName() : "";
			auto* base = actor->GetActorBase();
			auto* face = base ? base->GetRootFaceNPC() : nullptr;
			const int  kind = face ? mawKind(face) : -1;
			const bool male = face && face->GetSex() == SEX::kMale;
			if (face && face->GetRace()) {
				auto* r = face->GetRace();
				s.raceKey = raceKey(r);
				s.race = r->GetFullName() && *r->GetFullName() ? r->GetFullName() : (r->formEditorID.c_str() ? r->formEditorID.c_str() : "");
			}
			if (!face)
				s.why = "No face found.";
			else if (kind < 0 || !mawSexOk(kind, male))
				s.why = "His head is not one DeepFit has a maw for (High Poly Head Argonian, human and Khajiit men and women).";
			else if (!mawFound(kind))
				s.why = "DeepFit's maw for this head is not installed (DeepFit.esp, or its meshes).";
			else if (hasFaceGen(face))
				s.why = "A pre-made (FaceGen) face - it keeps its own mouth.";
			else if (!(cfg.npcMaws && cfg.mawOn))
				s.why = "NPCs' maws are off (\"Use DeepFit's maw\" and \"NPCs get maws too\" on the \"Tongue, teeth & mouth look\" page).";
			else {
				s.ok = true;
				s.kind = kind;
				s.key = faceKey(face);
				bool reroll = false;
				{
					std::lock_guard lk(g_selLock);
					if (!g_rerollKey.empty() && g_rerollKey == s.key) {
						reroll = true;
						g_rerollKey.clear();
					}
				}
				if (reroll) {   // a new one picked for it, kept as chosen by hand
					const NpcMaw m = randomMaw(face, kind, mix64(faceSeed(face) ^ static_cast<std::uint64_t>(g_clock * 1000.0)));
					std::lock_guard lk(g_npcPickLock);
					g_npcPick[s.key] = m;
					pickChanged(1);
				}
				const NpcMaw m = npcMawFor(face, kind, &s.from);
				{
					std::lock_guard lk(g_npcPickLock);
					s.own = g_npcOwn.contains(s.key);
				}
				s.cur = choiceOf(m);
			}
		}
		if (actor && !actor->IsPlayerRef()) {   // 0.6.9p: its beards, for the hide list
			s.beardKey = beardFaceKey(actor);
			s.beards = beardsListed(actor);
			// 1.2.7: the head profile it is fitted with (as getReceiver finds it), for the Selected NPC page's head settings
			std::string race;
			if (auto* rc = actor->GetRace(); rc && rc->GetFormEditorID())
				race = rc->GetFormEditorID();
			if (auto* base = actor->GetActorBase()) {
				s.female = base->GetSex() == SEX::kFemale;
				if (auto* hp = base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace); hp && hp->GetModel()) {
					s.headMesh = hp->GetModel();
					if (hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale))
						s.female = true;
				}
			}
			s.profile = Heads::Find(race, s.headMesh, s.female);
		}
		// z95: your own head's profile too (Quick Tuning: you picked, or nobody picked) - found the same way
		if (auto* me = PlayerCharacter::GetSingleton()) {
			std::string race, mesh;
			bool        fem = false;
			if (auto* rc = me->GetRace(); rc && rc->GetFormEditorID())
				race = rc->GetFormEditorID();
			if (auto* base = me->GetActorBase()) {
				fem = base->GetSex() == SEX::kFemale;
				if (auto* hp = base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace); hp && hp->GetModel()) {
					mesh = hp->GetModel();
					if (hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale))
						fem = true;
				}
			}
			s.myProfile = Heads::Find(race, mesh, fem);
		}
		std::lock_guard lk(g_selLock);
		g_sel = s;
	}
	// 0.6.8b (DebugLog): every part of his face as the game built it - where it is, whether it is drawn, its first bones and textures.
	// (a woman's maw was not drawn at all: this says whether it is missing, hidden, or somewhere else)
	double g_mawLogAt = -1;
	// 0.6.8c: after his face is built again the game sometimes leaves new head parts off it (the human and Khajiit maws were
	// never drawn; RaceMenu's "regenerate head" brought them back) - so DeepFit looks, and asks the game to regenerate it
	double g_mawRegenAt = -1;
	int    g_mawRegenTries = 0;
	// 0.6.9c: a save loading - the game's script machine is being rebuilt, so DeepFit asks it for nothing (Game.RegenerateHead
	// asked of it then crashed the game) until the game has been running a few seconds after the load
	bool gameSettled()
	{
		if (g_gameLoading.load())
			return false;
		if (auto* ui = UI::GetSingleton(); ui && (ui->IsMenuOpen("Loading Menu") || ui->IsMenuOpen("Main Menu")))
			return false;
		return g_clock - g_loadedAt > 5.0;
	}
	bool mawPartsMissing(PlayerCharacter* pc)
	{
		auto* base = pc ? pc->GetActorBase() : nullptr;
		auto* face = faceRoot(pc ? pc->Get3D(false) : nullptr);
		if (!base || !face)
			return false;
		for (std::int8_t i = 0; base->headParts && i < base->numHeadParts; ++i) {
			auto* hp = base->headParts[i];
			if (hp && isMawPart(hp) && hp->formEditorID.c_str() && !face->GetObjectByName(hp->formEditorID))
				return true;
		}
		return false;
	}
	void logMawFace(PlayerCharacter* pc)
	{
		auto* root = pc ? pc->Get3D(false) : nullptr;
		auto* face = faceRoot(root);
		if (!face)
			return;
		NiPoint3 head;
		if (auto* h = root->GetObjectByName("NPC Head [Head]"))
			head = h->world.translate;
		logs::info("DeepFit: maw check - his face node \"{}\", head bone at {:.1f} {:.1f} {:.1f}", face->name.c_str() ? face->name.c_str() : "?", head.x, head.y, head.z);
		int n = 0;
		traverse(face, [&](NiAVObject* o) {
			auto* g = o ? o->AsGeometry() : nullptr;
			if (!g || n >= 40)
				return;
			++n;
			const auto& b = g->worldBound;
			auto*       si = g->GetGeometryRuntimeData().skinInstance.get();
			std::string bones;
			if (si && si->skinData && si->bones)
				for (std::uint32_t i = 0; i < si->skinData->bones && i < 3; ++i) {
					auto* bn = si->bones[i];
					bones += std::format("{}{} ({:.1f} {:.1f} {:.1f})", i ? ", " : "", bn && bn->name.c_str() ? bn->name.c_str() : "(none)", bn ? bn->world.translate.x : 0.f, bn ? bn->world.translate.y : 0.f, bn ? bn->world.translate.z : 0.f);
				}
			std::string tex = "?";
			if (auto* lsp = netimmerse_cast<BSLightingShaderProperty*>(effectProperty(g)); lsp && lsp->material)
				if (auto* ts = static_cast<BSLightingShaderMaterialBase*>(lsp->material)->textureSet.get())
					if (const char* d = ts->GetTexturePath(BSTextureSet::Texture::kDiffuse))
						tex = d;
			logs::info("DeepFit: maw check -   \"{}\" parent \"{}\"{} - bound {:.1f} {:.1f} {:.1f} r {:.1f} - bones {} - {}", g->name.c_str() ? g->name.c_str() : "?",
				g->parent && g->parent->name.c_str() ? g->parent->name.c_str() : "?", g->GetFlags().any(NiAVObject::Flag::kHidden) ? " HIDDEN" : "",
				b.center.x, b.center.y, b.center.z, b.radius, bones, tex);
		});
	}
	// every frame: looked at again when the menu changed something or his 3D was built again; coloured twice a second
	void updateMaw()
	{
		auto* pc = PlayerCharacter::GetSingleton();
		auto* root = pc ? pc->Get3D(false) : nullptr;
		if (!pc || !root)
			return;
		if (auto* ui = UI::GetSingleton(); ui && ui->IsMenuOpen("RaceSex Menu")) {   // not while RaceMenu has his face
			g_mawRoot = nullptr;
			return;
		}
		if (g_mawDirty.exchange(false) || root != g_mawRoot) {
			g_mawRoot = root;
			if (applyMaw(pc)) {
				pc->DoReset3D(false);
				g_mawRoot = nullptr;
				g_mawRegenAt = g_clock + 1.0;
				g_mawRegenTries = 0;
				return;
			}
			g_mawTintAt = -1e9;
			g_mawLogAt = g_clock + 2.0;   // 0.6.8b: what his face was built with, once it has settled
		}
		if (g_clock - g_mawTintAt > 0.5) {
			g_mawTintAt = g_clock;
			tintMaw(pc);
		}
		{   // 0.6.9j: only in scenes - DeepFit's maw in an OStim / SexLab scene, his own mouth outside it (shown / hidden as it changes)
			const auto& cfg = Config::get();
			if (cfg.mawOn && cfg.mawSceneOnly) {
				const int want = inSexScene(pc) ? 1 : 0;
				if (want != g_mawShown || root != g_mawShownRoot) {
					g_mawShown = want;
					g_mawShownRoot = root;
					showMaw(root, pc->GetActorBase(), want == 1);
				}
			} else
				g_mawShown = -1;
		}
		if (g_mawRegenAt > 0 && g_clock > g_mawRegenAt && gameSettled()) {
			g_mawRegenAt = -1;
			if (mawPartsMissing(pc) && g_mawRegenTries++ < 3) {
				// 0.6.9f: built again (its meshes are loaded by now); asking the game's RegenerateHead is gone
				preloadParts(std::vector<BGSHeadPart*>(pc->GetActorBase()->headParts, pc->GetActorBase()->headParts + pc->GetActorBase()->numHeadParts));
				pc->DoReset3D(false);
				g_mawRoot = pc->Get3D(false);
				logs::info("DeepFit: maw - its parts were left off his face; his face is built again (try {})", g_mawRegenTries);
				g_mawRegenAt = g_clock + 1.0;   // looked at again
				g_mawTintAt = -1e9;
				g_mawLogAt = g_clock + 2.0;
			}
		}
		if (g_mawLogAt > 0 && g_clock > g_mawLogAt) {
			g_mawLogAt = -1;
			if (Config::get().debugLog)
				logMawFace(pc);
		}
	}
}

void DeepFit::RequestMawUpdate() { g_mawDirty = true; g_npcRedo = true; }
DeepFit::SelectedNpc DeepFit::GetSelectedNpc()
{
	std::lock_guard lk(g_selLock);
	return g_sel;
}
namespace
{
	void selAgain()
	{
		std::lock_guard lk(g_selLock);
		g_selAt = -1e9;   // looked at again next frame
	}
}
void DeepFit::SetSelectedNpcMaw(const std::string& a_key, const NpcMawChoice* a_choice)
{
	if (a_key.empty())
		return;
	{
		std::lock_guard lk(g_npcPickLock);
		npcPickRead();
		if (a_choice)
			g_npcPick[a_key] = mawOfChoice(*a_choice);
		else
			g_npcPick.erase(a_key);
		pickChanged(1);
	}
	selAgain();
}
void DeepFit::SetSelectedNpcOwn(const std::string& a_key, bool a_own)
{
	if (a_key.empty())
		return;
	{
		std::lock_guard lk(g_npcPickLock);
		npcPickRead();
		if (a_own)
			g_npcOwn.insert(a_key);
		else
			g_npcOwn.erase(a_key);
		pickChanged(1);
	}
	selAgain();
}
void DeepFit::RerollSelectedNpc(const std::string& a_key)
{
	std::lock_guard lk(g_selLock);
	g_rerollKey = a_key;
	g_selAt = -1e9;
}
std::vector<DeepFit::RaceMaw> DeepFit::GetRaceMaws()
{
	std::vector<RaceMaw> out;
	std::lock_guard      lk(g_npcPickLock);
	npcPickRead();
	for (const auto& l : loreMaws()) {
		RaceMaw r;
		r.key = l.key;
		r.label = l.label;
		r.lore = true;
		r.edited = g_racePick.contains(r.key);
		r.c = choiceOf(*raceMawLocked(r.key));
		out.push_back(r);
	}
	for (const auto& [k, m] : g_racePick) {
		if (std::any_of(out.begin(), out.end(), [&](const RaceMaw& x) { return x.key == k; }))
			continue;
		RaceMaw r;
		r.key = k;
		const auto lb = g_raceLabel.find(k);
		r.label = lb != g_raceLabel.end() ? lb->second : k;
		r.edited = true;
		r.c = choiceOf(m);
		out.push_back(r);
	}
	return out;
}
void DeepFit::SetRaceMaw(const std::string& a_key, const std::string& a_label, const NpcMawChoice* a_choice)
{
	if (a_key.empty())
		return;
	std::lock_guard lk(g_npcPickLock);
	npcPickRead();
	if (a_choice) {
		g_racePick[a_key] = mawOfChoice(*a_choice);
		if (!a_label.empty())
			g_raceLabel[a_key] = a_label;
	} else {
		g_racePick.erase(a_key);
		g_raceLabel.erase(a_key);
	}
	pickChanged(2);
}
bool DeepFit::RaceMawsOn()
{
	std::lock_guard lk(g_npcPickLock);
	npcPickRead();
	return g_raceOn;
}
void DeepFit::SetRaceMawsOn(bool a_on)
{
	std::lock_guard lk(g_npcPickLock);
	npcPickRead();
	g_raceOn = a_on;
	pickChanged(2);
}
std::vector<std::string> DeepFit::MawPresetNames()
{
	std::vector<std::string> out;
	std::lock_guard          lk(g_npcPickLock);
	npcPickRead();
	for (const auto& [k, m] : g_presets)
		out.push_back(k);
	return out;
}
bool DeepFit::GetMawPreset(const std::string& a_name, NpcMawChoice& a_out)
{
	std::lock_guard lk(g_npcPickLock);
	npcPickRead();
	auto it = g_presets.find(a_name);
	if (it == g_presets.end())
		return false;
	a_out = choiceOf(it->second);
	return true;
}
void DeepFit::SetMawPreset(const std::string& a_name, const NpcMawChoice* a_choice)
{
	std::string n = a_name;
	std::erase(n, '=');
	while (!n.empty() && n.back() == ' ')
		n.pop_back();
	while (!n.empty() && n.front() == ' ')
		n.erase(0, 1);
	if (n.empty() || n[0] == ';' || n[0] == '#')
		return;
	std::lock_guard lk(g_npcPickLock);
	npcPickRead();
	if (a_choice)
		g_presets[n] = mawOfChoice(*a_choice);
	else
		g_presets.erase(n);
	g_pickDirty |= 4;
	g_npcPickSaveAt = g_clock - 2.0;   // (written next frame)
}

// 0.6.6: the static beard parts DeepFit made an expression .tri for (StaticBeards.txt) - named in their head parts now, before
// any face is built, so the game animates them
// 1.2.16c: DeepFit's lists of the files it made tidied at the game's start - a line whose file (or head part) is gone (the
// file deleted, the mod that had the beard or face part removed) is dropped, so MFEE is not handed files that are not there
namespace
{
	void tidyList(const char* listPath, bool mfeeLines)
	{
		std::ifstream in(listPath);
		if (!in)
			return;
		std::vector<std::string> keep;
		std::string              line;
		int                      dropped = 0;
		auto*                    dh = TESDataHandler::GetSingleton();
		while (std::getline(in, line)) {
			while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
				line.pop_back();
			bool ok = true;
			std::error_code ec;
			if (mfeeLines) {   // ExtensionFile = his own .tri, DeepFit's .tri
				const auto eq = line.find('='), comma = line.rfind(',');
				if (line.rfind(';', 0) != 0 && eq != std::string::npos && comma != std::string::npos && comma > eq) {
					std::string ours = line.substr(comma + 1);
					while (!ours.empty() && ours.front() == ' ')
						ours.erase(ours.begin());
					ok = std::filesystem::exists(std::filesystem::path("Data\\meshes") / ours, ec);
				}
			} else {   // plugin|ID=DeepFit's .tri[|its own]
				const auto eq = line.find('='), bar = line.find('|');
				if (eq != std::string::npos && bar != std::string::npos && bar < eq) {
					std::string rel = line.substr(eq + 1);
					if (const auto b2 = rel.find('|'); b2 != std::string::npos)
						rel = rel.substr(0, b2);
					BGSHeadPart* hp = nullptr;
					try {
						hp = dh ? dh->LookupForm<BGSHeadPart>(static_cast<FormID>(std::stoul(line.substr(bar + 1, eq - bar - 1), nullptr, 16)), line.substr(0, bar)) : nullptr;
					} catch (...) {
					}
					ok = hp && std::filesystem::exists(std::filesystem::path("Data\\meshes") / rel, ec);
				}
			}
			if (ok)
				keep.push_back(line);
			else
				++dropped;
		}
		in.close();
		if (!dropped)
			return;
		std::ofstream out(listPath, std::ios::binary | std::ios::trunc);
		for (auto& l : keep)
			out << l << (mfeeLines ? "\r\n" : "\n");
		logs::info("DeepFit: {} - {} line(s) for files or face parts no longer there dropped", listPath, dropped);
	}
}

// 1.2.16c: the Info page's "Remove the files DeepFit made" - beards', guards' and the made lip / corner shapes, and the lists
// naming them (DeepFit makes them again as faces are seen). Added head copies (their settings) and their rigs are kept.
float DeepFit::ThroatUnitsLimit()
{
	return mfeeMax() * kThroatScale / 100.0f;
}

int DeepFit::RemoveMadeFiles()
{
	int             n = 0;
	std::error_code ec;
	for (const char* d : { "Data\\meshes\\DeepFit\\Beards", "Data\\meshes\\DeepFit\\Guards", "Data\\meshes\\DeepFit\\Generated" }) {
		const auto r = std::filesystem::remove_all(d, ec);
		if (r != static_cast<std::uintmax_t>(-1))
			n += static_cast<int>(r);
	}
	for (const char* f : { kBeardIni, kStaticList, kSolidList })
		if (std::filesystem::remove(f, ec))
			++n;
	logs::info("DeepFit: removed {} file(s) and folder(s) DeepFit made - they are made again as faces are seen (restart the game first)", n);
	return n;
}

void DeepFit::LinkStaticBeards()
{
	tidyList(kBeardIni, true);     // 1.2.16c
	tidyList(kStaticList, false);
	tidyList(kSolidList, false);
	std::ifstream in(kStaticList);
	std::string   line;
	int           n = 0;
	auto*         dh = TESDataHandler::GetSingleton();
	while (dh && std::getline(in, line)) {
		while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
			line.pop_back();
		const auto eq = line.find('='), bar = line.find('|');
		if (eq == std::string::npos || bar == std::string::npos || bar > eq)
			continue;
		const std::string rel = line.substr(eq + 1);
		BGSHeadPart*      hp = nullptr;
		try {
			hp = dh->LookupForm<BGSHeadPart>(static_cast<FormID>(std::stoul(line.substr(bar + 1, eq - bar - 1), nullptr, 16)), line.substr(0, bar));
		} catch (...) {
		}
		std::error_code ec;
		if (!hp || !std::filesystem::exists(std::filesystem::path("Data\\meshes") / rel, ec))
			continue;
		const char* own = hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].GetModel();
		if (own && *own)
			continue;   // it has one of its own now
		hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].SetModel(rel.c_str());
		++n;
	}
	if (n)
		logs::info("DeepFit: beards - {} static beard part(s) / guarded parts with no .tri of their own given their expression files", n);   // (1.2.16c: guards too)
	// 0.6.9l: solid parts with their own expression file: given DeepFit's solid one
	std::ifstream sin(kSolidList);
	int           ns = 0;
	while (dh && std::getline(sin, line)) {
		while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
			line.pop_back();
		const auto eq = line.find('='), bar = line.find('|'), bar2 = line.rfind('|');
		if (eq == std::string::npos || bar == std::string::npos || bar > eq || bar2 <= eq)
			continue;
		const std::string rel = line.substr(eq + 1, bar2 - eq - 1);
		BGSHeadPart*      hp = nullptr;
		try {
			hp = dh->LookupForm<BGSHeadPart>(static_cast<FormID>(std::stoul(line.substr(bar + 1, eq - bar - 1), nullptr, 16)), line.substr(0, bar));
		} catch (...) {
		}
		std::error_code ec;
		if (!hp || !std::filesystem::exists(std::filesystem::path("Data\\meshes") / rel, ec) || !Config::get().beardFollow)
			continue;
		hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].SetModel(rel.c_str());
		++ns;
	}
	if (ns)
		logs::info("DeepFit: beards - {} solid beard part(s) given their solid expression files", ns);
}

std::string DeepFit::MawText()
{
	std::lock_guard lk(g_mawLock);
	return g_mawText;
}

void DeepFit::RequestPlayerRefresh() { g_refreshPlayer = true; }

void DeepFit::RequestHeadReload() { g_reloadHeads = true; }
void DeepFit::RequestHphScan(bool a_add)
{
	g_hphScanning = true;   // (shown at once; the scan itself runs next frame)
	g_hphScanAdd = a_add;
	g_hphScan = true;
}
bool DeepFit::HphScanning() { return g_hphScanning; }

// 1.2.4: does this head's .tri have the same vertices as one of these (High Poly Head's)? The same count (the rig's
// morphs only need the same vertex order), and after the offset most of them share (a .tri can sit away from its mesh -
// KL's sits 120 units lower) nearly all close by: High Poly Head's own .tri files differ that much between versions (its
// UV Stretch Fix's female head sits up to a unit from the original's), and a copy may have its lips nudged. The best
// (closest) match, or -1
int DeepFit::TriMatch(const std::string& a_headTri, const std::vector<std::string>& a_refTris)
{
	static std::unordered_map<std::string, std::vector<NiPoint3>> refs;   // (game thread only)
	const std::vector<NiPoint3> head = triBase(a_headTri);
	if (head.empty())
		return -1;
	int   best = -1;
	float bestMed = 1e9f;
	for (int i = 0; i < static_cast<int>(a_refTris.size()); ++i) {
		const std::string key = lowerPath(a_refTris[i]);
		auto              it = refs.find(key);
		if (it == refs.end())
			it = refs.emplace(key, triBase(key)).first;
		const auto& ref = it->second;
		if (ref.size() != head.size() || ref.empty())
			continue;
		std::vector<float> d[3];
		for (std::size_t v = 0; v < ref.size(); ++v) {
			d[0].push_back(head[v].x - ref[v].x);
			d[1].push_back(head[v].y - ref[v].y);
			d[2].push_back(head[v].z - ref[v].z);
		}
		NiPoint3 m;
		for (int k = 0; k < 3; ++k) {
			std::nth_element(d[k].begin(), d[k].begin() + d[k].size() / 2, d[k].end());
			(k == 0 ? m.x : k == 1 ? m.y : m.z) = d[k][d[k].size() / 2];
		}
		std::vector<float> dist(ref.size());
		std::size_t        within = 0;
		for (std::size_t v = 0; v < ref.size(); ++v) {
			dist[v] = (head[v] - ref[v] - m).Length();
			within += dist[v] < 1.5f;
		}
		std::nth_element(dist.begin(), dist.begin() + dist.size() / 2, dist.end());
		const float med = dist[dist.size() / 2];
		if (med < 0.5f && within >= ref.size() * 9 / 10 && med < bestMed) {
			best = i;
			bestMed = med;
		}
	}
	return best;
}

bool DeepFit::GameFileHas(const std::string& a_relToMeshes, const std::string& a_text)
{
	const std::vector<char> b = readGameFile(lowerPath(a_relToMeshes));
	return !a_text.empty() && std::search(b.begin(), b.end(), a_text.begin(), a_text.end()) != b.end();
}

// 1.2.11 ----------------------------------------------------------------------------------------------------------------
namespace
{
	// a .tri file: its header and geometry (rebuilt without the modifier vertices), and its morphs (all, or those named)
	bool readTriFullDisk(const std::string& rel, TriFull& t, const std::vector<std::string>* only);
	// z99c: a .tri read once and kept (it was read from disk again each time the shaft came back to his lips and his face was
	// read for the wrap - a few ms each time). Kept by file and the shapes asked for; the files never change while the game runs
	bool readTriFull(const std::string& rel, TriFull& t, const std::vector<std::string>* only)
	{
		static std::mutex                                                     mx;
		static std::unordered_map<std::string, std::shared_ptr<const TriFull>> cache;
		std::string key = lowerPath(rel) + "|";
		if (only) { key += std::to_string(only->size()); for (auto& o : *only) key += "|" + o; } else key += "*";
		{
			std::lock_guard lk(mx);
			if (auto it = cache.find(key); it != cache.end()) {
				if (!it->second) return false;
				t = *it->second;
				return true;
			}
		}
		TriFull     fresh;
		const bool  ok = readTriFullDisk(rel, fresh, only);
		std::lock_guard lk(mx);
		if (cache.size() > 64) cache.clear();   // (heads come and go - kept from growing without end)
		cache[key] = ok ? std::make_shared<const TriFull>(fresh) : nullptr;
		if (ok) t = std::move(fresh);
		return ok;
	}
	bool readTriFullDisk(const std::string& rel, TriFull& t, const std::vector<std::string>* only)
	{
		const std::vector<char> b = readGameFile(lowerPath(rel));
		if (b.size() < 64 || std::memcmp(b.data(), "FRTRI003", 8) != 0)
			return false;
		auto i32 = [&](std::size_t o) { std::int32_t v = 0; std::memcpy(&v, b.data() + o, 4); return v; };
		const std::int32_t nv = i32(8), nt = i32(12), nq = i32(16), nuv = i32(28), fl = i32(32), nm = i32(36), nmv = i32(44);
		if (nv <= 0 || nv > 200000 || nt < 0 || nq != 0 || nm < 0 || nm > 4000 || nmv < 0)
			return false;
		const std::size_t vEnd = 64 + static_cast<std::size_t>(nv) * 12, mvEnd = vEnd + static_cast<std::size_t>(nmv) * 12;
		const std::size_t tEnd = mvEnd + static_cast<std::size_t>(nt) * 12;
		const std::size_t uEnd = (fl & 1) ? tEnd + static_cast<std::size_t>(std::max(nuv, 0)) * 8 + static_cast<std::size_t>(nt) * 12 : tEnd;
		if (uEnd > b.size())
			return false;
		t.nv = nv;
		t.base.resize(nv);
		for (std::int32_t v = 0; v < nv; ++v) {
			float f[3];
			std::memcpy(f, b.data() + 64 + static_cast<std::size_t>(v) * 12, 12);
			t.base[v] = NiPoint3(f[0], f[1], f[2]);
		}
		t.geo.assign(b.begin(), b.begin() + vEnd);
		t.geo.insert(t.geo.end(), b.begin() + mvEnd, b.begin() + uEnd);
		const std::int32_t zero = 0;
		std::memcpy(t.geo.data() + 40, &zero, 4);   // no modifiers
		std::memcpy(t.geo.data() + 44, &zero, 4);
		std::size_t o = uEnd;
		for (std::int32_t m = 0; m < nm; ++m) {
			if (o + 4 > b.size())
				break;
			const std::int32_t l = i32(o);
			if (l <= 0 || l > 512 || o + 4 + l + 4 + static_cast<std::size_t>(nv) * 6 > b.size())
				break;
			std::string name(b.data() + o + 4, b.data() + o + 4 + l);
			while (!name.empty() && name.back() == '\0')
				name.pop_back();
			o += 4 + l;
			float k = 0.0f;
			std::memcpy(&k, b.data() + o, 4);
			o += 4;
			if (!only || std::find(only->begin(), only->end(), name) != only->end()) {
				std::vector<NiPoint3> d(nv);
				for (std::int32_t j = 0; j < nv; ++j) {
					std::int16_t q[3];
					std::memcpy(q, b.data() + o + static_cast<std::size_t>(j) * 6, 6);
					d[j] = NiPoint3(q[0] * k, q[1] * k, q[2] * k);
				}
				t.morphs.emplace_back(std::move(name), std::move(d));
			}
			o += static_cast<std::size_t>(nv) * 6;
		}
		return true;
	}
	const std::vector<NiPoint3>* triMorph(const TriFull& t, const std::string& n)
	{
		for (auto& [name, d] : t.morphs)
			if (name == n)
				return &d;
		return nullptr;
	}
	// 1.2.16: on a rigged head, how far each of his face's vertices moves with one of DeepFit's bones - the largest of that
	// bone's rig shapes (DFRig<nn><axis><P|N>) at it. Empty: no rig, or its shapes were not found.
	std::vector<float> rigScore(const Receiver& r, const std::string& bone)
	{
		std::vector<float> out;
		const auto& hs = Heads::All();
		if (r.rig.empty() || r.profile < 0 || r.profile >= static_cast<int>(hs.size()) || r.beardHead.tri.empty())
			return out;
		const auto& h = hs[r.profile];
		int         k = -1;
		for (std::size_t i = 0; i < h.rig.size(); ++i)
			if (h.rig[i].name == bone) { k = static_cast<int>(i); break; }
		if (k < 0)
			return out;
		std::vector<std::string> names;
		for (const char* ax : { "X", "Y", "Z" })
			for (const char* sg : { "P", "N" })
				names.push_back(std::format("DFRig{:02}{}{}", k, ax, sg));
		std::vector<std::string> files;
		if (!h.rigTri.empty()) files.push_back(h.rigTri);
		auto& ext = mfeeExtensions();
		if (auto it = ext.find(lowerPath(r.beardHead.tri)); it != ext.end())
			for (auto& e : it->second) files.push_back(e);
		files.push_back(r.beardHead.tri);
		for (auto& f : files) {
			TriFull t;
			if (!readTriFull(f, t, &names))
				continue;
			for (auto& n : names)
				if (const auto* d = triMorph(t, n); d && (out.empty() || d->size() == out.size())) {
					if (out.empty()) out.assign(d->size(), 0.0f);
					for (std::size_t i = 0; i < d->size(); ++i) out[i] = std::max(out[i], (*d)[i].Length());
				}
			if (!out.empty())
				break;
		}
		return out;
	}
}

bool DeepFit::TriInfo(const std::string& a_tri, int& a_verts, float a_size[3])
{
	const std::vector<NiPoint3> v = triBase(a_tri);
	if (v.empty())
		return false;
	NiPoint3 lo = v[0], hi = v[0];
	for (auto& p : v) {
		lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y); lo.z = std::min(lo.z, p.z);
		hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y); hi.z = std::max(hi.z, p.z);
	}
	a_verts = static_cast<int>(v.size());
	a_size[0] = hi.x - lo.x;
	a_size[1] = hi.y - lo.y;
	a_size[2] = hi.z - lo.z;
	return true;
}

// The head is lined up with the reference (the centres of their boxes, the mean ratio of their sizes, then moved onto the
// reference surface a few times over); each of its vertices takes the reference's morphs from its 4 nearest reference
// vertices - nearest by place AND by how far each moves when the jaw opens (the reference's PPA_JawWide against the head's
// own BigAah), so an upper lip lying close to a lower one is never given the jaw's movement
// 1.2.12: and its mouth is first bent onto the reference's (its corners - where its own Eee pulls furthest out - and the
// middles of its upper and lower lips, against the template's "Lips" points), so a mouth narrower or set further forward
// than the reference's still has its corners take the corner morphs (COR's man: the corners moved under half as far)
float DeepFit::TransferRigTri(const std::string& a_refTri, const std::string& a_headTri, const std::string& a_outRelToMeshes,
	const std::string& a_refFeature, const std::string& a_feature, const std::vector<float>& a_refLips)
{
	const auto t0 = std::chrono::steady_clock::now();
	TriFull ref, head;
	const std::vector<std::string> feat{ a_feature, "BigAah", "Aah", "Eee" };
	if (!readTriFull(a_refTri, ref, nullptr) || !readTriFull(a_headTri, head, &feat)) {
		logs::info("DeepFit: rig for {} - could not read {}", a_headTri, ref.nv ? a_headTri : a_refTri);
		return -1.0f;
	}
	const auto& R = ref.base;
	const auto& C = head.base;
	auto box = [](const std::vector<NiPoint3>& v, NiPoint3& lo, NiPoint3& hi) {
		lo = hi = v[0];
		for (auto& p : v) {
			lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y); lo.z = std::min(lo.z, p.z);
			hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y); hi.z = std::max(hi.z, p.z);
		}
	};
	NiPoint3 rlo, rhi, clo, chi;
	box(R, rlo, rhi);
	box(C, clo, chi);
	const NiPoint3 rc = (rlo + rhi) * 0.5f, cc = (clo + chi) * 0.5f;
	float s = 0.0f;
	for (int k = 0; k < 3; ++k) {
		const float rs = k == 0 ? rhi.x - rlo.x : k == 1 ? rhi.y - rlo.y : rhi.z - rlo.z;
		const float cs = k == 0 ? chi.x - clo.x : k == 1 ? chi.y - clo.y : chi.z - clo.z;
		s += cs > 1e-3f ? rs / cs / 3.0f : 1.0f / 3.0f;
	}
	std::vector<NiPoint3> A(C.size());
	for (std::size_t i = 0; i < C.size(); ++i)
		A[i] = (C[i] - cc) * s + rc;
	auto nearest = [&](const NiPoint3& p, float& d2) {
		int   best = 0;
		float bd = 1e30f;
		for (std::size_t j = 0; j < R.size(); ++j) {
			const NiPoint3 q = R[j] - p;
			const float    dd = q.x * q.x + q.y * q.y + q.z * q.z;
			if (dd < bd) { bd = dd; best = static_cast<int>(j); }
		}
		d2 = bd;
		return best;
	};
	for (int it = 0; it < 15; ++it) {   // moved onto the reference: the mean step of the nearest 80%
		std::vector<std::pair<float, NiPoint3>> st;
		for (std::size_t i = 0; i < A.size(); i += 4) {
			float      d2;
			const int  j = nearest(A[i], d2);
			st.emplace_back(d2, R[j] - A[i]);
		}
		std::sort(st.begin(), st.end(), [](auto& a, auto& b) { return a.first < b.first; });
		const std::size_t n = std::max<std::size_t>(1, st.size() * 8 / 10);
		NiPoint3 m;
		for (std::size_t q = 0; q < n; ++q) m += st[q].second;
		m = m * (1.0f / static_cast<float>(n));
		for (auto& p : A) p += m;
	}
	std::vector<float> gap;
	for (std::size_t i = 0; i < A.size(); i += 2) {
		float d2;
		nearest(A[i], d2);
		gap.push_back(std::sqrt(d2));
	}
	std::nth_element(gap.begin(), gap.begin() + gap.size() / 2, gap.end());
	const float med = gap[gap.size() / 2];
	if (med > 1.0f) {
		logs::info("DeepFit: rig for {} - its head does not line up with {} (median gap {:.2f}) - not made", a_headTri, a_refTri, med);
		return -1.0f;
	}
	// the jaw: how far each vertex moves with it, each head against its own furthest
	const auto* jr = triMorph(ref, a_refFeature);
	const std::vector<NiPoint3>* jc = nullptr;
	for (std::size_t q = 0; q < 3; ++q)
		if (!jc) jc = triMorph(head, feat[q]);
	// 1.2.12: the mouth bent onto the reference's
	bool lipsBent = false;
	float lipShift = 0.0f;
	if (const auto* ee = triMorph(head, "Eee"); ee && jc && a_refLips.size() >= 12) {
		int cl = -1, cr = -1;
		for (std::size_t i = 0; i < A.size(); ++i) {
			if (cl < 0 || (*ee)[i].x < (*ee)[cl].x) cl = static_cast<int>(i);
			if (cr < 0 || (*ee)[i].x > (*ee)[cr].x) cr = static_cast<int>(i);
		}
		float bmx = 0.0f;
		for (auto& p : *jc) bmx = std::max(bmx, p.Length());
		const NiPoint3 mid = (A[cl] + A[cr]) * 0.5f;
		int up = -1, lo = -1;
		for (std::size_t i = 0; i < A.size() && bmx > 1e-6f; ++i) {
			const NiPoint3& p = A[i];
			if (std::fabs(p.x - mid.x) >= 0.12f || std::fabs(p.z - mid.z) >= 2.5f || p.y <= mid.y - 1.0f)
				continue;
			const float b = (*jc)[i].Length() / bmx;
			if (b < 0.25f && (up < 0 || p.y > A[up].y)) up = static_cast<int>(i);
			if (b > 0.45f && (lo < 0 || p.y > A[lo].y)) lo = static_cast<int>(i);
		}
		if (cl != cr && (*ee)[cl].x < 0.0f && (*ee)[cr].x > 0.0f && up >= 0 && lo >= 0) {
			const NiPoint3 hl[4] = { A[cl], A[cr], A[up], A[lo] };
			NiPoint3 dl[4];
			for (int q = 0; q < 4; ++q) {
				dl[q] = NiPoint3(a_refLips[q * 3], a_refLips[q * 3 + 1], a_refLips[q * 3 + 2]) - hl[q];
				lipShift = std::max(lipShift, dl[q].Length());
			}
			if (lipShift <= 2.5f) {   // (further: the points were not found right - left as it was)
				for (auto& p : A) {
					float wsum = 0.0f, dmin = 1e30f;
					NiPoint3 acc;
					for (int q = 0; q < 4; ++q) {
						const float d = (p - hl[q]).Length();
						dmin = std::min(dmin, d);
						const float w = 1.0f / (d * d + 1e-4f);
						acc += dl[q] * w;
						wsum += w;
					}
					float f = std::clamp(1.0f - dmin / 3.5f, 0.0f, 1.0f);
					f = f * f * (3.0f - 2.0f * f);
					p += acc * (f / wsum);
				}
				lipsBent = true;
			}
		}
	}
	const float jawW = lipsBent ? 1.5f : 3.0f;   // (bent: the mouth's place matches - the jaw only tells the lips apart)
	auto norm01 = [jawW](const std::vector<NiPoint3>* d, std::size_t n) {
		std::vector<NiPoint3> out(n);
		if (!d) return out;
		float mx = 0.0f;
		for (auto& p : *d) mx = std::max(mx, p.Length());
		if (mx > 1e-6f)
			for (std::size_t i = 0; i < n; ++i) out[i] = (*d)[i] * (jawW / mx);
		return out;
	};
	const auto Fr = norm01(jr && jc ? jr : nullptr, R.size()), Fc = norm01(jr && jc ? jc : nullptr, C.size());
	constexpr int K = 4;
	std::vector<std::array<int, K>>   ni(C.size());
	std::vector<std::array<float, K>> nw(C.size());
	for (std::size_t i = 0; i < C.size(); ++i) {
		std::array<float, K> bd;
		bd.fill(1e30f);
		std::array<int, K> bi{};
		for (std::size_t j = 0; j < R.size(); ++j) {
			const NiPoint3 a = R[j] - A[i], f = Fr[j] - Fc[i];
			const float    dd = a.x * a.x + a.y * a.y + a.z * a.z + f.x * f.x + f.y * f.y + f.z * f.z;
			if (dd >= bd[K - 1]) continue;
			int q = K - 1;
			while (q > 0 && bd[q - 1] > dd) { bd[q] = bd[q - 1]; bi[q] = bi[q - 1]; --q; }
			bd[q] = dd;
			bi[q] = static_cast<int>(j);
		}
		float tot = 0.0f;
		for (int q = 0; q < K; ++q) {
			nw[i][q] = 1.0f / std::max(bd[q], 1e-6f);   // (squared distances: 1 / d^2)
			tot += nw[i][q];
		}
		for (int q = 0; q < K; ++q) nw[i][q] /= tot;
		ni[i] = bi;
	}
	// written: the head's own geometry (from the player's own file) and the reference's morphs, moved onto it
	std::vector<char> out = head.geo;
	float ownJaw = 0.0f;   // z72 (below)
	const std::int32_t nm = static_cast<std::int32_t>(ref.morphs.size());
	std::memcpy(out.data() + 36, &nm, 4);
	for (auto& [name, d] : ref.morphs) {
		std::vector<NiPoint3> m(C.size());
		float                 mx = 0.0f;
		for (std::size_t i = 0; i < C.size(); ++i) {
			NiPoint3 acc;
			for (int q = 0; q < K; ++q) acc += d[ni[i][q]] * nw[i][q];
			m[i] = acc * (1.0f / s);
		}
		// z72: the jaw shape itself taken from the head's own jaw-open (BigAah), at the reference's size. Carried over from the
		// reference, a head whose lips are made closed (COR's) got the reference's split only in the middle - near the corners
		// its upper and lower lips both took about half the jaw's drop, and the opening came out stepped (a shelf on the lower
		// lip, a raised middle on the upper). Its own jaw-open keeps the upper lip still and drops the lower lip evenly to its
		// corners
		if (name == a_refFeature && jc && jc->size() == C.size()) {
			double num = 0.0, den = 0.0;
			for (std::size_t i = 0; i < C.size(); ++i)
				if (m[i].Length() > 1.0f) {
					const NiPoint3& b = (*jc)[i];
					num += m[i].x * b.x + m[i].y * b.y + m[i].z * b.z;
					den += b.x * b.x + b.y * b.y + b.z * b.z;
				}
			if (den > 1e-6 && num > 0.0) {
				const float kj = static_cast<float>(num / den);
				// (the full size only across the middle of the mouth, back to the jaw-open's own at its corners and past them:
				// at 2.3x COR's corners and the ends of its long lip line opened as far as its middle, and the sides of the mouth
				// stood open beside the shaft. Its corners: where its own Eee pulls furthest out)
				float cx = 0.0f, mx0 = 0.0f;
				if (const auto* ee = triMorph(head, "Eee"); ee && ee->size() == C.size()) {
					int cl = 0, cr = 0;
					for (std::size_t i = 0; i < C.size(); ++i) {
						if ((*ee)[i].x < (*ee)[cl].x) cl = static_cast<int>(i);
						if ((*ee)[i].x > (*ee)[cr].x) cr = static_cast<int>(i);
					}
					mx0 = (C[cl].x + C[cr].x) * 0.5f;
					cx = std::fabs(C[cr].x - C[cl].x) * 0.5f;
				}
				// z74: across the middle its own jaw-open at the reference's size; towards its corners back to the reference's jaw
				// (carried over) - there both its lips go down together and the corners stay closed. Its own jaw-open there drops
				// only the lower lip, and the sides of the mouth stood open beside the shaft (z73 brought it back to 1x - still open)
				for (std::size_t i = 0; i < C.size(); ++i) {
					float t = 1.0f;
					if (cx > 0.3f) {
						t = std::clamp((1.05f * cx - std::fabs(C[i].x - mx0)) / (0.45f * cx), 0.0f, 1.0f);
						t = t * t * (3.0f - 2.0f * t);
					}
					m[i] = (*jc)[i] * (kj * t) + m[i] * (1.0f - t);
				}
				ownJaw = kj;
			}
		}
		for (std::size_t i = 0; i < C.size(); ++i)
			mx = std::max({ mx, std::fabs(m[i].x), std::fabs(m[i].y), std::fabs(m[i].z) });
		const float          k = mx > 0.0f ? mx / 32767.0f : 1e-6f;
		const std::string    nb = name + '\0';
		const std::int32_t   l = static_cast<std::int32_t>(nb.size());
		const char*          lp = reinterpret_cast<const char*>(&l);
		out.insert(out.end(), lp, lp + 4);
		out.insert(out.end(), nb.begin(), nb.end());
		const char* kp = reinterpret_cast<const char*>(&k);
		out.insert(out.end(), kp, kp + 4);
		for (auto& p : m) {
			const std::int16_t q[3] = { static_cast<std::int16_t>(std::clamp(std::lround(p.x / k), -32767L, 32767L)),
				static_cast<std::int16_t>(std::clamp(std::lround(p.y / k), -32767L, 32767L)),
				static_cast<std::int16_t>(std::clamp(std::lround(p.z / k), -32767L, 32767L)) };
			const char* qp = reinterpret_cast<const char*>(q);
			out.insert(out.end(), qp, qp + 6);
		}
	}
	const std::filesystem::path file = std::filesystem::path("Data\\meshes") / a_outRelToMeshes;
	std::error_code ec;
	std::filesystem::create_directories(file.parent_path(), ec);
	std::ofstream f(file, std::ios::binary | std::ios::trunc);
	if (!f || !f.write(out.data(), static_cast<std::streamsize>(out.size()))) {
		logs::info("DeepFit: rig for {} - could not write {}", a_headTri, file.string());
		return -1.0f;
	}
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	{   // 1.2.12: which way it was made (an older rig is made again at the game's start)
		std::ofstream v(file.string() + ".ver", std::ios::trunc);
		v << kRigTriVersion << "\n";
	}
	logs::info("DeepFit: rig for {} made from {} ({} morphs, {} vertices, lined up to {:.2f}, jaw guide {}, jaw {}, mouth {}) - {} ({} ms)", a_headTri, a_refTri, nm, C.size(), med,
		jr && jc ? "yes" : "no", ownJaw > 0.0f ? std::format("its own jaw-open x{:.2f}", ownJaw) : std::string("the reference's"), lipsBent ? std::format("bent onto the reference's (up to {:.2f})", lipShift) : std::string("as it is"), a_outRelToMeshes, ms);
	return med;
}

// 1.2.15 ------------------------------------------------------------------------------------------------------------------
namespace
{
	std::string fileNameLower(const std::string& p)
	{
		std::string s = p;
		for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		const auto sl = s.find_last_of("\\/");
		return sl == std::string::npos ? s : s.substr(sl + 1);
	}
	// the expression .tri of a head profile's face: its own (a copy) or its races' face head part whose mesh it names
	std::vector<std::string> profileTris(const HeadProfile& h, std::size_t idx)
	{
		std::vector<std::string> out, other;
		if (!h.headTri.empty())
			out.push_back(h.headTri);
		// (a mesh named with its folder must match all of it - the game's malehead.nif and High Poly Head's share the name)
		auto norm = [](std::string p) {
			for (auto& c : p) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); if (c == '/') c = '\\'; }
			if (p.rfind("meshes\\", 0) == 0) p = p.substr(7);
			return p;
		};
		std::vector<std::string> want;
		for (auto& m : h.meshes)
			want.push_back(norm(m));
		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh)
			return out;
		// 1.2.16: every face head part with its mesh - first those DeepFit itself would fit with this very profile (the game's
		// MaleHeadArgonian.nif and High Poly Head's have the same name: 1.2.15 measured the game's head for High Poly Head's)
		const std::string race = h.races.empty() ? std::string() : h.races.front();
		for (auto* hp : dh->GetFormArray<RE::BGSHeadPart>()) {
			if (!hp || hp->type.get() != BGSHeadPart::HeadPartType::kFace || !hp->GetModel())
				continue;
			const std::string model = norm(hp->GetModel());
			const std::string file = fileNameLower(model);
			if (!want.empty() && std::none_of(want.begin(), want.end(), [&](const std::string& w) {
					return w.find('\\') != std::string::npos ? (model == w || (model.size() > w.size() && model.ends_with(w) && model[model.size() - w.size() - 1] == '\\')) : file == w;
				}))
				continue;
			const char* t = hp->morphs[RE::BGSHeadPart::MorphIndex::kDefaultMorph].GetModel();
			if (!t || !*t || std::find(out.begin(), out.end(), std::string(t)) != out.end() || std::find(other.begin(), other.end(), std::string(t)) != other.end())
				continue;
			const bool fem = h.sex == 1 || (h.sex == -1 && hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale));
			if (Heads::Find(race, hp->GetModel(), fem) == static_cast<int>(idx))
				out.emplace_back(t);
			else
				other.emplace_back(t);
		}
		if (out.empty())
			out = other;   // (nothing DeepFit would fit with it - the nearest there is)
		return out;
	}
	// the lip corners (where Eee pulls furthest out) and the middles of the upper / lower lip (the front-most vertex at the
	// mouth's middle that the jaw hardly moves / moves a lot) - as the rig transfer finds them (1.2.12)
	bool lipPoints(const std::vector<NiPoint3>& V, const std::vector<NiPoint3>& ee, const std::vector<NiPoint3>& jaw, int out[4])
	{
		int cl = -1, cr = -1;
		for (std::size_t i = 0; i < V.size(); ++i) {
			if (cl < 0 || ee[i].x < ee[cl].x) cl = static_cast<int>(i);
			if (cr < 0 || ee[i].x > ee[cr].x) cr = static_cast<int>(i);
		}
		if (cl < 0 || cl == cr || ee[cl].x >= 0.0f || ee[cr].x <= 0.0f)
			return false;
		float bmx = 0.0f;
		for (auto& p : jaw) bmx = std::max(bmx, p.Length());
		if (bmx <= 1e-6f)
			return false;
		const NiPoint3 mid = (V[cl] + V[cr]) * 0.5f;
		int up = -1, lo = -1;
		for (std::size_t i = 0; i < V.size(); ++i) {
			const NiPoint3& p = V[i];
			if (std::fabs(p.x - mid.x) >= 0.12f || std::fabs(p.z - mid.z) >= 2.5f || p.y <= mid.y - 1.0f)
				continue;
			const float b = jaw[i].Length() / bmx;
			if (b < 0.25f && (up < 0 || p.y > V[up].y)) up = static_cast<int>(i);
			if (b > 0.45f && (lo < 0 || p.y > V[lo].y)) lo = static_cast<int>(i);
		}
		if (up < 0 || lo < 0)
			return false;
		out[0] = cl; out[1] = cr; out[2] = up; out[3] = lo;
		return true;
	}
}

DeepFit::MouthMeasure DeepFit::MeasureHead(std::size_t a_profile)
{
	MouthMeasure m;
	const auto& all = Heads::All();
	if (a_profile >= all.size()) {
		m.why = "no such head";
		return m;
	}
	const HeadProfile& h = all[a_profile];
	const auto tris = profileTris(h, a_profile);
	if (tris.empty()) {
		m.why = "its head's .tri was not found (is the head's mod installed?)";
		return m;
	}
	static const std::vector<std::string> base{ "Eee", "BigAah" };
	static const std::vector<std::string> mouth{ "PPA_JawWide", "PPA_LipWiden", "PPA_LipStretch" };
	for (const auto& tri : tris) {
		TriFull head;
		if (!readTriFull(tri, head, &base))
			continue;
		const auto* ee = triMorph(head, "Eee");
		const auto* aah = triMorph(head, "BigAah");
		if (!ee || !aah)
			continue;
		int lp[4];
		if (!lipPoints(head.base, *ee, *aah, lp))
			continue;
		// its mouth morphs: in its rig .tri, an MFEE extension of it, or its own .tri
		std::vector<std::string> files;
		if (!h.rigTri.empty())
			files.push_back(h.rigTri);
		auto& ext = mfeeExtensions();
		if (auto it = ext.find(lowerPath(tri)); it != ext.end())
			for (auto& e : it->second) files.push_back(e);
		files.push_back(tri);
		const std::vector<NiPoint3>* jw = nullptr, *wd = nullptr, *st = nullptr;
		std::vector<TriFull> keep;
		keep.reserve(files.size());
		for (auto& f : files) {
			TriFull t;
			if (!readTriFull(f, t, &mouth) || t.nv != head.nv)
				continue;
			keep.push_back(std::move(t));
			if (!jw) jw = triMorph(keep.back(), "PPA_JawWide");
			if (!wd) wd = triMorph(keep.back(), "PPA_LipWiden");
			if (!st) st = triMorph(keep.back(), "PPA_LipStretch");
		}
		if (!jw) {
			m.why = "its head has no PPA_JawWide shape (DeepFit cannot measure its mouth)";
			continue;
		}
		const int cl = lp[0], cr = lp[1], up = lp[2], lo = lp[3];
		m.tri = tri;
		m.jaw = (*jw)[up].z - (*jw)[lo].z;
		m.widen = wd ? (std::fabs((*wd)[cl].x) + std::fabs((*wd)[cr].x)) * 0.5f : 0.0f;
		m.stretch = st ? ((*st)[cl].Length() + (*st)[cr].Length()) * 0.5f : 0.0f;
		m.span = (head.base[cl] - head.base[cr]).Length();
		// a rigged head: its corner rig morph's peak against its bone's move (Units at 100)
		if (!h.rig.empty() && !h.rigTri.empty()) {
			for (std::size_t k = 0; k < h.rig.size(); ++k) {
				if (h.rig[k].name.find("Corner") == std::string::npos)
					continue;
				char nm[16];
				std::snprintf(nm, sizeof(nm), "DFRig%02dXP", static_cast<int>(k));
				const std::vector<std::string> one{ nm };
				TriFull r;
				if (readTriFull(h.rigTri, r, &one))
					if (const auto* d = triMorph(r, nm)) {
						float pk = 0.0f;
						for (auto& p : *d) pk = std::max(pk, p.Length());
						m.cornerRig = std::max(m.cornerRig, pk / std::max(h.rigUnits, 0.1f));
					}
			}
		}
		m.ok = m.jaw > 0.1f;
		if (!m.ok)
			m.why = "its jaw shape does not open the lips";
		return m;
	}
	if (m.why.empty())
		m.why = "its head's .tri has no Eee / BigAah shapes to find the lips with";
	return m;
}

namespace
{
	// 1.2.16: his mouth measured at the given vertices (upper, lower, corner, corner - found from his bones) in his .tri files
	DeepFit::MouthMeasure measureAt(const std::string& tri, const HeadProfile& h, const int lm[4])
	{
		DeepFit::MouthMeasure m;
		m.tri = tri;
		static const std::vector<std::string> mouth{ "PPA_JawWide", "PPA_LipWiden", "PPA_LipStretch" };
		TriFull head;
		static const std::vector<std::string> none;
		if (!readTriFull(tri, head, &none)) {
			m.why = "his head's .tri (" + tri + ") could not be read";
			return m;
		}
		for (int q = 0; q < 4; ++q)
			if (lm[q] < 0 || lm[q] >= head.nv) {
				m.why = "his face mesh and its .tri do not match";
				return m;
			}
		std::vector<std::string> files;
		if (!h.rigTri.empty()) files.push_back(h.rigTri);
		auto& ext = mfeeExtensions();
		if (auto it = ext.find(lowerPath(tri)); it != ext.end())
			for (auto& e : it->second) files.push_back(e);
		files.push_back(tri);
		std::vector<TriFull> keep;
		keep.reserve(files.size());
		const std::vector<NiPoint3>* jw = nullptr, *wd = nullptr, *st = nullptr;
		for (auto& f : files) {
			TriFull t;
			if (!readTriFull(f, t, &mouth) || t.nv != head.nv)
				continue;
			keep.push_back(std::move(t));
			if (!jw) jw = triMorph(keep.back(), "PPA_JawWide");
			if (!wd) wd = triMorph(keep.back(), "PPA_LipWiden");
			if (!st) st = triMorph(keep.back(), "PPA_LipStretch");
		}
		if (!jw) {
			m.why = "his head has no PPA_JawWide shape (DeepFit cannot measure its mouth)";
			return m;
		}
		const int up = lm[0], lo = lm[1], cl = lm[2], cr = lm[3];
		m.jaw = (*jw)[up].z - (*jw)[lo].z;
		m.widen = wd ? (std::fabs((*wd)[cl].x) + std::fabs((*wd)[cr].x)) * 0.5f : 0.0f;
		m.stretch = st ? ((*st)[cl].Length() + (*st)[cr].Length()) * 0.5f : 0.0f;
		m.span = (head.base[cl] - head.base[cr]).Length();
		if (!h.rig.empty() && !h.rigTri.empty())
			for (std::size_t k = 0; k < h.rig.size(); ++k) {
				if (h.rig[k].name.find("Corner") == std::string::npos)
					continue;
				char nm[16];
				std::snprintf(nm, sizeof(nm), "DFRig%02dXP", static_cast<int>(k));
				const std::vector<std::string> one{ nm };
				TriFull r;
				if (readTriFull(h.rigTri, r, &one))
					if (const auto* d = triMorph(r, nm)) {
						float pk = 0.0f;
						for (auto& p : *d) pk = std::max(pk, p.Length());
						m.cornerRig = std::max(m.cornerRig, pk / std::max(h.rigUnits, 0.1f));
					}
			}
		m.ok = m.jaw > 1.0f;   // (1.2.16: every head DeepFit knows opens 3-5 units - under 1, his lip points were not his lips)
		if (!m.ok)
			m.why = std::format("his jaw shape opens his lips only {:.2f} units at the points found - they are not where his lips meet (nothing changed)", m.jaw);
		return m;
	}

	// 1.2.16: "Corners pulled forward (snouts)" - a snout's lip corners sit far back along the jaw and the PPA shapes barely
	// reach them. DeepFit makes his face a shape of its own, DF_CornerPull, on this PC from his own face: the skin round each
	// corner (found at his corner bones) drawn 1 unit forward towards the front of his lips at 100, fading out over a third of
	// the way. Handed to MFEE like the guard shapes; driven by how far his corners are meant to close in.
	void makeCornerPull(Receiver& r, Actor* act)
	{
		if (!act || r.cornerPullTried || r.beardHead.tri.empty() || !r.beardHead.geo || cfgOf(r).cornerPull <= 0.0f || g_clock < r.lipShapesNext)
			return;
		// 1.2.16z: every head now, not only snouts - on a human mouth it draws the corners in along the lips towards their
		// front, so the mouth closes round the shaft in an O instead of a pointed oval (the slider is 0 unless set)
		r.cornerPullTried = true;
		static std::unordered_set<std::string> done;
		const std::string tri = lowerPath(r.beardHead.tri);
		int lm[4];
		if (!stableLandmarks(r, tri, lm)) {
			if (Config::get().debugLog)
				logs::info("DeepFit: corner pull - his lip bones were not found on his face ({}) - not made{}", tri, r.lipShapesTries < 10 ? " yet (tried again in a few seconds)" : "");
			if (r.lipShapesTries < 10)   // 1.2.16z: his face read while the game rebuilt it (no skin on the bones yet) - not given up
				r.cornerPullTried = false;
			return;
		}
		if (!done.insert(tri).second)
			return;
		TriFull t;
		static const std::vector<std::string> none;
		if (!readTriFull(tri, t, &none) || t.nv <= 0)
			return;
		for (int q = 0; q < 4; ++q)
			if (lm[q] >= t.nv)
				return;
		const NiPoint3 front = (t.base[lm[0]] + t.base[lm[1]]) * 0.5f;
		std::vector<NiPoint3> d(static_cast<std::size_t>(t.nv));
		for (int side = 2; side <= 3; ++side) {
			const NiPoint3 c = t.base[lm[side]];
			const NiPoint3 to = front - c;
			const float    reach = to.Length();
			if (reach < 1.0f)
				continue;
			const NiPoint3 dir = to * (1.0f / reach);
			const float    R = std::max(reach * 0.35f, 1.0f);
			for (int v = 0; v < t.nv; ++v) {
				float w = 1.0f - (t.base[v] - c).Length() / R;
				if (w <= 0.0f)
					continue;
				w = w * w * (3.0f - 2.0f * w);
				d[v] += dir * w;
			}
		}
		float mx = 0.0f;
		for (auto& p : d)
			mx = std::max({ mx, std::fabs(p.x), std::fabs(p.y), std::fabs(p.z) });
		if (mx < 1e-4f)
			return;
		std::vector<char>  out = t.geo;
		const std::int32_t nm = 1;
		std::memcpy(out.data() + 36, &nm, 4);
		const std::string  nb = std::string("DF_CornerPull") + '\0';
		const std::int32_t l = static_cast<std::int32_t>(nb.size());
		out.insert(out.end(), reinterpret_cast<const char*>(&l), reinterpret_cast<const char*>(&l) + 4);
		out.insert(out.end(), nb.begin(), nb.end());
		const float k = mx / 32767.0f;
		out.insert(out.end(), reinterpret_cast<const char*>(&k), reinterpret_cast<const char*>(&k) + 4);
		for (auto& p : d)
			for (float c : { p.x, p.y, p.z }) {
				const std::int16_t q = static_cast<std::int16_t>(std::lround(std::clamp(c / k, -32767.0f, 32767.0f)));
				out.insert(out.end(), reinterpret_cast<const char*>(&q), reinterpret_cast<const char*>(&q) + 2);
			}
		std::string safe = tri;
		for (auto& ch : safe)
			if (ch == '\\' || ch == '/' || ch == ' ' || ch == ',' || ch == ':')
				ch = '_';
		const std::string ext = "DeepFit\\Generated\\CornerPull\\" + safe;
		{
			const std::filesystem::path file = std::filesystem::path("Data\\meshes") / ext;
			std::error_code ec;
			std::filesystem::create_directories(file.parent_path(), ec);
			std::ofstream f(file, std::ios::binary | std::ios::trunc);
			if (!f || !f.write(out.data(), static_cast<std::streamsize>(out.size())))
				return;
		}
		beardIniLine(tri, ext, true);
		const bool atStart = beardsAtStart().contains(tri);
		if (!atStart)
			mfeeRegister(tri, ext, act);
		logs::info("DeepFit: corner pull - made for {} ({} - corners {} and {}, {:.1f} units from the front of his lips){}", nameOf(act), tri, lm[2], lm[3],
			(t.base[lm[2]] - front).Length(), atStart ? "" : " - handed to MFEE now");
	}

	// 1.2.16: his lips' own reaction to a thicker part (a knot, a flared head, a ridge) passing them - three shapes DeepFit makes
	// for his face on this PC, from his own face, the first time he is in a scene: DF_LipBulge (the ring of his lips pushed out
	// from the mouth and a little forward, most at the middle of each lip), DF_LipRollOut / DF_LipRollIn (their edges turned
	// out and forward / tucked in and back). 1 unit at 100. Shapes, not bones: rigged heads (COR...) take them as well.
	// 1.2.16d: the lip shapes' own version - raised whenever how they are made changes, so files made by an older DeepFit
	// are made again at the game's start (from the lip points kept beside each file), before MFEE reads them. Before
	// this a changed shape only showed from the second game start after an update (made in the first, loaded in the next).
	constexpr int kLipShapesVersion = 9;   // (7: each lip's shapes kept to that lip; 8: the upper lip's fullness made for 4 units)
	// (6:   // (6: the lips' own up / forward from the texture)
	// (5:   // 1.2.16e (5: the lips' red found from the corners)
	// (4:   // 1.2.16e: fullness follows the lips' red, press not lifting the lower lip's middle
	const char*   kLipShapesDir = "Data\\meshes\\DeepFit\\Generated\\LipShapes";
	std::string lipShapesName(const std::string& tri)
	{
		std::string safe = tri;
		for (auto& ch : safe)
			if (ch == '\\' || ch == '/' || ch == ' ' || ch == ',' || ch == ':')
				ch = '_';
		return safe;
	}
	// the lip points (and version) a head's lip shapes were made from: <file>.lm beside them
	bool readLipPoints(const std::filesystem::path& lmFile, int& version, std::string& tri, int lm[4], int* nvOut = nullptr)
	{
		if (nvOut)
			*nvOut = 0;
		std::ifstream in(lmFile);
		if (!in)
			return false;
		std::string line;
		bool        gotTri = false, gotLm = false;
		version = 0;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			if (line.rfind("v=", 0) == 0)
				version = std::atoi(line.c_str() + 2);
			else if (line.rfind("tri=", 0) == 0) {
				tri = line.substr(4);
				gotTri = !tri.empty();
			} else if (line.rfind("lm=", 0) == 0)
				gotLm = std::sscanf(line.c_str() + 3, "%d,%d,%d,%d", &lm[0], &lm[1], &lm[2], &lm[3]) == 4;
			else if (line.rfind("n=", 0) == 0 && nvOut)   // (the face's vertex count they were found on)
				*nvOut = std::atoi(line.c_str() + 2);
		}
		return gotTri && gotLm;
	}

	// 1.2.16 (z31): his lip points, kept as they were first found for a face. Found again from his lip bones, they came out
	// wrong once - his face read while the game rebuilt it (his maw put on: "0 vertices on DeepFit's bones") - and his lip
	// shapes were made again from them and his ring could not find his lips at all ("0 / 0 points - not made"): the inside of
	// his mouth went back to the old fitting. The points saved beside his lip shapes (or his ring) win; they are only found
	// from his bones when nothing is saved for that face yet.
	// (1.2.16: and only for the face they were found on - the same path with another mesh behind it (High Poly COTR's 12,206
	// vertices over COR's 3,127) kept the old numbers: his lip corners were points on his cheek and his mouth tore apart.
	// Saved with the vertex count since; older files are trusted only while each point is within this face's count.)
	bool savedLipPoints(const std::string& tri, int out[4], int faceNv = 0, int* savedNvOut = nullptr)
	{
		for (const char* dir : { "LipShapes", "LipRings" }) {
			int         v = 0, old[4]{}, savedNv = 0;
			std::string t;
			const auto  f = std::filesystem::path("Data\\meshes") / (std::string("DeepFit\\Generated\\") + dir + "\\" + lipShapesName(tri) + ".lm");
			std::error_code ec;
			if (std::filesystem::exists(f, ec) && readLipPoints(f, v, t, old, &savedNv) && lowerPath(t) == tri && old[0] >= 0 && old[1] >= 0 && old[2] >= 0 && old[3] >= 0) {
				if (faceNv > 0 && ((savedNv > 0 && savedNv != faceNv) || old[0] >= faceNv || old[1] >= faceNv || old[2] >= faceNv || old[3] >= faceNv)) {
					static std::unordered_set<std::string> toldNv;
					if (toldNv.insert(tri + dir).second)
						logs::info("DeepFit: lip points - {}: the ones saved in {} were found on a face of {} vertices, this one has {} - found again", tri, dir, savedNv ? std::to_string(savedNv) : std::string("another count"), faceNv);
					continue;
				}
				for (int q = 0; q < 4; ++q) out[q] = old[q];
				if (savedNvOut)
					*savedNvOut = savedNv;
				return true;
			}
		}
		return false;
	}

	bool stableLandmarks(Receiver& r, const std::string& tri, int lm[4])
	{
		int        now[4]{}, saved[4]{};
		const bool found = boneLandmarks(r, now);
		int        faceNv = 0;   // 1.2.16: his face's vertex count (saved points from another mesh are not used)
		{
			std::vector<NiPoint3> fv;
			if (r.beardHead.geo && dynVerts(r.beardHead.geo.get(), fv))
				faceNv = static_cast<int>(fv.size());
		}
		bool haveSaved = savedLipPoints(tri, saved, faceNv);
		if (haveSaved) {
			static std::unordered_set<std::string> told;
			if (found && (now[0] != saved[0] || now[1] != saved[1] || now[2] != saved[2] || now[3] != saved[3]) && told.insert(tri).second)
				logs::info("DeepFit: lip points - {}: read now as {},{},{},{} but saved as {},{},{},{} - the saved ones kept", tri, now[0], now[1], now[2], now[3], saved[0], saved[1], saved[2], saved[3]);
			for (int q = 0; q < 4; ++q) lm[q] = saved[q];
			return true;
		}
		if (found)
			for (int q = 0; q < 4; ++q) lm[q] = now[q];
		return found;
	}
	bool buildLipShapes(const std::string& tri, const int lm[4], std::string& extOut, float& widthOut);   // (below)
	bool buildRingShapes(const std::string& tri, const int lm[4], std::string& extOut, RingInfo& info, const std::string& rigTri, const std::string& mawTri, const NiTransform* faceToMaw = nullptr, const std::vector<float>* mawJawW = nullptr, const NiPoint3* jawNodeRest = nullptr, const std::vector<float>* mawNodeW = nullptr, const std::vector<float>* mawTeethW = nullptr);   // (below)
	// 1.2.16z: DeepFit's maw lining on him now (its .tri; "" none) - not its teeth or tongue
	std::string mawTriOf(Actor* act)
	{
		if (auto* base = act ? act->GetActorBase() : nullptr; base && base->headParts)
			for (std::uint8_t i = 0; i < base->numHeadParts; ++i)
				if (auto* hp = base->headParts[i]; hp && isMawPart(hp))
					if (const char* m = hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].GetModel(); m && *m) {
						const std::string lm2 = lowerPath(m);
						if (lm2.find("maw") != std::string::npos && lm2.find("teeth") == std::string::npos && lm2.find("tongue") == std::string::npos)
							return lm2;
					}
		return {};
	}
	// 1.2.16z: the lip ring's shapes for his face - made (or their numbers worked out again) the first time he is in a scene
	void makeRingShapes(Receiver& r, Actor* act)
	{
		// (1.2.16z: made before DeepFit's maw was put on him - an Argonian's maw went on 40 seconds into the scene, her ring was
		// made without it and the inside of her mouth never followed: made again once the maw is there)
		if (act && r.ringTried && !r.beardHead.tri.empty() && g_clock > r.ringMawCheck) {
			r.ringMawCheck = g_clock + 3.0;
			const std::string t0 = lowerPath(r.beardHead.tri);
			if (auto it = g_ringInfo.find(t0); it != g_ringInfo.end() && !it->second.mawExt.empty() && !it->second.mawWeighted && !r.mawJawW.empty()) {
				logs::info("DeepFit: lip ring - {}: the inside of his mouth's jaw weights are read now - his ring made again with them", t0);
				g_ringInfo.erase(it);
				r.ringTried = false; r.ringKey.clear(); r.ringTries = 0; r.ringNext = 0.0;
			} else if (it != g_ringInfo.end() && it->second.mawExt.empty()) {
				if (const std::string mt = mawTriOf(act); !mt.empty() && mt != it->second.mawTried) {
					logs::info("DeepFit: lip ring - {}: DeepFit's maw is on him now ({}) - his ring made again with it", t0, mt);
					g_ringInfo.erase(it);
					r.ringTried = false;
					r.ringKey.clear();
					r.ringTries = 0;
					r.ringNext = 0.0;
				}
			}
		}
		// z70: still made with the lip ring retired - the inside of his mouth's copy of his lip shapes (fullness, roll...) comes from
		// these files, and every head was tuned with them in place; the ring itself never runs (ringSolve: RingOn is always off)
		if (!act || r.ringTried || r.beardHead.tri.empty() || !r.beardHead.geo || g_clock < r.ringNext)
			return;
		r.ringTried = true;
		const std::string tri = lowerPath(r.beardHead.tri);
		if (auto it = g_ringInfo.find(tri); it != g_ringInfo.end()) {
			if (it->second.ok) r.ringKey = tri;
			return;
		}
		// 1.2.16z: an Argonian's long snout: the ring in its snout way (see ringSolve) - the full ring drew the bony upper jaw
		// down onto the shaft and pulled the back of the mouth, 10 units long, forward round it
		// (1.2.16z: his mouth's type - a person's mouth, a muzzle (Khajiit) or a long snout (Argonian): from DeepFit's maw for his
		// face, else his head's name, else - a custom race - from his mouth's own width once it is measured: up to 4.5 units a
		// person's, up to 7 a muzzle's, past that a snout's)
		int mouthType = -1;   // 0 a person's, 1 a muzzle, 2 a snout
		{
			const int mk = mawKind(act->GetActorBase());
			if (mk == 0) mouthType = 2;
			else if (mk == 3 || mk == 4) mouthType = 1;
			else if (mk == 1 || mk == 2) mouthType = 0;
			else if (tri.find("argonian") != std::string::npos) mouthType = 2;
			else if (tri.find("khajiit") != std::string::npos) mouthType = 1;
		}
		int lm[4];
		if (!stableLandmarks(r, tri, lm)) {
			if (++r.ringTries <= 10) { r.ringTried = false; r.ringNext = g_clock + 3.0; }
			return;
		}
		RingInfo    info;
		std::string made;
		const bool  atStart = beardsAtStart().contains(tri);
		std::string rigTri;   // (his jaw shape may be in his High Poly Head rig .tri, not his face's own)
		if (r.profile >= 0 && r.profile < static_cast<int>(Heads::All().size()))
			rigTri = Heads::All()[r.profile].rigTri;
		std::string mawTri;   // (the inside of his mouth: DeepFit's maw lining - not its teeth or tongue)
		if (auto* base = act->GetActorBase(); base && base->headParts)
			for (std::uint8_t i = 0; i < base->numHeadParts && mawTri.empty(); ++i)
				if (auto* hp = base->headParts[i]; hp && isMawPart(hp))
					if (const char* m = hp->morphs[BGSHeadPart::MorphIndex::kDefaultMorph].GetModel(); m && *m) {
						const std::string lm2 = lowerPath(m);
						if (lm2.find("maw") != std::string::npos && lm2.find("teeth") == std::string::npos && lm2.find("tongue") == std::string::npos)
							mawTri = lm2;
					}
		const bool  ok = buildRingShapes(tri, lm, made, info, rigTri, mawTri, nullptr, r.mawJawW.empty() ? nullptr : &r.mawJawW, r.mawJawNodeOk ? r.mawJawNodeRest : nullptr, r.mawNodeW.empty() ? nullptr : &r.mawNodeW, r.mawTeethW.empty() ? nullptr : &r.mawTeethW);
		const bool byWidth = mouthType < 0;
		if (byWidth) mouthType = info.halfWidth * 2.0f > 7.0f ? 2 : info.halfWidth * 2.0f > 4.5f ? 1 : 0;
		info.snout = mouthType == 2;
		info.mawTried = mawTri;
		info.mawWeighted = !r.mawJawW.empty();
		logs::info("DeepFit: lip ring - {}: {}{}", tri, mouthType == 2 ? "a long snout - its upper jaw stays, only the front of the mouth closes round the shaft" : mouthType == 1 ? "a muzzle" : "a person's mouth",
			byWidth ? std::format(" (by its width, {:.1f})", info.halfWidth * 2.0f) : std::string());
		// (1.2.16z: only a face whose inside of the mouth has ring shapes of its own - the game's own low-poly heads have no DeepFit
		// maw: their teeth and mouth stayed put while the ring opened the lips round the shaft, and tore)
		if (ok && info.mawExt.empty()) {
			info.ok = false;
			logs::info("DeepFit: lip ring - {}: no inside of the mouth that follows the ring - fitted the old way", tri);
		}
		g_ringInfo[tri] = info;
		if (!ok || !info.ok)
			return;
		r.ringKey = tri;
		if (!info.mawExt.empty()) {   // 1.2.16z: the inside of his mouth's ring shapes - its own line, handed to MFEE now
			beardIniLine(info.mawTri, std::string(), false);
			beardIniLine(info.mawTri, info.mawExt, true);
			mfeeRegister(info.mawTri, info.mawExt, act);
		}
		// (his face's one line now the file with both - his lip shapes' and the ring's - and handed to MFEE now: the new file
		// has the lip shapes too, so whichever MFEE ends up with, nothing is lost)
		beardIniLine(tri, std::string(), false);
		beardIniLine(tri, made, true);
		mfeeRegister(tri, made, act);
		logs::info("DeepFit: lip ring - ready for {} - handed to MFEE now{}", nameOf(act), atStart ? " (if the ring does not show, it does from the next game start)" : "");
	}

	// z69: a .tri's vertex count from its header (-1 unread) - the lip shapes kept for the High Poly Head's male face had been
	// made for another face (5120 vertices, his face 3598): "has them already", and his lips went without their shapes
	int triVertCount(const std::string& rel)
	{
		std::ifstream in(std::filesystem::path("Data\\meshes") / rel, std::ios::binary);
		char          h[12]{};
		if (!in.read(h, 12) || std::memcmp(h, "FRTRI003", 8) != 0)
			return -1;
		std::int32_t n = -1;
		std::memcpy(&n, h + 8, 4);
		return n;
	}

	// (a face only in a BSA reads -1: taken as the same, or vanilla faces' shapes were made again every game)
	bool sameVertCount(const std::string& a, const std::string& b)
	{
		const int na = triVertCount(a), nb = triVertCount(b);
		return na < 0 || nb < 0 || na == nb;
	}

	void makeLipShapes(Receiver& r, Actor* act)
	{
		if (!act || r.lipShapesTried || r.beardHead.tri.empty() || !r.beardHead.geo || g_clock < r.lipShapesNext)
			return;
		r.lipShapesTried = true;
		static std::unordered_set<std::string> done;
		const std::string tri = lowerPath(r.beardHead.tri);
		int lm[4];
		if (!stableLandmarks(r, tri, lm)) {
			if (Config::get().debugLog)
				logs::info("DeepFit: lip shapes - his lip bones were not found on his face ({}) - not made{}", tri, r.lipShapesTries < 10 ? " yet (tried again in a few seconds)" : "");
			// 1.2.16z: his face read while the game rebuilt it (the scene undressing him: "0 vertices on DeepFit's bones") - tried
			// once and given up, he went the whole session without the lip shapes. Tried again every 3 s, up to ten times
			if (++r.lipShapesTries <= 10) {
				r.lipShapesTried = false;
				r.lipShapesNext = g_clock + 3.0;
			}
			return;
		}
		if (!done.insert(tri).second)
			return;
		const std::string ext = "DeepFit\\Generated\\LipShapes\\" + lipShapesName(tri);
		const bool        atStart = beardsAtStart().contains(tri);
		{   // 1.2.16d: already made by this version from the same lip points - nothing to do
			int         v = 0, old[4];
			std::string t;
			std::error_code ec;
			if (atStart && std::filesystem::exists(std::filesystem::path("Data\\meshes") / ext, ec) &&
				readLipPoints(std::filesystem::path("Data\\meshes") / (ext + ".lm"), v, t, old) && v == kLipShapesVersion &&
				old[0] == lm[0] && old[1] == lm[1] && old[2] == lm[2] && old[3] == lm[3] && sameVertCount(ext, tri)) {
				if (Config::get().debugLog)
					logs::info("DeepFit: lip shapes - {} has them already ({})", nameOf(act), tri);
				return;
			}
		}
		std::string made;
		float       width = 0.0f;
		if (!buildLipShapes(tri, lm, made, width))
			return;
		beardIniLine(tri, made, true);
		if (!atStart)
			mfeeRegister(tri, made, act);
		logs::info("DeepFit: lip shapes - made for {} ({}, mouth {:.1f} wide){}", nameOf(act), tri, width,
			atStart ? " - they show from the next game start" : " - handed to MFEE now");
	}

	// the lip shapes for one head's .tri from its lip points (upper / lower lip middle, left / right corner): written to
	// meshes\DeepFit\Generated\LipShapes\<its name>, with <its name>.lm beside it (version, .tri, lip points)
	bool buildLipShapes(const std::string& tri, const int lm[4], std::string& extOut, float& widthOut)
	{
		TriFull t;
		static const std::vector<std::string> none;
		if (!readTriFull(tri, t, &none) || t.nv <= 0)
			return false;
		for (int q = 0; q < 4; ++q)
			if (lm[q] < 0 || lm[q] >= t.nv)
				return false;
		const NiPoint3 U = t.base[lm[0]], L = t.base[lm[1]], cl = t.base[lm[2]], cr = t.base[lm[3]];
		const NiPoint3 M = (U + L) * 0.5f;
		NiPoint3       X = cr - cl;
		const float    hw = X.Length() * 0.5f;
		if (hw < 0.3f)
			return false;
		X = X * (1.0f / (2.0f * hw));
		NiPoint3 Z = U - L;
		Z = Z - X * Z.Dot(X);
		if (Z.Length() < 1e-3f) Z = NiPoint3(0, 0, 1) - X * X.z;
		Z = Z * (1.0f / Z.Length());
		NiPoint3 cen;   // (out of his mouth: away from the middle of his head)
		for (auto& v : t.base) cen += v;
		cen = cen * (1.0f / static_cast<float>(t.nv));
		if (Z.Dot(cen - M) < 0.0f)   // 1.2.16c: up = toward the middle of his head (his lip points can sit the other way round at the slit)
			Z = Z * -1.0f;
		NiPoint3 F(X.y * Z.z - X.z * Z.y, X.z * Z.x - X.x * Z.z, X.x * Z.y - X.y * Z.x);
		if (F.Dot(M - cen) < 0.0f) F = F * -1.0f;
		const float reach = std::clamp(hw * 0.45f, 0.6f, 1.6f);   // how far from the slit his lips reach
		std::vector<NiPoint3> bulge(static_cast<std::size_t>(t.nv)), out(bulge.size()), in(bulge.size());
		for (int v = 0; v < t.nv; ++v) {
			const NiPoint3 rel = t.base[v] - M;
			const float    f = rel.Dot(F), x = rel.Dot(X), z = rel.Dot(Z);
			if (f < -reach * 1.5f || f > reach || std::fabs(x) > hw * 1.1f)
				continue;
			float w = 1.0f - std::fabs(z) / reach;   // (near the slit between his lips)
			if (w <= 0.0f)
				continue;
			w = w * w * (3.0f - 2.0f * w);
			const float mid = std::sqrt(std::max(0.0f, 1.0f - (x / (hw * 1.1f)) * (x / (hw * 1.1f))));   // most at the middle
			const float back = std::clamp(1.0f + f / (reach * 1.5f), 0.0f, 1.0f);                        // less inside his mouth
			const float k = w * mid * back;
			const float side = z >= 0.0f ? 1.0f : -1.0f;   // upper lip up, lower lip down
			bulge[v] = (Z * side + F * 0.3f) * k;
			const float edge = std::clamp(1.0f - std::fabs(z) / (reach * 0.5f), 0.0f, 1.0f) * mid * back;
			out[v] = (F * 0.8f + Z * (0.3f * side)) * edge;
			in[v] = (F * -0.6f - Z * (0.2f * side)) * edge;
		}
		// 1.2.16c: the Lip shaping shapes, all from his own lips: each a band across a lip (zr: up the lip from the slit, in lip
		// heights), along most of its width, fading into his mouth, then smoothed over its neighbours in space so seams and the
		// lips' inner lining move with them (no tears)
		const float lipH = std::clamp(hw * 0.6f, 0.8f, 2.0f);
		std::vector<int> reg;
		for (int v = 0; v < t.nv; ++v)
			if ((t.base[v] - M).Length() < hw * 1.6f + 1.0f)
				reg.push_back(v);
		auto smooth = [&](std::vector<NiPoint3>& fld) {
			for (int it = 0; it < 3; ++it) {
				std::vector<NiPoint3> nf = fld;
				for (int v : reg) {
					NiPoint3 acc;
					float    ws = 0.0f;
					for (int u : reg) {
						const float d = (t.base[u] - t.base[v]).Length();
						if (d >= 0.45f)
							continue;
						const float wt = 1.0f - d / 0.45f;
						acc += fld[u] * wt;
						ws += wt;
					}
					if (ws > 0.0f)
						nf[v] = acc * (1.0f / ws);
				}
				fld = std::move(nf);
			}
		};
		// sign: +1 the upper lip, -1 the lower; peak / width: where across the lip (lip heights from the slit); dir: per unit
		auto band = [&](float sign, float peak, float width, const NiPoint3& dirIn, float units) {
			std::vector<NiPoint3> fld(bulge.size());
			NiPoint3              dir = dirIn * (units / dirIn.Length());
			for (int v = 0; v < t.nv; ++v) {
				const NiPoint3 rel = t.base[v] - M;
				const float    f = rel.Dot(F), x = rel.Dot(X), zr = sign * rel.Dot(Z) / lipH;
				if (f < -reach * 1.2f || f > reach * 1.5f || std::fabs(x) > hw * 1.05f || zr < -0.2f || zr > 1.6f)
					continue;
				const float w = std::exp(-((zr - peak) / width) * ((zr - peak) / width));
				const float mid = std::pow(std::max(0.0f, 1.0f - (x / (hw * 1.05f)) * (x / (hw * 1.05f))), 0.25f);   // (broad: most of the lip's width)
				const float bk = std::clamp(1.0f + f / (reach * 0.6f), 0.0f, 1.0f);
				fld[v] = dir * (w * mid * bk * bk);
			}
			smooth(fld);
			return fld;
		};
		// DF_UpperLipFull / DF_LowerLipFull (1.2.16d): the lip made THICKER - only its outside (the red facing out of his mouth) is
		// pushed out along its own surface, so the edge rolled into the slit and the inside stay on the shaft. (1.2.16c moved the
		// whole lip forward, which on a thin lip - the HPH male's is a single sheet - only made it longer and pulled it off the shaft.)
		std::vector<NiPoint3> vnorm(t.nv);
		{
			const std::size_t triAt = 64 + static_cast<std::size_t>(t.nv) * 12;
			std::int32_t      ntri = 0;
			std::memcpy(&ntri, t.geo.data() + 12, 4);
			if (ntri > 0 && triAt + static_cast<std::size_t>(ntri) * 12 <= t.geo.size())
				for (std::int32_t k = 0; k < ntri; ++k) {
					std::int32_t q[3];
					std::memcpy(q, t.geo.data() + triAt + static_cast<std::size_t>(k) * 12, 12);
					if (q[0] < 0 || q[1] < 0 || q[2] < 0 || q[0] >= t.nv || q[1] >= t.nv || q[2] >= t.nv)
						continue;
					const NiPoint3 a = t.base[q[1]] - t.base[q[0]], b = t.base[q[2]] - t.base[q[0]];
					const NiPoint3 fn(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
					for (int e = 0; e < 3; ++e)
						vnorm[q[e]] += fn;
				}
			float outward = 0.0f;   // (the head's winding: make the lips' normals point out of his mouth)
			for (int v : reg) {
				const float l = vnorm[v].Length();
				if (l > 1e-9f) {
					vnorm[v] = vnorm[v] * (1.0f / l);
					outward += vnorm[v].Dot(F) * ((t.base[v] - M).Dot(F) > 0.0f ? 1.0f : 0.0f);
				}
			}
			if (outward < 0.0f)
				for (int v : reg)
					vnorm[v] = vnorm[v] * -1.0f;
		}
		// 1.2.16e: where each lip's red is - from the head's texture coordinates (the red sits at the same place on every head
		// using the game's face layout: the upper lip's red 0.21, the lower's 0.36 of half the mouth's width from the slit at the
		// middle, narrowing to the corners). du: across the mouth (-1..1 corner to corner), dv: up (-) / down (+) from the slit,
		// both in half mouth-widths. Heads without them (or another layout): from the lips' shape instead
		std::vector<float> du(t.nv, 9.0f), dv(t.nv, 9.0f);
		{
			bool          uvOk = false;
			std::int32_t  hdr[10]{};
			std::memcpy(hdr, t.geo.data() + 8, 40);   // nv, ntri, nquad, -, -, nuv, flags, nmorph, nmod, nmodv
			const std::int32_t ntri = hdr[1], nquad = hdr[2], nuv = hdr[5], flags = hdr[6], nmodv = hdr[9];
			const std::size_t  uvAt = 64 + static_cast<std::size_t>(t.nv) * 12 + static_cast<std::size_t>(std::max(nmodv, 0)) * 12 +
			                         static_cast<std::size_t>(std::max(ntri, 0)) * 12 + static_cast<std::size_t>(std::max(nquad, 0)) * 16;
			const std::size_t  ttAt = uvAt + static_cast<std::size_t>(std::max(nuv, 0)) * 8;
			if ((flags & 1) && nuv > 0 && ntri > 0 && ttAt + static_cast<std::size_t>(ntri) * 12 <= t.geo.size()) {
				std::vector<float> vu(t.nv, -1.0f), vv(t.nv, -1.0f);
				const std::size_t  geoAt = 64 + static_cast<std::size_t>(t.nv) * 12 + static_cast<std::size_t>(std::max(nmodv, 0)) * 12;
				for (std::int32_t k = 0; k < ntri; ++k) {
					std::int32_t q[3], qt[3];
					std::memcpy(q, t.geo.data() + geoAt + static_cast<std::size_t>(k) * 12, 12);
					std::memcpy(qt, t.geo.data() + ttAt + static_cast<std::size_t>(k) * 12, 12);
					for (int e = 0; e < 3; ++e)
						if (q[e] >= 0 && q[e] < t.nv && qt[e] >= 0 && qt[e] < nuv) {
							float uv[2];
							std::memcpy(uv, t.geo.data() + uvAt + static_cast<std::size_t>(qt[e]) * 8, 8);
							vu[q[e]] = uv[0];
							vv[q[e]] = uv[1];
						}
				}
				bool have = true;
				for (int q = 0; q < 4; ++q) have = have && vu[lm[q]] >= 0.0f;
				const float ha = have ? 0.5f * std::fabs(vu[lm[2]] - vu[lm[3]]) : 0.0f;
				if (ha > 0.01f) {
					// (1.2.16e: from the corners - they sit on the slit. The upper / lower lip points are out on the lips' red, so
					// their middle is below the slit, and the red was read in the wrong place: the shapes came out almost flat)
					const float    um = 0.5f * (vu[lm[2]] + vu[lm[3]]), vm = 0.5f * (vv[lm[2]] + vv[lm[3]]);
					const NiPoint3 slit = (cl + cr) * 0.5f;
					float          upSide = 0.0f;
					for (int v : reg)
						if (vu[v] >= 0.0f) {
							du[v] = (vu[v] - um) / ha;
							dv[v] = (vv[v] - vm) / ha;
							const float zz = (t.base[v] - slit).Dot(Z);
							if (zz > 0.5f && std::fabs(du[v]) < 0.5f) upSide += dv[v];
						}
					if (upSide > 0.0f)   // (texture upside down: the upper lip is at -dv)
						for (int v : reg) if (dv[v] < 9.0f) dv[v] = -dv[v];
					uvOk = true;
				}
			}
			if (!uvOk)
				for (int v : reg) {
					const NiPoint3 rel = t.base[v] - M;
					du[v] = rel.Dot(X) / hw;
					dv[v] = -(t.base[v] - (cl + cr) * 0.5f).Dot(Z) / (1.2f * hw);
				}
		}
		// DF_UpperLipFull / DF_LowerLipFull (1.2.16e): the lip's RED made full - rolled out along its own surface (most at the red's
		// middle, none at the edge on the shaft) and made taller (its border and the skin past it, fading, moved away from the slit),
		// so the red covers the fuller lip and the edge stays on the shaft. (1.2.16d pushed out the skin above the lip as well:
		// a skin-coloured shelf standing off the shaft.)
		// rollK / growK: how much rolled out along the surface / made taller; fwdK: how much of the roll may go forward (1: all)
		// 1.2.16e: the lips' own up and forward for these, from the texture too (up = against the texture's v across the lips). The
		// mouth's frame above leans with the lip points - the lower one sits further forward than the upper - so its "forward"
		// pointed well up, and the lower lip's fullness pushed its middle up toward the shaft and cancelled out
		NiPoint3 Zl = Z, Fl = F;
		{
			double s[3][3]{}, r[3][3]{};   // least squares: position = c + a du + b dv, over the lips
			int    nfit = 0;
			for (int v : reg) {
				if (dv[v] > 8.0f || std::fabs(du[v]) > 0.8f || std::fabs(dv[v]) > 0.6f)
					continue;
				const double row[3] = { 1.0, du[v], dv[v] };
				const double p[3] = { t.base[v].x, t.base[v].y, t.base[v].z };
				for (int i = 0; i < 3; ++i) {
					for (int j = 0; j < 3; ++j) s[i][j] += row[i] * row[j];
					for (int c = 0; c < 3; ++c) r[i][c] += row[i] * p[c];
				}
				++nfit;
			}
			const double det = s[0][0] * (s[1][1] * s[2][2] - s[1][2] * s[2][1]) - s[0][1] * (s[1][0] * s[2][2] - s[1][2] * s[2][0]) +
			                   s[0][2] * (s[1][0] * s[2][1] - s[1][1] * s[2][0]);
			if (nfit >= 12 && std::fabs(det) > 1e-9) {
				// b (row 2 of the solution): Cramer's rule, column 2 replaced
				NiPoint3 b;
				float*   bc[3] = { &b.x, &b.y, &b.z };
				for (int c = 0; c < 3; ++c) {
					const double m0 = r[0][c], m1 = r[1][c], m2 = r[2][c];
					const double d2 = s[0][0] * (s[1][1] * m2 - m1 * s[2][1]) - s[0][1] * (s[1][0] * m2 - m1 * s[2][0]) + m0 * (s[1][0] * s[2][1] - s[1][1] * s[2][0]);
					*bc[c] = static_cast<float>(d2 / det);
				}
				NiPoint3 up = b * -1.0f;   // (dv grows down the lips)
				up = up - X * up.Dot(X);
				if (up.Length() > 1e-4f) {
					up = up * (1.0f / up.Length());
					if (up.Dot(Z) < 0.0f) up = up * -1.0f;
					NiPoint3 fw(X.y * up.z - X.z * up.y, X.z * up.x - X.x * up.z, X.x * up.y - X.y * up.x);
					if (fw.Dot(F) < 0.0f) fw = fw * -1.0f;
					Zl = up;
					Fl = fw;
				}
			}
		}
		// 1.2.16e: which lip each vertex belongs to - by the shortest way over the mesh to the upper or the lower lip point. The two
		// lips only join at the corners, so this splits them cleanly even where they touch at rest (the shapes below are smoothed
		// over neighbours in space, and the upper lip's reached the top of the lower lip: it jumped with the upper lip)
		std::vector<float> onUpper(t.nv, 0.5f);
		{
			std::vector<int> local(t.nv, -1);
			for (std::size_t i = 0; i < reg.size(); ++i) local[reg[i]] = static_cast<int>(i);
			std::vector<std::vector<std::pair<int, float>>> adj(reg.size());
			const std::size_t triAt = 64 + static_cast<std::size_t>(t.nv) * 12;
			std::int32_t      ntri = 0;
			std::memcpy(&ntri, t.geo.data() + 12, 4);
			if (ntri > 0 && triAt + static_cast<std::size_t>(ntri) * 12 <= t.geo.size())
				for (std::int32_t k = 0; k < ntri; ++k) {
					std::int32_t q[3];
					std::memcpy(q, t.geo.data() + triAt + static_cast<std::size_t>(k) * 12, 12);
					for (int e = 0; e < 3; ++e) {
						const int a = q[e], b = q[(e + 1) % 3];
						if (a < 0 || b < 0 || a >= t.nv || b >= t.nv || local[a] < 0 || local[b] < 0)
							continue;
						const float l = (t.base[a] - t.base[b]).Length();
						adj[local[a]].push_back({ local[b], l });
						adj[local[b]].push_back({ local[a], l });
					}
				}
			auto walk = [&](int seed) {
				std::vector<float> d(reg.size(), 1e9f);
				if (seed < 0 || seed >= t.nv || local[seed] < 0)
					return d;
				using QE = std::pair<float, int>;
				std::priority_queue<QE, std::vector<QE>, std::greater<QE>> pq;
				d[local[seed]] = 0.0f;
				pq.push({ 0.0f, local[seed] });
				while (!pq.empty()) {
					const auto [dd, u] = pq.top();
					pq.pop();
					if (dd > d[u]) continue;
					for (const auto& [w, l] : adj[u])
						if (dd + l < d[w]) { d[w] = dd + l; pq.push({ d[w], w }); }
				}
				return d;
			};
			const std::vector<float> dU = walk(lm[0]), dL = walk(lm[1]);
			for (std::size_t i = 0; i < reg.size(); ++i) {
				if (dU[i] > 1e8f && dL[i] > 1e8f) continue;
				// (a soft step: half and half where the two ways are within 0.3 units of each other - the corners)
				onUpper[reg[i]] = std::clamp(0.5f + (dL[i] - dU[i]) / 0.6f, 0.0f, 1.0f);
			}
		}
		auto keepSide = [&](std::vector<NiPoint3>& fld, bool upperLip) {
			for (int v = 0; v < t.nv; ++v)
				fld[v] = fld[v] * (upperLip ? onUpper[v] : 1.0f - onUpper[v]);
		};
		auto thicken = [&](float sign, float units, float h0, float hp, float rollK, float growK, float fwdK, float awayF) {
			std::vector<float> roll(t.nv, 0.0f), grow(t.nv, 0.0f);
			for (int v : reg) {
				if (dv[v] > 8.0f)
					continue;
				const NiPoint3 rel = t.base[v] - M;
				const float    ax = std::min(std::fabs(du[v]), 1.0f);
				if (std::fabs(du[v]) > 1.05f || rel.Dot(Fl) < -0.6f || rel.Length() > hw * 1.6f)
					continue;
				const float h = h0 * std::pow(std::max(1.0f - ax * ax, 0.02f), hp);
				const float sr = -dv[v] * sign / h;   // (0 at the slit, 1 at the red's border)
				if (sr <= 0.0f)
					continue;
				const float mid = std::pow(std::max(1.0f - ax * ax, 0.0f), 0.35f);
				const float front = std::clamp((vnorm[v].Dot(Fl) + 0.2f) / 0.5f, 0.0f, 1.0f);   // (not the lining in his mouth)
				if (sr < 1.6f)
					roll[v] = std::pow(std::max(std::sin(3.14159265f * std::min(sr / 1.25f, 1.0f)), 0.0f), 0.8f) * front * mid;   // (1.2.16e: sin(pi) is a hair below 0 in floats - pow of it was NaN and wiped the shapes out)
				grow[v] = std::min(sr, 1.0f) * std::exp(-std::max(sr - 1.0f, 0.0f) / 1.8f) * mid;
			}
			std::vector<NiPoint3> dir(t.nv);
			for (int v : reg)
				if (roll[v] > 0.01f) {
					dir[v] = fwdK >= 1.0f ? vnorm[v] + Fl * 0.3f : vnorm[v] - Fl * (vnorm[v].Dot(Fl) * (1.0f - fwdK));
					const float back = dir[v].Dot(Zl * sign);   // (never toward the slit - onto the shaft)
					if (back < 0.0f) dir[v] = dir[v] - Zl * (sign * back);
				}
			for (int it = 0; it < 3; ++it) {   // smoothed over neighbours in space (no creases, no tears)
				std::vector<float>    nr = roll, ng = grow;
				std::vector<NiPoint3> nd = dir;
				for (int v : reg) {
					float    ar = 0.0f, ag = 0.0f, ws = 0.0f;
					NiPoint3 dacc;
					for (int u : reg) {
						const float d = (t.base[u] - t.base[v]).Length();
						if (d >= 0.45f)
							continue;
						const float wt = 1.0f - d / 0.45f;
						ar += roll[u] * wt;
						ag += grow[u] * wt;
						dacc += dir[u] * wt;
						ws += wt;
					}
					if (ws > 0.0f) {
						nr[v] = ar / ws;
						ng[v] = ag / ws;
						nd[v] = dacc;
					}
				}
				roll = std::move(nr);
				grow = std::move(ng);
				dir = std::move(nd);
			}
			std::vector<NiPoint3> fld(bulge.size());
			const NiPoint3        away = Zl * sign + Fl * awayF;
			for (int v : reg) {
				const float l = dir[v].Length();
				const NiPoint3 n = l > 1e-6f ? dir[v] * (1.0f / l) : NiPoint3();
				fld[v] = n * (roll[v] * units * rollK) + away * (grow[v] * units * growK);
			}
			return fld;
		};
		std::vector<NiPoint3> full = thicken(1.0f, kUpperFullUnits, 0.21f, 0.3f, 0.6f, 0.5f, 1.0f, 0.35f);       // full and rolled out
		std::vector<NiPoint3> lowFull = thicken(-1.0f, kLowerFullUnits, 0.36f, 0.5f, 0.6f, 0.5f, 1.0f, 0.35f);
		std::vector<NiPoint3> thick = thicken(1.0f, kUpperFullUnits, 0.21f, 0.3f, 0.45f, 0.65f, 0.25f, 0.0f);    // thickened in place
		std::vector<NiPoint3> lowThick = thicken(-1.0f, kLowerFullUnits, 0.36f, 0.5f, 0.45f, 0.65f, 0.25f, 0.0f);
		// DF_LipPress (1.2.16e): both lips' inner edges drawn in onto the shaft - and toward the slit only out at the sides, beside
		// the shaft (1.2.16d drew the middle of the lower lip up too, into the shaft, where it should be pushed down round it)
		std::vector<NiPoint3> press(bulge.size());
		for (float sign : { 1.0f, -1.0f }) {
			std::vector<NiPoint3> fld(bulge.size());
			for (int v = 0; v < t.nv; ++v) {
				const NiPoint3 rel = t.base[v] - M;
				const float    f = rel.Dot(F), x = rel.Dot(X), zr = sign * rel.Dot(Z) / lipH;
				if (f < -reach * 1.2f || f > reach * 1.5f || std::fabs(x) > hw * 1.05f || zr < -0.2f || zr > 1.6f)
					continue;
				const float w = std::exp(-((zr - 0.1f) / 0.3f) * ((zr - 0.1f) / 0.3f));
				const float mid = std::pow(std::max(0.0f, 1.0f - (x / (hw * 1.05f)) * (x / (hw * 1.05f))), 0.25f);
				const float bk = std::clamp(1.0f + f / (reach * 0.6f), 0.0f, 1.0f);
				const float sideK = std::pow(std::clamp(std::fabs(x) / hw, 0.0f, 1.0f), 1.5f);
				fld[v] = (Z * (-0.85f * sign * sideK) - F * 0.3f) * (w * mid * bk * bk);
			}
			smooth(fld);
			keepSide(fld, sign > 0.0f);
			for (std::size_t i = 0; i < press.size(); ++i)
				press[i] += fld[i];
		}
		// DF_UpperLipDrag: the upper lip's edge drawn forward and a little down - along the shaft as it pulls back
		std::vector<NiPoint3> drag = band(1.0f, 0.15f, 0.35f, F * 0.9f - Z * 0.35f, 1.0f);
		// DF_CornerStrain: three shallow creases fanning out from each corner, out on his cheek (not inside his mouth)
		std::vector<NiPoint3> strain(bulge.size());
		for (int v = 0; v < t.nv; ++v)
			for (const NiPoint3& c : { cl, cr }) {
				const NiPoint3 rel = t.base[v] - c;
				const float    f = (t.base[v] - M).Dot(F);
				if (f < -reach * 0.3f)
					continue;
				const float out = rel.Dot(X) * (c.Dot(X) > M.Dot(X) ? 1.0f : -1.0f), up = rel.Dot(Z);
				const float rad = std::sqrt(out * out + up * up), rc = std::max(hw * 0.7f, 0.6f);
				if (out < 0.05f || rad > rc)
					continue;
				const float ang = std::atan2(up, out);                    // (-90..90 degrees round the corner, outward)
				const float ridge = std::pow(0.5f + 0.5f * std::cos(ang * 6.0f), 4.0f);   // (three creases: up-out, out, down-out)
				const float fall = (1.0f - rad / rc) * std::clamp(rad / (rc * 0.15f), 0.0f, 1.0f);
				strain[v] += F * (-0.3f * ridge * fall);
			}
		keepSide(full, true);   // 1.2.16e: each lip's own shapes move only that lip
		keepSide(thick, true);
		keepSide(drag, true);
		keepSide(lowFull, false);
		keepSide(lowThick, false);
		// 1.2.16z: the bulge and the two rolls move both lips - each point smoothed over its own lip's neighbours only. Where his
		// lips meet, points of the two lips sit side by side and some went out while the one next to them went in: his lips came
		// out spiked along their edge in a scene (a woman's High Poly Head most)
		auto sideSmooth = [&](std::vector<NiPoint3>& fld) {
			for (int it = 0; it < 2; ++it) {
				std::vector<NiPoint3> nf = fld;
				for (int v : reg) {
					if (fld[v].Length() < 1e-5f) continue;
					NiPoint3 acc;
					float    ws = 0.0f;
					for (int u : reg) {
						const float d = (t.base[u] - t.base[v]).Length();
						if (d >= 0.3f || std::fabs(onUpper[u] - onUpper[v]) > 0.5f) continue;
						const float wt = 1.0f - d / 0.3f;
						acc += fld[u] * wt;
						ws += wt;
					}
					if (ws > 0.0f) nf[v] = acc * (1.0f / ws);
				}
				fld.swap(nf);
			}
		};
		sideSmooth(bulge);
		sideSmooth(out);
		sideSmooth(in);
		std::vector<char>  buf = t.geo;
		const std::int32_t nm = 10;
		std::memcpy(buf.data() + 36, &nm, 4);
		auto add = [&](const char* name, const std::vector<NiPoint3>& d) {
			float mx = 1e-4f;
			for (auto& p : d) mx = std::max({ mx, std::fabs(p.x), std::fabs(p.y), std::fabs(p.z) });
			const std::string  nb = std::string(name) + '\0';
			const std::int32_t l = static_cast<std::int32_t>(nb.size());
			buf.insert(buf.end(), reinterpret_cast<const char*>(&l), reinterpret_cast<const char*>(&l) + 4);
			buf.insert(buf.end(), nb.begin(), nb.end());
			const float k = mx / 32767.0f;
			buf.insert(buf.end(), reinterpret_cast<const char*>(&k), reinterpret_cast<const char*>(&k) + 4);
			for (auto& p : d)
				for (float c : { p.x, p.y, p.z }) {
					const std::int16_t q = static_cast<std::int16_t>(std::lround(std::clamp(c / k, -32767.0f, 32767.0f)));
					buf.insert(buf.end(), reinterpret_cast<const char*>(&q), reinterpret_cast<const char*>(&q) + 2);
				}
		};
		add("DF_LipBulge", bulge);
		add("DF_LipRollOut", out);
		add("DF_LipRollIn", in);
		add("DF_UpperLipFull", full);   // 1.2.16c
		add("DF_LowerLipFull", lowFull);
		add("DF_LipPress", press);
		add("DF_UpperLipDrag", drag);
		add("DF_CornerStrain", strain);
		add("DF_UpperLipThick", thick);   // 1.2.16e
		add("DF_LowerLipThick", lowThick);
		const std::string ext = "DeepFit\\Generated\\LipShapes\\" + lipShapesName(tri);
		{
			const std::filesystem::path file = std::filesystem::path("Data\\meshes") / ext;
			std::error_code ec;
			std::filesystem::create_directories(file.parent_path(), ec);
			std::ofstream f(file, std::ios::binary | std::ios::trunc);
			if (!f || !f.write(buf.data(), static_cast<std::streamsize>(buf.size())))
				return false;
			std::ofstream m(std::filesystem::path("Data\\meshes") / (ext + ".lm"), std::ios::trunc);
			m << "v=" << kLipShapesVersion << "\ntri=" << tri << "\nlm=" << lm[0] << "," << lm[1] << "," << lm[2] << "," << lm[3] << "\nn=" << t.nv << "\n";
		}
		extOut = ext;
		widthOut = hw * 2.0f;
		return true;
	}

	// ===================================================================================================================
	// 1.2.16z: the lip ring - shapes DeepFit makes for his face on this PC (like the lip shapes), from his own face, so his
	// lips can be laid onto the shaft's outline all the way round: K points round the edge of his lips (the open edge his
	// mouth's inside joins), each with a shape across his mouth (X) and one up and down (Z), at two reaches (N: the lip
	// itself, 1 unit at 100; F: the skin round it as well, for the big moves, 4 units at 100). Each edge point is shared by
	// its two nearest ring points; each vertex of his face follows the edge points nearest it along his skin (never across
	// the lips where they meet - the upper and lower lip stay apart). Then his cheeks (DF_RingCheek<a><d>: pushed out from
	// the shaft's line, 8 ways round it at 3 depths behind his lips, 1 unit at 100), his lips turned out (DF_RingRollU/L),
	// pushed forward (DF_RingFwd) and his lower lip pressed down under his tongue (DF_RingTongueLip).
	// ===================================================================================================================
	constexpr int   kRingVersion = 2;   // (z66: + DF_RingBack)
	const char*     kRingDir = "Data\\meshes\\DeepFit\\Generated\\RingShapes";

	float yMaxAll(const TriFull& t) { float m = -1e9f; for (int i = 0; i < t.nv; ++i) m = std::max(m, t.base[i].y); return m; }

	bool buildRingShapes(const std::string& tri, const int lm[4], std::string& extOut, RingInfo& info, const std::string& rigTri, const std::string& mawTri, const NiTransform* faceToMaw, const std::vector<float>* mawJawW, const NiPoint3* jawNodeRest, const std::vector<float>* mawNodeW, const std::vector<float>* mawTeethW)
	{
		TriFull t;
		static const std::vector<std::string> none;
		if (!readTriFull(tri, t, &none) || t.nv <= 0)
			return false;
		const int nv = t.nv;
		std::int32_t nt = 0;
		std::memcpy(&nt, t.geo.data() + 12, 4);
		const std::size_t triOff = 64 + static_cast<std::size_t>(nv) * 12;
		if (nt <= 0 || t.geo.size() < triOff + static_cast<std::size_t>(nt) * 12)
			return false;
		std::vector<std::array<int, 3>> tris(static_cast<std::size_t>(nt));
		for (int i = 0; i < nt; ++i) {
			std::int32_t q[3];
			std::memcpy(q, t.geo.data() + triOff + static_cast<std::size_t>(i) * 12, 12);
			for (int c = 0; c < 3; ++c)
				if (q[c] < 0 || q[c] >= nv) return false;
			tris[i] = { q[0], q[1], q[2] };
		}
		const auto& P = t.base;
		for (int q = 0; q < 4; ++q)
			if (lm[q] < 0 || lm[q] >= nv) return false;
		// his mouth's frame (as the lip shapes find it)
		const NiPoint3 U = P[lm[0]], L = P[lm[1]], cl = P[lm[2]], cr = P[lm[3]];
		const NiPoint3 M = (U + L) * 0.5f;
		NiPoint3 X = cr - cl;
		const float hw = X.Length() * 0.5f;
		if (hw < 0.3f) return false;
		X = X * (1.0f / (2.0f * hw));
		NiPoint3 cen;
		for (auto& v : P) cen += v;
		cen = cen * (1.0f / static_cast<float>(nv));
		NiPoint3 Z = U - L;
		Z = Z - X * Z.Dot(X);
		if (Z.Length() < 1e-3f) Z = NiPoint3(0, 0, 1) - X * X.z;
		Z = Z * (1.0f / Z.Length());
		if (Z.Dot(NiPoint3(0, 0, 1)) < 0.0f) Z = Z * -1.0f;   // (up is up: the slit's lip points can sit either way round)
		NiPoint3 Y(Z.y * X.z - Z.z * X.y, Z.z * X.x - Z.x * X.z, Z.x * X.y - Z.y * X.x);
		if (Y.Dot(M - cen) < 0.0f) Y = Y * -1.0f;
		auto loc = [&](const NiPoint3& p) { const NiPoint3 d = p - M; return NiPoint3(d.Dot(X), d.Dot(Y), d.Dot(Z)); };
		// --- his jaw shape (in his face's own .tri, his High Poly Head rig's or an MFEE extension of it - the High Poly Head face
		// has none of its own): it tells his two lips apart - the upper stays, the lower goes down with it
		std::vector<std::string> sets;
		if (!rigTri.empty()) sets.push_back(rigTri);
		if (auto it = mfeeExtensions().find(lowerPath(tri)); it != mfeeExtensions().end())
			for (auto& e : it->second)
				if (lowerPath(e).find("liprings") == std::string::npos) sets.push_back(e);
		sets.push_back(tri);
		TriFull tj;
		const std::vector<NiPoint3>* jaw = nullptr;
		{
			const std::vector<std::string> want{ "PPA_JawWide" };
			for (auto& f : sets)
				if (readTriFull(f, tj, &want) && (jaw = triMorph(tj, "PPA_JawWide")) && static_cast<int>(jaw->size()) == nv)
					break;
				else
					jaw = nullptr;
		}
		if (!jaw) {   // (no jaw to open: the ring is not used for this face - the old fitting)
			logs::info("DeepFit: lip ring - {}: no jaw shape found (PPA_JawWide) - not used for this face", tri);
			return false;
		}
		std::vector<float> jz(static_cast<std::size_t>(nv));
		for (int v = 0; v < nv; ++v) jz[v] = (*jaw)[v].Dot(Z);
		// (1.2.16z: the limits that tell his two lips apart by the jaw shape, in its own size - set on a man's High Poly Head, whose
		// lips part 2.8 with it; a woman's part 4.5, the inside of her upper lip went down a unit with it and was taken for neither
		// lip: her lips' line zigzagged between the front of her upper lip and the inside, and her upper lip came out spiked)
		const float jk = std::clamp((jz[lm[0]] - jz[lm[1]]) / 2.76f, 0.7f, 1.8f);
		std::vector<NiPoint3> widCopy;   // (his widening shape, kept for the inside of his mouth below)
		// --- 1.2.16z: the edge of his lips: where his two lips meet at the front (the line his mouth opens along), found across
		// his mouth from corner to corner: at each step the upper lip's lowest front point (it stays with the jaw shape) and the
		// lower lip's point nearest it (it goes down with it). The open edge round his mouth used before is the hole into his
		// mouth, set back behind his lips and rising at its sides - laid onto the shaft, his visible lips hung inside it, his
		// lower lip came out as a V and his corners sat short of the shaft
		{
			const float xa = loc(cl).x, xb = loc(cr).x;
			constexpr int kBins = 13;
			std::vector<int> up, lo;
			std::vector<NiPoint3> LP(static_cast<std::size_t>(nv));
			for (int v = 0; v < nv; ++v) LP[v] = loc(P[v]);
			for (int i = 0; i < kBins; ++i) {
				const float xc = xa + (xb - xa) * (static_cast<float>(i) + 0.5f) / kBins;
				int   bu = -1;
				float su = -1e9f;
				for (int v = 0; v < nv; ++v) {
					const NiPoint3& q = LP[v];
					if (std::fabs(q.x - xc) > 0.16f || q.y < -1.6f || q.z > 0.9f || q.z < -0.3f || q.x * q.x + q.z * q.z > hw * hw * 1.5625f || jz[v] <= -0.8f * jk)
						continue;
					if (const float sc2 = -q.z + 0.5f * q.y; sc2 > su) { su = sc2; bu = v; }
				}
				if (bu < 0) continue;
				int   bl = -1;
				float dl = 1e9f;
				for (int v = 0; v < nv; ++v) {
					const NiPoint3& q = LP[v];
					if (std::fabs(q.x - xc) > 0.16f || q.y < -1.6f || q.z > 0.6f || q.z < -0.8f || q.x * q.x + q.z * q.z > hw * hw * 1.5625f || jz[v] >= -1.5f * jk)
						continue;
					if (const float d = (q - LP[bu]).Length(); d < dl) { dl = d; bl = v; }
				}
				if (bl < 0) continue;
				if (up.empty() || (bu != up.back() && LP[bu].x > LP[up.back()].x + 0.05f)) up.push_back(bu);
				if (lo.empty() || (bl != lo.back() && LP[bl].x > LP[lo.back()].x + 0.05f)) lo.push_back(bl);
			}
			if (up.size() < 5 || lo.size() < 3) {
				logs::info("DeepFit: lip ring - {}: the line his lips meet along was not found ({} / {} points) - not made", tri, up.size(), lo.size());
				return false;
			}
			// (his corners: the upper lip's ends, shared - the lower lip runs between them)
			std::vector<int> lo2{ up.front() };
			for (int v : lo)
				if (LP[v].x > LP[up.front()].x + 0.1f && LP[v].x < LP[up.back()].x - 0.1f) lo2.push_back(v);
			lo2.push_back(up.back());
			if (lo2.size() < 4) {
				logs::info("DeepFit: lip ring - {}: his lower lip's line was not found between his corners - not made", tri);
				return false;
			}
			auto arc = [&](const std::vector<int>& h) {
				std::vector<float> l(h.size(), 0.0f);
				for (std::size_t i = 1; i < h.size(); ++i) l[i] = l[i - 1] + (P[h[i]] - P[h[i - 1]]).Length();
				for (auto& x : l) x /= std::max(l.back(), 1e-4f);
				return l;
			};
			(void)arc;
			// (1.2.16z: each point's place round the ring by how far across his mouth it is, not by the length of the line up to it
			// - that line wiggles more on one side than the other, and the middles of his lips were laid half a unit to a side: his
			// mouth twisted round the shaft)
			const float ux0 = LP[up.front()].x, ux1 = LP[up.back()].x;
			auto across = [&](int v) { return std::clamp((LP[v].x - ux0) / std::max(ux1 - ux0, 1e-3f), 0.0f, 1.0f); };
			info.edge.clear(); info.ang.clear();
			for (std::size_t i = 0; i < up.size(); ++i) { info.edge.push_back(up[i]); info.ang.push_back(std::acos(2.0f * across(up[i]) - 1.0f)); }
			for (std::size_t i = 1; i + 1 < lo2.size(); ++i) { info.edge.push_back(lo2[i]); info.ang.push_back(2.0f * kRingPi - std::acos(2.0f * std::clamp(across(lo2[i]), 0.02f, 0.98f) - 1.0f)); }
			info.upperMid = up[up.size() / 2];
			info.lowerMid = lo2[lo2.size() / 2];
		}
		// (1.2.16z: and the open edge round his mouth - the hole into it, behind his lips - laid onto the shaft too: with the line
		// his lips meet along alone, the inside of his lips lagged behind it and hung in the opening; with both, his whole lip
		// lies on the shaft from its front to its back)
		{
			std::unordered_map<std::uint64_t, int> ecount;
			auto key = [](int a, int b) { if (a > b) std::swap(a, b); return (static_cast<std::uint64_t>(a) << 32) | static_cast<std::uint32_t>(b); };
			for (auto& tr : tris)
				for (int c = 0; c < 3; ++c) ++ecount[key(tr[c], tr[(c + 1) % 3])];
			std::unordered_map<int, std::vector<int>> badj;
			const float nearR = hw * 1.8f + 0.5f;
			for (auto& [k, n] : ecount) {
				if (n != 1) continue;
				const int a = static_cast<int>(k >> 32), b = static_cast<int>(k & 0xffffffffu);
				if ((P[a] - M).Length() > nearR || (P[b] - M).Length() > nearR) continue;
				badj[a].push_back(b); badj[b].push_back(a);
			}
			std::vector<int> best;
			std::unordered_set<int> seen;
			for (auto& [st, nb] : badj) {
				if (seen.count(st)) continue;
				std::vector<int> loop{ st }; seen.insert(st);
				int prev = -1, cur = st;
				for (;;) {
					int nx = -1;
					for (int x : badj[cur]) if (x != prev && !seen.count(x)) { nx = x; break; }
					if (nx < 0) break;
					prev = cur; cur = nx; loop.push_back(cur); seen.insert(cur);
				}
				if (loop.size() > best.size()) best = std::move(loop);
			}
			if (best.size() >= 12) {
				std::size_t iL = 0, iR = 0;
				for (std::size_t i = 0; i < best.size(); ++i)
					if (loc(P[best[i]]).x < loc(P[best[iL]]).x) iL = i;
				std::rotate(best.begin(), best.begin() + static_cast<std::ptrdiff_t>(iL), best.end());
				for (std::size_t i = 0; i < best.size(); ++i)
					if (loc(P[best[i]]).x > loc(P[best[iR]]).x) iR = i;
				std::vector<int> A(best.begin(), best.begin() + static_cast<std::ptrdiff_t>(iR) + 1), Bh(best.begin() + static_cast<std::ptrdiff_t>(iR), best.end());
				Bh.push_back(best[0]);
				std::reverse(Bh.begin(), Bh.end());
				auto meanZ = [&](const std::vector<int>& h) { float sz = 0; for (int v : h) sz += loc(P[v]).z; return sz / h.size(); };
				// (1.2.16z: which half is which by the jaw shape - the lower lip's half goes down with it. By height alone a woman's
				// closed lips, both halves at the same height, came out the wrong way round: the inside of her upper lip was laid on
				// the shaft's underside and her lower lip's on its top - her mouth didn't open, her lips spiked)
				auto meanJ = [&](const std::vector<int>& h) { float sj = 0; for (int v : h) sj += jz[v]; return sj / h.size(); };
				const bool aUp = std::fabs(meanJ(A) - meanJ(Bh)) > 0.3f ? meanJ(A) > meanJ(Bh) : meanZ(A) > meanZ(Bh);
				(void)meanZ;
				const std::vector<int>& hu = aUp ? A : Bh;
				const std::vector<int>& hl = aUp ? Bh : A;
				auto arc2 = [&](const std::vector<int>& h) {
					std::vector<float> l(h.size(), 0.0f);
					for (std::size_t i = 1; i < h.size(); ++i) l[i] = l[i - 1] + (P[h[i]] - P[h[i - 1]]).Length();
					for (auto& x : l) x /= std::max(l.back(), 1e-4f);
					return l;
				};
				(void)arc2;
				// z50: across his lips' line's own span (corner to corner), not the hole's - the hole behind his lips is narrower, and
				// its ends were laid at his corners: down at corner height at a unit and a half across, while his lips' line there
				// rode the shaft's sides - his upper lip came out a C, its sides cut straight down to his corners through the shaft
				float hx0 = loc(P[hu.front()]).x, hx1 = loc(P[hu.back()]).x;
				if (!info.edge.empty()) {
					float lx0 = 1e9f, lx1 = -1e9f;
					for (int v : info.edge) { lx0 = std::min(lx0, loc(P[v]).x); lx1 = std::max(lx1, loc(P[v]).x); }
					if (lx1 - lx0 > 0.5f) { hx0 = lx0; hx1 = lx1; }
				}
				auto across = [&](int v) { return std::clamp((loc(P[v]).x - hx0) / std::max(hx1 - hx0, 1e-3f), 0.0f, 1.0f); };
				std::unordered_set<int> have(info.edge.begin(), info.edge.end());
				for (std::size_t i = 0; i < hu.size(); ++i)
					if (have.insert(hu[i]).second) { info.edge.push_back(hu[i]); info.ang.push_back(std::acos(2.0f * across(hu[i]) - 1.0f)); }
				for (std::size_t i = 1; i + 1 < hl.size(); ++i)
					if (have.insert(hl[i]).second) { info.edge.push_back(hl[i]); info.ang.push_back(2.0f * kRingPi - std::acos(2.0f * std::clamp(across(hl[i]), 0.02f, 0.98f) - 1.0f)); }   // (never quite at a corner: still the lower lip)
			}
		}
		const int nE = static_cast<int>(info.edge.size());
		std::vector<char> isUpE(nE);
		for (int i = 0; i < nE; ++i) isUpE[i] = info.ang[i] <= kRingPi + 1e-4f;
		// --- his skin as a graph (welded where the mesh is cut along its seams - the same point twice)
		std::vector<std::vector<std::pair<int, float>>> adj(static_cast<std::size_t>(nv));
		// (1.2.16z: never across his lips - where his upper lip meets his lower one: one stays with the jaw shape, the other goes)
		auto link = [&](int a, int b) { if (std::fabs(jz[a] - jz[b]) >= 1.2f * jk) return; const float l = (P[a] - P[b]).Length(); adj[a].push_back({ b, l }); adj[b].push_back({ a, l }); };
		for (auto& tr : tris) for (int c = 0; c < 3; ++c) link(tr[c], tr[(c + 1) % 3]);
		{
			std::unordered_map<std::int64_t, std::vector<int>> grid;
			auto cell = [](const NiPoint3& p) { return (static_cast<std::int64_t>(std::floor(p.x / 0.005f)) * 73856093LL) ^ (static_cast<std::int64_t>(std::floor(p.y / 0.005f)) * 19349663LL) ^ (static_cast<std::int64_t>(std::floor(p.z / 0.005f)) * 83492791LL); };
			for (int v = 0; v < nv; ++v) grid[cell(P[v])].push_back(v);
			for (auto& [c, vs] : grid)
				for (std::size_t i = 0; i < vs.size(); ++i)
					for (std::size_t j = i + 1; j < vs.size(); ++j)
						if ((P[vs[i]] - P[vs[j]]).Length() < 0.005f) link(vs[i], vs[j]);
		}
		// --- distance along his skin from each edge vertex (up to 8 units)
		constexpr float kLim = 8.0f;
		std::vector<std::vector<float>> D(static_cast<std::size_t>(nE));
		for (int e = 0; e < nE; ++e) {
			auto& dist = D[e];
			dist.assign(static_cast<std::size_t>(nv), 1e9f);
			using QE = std::pair<float, int>;
			std::priority_queue<QE, std::vector<QE>, std::greater<QE>> pq;
			dist[info.edge[e]] = 0.0f; pq.push({ 0.0f, info.edge[e] });
			while (!pq.empty()) {
				auto [dd, v] = pq.top(); pq.pop();
				if (dd > dist[v] || dd > kLim) continue;
				for (auto& [u, l] : adj[v]) {
					const float nd = dd + l;
					if (nd < dist[u] && nd <= kLim) { dist[u] = nd; pq.push({ nd, u }); }
				}
			}
		}
		std::vector<float> dmin(static_cast<std::size_t>(nv), 1e9f), upK(static_cast<std::size_t>(nv), 0.0f);
		std::vector<std::vector<std::pair<int, float>>> wt(static_cast<std::size_t>(nv));   // each vertex: its nearest edge vertices, blended
		for (int v = 0; v < nv; ++v) {
			for (int e = 0; e < nE; ++e) dmin[v] = std::min(dmin[v], D[e][v]);
			if (dmin[v] > kLim) continue;
			float ws = 0.0f;
			for (int e = 0; e < nE; ++e) {
				const float x = (D[e][v] - dmin[v]) / 0.45f;
				if (x > 3.0f) continue;
				const float w = std::exp(-x * x);
				wt[v].push_back({ e, w }); ws += w;
			}
			for (auto& [e, w] : wt[v]) { w /= ws; if (isUpE[e]) upK[v] += w; }
		}
		// --- which ring point moves each edge vertex (its two nearest round the ring, shared)
		info.share.assign(static_cast<std::size_t>(nE) * kRingK, 0.0f);
		for (int e = 0; e < nE; ++e) {
			// (0..1 round the ring: upper lip left -> right, then lower lip right -> left)
			// (1.2.16z: the lower lip counted from his right corner (2 pi) back to his left (pi) - it ran the other way, so each
			// corner's two lips took ring points from opposite sides of his mouth and fought: pinched corners, a lopsided V)
			float s = info.ang[e] <= kRingPi ? (kRingPi - info.ang[e]) / (2.0f * kRingPi)
			                                                   : 0.5f + (2.0f * kRingPi - info.ang[e]) / (2.0f * kRingPi);
			for (int k = 0; k < kRingK; ++k) {
				float x = s - static_cast<float>(k) / kRingK;
				x = x - std::floor(x + 0.5f);
				info.share[static_cast<std::size_t>(e) * kRingK + k] = std::max(0.0f, 1.0f - std::fabs(x) * kRingK);
			}
		}
		auto sm = [](float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); };
		// --- the shapes
		std::vector<std::pair<std::string, std::vector<NiPoint3>>> shapes;
		for (int k = 0; k < kRingK; ++k)
			for (int farS = 0; farS < 2; ++farS) {
				std::vector<NiPoint3> sx(static_cast<std::size_t>(nv)), sz(static_cast<std::size_t>(nv));
				const float units = farS ? kRingFarUnits : kRingNearUnits;
				for (int v = 0; v < nv; ++v) {
					if (wt[v].empty()) continue;
					float h = 0.0f;
					for (auto& [e, w] : wt[v]) h += w * info.share[static_cast<std::size_t>(e) * kRingK + k];
					if (h <= 1e-5f) continue;
					const float reach = farS ? 6.0f : (2.0f * upK[v] + 3.2f * (1.0f - upK[v]));
					const float f = sm(1.0f - dmin[v] / reach) * h * units;
					sx[v] = X * f; sz[v] = Z * f;
				}
				// (MFEE takes 0 - 100 only: each one twice, out and back)
				std::vector<NiPoint3> nx = sx, nz = sz;
				for (auto& p : nx) p = p * -1.0f;
				for (auto& p : nz) p = p * -1.0f;
				shapes.emplace_back(std::format("DF_Ring{}X{}P", farS ? 'F' : 'N', k), std::move(sx));
				shapes.emplace_back(std::format("DF_Ring{}X{}N", farS ? 'F' : 'N', k), std::move(nx));
				shapes.emplace_back(std::format("DF_Ring{}Z{}P", farS ? 'F' : 'N', k), std::move(sz));
				shapes.emplace_back(std::format("DF_Ring{}Z{}N", farS ? 'F' : 'N', k), std::move(nz));
			}
		// his lips turned out round their own edge (upper / lower; at rest, about 30 degrees at 100) and pushed forward
		{
			std::vector<NiPoint3> ru(static_cast<std::size_t>(nv)), rl(ru.size()), fw(ru.size()), tl(ru.size()), cb(ru.size());
			for (int v = 0; v < nv; ++v) {
				if (wt[v].empty()) continue;
				NiPoint3 e;
				for (auto& [ei, w] : wt[v]) e += P[info.edge[ei]] * w;
				NiPoint3 rel = loc(e);
				NiPoint3 rad(rel.x, 0.0f, rel.z * 6.0f);   // (round the mouth: the slit stretched)
				const float rl0 = rad.Length();
				if (rl0 < 1e-4f) continue;
				rad = rad * (1.0f / rl0);
				const NiPoint3 radW = X * rad.x + Z * rad.z;
				const NiPoint3 tan(Y.y * radW.z - Y.z * radW.y, Y.z * radW.x - Y.x * radW.z, Y.x * radW.y - Y.y * radW.x);
				const float a = 0.52f * sm(1.0f - (dmin[v] - 0.25f) / 1.35f);
				const NiPoint3 d = P[v] - e;
				auto rot = [&](float s) {
					const float c = std::cos(s * a), sn = std::sin(s * a);
					const NiPoint3 cr2(tan.y * d.z - tan.z * d.y, tan.z * d.x - tan.x * d.z, tan.x * d.y - tan.y * d.x);
					return d * c + cr2 * sn + tan * (tan.Dot(d) * (1.0f - c)) - d;
				};
				const NiPoint3 r1 = rot(1.0f), r2 = rot(-1.0f);
				const NiPoint3 r = (r1.Dot(radW) + r1.Dot(Y) >= r2.Dot(radW) + r2.Dot(Y)) ? r1 : r2;
				ru[v] = r * upK[v];
				rl[v] = r * (1.0f - upK[v]);
				// (1.2.16z: his upper lip also drawn a little down onto the shaft as it comes forward - pushed straight forward it stood
				// out over the shaft like a beak)
				fw[v] = (Y - Z * (0.35f * upK[v])) * sm(1.0f - dmin[v] / (2.0f * upK[v] + 3.2f * (1.0f - upK[v])));
				const float mid = std::exp(-(loc(P[v]).x / (0.55f * hw)) * (loc(P[v]).x / (0.55f * hw)));
				tl[v] = (Z * -1.0f + Y * 0.22f) * ((1.0f - upK[v]) * mid * sm(1.0f - dmin[v] / 1.8f));
				// z66: his lip corners (and the sides of his lips) drawn back into his face - moved straight down and in by the ring
				// they stayed as far forward as at rest while his face curves back below them: a duck bill. 2 units at 100
				{
					const float sx = std::fabs(loc(P[v]).x) / std::max(hw, 0.1f);
					const float cw = sm((sx - 0.35f) / 0.65f);
					cb[v] = Y * (-2.0f * cw * sm(1.0f - dmin[v] / 2.6f));
				}
			}
			shapes.emplace_back("DF_RingRollU", std::move(ru));
			shapes.emplace_back("DF_RingRollL", std::move(rl));
			{   // z66: and drawn back - the same lips pulled straight back against his teeth ("lips pushed forward" below 0: less of a duck lip)
				std::vector<NiPoint3> bk(fw.size());
				for (std::size_t v = 0; v < fw.size(); ++v) bk[v] = Y * -fw[v].Dot(Y);
				shapes.emplace_back("DF_RingBack", std::move(bk));
			}
			shapes.emplace_back("DF_RingCornerBack", std::move(cb));   // z66
			shapes.emplace_back("DF_RingFwd", std::move(fw));
			shapes.emplace_back("DF_RingTongueLip", std::move(tl));
		}
		// his cheeks pushed out from the shaft's line through his mouth (along Y), 8 ways round it, 3 depths behind his lips
		{
			for (int dpt = 0; dpt < 3; ++dpt)
				for (int a8 = 0; a8 < 8; ++a8) {
					const float aa = a8 * kRingPi / 4.0f, yc = -0.6f - 1.6f * dpt;
					std::vector<NiPoint3> s(static_cast<std::size_t>(nv));
					for (int v = 0; v < nv; ++v) {
						const NiPoint3 p = loc(P[v]);
						if (p.y > 0.6f || p.y < -6.5f) continue;
						const float r = std::sqrt(p.x * p.x + p.z * p.z);
						if (r < 0.3f || r > hw * 2.6f + 1.0f) continue;
						float da = std::atan2(p.z, p.x) - aa;
						da = da - 2.0f * kRingPi * std::floor((da + kRingPi) / (2.0f * kRingPi));
						const float w = std::exp(-(da / 0.5f) * (da / 0.5f)) * std::exp(-((p.y - yc) / 1.1f) * ((p.y - yc) / 1.1f));
						const float lip = sm((dmin[v] - 0.8f) / 1.0f);   // (not his lips - the ring's own)
						const float k = w * (dmin[v] > kLim ? 1.0f : lip) * kRingCheekUnits;
						if (k < 1e-4f) continue;
						s[v] = (X * (p.x / r) + Z * (p.z / r)) * k;
					}
					shapes.emplace_back(std::format("DF_RingCheek{}{}", a8, dpt), std::move(s));
				}
		}
		// his cheek's own distance from the shaft's line at each cheek shape: where that shape moves his skin most
		for (int dpt = 0; dpt < 3; ++dpt)
			for (int a8 = 0; a8 < 8; ++a8) {
				const auto& sh = shapes[shapes.size() - 24 + static_cast<std::size_t>(dpt * 8 + a8)].second;
				float bw = 0.0f, br = 0.0f;
				for (int v = 0; v < nv; ++v) {
					const float w = sh[v].Length();
					if (w > bw * 0.9f) {
						const NiPoint3 p = loc(P[v]);
						const float    r = std::sqrt(p.x * p.x + p.z * p.z);
						if (w > bw) { bw = w; br = r; }
					}
				}
				info.cheekR[static_cast<std::size_t>(dpt * 8 + a8)] = bw > 0.01f ? br : 99.0f;
			}
		// his jaw shape: at his lips' edge (for the ring), how far it parts his lips, and its drop alone (DF_RingJawDrop) - past
		// its own full range the jaw shape swings his chin back into his neck: beyond 100 only its drop is used
		{
			info.jawEdge.assign(static_cast<std::size_t>(nE), NiPoint3());
			std::vector<NiPoint3> drop(static_cast<std::size_t>(nv));
			if (jaw) {
				for (int e = 0; e < nE; ++e) info.jawEdge[e] = loc(P[info.edge[e]] + (*jaw)[info.edge[e]]) - loc(P[info.edge[e]]);
				for (int v = 0; v < nv; ++v) drop[v] = Z * (*jaw)[v].Dot(Z);
				info.jawPart = (*jaw)[info.upperMid].Dot(Z) - (*jaw)[info.lowerMid].Dot(Z);
			}
			if (!jaw || info.jawPart < 0.3f) {   // (no jaw to open: the ring is not used for this face - the old fitting)
				logs::info("DeepFit: lip ring - {}: no jaw shape found (PPA_JawWide) - not used for this face", tri);
				return false;
			}
			shapes.emplace_back("DF_RingJawDrop", std::move(drop));
			// 1.2.16z: his corners - spread by his own widening shape (it takes his cheeks along), the ring only finishing
			// them off: the ring alone left his corners where they were with a 5-unit shaft in a 3.4-wide mouth
			TriFull tw;
			const std::vector<std::string> wantW{ "PPA_LipWiden" };
			const std::vector<NiPoint3>* wid = nullptr;
			for (auto& f : sets)
				if (readTriFull(f, tw, &wantW) && (wid = triMorph(tw, "PPA_LipWiden")) && static_cast<int>(wid->size()) == nv)
					break;
				else
					wid = nullptr;
			info.widenEdge.assign(static_cast<std::size_t>(nE), NiPoint3());
			for (int e = 0; e < nE; ++e) {
				const float x = loc(P[info.edge[e]]).x;
				if (info.cornerL < 0 || x < loc(P[info.edge[info.cornerL]]).x) info.cornerL = e;
				if (info.cornerR < 0 || x > loc(P[info.edge[info.cornerR]]).x) info.cornerR = e;
			}
			if (wid) {
				widCopy = *wid;
				for (int e = 0; e < nE; ++e) info.widenEdge[e] = loc(P[info.edge[e]] + (*wid)[info.edge[e]]) - loc(P[info.edge[e]]);
				info.widenPart = 0.5f * (info.widenEdge[info.cornerR].x - info.widenEdge[info.cornerL].x);
			}
			logs::info("DeepFit: lip ring - {}: corners spread {:.2f} each with his widening shape at full{}", tri, info.widenPart, wid ? "" : " (none found - the ring alone)");
		}
		info.edgeRest.clear();
		for (int e = 0; e < nE; ++e) info.edgeRest.push_back(loc(P[info.edge[e]]));
		info.upperZ = loc(P[info.upperMid]).z;
		info.lowerZ = loc(P[info.lowerMid]).z;
		// the ring points' best moves for the edge's: (S^T S + small)^-1 S^T, S = edge x ring point shares
		{
			const int K = kRingK;
			std::vector<double> A(static_cast<std::size_t>(K) * K, 0.0), Ai(A.size(), 0.0);
			for (int i = 0; i < K; ++i)
				for (int j = 0; j < K; ++j) {
					double sum = 0.0;
					for (int e = 0; e < nE; ++e) sum += info.share[static_cast<std::size_t>(e) * K + i] * info.share[static_cast<std::size_t>(e) * K + j];
					A[static_cast<std::size_t>(i) * K + j] = sum + (i == j ? 1e-3 : 0.0);
				}
			for (int i = 0; i < K; ++i) Ai[static_cast<std::size_t>(i) * K + i] = 1.0;
			for (int c = 0; c < K; ++c) {   // Gauss-Jordan
				int pv = c;
				for (int r2 = c + 1; r2 < K; ++r2) if (std::fabs(A[static_cast<std::size_t>(r2) * K + c]) > std::fabs(A[static_cast<std::size_t>(pv) * K + c])) pv = r2;
				for (int j = 0; j < K; ++j) { std::swap(A[static_cast<std::size_t>(c) * K + j], A[static_cast<std::size_t>(pv) * K + j]); std::swap(Ai[static_cast<std::size_t>(c) * K + j], Ai[static_cast<std::size_t>(pv) * K + j]); }
				const double d0 = A[static_cast<std::size_t>(c) * K + c];
				if (std::fabs(d0) < 1e-12) return false;
				for (int j = 0; j < K; ++j) { A[static_cast<std::size_t>(c) * K + j] /= d0; Ai[static_cast<std::size_t>(c) * K + j] /= d0; }
				for (int r2 = 0; r2 < K; ++r2) {
					if (r2 == c) continue;
					const double f = A[static_cast<std::size_t>(r2) * K + c];
					for (int j = 0; j < K; ++j) { A[static_cast<std::size_t>(r2) * K + j] -= f * A[static_cast<std::size_t>(c) * K + j]; Ai[static_cast<std::size_t>(r2) * K + j] -= f * Ai[static_cast<std::size_t>(c) * K + j]; }
				}
			}
			info.pinv.assign(static_cast<std::size_t>(K) * nE, 0.0f);
			for (int k = 0; k < K; ++k)
				for (int e = 0; e < nE; ++e) {
					double sum = 0.0;
					for (int j = 0; j < K; ++j) sum += Ai[static_cast<std::size_t>(k) * K + j] * info.share[static_cast<std::size_t>(e) * K + j];
					info.pinv[static_cast<std::size_t>(k) * nE + e] = static_cast<float>(sum);
				}
		}
		info.names.clear();
		for (auto& sh : shapes) info.names.push_back(sh.first);
		{
			auto find = [&](const std::string& n) { for (std::size_t i = 0; i < info.names.size(); ++i) if (info.names[i] == n) return static_cast<int>(i); return -1; };
			for (int k = 0; k < kRingK; ++k)
				for (int c = 0; c < 2; ++c)
					for (int sgn = 0; sgn < 2; ++sgn) {
						info.iN[k][c][sgn] = find(std::format("DF_RingN{}{}{}", c ? 'Z' : 'X', k, sgn ? 'N' : 'P'));
						info.iF[k][c][sgn] = find(std::format("DF_RingF{}{}{}", c ? 'Z' : 'X', k, sgn ? 'N' : 'P'));
					}
			for (int dpt = 0; dpt < 3; ++dpt)
				for (int a8 = 0; a8 < 8; ++a8) info.iCheek[static_cast<std::size_t>(dpt * 8 + a8)] = find(std::format("DF_RingCheek{}{}", a8, dpt));
			info.iJawDrop = find("DF_RingJawDrop"); info.iRollU = find("DF_RingRollU"); info.iRollL = find("DF_RingRollL");
			info.iFwd = find("DF_RingFwd"); info.iBack = find("DF_RingBack"); info.iCornerBack = find("DF_RingCornerBack"); info.iTongueLip = find("DF_RingTongueLip");
		}
		// --- write them (an MFEE extension .tri of his face, as the lip shapes)
		// MFEE takes one extension file per face .tri (DeepFit_Beards.ini: one line each) - his lip shapes' (or corner pull's)
		// already has the line, and a ring file of its own was never read. So one file with both: his lip shapes' morphs and
		// the ring's, and his face's line pointed at it
		std::string src;
		{
			std::ifstream in(kBeardIni);
			std::string   line;
			while (std::getline(in, line)) {
				const auto eq = line.find('='), comma = line.find(',');
				if (eq != std::string::npos && comma != std::string::npos && comma > eq && lowerPath(line.substr(eq + 1, comma - eq - 1)) == lowerPath(tri)) {
					std::string e = line.substr(comma + 1);
					while (!e.empty() && (e.front() == ' ' || e.front() == '\t')) e.erase(e.begin());
					while (!e.empty() && (e.back() == ' ' || e.back() == '\r' || e.back() == '\t')) e.pop_back();
					src = e;
				}
			}
			if (lowerPath(src).find("\\generated\\liprings\\") != std::string::npos || lowerPath(src).find("generated\\liprings\\") != std::string::npos)
				src.clear();   // (already ours: its own source below)
			if (src.empty())
				for (const char* d : { "DeepFit\\Generated\\LipShapes\\", "DeepFit\\Generated\\CornerPull\\" }) {
					std::error_code ec;
					if (std::filesystem::exists(std::filesystem::path("Data\\meshes") / (d + lipShapesName(tri)), ec)) { src = d + lipShapesName(tri); break; }
				}
		}
		int kept = 0;
		if (!src.empty()) {
			TriFull o;
			if (readTriFull(src, o, nullptr) && o.nv == t.nv) {
				std::vector<std::pair<std::string, std::vector<NiPoint3>>> both;
				for (auto& m : o.morphs)
					if (!m.first.starts_with("DF_Ring")) { both.push_back(std::move(m)); ++kept; }
				for (auto& m : shapes) both.push_back(m);
				shapes.swap(both);
			} else
				logs::info("DeepFit: lip ring - {} could not be read (or is for another face) - the ring's shapes alone", src);
		}
		// (1.2.16z: made here, after his lip shapes are added - his lips' fullness, press, drag, bulge and roll moved his face's
		// lips and the inside of his mouth had none of them: its lining stood out past his upper lip and off his lower one)
		// --- 1.2.16z: the inside of his mouth's own ring shapes: each of its vertices moves as the nearest of his face's does
		// (all of it at his lips, less the deeper inside it is, none past 2.5 units in) - the same names, so MFEE moves both
		// together. Its rim nodes copied the move before, but the maw's rim follows them only partly (its weights are his
		// face's, half on the lip bones) and it came away from his lips. (Not the jaw drop: the jaw nodes carry that)
		if (!mawTri.empty()) {
			TriFull mt;
			if (readTriFull(mawTri, mt, &none) && mt.nv > 0) {
				const bool jawFree = mawJawW && static_cast<int>(mawJawW->size()) == mt.nv;   // (1.2.16z: its jaw-node weights, vertex for vertex)
				std::vector<int> cand;
				for (int v = 0; v < nv; ++v)
					if ((P[v] - M).Length() < 8.0f) cand.push_back(v);
				// (1.2.16z: his face's points where the inside of his mouth's .tri has them - a woman's High Poly Head .tri is built
				// about 120 units up, the maws at their head bone: read as they were, the two never met and the inside of her mouth
				// had no ring shapes. When they don't meet as they are, the shift between them is found: every pair of a point at
				// the front of the inside of his mouth and a point round his lips votes for the shift that would lay one on the
				// other, and the shift most of them agree on is taken - then checked: enough of it has to meet his lips)
				(void)faceToMaw;
				std::vector<NiPoint3> Pm(P.begin(), P.end());
				auto toMaw = [](const NiPoint3& dv) { return dv; };
				{
					// (the face's points round his lips in a grid of 0.3-unit cells: how many of the inside of his mouth's points sit
					// within 0.3 of one of them, shifted by sh)
					std::unordered_map<std::int64_t, std::vector<int>> cells;
					auto ck = [](int x, int y, int z) { return (static_cast<std::int64_t>(x) & 0x1FFFFF) | ((static_cast<std::int64_t>(y) & 0x1FFFFF) << 21) | ((static_cast<std::int64_t>(z) & 0x1FFFFF) << 42); };
					for (int v : cand) cells[ck(static_cast<int>(std::floor(P[v].x / 0.3f)), static_cast<int>(std::floor(P[v].y / 0.3f)), static_cast<int>(std::floor(P[v].z / 0.3f)))].push_back(v);
					auto meets = [&](const NiPoint3& sh) {
						int c = 0;
						for (int i = 0; i < mt.nv; i += 3) {
							const NiPoint3 q = mt.base[i] - sh;
							const int cx = static_cast<int>(std::floor(q.x / 0.3f)), cy = static_cast<int>(std::floor(q.y / 0.3f)), cz = static_cast<int>(std::floor(q.z / 0.3f));
							bool hit = false;
							for (int dx = -1; dx <= 1 && !hit; ++dx)
								for (int dy = -1; dy <= 1 && !hit; ++dy)
									for (int dz = -1; dz <= 1 && !hit; ++dz)
										if (auto it = cells.find(ck(cx + dx, cy + dy, cz + dz)); it != cells.end())
											for (int v : it->second)
												if (const NiPoint3 dd = q - P[v]; dd.Dot(dd) < 0.09f) { hit = true; break; }
							c += hit;
						}
						return c;
					};
					if (meets(NiPoint3(0, 0, 0)) < 6 && !cand.empty()) {
						float yMax = -1e9f;
						for (int i = 0; i < mt.nv; ++i) yMax = std::max(yMax, mt.base[i].y);
						std::vector<int> front;
						for (int i = 0; i < mt.nv; ++i) if (mt.base[i].y > yMax - 1.0f) front.push_back(i);
						if (front.size() > 80) { std::vector<int> f2; for (std::size_t k = 0; k < front.size(); k += front.size() / 80 + 1) f2.push_back(front[k]); front.swap(f2); }
						std::unordered_map<std::int64_t, int> votes;
						int      bestN = 0;
						NiPoint3 bestT;
						for (int i : front)
							for (int v : cand) {
								const NiPoint3 t = mt.base[i] - P[v];
								const int qx = static_cast<int>(std::lround(t.x * 5.0f)), qy = static_cast<int>(std::lround(t.y * 5.0f)), qz = static_cast<int>(std::lround(t.z * 5.0f));
								if (const int n = ++votes[ck(qx, qy, qz)]; n > bestN) { bestN = n; bestT = NiPoint3(qx / 5.0f, qy / 5.0f, qz / 5.0f); }
							}
						// searched round the winner (two units each way, then a twentieth of a unit)
						NiPoint3 sh = bestT;
						int      shN = meets(sh);
						for (int dx = -2; dx <= 2; ++dx)
							for (int dy = -10; dy <= 10; ++dy)
								for (int dz = -10; dz <= 10; ++dz) {
									const NiPoint3 t = bestT + NiPoint3(dx * 0.2f, dy * 0.2f, dz * 0.2f);
									if (const int n = meets(t); n > shN) { shN = n; sh = t; }
								}
						const NiPoint3 s1 = sh;
						for (int dx = -2; dx <= 2; ++dx)
							for (int dy = -2; dy <= 2; ++dy)
								for (int dz = -2; dz <= 2; ++dz) {
									const NiPoint3 t = s1 + NiPoint3(dx * 0.05f, dy * 0.05f, dz * 0.05f);
									if (const int n = meets(t); n > shN) { shN = n; sh = t; }
								}
						if (shN >= 20) {
							for (auto& q : Pm) q = q + sh;
							logs::info("DeepFit: lip ring - the inside of his mouth ({}) sits {:.2f}, {:.2f}, {:.2f} off his face's .tri - laid onto it ({} points meet)", mawTri, sh.x, sh.y, sh.z, shN);
						}
					}
				}
				std::vector<int>   nearV(static_cast<std::size_t>(mt.nv), -1);
				std::vector<float> fade(static_cast<std::size_t>(mt.nv), 0.0f);
				// (1.2.16z: each one follows every face point about as near as the nearest, blended - on the nearest alone, the lining
				// of his cheeks took his lip corners' big spread and came out through his cheeks)
				std::vector<std::vector<std::pair<int, float>>> nearW(static_cast<std::size_t>(mt.nv));
				// (1.2.16z: which lip each face point belongs to - upper 1, lower 0 - from the lips' own blend (upK), and past it from
				// his jaw shape (it moves only the lower half). Each point inside his mouth follows only the points of its own lip:
				// his lips touch at rest, and the lining just behind his upper lip took half his lower lip's drop - a second lip
				// hung across his open mouth and its ends poked out at the corners)
				float jawMx = 1e-4f;
				for (int v : cand) jawMx = std::max(jawMx, (*jaw)[v].Length());
				auto sideOf = [&](int v) { return !wt[v].empty() ? upK[v] : ((*jaw)[v].Length() > 0.15f * jawMx ? 0.0f : 1.0f); };
				int onLips = 0;
				for (int i = 0; i < mt.nv; ++i) {
					float bd = 1e9f;
					int   bv = -1;
					for (int v : cand)
						if (const NiPoint3 dd = mt.base[i] - Pm[v]; dd.Dot(dd) < bd) { bd = dd.Dot(dd); bv = v; }
					bd = std::sqrt(bd);
					if (bv < 0 || bd > 4.0f) continue;   // (1.2.16z: further in than 2.5 - a horse's moves his face 4 units and more, and the inside of his mouth tore away past that)
					const float t0 = std::clamp((bd - 0.5f) / 3.5f, 0.0f, 1.0f);
					nearV[i] = bv;
					fade[i] = 1.0f - t0 * t0 * (3.0f - 2.0f * t0);
					{
						float ws = 0.0f;
						const float own = sideOf(bv);
						for (int v : cand) {
							const float d = (mt.base[i] - Pm[v]).Length();
							if (d > bd + 0.9f) continue;
							if (v != bv && std::fabs(sideOf(v) - own) > 0.5f) continue;
							const float w = std::exp(-((d - bd) / 0.35f) * ((d - bd) / 0.35f));
							nearW[i].push_back({ v, w });
							ws += w;
						}
						for (auto& [v, w] : nearW[i]) w /= ws;
					}
					onLips += bd < 0.3f;
				}
				if (onLips >= 12) {
					// (1.2.16z: his face's jaw shape where each of the maw's jaw nodes sits - the nodes went down as far as his lower
					// lip's front: on a muzzle that is far more than its gums and teeth further back go, and they hung out under his chin)
					NiPoint3 nodeAt[3];
					bool     nodeAtOk = false;
					if (mawNodeW && static_cast<int>(mawNodeW->size()) == 3 * mt.nv) {
						// z37: each jaw node's part of the lining from the lining's own .tri (the shape the ring is made on) and its
						// skin weights - z35 read the vertex places from the game's buffer and got nonsense (thousands of units)
						float cw[3] = { 0, 0, 0 };
						for (int i = 0; i < mt.nv; ++i)
							for (int k = 0; k < 3; ++k)
								if (const float w = (*mawNodeW)[static_cast<std::size_t>(i) * 3 + k]; w > 0.0f) { nodeAt[k] += mt.base[i] * w; cw[k] += w; }
						nodeAtOk = cw[0] > 1.0f && cw[1] > 1.0f && cw[2] > 1.0f;
						for (int k = 0; k < 3 && nodeAtOk; ++k) nodeAt[k] = nodeAt[k] * (1.0f / cw[k]);
						if (nodeAtOk)
							logs::info("DeepFit: lip ring - the inside of his mouth's jaw node parts (from its .tri) sit {:.1f} / {:.1f} / {:.1f} back from its front",
								yMaxAll(mt) - nodeAt[0].y, yMaxAll(mt) - nodeAt[1].y, yMaxAll(mt) - nodeAt[2].y);
					}
					if (nodeAtOk) jawNodeRest = nodeAt;
					float skN[3] = { 1.0f, 1.0f, 1.0f };   // z49: each jaw node's share of his jaw's move at his lower lip (kept for the lining below)
					bool  skOk = false;
					if (jawNodeRest) {
						// z31: each jaw node goes the way his jaw swings it - his lower lip's front as his face's jaw shape moves it,
						// less the further back the node sits (his jaw turns about its hinge, far behind his lips: about twice his
						// mouth's width back - a man's 9 units, a muzzle's 11, a snout's 20). z87 averaged his face's skin nearest
						// each node, up to 6 units off: a woman's three all read the same 0.37 (back of her lips) and a Khajiit's
						// and an Argonian's were never found - their lower teeth, gums and tongue stayed up or went the old way
						const NiPoint3 lipF = Pm[lm[1]];
						const NiPoint3 dF = (*jaw)[lm[1]];
						const float    hinge = std::max(8.0f, 2.2f * (Pm[lm[3]] - Pm[lm[2]]).Length());
						std::string    told;
						for (int k = 0; k < 3; ++k) {
							const float back = std::max(0.0f, (lipF - jawNodeRest[k]).Dot(Y) - 1.0f);   // how far behind his lower lip's front (past its first unit)
							const float sk = std::clamp(1.0f - back / hinge, 0.15f, 1.0f);
							skN[k] = sk;
							skOk = true;
							const NiPoint3 d = dF * sk;
							info.jawNode[k] = NiPoint3(d.Dot(X), d.Dot(Y), d.Dot(Z));
							told += std::format("{}{:.2f} ({:.1f} back, x{:.2f})", k ? " / " : "", -info.jawNode[k].z, back, sk);
						}
						info.jawNodeOk = true;
						logs::info("DeepFit: lip ring - the inside of his mouth's jaw nodes go down {} with his jaw (front / middle / back; his jaw turns about a hinge {:.1f} back)", told, hinge);
					}
					// z48: the jaw's move given to the lining on the jaw nodes "wherever it is" (z41) - less the further back it sits,
					// as his jaw turns about its hinge: deep in, the floor of his mouth took his lower lip's whole drop and came out
					// under his chin and through his neck on a deep one
					const NiPoint3 lipFm = Pm[lm[1]];
					const float    hingeM = std::max(8.0f, 2.2f * (Pm[lm[3]] - Pm[lm[2]]).Length());
					auto           hingeK = [&](int i) {
						const float back = std::max(0.0f, (lipFm - mt.base[i]).Dot(Y) - 1.0f);
						return std::clamp(1.0f - back / hingeM, 0.15f, 1.0f);
					};
					// z49: the part on the jaw nodes gets the rest of the very move its nodes make (their blend of his jaw's move at
					// his lower lip) - so it goes with them and the lower teeth as one piece. z41/z48 gave it his face's jaw move
					// at the nearest face point instead: the lower gums came off the teeth
					const NiPoint3 dFm = (*jaw)[lm[1]];
					// z51: its gums - the parts on its upper / lower teeth bones. They go with the teeth and nothing else: given his
					// lips' and face's moves as well, they were dragged out with his lips away from the teeth ("the jelly mouth")
					// (z52: found by where they are - the lining right round its teeth (its own teeth .tri, made in the same place):
					// on this mouth the gums hang on its head and jaw nodes like the rest of the lining, none on the teeth bones)
					std::vector<float> gU(static_cast<std::size_t>(mt.nv), 0.0f), gL(static_cast<std::size_t>(mt.nv), 0.0f);
					{
						std::string tt = mawTri;
						if (const auto at = tt.rfind(".tri"); at != std::string::npos) tt.insert(at, "teeth");
						TriFull ttf;
						static const std::vector<std::string> none2;
						if (readTriFull(tt, ttf, &none2) && ttf.nv > 0) {
							float zs = 0.0f;
							for (int j = 0; j < ttf.nv; ++j) zs += ttf.base[j].z;
							const float zMid = zs / static_cast<float>(ttf.nv);   // (upper row above, lower below)
							int nu = 0, nl = 0;
							for (int i = 0; i < mt.nv; ++i) {
								float bu = 1e9f, bl = 1e9f;
								for (int j = 0; j < ttf.nv; ++j) {
									const float d = (mt.base[i] - ttf.base[j]).Length();
									if (ttf.base[j].z >= zMid) bu = std::min(bu, d); else bl = std::min(bl, d);
								}
								gU[static_cast<std::size_t>(i)] = std::clamp(1.0f - (bu - 0.35f) / 0.5f, 0.0f, 1.0f);
								gL[static_cast<std::size_t>(i)] = std::clamp(1.0f - (bl - 0.35f) / 0.5f, 0.0f, 1.0f);
								if (gU[static_cast<std::size_t>(i)] > 0.5f && gU[static_cast<std::size_t>(i)] >= gL[static_cast<std::size_t>(i)]) ++nu;
								else if (gL[static_cast<std::size_t>(i)] > 0.5f) ++nl;
							}
							logs::info("DeepFit: lip ring - the inside of his mouth's gums (by its teeth, {}): {} round the upper teeth, {} round the lower", tt, nu, nl);
						} else
							logs::info("DeepFit: lip ring - the inside of his mouth's teeth ({}) not read - its gums are not told apart", tt);
					}
					const bool teethOk = mawTeethW && static_cast<int>(mawTeethW->size()) == 2 * mt.nv;
					auto gumUp = [&](int i) { return std::max(gU[static_cast<std::size_t>(i)], teethOk ? std::clamp((*mawTeethW)[static_cast<std::size_t>(i) * 2] * 2.0f, 0.0f, 1.0f) : 0.0f); };
					auto gumLow = [&](int i) { return std::max(gL[static_cast<std::size_t>(i)], teethOk ? std::clamp((*mawTeethW)[static_cast<std::size_t>(i) * 2 + 1] * 2.0f, 0.0f, 1.0f) : 0.0f); };
					auto gumOf = [&](int i) { return std::min(1.0f, gumUp(i) + gumLow(i)); };
					auto nodeK = [&](int i, float& k) {
						if (skOk && gumLow(i) > 0.05f) {   // z51/z52: round the lower teeth: as they go (the front node) - blended in by how near
							float ws = 0.0f, ks = 0.0f;
							if (mawNodeW && static_cast<int>(mawNodeW->size()) == 3 * mt.nv)
								for (int n = 0; n < 3; ++n) { const float wn = (*mawNodeW)[static_cast<std::size_t>(i) * 3 + n]; ws += wn; ks += wn * skN[n]; }
							const float g = gumLow(i), kn = ws > 0.05f ? ks / ws : skN[0];
							k = kn + (skN[0] - kn) * g;
							return true;
						}
						if (!skOk || !mawNodeW || static_cast<int>(mawNodeW->size()) != 3 * mt.nv)
							return false;
						float ws = 0.0f, ks = 0.0f;
						for (int n = 0; n < 3; ++n) {
							const float wn = (*mawNodeW)[static_cast<std::size_t>(i) * 3 + n];
							ws += wn;
							ks += wn * skN[n];
						}
						if (ws < 0.05f)
							return false;
						k = ks / ws;
						return true;
					};
					// z56: its jaw shapes evened out over its own triangles. Made point by point (the jaw nodes' move for the part on
					// them, his face's jaw move at the nearest face point for the rest), the lining just off the jaw nodes took his
					// chin's whole drop (3.7 down, 2 back) while the floor right beside it went 2 - 349 of its points stood out more
					// than a unit from their neighbours, and they came out through his chin and lower lip whatever else was done.
					// Now: the part on the jaw nodes goes as its nodes do, the lining at his lips as his lips, his upper side and the
					// deep lining as before - and every point between takes the average of its neighbours (no step anywhere)
					std::vector<std::vector<int>> mNb(static_cast<std::size_t>(mt.nv));
					{
						auto gi = [&](std::size_t o) { std::int32_t v = 0; if (o + 4 <= mt.geo.size()) std::memcpy(&v, mt.geo.data() + o, 4); return v; };
						const std::int32_t ntm = gi(12);
						const std::size_t  t0 = 64 + static_cast<std::size_t>(mt.nv) * 12;
						if (ntm > 0 && t0 + static_cast<std::size_t>(ntm) * 12 <= mt.geo.size())
							for (std::int32_t t = 0; t < ntm; ++t) {
								int q[3];
								for (int c = 0; c < 3; ++c) q[c] = gi(t0 + static_cast<std::size_t>(t) * 12 + c * 4);
								for (int c = 0; c < 3; ++c) {
									const int a = q[c], b = q[(c + 1) % 3];
									if (a < 0 || b < 0 || a >= mt.nv || b >= mt.nv || a == b) continue;
									auto& na = mNb[static_cast<std::size_t>(a)];
									if (std::find(na.begin(), na.end(), b) == na.end()) { na.push_back(b); mNb[static_cast<std::size_t>(b)].push_back(a); }
								}
							}
					}
					int relaxSpikesBefore = 0, relaxSpikesAfter = 0;
					auto relaxJaw = [&](std::vector<NiPoint3>& md, bool dropOnly) {
						const std::size_t n = static_cast<std::size_t>(mt.nv);
						std::vector<NiPoint3> N(n), T(n);
						std::vector<char>     pin(n, 0);
						for (int i = 0; i < mt.nv; ++i) {
							const std::size_t u = static_cast<std::size_t>(i);
							const float jw = jawFree ? (*mawJawW)[u] : 0.0f;
							float nk = 0.0f;
							if (nodeK(i, nk)) N[u] = dropOnly ? Z * (dFm * nk).Dot(Z) : dFm * nk;
							T[u] = md[u] + N[u] * jw;   // (all it does now: its shape and its bones)
							if ((jw > 0.5f || gumLow(i) > 0.5f) && nodeK(i, nk)) { pin[u] = 1; T[u] = N[u]; continue; }   // (as its nodes)
							if (gumUp(i) > 0.5f) { pin[u] = 1; continue; }
							if (nearV[u] < 0) { pin[u] = 1; continue; }   // (deep in: as before)
							const float bd = (mt.base[u] - Pm[nearV[u]]).Length();
							if (bd < 0.3f || sideOf(nearV[u]) > 0.5f) pin[u] = 1;   // (at his lips, and his upper side: as before)
						}
						auto spikes = [&](const std::vector<NiPoint3>& D) {
							int c = 0;
							for (std::size_t u = 0; u < n; ++u) {
								if (mNb[u].empty()) continue;
								NiPoint3 a(0, 0, 0);
								for (int o : mNb[u]) a += D[static_cast<std::size_t>(o)];
								c += (D[u] - a * (1.0f / static_cast<float>(mNb[u].size()))).Length() > 1.0f;
							}
							return c;
						};
						relaxSpikesBefore += spikes(T);
						for (int it = 0; it < 400; ++it)
							for (std::size_t u = 0; u < n; ++u) {
								if (pin[u] || mNb[u].empty()) continue;
								NiPoint3 a(0, 0, 0);
								for (int o : mNb[u]) a += T[static_cast<std::size_t>(o)];
								T[u] = a * (1.0f / static_cast<float>(mNb[u].size()));
							}
						relaxSpikesAfter += spikes(T);
						for (std::size_t u = 0; u < n; ++u) {
							const float jw = jawFree ? (*mawJawW)[u] : 0.0f;
							md[u] = T[u] - N[u] * jw;   // (its shape: what its bones don't do)
						}
					};
					std::vector<std::pair<std::string, std::vector<NiPoint3>>> ms;
					// z66: a human maw takes none of the ring's own shapes - the shaft wrap holds its rim on his lips and the rest on his face
					// round it every pass; with its own copy as well the two pulled against each other at his lip corners and the lining
					// came out through his cheek beside his lower lip (gone with the ring off on that head)
					const bool mawNoRing = isOwnMawName(mawTri);
					int mawRingSkipped = 0;
					for (auto& [name, d] : shapes) {
						// z68: only right at his lips - the lining within a unit of them follows the ring (as his lip shapes), so its rim stays
						// with his lips; nothing deeper, no jaw drop (its jaw nodes) and no cheeks. With none at all (z67) its rim stood
						// behind his lips; with all of them (to z66) the lining by his lip corners went out through his cheek
						if (mawNoRing && (name == "DF_RingJawDrop" || name.starts_with("DF_RingCheek"))) { ++mawRingSkipped; continue; }
						// (1.2.16z: his lip shapes - fullness, press, drag, roll - move his lips alone: only the lining right at them
						// follows (none past a unit in). Faded out as far as the ring's, the roof of his mouth sagged under his
						// upper lip like a curtain)
						// (1.2.16z: and his jaw's drop past its full swing - the jaw nodes already carry the inside of his mouth down with
						// his jaw: taken from his face as well, it went down twice and stood far out under a horse's)
						const bool lipOnly = mawNoRing || !name.starts_with("DF_Ring") || name == "DF_RingJawDrop";   // (z68: all of them, on DeepFit's own maws)
						std::vector<NiPoint3> md(static_cast<std::size_t>(mt.nv));
						for (int i = 0; i < mt.nv; ++i) {
							if (name == "DF_RingJawDrop" && jawFree && ((*mawJawW)[i] > 0.05f || gumLow(i) > 0.05f)) {   // z49: (deep in as well - past 4 units from his face it got none, and tore off its neighbours)
								float nk0 = 0.0f;
								if (nodeK(i, nk0)) {
									md[i] += toMaw(Z * (dFm * nk0).Dot(Z)) * (1.0f - (*mawJawW)[i]);
									continue;
								}
							}
							if (nearV[i] < 0) continue;
							float fd = fade[i];
							if (lipOnly) {
								const float bd = (mt.base[i] - Pm[nearV[i]]).Length();
								// (1.2.16z: the jaw's own drop a little further in - full to half a unit, none past two: the lining just
								// behind his lower lip hangs on the rim, not the jaw nodes, and stayed up as his lip went down)
								const bool jawish = name == "DF_RingJawDrop";
								const float t = jawish ? (jawFree ? 0.0f : std::clamp((bd - 0.4f) / 0.8f, 0.0f, 1.0f)) : std::clamp((bd - 0.15f) / 0.85f, 0.0f, 1.0f);
								fd = 1.0f - t * t * (3.0f - 2.0f * t);
								if (jawish && jawFree) {
									float nk = 0.0f;
									if ((*mawJawW)[i] > 0.05f && nodeK(i, nk)) {   // z49: as its nodes drop past the full swing
										md[i] += toMaw(Z * (dFm * nk).Dot(Z)) * (1.0f - (*mawJawW)[i]);
										continue;
									}
									fd = ((*mawJawW)[i] > 0.05f ? hingeK(i) : fade[i]) * (1.0f - (*mawJawW)[i]);
								}   // (z41: a part on the jaw nodes gets the rest of the jaw's move wherever it is - the lower gums came off the teeth)
							}
							fd *= 1.0f - (name == "DF_RingJawDrop" ? gumUp(i) : gumOf(i));   // z51: (its gums: with their teeth only)
							for (auto& [v, w] : nearW[i]) md[i] += toMaw(d[v]) * (w * fd);
						}
						if (name == "DF_RingJawDrop" && skOk && !mNb.empty()) relaxJaw(md, true);
						ms.emplace_back(name, std::move(md));
					}
					// (1.2.16z: + his widening shape, as his face's: the ring spreads his corners with it, and the inside of his mouth
					// has none of its own - his face's corners went out and its corners stayed: a gap at each corner)
					// (and his jaw shape near his lips - the inside of his lips went down with his jaw only as far as its rim nodes took it)
					{
						std::vector<NiPoint3> md(static_cast<std::size_t>(mt.nv));
						for (int i = 0; i < mt.nv; ++i) {
							if (float nk0 = 0.0f; jawFree && ((*mawJawW)[i] > 0.05f || gumLow(i) > 0.05f) && nodeK(i, nk0)) {   // z49: (deep in as well)
								md[i] += toMaw(dFm * nk0) * (1.0f - (*mawJawW)[i]);
								continue;
							}
							if (nearV[i] >= 0) {
								// (1.2.16z: right at his lips only - deeper in, the jaw nodes take it down; both, and it dropped twice as far)
								const float bd = (mt.base[i] - Pm[nearV[i]]).Length();
								const float t = std::clamp((bd - 0.4f) / 0.8f, 0.0f, 1.0f);   // (as the jaw's drop above - 1.2.16z: to 1.2, not 2: his lower gums ride the jaw nodes and floated up off them with both)
								// (1.2.16z: with the lining's own jaw weights known - what the jaw nodes don't carry, as far as the ring's own reach)
								float nk = 0.0f;
								if (jawFree && (*mawJawW)[i] > 0.05f && nodeK(i, nk)) {   // z49: as its nodes go
									md[i] += toMaw(dFm * nk) * (1.0f - (*mawJawW)[i]);
									continue;
								}
								const float fd = (jawFree ? ((*mawJawW)[i] > 0.05f ? hingeK(i) : fade[i]) * (1.0f - (*mawJawW)[i]) : 1.0f - t * t * (3.0f - 2.0f * t)) * (1.0f - gumUp(i));   // (z41: as above; z51: not its upper gums)
								for (auto& [v, w] : nearW[i]) md[i] += toMaw((*jaw)[v]) * (w * fd);
							}
						}
						if (skOk && !mNb.empty()) relaxJaw(md, false);
						// z61: not written - DeepFit's own maw shapes file (DF_humanmaw.tri, its MFEE line) already has PPA_JawWide and
						// PPA_LipWiden: with a second copy here MFEE could open the inside of his mouth twice and it went out through his chin
						(void)md;
						logs::info("DeepFit: lip ring - the inside of his mouth's jaw shapes evened out: {} points stood out over a unit from their neighbours, {} now", relaxSpikesBefore, relaxSpikesAfter);
						if (mawNoRing) logs::info("DeepFit: lip ring - the inside of his mouth ({}) given the ring's shapes only within a unit of his lips ({} left out: jaw drop, cheeks) - the shaft wrap holds the rest", mawTri, mawRingSkipped);
					}
					if (static_cast<int>(widCopy.size()) == nv) {
						std::vector<NiPoint3> md(static_cast<std::size_t>(mt.nv));
						for (int i = 0; i < mt.nv; ++i)
							if (nearV[i] >= 0) for (auto& [v, w] : nearW[i]) md[i] += toMaw(widCopy[v]) * (w * fade[i] * (1.0f - gumOf(i)));   // (z51: not its gums)
						(void)md;   // z61: (as PPA_JawWide above - already in DeepFit's own maw shapes)
					}
					std::vector<char> mb = mt.geo;
					const std::int32_t mnm = static_cast<std::int32_t>(ms.size());
					std::memcpy(mb.data() + 36, &mnm, 4);
					for (auto& [name, d] : ms) {
						float mx = 1e-4f;
						for (auto& p : d) mx = std::max({ mx, std::fabs(p.x), std::fabs(p.y), std::fabs(p.z) });
						const std::string nb = name + '\0';
						const std::int32_t l = static_cast<std::int32_t>(nb.size());
						mb.insert(mb.end(), reinterpret_cast<const char*>(&l), reinterpret_cast<const char*>(&l) + 4);
						mb.insert(mb.end(), nb.begin(), nb.end());
						const float k = mx / 32767.0f;
						mb.insert(mb.end(), reinterpret_cast<const char*>(&k), reinterpret_cast<const char*>(&k) + 4);
						for (auto& p : d)
							for (float c : { p.x, p.y, p.z }) {
								const std::int16_t q = static_cast<std::int16_t>(std::lround(std::clamp(c / k, -32767.0f, 32767.0f)));
								mb.insert(mb.end(), reinterpret_cast<const char*>(&q), reinterpret_cast<const char*>(&q) + 2);
							}
					}
					const std::string mext = "DeepFit\\Generated\\MawRings\\" + lipShapesName(mawTri);
					const std::filesystem::path file = std::filesystem::path("Data\\meshes") / mext;
					std::error_code ec;
					std::filesystem::create_directories(file.parent_path(), ec);
					std::ofstream f(file, std::ios::binary | std::ios::trunc);
					if (f && f.write(mb.data(), static_cast<std::streamsize>(mb.size()))) {
						info.mawTri = mawTri;
						info.mawExt = mext;
					}
					logs::info("DeepFit: lip ring - the inside of his mouth ({}): {} of its {} vertices follow his face ({} on his lips){}", mawTri,
						std::count_if(nearV.begin(), nearV.end(), [](int v) { return v >= 0; }), mt.nv, onLips, info.mawExt.empty() ? " - could not be written" : "");
				} else
					logs::info("DeepFit: lip ring - the inside of his mouth ({}) does not meet his face ({} vertices on his lips) - its rim nodes follow instead", mawTri, onLips);
			}
		}
		std::vector<char> buf = t.geo;
		const std::int32_t nm = static_cast<std::int32_t>(shapes.size());
		std::memcpy(buf.data() + 36, &nm, 4);
		for (auto& [name, d] : shapes) {
			float mx = 1e-4f;
			for (auto& p : d) mx = std::max({ mx, std::fabs(p.x), std::fabs(p.y), std::fabs(p.z) });
			const std::string nb = name + '\0';
			const std::int32_t l = static_cast<std::int32_t>(nb.size());
			buf.insert(buf.end(), reinterpret_cast<const char*>(&l), reinterpret_cast<const char*>(&l) + 4);
			buf.insert(buf.end(), nb.begin(), nb.end());
			const float k = mx / 32767.0f;
			buf.insert(buf.end(), reinterpret_cast<const char*>(&k), reinterpret_cast<const char*>(&k) + 4);
			for (auto& p : d)
				for (float c : { p.x, p.y, p.z }) {
					const std::int16_t q = static_cast<std::int16_t>(std::lround(std::clamp(c / k, -32767.0f, 32767.0f)));
					buf.insert(buf.end(), reinterpret_cast<const char*>(&q), reinterpret_cast<const char*>(&q) + 2);
				}
		}
		const std::string ext = "DeepFit\\Generated\\LipRings\\" + lipShapesName(tri);
		{
			const std::filesystem::path file = std::filesystem::path("Data\\meshes") / ext;
			std::error_code ec;
			std::filesystem::create_directories(file.parent_path(), ec);
			std::ofstream f(file, std::ios::binary | std::ios::trunc);
			if (!f || !f.write(buf.data(), static_cast<std::streamsize>(buf.size())))
				return false;
			std::ofstream m(std::filesystem::path("Data\\meshes") / (ext + ".lm"), std::ios::trunc);
			m << "v=" << kRingVersion << "\ntri=" << tri << "\nlm=" << lm[0] << "," << lm[1] << "," << lm[2] << "," << lm[3] << "\nn=" << t.nv << "\n";
		}
		info.M = M; info.X = X; info.Y = Y; info.Z = Z; info.halfWidth = hw; info.ok = true;
		extOut = ext;
		logs::info("DeepFit: lip ring - {}: {} edge vertices round his lips ({} upper), {} shapes (+ {} from {}), mouth {:.1f} wide", tri, nE,
			std::count(isUpE.begin(), isUpE.end(), 1), shapes.size() - kept, kept, src.empty() ? "nothing" : src, hw * 2.0f);
		return true;
	}


}

void DeepFit::RequestHeadCalibration(bool feel, bool asDefault, bool allHeads)
{
	std::lock_guard lk(g_shapeLock);
	g_shape.pending = true;
	g_shape.feel = feel;
	g_shape.asDefault = asDefault;
	g_shape.allHeads = allHeads;
	g_shape.target = calTarget();
	g_shape.at = g_clock;
	g_shape.status = "Measuring...";
}

std::string DeepFit::HeadCalibrationStatus()
{
	std::lock_guard lk(g_shapeLock);
	if (g_shape.pending && g_clock - g_shape.at > 3.0)
		return "Waiting for DeepFit to load his face - it does in any scene (oral not needed), or for you on the Testing page. It finishes by itself then.";
	return g_shape.status;
}

std::string DeepFit::CalibrationTargetText()
{
	const FormID id = calTarget();
	auto*        a = id ? RE::TESForm::LookupByID<RE::Actor>(id) : nullptr;
	if (!a)
		return "nobody";
	std::string t = nameOf(a) + (a->IsPlayerRef() ? " (you)" : " (picked in the console)");
	if (auto* base = a->GetActorBase())
		if (auto* hp = base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace)) {
			t += std::string(" - head ") + (hp->formEditorID.c_str() ? hp->formEditorID.c_str() : "?") + " (" + (hp->GetModel() ? hp->GetModel() : "?") + ")";
			bool fem = base->GetSex() == SEX::kFemale;
			if (hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale)) fem = true;
			const int pi = Heads::Find(a->GetRace() && a->GetRace()->GetFormEditorID() ? a->GetRace()->GetFormEditorID() : "", hp->GetModel() ? hp->GetModel() : "", fem);
			const auto& hs = Heads::All();
			if (pi >= 0 && pi < static_cast<int>(hs.size()))
				t += " - profile \"" + hs[pi].name + "\", group \"" + Heads::GroupKey(hs[pi]) + "\"";
			else
				t += " - no head profile";
		}
	return t;
}

std::string DeepFit::ShapingNowText()
{
	const FormID id = calTarget();
	auto         it = g_receivers.find(id);
	if (it == g_receivers.end() || it->second.learnClass.empty())
		return "He has had no shaft in his mouth yet (this game).";
	const auto& r = it->second;
	return std::format("Now: {:.1f} units thick at his lips - {} ({:.0f}% of that row, the rest from the next size){}{}", r.learnTall, r.learnClass, r.learnShare * 100.0f,
		r.depthK > 0.6f ? ", deep" : "", r.full ? "" : " (last time)");
}

std::uint32_t DeepFit::ConsolePick(std::string& name)
{
	auto ref = RE::Console::GetSelectedRef();
	auto* a = ref ? ref->As<RE::Actor>() : nullptr;
	if (!a)
		return 0;
	name = nameOf(a);
	return a->GetFormID();
}

int DeepFit::CalibrationTargetProfile()
{
	const FormID id = calTarget();
	auto*        a = id ? RE::TESForm::LookupByID<RE::Actor>(id) : nullptr;
	auto*        base = a ? a->GetActorBase() : nullptr;
	auto*        hp = base ? base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace) : nullptr;
	if (!hp)
		return -1;
	bool fem = base->GetSex() == SEX::kFemale;
	if (hp->flags.any(BGSHeadPart::Flag::kFemale) && !hp->flags.any(BGSHeadPart::Flag::kMale)) fem = true;
	return Heads::Find(a->GetRace() && a->GetRace()->GetFormEditorID() ? a->GetRace()->GetFormEditorID() : "", hp->GetModel() ? hp->GetModel() : "", fem);
}

void DeepFit::StartSceneCalibration(bool throat, int stages, bool inOrder)
{
	std::lock_guard lk(g_calLock);
	g_cal = SceneCal{};
	g_calOrder = -1;
	g_calOrderRuns = 0;
	if (inOrder) {   // 1.2.16z: the parts one after another, from the first that is not settled yet
		static constexpr int kOrder[5] = { Heads::kStJaw, Heads::kStShaping, Heads::kStLips, Heads::kStCorners, Heads::kStThroat };
		const int prof = DeepFit::CalibrationTargetProfile();
		g_calOrder = 0;
		if (prof >= 0)
			while (g_calOrder < 4 && Heads::CalStageStatus(static_cast<std::size_t>(prof), kOrder[g_calOrder]).state == 2)
				++g_calOrder;
		stages = kOrder[g_calOrder];
		throat = stages == Heads::kStThroat;
		logs::info("DeepFit: in-scene calibration - in order: starting with {} ({} of 5)", Heads::CalStageName(stages), g_calOrder + 1);
	}
	g_cal.stages = stages;
	g_cal.throat = throat || stages == Heads::kStThroat;   // (the throat part needs its readings)
	g_cal.state = 1;
	g_cal.askedAt = g_clock;
	g_cal.target = calTarget();
	auto* who = g_cal.target ? RE::TESForm::LookupByID<RE::Actor>(g_cal.target) : nullptr;
	g_cal.status = "Waiting for " + std::string(who ? nameOf(who) : "him") + " to be in a scene with the shaft in his mouth...";
}

void DeepFit::FinishSceneCalibration()
{
	std::lock_guard lk(g_calLock);
	if (g_cal.state == 2)
		g_cal.finish = true;   // (done on the game's thread, next frame)
	else if (g_cal.state == 1) {
		g_cal.state = 3;
		g_cal.status = "Stopped - he never had the shaft in his mouth.";
	}
}

int DeepFit::SceneCalibrationStages()
{
	std::lock_guard lk(g_calLock);
	return (g_cal.state == 1 || g_cal.state == 2) ? g_cal.stages : 0;
}

std::string DeepFit::CalibrationOrderText()
{
	std::lock_guard lk(g_calLock);
	if (g_calOrder < 0)
		return {};
	static constexpr int kOrder[5] = { Heads::kStJaw, Heads::kStShaping, Heads::kStLips, Heads::kStCorners, Heads::kStThroat };
	return std::format("Calibrating in order: part {} of 5 - {}", g_calOrder + 1, Heads::CalStageName(kOrder[g_calOrder]));
}

void DeepFit::CancelSceneCalibration()
{
	std::lock_guard lk(g_calLock);
	g_calOrder = -1;
	if (g_cal.state == 1 || g_cal.state == 2) {
		g_cal.state = 3;
		g_cal.status = "Stopped.";
	}
}

bool DeepFit::SceneCalibrationRunning()
{
	std::lock_guard lk(g_calLock);
	return g_cal.state == 1 || g_cal.state == 2;
}

std::string DeepFit::SceneCalibrationStatus()
{
	std::lock_guard lk(g_calLock);
	return g_cal.status;
}

bool DeepFit::WriteGuardTri(const std::string& a_baseTri, const std::string& a_outRelToMeshes, const std::vector<std::string>& a_names)
{
	TriFull t;
	const std::vector<std::string> none;
	if (!readTriFull(a_baseTri, t, &none) || t.nv <= 0)
		return false;
	std::vector<char>  out = t.geo;
	const std::int32_t nm = static_cast<std::int32_t>(a_names.size());
	std::memcpy(out.data() + 36, &nm, 4);
	const float              k = 1e-6f;
	const std::vector<char>  zeros(static_cast<std::size_t>(t.nv) * 6, 0);
	for (auto& name : a_names) {
		const std::string  nb = name + '\0';
		const std::int32_t l = static_cast<std::int32_t>(nb.size());
		const char*        lp = reinterpret_cast<const char*>(&l);
		out.insert(out.end(), lp, lp + 4);
		out.insert(out.end(), nb.begin(), nb.end());
		const char* kp = reinterpret_cast<const char*>(&k);
		out.insert(out.end(), kp, kp + 4);
		out.insert(out.end(), zeros.begin(), zeros.end());
	}
	const std::filesystem::path file = std::filesystem::path("Data\\meshes") / a_outRelToMeshes;
	std::error_code ec;
	std::filesystem::create_directories(file.parent_path(), ec);
	std::ofstream f(file, std::ios::binary | std::ios::trunc);
	return f && f.write(out.data(), static_cast<std::streamsize>(out.size()));
}

void DeepFit::RequestBeardHandOver() { g_beardHandOver = true; }

// 0.4.6: the Info page - which head profile the player's head uses
std::string DeepFit::PlayerHeadText()
{
	auto* pc = RE::PlayerCharacter::GetSingleton();
	if (!pc)
		return {};
	auto it = g_receivers.find(pc->GetFormID());
	if (it == g_receivers.end() || it->second.found == 0)
		return "Your head: no DeepFit mouth bones found (yet).";
	const auto& r = it->second;
	auto&       h = Heads::All();
	std::string s = "Your head: ";
	s += (r.profile >= 0 && r.profile < static_cast<int>(h.size())) ? "head profile \"" + h[r.profile].name + "\"" : std::string("DeepFit's own bones (no head profile)");
	s += ", " + std::to_string(r.found) + " of " + std::to_string(r.nspecs()) + " bones found.";
	return s;
}

std::string DeepFit::PlayerBeardText()   // 0.5.0: the menu's Beards page
{
	auto* pc = RE::PlayerCharacter::GetSingleton();
	if (!pc)
		return {};
	auto it = g_receivers.find(pc->GetFormID());
	if (it == g_receivers.end() || it->second.found == 0)
		return "Your head: not fitted by DeepFit (yet) - beards are looked at once it is.";
	const auto& r = it->second;
	if (!r.beardHead.geo)
		return "Your face: not read yet.";
	int morphs = 0;
	for (auto& m : r.beardHead.morph)
		morphs += m.empty() ? 0 : 1;
	std::string s = "Your face: " + std::to_string(morphs) + " of DeepFit's morphs found in its .tri files.";
	if (r.beards.empty())
		return s + "\nNo beard on you.";
	for (auto& b : r.beards)
		s += "\n" + b.name + ": " + b.state + (b.culled ? " (hidden)" : "");
	return s;
}

namespace
{
	// 0.6.9p: hidden beards on everyone near (not only the faces DeepFit fits) - shown again when taken off the list
	std::unordered_map<RE::FormID, std::vector<std::string>> g_beardCulled;
	double                                                   g_beardPassAt = -1e9;
	void hiddenBeardPass()
	{
		if (g_clock - g_beardPassAt < 0.5)
			return;
		g_beardPassAt = g_clock;
		std::vector<Actor*> acts;
		if (auto* pc = RE::PlayerCharacter::GetSingleton())
			acts.push_back(pc);
		if (auto* pl = ProcessLists::GetSingleton())
			for (auto& h : pl->highActorHandles)
				if (auto a = h.get(); a)
					acts.push_back(a.get());
		std::unordered_map<RE::FormID, std::vector<std::string>> now;
		for (auto* a : acts) {
			auto* root = a->Get3D(false);
			if (!root)
				continue;
			std::vector<std::string> names;
			hiddenBeardMeshes(a, names);
			auto& was = g_beardCulled[a->GetFormID()];
			for (auto& n : names)
				if (auto* o = root->GetObjectByName(n.c_str()); o && !o->GetAppCulled())
					o->SetAppCulled(true);
			for (auto& n : was)
				if (std::find(names.begin(), names.end(), n) == names.end()) {
					bool shaved = false;   // (his beard shaved for the scene: that stays DeepFit's scene's)
					if (auto it = g_receivers.find(a->GetFormID()); it != g_receivers.end())
						for (auto& b : it->second.beards)
							shaved |= b.name == n && b.culled;
					if (auto* o = root->GetObjectByName(n.c_str()); o && !shaved)
						o->SetAppCulled(false);
				}
			if (!names.empty())
				now[a->GetFormID()] = std::move(names);
		}
		g_beardCulled = std::move(now);
	}
}
DeepFit::BeardList DeepFit::PlayerBeardList()
{
	BeardList l;
	if (auto* pc = RE::PlayerCharacter::GetSingleton()) {
		l.key = beardFaceKey(pc);
		l.beards = beardsListed(pc);
	}
	return l;
}
void DeepFit::SetBeardHidden(const std::string& a_faceKey, const std::string& a_beard, int a_mode)
{
	if (a_faceKey.empty() || a_beard.empty())
		return;
	std::lock_guard lk(g_beardHideLock);
	beardHideRead();
	const std::string k = a_faceKey + "#" + a_beard;
	if (a_mode <= 0)
		g_beardHide.erase(k);
	else
		g_beardHide[k] = a_mode >= 2 ? 2 : 1;
	beardHideSave();
	g_beardPassAt = -1e9;
	logs::info("DeepFit: beards - {} {}", a_beard, a_mode >= 2 ? "hidden on that character all the time" : a_mode == 1 ? "hidden on that character in scenes" : "shown again");
	{
		std::lock_guard lk2(g_selLock);
		g_selAt = -1e9;
	}
}

namespace
{
	using namespace RE;
// 1.2.16: everything DeepFit did to an actor's head given back - his lip bones at rest, his teeth and the inside of his mouth
// back on the bones the game hung them on, his beards and lip ring shapes off (the menu's "Refresh my head", and a death)
void dfGiveBack(Receiver& r, Actor* pc)
{
	for (int i = 0; i < r.nspecs(); ++i)
		if (r.bones[i].valid && r.bones[i].node) {
			r.bones[i].node->local.translate = r.bones[i].restLocal;
			if (auto* m = r.bones[i].mirror.get(); m && m != r.bones[i].node.get())   // 1.2.17o
				m->local.translate = r.bones[i].mirrorRest;
		}
	for (auto& h : r.teethHooks) {
		auto* si = h.geo ? h.geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		if (si && si->bones && si->skinData && h.idx < si->skinData->bones && si->bones[h.idx] == r.teethNode.get() && h.orig) {
			si->bones[h.idx] = h.orig.get();
			si->boneWorldTransforms[h.idx] = &h.orig->world;
		}
	}
	for (auto& o : r.teethHidden)
		if (o)
			o->SetAppCulled(false);
	for (auto& b : r.teethBones)
		if (b)
			b->local.scale = 1.0f;
	for (auto& h : r.teethSlots) {   // 0.5.2
		auto* si = h.geo ? h.geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		if (si && si->bones && si->skinData && h.idx < si->skinData->bones && si->bones[h.idx] == r.teethHideNode.get() && h.orig) {
			si->bones[h.idx] = h.orig.get();
			si->boneWorldTransforms[h.idx] = &h.orig->world;
		}
	}
	for (auto& h : r.mouthSlots) {   // 0.5.4
		auto* si = h.geo ? h.geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		if (si && si->bones && si->skinData && h.idx < si->skinData->bones && h.orig && h.idx >= 2 && h.idx < static_cast<std::uint32_t>(kThroatSlot0 + kThroatN) &&
			si->bones[h.idx] == (static_cast<int>(h.idx) >= kThroatSlot0 ? r.throatNodes[h.idx - kThroatSlot0].get() :
			                         r.mouthNodes[static_cast<int>(h.idx) == kTeethLowerSlot ? kTeethLowerNode : h.idx - 2].get())) {
			si->bones[h.idx] = h.orig.get();
			si->boneWorldTransforms[h.idx] = &h.orig->world;
		}
	}
	dropBeards(r);   // 0.5.0
	if (auto* vm = BSScript::Internal::VirtualMachine::GetSingleton(); vm && !r.ringKey.empty())   // 1.2.16z: the lip ring's shapes off
		if (auto rit = g_ringInfo.find(r.ringKey); rit != g_ringInfo.end())
			for (std::size_t i = 0; i < r.ringSent.size() && i < rit->second.names.size(); ++i)
				if (r.ringSent[i] > 0)
					mfeeSet(vm, pc, rit->second.names[i].c_str(), 0, 0);
}

// 1.2.16: a dead actor is let go of (given back, and not taken up again while dead). A user with Dismembering Framework: his
// head cut off, the teeth stayed at his neck and stretched out to the severed head - the teeth and the inside of his mouth
// hang on DeepFit's own nodes on his body's head bone ("DF Mouth Rig", "DF Throat Rig", "DeepFit Teeth", "DF Teeth Hidden"),
// which do not go with a severed head. They are given back as soon as he is dead, and for a few seconds anything loaded near
// him still skinned to one of those nodes on another body (the severed head, made before DeepFit saw the death) is put on
// that skin's own first bone (its head) instead.
double g_deadSweepUntil = -1.0;
NiPoint3 g_deadSweepAt;
bool dfOurNode(const NiAVObject* n)
{
	const char* nm = n ? n->name.c_str() : nullptr;
	return nm && (std::strcmp(nm, "DF Mouth Rig") == 0 || std::strcmp(nm, "DF Throat Rig") == 0 || std::strcmp(nm, "DeepFit Teeth") == 0 ||
	              std::strcmp(nm, "DF Teeth Hidden") == 0);
}
const NiAVObject* dfRootOf(const NiAVObject* n)
{
	int guard = 0;
	while (n && n->parent && guard++ < 256)
		n = n->parent;
	return n;
}
void dfDeadPass(float /*delta*/)
{
	static double at = 0.0;
	if (g_clock - at < 0.25)
		return;
	at = g_clock;
	for (auto it = g_receivers.begin(); it != g_receivers.end();) {
		auto a = it->second.actor.get();
		if (a && a->IsDead()) {
			dfGiveBack(it->second, a.get());
			g_deadSweepUntil = g_clock + 8.0;
			g_deadSweepAt = a->GetPosition();
			logs::info("DeepFit: {:08X} ({}) is dead - DeepFit lets go of his head", a->GetFormID(), a->GetDisplayFullName() ? a->GetDisplayFullName() : "?");
			it = g_receivers.erase(it);
		} else
			++it;
	}
	if (g_clock > g_deadSweepUntil)
		return;
	auto* tes = RE::TES::GetSingleton();
	auto* pl = RE::PlayerCharacter::GetSingleton();
	if (!tes || !pl)
		return;
	int fixed = 0;
	tes->ForEachReferenceInRange(pl, 6000.0f, [&](RE::TESObjectREFR* ref) {
		if (!ref || ref->GetPosition().GetDistance(g_deadSweepAt) > 1500.0f)
			return RE::BSContainer::ForEachResult::kContinue;
		auto* root = ref->Get3D();
		if (!root)
			return RE::BSContainer::ForEachResult::kContinue;
		RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geo) {
			auto* si = geo->GetGeometryRuntimeData().skinInstance.get();
			if (!si || !si->bones || !si->skinData || si->skinData->bones < 2 || !si->bones[0])
				return RE::BSVisit::BSVisitControl::kContinue;
			const NiAVObject* mine = dfRootOf(si->bones[0]);
			for (std::uint32_t i = 1; i < si->skinData->bones; ++i) {
				auto* b = si->bones[i];
				if (b && dfOurNode(b) && dfRootOf(b) != mine) {
					si->bones[i] = si->bones[0];
					si->boneWorldTransforms[i] = &si->bones[0]->world;
					++fixed;
				}
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		return RE::BSContainer::ForEachResult::kContinue;
	});
	if (fixed)
		logs::info("DeepFit: {} teeth / mouth bones of a severed head put back on its own head", fixed);
}

}

// 1.2.17q: Compare (the Settings page's debug section) - asked from the menu, done here on the game's thread
void DeepFit::CompareRequest(int a_what) { g_cmpReq = a_what; }
bool DeepFit::CompareActive() { return g_cmp.on.load(); }
std::string DeepFit::CompareStatus()
{
	std::lock_guard l(g_cmpMx);
	return g_cmp.status;
}
void DeepFit::ComparePass()
{
	const int req = g_cmpReq.exchange(0);
	if (!req)
		return;
	auto* pc = RE::PlayerCharacter::GetSingleton();
	if (!pc)
		return;
	std::lock_guard l(g_cmpMx);
	auto& C = g_cmp;
	auto  valOf = [](const std::vector<std::pair<std::string, std::string>>& kv, const std::string& k) {
		for (auto& [a, b] : kv)
			if (a == k)
				return b;
		return std::string("?");
	};
	auto list = [&](const std::vector<std::string>& ks) {
		std::string s;
		for (std::size_t i = 0; i < ks.size(); ++i)
			s += (i ? ", " : "") + ks[i];
		return s;
	};
	auto facts = [&](const Receiver& r, RE::FormID id) {   // what about his head is not a setting
		auto&       h = Heads::All();
		int         mir = 0;
		for (int i = 0; i < r.nspecs(); ++i)
			if (r.bones[i].mirror) ++mir;
		const char* nm = nullptr;
		auto*       aa = RE::TESForm::LookupByID<RE::Actor>(id);
		if (aa) nm = aa->GetDisplayFullName();
		// 1.2.18c: of the mouth bones DeepFit moves, how many his face is actually drawn with - if his face is skinned to other
		// copies, DeepFit's bone moves never reach it and only the mouth shapes open his mouth
		int drawnWith = 0, valid = 0;
		std::string notDrawn;
		if (aa && aa->Get3D(false)) {
			std::unordered_set<const NiAVObject*> skin;
			faceSkinBones(r, aa->Get3D(false), skin);
			for (int i = 0; i < r.nspecs(); ++i) {
				if (!r.bones[i].valid || !r.bones[i].node) continue;
				++valid;
				if (skin.contains(r.bones[i].node.get())) ++drawnWith;
				else if (notDrawn.size() < 200) notDrawn += std::string(notDrawn.empty() ? "" : ", ") + r.bones[i].node->name.c_str();
			}
		}
		logs::info("DeepFit: compare - {:08X}: his face is drawn with {} of the {} mouth bones DeepFit moves{}{}", id, drawnWith, valid,
			notDrawn.empty() ? "" : " - not with: ", notDrawn);
		return std::format("{} ({:08X}): head profile \"{}\" ({}), {} - {} of {} mouth bones found{}, {}, his own settings: {}, shaft kind learned: {}, scene kind {}, mouth full now: {}",
			nm ? nm : "?", id, (r.profile >= 0 && r.profile < static_cast<int>(h.size())) ? h[r.profile].name : std::string("none"),
			(r.profile >= 0 && r.profile < static_cast<int>(h.size())) ? h[r.profile].file : std::string("-"), r.female ? "a woman's set" : "the men's set",
			r.found, r.nspecs(), mir ? std::format(" ({} on a physics mod's copies, the first ones moved too)", mir) : std::string(),
			r.rig.empty() ? "real mouth bones (High Poly Head kind)" : std::format("the rig ({} plugin-only bones - a game head)", r.rig.size()),
			r.npcKey.empty() ? "no" : r.npcKey, r.learnClass.empty() ? "none" : r.learnClass, r.sceneKind, r.full ? "yes" : "no");
	};
	if (req == 4) {
		C.on = false;
		C.target = nullptr;
		++C.gen;
		C.status = "Stopped - he is back on his own settings.";
		logs::info("DeepFit: compare - stopped, {} back on his own settings", C.who);
		return;
	}
	if (req == 1) {
		C.on = false;
		C.target = nullptr;
		++C.gen;
		auto pit = g_receivers.find(pc->GetFormID());
		if (pit == g_receivers.end() || pit->second.found <= 0) {
			C.status = "Your character's mouth isn't set up by DeepFit yet - start a scene (or the mouth test) with him first.";
			return;
		}
		const Receiver* best = nullptr;
		RE::FormID      bid = 0;
		float           bd = 1e30f;
		for (auto& [id, r] : g_receivers) {
			if (id == pc->GetFormID() || r.found <= 0 || !r.inScene)
				continue;
			auto* a = RE::TESForm::LookupByID<RE::Actor>(id);
			if (!a || !a->Is3DLoaded())
				continue;
			const float d = a->GetPosition().GetDistance(pc->GetPosition()) - (r.full ? 100000.0f : 0.0f);   // (his mouth full first)
			if (d < bd) { bd = d; best = &r; bid = id; }
		}
		if (!best) {
			C.status = "No NPC in a scene with DeepFit on his mouth - start his scene, then press Compare again.";
			return;
		}
		const auto a = cfgOfBase(pit->second).keyValues(false);
		const auto b = cfgOfBase(*best).keyValues(false);
		C.donor = a;
		C.mine.clear();
		for (auto& [k, v] : b) C.mine[k] = v;
		C.cand.clear();
		logs::info("DeepFit: compare - you: {}", facts(pit->second, pc->GetFormID()));
		logs::info("DeepFit: compare - him: {}", facts(*best, bid));
		for (auto& [k, v] : a) {
			auto it = C.mine.find(k);
			const std::string hv = it != C.mine.end() ? it->second : std::string("(none)");
			const bool diff = hv != v;
			if (diff) C.cand.push_back(k);
			logs::info("DeepFit: compare - {} = {} (you) / {} (him){}", k, v, hv, diff ? "   <-- differs" : "");
		}
		auto* ta = RE::TESForm::LookupByID<RE::Actor>(bid);
		const char* tn = ta ? ta->GetDisplayFullName() : nullptr;
		C.who = tn ? tn : std::format("{:08X}", bid);
		logs::info("DeepFit: compare - {} of {} settings differ between you and {}: {}", C.cand.size(), a.size(), C.who, list(C.cand));
		if (C.cand.empty()) {
			C.status = std::format("Every setting is the same for you and {} - the difference is in his head, not a slider. The log lists both heads (DeepFit.log, \"compare\").", C.who);
			return;
		}
		C.test = C.cand;
		C.step = 0;
		C.target = best;
		C.on = true;
		++C.gen;
		C.status = std::format("{} settings differ between you and {}. He has ALL of yours now (only while this runs). Run his scene: is it fixed?", C.cand.size(), C.who);
		return;
	}
	if (!C.on)
		return;
	const bool fixed = req == 2;
	if (C.step == 0 && !fixed) {
		C.on = false;
		++C.gen;
		C.status = std::format("Even with all of your settings {} still does it - it isn't a setting. It is something about his head (the log lists both heads: \"compare - you\" / \"compare - him\").", C.who);
		logs::info("DeepFit: compare - {} still wrong with every one of your settings: not a setting", C.who);
		return;
	}
	if (C.step > 0) {
		if (fixed)
			C.cand = C.test;
		else {
			std::unordered_set<std::string> t(C.test.begin(), C.test.end());
			std::vector<std::string>        rest;
			for (auto& k : C.cand) if (!t.contains(k)) rest.push_back(k);
			C.cand.swap(rest);
		}
	}
	if (C.cand.size() <= 1) {
		C.test = C.cand;
		++C.gen;
		if (C.cand.empty())
			C.status = "Nothing left - it seems to take more than one setting together. Press Stop and Compare again to start over.";
		else {
			const auto& k = C.cand[0];
			C.status = std::format("Found it: {} - yours {}, his {}. He keeps your value until you press Stop.", k, valOf(C.donor, k), C.mine.count(k) ? C.mine[k] : std::string("?"));
		}
		logs::info("DeepFit: compare - {}", C.status);
		return;
	}
	C.test.assign(C.cand.begin(), C.cand.begin() + static_cast<std::ptrdiff_t>(C.cand.size() / 2));
	++C.step;
	++C.gen;
	C.status = std::format("Step {}: {} now has {} of your settings ({} still in the running): {}. Run his scene: is it fixed?", C.step, C.who, C.test.size(), C.cand.size(), list(C.test));
	logs::info("DeepFit: compare - {}", C.status);
}

void DeepFit::OnFrame(float delta)
{
	ComparePass();   // 1.2.17q
	Prof::Lap lap(Prof::Start);   // z99
	hiddenBeardPass();
	dfDeadPass(delta);   // 1.2.16
	if (g_beardHandOver.exchange(false)) {   // 0.6.4: the Beards page's button - his beards made again and all handed to MFEE
		if (auto* pc = RE::PlayerCharacter::GetSingleton()) {
			auto it = g_receivers.find(pc->GetFormID());
			if (it != g_receivers.end()) {
				g_beardGiven.clear();
				g_beardForce = true;
				it->second.beardHead.geo.reset();   // his face read again and his beards found again (this frame or the next)
				it->second.beardScan = 0.0f;
				logs::info("DeepFit: beards - handing your beards to MFEE again (the Beards page)");
			} else
				logs::info("DeepFit: beards - no mouth DeepFit fits on you yet, nothing to hand to MFEE");
		}
	}
	if (g_refreshPlayer.exchange(false)) {   // 0.4.7: the menu's "Refresh my head" - everything DeepFit did to his old head given
		                                       // back, then his head looked at again from scratch (race / head changed)
		if (auto* pc = RE::PlayerCharacter::GetSingleton()) {
			auto it = g_receivers.find(pc->GetFormID());
			if (it != g_receivers.end()) {
				dfGiveBack(it->second, pc);
				g_receivers.erase(it);
			}
			{
				std::lock_guard lk(g_faceLock);
				g_face.erase(pc->GetFormID());
				g_faceN = static_cast<int>(g_face.size());
			}
			logs::info("DeepFit: your head will be looked at again (menu)");
		}
	}
	if (g_reloadHeads.exchange(false)) {   // 0.4.6: the menu's "Reload head files" (here, so no head is mid-fit)
		Heads::Load();
		logs::info("DeepFit: head profiles reloaded ({})", Heads::All().size());
	}
	{   // 1.2.4: High Poly Head copies without the mouth bones - DeepFit's own look once the game has settled (a few head
		// parts a frame, new copies added), then the menu's (its files read here, on the game's thread, never both at once)
		static bool autoDone = false;
		if (!autoDone && gameSettled()) {
			g_hphScanning = true;
			autoDone = Heads::HphAutoStep();
			g_hphScanning = !autoDone || g_hphScan.load();
		}
		if (autoDone && g_hphScan.exchange(false)) {
			g_hphScanning = true;
			Heads::ScanHphCopies(g_hphScanAdd.exchange(false));
			g_hphScanning = false;
		}
	}
	{   // 0.4.5: how far PPA moved each partner's schlong tip from the animation's pose (debug log, every 2 s)
		static double toldPpa = -1e9;
		if (Config::get().debugLog && g_useSnap && g_clock - toldPpa > 2.0) {
			for (auto& [id, p] : g_partners) {
				if (p.chain.empty() || !p.chain.back())
					continue;
				auto it = g_snap.find(p.chain.back().get());
				if (it == g_snap.end())
					continue;
				const float moved = len(it->second.translate - p.chain.back()->world.translate);
				if (moved > 0.5f) {
					toldPpa = g_clock;
					logs::info("DeepFit: {:08X}'s schlong tip is {:.1f} units from where the animation has it (PPA's aim) - read where PPA put it", id, moved);
				}
			}
		}
	}
	auto& cfg = Config::get();
	if (!cfg.enabled)
		return;
	if (delta <= 0.0f || delta > 0.5f)
		delta = 1.0f / 60.0f;
	g_logTimer += delta;
	g_clock += delta;
	g_tiltDeg = g_preview.on ? std::clamp(g_preview.tilt, 0.0f, 60.0f) : 0.0f;   // 0.4.2: applied in the animation update
	if (!g_preview.on)
		hideTestShaft();
	if (auto* ui = UI::GetSingleton(); ui && ui->IsMenuOpen("Loading Menu"))   // 1.1.1
		g_loadScreenAt = g_clock;
	if (!g_mfeePending.empty() && gameSettled() && g_clock - g_loadScreenAt > 3.0) {   // 1.1.1: beard files held back during a load
		auto pend = std::move(g_mfeePending);
		g_mfeePending.clear();
		for (auto& p : pend)
			if (auto a = p.actor.get())
				mfeeRegister(p.base, p.ext, a.get());
	}
	if (g_tngAsk.load() && tngReady()) {   // 1.1.1: once TNG's functions are known to be there (and no save is loading)
		g_tngAsk = false;
		askTng();
	}   // 0.4.0: TNG's sizes (again when the test page asks)

	lap.mark(Prof::Maw);
	if (!g_gameLoading.load()) {   // 0.6.9c: not while a save loads
		updateMaw();   // 0.6.5
		updateNpcMaws();   // 0.6.8
		updateSelectedNpc();   // 0.6.9k
	}
	// collect loaded actors
	lap.mark(Prof::Gather);
	std::vector<Actor*> actors;
	if (auto* pc = PlayerCharacter::GetSingleton())
		actors.push_back(pc);
	if (auto* pl = ProcessLists::GetSingleton()) {
		for (auto& h : pl->highActorHandles) {
			auto a = h.get();
			if (a && a.get() != actors[0])
				actors.push_back(a.get());
		}
	}
	for (auto& [id, p] : g_partners)
		p.skinnedThisFrame = false;
	// 0.6.5: SceneOnly - only actors in a scene are fitted (and for a few seconds after, while the mouth eases shut) and
	// only they count as partners; the rest keep only their rigged mouth and beards (both looked at every second or so)
	std::unordered_set<Actor*> live, fitted;
	for (auto* a : actors) {
		const bool now = !cfg.sceneOnly || inSexScene(a) || (g_preview.on && a->IsPlayerRef());
		auto&      t = g_sceneSeen[a->GetFormID()];
		if (now) {
			if (cfg.sceneOnly && cfg.debugLog && g_clock - t > 6.0)
				logs::info("DeepFit: {:08X} ({}) is in a scene - fitted", a->GetFormID(), a->GetDisplayFullName());
			t = g_clock;
			live.insert(a);
		}
		if (now || (t > 0.0 && g_clock - t < 6.0))
			fitted.insert(a);
	}

	int nRecv = 0, nShaft = 0;
	for (auto* recv : actors) {
		lap.mark(Prof::Idle);
		if (cfg.malesOnly) {   // 0.3.7: only men's mouths (a woman's SMP Head is left to its own physics and PPA)
			auto* base = recv->GetActorBase();
			if (!base || base->GetSex() != SEX::kMale) {
				static std::unordered_set<FormID> toldSkip;   // 0.5.5: say so once (a woman's mouth never opening looked like a bug)
				if (cfg.debugLog && toldSkip.insert(recv->GetFormID()).second)
					logs::info("DeepFit: {:08X} ({}) is a woman - not fitted while \"Women's heads too\" is off", recv->GetFormID(), recv->GetDisplayFullName());
				continue;
			}
		}
		if (!fitted.contains(recv)) {   // 0.6.5: not in a scene - his mouth only kept rigged, his beards kept
			if (auto* r0 = getReceiver(recv, delta)) {
				r0->inScene = false;
				// 1.2.16b: the scene ended mid-go (his last go was never told - it is told when it has been out 3 seconds,
				// and he is no longer looked at once the scene is over)
				if (r0->goAt > 0.0) {
					const double end = r0->leftAt > r0->goAt ? r0->leftAt : g_clock;
					if (cfg.debugLog)
						logs::info("DeepFit: {:08X} - the scene ended mid-go ({:.1f} s){}", recv->GetFormID(), end - r0->goToldAt,
							end - r0->goToldAt >= 5.0 ? "" : " - too short to tell");
					if (end - r0->goToldAt >= 5.0)
						tellGo(*r0, recv);
					r0->goAt = -1e9;
					r0->goIn = false;
				}
				if (!ringIdle(*r0)) {   // 1.2.16z: the ring's shapes off, the inside of his mouth back with them
					ringRelax(*r0);
					ringSend(*r0, recv, BSScript::Internal::VirtualMachine::GetSingleton(), static_cast<std::int32_t>(cfgOf(*r0).morphLerpMs));
				}
				rigMouth(*r0, recv, delta);
				beardsFor(*r0, recv, delta);
			}
			continue;
		}
		lap.mark(Prof::Find);
		Prof::who = recv->GetFormID();
		if (lap.on) { std::lock_guard pl(Prof::mx); ++Prof::recvs; }
		auto* r = getReceiver(recv, delta);
		if (!r) {
			// 0.5.5: once a minute, who has no mouth DeepFit can fit and why (race, face mesh) - not only the player
			static std::unordered_map<FormID, double> toldNo;
			auto& t = toldNo[recv->GetFormID()];
			if (cfg.debugLog && g_clock - t > 60.0) {
				t = g_clock;
				std::string race, mesh;
				if (auto* rc = recv->GetRace(); rc && rc->GetFormEditorID())
					race = rc->GetFormEditorID();
				if (auto* base = recv->GetActorBase())
					if (auto* hp = base->GetCurrentHeadPartByType(BGSHeadPart::HeadPartType::kFace); hp && hp->GetModel())
						mesh = hp->GetModel();
				// z92: a head profile that covers him but has neither mouth bones nor DeepFit's rig (added by hand for a head
				// DeepFit can rig - COR's, say): it keeps him from getting the rig. Said what to do.
				std::string why;
				{
					const auto& hp = Heads::All();
					const int pi = Heads::Find(race, mesh, recv->GetActorBase() && recv->GetActorBase()->GetSex() == RE::SEX::kFemale);
					if (pi >= 0 && pi < static_cast<int>(hp.size()) && hp[pi].bones.empty() && hp[pi].rig.empty() && hp[pi].rigTri.empty())
						why = std::format(" - its head profile \"{}\" ({}) has no mouth bones and no rig: delete that profile (Lips page > Custom heads > Delete) and "
						                  "restart the game - DeepFit then makes this head's rig itself if it can (COR's heads, High Poly Head copies)",
						                  hp[pi].name, std::filesystem::path(hp[pi].file).filename().string());
				}
				logs::info("DeepFit: {:08X} ({}) race {} head {} - no mouth bones DeepFit can fit{}", recv->GetFormID(), recv->GetDisplayFullName(), race, mesh, why);
			}
			continue;
		}
		{   // 0.4.4: a woman's head (built for DeepFit) uses the women's settings
			auto* base = recv->GetActorBase();
			r->female = base && base->GetSex() == SEX::kFemale;
		}
		++nRecv;
		const NiPoint3 headPos = r->head->world.translate;

		std::vector<NiPoint3> shaft;
		Actor*                main = nullptr;
		Partner*              mainP = nullptr;
		std::size_t           mainN = 0;
		for (auto* other : actors) {
			if (other == recv || !live.contains(other))   // 0.6.5: partners in a scene only
				continue;
			NiPoint3 dpos = other->GetPosition() - headPos;
			if (len(dpos) > cfg.maxPartnerDistance)
				continue;
			auto* p = getPartner(other, delta);
			if (!p)
				continue;
			skinPartner(*p);
			if (p->world.size() > mainN) {
				main = other;
				mainP = p;
				mainN = p->world.size();
			}
			if (cfgOf(*r).followAim && r->axesOk) {   // 0.4.3: onto his lips, the way PPA aims it
				std::vector<NiPoint3> pts = p->world;
				aimAtMouth(pts, *p, r->mouthC, cfgOf(*r));
				shaft.insert(shaft.end(), pts.begin(), pts.end());
			} else
				shaft.insert(shaft.end(), p->world.begin(), p->world.end());
		}
		// 0.4.0: the partner's race strength
		std::string raceId;
		if (main) {
			if (auto* race = main->GetRace())
				raceId = race->GetFormEditorID() ? race->GetFormEditorID() : "";
		}
		r->raceK = main ? cfg.raceStrengthFor(raceId) : 1.0f;
		// 0.4.4: his shape, found by DeepFit - only without Anatomica (it tells DeepFit itself; the two do not fight)
		if (main && mainP && cfg.detectShapes && !g_anatomica && !(r->shapeFromAnatomica && g_clock - r->shapeAt < 5.0)) {
			mainP->kindAge -= delta;
			if (mainP->kind < 0 || mainP->kindAge <= 0.0f) {
				mainP->kind = findKind(main, mainP->kindWhy);
				mainP->kindAge = 5.0f;
			}
			r->shape = mainP->kind;
			r->shapeAt = g_clock;
			r->shapeFromAnatomica = false;
		}
		nShaft += static_cast<int>(shaft.size());
		r->inScene = !shaft.empty() || (g_preview.on && recv->IsPlayerRef());
		// 1.2.16: far from the camera (FarUpdate), not you: fitted every 0.1 s with the time saved up, not every frame
		float step = delta;
		if (cfg.farUpdate > 0.0f && !recv->IsPlayerRef())
			if (auto* cam = RE::PlayerCamera::GetSingleton(); cam && cam->cameraRoot && len(cam->cameraRoot->world.translate - headPos) > cfg.farUpdate) {
				r->farAcc += delta;
				if (r->farAcc < 0.1f) {
					sendMouth(*r, delta);
					continue;
				}
				step = r->farAcc;
			}
		r->farAcc = 0.0f;
		lap.mark(Prof::Solve);
		if (g_preview.on && recv->IsPlayerRef())
			solve(*r, shaft, step, true);   // 0.4.0: the test page
		else if (shaft.empty())
			relax(*r, step);
		else
			solve(*r, shaft, step);
		lap.mark(Prof::Send);
		sendMouth(*r, delta);
		turnJaw(*r);   // 0.5.5
		lap.mark(Prof::Aim);
		headAimFor(*r, recv, mainP, shaft, step, g_preview.on && recv->IsPlayerRef());   // 1.2.16
		lap.mark(Prof::WrapPub);
		if (mainP)   // z43: the shaft wrap's tube, learned from his shaft's mesh, and handed to the pass at his face's update
			learnTube(*mainP);
		wrapPublish(*r, recv, mainP, !shaft.empty() && !(g_preview.on && recv->IsPlayerRef()));
		lap.mark(Prof::Effects);
		headTurnNow(recv);   // z32: also here, at the frame's start - a frame the animation update skipped kept the turn (it flickered without)
		soundsFor(*r, recv);   // 0.4.4
		if (!shaft.empty()) {   // 0.6.9i: the shaft's point nearest his lips (its tip once it is out)
			float best = 1e9f;
			for (auto& q : shaft)
				if (const float d = len(q - r->mouthC); d < best) {
					best = d;
					r->tipPos = q;
				}
			r->tipOk = best < 30.0f;
		} else
			r->tipOk = false;
		if (main && r->full) {   // 0.6.9h: whose shaft is in his mouth (for a finish)
			r->giver = main->GetFormID();
			r->giverAt = g_clock;
		}
		droolFor(*r, recv, delta);   // 0.6.9g
		finishFor(*r, recv, delta);   // 0.6.9h
		// 0.6.9k: gags counted (1.2.16b: no longer told one by one - SkyrimNet was sent one every couple of seconds)
		if (r->gagAt > r->gagToldAt && g_clock - r->gagAt < 0.5) {
			r->gagToldAt = r->gagAt;
			if (r->full) {
				++r->gagsIn;
				++r->goGags;
			}
		}
		// 1.2.16b: told (SkyrimNet) how deep he took it - once a go: when it has been out of his mouth 3 seconds (a go of 5
		// seconds or more), or every 2 minutes of a long one. Shallow, halfway, into his throat or all the way down, and
		// whether he gagged on it
		{
			if (r->full && !r->goIn) {   // (back in: a new go if it was out over 3 seconds)
				if (r->goAt < 0.0 || g_clock - r->leftAt > 3.0) {
					if (cfg.debugLog)
						logs::info("DeepFit: {:08X} - a go starts (told to SkyrimNet once it has been out 3 seconds)", recv->GetFormID());
					r->goAt = r->goToldAt = g_clock;
					r->goDeep = 0.0f;
					r->goGags = 0;
					r->goStretch = 0;
				}
			}
			r->goIn = r->full;
			if (r->full)
				r->goDeep = std::max(r->goDeep, r->depthK);
			if (r->full && r->stretchT > 1.5f)
				r->goStretch = std::max(r->goStretch, r->stretchKnot ? 2 : 1);
			const bool ended = r->goAt > 0.0 && !r->full && g_clock - r->leftAt > 3.0;
			const bool longGo = false;   // (1.2.16b: once a go, when it ends - no more every 2 minutes)
			if (ended && r->leftAt - r->goToldAt < 5.0) {   // (too short to tell, or told a moment ago)
				if (cfg.debugLog)
					logs::info("DeepFit: {:08X} - a go ends after {:.1f} s - too short to tell", recv->GetFormID(), r->leftAt - r->goToldAt);
				r->goAt = -1e9;
			} else if ((ended && r->leftAt - r->goAt >= 5.0) || longGo) {
				tellGo(*r, recv);
				r->goToldAt = g_clock;
				r->goDeep = r->full ? r->depthK : 0.0f;
				r->goGags = 0;
				r->goStretch = 0;
				if (ended)
					r->goAt = -1e9;
			}
		}
		// (1.2.16b: "DeepFitSN_Stretch" is part of DeepFitSN_Depth above)
		// 0.6.9k: the knot tie ends - it pops free of his lips
		if (r->tied && g_clock >= r->tieUntil) {
			r->tied = false;
			r->gagAt = g_clock;
			r->gagK = 1.2f;
			r->gagToldAt = g_clock;
			playSound("knot", recv, Config::get().soundGag);   // 0.6.9l
			snSend("DeepFitSN_KnotPop", recv, std::format("{}'s knot pops free of {}'s lips with a wet gasp.", giverName(r->giver), nameOf(recv)), 1.0f);
		}
		bellyFor(*r, recv, delta);
		chestFor(*r, recv, delta);   // 1.2.16e
		// pulled off after a long or hard go: gasping for breath, lips wet and swollen
		if (!r->full && r->leftAt > r->breathToldAt && g_clock - r->leftAt > 0.3 && g_clock - r->leftAt < 2.0 && g_clock - r->breathToldAt > 120.0) {
			const float in = static_cast<float>(r->leftAt - r->inAt);
			if (r->inAt > 0.0 && (in > 25.0f || r->deepT > 8.0f || r->gagsIn >= 3)) {
				r->breathToldAt = g_clock;
				snSend("DeepFitSN_Breathless", recv, std::format("{} pulls off {} gasping for breath, his lips wet and swollen{}.", nameOf(recv), giverName(r->giver),
				                                               r->gagsIn >= 3 ? " and his eyes watering" : ""), in);
			}
		}
		// (1.2.16b: "DeepFitSN_Deep" is part of DeepFitSN_Depth above)
		if (r->bones[kUpperCenter].valid && r->bones[kBottomCenter].valid && r->bones[kUpperCenter].node && r->bones[kBottomCenter].node) {
			// 1.2.16: his lips on his real face (the vertices at his lip bones - a rigged head's lips move by its shapes, not its
			// bones), ten times a second while he is fitted
			if (r->inScene && r->learnLm[0] >= 0 && r->beardHead.geo && r->head && g_clock - r->lipWAt > 0.1) {
				r->lipWAt = g_clock;
				std::vector<NiPoint3> fv;
				r->lipWOk = dynVerts(r->beardHead.geo.get(), fv);
				for (int q = 0; q < 4 && r->lipWOk; ++q) {
					if (r->learnLm[q] < 0 || static_cast<std::size_t>(r->learnLm[q]) >= fv.size()) { r->lipWOk = false; break; }
					r->lipW[q] = drawnAt(*r, fv[r->learnLm[q]], r->learnSk[q]);   // (1.2.16: as drawn - its skin)
				}
			}
			MouthFrame m{ (r->bones[kUpperCenter].node->world.translate + r->bones[kBottomCenter].node->world.translate) * 0.5f, r->fy, r->fz, g_clock };
			if (r->lipWOk && g_clock - r->lipWAt < 0.5) {
				for (int q = 0; q < 4; ++q) m.lips[q] = r->lipW[q];
				m.lipsOk = true;
			} else if (r->nspecs() > 7 && r->bones[6].valid && r->bones[7].valid && r->bones[6].node && r->bones[7].node) {
				m.lips[0] = r->bones[kUpperCenter].node->world.translate;
				m.lips[1] = r->bones[kBottomCenter].node->world.translate;
				m.lips[2] = r->bones[6].node->world.translate;
				m.lips[3] = r->bones[7].node->world.translate;
				m.lipsOk = true;
			}
			m.inMouth = r->full;
			m.open = std::clamp(r->morph[0] / 100.0f, 0.0f, 1.0f);
			m.depth = r->full ? std::max(r->depthPrev, 0.0f) : 0.0f;
			m.seal = g_clock - r->lastGapAt < 1.0 ? std::clamp(1.0f - std::max(0.0f, r->lastGapC) / 1.5f, 0.0f, 1.0f) : -1.0f;
			m.gagAt = r->gagAt;
			m.gulpAt = r->gulpAt;
			m.popAt = r->popAt;
			std::lock_guard lk(g_mouthFrameLock);
			g_mouthFrames[recv->GetFormID()] = m;
		}
		lap.mark(Prof::Shapes);
		updateTeeth(*r, recv, delta);
		hideTeeth(*r, recv, delta);
		hideBrows(*r, recv, delta);   // 1.2.14
		shapeCalStep(*r, recv);   // 1.2.16
		{   // 1.2.16: the scene itself over (OStim / SexLab says he is out of it - or, outside scenes, the shaft gone)
			const bool sceneOn = cfg.sceneOnly ? live.contains(recv) : r->inScene;
			calibIdle(*r, recv, sceneOn);   // the watched scene is over
			learnIdle(*r, recv, sceneOn);   // what this scene taught is kept
		}
		if (r->inScene)
			guardFaceParts(*r, recv);   // 1.2.14
		if (r->inScene) {
			makeCornerPull(*r, recv);   // 1.2.16
			makeLipShapes(*r, recv);    // 1.2.16
			makeRingShapes(*r, recv);   // 1.2.16z
			askSceneKind(*r, recv);     // 1.2.16z
		} else if (r->sceneGen >= 0 || r->sceneKind != 0) {
			r->sceneKind = 0;
			r->sceneGen = -1;
			std::lock_guard lk(g_kindLock);   // (the last scene's kind not read back next time)
			g_kindOf.erase(recv->GetFormID());
		}
		lap.mark(Prof::Rig);
		rigMouth(*r, recv, delta);   // 0.5.4
		lap.mark(Prof::Beards);
		beardsFor(*r, recv, delta);   // 0.5.0
		lap.mark(Prof::Tail);
		if (recv->IsPlayerRef())
			updateTestShaft(*r);   // 0.4.0: the test schlong, shown
		if (r->full && main && mainP) {   // 0.4.0: what the menu shows
			char buf[512];
			std::string shapeTxt = "shape: ";
			if (r->shapeFromAnatomica && g_clock - r->shapeAt < 5.0)
				shapeTxt += std::string(r->shape == 3 ? "flared" : r->shape == 4 ? "knotted" : r->shape == 6 ? "ridged" : r->shape == 7 ? "segmented" : "as Anatomica says") + " (from Anatomica)";
			else if (mainP->kind >= 0)
				shapeTxt += std::string(kindName(mainP->kind)) + " (" + mainP->kindWhy + ")";
			else
				shapeTxt += "as read from his mesh";
			std::snprintf(buf, sizeof(buf), "%s with %s (%s): %s, %s; %s; tip %.1f deep, race strength x%.2f",
				recv->GetDisplayFullName(), main->GetDisplayFullName(), raceId.empty() ? "?" : raceId.c_str(), mainP->source.c_str(),
				mainP->method == 1 ? "shaft built round his bones" : "his mesh read", shapeTxt.c_str(), r->depthPrev, r->raceK);
			std::lock_guard lk(g_statusLock);
			g_status.text = buf;
			g_status.race = raceId;
			g_status.at = g_clock;
		}
	}
	lap.mark(Prof::Tail);
	static float heartbeat = 0.0f;
	heartbeat += delta;
	if (cfg.debugLog && heartbeat > 5.0f) {
		heartbeat = 0.0f;
		logs::info("DeepFit: alive - {} actors, {} with mouth bones, {} shaft verts in range", actors.size(), nRecv, nShaft);
		static double namesAt = -1e9;   // 0.5.5: and who they are, once a minute
		if (g_clock - namesAt > 60.0) {
			namesAt = g_clock;
			std::string who;
			for (auto* a : actors)
				who += std::format("{}{:08X} {}", who.empty() ? "" : ", ", a->GetFormID(), a->GetDisplayFullName() ? a->GetDisplayFullName() : "?");
			logs::info("DeepFit: actors looked at: {}", who);
		}
	}
	if (g_logTimer > 1.0f)
		g_logTimer = 0.0f;
	lap.mark(Prof::Tail);
	Prof::EndFrame(actors.size());   // z99
}

void DeepFit::CaptureKey(bool a_on) { g_capture = a_on; }
bool DeepFit::CapturingKey() { return g_capture; }
const char* DeepFit::KeyText(int a_code, int a_mods)
{
	static std::string out;
	if (a_code <= 0)
		return "none";
	static const char* kNames[] = {
		"?", "Esc", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=", "Backspace", "Tab",
		"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "[", "]", "Enter", "Ctrl", "A", "S",
		"D", "F", "G", "H", "J", "K", "L", ";", "'", "`", "Shift", "\\", "Z", "X", "C", "V",
		"B", "N", "M", ",", ".", "/", "Shift", "Num *", "Alt", "Space", "Caps Lock", "F1", "F2", "F3", "F4", "F5",
		"F6", "F7", "F8", "F9", "F10", "Num Lock", "Scroll Lock", "Num 7", "Num 8", "Num 9", "Num -", "Num 4", "Num 5", "Num 6", "Num +", "Num 1",
		"Num 2", "Num 3", "Num 0", "Num ."
	};
	std::string k;
	if (a_code < static_cast<int>(std::size(kNames))) k = kNames[a_code];
	else if (a_code == 87) k = "F11";
	else if (a_code == 88) k = "F12";
	else if (a_code == 199) k = "Home";
	else if (a_code == 200) k = "Up";
	else if (a_code == 201) k = "Page Up";
	else if (a_code == 203) k = "Left";
	else if (a_code == 205) k = "Right";
	else if (a_code == 207) k = "End";
	else if (a_code == 208) k = "Down";
	else if (a_code == 209) k = "Page Down";
	else if (a_code == 210) k = "Insert";
	else if (a_code == 211) k = "Delete";
	else k = "key " + std::to_string(a_code);
	out.clear();
	if (a_mods & 2) out += "Ctrl+";
	if (a_mods & 1) out += "Shift+";
	if (a_mods & 4) out += "Alt+";
	out += k;
	return out.c_str();
}

DeepFit::Preview& DeepFit::GetPreview() { return g_preview; }

DeepFit::TngSizes DeepFit::GetTngSizes()
{
	std::lock_guard lk(g_tngLock);
	return g_tng;
}

void DeepFit::AskTng() { g_tngAsk = true; }

int DeepFit::SoundCount(const char* a_kind)
{
	std::lock_guard lk(g_soundLock);
	return static_cast<int>(lookSounds(a_kind).files.size());
}

void DeepFit::RescanSounds()
{
	std::lock_guard lk(g_soundLock);
	g_sounds.clear();
}

bool DeepFit::AnatomicaFound() { return g_anatomica; }

std::string DeepFit::StatusText(std::string* a_race, float* a_ago)
{
	std::lock_guard lk(g_statusLock);
	if (a_race) *a_race = g_status.race;
	if (a_ago) *a_ago = static_cast<float>(g_clock - g_status.at);
	return g_status.text;
}

// 0.6.1: DeepFit's human mouth - a mouth inside his lips (palate, floor, cheeks, a short throat; the human mouth's teeth
// and tongue on DeepFit's bones) - made here as a head part of its own and added to the men's human mouth as an extra
// part, so every man whose face is built in the game gets it (no plugin). Its mesh is made hidden; DeepFit shows it
// while he is in a scene
void DeepFit::AddHumanMouth()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	auto* mouth = RE::TESForm::LookupByEditorID<RE::BGSHeadPart>("MaleMouthHumanoidDefault");
	if (!mouth)
		mouth = RE::TESForm::LookupByID<RE::BGSHeadPart>(0x00051631);
	if (!mouth) {
		logs::warn("DeepFit: the human mouth (MaleMouthHumanoidDefault) was not found - DeepFit's human mouth not added");
		return;
	}
	std::error_code ec;
	if (!std::filesystem::exists("Data\\meshes\\Actors\\Character\\Character Assets\\Mouth\\DeepFitMouthHuman.nif", ec))
		logs::info("DeepFit: DeepFitMouthHuman.nif is not a loose file (fine if it is packed in a BSA)");
	auto* factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::BGSHeadPart>();
	auto* hp = factory ? static_cast<RE::BGSHeadPart*>(factory->Create()) : nullptr;
	if (!hp) {
		logs::warn("DeepFit: could not make a head part - DeepFit's human mouth not added");
		return;
	}
	hp->SetFormEditorID(kHumanMouthName);
	hp->SetModel("Actors\\Character\\Character Assets\\Mouth\\DeepFitMouthHuman.nif");
	hp->morphs[RE::BGSHeadPart::MorphIndices::kDefaultMorph].SetModel("Actors\\Character\\Character Assets\\Mouth\\DeepFitMouthHuman.tri");
	hp->type = RE::BGSHeadPart::HeadPartType::kMisc;
	hp->flags = RE::BGSHeadPart::Flag::kMale;
	hp->flags.set(RE::BGSHeadPart::Flag::kIsExtraPart);
	hp->validRaces = mouth->validRaces;
	hp->textureSet = nullptr;
	for (auto* x : mouth->extraParts)
		if (x == hp)
			return;
	mouth->extraParts.push_back(hp);
	logs::info("DeepFit: DeepFit's human mouth added to {} as an extra part (form {:08X})", mouth->GetFormEditorID() ? mouth->GetFormEditorID() : "the human mouth", hp->GetFormID());
}

// 0.6.9c: a save starts / finishes loading (main.cpp's SKSE messages)
// 0.6.9k: DeepFitNative.MawText(Actor) - and SkyrimNet's decorator deepfit_maw(actorUUID) on it
bool DeepFit::RegisterPapyrus(RE::BSScript::IVirtualMachine* a_vm)
{
	if (!a_vm)
		return false;
	a_vm->RegisterFunction("MawText", "DeepFitNative", SNMawText);
	return true;
}
namespace
{
	std::atomic<int> g_snState{ 0 };   // 0 not tried, 1 asked, 2 no SkyrimNet
	void registerSkyrimNet()
	{
		if (!dfwin::Module(L"SkyrimNet.dll")) {
			g_snState = 2;
			return;
		}
		if (auto* tasks = SKSE::GetTaskInterface())
			tasks->AddTask([]() {
				auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
				if (!vm)
					return;
				RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
				if (scriptFunc("SkyrimNetApi", "RegisterDecorator", 3) != 1)   // 1.1.1: only with a SkyrimNet that has it
					return;
				vm->DispatchStaticCall("SkyrimNetApi", "RegisterDecorator",
					RE::MakeFunctionArguments(RE::BSFixedString("deepfit_maw"), RE::BSFixedString("DeepFitNative"), RE::BSFixedString("MawText")), cb);
				g_snState = 1;
				logs::info("DeepFit: SkyrimNet - decorator deepfit_maw asked for (DeepFitNative.MawText)");
			});
	}
}
bool DeepFit::MncFound() { return mncOn(); }
std::string DeepFit::SkyrimNetText()
{
	switch (g_snState.load()) {
	case 1:
		return "SkyrimNet: NPCs can read what DeepFit maws look like - {{ deepfit_maw(actorUUID) }} (needs Scripts\\DeepFitNative.pex).";
	case 2:
		return "SkyrimNet is not installed.";
	default:
		return "SkyrimNet: asked for once a save is loaded.";
	}
}
void DeepFit::OnGameLoad(bool a_starting)
{
	if (!a_starting)
		registerSkyrimNet();   // 0.6.9k
	g_gameLoading.store(a_starting);
	if (a_starting) {
		g_mawRegenAt = -1;
		g_mawRegenTries = 0;
		g_mawRoot = nullptr;
	} else {
		g_loadedAt = g_clock;
		g_mawRoot = nullptr;   // his face looked at again once the game runs
	}
}

// 0.6.9g: for other plugins (Anatomica): where his mouth is this frame - the middle of his lips as DeepFit has moved them,
// and his face's forward and up. false = DeepFit is not fitting his mouth (no SMP Head lips found on him)
bool DeepFit::MouthFrameOf(RE::Actor* a_actor, float* a_centre, float* a_forward, float* a_up)
{
	if (!a_actor || !a_centre)
		return false;
	MouthFrame m;
	{
		std::lock_guard lk(g_mouthFrameLock);
		auto it = g_mouthFrames.find(a_actor->GetFormID());
		if (it == g_mouthFrames.end())
			return false;
		m = it->second;
	}
	if (g_clock - m.at > 2.0)
		return false;   // not fitted lately (out of range, unloaded)
	a_centre[0] = m.c.x;
	a_centre[1] = m.c.y;
	a_centre[2] = m.c.z;
	if (a_forward) {
		a_forward[0] = m.f.x;
		a_forward[1] = m.f.y;
		a_forward[2] = m.f.z;
	}
	if (a_up) {
		a_up[0] = m.u.x;
		a_up[1] = m.u.y;
		a_up[2] = m.u.z;
	}
	return true;
}
bool DeepFit::OStrandsFound() { return osFaceStrand() != nullptr; }

// 1.2.16: for OStrands - his mouth this frame. out[18]: lips upper, lower, left corner, right corner (world, xyz each - 12),
// [12] how open (0-1), [13] how deep the shaft is (units past his lips), [14] how well his lips seal on it (0-1, -1 not
// known), [15] seconds since he last gagged, [16] seconds since he last swallowed, [17] the shaft in his mouth (1 / 0).
// false = DeepFit is not fitting him (or his lips were not found)
float DeepFit::MouthPopOf(RE::Actor* a_actor)
{
	if (!a_actor)
		return -1.0f;
	std::lock_guard lk(g_mouthFrameLock);
	auto it = g_mouthFrames.find(a_actor->GetFormID());
	if (it == g_mouthFrames.end() || g_clock - it->second.at > 2.0)
		return -1.0f;
	return static_cast<float>(std::min(g_clock - it->second.popAt, 1e6));
}

bool DeepFit::MouthStateOf(RE::Actor* a_actor, float* a_out)
{
	if (!a_actor || !a_out)
		return false;
	MouthFrame m;
	{
		std::lock_guard lk(g_mouthFrameLock);
		auto it = g_mouthFrames.find(a_actor->GetFormID());
		if (it == g_mouthFrames.end())
			return false;
		m = it->second;
	}
	if (g_clock - m.at > 2.0 || !m.lipsOk)
		return false;
	for (int q = 0; q < 4; ++q) {
		a_out[q * 3] = m.lips[q].x;
		a_out[q * 3 + 1] = m.lips[q].y;
		a_out[q * 3 + 2] = m.lips[q].z;
	}
	a_out[12] = m.open;
	a_out[13] = m.depth;
	a_out[14] = m.seal;
	a_out[15] = static_cast<float>(std::min(g_clock - m.gagAt, 1e6));
	a_out[16] = static_cast<float>(std::min(g_clock - m.gulpAt, 1e6));
	a_out[17] = m.inMouth ? 1.0f : 0.0f;
	return true;
}

extern "C"
{
	__declspec(dllexport) int DeepFit_ApiVersion() { return 4; }   // 1.2.16: 2 - DeepFit_MouthState, 3 - DeepFit_MouthPop, 4 - DeepFit_SetMouthFull
	// (game thread) 1.2.16: his mouth this frame, float[18] - see DeepFit::MouthStateOf
	__declspec(dllexport) bool DeepFit_MouthState(RE::Actor* a_actor, float* a_out) { return DeepFit::MouthStateOf(a_actor, a_out); }
	// (game thread) 1.2.16: seconds since a knot / flared head last popped out of his lips (large: never; negative: not fitted)
	__declspec(dllexport) float DeepFit_MouthPop(RE::Actor* a_actor) { return DeepFit::MouthPopOf(a_actor); }
	// (game thread) 1.2.16d: how full his mouth is (OStrands: 0 empty, 1 as much as it holds, up to 1.5) - his cheeks fill with it
	__declspec(dllexport) void DeepFit_SetMouthFull(RE::Actor* a_actor, float a_full)
	{
		if (!a_actor)
			return;
		std::lock_guard lk(g_mouthFrameLock);
		g_osMouthFull[a_actor->GetFormID()] = { a_full, g_clock };
	}
	// (game thread) the middle of his lips and his face's forward / up, world space; float[3] each, forward / up may be null
	__declspec(dllexport) bool DeepFit_MouthFrame(RE::Actor* a_actor, float* a_centre, float* a_forward, float* a_up)
	{
		return DeepFit::MouthFrameOf(a_actor, a_centre, a_forward, a_up);
	}
}

int DeepFit::RefreshLipShapes(bool looseOnly)
{
	// 1.2.16d: lip shapes an older DeepFit made are made again now, from the lip points kept beside them - before MFEE
	// reads them - so a changed shape shows from the first game start after an update
	int             made = 0, failed = 0;
	std::error_code ec;
	ringsAtStart();   // 1.2.16z: (read before DeepFit changes the file)
	if (!std::filesystem::is_directory(kLipShapesDir, ec))
		return 0;
	g_looseFilesOnly = looseOnly;
	for (auto& e : std::filesystem::directory_iterator(kLipShapesDir, ec)) {
		if (!e.is_regular_file(ec) || e.path().extension() != ".lm")
			continue;
		int         v = 0, lm[4];
		std::string tri;
		if (!readLipPoints(e.path(), v, tri, lm) || v == kLipShapesVersion)
			continue;
		std::string ext;
		float       width = 0.0f;
		if (buildLipShapes(tri, lm, ext, width)) {
			++made;
			logs::info("DeepFit: lip shapes for {} made again at the start (an older DeepFit made them)", tri);
		} else
			++failed;
	}
	g_looseFilesOnly = false;
	if (made || failed)
		logs::info("DeepFit: lip shapes - {} made again at the start{}", made,
			failed ? std::format(", {} could not be read {}", failed, looseOnly ? "yet (tried again once the game's files are up)" : "") : "");
	return made;
}


// z79: the Simple page's sliders (DeepFit_Simple.ini - not in the head profiles)
// z80: [All] for every head, then a [<profile file>] section for each head given its own set
namespace DeepFit
{
	namespace
	{
		constexpr const char* kSimpleFile = "Data/SKSE/Plugins/DeepFit_Simple.ini";
		SimpleK g_simpleK;
		bool    g_simpleRead = false;
		bool setKey(SimpleSet& s, const std::string& k, float f)
		{
			if (k == "MouthOpening") s.open = f;
			else if (k == "LipsHug") s.upper = s.lower = f;   // (z79-z82: one slider for both)
			else if (k == "UpperLip") s.upper = f;
			else if (k == "LowerLip") s.lower = f;
			else if (k == "Shape") s.shape = f;
			else if (k == "Corners") s.corners = f;
			else if (k == "LipFullness") s.full = f;
			else if (k == "ThroatBulge") s.throat = f;
			else if (k == "FaceReactions") s.face = f;
			else if (k == "MouthInside") s.inside = f;
			else if (k == "StrokeMotion") s.motion = f;
			else return false;
			return true;
		}
		std::string setText(const SimpleSet& s)
		{
			return std::format("MouthOpening = {:.2f}\nUpperLip = {:.2f}\nLowerLip = {:.2f}\nCorners = {:.2f}\nShape = {:.2f}\nLipFullness = {:.2f}\nThroatBulge = {:.2f}\nFaceReactions = {:.2f}\nMouthInside = {:.2f}\nStrokeMotion = {:.2f}\n",
				s.open, s.upper, s.lower, s.corners, s.shape, s.full, s.throat, s.face, s.inside, s.motion);
		}
	}
	std::string SimpleKey(const std::string& profileFile)
	{
		std::string k = std::filesystem::path(profileFile).filename().string();
		for (auto& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return k;
	}
	SimpleK& Simple()
	{
		if (!g_simpleRead) {
			g_simpleRead = true;
			std::ifstream in(kSimpleFile);
			std::string   line, section;
			while (std::getline(in, line)) {
				while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
				if (line.empty() || line[0] == ';')
					continue;
				if (line[0] == '[') {
					const auto e = line.find(']');
					section = line.substr(1, e == std::string::npos ? std::string::npos : e - 1);
					continue;
				}
				const auto eq = line.find('=');
				if (eq == std::string::npos)
					continue;
				std::string k = line.substr(0, eq), v = line.substr(eq + 1);
				while (!k.empty() && k.back() == ' ') k.pop_back();
				while (!v.empty() && v.front() == ' ') v.erase(v.begin());
				float f = 1.0f;
				try { f = std::stof(v); } catch (...) { continue; }
				const bool all = section.empty() || section == "All" || section == "Simple";
				if (all && k == "Advanced") g_simpleK.advanced = f > 0.5f;
				else if (all && k == "ThroatBulgeOn") g_simpleK.throatOff = f < 0.5f;   // z88
				else if (all && k == "FaceReactionsOn") g_simpleK.faceOff = f < 0.5f;
				else if (all && k == "SoundsOn") g_simpleK.soundsOff = f < 0.5f;
				else if (all && k == "CheekFillOn") g_simpleK.cheekFillOff = f < 0.5f;
				else if (all && k == "BigPartnerStretch") g_simpleK.big = std::clamp(f, 0.5f, 2.0f);
				else if (all) setKey(g_simpleK.all, k, f);
				else setKey(g_simpleK.heads[SimpleKey(section)], k, f);
			}
			std::erase_if(g_simpleK.heads, [](const auto& e) { return e.second.identity(); });
		}
		return g_simpleK;
	}
	SimpleSet SimpleFor(const std::string& profileFile)
	{
		const auto& sk = Simple();
		SimpleSet s = sk.all;
		if (!profileFile.empty()) {
			const auto it = sk.heads.find(SimpleKey(profileFile));
			if (it != sk.heads.end()) {
				const auto& h = it->second;
				s.open *= h.open; s.upper *= h.upper; s.lower *= h.lower; s.corners *= h.corners; s.shape *= h.shape; s.full *= h.full;
				s.throat *= h.throat; s.face *= h.face; s.inside *= h.inside; s.motion *= h.motion;
			}
		}
		return s;
	}
	void SaveSimple()
	{
		auto& k = Simple();
		++k.stamp;
		std::ofstream out(kSimpleFile, std::ios::trunc);
		if (!out)
			return;
		out << "; DeepFit - the Simple page: each slider scales the heads' own settings (1.00 = as each head is tuned)\n"
		    << "; [All] is every head; a section named after a head profile is that head's own (the two multiply)\n"
		    << "[All]\n" << setText(k.all) << std::format("Advanced = {}\n", k.advanced ? 1 : 0)
		    << std::format("ThroatBulgeOn = {}\nFaceReactionsOn = {}\nSoundsOn = {}\nCheekFillOn = {}\nBigPartnerStretch = {:.2f}\n",
		           k.throatOff ? 0 : 1, k.faceOff ? 0 : 1, k.soundsOff ? 0 : 1, k.cheekFillOff ? 0 : 1, k.big);
		for (const auto& [file, s] : k.heads)
			if (!s.identity())
				out << "\n[" << file << "]\n" << setText(s);
	}
}
