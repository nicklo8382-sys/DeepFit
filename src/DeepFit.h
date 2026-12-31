#pragma once

namespace DeepFit
{
	struct Preview   // 0.4.0: the test page - a made-up schlong in the player's mouth, no scene needed
	{
		bool  on = false;
		float depth = 9.0f;     // how far in its tip goes (units past his lips)
		float thick = 1.3f;     // half its height
		float width = 1.3f;     // half its width
		int   shape = 0;        // 0 plain, 1 horse (flare + medial ring), 2 knot, 3 ridged, 4 segmented, 5 a bump (0.4.1)
		bool  strokes = true;   // goes in and out
		float speed = 0.6f;     // 0.4.1: strokes a second
		float strokeLen = 0.22f;   // 0.4.1: how far it comes out each stroke (share of the depth)
		float bumpAt = 0.5f;    // 0.4.1: the bump: where along it (0 base - 1 tip) ...
		float bumpSize = 0.5f;  // ... and how much thicker there
		float up = 0.0f, side = 0.0f;       // 0.4.1: where it enters: up / to his right of the middle of his lips (units)
		float pitch = 0.0f, yaw = 0.0f;     // 0.4.1: its angle: tip up / tip to his right (degrees)
		float tilt = 0.0f;      // 0.4.1: his head tilted back (degrees) - his throat is easier to see
		int   size = -1;        // 0.4.0: -1 the sliders, 0-4 TNG's XS / S / M / L / XL, 5 the player's own TNG size (a plain shape)
		bool  show = true;      // 0.4.0: a plain schlong shown in his mouth
		bool  autoCentre = true;   // 0.4.6: kept in the middle of the open mouth (it opens downward, so the lips' middle at rest is high)
	};
	struct TngSizes   // 0.4.0: TNG's size scales (its MCM's), and the player's own size category
	{
		float scale[5] = { 0.8f, 0.9f, 1.0f, 1.2f, 1.4f };
		int   mine = -1;        // -1 not known (TNG not there, or no answer yet)
		bool  fromTng = false;
	};
	// 0.6.9k: maws chosen by hand - for the NPC picked in the console (the menu's "Selected NPC" page), for a race (the
	// "Race defaults" page), and named ones (presets) for anyone
	struct NpcMawChoice
	{
		int   tongue = 0, teeth = 0, mawTex = 0, tongueTex = 0, look = 0;
		bool  tip = false;
		float tipA = 0.8f;
		float col[3][3]{};   // inside of the mouth, tongue, tip
		float bright = 1.0f;   // times the menu's Brightness
		float wet = -1.0f;     // below 0: the menu's Wetness
	};
	struct SelectedNpc
	{
		bool         any = false;     // something is picked in the console
		bool         ok = false;      // it can have DeepFit's maw
		std::string  name, why, key;  // its name; why not; its plugin and ID
		std::string  race, raceKey;   // its race's name; its race (editor ID, lower case, no "vampire")
		int          kind = -1;       // 0 Argonian man, 1 human man, 2 human woman, 3 Khajiit man
		int          from = 0;        // 2 chosen by hand, 1 its race's, 0 picked for it
		bool         own = false;     // keeps its own mouth
		NpcMawChoice cur;
		std::string  beardKey;        // 0.6.9p: its face (its plugin and ID) - for its beards' hide list
		std::vector<std::pair<std::string, int>> beards;   // 0.6.9p: its beards (editor IDs) and whether each is hidden (1.2.5: 0 no, 1 in scenes, 2 always)
		int          profile = -1;    // 1.2.7: the head profile DeepFit fits it with (-1: none - the fallback)
		int          myProfile = -1;  // z95: the head profile your own head is fitted with (Quick Tuning's "Your head")
		std::string  headMesh;        // 1.2.7: its face mesh
		bool         female = false;  // 1.2.7: fitted as a woman's head
	};
	// 0.6.9p: beards hidden one by one (the Beards and Selected NPC pages), kept in DeepFit_HiddenBeards.ini
	struct BeardList
	{
		std::string key;
		std::vector<std::pair<std::string, int>> beards;   // (1.2.5: 0 shown, 1 hidden in scenes, 2 hidden always)
	};
	BeardList PlayerBeardList();
	void      SetBeardHidden(const std::string& a_faceKey, const std::string& a_beard, int a_mode);   // 1.2.5: 0 shown, 1 hidden in scenes, 2 hidden always
	struct RaceMaw
	{
		std::string  key, label;
		bool         lore = false;     // one of DeepFit's own (lore) races
		bool         edited = false;   // changed in the menu
		NpcMawChoice c;
	};
	SelectedNpc              GetSelectedNpc();
	void                     SetSelectedNpcMaw(const std::string& a_key, const NpcMawChoice* a_choice);   // nullptr: its default again
	void                     SetSelectedNpcOwn(const std::string& a_key, bool a_own);
	void                     RerollSelectedNpc(const std::string& a_key);
	std::vector<RaceMaw>     GetRaceMaws();
	void                     SetRaceMaw(const std::string& a_key, const std::string& a_label, const NpcMawChoice* a_choice);   // nullptr: the lore one again (or none)
	bool                     RaceMawsOn();
	void                     SetRaceMawsOn(bool a_on);
	std::vector<std::string> MawPresetNames();
	bool                     GetMawPreset(const std::string& a_name, NpcMawChoice& a_out);
	void                     SetMawPreset(const std::string& a_name, const NpcMawChoice* a_choice);   // nullptr: deleted
	bool        RegisterPapyrus(RE::BSScript::IVirtualMachine* a_vm);   // 0.6.9k: DeepFitNative.MawText (SkyrimNet's deepfit_maw)
	std::string SkyrimNetText();
	bool        MncFound();   // 0.6.9k: More Nasty Critters (MoreNastyCritters.esp) is loaded
	TngSizes GetTngSizes();
	int      SoundCount(const char* a_kind);
	float    MouthPopOf(RE::Actor* a_actor);   // 1.2.16: for OStrands (DeepFit_MouthPop)
	bool     MouthStateOf(RE::Actor* a_actor, float* a_out);   // 1.2.16: for OStrands (DeepFit_MouthState, float[18])
	bool     MouthFrameOf(RE::Actor* a_actor, float* a_centre, float* a_forward, float* a_up);   // 0.6.9g: for Anatomica (DeepFit_MouthFrame)
	bool     OStrandsFound();   // 0.6.9g: OStrands with face strands (drool)
	bool     AnatomicaFound();   // 0.4.4   // 0.4.4: sound files found for gulp / gag / gasp
	void     RescanSounds();
	void     AskTng();          // asks TNG again (on the game's thread, next frame)
	Preview& GetPreview();
	void     RequestHeadReload();
	void     ResetHeadTurn();   // 1.2.16: head alignment - every turned head put back
	// 1.2.4: High Poly Head copies (another mod's copy of High Poly Head's heads, without the mouth bones)
	void     RequestHphScan(bool a_add = false);   // the menu's look for supported head copies (a_add: "Check now" - new ones added too); game thread, next frame
	bool     HphScanning();
	int      TriMatch(const std::string& a_headTri, const std::vector<std::string>& a_refTris);   // the reference .tri with the same vertices (-1 none)
	bool     GameFileHas(const std::string& a_relToMeshes, const std::string& a_text);         // the file (loose or in a BSA) has this text in it
	// 1.2.11: a head .tri's vertex count and size (its box), and DeepFit's morphs moved onto another head from a reference
	// head's (a head of another shape - COR's man - that no rig ships for): written on the player's PC from the head they have
	// (its shape is never shipped). Returns how well the heads lined up (the median gap, units), or -1 if it could not
	bool     TriInfo(const std::string& a_tri, int& a_verts, float a_size[3]);
	float    TransferRigTri(const std::string& a_refTri, const std::string& a_headTri, const std::string& a_outRelToMeshes,
		const std::string& a_refFeature, const std::string& a_feature, const std::vector<float>& a_refLips = {});
	inline constexpr int kRigTriVersion = 5;   // z72: 3 - the jaw shape from the head's own jaw-open; 4 - only its middle at the reference's size; 5 - the reference's at its corners
	// 1.2.14: a "guard" .tri for a face part (brows, lashes, eyes...): its own geometry and the named morphs, all zero - so MFEE,
	// which takes a morph from any .tri with the same vertex count when a part has none of its own (MorphByVertexCount), finds
	// these and leaves the part still. Returns false if it could not
	// 1.2.15: a head's mouth measured from its own shapes (for the Calibrate page): its lip corners and lip middles found from
	// its Eee / BigAah, then how far its PPA_JawWide opens the lips, PPA_LipWiden spreads the corners, PPA_LipStretch moves
	// them, the corners' span and (a rigged head) how much of a corner bone its rig morph carries
	struct MouthMeasure
	{
		bool        ok = false;
		std::string why;          // (not ok: what was missing)
		std::string tri;          // the head's .tri it was read from
		float       jaw = 0.0f, widen = 0.0f, stretch = 0.0f, span = 0.0f;
		float       cornerRig = 0.0f;   // a rigged head: the corner rig morph's peak as a share of its bone's move (0: not rigged)
	};
	MouthMeasure MeasureHead(std::size_t a_profile);
	// 1.2.15: the in-scene calibration - while a man DeepFit fits has the shaft in his mouth (the player first), how far his
	// inner lips and corners really sit from the shaft is watched for a few seconds; then his head's closing settings are
	// nudged toward lips that sit on it (Heads::ApplySceneCalibration). Press again to refine
	// 1.2.16: everything is done on one loaded character - the console's pick, or you - and his own head
	void        RequestHeadCalibration(bool feel, bool asDefault, bool allHeads);   // his head measured, his head profile set
	std::string HeadCalibrationStatus();
	std::string CalibrationTargetText();     // who, his head and its profile / group
	std::uint32_t ConsolePick(std::string& name);
	std::string ShapingNowText();   // 1.2.16: the kind of shaft DeepFit reads in his mouth (the console pick, else you) and the row in use   // 1.2.16: the actor picked in the console (0: none) and his name
	int         CalibrationTargetProfile();  // his head profile (-1: none)
	void        StartSceneCalibration(bool throat = false, int stages = 31, bool inOrder = false);   // 1.2.16 throat: the throat's settings too; 1.2.16z stages: which parts (Heads::CalStage bits); inOrder: the parts one after another, a scene each
	std::string CalibrationOrderText();
	int         SceneCalibrationStages();   // 1.2.16z: the parts being watched now (0: none)   // 1.2.16z: where "Calibrate all, in order" is ("" when not running)
	void        FinishSceneCalibration();   // 1.2.16: use what has been seen so far
	void        CancelSceneCalibration();
	bool        SceneCalibrationRunning();
	std::string SceneCalibrationStatus();
	bool     WriteGuardTri(const std::string& a_baseTri, const std::string& a_outRelToMeshes, const std::vector<std::string>& a_names);   // 1.2.12: rigs made before this are made again (the mouth bent onto the reference's)
	void     RequestBeardHandOver();   // 0.6.4: the Beards page's button - his beards' files handed to MFEE again, next frame
	int      RefreshLipShapes(bool looseOnly);   // 1.2.16d: lip shapes made by an older DeepFit made again (at the start)
	float    ThroatUnitsLimit();   // 1.2.16d: how far a throat bulge can go (units), from MFEE's own Max
	int      RemoveMadeFiles();    // 1.2.16c: the Info page - beards', guards' and made shapes' files deleted (made again as needed)
	void     LinkStaticBeards();   // 0.6.6: at data loaded - static beard parts named their expression files
	void     RequestMawUpdate();   // 0.6.5: the maw's settings changed - put on / taken off / tongue swapped, next frame
	std::string MawText();       // 0.6.5: what the maw is doing on the player (the menu)
	void        CompareRequest(int a_what);   // 1.2.17q: 1 compare the player's settings with the nearest NPC in a scene, 2 fixed, 3 not fixed, 4 stop
	bool        CompareActive();
	std::string CompareStatus();
	void        ComparePass();   // (the game's thread, each frame)
	void     RequestPlayerRefresh();  // 0.4.7: his head looked at again (after a race / head change), next frame     // 0.4.6: read the head profiles again (on the game's thread, next frame)
	std::string PlayerHeadText();
	std::string PlayerBeardText();   // 0.5.0: the player's beards and whether each can move    // 0.4.6: which head profile the player's head uses, and its bones found
	std::string StatusText(std::string* a_race = nullptr, float* a_ago = nullptr);   // 0.4.0: what DeepFit last found (the menu)
	void Install();            // frame driver (at input loaded)
	void AddHumanMouth();      // 0.6.1: DeepFit's human mouth as an extra part of the men's human mouth (at data loaded)
	void OnFrame(float delta);
	void OnGameLoad(bool a_starting);   // 0.6.9c: kPreLoadGame (true) / kPostLoadGame, kNewGame (false)
	bool MegaMouthNow();            // 0.3.0: the setting, or what the key / a mod event switched it to
	// z79: the Simple page - a few sliders that scale every head's own settings at once (1 = as each head is tuned),
	// and whether the full per-head pages are shown (Advanced). Kept in Data/SKSE/Plugins/DeepFit_Simple.ini.
	// z80: one set for all heads, and a set of its own for any head (by its profile file) - the two multiply
	struct SimpleSet
	{
		float open = 1.0f, upper = 1.0f, lower = 1.0f, corners = 1.0f, shape = 1.0f, full = 1.0f, throat = 1.0f, face = 1.0f, inside = 1.0f, motion = 1.0f;   // z81: motion; z83: upper / lower lip (was one hug), shape
		bool identity() const { return open == 1.0f && upper == 1.0f && lower == 1.0f && corners == 1.0f && shape == 1.0f && full == 1.0f && throat == 1.0f && face == 1.0f && inside == 1.0f && motion == 1.0f; }
	};
	struct SimpleK
	{
		SimpleSet all;
		std::map<std::string, SimpleSet> heads;   // by head profile file name, lower case
		bool  advanced = false;
		// z88: whole features off for every head, and how far heads may stretch for very large partners (1 = as tuned)
		bool  throatOff = false, faceOff = false, soundsOff = false, cheekFillOff = false;
		float big = 1.0f;
		bool  flagged() const { return throatOff || faceOff || soundsOff || cheekFillOff || big != 1.0f; }
		std::uint32_t stamp = 1;   // changes whenever a slider does
	};
	SimpleK& Simple();
	std::string SimpleKey(const std::string& profileFile);   // the key a head's own set is kept under
	SimpleSet SimpleFor(const std::string& profileFile);     // all heads x that head's own
	void SaveSimple();
	bool MouthNow();                // 0.3.0: DeepFit opens the mouth (setting or mod event)
	void SetMegaOverride(int a_value);
	void CaptureKey(bool a_on);      // 0.3.1: the menu waits for a key (with Shift / Ctrl / Alt) for the Mega mouth key
	bool CapturingKey();
	const char* KeyText(int a_code, int a_mods);   // "Shift+Alt+G"   // -1 = as the setting says, 0 off, 1 on // called once per frame from the frame driver
}
