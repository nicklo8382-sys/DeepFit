#pragma once

// 0.6.8b: fleshy colour presets for the maw (the inside of the mouth, the tongue) - the Mouth colour page's list, and NPCs' choices
struct MawPreset
{
	const char* name;
	float       maw[3], tongue[3];
};
inline constexpr MawPreset kMawPresets[] = {
	{ "Dragon", { 0.77f, 0.34f, 0.35f }, { 0.84f, 0.50f, 0.55f } },
	{ "Natural pink", { 0.80f, 0.46f, 0.49f }, { 0.86f, 0.54f, 0.58f } },
	{ "Pale", { 0.86f, 0.66f, 0.66f }, { 0.88f, 0.62f, 0.66f } },
	{ "Rose", { 0.72f, 0.30f, 0.40f }, { 0.82f, 0.42f, 0.52f } },
	{ "Deep red", { 0.55f, 0.12f, 0.15f }, { 0.70f, 0.25f, 0.30f } },
	{ "Maroon", { 0.38f, 0.10f, 0.14f }, { 0.55f, 0.20f, 0.26f } },
	{ "Dusky mauve (DegenMaw)", { 0.37f, 0.27f, 0.29f }, { 0.30f, 0.24f, 0.56f } },
	{ "Plum", { 0.40f, 0.18f, 0.32f }, { 0.56f, 0.28f, 0.50f } },
	{ "Violet", { 0.36f, 0.20f, 0.45f }, { 0.45f, 0.30f, 0.70f } },
	{ "Blue tongue", { 0.62f, 0.28f, 0.32f }, { 0.24f, 0.36f, 0.72f } },
	{ "Dark", { 0.20f, 0.12f, 0.14f }, { 0.40f, 0.22f, 0.28f } },
	{ "Black", { 0.10f, 0.07f, 0.08f }, { 0.28f, 0.18f, 0.24f } },
};
inline constexpr int kMawPresetCount = static_cast<int>(sizeof(kMawPresets) / sizeof(kMawPresets[0]));

struct Config
{
	// general
	bool  enabled = true;
	bool  debugLog = false;
	bool  timingLog = false;   // z99: once a minute, what each part of DeepFit's frame took (for finding what is slow on a setup)
	float maxPartnerDistance = 150.0f;  // units between receiver head and partner pelvis before we bother
	float smoothSpeed = 25.0f;          // 1/s, how fast bones chase their target
	float cacheRefreshSeconds = 2.0f;   // how often shaft vertex caches are rebuilt

	// lips
	float lipMargin = 0.08f;       // gap kept between lip surface and shaft surface
	float lipDepthSlab = 0.8f;     // +- along the mouth axis: shaft verts that count for a lip bone
	float lipLaneWidth = 0.6f;     // +- across the lip: shaft verts that count for a lip bone
	float upperLipMax = 1.5f;      // max push of the upper lip bones
	float lowerLipMax = 2.2f;      // max push of the lower lip bones
	float cornerMax = 1.2f;        // max sideways push of the corner bones
	float stretch = 0.0f;          // 0.1.4: lips pushed this much further than the shaft's surface (stretched round it)
	float minOpen = 1.2f;          // 0.1.4: with a shaft in his mouth each lip opens at least this far
	float minCorner = 0.8f;        // 0.1.4: ... and each corner spreads at least this far
	// 0.2.0: the mouth itself (SMP Head's MFEE morphs PPA_JawWide / PPA_LipStretch / PPA_LipWiden / PPA_TH1-3) -
	// DeepFit opens it to the shaft's thickness at the lips (closes it again round a slimmer one), or as wide as it goes
	bool  mouthMorphs = true;      // DeepFit drives the mouth morphs (turn off to leave them to PPA or another mod)
	bool  megaMouth = false;       // as wide as the morphs go, whatever the shaft
	int   megaKey = 0;             // 0.3.0: a key that switches Mega mouth on / off in game (DirectInput scan code, 0 = none)
	int   megaKeyMods = 0;         // 0.3.1: with Shift (1) / Ctrl (2) / Alt (4) held
	float mouthExtra = 3.0f;       // opened this much more than the shaft is thick
	float jawUnits = 10.0f;         // how far PPA_JawWide at 100 opens the jaw (units)
	float lipUnits = 8.0f;         // how far PPA_LipStretch at 100 rounds the lips out
	float widenUnits = 5.0f;       // how far PPA_LipWiden at 100 spreads each corner
	float morphMax = 300.0f;       // the most any of them is set to (MFEE's own Max caps it too)
	int   morphLerpMs = 30;        // MFEE blend time for each change (1.2.16z: 120 -> 30 - the shapes go straight to MFEE now, so less blend is needed to keep the jaw with the lips)
	bool  throatMorphs = false;    // PPA_TH1-3 by how deep the tip is (0.3.5: off by default, DF_Throat1-5 instead)
	float throatMorphMax = 120.0f; // 0.3.4: the throat morphs' own most (they share one smooth ridge; MorphMax still caps it)
	float throatFrom = 5.0f;       // 0.3.4: tip this deep (units past the lips) = the throat starts to swell
	float throatFull = 14.0f;      // 0.3.4: this deep = the whole ridge is out
	float lipRound = 0.6f;         // 0.3.8: how much of the lip-rounding morph is used (the rest of the opening goes to the sides)
	float mouthWideGain = 1.0f;    // 0.3.8: DF_MouthWide - units each corner goes out per unit needed
	float mouthWideMax = 1.8f;     // 0.3.8: the most each corner goes out (units)
	float cornerOpen = 0.12f;      // 0.3.8: corners also go out by this share of how far the mouth is open
	bool  guessRigs = true;        // 0.4.0: a skeleton DeepFit does not know: its schlong bones guessed from their names
	bool  anyMeshAtLips = false;   // 0.4.0: still nothing: any of his mesh that reaches the lips counts (heavier)
	bool  throatAxisFit = true;    // 0.4.0: measure the shaft along its own line (angled / bent shafts)
	float cheekGain = 1.0f;        // 0.4.0: a shaft pushed to one side bulges that cheek (units per unit past CheekInner)
	float cheekMax = 1.2f;
	float cheekInner = 1.6f;
	float cheekSpread = 0.0f;      // 1.2.16c: both cheeks fill as the corners spread (share of CheekMax at the corners' full spread; 0 = off)
	float boneShaftThick = 0.0f;   // 1.2.16c: a shaft read from his bones (his mesh reads wrong) is taken this thick across (0 = as read)       // 0.4.0: room inside his mouth to each side before the cheek is pushed
	float gulpSize = 1.2f;         // 0.4.0: a swallow running down his throat (units; 0 = off) - Anatomica's gulps
	float gulpTime = 0.7f;         // seconds from chin to neck
	float gagJaw = 25.0f;          // 0.4.0: a gag drops his jaw this much more (morph), ...
	float gagSqueeze = 0.4f;       // ... and tightens his throat by this share
	float gagTime = 0.9f;
	float shapeRidge = 0.6f;       // 0.4.0: a ridged schlong's ridge down his throat (units)
	float shapeKnob = 0.7f;        // 0.4.0: a segmented schlong's knobs (units)
	// 0.6.5: DeepFit's own Argonian maw (DeepFit.esp) on the player, its tongue and colours
	bool        mawOn = true;
	bool        mawSceneOnly = false;                  // 0.6.9j: DeepFit's maw only in an OStim / SexLab scene - his own mouth outside it
	float       mawBright = 1.0f;                      // 0.6.9j: how bright the inside of the mouth and the tongue are (their colour x this)
	float       beardSolidFollow = 0.7f;               // 0.6.9j: how far a solid part (horn, hook...) in the beard slot follows the face under it
	int         mawTongue = 0;                         // 0 normal, 1 long, 2 forked, 3 broad, 4 pointed (0.6.8), 5 thick, 6 serpent (0.6.8)
	int         mawTongueTex = 0;                      // 0.6.8: the tongue's own texture: 0 natural (1.2.16c: the default), 1 velvet, 2 smooth, 3 rough, 4 scaled, 5 ridged, 6 two-tone, 7 dragon
	float       mawColour[3] = { 0.77f, 0.34f, 0.35f };   // the inside of the mouth (0.6.8: the dragon's, the default)
	float       tongueColour[3] = { 0.84f, 0.50f, 0.55f };
	bool        npcMaws = true;                        // 0.6.8: DeepFit's maws on NPCs whose faces are built in game, each its own
	bool        npcPresets = false;                    // 0.6.8b: NPCs' colours from the presets (each its own) instead of their skin
	// 0.6.8: per head (0 Argonian men, 1 human men, 2 human women, 3 Khajiit men), which tongues / mouth textures / tongue textures
	// NPCs may get (bit n = option n on the Mouth colour page). Humans: no forked or serpent tongue, no reptile mouth, no scaled tongue.
	int         npcTongues[5] = { 0x7F, 0x3B, 0x3B, 0x7F, 0x7F };   // (0.6.9l: + Khajiit women)
	int         npcMawTex[5] = { 0x7F, 0xDF, 0xDF, 0x7F, 0x7F };   // (0.6.9: humans may get the human texture)
	int         npcTongueTex[5] = { 0xFF, 0xEF, 0xEF, 0xFF, 0xFF };
	bool        tipOn = false;                         // 0.6.8: a second colour towards the tongue's tip
	float       tipColour[3] = { 0.35f, 0.10f, 0.20f };
	float       tipStrength = 0.8f;                    //   ... how strong (0-1)
	float       tipHueShift = 160.0f;                  //   ... from his skin, with "Match my skin"
	int         mawStyle = 7;                          // 0.6.7: its texture: 0 natural, 1 ribbed, 2 soft, 3 pebbled, 4 veined, 5 reptile (0.6.8), 6 dragon (0.6.8), 7 human (0.6.9; 1.2.16c: the default)
	int         teethLook = 0;                         // 0.6.9f: the teeth's look: 0 clean, 1 slightly dirty, 2 worn, 3 gold caps, 4 gappy (0.6.9g: 5 ivory .. 16 venom)
	int         npcTeethLooks[5] = { 0x10867, 0x01A7, 0x01A7, 0x04067, 0x04067 };   // 0.6.9g: per head, the teeth looks NPCs may get (bits)
	int         vampTeeth = 0;                         // 0.6.9f: vampires' teeth - a tick per teeth shape (bit 0 as made .. 9 filed); none: as everyone else
	int         mawTeeth = 0;                          // 0.6.8: 0 as made, 1 thick, 2 fangs
	float       mawWet = 0.6f;                         // 0.6.7: how wet it looks (its shine), 0-1
	bool        mawSkinSmart = false;                  // colours from his skin (with Anatomica)
	float       mawHueShift = -80.0f, tongueHueShift = -160.0f;   // how far round the colour wheel from his skin (degrees)
	std::string mawRestore;                            // the mouth he had before (plugin|id, ...), given back when it is switched off
	bool  sceneOnly = true;        // 0.6.5: mouths fitted only in an OStim / SexLab scene (off: whenever a partner is close)
	bool  malesOnly = true;        // 0.3.7: only male mouths are fitted (women keep SMP Head's own physics / PPA)
	bool  throatShape = true;      // 0.3.5: DF_ThroatFill1-10 / DF_Throat1-10 follow the schlong's own shape (thickness along it)
	float throatBand = 0.6f;       // 0.3.5: units of shaft per throat band (10 bands, from ThroatFrom deep)
	float throatFill = 1.0f;       // 0.3.5: how far out onto the chin-to-seam line his throat fills where the shaft is (0-1)
	float throatRest = 0.6f;       // 0.3.5: an empty throat takes this much half thickness without bulging
	float throatShapeGain = 1.6f;  // 0.3.5: units of bulge per unit of shaft thickness past ThroatRest
	float throatShapeMax = 3.0f;   // 0.3.5: the most a band bulges (units)
	float throatWideUnits = 1.4f;  // 0.3.5: a shaft this much wider than tall (half width) spreads the bulge fully sideways
	float throatWideExtra = 0.3f;  // 0.3.5: every bulge this much wider anyway (0 = as wide as the shaft, 2 = most of his neck)
	float throatKeep = 0.85f;      // 1.2.16z: every part of his throat the shaft has reached stays at least this share as full as the shaft is thick at his lips
	float throatMotion = 0.4f;     // 0.3.6: a ripple that slides along his throat with every stroke (units; 0 = off)
	float throatMotionLen = 2.0f;  // 0.3.6: its length along the shaft (units)
	float throatDetail = 1.6f;     // 0.3.5: a flare / ring / knot this many times more pronounced than the shaft's own
	float rigCornerGain = 1.0f;    // 1.2.14: a rigged head (no mouth bones of its own): how far its mouth corners follow their bones (x)
	bool  browsHide = false;       // 1.2.14: his brows and lashes hidden while he is in a scene (a failsafe - a head whose brows break)
	bool  teethHide = false;       // 0.4.6: his teeth (and tongue - the TeethParts) hidden while he is in a scene (beast heads: the jaw drops past them)
	bool  teethOpen = true;        // the SMP Head teeth-open modifier (12) while the shaft is in his mouth
	int   teethMove = 1;           // 0.4.0: teeth moved down / back: 0 off, 1 while the mouth is full, 2 the whole scene (0.4.2)
	float teethDown = 0.3f;        // units
	float teethBack = 0.3f;        // units
	std::string teethParts = "teeth, mouth";   // 0.4.0: the face parts that count as teeth (part of their name, comma separated)
	bool  faceReact = true;        // 0.4.0: eyes close / brows lift with depth, clench in a gag
	float faceEyes = 0.15f;    // 1.2.12: 0.15 (eyes, brows and gag) - higher shut the eyes most of the scene
	float faceBrows = 0.15f;
	float faceGag = 0.15f;
	bool  ownFluids = false;       // 0.6.9i: DeepFit's own drool / cum strands and spills on top of OStrands' (off: OStrands alone, at the lips DeepFit places)
	bool  drool = true;            // 0.6.9g: OStrands draws drool from the corners of his mouth while he sucks
	float droolAmount = 1.0f;      //         how much (1 = about one strand every few seconds when deep)
	float droolLength = 6.0f;      //         how long a strand stretches (units)
	bool  pullStrand = true;       //         a strand left on his lower lip when the shaft comes out
	bool  finishOn = true;         // 0.6.9h: a finish in his mouth (OStim's orgasm event): spill, gulps, strands
	float finishSpill = 1.0f;      //         how much wells out of the corners and dribbles from his lip (0 = he keeps it all)
	bool  finishGulps = true;      //         he swallows it (DeepFit's gulps down his throat)
	bool  finishStrands = true;    //         strings of it inside his open mouth once the shaft is out
	float finishStrandLife = 12.0f;   //      how long they hang (seconds)
	float finishSpitChance = 0.2f;    // 0.6.9i: the chance he spits it out (over his lower lip) instead of swallowing
	float finishShowChance = 0.4f;    //         the chance he shows it first (mouth open, on his tongue), then swallows
	float finishShowHold = 2.5f;      //         how long he shows it (seconds)
	float finishChoke = 0.5f;         //         how likely he chokes on a deep one (more new to it, a big load, already full)
	bool  finishNose = true;          //         a choke or a very big deep one comes out of his nose too
	float finishPuff = 0.6f;          //         his cheeks puff out with a mouthful (units)
	bool  finishParted = true;        //         his lips stay parted a while after
	bool  finishChest = true;         //         what dribbles runs down his chin onto his chest
	bool  finishRope = true;          //         a string from his lip to the tip as it comes away
	bool  finishFacePulse = true;     //         out before it is done: the rest lands on his lips, chin and tongue
	bool  finishBySize = true;        //         a beast gives more (werewolf 2.5x, other creatures 2x)
	bool  finishPractice = true;      //         practised (Anatomica's oral experience) spills and chokes less
	bool  finishEyes = true;          //         after a deep one his eyes squeeze shut, then blink open
	bool  chanceBySize = true;        // 0.6.9k: a bigger one makes him gag / choke more often, a small one hardly at all (TNG's size)
	float sizeChanceK = 1.0f;         //         how much the size counts (0 none, 1 as made, 2 double)
	bool  snEvents = true;            // 0.6.9k: tell other mods (SkyrimNet's triggers) what happens at his mouth - DeepFitSN_* mod events
	// 0.6.9k: More Nasty Critters only (the menu section is hidden without MoreNastyCritters.esp)
	bool        critMeasure = true;      // their size (gag / choke / stretch) from the shaft DeepFit reads, not TNG
	bool        critKnotTie = true;      // a knotted finish in his throat ties his jaw open round the knot for a while
	float       critTieSecs = 8.0f;      //   how long (seconds)
	bool        critLoads = true;        // the load by kind (a horse's far more, a fox's less) instead of a flat x2
	bool        critFlareSeal = true;    // a flared finish seals his lips - he can't spit it out, it opens his jaw wider
	bool        critBelly = false;       // his belly swells with many big loads (a body morph through RaceMenu)
	std::string critBellyMorph = "PregnancyBelly";
	float       critBellyMax = 0.6f;     //   the most it is set to (0-1)
	bool        critThick = true;        // thicker / thinner cum by kind (DeepFit's own strands)
	bool        critNames = true;        // SkyrimNet's sentences name the kind ("the stallion's flared cock")
	float lipDrag = 0.35f;         // 0.4.0: lips roll out as he pulls back, tuck in as he pushes in (units)
	float lipDragSpeed = 20.0f;    // stroke speed (units a second) for the full drag
	float recoverHold = 1.0f;      // 0.4.0: after he pulls out the mouth stays open this long (s) ...
	float recoverOpen = 0.35f;     // ... this share of how open it was ...
	bool  recoverGulp = true;      // ... then he swallows
	bool  autoGagGulp = true;      // 0.4.0: gags and swallows by DeepFit itself (Anatomica's come first)
	float autoDeep = 4.0f;         // this far past the top of his throat counts as deep (units)
	float autoGagSpeed = 25.0f;    // a deep thrust this fast (units a second) makes him gag
	float autoGagCooldown = 3.0f;  // s
	float autoGulpHold = 1.5f;     // held deep this long (s) and he swallows
	std::string language;          // 0.6.9q: the menu's language - empty: the game's (sLanguage), "English", or a Translations file's name
	std::string raceStrength;      // 0.4.0: "RaceEditorID:0.80, OtherRace:1.20" - the partner's race scales the mouth and throat
	float raceStrengthFor(const std::string& a_race) const;
	void  setRaceStrength(const std::string& a_race, float a_k);
	void  clearRaces();
	float lipCloseMax = 2.0f;      // lips may close in this far (round a slim shaft once the jaw is open)
	float lowerLipRound = 0.5f;    // 0.4.4: the lower lip's sides pushed out and down as the jaw opens (units at a full jaw)
	float lowerLipUp = 0.0f;       // 0.4.1: the lower lip pushed up this far while the mouth is full
	bool  lipsAlongShaft = true;   // 0.4.1: the mouth opens to the shaft measured across it (not straight up and down his face)
	bool  readAfterPpa = true;     // 0.4.5: his schlong read as PPA left it last frame (its aim into the mouth), not as the animation has it
	bool  followAim = true;        // 0.4.3: a shaft whose line passes his lips is turned onto them (as PPA aims it)
	float aimRadius = 10.0f;       // ... when it passes within this many units of them
	float aimMaxDeg = 45.0f;       // ... turned at most this far
	// 1.2.16: his head turned so his mouth faces along the shaft (an animation that tips his head off the line PPA aims along)
	bool  headAim = true;          // on / off
	float headAimMaxDeg = 45.0f;   // turned at most this far
	float headAimStrength = 1.0f;  // share of the miss taken out (1 = all of it, up to the limit)
	float headAimInset = 0.0f;     // the point aimed along the shaft: this far behind his lips (0 = the lips, ~2-3 = the middle of his mouth)
	float headAimNear = 4.0f;      // only while the shaft is within this many units of his lips
	float headAimSpeed = 1.5f;     // how fast it turns (1 / seconds)
	float headAimThickLift = 2.0f; // z34: ... and this many more a unit the shaft is over 4 units tall at his lips
	float headAimLipLift = 3.0f;   // z31: his chin up this many degrees more while the shaft is in (his upper lip off a thick one)
	float headAimNeck = 0.35f;     // share of the turn his neck takes (the rest his head)
	float headAimCentre = 1.0f;    // z99e: his mouth also brought onto the shaft's middle line (share of the offset; 0 = only faces along it)
	float upperLipClose = 1.0f;    // 0.4.5: the upper lip comes down onto a shaft lower than it this many times harder (its bones are
	                               // only half weighted, so a 2-unit move shows as 1)
	bool  beardFollow = true;      // 0.5.0: beards move with the mouth (DeepFit's morphs and lip bones, from the face under them)
	float beardStrength = 1.0f;    // 0.5.0: how much (1 = as much as the face under them)
	float beardReach = 3.0f;       // 0.5.0: beard further than this from the face follows less (none past twice as far)
	bool  beardBones = true;       // 0.5.4: beards also follow DeepFit's lip bones (two morphs per bone in the beard's .tri)
	bool  beardShave = false;      // 0.5.0: the player's beard hidden while he is in a scene
	bool  beardHold = true;        // z99z: in a scene the wrap's beard moves also put in the beard's own base shape (what the game rebuilds it from)
	float lowerLipInward = 0.0f;   // 0.5.1: the lower lip feels the shaft this far further into the mouth (a shaft sloping down draws it down)
	float jawFollow = 1.0f;        // 0.5.1: a head's "Lower Jaw" bone drops this many times as far as the front of the lower lip has to
	float jawFollowMax = 2.5f;     // 0.5.1: ... at most this far
	float cornerCloseMax = -1.0f;  // 0.5.1: the corners close in round the shaft at most this far (below 0: as far as the lips, LipCloseMax)
	float openEase = 0.0f;         // 0.5.4: the jaw opens no faster than this (seconds to open fully; 0 = at once) - no jump on the way in
	float tonguePush = 1.0f;       // 0.5.4: DeepFit's mouths: the tongue pushed down by the shaft (0-1.5; 0 = it stays)
	float tongueHeight = 1.0f;     //   ... how far its top is above the floor of the mouth
	float tongueMax = 2.0f;        //   ... at most this far down
	float tongueUp = 0.8f;         // 0.5.5: ... and up to the shaft at most this far (it stays on its underside)
	float tongueLick = 0.6f;       // 0.5.5: ... licks forward along the shaft this far (0 = still)
	float tongueLickRate = 1.2f;   //   ... this many times a second
	bool  jawToUnderside = false;  // 0.5.4: the jaw opens to the shaft's underside below the lower lip, not its whole height (snouts)
	float jawFitShaft = 0.0f;      // 0.5.3: the jaw bones fit the shaft's underside at their own depth (0-1; the front bends up onto a sloping shaft)
	float cornerClose = 1.0f;      // 0.5.2: the corners come in onto the shaft's sides this many times harder
	float pullOutHold = 0.0f;      // 0.5.2: the mouth closes at most this slowly (seconds to close fully; 0 = off) - no snapping on the thin tip
	float lowerLipFull = 0.0f;     // 1.2.16c: the same for his lower lip (units)
	float lipFullByThick = 0.7f;   // 1.2.16c: fullness by how thick the shaft is at his lips (1) or by how far his jaw is open (0)
	float lipPress = 0.0f;         // 1.2.16c: his lips' inner edges pressed onto the shaft (units)
	float upperLipDrag = 0.0f;     // 1.2.16c: his upper lip drawn forward along the shaft as it pulls back (units)
	float upperLipOnto = 0.0f;     // 1.2.16z: his upper lip pushed forward along the shaft while it is in (units; forced)
	float upperLipOntoDown = -1.0f; // 1.2.16z: ... and down onto it (units; -1 = 0.6 x the forward push)
	float upperLipSkin = 0.0f;     // 1.2.16z: how far his upper lip's skin hangs below its bones - the lip kept that much further up (units; calibration sets it)
	bool  lipsNoClip = true;       // 1.2.16z: the lips open to clear the shaft at once (the easing only when they close in)
	bool  ringHead = true;         // z66: the lip ring on this head (per head - off: this head keeps the lip bones and their settings)
	bool  ringOn = false;          // 1.2.16z: the lip ring - his lips laid onto the shaft's outline all the way round (shapes made on this PC)
	float ringSpread = 0.3f;       // 1.2.16z: the lips' middles spread round the sides of the opening (0 even - 1 most)
	float ringRoll = 0.5f;         // 1.2.16z: the lips turned out round their edge (0 - 1)
	float ringUplift = 1.2f;       // 1.2.16z: the most his upper lip rises off his teeth (units) - his jaw drops the rest
	float ringCheek = 0.3f;        // 1.2.16z: his cheek's thickness outside the shaft behind his lips (units)
	float ringJawShare = 0.8f;     // 1.2.16z: how much of the opening his jaw takes (the ring the rest)
	float ringSquare = 2.6f;       // 1.2.16z: how square the opening is (2 round - 4 squarer: a flatter lower lip, fuller sides - not a V)
	float ringCornerOut = 0.6f;
	float ringCornerBack = 0.0f;   // z66: his lip corners drawn back into his face (units, up to 2)
	// z43: the shaft wrap - a last pass each frame, after MFEE and PPA: any of his face's mouth vertices inside the shaft (a smooth
	// tube along its bones, its thickness learned from its mesh) are pushed out onto it, and his lips' meeting line held onto it
	bool  wrapOn = true;
	float wrapPad = 0.08f;      // kept this far off the shaft's surface (units)
	float wrapReach = 5.0f;     // only his face within this of his mouth's middle (units)
	float wrapMaxPush = 3.0f;   // pushed out at most (units) - further in, it fades off (a misfit, not a lip)
	float wrapGrip = 0.8f;      // his lips' meeting line pulled onto the shaft (0 - 1)
	float wrapGripDist = 1.5f;  // ... from this far off it (units)
	float wrapUpperGrip = 3.0f; // z99h: his upper lip's line gripped from this much further off (a shaft riding low in his mouth)
	bool  teethOnLips = false;  // z99m: in a scene, DeepFit's teeth carried with his lips (a vanilla Argonian's floated off his jaw)
	float lowerLipCap = 2.5f;   // z99h: his lower lip's bones never pulled down more than this (0 = no cap) - past it the chin went with them
	float wrapShift = 0.0f;     // the shaft's shape slid along it (units; + towards the tip)
	float wrapDrag = 0.2f;      // his lips dragged along with the shaft as it moves (0 - 1)
	float wrapRipple = 0.3f;    // ... and how much they spring back past where they sit (0 - 1)
	float wrapLead = 1.0f;      // the shaft read this share of a frame ahead (its motion since the last - it is read a frame old)
	float wrapUpperReach = 0.15f;
	float wrapCheek = 0.8f;      // z52: his cheeks and jaw swell out at most this far to cover the inside of his mouth (units; it is pulled in for the rest) // z45: his upper lip drawn out along the shaft where it touches it (units)
	float wrapThick = 1.0f;     // the shaft's learned thickness x this
	float ringUpperClear = 0.4f;   // z42: the upper lip's line kept this far over the shaft's top (its red hangs below the line)
	float ringForward = 0.4f;      // 1.2.16z: his lips pushed forward onto the shaft (units) - his jaw and widening shapes pull them back, the upper lip caved in by its corners    // 1.2.16z: how far his corners stretch past the shaft's sides (units)
	float ringJawCap = 1.5f;       // 1.2.16z: the most his jaw opens (x its own full range; past 1 only its drop)
	float ringDistance = 1500.0f;  // 1.2.16z: the ring only for those this close to the camera (game units; you always)
	bool  ringOStim = true;        // 1.2.16z: the ring only when OStim says his scene is oral (falls back to "a shaft near his mouth" without OStim)
	int   ringMax = 3;             // 1.2.16z: ... and at most this many at once (you first, then your followers, then the nearest)
	bool  lipLoop = false;         // 1.2.16z: the lips feel the shaft - his real lips read ten times a second and each lip nudged until it sits on it
	float lipLoopGain = 0.3f;      // 1.2.16z: ... how much of what is left it takes each time (0.05 - 1)
	bool  holdMouth = true;        // 1.2.16z: while his mouth is full, the scene's mouth shapes (lip sync, breathing) are held off his face
	bool  ownShapes = true;        // 1.2.17 (stage 1): a rigged face's mouth shapes put on by DeepFit itself in the face's own update, not by MFEE
	bool  wrapBonesRest = false;  /* 1.2.19d: off - with it on and the wrap off his lips didn't open at all (they open by the bones) */    // 1.2.19c: (test) a High Poly Head face's real mouth bones left at rest while DeepFit fits it - his mouth opened by the shapes alone
	bool  mfeeDirect = true;       // 1.2.16z: the mouth's shapes handed straight to MFEE (not queued through Papyrus)
	bool  sceneKinds = true;       // 1.2.16z: OStim's scene says what kind of oral it is (deepthroating / blowjob / licking) - the strengths below
	float deepThroatK = 1.25f;     // ... deepthroating: the throat bulge this many times
	float lickOpenK = 0.6f;        // ... licking / rubbing on his face: the mouth opens this many times as far
	float lipFullRolled = 0.0f;    // 1.2.16e: lip fullness thickened in place (0) or full and rolled out (1), or a mix
	float cornerStrain = 0.0f;     // 1.2.16c: creases at his corners as they are spread wide (0-1)
	float upperLipFull = 0.0f;     // 1.2.16c: his upper lip's red kept full and rounded while it is stretched over the shaft (units)
	float mawCornerSpread = 0.6f;  // 1.2.16c: DeepFit's maw: its corners drawn in further as his lip corners spread wide (units at full spread)
	float mawCornerTuck = 0.0f;    // 1.2.16: DeepFit's maw: its corners drawn in toward the middle as the jaw opens (units) - kept behind his face's corners
	float mawTopLift = 0.0f;       // 1.2.16b: DeepFit's maw: the top of it raised toward his upper lip as the jaw opens (units) - hides a gap between them
	float mawBottomDrop = 0.0f;    // 1.2.16b: ... and the bottom of it lowered toward his lower lip (units)
	float lipSmooth = 0.0f;        // 0.4.9: each lip's bones smoothed against their neighbours (0-1; snouts - no spikes at the sides)
	float lowerLipClose = 1.0f;    // 0.4.9: the lower lip comes up onto the shaft this many times harder (a gap under a canine's shaft)
	float lipWave = 0.0f;          // 1.2.16: the lips ripple back along the jaw with each stroke - front first, the sides and corners after (units at a full-speed stroke)
	float lipBounce = 0.0f;        // 1.2.16: ... and overshoot and settle when the stroke turns (0 = none, 1 = loose)
	float suckPulse = 0.0f;        // 1.2.16: held still or stroking slowly: his side lips, corners and cheeks pull in and let go now and then (units)
	float suckRate = 1.4f;         //         seconds per pull
	float cornerPull = 0.0f;       // 1.2.16: a snout's corners drawn forward onto the shaft by DF_CornerPull (units at full; 0 = off, the shape is not made)
	float lipWrap = 0.0f;          // 1.2.16b: a snout's lips wrap round the shaft at the front - DF_LipWrap / DF_LipWrapOut, sized to the shaft (0-1; heads without the shapes ignore it)
	float upperLipMin = -2.0f;     // 1.2.16b: the least "Upper lip pulled down" calibration / learning may set (this head's floor: a Khajiit's 1.6)
	float lowerTeethDown = 0.0f;   // 1.2.16b: his lower teeth and gum drawn down into his jaw while it is full - DF_TeethDown (units, 0-2)
	float upperTeethBack = 0.0f;   // 1.2.16b: his upper teeth and gum drawn back into his mouth while it is full - DF_TeethBack (units, 0-2)
	float lowerLipTip = 0.0f;      // 1.2.16b: the front of a snout's lower lip raised onto the shaft - DF_LowerLipTip (units, 0-2)
	float lipZip = 0.0f;           // 1.2.16b: ... and seal shut behind it from the corners forward - DF_LipZip, with the jaw (0-1)
	float sideSeal = 0.0f;         // 1.2.16: a snout's side lips (its "Muzzle" bones) close together behind the shaft, along the jaw line (0-1; 1 = they meet)
	float upperJawDown = 0.0f;     // 0.4.7: a beast's upper snout tilted down onto the shaft (0-1 of its DF_UpperJawDown; 1 = 10 degrees)
	float upperLipDown = 0.6f;     // 0.3.3: the upper lip pulled down this far while the mouth is full (the lip morph peaks it up to the nose)
	float noseFollow = 0.5f;       // nose base rises by this fraction of the upper-lip-center push
	float noseMax = 0.5f;

	// throat
	bool  throatEnabled = false;
	float throatSkinOffset = 1.5f;  // distance from each throat bone to the skin surface (along head Y)
	float throatMargin = 0.2f;
	float throatGain = 2.5f;        // throat weights peak ~0.37, so bone push is scaled up
	float throatMax = 0.0f;         // max forward push of a throat bone
	float throatSlabZ = 1.2f;       // +- height band around the throat bone
	float throatSlabX = 2.0f;       // +- sideways band around the throat bone

	// 0.4.4: his schlong's shape found by DeepFit itself (without Anatomica - with it, Anatomica says)
	bool  detectShapes = true;
	bool  autoLearn = true;        // 1.2.16: (kept for old DeepFit.ini files - LearnShaping = 0 when it is off)
	int   learnShaping = 1;        // 1.2.16: schlong shaping learns from scenes of: 0 nobody, 1 you, 2 everyone, 3 the characters chosen (LearnFor)
	std::string learnFor;          // 1.2.16: "00000014, 0001A6A5" - the characters chosen to learn from (LearnShaping = 3)
	float farUpdate = 2000.0f;     // 1.2.16: men further than this from the camera are fitted every few frames, not every one (0 = always every frame)
	float chestBulge = 0.0f;       // 1.2.16e: Anatomica's body - the bulge carried on down his chest, this many times the throat's (0 = off; 1.2.16z: off by default - the body is rebuilt later than the head, so the seam stepped)
	float throatChinEase = 1.0f;   // 1.2.16z: the bulge starts thin just under his chin and grows to its full size over the first three bands (0 = full right under the chin, as before)
	float chestBulgeMax = 4.5f;    // 1.2.16e: ... at most this far out (units)
	float shapeFlare = 0.8f;       // a flared head swells this much more just behind the tip (units)
	float shapeKnotOpen = 1.5f;    // a knot all the way in opens his mouth this much more (units)

	// 0.4.4: an extra push - now and then, at the deepest point of a stroke, the bulge goes further down his throat
	bool  extraPush = true;
	float extraDepth = 4.0f;       // units deeper
	float extraChance = 0.25f;     // the chance each stroke (1 = every stroke)
	float extraHold = 0.8f;        // seconds it stays there
	float extraSwell = 0.6f;       // 0.4.5: ... and the throat swells this much more meanwhile (units)

	// 0.4.4: sounds (Data\Sound\Fx\DeepFit\<gulp / gag / gasp>; a swallow falls back to Anatomica's gulps)
	float soundGulp = 0.8f;        // volume of a swallow (0 = off)
	float soundGag = 0.8f;         // a gag
	float soundGasp = 0.6f;        // a breath after he pulls out
	bool  soundOwnOnly = true;     // only DeepFit's own swallows and gags (Anatomica plays its own)

	bool           isFemale = false;   // 0.4.4: the women's set
	std::string    ownFile;            // 0.4.6: a head profile's set (its per-head settings are saved to this file)
	std::string    npcKey;             // 1.2.7: one character's own settings (saved as what differs from his head's)
	static Config& get();               // the main (men's) set, and every shared setting
	static Config& female();            // 0.4.4: women's heads built for DeepFit
	static Config& of(bool a_female) { return a_female ? female() : get(); }
	static bool    isLookKey(const std::string& k);
	void           load();
	void           save();            // 0.3.0: the in-game menu writes its changes back to DeepFit.ini (keeps the comments)
	void           resetDefaults();
	// 0.5.2: a head profile's own defaults as shipped: Heads\Defaults\<its file name> (empty = none)
	static std::string defaultsFile(const std::string& ownFile);   // 0.3.1: every setting back to as installed (the key and the debug log are kept)
	bool           loadFile(const std::string& path, bool lookOnly);   // 0.4.4: a preset file too
	bool           saveTo(const std::string& path, bool lookOnly) const;
	void           applyKey(const std::string& k, const std::string& v);
	std::vector<std::pair<std::string, std::string>> keyValues(bool lookOnly) const;
	static void    syncFromMain();
};