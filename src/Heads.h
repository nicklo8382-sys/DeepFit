#pragma once
#include "Config.h"
namespace DeepFit { struct MouthMeasure; }   // (DeepFit.h - 1.2.16)

// 0.4.6: head profiles - one file per head in Data\SKSE\Plugins\DeepFit\Heads\*.ini. Each says which races (or head
// meshes) it is for, which bones its head has and which way each one pushes, and keeps its own copy of the per-head
// settings (the same ones the women's set keeps). A new head - another race, a custom head - is a new file; nothing
// needs compiling.
struct HeadBone
{
	std::string name;
	std::string kind;   // Lip, Corner, Nose, Throat, Cheek
	float       x = 0.0f, y = 0.0f, z = 0.0f;
};

// 1.1: a head without DeepFit's mouth bones (the game's own heads): DeepFit makes the bones itself, at these places
// (head-bone space), and moves the face with them through morphs - one per bone and direction ("DFRig<nn><axis><P|N>",
// the bone moved Units units that way at 100) in the head's DeepFit .tri
namespace Heads
{
	// 1.2.16: the throat as the in-scene calibration saw it (middle readings over the scene): how far the shaft's front stood
	// past the outside of his neck just before the swelling starts (pre) and along the swelling (poke); + = it poked out
	struct ThroatReading
	{
		bool  on = false;
		float pre = 0.0f, poke = 0.0f;
		int   nPre = 0, nPoke = 0;
		// 1.2.16 (not the throat - read with it): where his jaw alone puts his lower lip against the shaft (its shapes and
		// jaw bones, not his lip bone) - how far his lower jaw is open past the shaft (+) - and how many readings
		float jawGap = 0.0f;
		int   nJaw = 0;
		float teethClear = 0.0f;   // 1.2.16b: a beast's teeth stand at his lips - his upper lip and jaw kept this much further off the shaft
		int   nFast = 0, nFastIn = 0;
		float upPoint = 0.0f;   // 1.2.16z: the upper lip read by its lip point (its bone) - beside the lip itself
		int   nUpPoint = 0;
		bool  muzzle = false;   // 1.2.16z: a muzzle / snout / jaw bone was found on him
		int   stages = 0x1F;            // 1.2.16z: which parts this run may change (CalStage bits) - the rest is left as it is   // 1.2.16z: readings taken on a fast stroke, and how many of them had a lip inside the shaft (the lips lagging)
	};
}
struct RigBone
{
	std::string name;
	float       at[3]{};
};

struct HeadProfile
{
	std::string              name;         // shown in the menu
	std::string              file;         // the .ini it came from (its settings are saved back there)
	std::vector<std::string> races;        // race editor IDs, lower case ("*" = every race)
	std::vector<std::string> meshes;       // head mesh file names, lower case ("maleheadargonian.nif")
	int                      sex = 0;      // 0 men, 1 women, -1 both
	std::vector<HeadBone>    bones;        // bones it adds or changes (the rest keep DeepFit's own list)
	float                    jawDrop = 4.1f;    // 0.4.6: how far his lower lip drops with the jaw fully open (units; the test centres in it)
	int                      jawPhoneme = -1;   // 0.4.5: a head without DeepFit's morphs opens its jaw with this phoneme (BigAah = 1)
	// 0.5.5: a head with no lip bones that opens with a skeleton jaw bone (a werewolf's): where its lips are (head-bone space),
	// the jaw bone DeepFit turns, and how far at a full jaw (degrees)
	std::string              jawBone;
	bool                     hasLips = false;
	float                    upperLipAt[3]{}, lowerLipAt[3]{};
	float                    jawBoneDeg = 30.0f;
	std::vector<RigBone>     rig;              // 1.1: [Rig] - bones DeepFit makes on a head that has none
	float                    rigUnits = 8.0f;
	bool                     hidden = false;   // 0.5.7: "Hidden = 1" - still used, but not shown in the menu
	std::string              group;            // 1.2.1: "Group = ..." - the menu's folder (High Poly Head, the game's own heads...)
	bool                     custom = false;   // 1.2.1: "Custom = 1" - added from the menu, and can be deleted there
	std::string              headTri;          // 1.2.4: a High Poly Head copy's own .tri (its MFEE line is taken out when it is deleted)
	std::string              rigTri;           // 1.2.4: ... and the rig .tri that line hands it
	std::string              type;             // 1.2.4: "Type = High Poly Head" - a custom head's kind (the menu's folder under Custom heads)
	std::string              source;           // 1.2.4: "Source = Children of the Hist" - the mod (plugin) its head part comes from
	bool                     autoAdded = false;   // 1.2.4: "Auto = 1" - added by DeepFit's look at the game's start
	std::string              settingsFrom;     // 1.2.4: a supported head copy - the profile file its settings came from (empty: the main set)
	bool                     ownShaping = false;   // 1.2.16: "OwnShaping = 1" - its own schlong shaping rows, not its group's
	bool                     locked = false;        // 1.2.16: "Locked = 1" - calibration, group defaults and learning never change it (the user's own tuning)
	bool                     followGroup = false;   // 1.2.15: "FollowGroup = 1" - takes its group's default settings (Calibrate page)
	Config                   cfg;          // its per-head settings (shared settings come from the main set)
};

// 1.2.1: a head in the load order that no head profile covers (a custom race's head - UBE and the like): its face mesh,
// the races its head parts are for, and whether DeepFit has seen it on someone
struct HeadCandidate
{
	std::string              name;   // its head part's editor ID (the first one, when several share the mesh)
	std::string              mesh;   // its face mesh, as the head part names it, lower case ("actors\\character\\ube\\malehead.nif")
	std::vector<std::string> races;  // race editor IDs, lower case
	int                      sex = 0;   // 0 men, 1 women, -1 both
	bool                     seen = false;
	std::string              tri;               // 1.2.4: its expression .tri, as the head part names it (what MFEE's lines name)
	int                      hphKind = -1;      // 1.2.4: a copy of this High Poly Head kind without the mouth bones (HphKinds())
	bool                     hphCopy = false;   // 1.2.4: a High Poly Head profile covers it by its file name, but it has no bones
	std::string              source;            // 1.2.4: the plugin its head part comes from, without ".esp" ("Children of the Hist")
};

// 1.2.4: a High Poly Head head DeepFit can drive on another mod's copy of it that has no mouth bones (CoDB's and the
// like): Data\SKSE\Plugins\DeepFit\HPH Rig\*.ini - its rig .tri (High Poly Head's DeepFit morphs + the rig morphs, made
// from High Poly Head's own bone weights), its [Bones] / [Rig], and the High Poly Head profile its settings start from
struct HphRigKind
{
	std::string name;           // "Human female"
	std::string file;           // the template .ini
	std::string tri;            // its rig .tri (meshes-relative, as MFEE's lines name it)
	std::string settingsFrom;   // a profile file in Heads\ whose [Settings] a new copy starts with
	std::string firstBone;      // a bone a copy WITH the bones has in its .nif (such a copy needs no rig)
	std::string jawDrop;        // its High Poly Head profile's JawDrop (how far the lower lip drops), if any
	std::string type = "High Poly Head";   // the head type it is a copy of (the menu's folder under Custom heads)
	int         sex = 0;
	// 1.2.11: a head of its own shape (no copy of a head DeepFit ships a rig for - COR's man): "Transfer = <reference .tri>"
	// - its rig .tri is made on the player's PC from the head they have (Verts / Size tell it; the reference's morphs moved
	// onto it), never shipped. tri is then the reference
	bool        transfer = false;
	int         verts = 0;
	std::vector<int> vertsAlt;   // COTR: "Verts = 3127, 12206" - more vertex counts of the same head (High Poly COTR's subdivided COR head)
	float       size[3]{};
	std::string feature = "PPA_JawWide";   // the reference's jaw morph, matched against the head's own BigAah
	std::vector<float> lips;   // 1.2.12: "Lips =" the reference's mouth corners (left, right) and upper / lower lip middles (12 numbers)
	// z99z: "HeadTri =" the game's own expression .tri of the head it is a copy of. A copy that still uses that same .tri
	// (Sofia: her own folder's femalehead.nif, the game's FemaleHead.tri) already has its rig through the Game Heads MFEE
	// file - no second line for it (MFEE would add the rig morphs twice)
	std::string gameTri;
};

namespace Heads
{
	// 1.2.1: the menu's folders, in this order (any other Group a file names comes after these, custom heads last)
	inline constexpr const char* kGroupHPH = "High Poly Head";
	inline constexpr const char* kGroupGame = "The game's own heads";
	inline constexpr const char* kGroupOther = "Other heads";
	inline constexpr const char* kGroupCustom = "Custom heads";
	inline constexpr const char* kGroupCopies = "Supported head copies";   // 1.2.5: other mods' copies of a supported head (found by DeepFit)
	std::vector<std::string>   Groups();                     // the groups the loaded profiles are in, in menu order
	std::vector<HeadCandidate> Unsupported();                // every face head part no profile covers (reads the load order)
	bool                       AddCustom(const HeadCandidate& c, std::string& file);   // writes Heads\Custom - <name>.ini
	bool                       DeleteCustom(const std::string& file);                  // only a "Custom = 1" file
	void                       NoteSeen(const std::string& headMesh);                   // a face mesh DeepFit looked at
	// 1.2.4: High Poly Head copies without the mouth bones
	const std::vector<HphRigKind>& HphKinds();
	void                       ScanHphCopies(bool add = false);   // (game thread) every face head part's .tri compared with the supported heads' (add: new copies added too)
	int                        HphScanGeneration();   // goes up when a scan is done
	bool                       AddHphCopy(const HeadCandidate& c, std::string& file, bool automatic = false);   // a custom profile with the rig + its MFEE line
	// 1.2.4: at the game's start (when it has settled) DeepFit looks for copies by itself, a few head parts a frame, and
	// adds the new ones - "HPH copies.ini" keeps what it has looked at, what was deleted (not added again) and the switch
	bool                       HphAuto();
	void                       SetHphAuto(bool on);
	bool                       HphAutoStep();   // (game thread) true once this game's look is done
	// 1.2.4: a supported head copy's settings taken again from the head it copies (as they are now) - the menu's button.
	// What it copies from ("Argonian (High Poly Head)", or the main set); empty = not a copy
	std::string                CopySourceName(std::size_t profile);
	bool                       CopySourceSettings(std::size_t profile);
	const char*                HphDir();
	void                      Load();                      // reads every profile (the main set must be loaded first)
	std::vector<HeadProfile>& All();
	int                       Generation();                // goes up on every Load (receivers then look again)
	// the profile for this head: its race's editor ID, its face mesh's file path, and whether it is a woman's (-1 = none)
	int                       Find(const std::string& raceEditorID, const std::string& headMesh, bool female);
	void                      SyncAll();                   // the shared settings changed: every profile takes them
	const char*               Dir();
	// 1.2.7: one character's own settings over his head's (a scar or a piercing: a mouth a little unlike the others with
	// that head). Only the settings that differ from the head's are kept (DeepFit_NPCSettings.ini, a section per character),
	// so the rest still follow the head's as it is changed. The key is his face's (plugin|ID), as the maw and beards use
	Config*                   NpcConfig(const std::string& key, int profile);   // his settings (nullptr: he has none of his own)
	Config*                   NpcMake(const std::string& key, int profile, const std::string& name);   // starts from his head's
	void                      NpcSave(const std::string& key);   // keeps what differs from his head's now
	void                      NpcDrop(const std::string& key);   // back to his head's
	int                       NpcDiffCount(const std::string& key);   // how many of his settings differ from his head's
	std::uint32_t             NpcStamp();                  // goes up when any character's or head's settings change
	void                      HeadSettingsChanged();
	// 1.2.15: the Calibrate page. A head's group: its Type (a copy's kind - High Poly Head, COR...) or else its menu folder.
	// Each group can have a default set (Heads\Groups\<group>.ini); heads that follow it take it. Calibrating measures a
	// head's own mouth shapes (DeepFit::MeasureHead) and sets the settings that follow from them - JawUnits, LipUnits,
	// WidenUnits and a rigged head's corner strength - scaled from High Poly Head's human man's (with feel: the reach and
	// closing settings too, scaled by how wide its mouth is)
	std::string               GroupKey(const HeadProfile& h);
	// 1.2.16: schlong shaping - per head group (like its lips / mouth settings) and per kind of shaft ("thick-knot"): how much
	// further each lip comes onto the shaft, how far the lips stretch past it and how much the throat swells, on top of the
	// head's settings. Learned by itself from scenes (when that is on) or set by hand; a head can have its own instead
	// ("Own shaping"). Kept in Data\SKSE\Plugins\DeepFit\Shaping.ini.
	struct Learned
	{
		float up = 0.0f, lo = 0.0f, corner = 0.0f;   // + : the lip brought further onto the shaft (upper down, lower up, corners in)
		float stretch = 0.0f;                         // + : the lips stand further off the shaft (units)
		float throat = 0.0f;                          // + : the throat swells more (x 1 + this)
		float upD = 0.0f, loD = 0.0f, cornerD = 0.0f; // on deep strokes, on top of the above (by how deep: 0 shallow - 1 deep)
		// how his lips react as a thicker part (a knot, a flared head, a ridge) passes them - by hand, not learned (DF_LipBulge,
		// DF_LipRollOut / In: shapes DeepFit makes for his face). A row never set starts from its kind's defaults (KindDefaults)
		float bulge = 0.0f, roll = 0.0f, ripple = 0.0f;
		int   scenes = 0;                             // scenes it was learned from (0 and nothing set: not in use)
		bool  locked = false;                         // learning leaves this row alone (set by hand)
		bool  set() const { return scenes > 0 || up != 0.0f || lo != 0.0f || corner != 0.0f || stretch != 0.0f || throat != 0.0f || upD != 0.0f || loD != 0.0f || cornerD != 0.0f; }
	};
	extern const char* const kShaftClasses[12];
	Learned                                        KindDefaults(const std::string& cls);   // a row's Bulge / Roll / Ripple before it is set                                                  // every kind of shaft, in menu order
	std::string                                    ShaftClass(float tallAtLips, int shape);   // "thin-plain", "thick-knot"...
	std::string                                    ShapingKey(std::size_t i);                 // its group, or the head itself with "Own shaping"
	Learned                                        LearnedFor(std::size_t i, const std::string& cls);
	// gaps: + = off the shaft; the deep ones (NAN = not enough deep strokes) set the deep columns
	void                                           Learn(std::size_t i, const std::string& cls, float gapUp, float gapLo, float gapCorner, float deepUp, float deepLo, float deepCorner, int readings, std::string& report);
	// 1.2.16: the two rows either side of this thickness, blended (a shaft between thin and normal takes some of each); dominant: the one it is nearest
	Learned                                        BlendedFor(std::size_t i, float tallAtLips, int shape, std::string& dominant, float& share);
	std::vector<std::pair<std::string, Learned>>   LearnedAll(std::size_t i);
	void                                           ForgetLearned(std::size_t i);
	void                                           ApplyLearned(Config& c, const Learned& l, float deep = 0.0f, bool rigged = false);   // the head's settings with it added (not saved); deep 0-1
	bool                                           ExportShaping(const std::string& key, std::string& where);   // Shared\Shaping - <key>.ini
	std::vector<std::string>                       SharedShaping();                                             // such files in Shared
	bool                                           ImportShaping(const std::string& key, const std::string& file, std::string& report);
	// the Schlong shaping page: a group's (or a head's) rows, by key
	Learned                                        ShapingRow(const std::string& key, const std::string& cls);
	void                                           SetShapingRow(const std::string& key, const std::string& cls, const Learned& l);
	void                                           ForgetShaping(const std::string& key);
	void                                           SetOwnShaping(std::size_t i, bool on);
	std::uint32_t                                  ShapingStamp();   // changes whenever a row does (the game re-reads)
	// 1.2.16: sharing a tuned head - Data\SKSE\Plugins\DeepFit\Shared\<profile file>.ini ([Settings] only)
	bool                     ExportHead(std::size_t i, std::string& where);
	std::vector<std::string> SharedFor(std::size_t i);   // file names in Shared made for this head
	bool                     ImportHead(std::size_t i, const std::string& file, std::string& report);   // the head's settings with it added (not saved)
	std::vector<std::string>  GroupKeys();
	bool                      GroupDefaultExists(const std::string& key);
	bool                      CalibrateHead(std::size_t i, bool feel, std::string& report);
	// 1.2.16: head i's settings from a mouth measured on a loaded character (the console's pick, or you); asDefault: also its
	// group's default; allHeads: and every head of the group takes that default
	bool                      ApplyHeadMeasure(std::size_t i, const DeepFit::MouthMeasure& m, bool feel, bool asDefault, bool allHeads, const std::string& race, bool fem, std::string& report);   // 1.2.16 race: the character's (an Argonian's / a Khajiit's feel from that race's own head)
	bool                      CalibrateGroup(const std::string& key, bool feel, bool allHeads, std::string& report);   // allHeads: every head of it takes it (not only those following it)
	bool                      SaveAsGroupDefault(std::size_t i, std::string& report);   // this head's settings become its group's default (followers take them)
	void                      SetLocked(std::size_t i, bool on);   // 1.2.16
	void                      SetFollowGroup(std::size_t i, bool on);                 // on: takes the group default now (and its own measured settings)
	// 1.2.15: the in-scene calibration's result for head i: the average gaps (units; + = off the shaft, - = into it) of the
	// upper / lower inner lip and the corners, the shaft's height at the lips
	bool                      ApplySceneCalibration(std::size_t i, float gapUp, float gapLo, float gapCorner, float shaftTall, float maxStep, const ThroatReading& throat, std::string& report);   // 1.2.16 maxStep: how far each setting may move (0.5 - 1)
	// 1.2.16z: calibration in parts - the jaw first, then how the lips move, the corners, the throat, and the lips' shaping last
	// (each part's readings depend on the parts before it). Each part remembers how far off its lips were before its last change:
	// if the next run of that part finds them further off, it puts its own last change back
	enum CalStage : int { kStJaw = 1, kStLips = 2, kStCorners = 4, kStThroat = 8, kStShaping = 16, kStAll = 31 };
	struct StageStatus { int state = 0; std::string last; int disp = 0; };   // state: 0 not run, 1 changed - needs another scene, 2 settled, 3 last change put back, 4 no readings. disp: 0 not run, 1 set by the full run, 2 just ran, 3 step skipped, 4 requires running again
	StageStatus               CalStageStatus(std::size_t i, int stage);
	const char*               CalStageName(int stage);
	void                      ResetCalStages(std::size_t i);
	bool                      CanUndoCalibration();
	void                      UndoCalibration(std::string& report);       // (a head profile's settings were saved)
}
