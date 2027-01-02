#include "Config.h"
#include "Heads.h"
#include <unordered_set>
#include <mutex>
#include <filesystem>

Config& Config::get()
{
	static Config c;
	return c;
}

// 0.4.4: women's heads have their own set (DeepFit_Female.ini: only the per-head settings; everything else is the
// main file's)
Config& Config::female()
{
	static Config c = [] { Config f; f.isFemale = true; return f; }();
	return c;
}

// the per-head settings: how the mouth, lips, face, throat and sounds look and move - kept apart for women's heads and
// written to preset files; the rest (what is read, keys, other mods) is shared
static const std::unordered_set<std::string>& lookKeys()
{
	static const std::unordered_set<std::string> k{
		"LipMargin", "LipDepthSlab", "LipLaneWidth", "UpperLipMax", "LowerLipMax", "CornerMax", "Stretch", "MinOpen", "MinCorner",
		"LowerLipRound", "MouthExtra", "JawUnits", "LipUnits", "WidenUnits", "MorphMax", "LipCloseMax", "UpperLipDown", "UpperLipClose", "LowerLipClose", "LipSmooth", "PullOutHold", "CornerClose", "JawFitShaft", "JawToUnderside", "TonguePush", "TongueHeight", "TongueMax", "TongueUp", "TongueLick", "TongueLickRate", "OpenEase", "CornerCloseMax", "LowerLipInward", "JawFollow", "JawFollowMax", "SmoothSpeed", "UpperJawDown", "SideSeal", "CornerPull", "LipWave", "LipBounce", "SuckPulse", "SuckRate", "LowerLipUp", "LipsAlongShaft",
		"FollowAim", "AimRadius", "AimMaxDeg", "HeadAim", "HeadAimMaxDeg", "HeadAimStrength", "HeadAimInset", "HeadAimNear", "HeadAimSpeed", "HeadAimNeck", "HeadAimLipLift", "HeadAimCentre", "HeadAimThickLift", "ThroatFrom", "ThroatFull", "ThroatShape", "ThroatBand", "ThroatFill", "ThroatRest",
		"ThroatShapeGain", "ThroatShapeMax", "ThroatWideUnits", "ThroatWideExtra", "ThroatDetail", "ThroatKeep", "ThroatMotion", "ThroatMotionLength",
		"LipRound", "MouthWideGain", "MouthWideMax", "CornerOpen", "ThroatAxisFit", "CheekGain", "CheekMax", "CheekInner",
		"GulpSize", "GulpTime", "GagJaw", "GagSqueeze", "GagTime", "ShapeRidge", "ShapeKnob", "TeethOpen", "TeethMove", "TeethHide", "TeethDown",
		"TeethBack", "FaceReact", "FaceEyes", "FaceBrows", "FaceGag", "LipDrag", "LipDragSpeed", "RecoverHold", "RecoverOpen",
		"RecoverGulp", "AutoGagGulp", "AutoDeep", "AutoGagSpeed", "AutoGagCooldown", "AutoGulpHold",
		"SoundGulp", "SoundGag", "SoundGasp", "SoundOwnOnly", "ExtraPush", "ExtraDepth", "ExtraChance", "ExtraHold", "ExtraSwell", "ShapeFlare", "ShapeKnotOpen",
		"RigCornerGain", "BrowsHide",   // (1.2.15: the 1.2.14 two are per head too - they were not saved with a head)
		// 1.2.16b: the 1.2.16b ones too - left out, a head's own (its file's) were never read: every head took the main
		// set's, so a Khajiit's upper-lip floor (1.6) and a snout's wrap / zip were ignored and calibration went past them
		"MawCornerTuck", "MawTopLift", "MawBottomDrop", "LipWrap", "LipZip", "UpperLipMin", "LowerLipTip", "UpperTeethBack", "LowerTeethDown",
		"CheekSpread", "MawCornerSpread", "NoseFollow", "NoseMax", "UpperLipFull", "LowerLipFull", "LipFullByThick", "LipPress", "UpperLipDrag", "CornerStrain", "LipFullRolled", "UpperLipOnto", "UpperLipOntoDown", "UpperLipSkin",
		// 1.2.16z: the lip ring's shape - each head its own (a woman's smaller mouth took a man's settings)
		"RingHead", "RingSpread", "RingRoll", "RingUplift", "RingCheek", "RingJawShare", "RingJawCap", "RingSquare", "RingCornerOut", "RingCornerBack", "RingForward", "RingUpperClear",
		// z43: the shaft wrap
		"WrapOn", "WrapPad", "WrapReach", "WrapMaxPush", "WrapGrip", "WrapGripDist", "WrapShift", "WrapDrag", "WrapRipple", "WrapLead", "WrapThick", "WrapUpperReach", "WrapCheek", "WrapUpperGrip", "LowerLipCap", "TeethOnLips", "WrapBonesRest" };   // (1.2.19c: WrapBonesRest)   // 1.2.16c (1.2.16e: LipFullRolled)
	return k;
}
bool Config::isLookKey(const std::string& k) { return lookKeys().contains(k); }

static std::string trim(const std::string& s)
{
	auto a = s.find_first_not_of(" \t\r\n");
	auto b = s.find_last_not_of(" \t\r\n");
	return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

static const char* kMainIni = "Data/SKSE/Plugins/DeepFit.ini";
static const char* kFemaleIni = "Data/SKSE/Plugins/DeepFit_Female.ini";

// 0.4.4: one file (the main ini, the women's ini or a preset) read into this set; lookOnly = only the per-head settings
bool Config::loadFile(const std::string& path, bool lookOnly)
{
	std::ifstream f(path);
	if (!f)
		return false;
	std::string line;
	while (std::getline(f, line)) {
		auto hash = line.find_first_of(";#");
		if (hash != std::string::npos)
			line = line.substr(0, hash);
		auto eq = line.find('=');
		if (eq == std::string::npos)
			continue;
		std::string k = trim(line.substr(0, eq));
		std::string v = trim(line.substr(eq + 1));
		if (k.empty() || v.empty())
			continue;
		if (lookOnly && !isLookKey(k))
			continue;
		applyKey(k, v);
	}
	return true;
}

void Config::applyKey(const std::string& k, const std::string& v)
{
	{
		auto fl = [&](float& dst) { try { dst = std::stof(v); } catch (...) {} };
		auto bl = [&](bool& dst) { dst = (v == "1" || v == "true" || v == "True" || v == "yes"); };

		if (k == "Enabled") bl(enabled);
		else if (k == "DebugLog") bl(debugLog);
		else if (k == "TimingLog") bl(timingLog);
		else if (k == "MaxPartnerDistance") fl(maxPartnerDistance);
		else if (k == "SmoothSpeed") fl(smoothSpeed);
		else if (k == "CacheRefreshSeconds") fl(cacheRefreshSeconds);
		else if (k == "LipMargin") fl(lipMargin);
		else if (k == "LipDepthSlab") fl(lipDepthSlab);
		else if (k == "LipLaneWidth") fl(lipLaneWidth);
		else if (k == "UpperLipMax") fl(upperLipMax);
		else if (k == "LowerLipMax") fl(lowerLipMax);
		else if (k == "CornerMax") fl(cornerMax);
		else if (k == "Stretch") fl(stretch);
		else if (k == "MinOpen") fl(minOpen);
		else if (k == "MinCorner") fl(minCorner);
		else if (k == "MouthMorphs") bl(mouthMorphs);
		else if (k == "MegaMouth") bl(megaMouth);
		else if (k == "MegaKey") { try { megaKey = std::stoi(v); } catch (...) {} }
		else if (k == "MegaKeyMods") { try { megaKeyMods = std::stoi(v); } catch (...) {} }
		else if (k == "MouthExtra") fl(mouthExtra);
		else if (k == "JawUnits") fl(jawUnits);
		else if (k == "LipUnits") fl(lipUnits);
		else if (k == "WidenUnits") fl(widenUnits);
		else if (k == "MorphMax") fl(morphMax);
		else if (k == "MorphLerpMs") { try { morphLerpMs = std::stoi(v); } catch (...) {} }
		else if (k == "ThroatMorphs") bl(throatMorphs);
		else if (k == "ThroatMorphMax") fl(throatMorphMax);
		else if (k == "ThroatFrom") fl(throatFrom);
		else if (k == "ThroatFull") fl(throatFull);
		else if (k == "ThroatShape") bl(throatShape);
		else if (k == "MalesOnly") bl(malesOnly);
		else if (k == "SceneOnly") bl(sceneOnly);
		else if (k == "MawOn") bl(mawOn);
		else if (k == "MawTongue") { try { mawTongue = std::clamp(std::stoi(v), 0, 6); } catch (...) {} }
		else if (k == "MawTongueTex") { try { mawTongueTex = std::clamp(std::stoi(v), 0, 7); } catch (...) {} }
		else if (k == "MawColour" || k == "TongueColour" || k == "TipColour") {   // "r, g, b" (0-1)
			float* dst = k == "MawColour" ? mawColour : k == "TipColour" ? tipColour : tongueColour;
			float  c[3];
			if (std::sscanf(v.c_str(), "%f , %f , %f", &c[0], &c[1], &c[2]) == 3)
				for (int q = 0; q < 3; ++q)
					dst[q] = std::clamp(c[q], 0.0f, 1.0f);
		}
		else if (k == "MawSkinSmart") bl(mawSkinSmart);
		else if (k == "MawStyle") { try { mawStyle = std::clamp(std::stoi(v), 0, 7); } catch (...) {} }
		else if (k == "TeethLook") { try { teethLook = std::clamp(std::stoi(v), 0, 16); } catch (...) {} }
		else if (k == "VampireTeethMask") { try { vampTeeth = std::stoi(v) & 0x1FFF; } catch (...) {} }   // 0.6.9f: ticks (the old VampireTeeth is not read)
		else if (k == "MawWet") fl(mawWet);
		else if (k == "TipOn") bl(tipOn);
		else if (k == "NpcMaws") bl(npcMaws);
		else if (k == "NpcPresets") bl(npcPresets);
		else if (k == "NpcTongues" || k == "NpcMawTex" || k == "NpcTongueTex") {   // 0.6.8: "a, b, c, d" (one per head)
			int* dst = k == "NpcTongues" ? npcTongues : k == "NpcMawTex" ? npcMawTex : npcTongueTex;
			int  m[5];
			const int got = std::sscanf(v.c_str(), "%i , %i , %i , %i , %i", &m[0], &m[1], &m[2], &m[3], &m[4]);   // (0.6.9l: a fifth - Khajiit women; four from older inis)
			if (got >= 4)
				for (int q = 0; q < got; ++q)
					dst[q] = m[q] & 0xFF;
		}
		else if (k == "NpcTeethLooks") {   // 0.6.9g: "a, b, c, d" (17 bits each)
			int m[5];
			const int got = std::sscanf(v.c_str(), "%i , %i , %i , %i , %i", &m[0], &m[1], &m[2], &m[3], &m[4]);
			if (got >= 4)
				for (int q = 0; q < got; ++q)
					npcTeethLooks[q] = m[q] & 0x1FFFF;
		}
		else if (k == "TipStrength") fl(tipStrength);
		else if (k == "TipHueShift") fl(tipHueShift);
		else if (k == "MawTeeth") { try { mawTeeth = std::clamp(std::stoi(v), 0, 12); } catch (...) {} }
		else if (k == "MawHueShift") fl(mawHueShift);
		else if (k == "TongueHueShift") fl(tongueHueShift);
		else if (k == "MawRestore") mawRestore = v;
		else if (k == "ThroatAxisFit") bl(throatAxisFit);
		else if (k == "GuessRigs") bl(guessRigs);
		else if (k == "TeethMove") { try { teethMove = std::clamp(std::stoi(v), 0, 2); } catch (...) {} }
		else if (k == "TeethDown") fl(teethDown);
		else if (k == "TeethBack") fl(teethBack);
		else if (k == "TeethParts") teethParts = v;
		else if (k == "FaceReact") bl(faceReact);
		else if (k == "FaceEyes") fl(faceEyes);
		else if (k == "FaceBrows") fl(faceBrows);
		else if (k == "FaceGag") fl(faceGag);
		if (k == "MawSceneOnly") bl(mawSceneOnly);   // 0.6.9j
		else if (k == "MawBrightness") { fl(mawBright); mawBright = std::clamp(mawBright, 0.2f, 2.0f); }
		else if (k == "BeardSolidFollow") { fl(beardSolidFollow); beardSolidFollow = std::clamp(beardSolidFollow, 0.0f, 1.5f); }
		else if (k == "OwnFluids") bl(ownFluids);   // 0.6.9i
		else if (k == "Drool") bl(drool);   // 0.6.9g
		else if (k == "DroolAmount") { fl(droolAmount); droolAmount = std::clamp(droolAmount, 0.0f, 5.0f); }
		else if (k == "DroolLength") { fl(droolLength); droolLength = std::clamp(droolLength, 1.0f, 30.0f); }
		else if (k == "PullOutStrand") bl(pullStrand);
		else if (k == "FinishInMouth") bl(finishOn);
		else if (k == "FinishSpill") { fl(finishSpill); finishSpill = std::clamp(finishSpill, 0.0f, 5.0f); }
		else if (k == "FinishGulps") bl(finishGulps);
		else if (k == "FinishStrands") bl(finishStrands);
		else if (k == "FinishStrandLife") { fl(finishStrandLife); finishStrandLife = std::clamp(finishStrandLife, 2.0f, 60.0f); }
		if (k == "FinishSpitChance") { fl(finishSpitChance); finishSpitChance = std::clamp(finishSpitChance, 0.0f, 1.0f); }   // 0.6.9i
		else if (k == "FinishShowChance") { fl(finishShowChance); finishShowChance = std::clamp(finishShowChance, 0.0f, 1.0f); }
		else if (k == "FinishShowHold") { fl(finishShowHold); finishShowHold = std::clamp(finishShowHold, 0.5f, 10.0f); }
		else if (k == "FinishChoke") { fl(finishChoke); finishChoke = std::clamp(finishChoke, 0.0f, 2.0f); }
		else if (k == "FinishNose") bl(finishNose);
		else if (k == "FinishPuff") { fl(finishPuff); finishPuff = std::clamp(finishPuff, 0.0f, 2.0f); }
		else if (k == "FinishParted") bl(finishParted);
		else if (k == "FinishChest") bl(finishChest);
		else if (k == "FinishRope") bl(finishRope);
		else if (k == "FinishFacePulse") bl(finishFacePulse);
		else if (k == "FinishBySize") bl(finishBySize);
		else if (k == "FinishPractice") bl(finishPractice);
		else if (k == "FinishEyes") bl(finishEyes);
		if (k == "ChanceBySize") bl(chanceBySize);   // 0.6.9k
		else if (k == "SizeChanceStrength") { fl(sizeChanceK); sizeChanceK = std::clamp(sizeChanceK, 0.0f, 2.0f); }
		else if (k == "SkyrimNetEvents") bl(snEvents);
		if (k == "CritMeasure") bl(critMeasure);   // 0.6.9k
		else if (k == "CritKnotTie") bl(critKnotTie);
		else if (k == "CritTieSeconds") { fl(critTieSecs); critTieSecs = std::clamp(critTieSecs, 1.0f, 60.0f); }
		else if (k == "CritLoads") bl(critLoads);
		else if (k == "CritFlareSeal") bl(critFlareSeal);
		else if (k == "CritBelly") bl(critBelly);
		else if (k == "CritBellyMorph") critBellyMorph = v;
		else if (k == "CritBellyMax") { fl(critBellyMax); critBellyMax = std::clamp(critBellyMax, 0.0f, 1.0f); }
		else if (k == "CritThick") bl(critThick);
		else if (k == "CritNames") bl(critNames);
		// (0.5.3: split into shorter chains - MSVC stops at 128 else-ifs in a row: "blocks nested too deeply")
		if (k == "LipDrag") fl(lipDrag);
		else if (k == "LipDragSpeed") fl(lipDragSpeed);
		else if (k == "RecoverHold") fl(recoverHold);
		else if (k == "RecoverOpen") fl(recoverOpen);
		else if (k == "RecoverGulp") bl(recoverGulp);
		else if (k == "AutoGagGulp") bl(autoGagGulp);
		else if (k == "AutoDeep") fl(autoDeep);
		else if (k == "AutoGagSpeed") fl(autoGagSpeed);
		else if (k == "AutoGagCooldown") fl(autoGagCooldown);
		else if (k == "AutoGulpHold") fl(autoGulpHold);
		else if (k == "RaceStrength") raceStrength = v;
		else if (k == "Language") language = v;   // 0.6.9q
		else if (k == "AnyMeshAtLips") bl(anyMeshAtLips);
		else if (k == "CheekGain") fl(cheekGain);
		else if (k == "CheekMax") fl(cheekMax);
		else if (k == "CheekSpread") fl(cheekSpread);   // 1.2.16c
		else if (k == "BoneShaftThickness") fl(boneShaftThick);   // 1.2.16c
		else if (k == "CheekInner") fl(cheekInner);
		else if (k == "GulpSize") fl(gulpSize);
		else if (k == "GulpTime") fl(gulpTime);
		else if (k == "GagJaw") fl(gagJaw);
		else if (k == "GagSqueeze") fl(gagSqueeze);
		else if (k == "GagTime") fl(gagTime);
		else if (k == "ShapeRidge") fl(shapeRidge);
		else if (k == "ShapeKnob") fl(shapeKnob);
		else if (k == "LipRound") fl(lipRound);
		else if (k == "MouthWideGain") fl(mouthWideGain);
		else if (k == "MouthWideMax") fl(mouthWideMax);
		else if (k == "CornerOpen") fl(cornerOpen);
		else if (k == "ThroatBand") fl(throatBand);
		else if (k == "ThroatFill") fl(throatFill);
		else if (k == "ThroatRest") fl(throatRest);
		else if (k == "ThroatShapeGain") fl(throatShapeGain);
		else if (k == "ThroatShapeMax") fl(throatShapeMax);
		else if (k == "ThroatWideUnits") fl(throatWideUnits);
		else if (k == "ThroatWideExtra") fl(throatWideExtra);
		else if (k == "ThroatDetail") fl(throatDetail);
		else if (k == "ThroatKeep") { fl(throatKeep); throatKeep = std::clamp(throatKeep, 0.0f, 1.5f); }
		else if (k == "ThroatMotion") fl(throatMotion);
		else if (k == "ThroatMotionLength") fl(throatMotionLen);
		else if (k == "TeethOpen") bl(teethOpen);
		else if (k == "LipCloseMax") fl(lipCloseMax);
		else if (k == "TeethHide") bl(teethHide);
		else if (k == "BrowsHide") bl(browsHide);   // 1.2.14
		else if (k == "RigCornerGain") fl(rigCornerGain);   // 1.2.14
		else if (k == "ReadAfterPPA") bl(readAfterPpa);
		// (0.5.3: split into shorter chains - MSVC stops at 128 else-ifs in a row: "blocks nested too deeply")
		if (k == "UpperLipClose") fl(upperLipClose);
		else if (k == "LowerLipClose") fl(lowerLipClose);
		else if (k == "LipSmooth") fl(lipSmooth);
		else if (k == "MawCornerTuck") fl(mawCornerTuck);
		else if (k == "MawCornerSpread") fl(mawCornerSpread);   // 1.2.16c
		else if (k == "UpperLipFull") fl(upperLipFull);   // 1.2.16c
		else if (k == "LowerLipFull") fl(lowerLipFull);
		else if (k == "LipFullByThick") fl(lipFullByThick);
		else if (k == "LipPress") fl(lipPress);
		else if (k == "UpperLipDrag") fl(upperLipDrag);
		else if (k == "UpperLipOnto") { fl(upperLipOnto); upperLipOnto = std::clamp(upperLipOnto, 0.0f, 3.0f); }
		else if (k == "UpperLipOntoDown") { fl(upperLipOntoDown); upperLipOntoDown = std::clamp(upperLipOntoDown, -1.0f, 3.0f); }
		else if (k == "UpperLipSkin") { fl(upperLipSkin); upperLipSkin = std::clamp(upperLipSkin, 0.0f, 2.0f); }
		else if (k == "LipsNoClip") bl(lipsNoClip);
		else if (k == "HoldMouth") bl(holdMouth);
		else if (k == "LipLoop") bl(lipLoop);
		else if (k == "RingOn") { bl(ringOn); ringOn = false; }   // z70: the lip ring is retired - always off (an old ini's RingOn = 1 is ignored)
		else if (k == "RingSpread") { fl(ringSpread); ringSpread = std::clamp(ringSpread, 0.0f, 1.0f); }
		else if (k == "RingRoll") { fl(ringRoll); ringRoll = std::clamp(ringRoll, 0.0f, 1.0f); }
		else if (k == "RingUplift") { fl(ringUplift); ringUplift = std::clamp(ringUplift, 0.0f, 3.0f); }
		else if (k == "RingCheek") { fl(ringCheek); ringCheek = std::clamp(ringCheek, 0.0f, 1.0f); }
		else if (k == "RingJawShare") { fl(ringJawShare); ringJawShare = std::clamp(ringJawShare, 0.0f, 1.0f); }
		else if (k == "RingSquare") { fl(ringSquare); ringSquare = std::clamp(ringSquare, 2.0f, 5.0f); }
		else if (k == "RingForward") { fl(ringForward); ringForward = std::clamp(ringForward, -1.0f, 1.0f); }
		else if (k == "RingCornerOut") { fl(ringCornerOut); ringCornerOut = std::clamp(ringCornerOut, 0.0f, 3.0f); }
		else if (k == "RingUpperClear") { fl(ringUpperClear); ringUpperClear = std::clamp(ringUpperClear, -1.0f, 2.0f); }
		// z66: a chain of their own
		if (k == "RingHead") { bl(ringHead); ringHead = false; }   // z70: (retired)
		else if (k == "RingCornerBack") { fl(ringCornerBack); ringCornerBack = std::clamp(ringCornerBack, 0.0f, 2.0f); }
		// (z43: a chain of its own - MSVC stops at 128 else-ifs in a row)
		if (k == "WrapOn") bl(wrapOn);
		else if (k == "WrapPad") { fl(wrapPad); wrapPad = std::clamp(wrapPad, -0.5f, 1.0f); }
		else if (k == "WrapReach") { fl(wrapReach); wrapReach = std::clamp(wrapReach, 1.0f, 15.0f); }
		else if (k == "WrapMaxPush") { fl(wrapMaxPush); wrapMaxPush = std::clamp(wrapMaxPush, 0.2f, 8.0f); }
		else if (k == "WrapGrip") { fl(wrapGrip); wrapGrip = std::clamp(wrapGrip, 0.0f, 1.0f); }
		else if (k == "WrapGripDist") { fl(wrapGripDist); wrapGripDist = std::clamp(wrapGripDist, 0.1f, 3.0f); }
		else if (k == "WrapUpperGrip") { fl(wrapUpperGrip); wrapUpperGrip = std::clamp(wrapUpperGrip, 0.0f, 6.0f); }
		else if (k == "LowerLipCap") { fl(lowerLipCap); lowerLipCap = std::clamp(lowerLipCap, 0.0f, 8.0f); }
		else if (k == "TeethOnLips") bl(teethOnLips);   // z99m
		else if (k == "WrapBonesRest") bl(wrapBonesRest);   // 1.2.19c
		else if (k == "WrapShift") { fl(wrapShift); wrapShift = std::clamp(wrapShift, -3.0f, 3.0f); }
		else if (k == "WrapDrag") { fl(wrapDrag); wrapDrag = std::clamp(wrapDrag, 0.0f, 1.0f); }
		else if (k == "WrapRipple") { fl(wrapRipple); wrapRipple = std::clamp(wrapRipple, 0.0f, 1.0f); }
		else if (k == "WrapLead") { fl(wrapLead); wrapLead = std::clamp(wrapLead, 0.0f, 1.5f); }
		else if (k == "WrapCheek") { fl(wrapCheek); wrapCheek = std::clamp(wrapCheek, 0.0f, 2.0f); }
		else if (k == "WrapUpperReach") { fl(wrapUpperReach); wrapUpperReach = std::clamp(wrapUpperReach, 0.0f, 2.0f); }
		else if (k == "WrapThick") { fl(wrapThick); wrapThick = std::clamp(wrapThick, 0.5f, 1.5f); }
		else if (k == "RingJawCap") { fl(ringJawCap); ringJawCap = std::clamp(ringJawCap, 0.5f, 3.0f); }
		else if (k == "RingDistance") { fl(ringDistance); ringDistance = std::clamp(ringDistance, 200.0f, 10000.0f); }
		else if (k == "RingOStim") bl(ringOStim);
		else if (k == "RingMax") { float f = static_cast<float>(ringMax); fl(f); ringMax = std::clamp(static_cast<int>(std::lround(f)), 1, 20); }
		else if (k == "LipLoopGain") { fl(lipLoopGain); lipLoopGain = std::clamp(lipLoopGain, 0.05f, 1.0f); }
		else if (k == "SceneKinds") bl(sceneKinds);
		else if (k == "MfeeDirect") bl(mfeeDirect);
		else if (k == "OwnShapes") bl(ownShapes);
		else if (k == "SceneDeepThroat") { fl(deepThroatK); deepThroatK = std::clamp(deepThroatK, 0.0f, 3.0f); }
		else if (k == "SceneLickOpen") { fl(lickOpenK); lickOpenK = std::clamp(lickOpenK, 0.0f, 2.0f); }
		else if (k == "CornerStrain") fl(cornerStrain);
		else if (k == "LipFullRolled") fl(lipFullRolled);
		else if (k == "MawTopLift") fl(mawTopLift);
		else if (k == "MawBottomDrop") fl(mawBottomDrop);
		else if (k == "PullOutHold") fl(pullOutHold);
		else if (k == "CornerClose") fl(cornerClose);
		else if (k == "JawFitShaft") fl(jawFitShaft);
		else if (k == "JawToUnderside") bl(jawToUnderside);
		else if (k == "TonguePush") fl(tonguePush);
		else if (k == "TongueHeight") fl(tongueHeight);
		else if (k == "TongueMax") fl(tongueMax);
		else if (k == "TongueUp") fl(tongueUp);
		else if (k == "TongueLick") fl(tongueLick);
		else if (k == "TongueLickRate") fl(tongueLickRate);
		else if (k == "OpenEase") fl(openEase);
		else if (k == "CornerCloseMax") fl(cornerCloseMax);
		else if (k == "LowerLipInward") fl(lowerLipInward);
		else if (k == "JawFollow") fl(jawFollow);
		else if (k == "JawFollowMax") fl(jawFollowMax);
		else if (k == "BeardFollow") bl(beardFollow);
		else if (k == "BeardBones") bl(beardBones);
		else if (k == "BeardStrength") fl(beardStrength);
		else if (k == "BeardReach") fl(beardReach);
		else if (k == "BeardShave") bl(beardShave);
		else if (k == "BeardHold") bl(beardHold);   // z99z
		else if (k == "UpperJawDown") fl(upperJawDown);
		else if (k == "LipWave") { fl(lipWave); lipWave = std::clamp(lipWave, 0.0f, 2.0f); }   // 1.2.16
		else if (k == "LipBounce") { fl(lipBounce); lipBounce = std::clamp(lipBounce, 0.0f, 1.0f); }
		else if (k == "SuckPulse") { fl(suckPulse); suckPulse = std::clamp(suckPulse, 0.0f, 1.0f); }
		else if (k == "SuckRate") { fl(suckRate); suckRate = std::clamp(suckRate, 0.5f, 5.0f); }
		else if (k == "CornerPull") { fl(cornerPull); cornerPull = std::clamp(cornerPull, 0.0f, 2.0f); }   // 1.2.16
		else if (k == "SideSeal") { fl(sideSeal); sideSeal = std::clamp(sideSeal, 0.0f, 1.0f); }   // 1.2.16
		else if (k == "LipWrap") { fl(lipWrap); lipWrap = std::clamp(lipWrap, 0.0f, 1.0f); }   // 1.2.16b
		else if (k == "UpperLipMin") { fl(upperLipMin); upperLipMin = std::clamp(upperLipMin, -2.0f, 3.0f); }
		else if (k == "LowerTeethDown") { fl(lowerTeethDown); lowerTeethDown = std::clamp(lowerTeethDown, 0.0f, 2.0f); }
		else if (k == "UpperTeethBack") { fl(upperTeethBack); upperTeethBack = std::clamp(upperTeethBack, 0.0f, 2.0f); }
		else if (k == "LowerLipTip") { fl(lowerLipTip); lowerLipTip = std::clamp(lowerLipTip, 0.0f, 2.0f); }
		else if (k == "LipZip") { fl(lipZip); lipZip = std::clamp(lipZip, 0.0f, 1.0f); }
		else if (k == "UpperLipDown") fl(upperLipDown);
		else if (k == "LowerLipUp") fl(lowerLipUp);
		else if (k == "LowerLipRound") fl(lowerLipRound);
		else if (k == "LipsAlongShaft") bl(lipsAlongShaft);
		else if (k == "FollowAim") bl(followAim);
		else if (k == "AimRadius") fl(aimRadius);
		else if (k == "AimMaxDeg") fl(aimMaxDeg);
		else if (k == "HeadAim") bl(headAim);
		else if (k == "HeadAimMaxDeg") fl(headAimMaxDeg);
		else if (k == "HeadAimStrength") fl(headAimStrength);
		else if (k == "HeadAimInset") fl(headAimInset);
		else if (k == "HeadAimNear") fl(headAimNear);
		else if (k == "HeadAimSpeed") fl(headAimSpeed);
		else if (k == "HeadAimNeck") fl(headAimNeck);
		else if (k == "HeadAimLipLift") fl(headAimLipLift);
		else if (k == "HeadAimCentre") fl(headAimCentre);
		else if (k == "HeadAimThickLift") fl(headAimThickLift);
		else if (k == "NoseFollow") fl(noseFollow);
		else if (k == "NoseMax") fl(noseMax);
		else if (k == "ThroatEnabled") bl(throatEnabled);
		else if (k == "ThroatSkinOffset") fl(throatSkinOffset);
		else if (k == "ThroatMargin") fl(throatMargin);
		else if (k == "ThroatGain") fl(throatGain);
		else if (k == "ThroatMax") fl(throatMax);
		else if (k == "ThroatSlabZ") fl(throatSlabZ);
		else if (k == "ThroatSlabX") fl(throatSlabX);
		else if (k == "SoundGulp") fl(soundGulp);
		else if (k == "ExtraPush") bl(extraPush);
		else if (k == "DetectShapes") bl(detectShapes);
		else if (k == "AutoLearn") { bl(autoLearn); if (!autoLearn) learnShaping = 0; }   // 1.2.16
		else if (k == "LearnShaping") { learnShaping = std::clamp(std::atoi(v.c_str()), 0, 3); }
		else if (k == "LearnFor") learnFor = v;
		else if (k == "FarUpdate") { fl(farUpdate); farUpdate = std::clamp(farUpdate, 0.0f, 20000.0f); }
		else if (k == "ShapeFlare") fl(shapeFlare);
		else if (k == "ChestBulge") fl(chestBulge);
		else if (k == "ThroatChinEase") { fl(throatChinEase); throatChinEase = std::clamp(throatChinEase, 0.0f, 1.0f); }
		else if (k == "ChestBulgeMax") fl(chestBulgeMax);
		else if (k == "ShapeKnotOpen") fl(shapeKnotOpen);
		else if (k == "ExtraDepth") fl(extraDepth);
		else if (k == "ExtraChance") fl(extraChance);
		else if (k == "ExtraHold") fl(extraHold);
		else if (k == "ExtraSwell") fl(extraSwell);
		// (0.5.3: split into shorter chains - MSVC stops at 128 else-ifs in a row: "blocks nested too deeply")
		if (k == "SoundGag") fl(soundGag);
		else if (k == "SoundGasp") fl(soundGasp);
		else if (k == "SoundOwnOnly") bl(soundOwnOnly);
	}
}

void Config::load()
{
	if (isFemale) {
		female().syncFromMain();
		return;
	}
	if (!loadFile(kMainIni, false))
		logs::warn("DeepFit.ini not found, using defaults");
	logs::info("DeepFit.ini loaded (enabled={}, throat={}, debug={})", enabled, throatEnabled, debugLog);
	// women's heads: the main set, then their own per-head settings over it
	auto& f = female();
	f = *this;
	f.isFemale = true;
	if (f.loadFile(kFemaleIni, true))
		logs::info("DeepFit_Female.ini loaded (women's heads)");
	Heads::Load();   // 0.4.6: the head profiles (Heads\\*.ini) over the main / women's sets
}

// the shared settings changed in the main set: the women's set takes them, keeping its own per-head ones
void Config::syncFromMain()
{
	auto& f = female();
	const auto mine = f.keyValues(true);
	f = get();
	f.isFemale = true;
	for (auto& [k, v] : mine)
		f.applyKey(k, v);
	Heads::SyncAll();   // 0.4.6: and every head profile
}

// 0.3.0: write the settings back, changing only the values (comments and order stay as they are); keys the file does
// not have yet are added at the end
std::vector<std::pair<std::string, std::string>> Config::keyValues(bool lookOnly) const
{
	std::vector<std::pair<std::string, std::string>> kv;
	auto f2 = [](float v) { char b[32]; std::snprintf(b, sizeof(b), "%.2f", v); return std::string(b); };
	auto b2 = [](bool v) { return std::string(v ? "1" : "0"); };
	auto c3 = [](const float* c) { char b[64]; std::snprintf(b, sizeof(b), "%.3f, %.3f, %.3f", c[0], c[1], c[2]); return std::string(b); };
	auto m4 = [](const int* m) { return std::format("{}, {}, {}, {}, {}", m[0], m[1], m[2], m[3], m[4]); };
	kv = {
		{ "Enabled", b2(enabled) }, { "DebugLog", b2(debugLog) }, { "TimingLog", b2(timingLog) },
		{ "BeardFollow", b2(beardFollow) }, { "BeardBones", b2(beardBones) }, { "BeardStrength", f2(beardStrength) }, { "BeardReach", f2(beardReach) }, { "BeardShave", b2(beardShave) }, { "BeardHold", b2(beardHold) },
		{ "LipMargin", f2(lipMargin) }, { "UpperLipMax", f2(upperLipMax) }, { "LowerLipMax", f2(lowerLipMax) }, { "CornerMax", f2(cornerMax) },
		{ "Stretch", f2(stretch) }, { "MinOpen", f2(minOpen) }, { "MinCorner", f2(minCorner) },
		{ "ThroatEnabled", b2(throatEnabled) }, { "ThroatGain", f2(throatGain) }, { "ThroatMax", f2(throatMax) },
		{ "MouthMorphs", b2(mouthMorphs) }, { "MegaMouth", b2(megaMouth) }, { "MegaKey", std::to_string(megaKey) }, { "MegaKeyMods", std::to_string(megaKeyMods) },
		{ "MouthExtra", f2(mouthExtra) }, { "JawUnits", f2(jawUnits) }, { "LipUnits", f2(lipUnits) }, { "WidenUnits", f2(widenUnits) },
		{ "MorphMax", f2(morphMax) }, { "MorphLerpMs", std::to_string(morphLerpMs) }, { "ThroatMorphs", b2(throatMorphs) },
		{ "ThroatMorphMax", f2(throatMorphMax) }, { "ThroatFrom", f2(throatFrom) }, { "ThroatFull", f2(throatFull) },
		{ "MalesOnly", b2(malesOnly) }, { "SceneOnly", b2(sceneOnly) }, { "ThroatAxisFit", b2(throatAxisFit) },
		{ "GuessRigs", b2(guessRigs) }, { "AnyMeshAtLips", b2(anyMeshAtLips) },
		{ "TeethMove", std::to_string(teethMove) }, { "TeethHide", b2(teethHide) }, { "BrowsHide", b2(browsHide) }, { "RigCornerGain", f2(rigCornerGain) }, { "TeethDown", f2(teethDown) }, { "TeethBack", f2(teethBack) }, { "TeethParts", teethParts },
		{ "FaceReact", b2(faceReact) }, { "FaceEyes", f2(faceEyes) }, { "FaceBrows", f2(faceBrows) }, { "FaceGag", f2(faceGag) },
		{ "MawSceneOnly", b2(mawSceneOnly) }, { "MawBrightness", f2(mawBright) }, { "BeardSolidFollow", f2(beardSolidFollow) }, { "OwnFluids", b2(ownFluids) }, { "Drool", b2(drool) }, { "DroolAmount", f2(droolAmount) }, { "DroolLength", f2(droolLength) }, { "PullOutStrand", b2(pullStrand) },
		{ "FinishInMouth", b2(finishOn) }, { "FinishSpill", f2(finishSpill) }, { "FinishGulps", b2(finishGulps) }, { "FinishStrands", b2(finishStrands) }, { "FinishStrandLife", f2(finishStrandLife) },
		{ "FinishSpitChance", f2(finishSpitChance) }, { "FinishShowChance", f2(finishShowChance) }, { "FinishShowHold", f2(finishShowHold) }, { "FinishChoke", f2(finishChoke) },
		{ "FinishNose", b2(finishNose) }, { "FinishPuff", f2(finishPuff) }, { "FinishParted", b2(finishParted) }, { "FinishChest", b2(finishChest) }, { "FinishRope", b2(finishRope) },
		{ "FinishFacePulse", b2(finishFacePulse) }, { "FinishBySize", b2(finishBySize) }, { "FinishPractice", b2(finishPractice) }, { "FinishEyes", b2(finishEyes) },
		{ "ChanceBySize", b2(chanceBySize) }, { "SizeChanceStrength", f2(sizeChanceK) }, { "SkyrimNetEvents", b2(snEvents) },
		{ "CritMeasure", b2(critMeasure) }, { "CritKnotTie", b2(critKnotTie) }, { "CritTieSeconds", f2(critTieSecs) }, { "CritLoads", b2(critLoads) },
		{ "CritFlareSeal", b2(critFlareSeal) }, { "CritBelly", b2(critBelly) }, { "CritBellyMorph", critBellyMorph }, { "CritBellyMax", f2(critBellyMax) },
		{ "CritThick", b2(critThick) }, { "CritNames", b2(critNames) },
		{ "LipDrag", f2(lipDrag) }, { "LipDragSpeed", f2(lipDragSpeed) },
		{ "RecoverHold", f2(recoverHold) }, { "RecoverOpen", f2(recoverOpen) }, { "RecoverGulp", b2(recoverGulp) },
		{ "AutoGagGulp", b2(autoGagGulp) }, { "AutoDeep", f2(autoDeep) }, { "AutoGagSpeed", f2(autoGagSpeed) },
		{ "AutoGagCooldown", f2(autoGagCooldown) }, { "AutoGulpHold", f2(autoGulpHold) }, { "RaceStrength", raceStrength }, { "Language", language },
		{ "CheekGain", f2(cheekGain) }, { "CheekMax", f2(cheekMax) }, { "CheekInner", f2(cheekInner) }, { "CheekSpread", f2(cheekSpread) }, { "BoneShaftThickness", f2(boneShaftThick) },
		{ "GulpSize", f2(gulpSize) }, { "GulpTime", f2(gulpTime) }, { "GagJaw", f2(gagJaw) }, { "GagSqueeze", f2(gagSqueeze) },
		{ "GagTime", f2(gagTime) }, { "ShapeRidge", f2(shapeRidge) }, { "ShapeKnob", f2(shapeKnob) }, { "LipRound", f2(lipRound) }, { "MouthWideGain", f2(mouthWideGain) },
		{ "MouthWideMax", f2(mouthWideMax) }, { "CornerOpen", f2(cornerOpen) }, { "ThroatShape", b2(throatShape) }, { "ThroatBand", f2(throatBand) }, { "ThroatFill", f2(throatFill) }, { "ThroatRest", f2(throatRest) },
		{ "ThroatShapeGain", f2(throatShapeGain) }, { "ThroatShapeMax", f2(throatShapeMax) }, { "ThroatWideUnits", f2(throatWideUnits) },
		{ "ThroatWideExtra", f2(throatWideExtra) }, { "ThroatDetail", f2(throatDetail) },
		{ "ThroatKeep", f2(throatKeep) }, { "ThroatMotion", f2(throatMotion) }, { "ThroatMotionLength", f2(throatMotionLen) },
		{ "TeethOpen", b2(teethOpen) }, { "LipCloseMax", f2(lipCloseMax) }, { "UpperLipDown", f2(upperLipDown) }, { "UpperLipClose", f2(upperLipClose) }, { "LowerLipClose", f2(lowerLipClose) }, { "LipSmooth", f2(lipSmooth) }, { "MawCornerTuck", f2(mawCornerTuck) }, { "UpperLipFull", f2(upperLipFull) }, { "LowerLipFull", f2(lowerLipFull) }, { "LipFullByThick", f2(lipFullByThick) }, { "LipPress", f2(lipPress) }, { "UpperLipDrag", f2(upperLipDrag) }, { "UpperLipOnto", f2(upperLipOnto) }, { "UpperLipOntoDown", f2(upperLipOntoDown) }, { "UpperLipSkin", f2(upperLipSkin) }, { "CornerStrain", f2(cornerStrain) }, { "LipFullRolled", f2(lipFullRolled) }, { "NoseFollow", f2(noseFollow) }, { "NoseMax", f2(noseMax) }, { "MawCornerSpread", f2(mawCornerSpread) }, { "MawTopLift", f2(mawTopLift) }, { "MawBottomDrop", f2(mawBottomDrop) }, { "PullOutHold", f2(pullOutHold) }, { "CornerClose", f2(cornerClose) }, { "JawFitShaft", f2(jawFitShaft) }, { "JawToUnderside", b2(jawToUnderside) }, { "TonguePush", f2(tonguePush) }, { "TongueHeight", f2(tongueHeight) }, { "TongueMax", f2(tongueMax) }, { "TongueUp", f2(tongueUp) }, { "TongueLick", f2(tongueLick) }, { "TongueLickRate", f2(tongueLickRate) }, { "OpenEase", f2(openEase) }, { "CornerCloseMax", f2(cornerCloseMax) }, { "LowerLipInward", f2(lowerLipInward) }, { "JawFollow", f2(jawFollow) }, { "JawFollowMax", f2(jawFollowMax) }, { "SmoothSpeed", f2(smoothSpeed) }, { "UpperJawDown", f2(upperJawDown) }, { "SideSeal", f2(sideSeal) }, { "LipWrap", f2(lipWrap) }, { "LipZip", f2(lipZip) }, { "UpperLipMin", f2(upperLipMin) }, { "LowerLipTip", f2(lowerLipTip) }, { "UpperTeethBack", f2(upperTeethBack) }, { "LowerTeethDown", f2(lowerTeethDown) }, { "CornerPull", f2(cornerPull) }, { "LipWave", f2(lipWave) }, { "LipBounce", f2(lipBounce) }, { "SuckPulse", f2(suckPulse) }, { "SuckRate", f2(suckRate) },
		{ "LowerLipUp", f2(lowerLipUp) }, { "LowerLipRound", f2(lowerLipRound) }, { "LipsAlongShaft", b2(lipsAlongShaft) },
		{ "ReadAfterPPA", b2(readAfterPpa) }, { "FollowAim", b2(followAim) }, { "AimRadius", f2(aimRadius) }, { "AimMaxDeg", f2(aimMaxDeg) },
		{ "HeadAim", b2(headAim) }, { "HeadAimMaxDeg", f2(headAimMaxDeg) }, { "HeadAimStrength", f2(headAimStrength) }, { "HeadAimInset", f2(headAimInset) }, { "HeadAimNear", f2(headAimNear) }, { "HeadAimSpeed", f2(headAimSpeed) }, { "HeadAimNeck", f2(headAimNeck) }, { "HeadAimLipLift", f2(headAimLipLift) }, { "HeadAimCentre", f2(headAimCentre) }, { "HeadAimThickLift", f2(headAimThickLift) },
		{ "DetectShapes", b2(detectShapes) }, { "LipsNoClip", b2(lipsNoClip) }, { "HoldMouth", b2(holdMouth) }, { "LipLoop", b2(lipLoop) }, { "RingOn", b2(ringOn) }, { "RingHead", b2(ringHead) }, { "RingSpread", f2(ringSpread) }, { "RingRoll", f2(ringRoll) }, { "RingUplift", f2(ringUplift) }, { "RingCheek", f2(ringCheek) }, { "RingJawShare", f2(ringJawShare) }, { "RingJawCap", f2(ringJawCap) }, { "RingSquare", f2(ringSquare) }, { "RingCornerOut", f2(ringCornerOut) }, { "RingCornerBack", f2(ringCornerBack) }, { "RingUpperClear", f2(ringUpperClear) }, { "WrapOn", b2(wrapOn) }, { "WrapPad", f2(wrapPad) }, { "WrapReach", f2(wrapReach) }, { "WrapMaxPush", f2(wrapMaxPush) }, { "WrapGrip", f2(wrapGrip) }, { "WrapGripDist", f2(wrapGripDist) }, { "WrapUpperGrip", f2(wrapUpperGrip) }, { "LowerLipCap", f2(lowerLipCap) }, { "TeethOnLips", b2(teethOnLips) }, { "WrapBonesRest", b2(wrapBonesRest) }, { "WrapShift", f2(wrapShift) }, { "WrapDrag", f2(wrapDrag) }, { "WrapRipple", f2(wrapRipple) }, { "WrapLead", f2(wrapLead) }, { "WrapThick", f2(wrapThick) }, { "WrapUpperReach", f2(wrapUpperReach) }, { "WrapCheek", f2(wrapCheek) }, { "RingForward", f2(ringForward) }, { "RingDistance", f2(ringDistance) }, { "RingMax", std::to_string(ringMax) }, { "RingOStim", b2(ringOStim) }, { "LipLoopGain", f2(lipLoopGain) }, { "SceneKinds", b2(sceneKinds) }, { "MfeeDirect", b2(mfeeDirect) }, { "OwnShapes", b2(ownShapes) }, { "SceneDeepThroat", f2(deepThroatK) }, { "SceneLickOpen", f2(lickOpenK) }, { "LearnShaping", std::to_string(learnShaping) }, { "LearnFor", learnFor }, { "FarUpdate", f2(farUpdate) }, { "ShapeFlare", f2(shapeFlare) }, { "ChestBulge", f2(chestBulge) }, { "ThroatChinEase", f2(throatChinEase) }, { "ChestBulgeMax", f2(chestBulgeMax) }, { "ShapeKnotOpen", f2(shapeKnotOpen) },
		{ "ExtraPush", b2(extraPush) }, { "ExtraDepth", f2(extraDepth) }, { "ExtraChance", f2(extraChance) }, { "ExtraHold", f2(extraHold) }, { "ExtraSwell", f2(extraSwell) },
		{ "SoundGulp", f2(soundGulp) }, { "SoundGag", f2(soundGag) }, { "SoundGasp", f2(soundGasp) },
		{ "SoundOwnOnly", b2(soundOwnOnly) },
		{ "MawOn", b2(mawOn) }, { "MawTongue", std::to_string(mawTongue) }, { "MawColour", c3(mawColour) }, { "TongueColour", c3(tongueColour) },
		{ "MawSkinSmart", b2(mawSkinSmart) }, { "MawStyle", std::to_string(mawStyle) }, { "VampireTeethMask", std::to_string(vampTeeth) }, { "TeethLook", std::to_string(teethLook) }, { "MawWet", f2(mawWet) }, { "MawTeeth", std::to_string(mawTeeth) }, { "MawTongueTex", std::to_string(mawTongueTex) }, { "MawHueShift", f2(mawHueShift) }, { "TongueHueShift", f2(tongueHueShift) }, { "NpcMaws", b2(npcMaws) }, { "NpcPresets", b2(npcPresets) }, { "NpcTongues", m4(npcTongues) }, { "NpcMawTex", m4(npcMawTex) }, { "NpcTongueTex", m4(npcTongueTex) }, { "NpcTeethLooks", m4(npcTeethLooks) }, { "TipOn", b2(tipOn) }, { "TipColour", c3(tipColour) }, { "TipStrength", f2(tipStrength) }, { "TipHueShift", f2(tipHueShift) }, { "MawRestore", mawRestore },
	};
	if (lookOnly) {
		std::vector<std::pair<std::string, std::string>> out;
		for (auto& e : kv)
			if (isLookKey(e.first))
				out.push_back(e);
		return out;
	}
	return kv;
}

void Config::save()
{
	if (!npcKey.empty()) {   // 1.2.7: a character's own settings: what differs from his head's
		Heads::NpcSave(npcKey);
		return;
	}
	if (!ownFile.empty()) {   // 0.4.6: a head profile: only its per-head settings, into its own file
		saveTo(ownFile, true);
		Heads::HeadSettingsChanged();   // 1.2.7: characters with their own settings over it take it
	}
	else if (isFemale)
		saveTo(kFemaleIni, true);
	else {
		saveTo(kMainIni, false);
		syncFromMain();
	}
}

// writes this set into a file: the values of the keys it has are changed (comments and order kept), the rest added
bool Config::saveTo(const std::string& path, bool lookOnly) const
{
	const auto kv = keyValues(lookOnly);
	std::vector<std::string> lines;
	{
		std::ifstream in(path);
		std::string   line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			lines.push_back(line);
		}
	}
	std::vector<bool> done(kv.size(), false);
	for (auto& line : lines) {
		const auto eq = line.find('=');
		const auto semi = line.find_first_of(";#");
		if (eq == std::string::npos || (semi != std::string::npos && semi < eq))
			continue;
		const std::string k = trim(line.substr(0, eq));
		for (std::size_t i = 0; i < kv.size(); ++i) {
			if (done[i] || k != kv[i].first)
				continue;
			const std::string comment = semi != std::string::npos ? line.substr(semi) : std::string();
			std::string out = kv[i].first + " = " + kv[i].second;
			if (!comment.empty())
				out += std::string(out.size() < 29 ? 29 - out.size() : 1, ' ') + comment;
			line = out;
			done[i] = true;
		}
	}
	for (std::size_t i = 0; i < kv.size(); ++i)
		if (!done[i])
			lines.push_back(kv[i].first + " = " + kv[i].second);
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	if (!out)
		return false;
	for (auto& line : lines)
		out << line << "\r\n";
	return true;
}

// 0.4.0: "WerewolfBeastRace:0.80, OtherRace:1.20" (race editor IDs, any case)
static std::string lower(std::string s)
{
	for (auto& c : s)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

static std::vector<std::pair<std::string, float>> parseRaces(const std::string& s)
{
	std::vector<std::pair<std::string, float>> out;
	std::size_t i = 0;
	while (i < s.size()) {
		std::size_t j = s.find(',', i);
		if (j == std::string::npos) j = s.size();
		const std::string item = trim(s.substr(i, j - i));
		const auto c = item.rfind(':');
		if (c != std::string::npos) {
			try { out.emplace_back(trim(item.substr(0, c)), std::stof(item.substr(c + 1))); } catch (...) {}
		}
		i = j + 1;
	}
	return out;
}

static std::mutex g_raceLock;   // the menu writes it while the game reads it

float Config::raceStrengthFor(const std::string& a_race) const
{
	std::lock_guard lk(g_raceLock);
	if (raceStrength.empty() || a_race.empty())
		return 1.0f;
	const std::string r = lower(a_race);
	for (auto& [n, k] : parseRaces(raceStrength))
		if (lower(n) == r)
			return std::clamp(k, 0.0f, 3.0f);
	return 1.0f;
}

void Config::clearRaces()
{
	std::lock_guard lk(g_raceLock);
	raceStrength.clear();
}

void Config::setRaceStrength(const std::string& a_race, float a_k)
{
	std::lock_guard lk(g_raceLock);
	auto list = parseRaces(raceStrength);
	bool found = false;
	for (auto it = list.begin(); it != list.end();) {
		if (lower(it->first) == lower(a_race)) {
			found = true;
			if (std::fabs(a_k - 1.0f) < 0.005f) { it = list.erase(it); continue; }
			it->second = a_k;
		}
		++it;
	}
	if (!found && std::fabs(a_k - 1.0f) >= 0.005f)
		list.emplace_back(a_race, a_k);
	std::string s;
	for (auto& [n, k] : list) {
		char b[96];
		std::snprintf(b, sizeof(b), "%s%s:%.2f", s.empty() ? "" : ", ", n.c_str(), k);
		s += b;
	}
	raceStrength = s;
}

std::string Config::defaultsFile(const std::string& a_own)
{
	if (a_own.empty())
		return {};
	const std::filesystem::path p(a_own);
	return (p.parent_path() / "Defaults" / p.filename()).string();
}

void Config::resetDefaults()
{
	const int  key = megaKey, mods = megaKeyMods;
	const bool dbg = debugLog, tim = timingLog;
	const std::string races = raceStrength;
	const bool        fem = isFemale;
	if (fem || !ownFile.empty()) {   // 0.4.4: the women's set (0.4.6: or a head profile's): the per-head settings back to as installed, the shared ones kept
		Config d{};
		for (auto& [k, v] : d.keyValues(true))
			applyKey(k, v);
		if (!ownFile.empty())   // 0.5.2: a head profile: its own defaults as shipped (Heads\Defaults), over those
			loadFile(defaultsFile(ownFile), true);
		save();
		return;
	}
	const Config keep = *this;   // 0.6.5: the maw's settings are on their own page - kept
	*this = Config{};
	mawOn = keep.mawOn;
	mawTongue = keep.mawTongue;
	mawSkinSmart = keep.mawSkinSmart;
	mawStyle = keep.mawStyle;
	vampTeeth = keep.vampTeeth;
	teethLook = keep.teethLook;
	mawWet = keep.mawWet;
	mawTeeth = keep.mawTeeth;
	mawTongueTex = keep.mawTongueTex;
	mawHueShift = keep.mawHueShift;
	tongueHueShift = keep.tongueHueShift;
	tipOn = keep.tipOn;
	npcMaws = keep.npcMaws;
	npcPresets = keep.npcPresets;
	for (int q = 0; q < 5; ++q) {
		npcTongues[q] = keep.npcTongues[q];
		npcMawTex[q] = keep.npcMawTex[q];
		npcTongueTex[q] = keep.npcTongueTex[q];
	}
	tipStrength = keep.tipStrength;
	tipHueShift = keep.tipHueShift;
	mawRestore = keep.mawRestore;
	for (int q = 0; q < 3; ++q) {
		mawColour[q] = keep.mawColour[q];
		tongueColour[q] = keep.tongueColour[q];
		tipColour[q] = keep.tipColour[q];
	}
	raceStrength = races;
	megaKey = key;
	megaKeyMods = mods;
	debugLog = dbg;
	timingLog = tim;
	save();
}
