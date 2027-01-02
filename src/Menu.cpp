#include "Menu.h"
#include "Config.h"
#include "Heads.h"
#include "SKSEMenuFramework.h"
#include "DeepFit.h"
#include <filesystem>
#include <cstring>
#include <map>

// 0.3.0: DeepFit's page in the SKSE Menu Framework. Every change takes effect at once (the next frame) and is written
// back to DeepFit.ini, so it is there after a restart too.
// 0.4.0: a test page, presets, cheeks / gulps / gags / shapes, and translations (Data\SKSE\Plugins\DeepFit\Translations\
// <the game's language>.ini - "en: English text" then "tr: translated text", the same as Anatomica's).
namespace DeepFit::Menu
{
	namespace
	{
		std::unordered_map<std::string, std::string> g_tr;
		bool                                          g_trLoaded = false;

		void LoadTranslations()
		{
			g_trLoaded = true;
			g_tr.clear();
			std::string lang = Config::get().language;   // 0.6.9q: chosen on the Info page (empty: the game's)
			if (lang.empty())
				if (auto* ini = RE::INISettingCollection::GetSingleton())
					if (auto* set = ini->GetSetting("sLanguage:General"); set && set->GetString())
						lang = set->GetString();
			for (auto& ch : lang)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			if (lang.empty() || lang == "english")
				return;
			lang[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(lang[0])));
			std::ifstream in("Data/SKSE/Plugins/DeepFit/Translations/" + lang + ".ini", std::ios::binary);
			if (!in)
				return;
			std::string line, en;
			while (std::getline(in, line)) {
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				if (line.size() >= 3 && line[0] == '\xEF' && line[1] == '\xBB' && line[2] == '\xBF')
					line = line.substr(3);
				if (line.rfind("en: ", 0) == 0)
					en = line.substr(4);
				else if (line.rfind("tr: ", 0) == 0 && !en.empty()) {
					g_tr[en] = line.substr(4);
					en.clear();
				}
			}
			logs::info("DeepFit: {} menu lines translated ({})", g_tr.size(), lang);
		}

		const char* T(const char* en)
		{
			if (!g_trLoaded)
				LoadTranslations();
			if (g_tr.empty())
				return en;
			auto it = g_tr.find(en);
			return it == g_tr.end() ? en : it->second.c_str();
		}

		// z69: the Search page - only the settings whose name (or section) has what was typed in it, from every page
		char        g_findBuf[96]{};
		std::string g_find;               // (lower case; empty = not searching)
		bool        g_findActive = false;   // (a page body drawn for the Search page)
		bool        g_secOpen = true;       // z88: the section being drawn is unfolded
		bool        g_lastShown = true;     // (the last setting drawn - its (?) goes with it)
		std::string g_findPage, g_findSection;
		bool        g_findHeadShown = false;
		int         g_findHits = 0;
		std::string FindLower(const char* t)
		{
			std::string l = t ? t : "";
			if (const auto at = l.find("##"); at != std::string::npos) l.resize(at);
			for (auto& ch : l) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return l;
		}
		const char* T(const char* en);
		bool        AdvancedHidden();   // z79 (below)
		bool FindMatches(const char* label)
		{
			if (!g_findActive) return true;
			if (g_find.empty()) return false;
			const auto has = [](const std::string& hay) { return hay.find(g_find) != std::string::npos; };
			return has(FindLower(label)) || has(FindLower(T(label))) || has(FindLower(g_findSection.c_str())) || has(FindLower(T(g_findSection.c_str())));
		}
		// (the page and section a match is from, above the first one shown from it)
		void FindHeading()
		{
			if (!g_findActive || g_findHeadShown) return;
			g_findHeadShown = true;
			std::string h = T(g_findPage.c_str());
			if (!g_findSection.empty()) h += std::string(" - ") + T(g_findSection.c_str());
			ImGuiMCP::SeparatorText(h.c_str());
		}
		// (a control that is not a setting: hidden while searching, and the (?) after it too)
		bool FindHide()
		{
			if (!g_findActive) return !g_secOpen;   // z88: (a folded section's other controls too)
			g_lastShown = false;
			return true;
		}

		void Help(const char* text)
		{
			if (g_findActive && !g_lastShown)
				return;
			if (!g_findActive && !g_secOpen)   // z88: (a folded section's)
				return;
			ImGuiMCP::SameLine();
			ImGuiMCP::TextDisabled("(?)");
			if (ImGuiMCP::IsItemHovered()) {
				ImGuiMCP::BeginTooltip();
				ImGuiMCP::PushTextWrapPos(420.0f);
				ImGuiMCP::TextUnformatted(T(text));
				ImGuiMCP::PopTextWrapPos();
				ImGuiMCP::EndTooltip();
			}
		}

		// 0.4.1: MFEE's Max (MuFacialExpressionExtended.ini) - read, and written by the button
		constexpr const char* kMfeeIni = "Data/SKSE/Plugins/MuFacialExpressionExtended.ini";
		bool  g_mfeeChanged = false;
		float g_mfeeMax = -1.0f;
		bool  g_mfeeRead = false;

		float MfeeMax()
		{
			if (g_mfeeRead)
				return g_mfeeMax;
			g_mfeeRead = true;
			std::ifstream in(kMfeeIni);
			std::string   line;
			while (std::getline(in, line)) {
				auto t = line.find_first_not_of(" \t");
				if (t == std::string::npos || line.compare(t, 3, "Max") != 0)
					continue;
				const auto eq = line.find('=');
				if (eq == std::string::npos)
					continue;
				try { g_mfeeMax = std::stof(line.substr(eq + 1)); } catch (...) {}
				break;
			}
			return g_mfeeMax;
		}

		void SetMfeeMax(float v)
		{
			std::vector<std::string> lines;
			{
				std::ifstream in(kMfeeIni, std::ios::binary);
				std::string   line;
				while (std::getline(in, line)) {
					if (!line.empty() && line.back() == '\r')
						line.pop_back();
					lines.push_back(line);
				}
			}
			if (lines.empty())
				return;
			bool done = false;
			for (auto& l : lines) {
				auto t = l.find_first_not_of(" \t");
				if (!done && t != std::string::npos && l.compare(t, 3, "Max") == 0 && l.find('=') != std::string::npos) {
					char b[48];
					std::snprintf(b, sizeof(b), "Max = %.1f", v);
					l = b;
					done = true;
				}
			}
			if (!done)
				return;
			std::ofstream out(kMfeeIni, std::ios::binary | std::ios::trunc);
			for (auto& l : lines)
				out << l << "\r\n";
			g_mfeeChanged = true;
			g_mfeeRead = false;
			logs::info("DeepFit: MFEE's Max set to {:.0f} in its ini (after a restart)", v);
		}

		// 0.5.2: a preset drop-down on each section of a page, for that head (men's, women's or a head profile): the built-in
		// Subtle / Default / Extreme for just that section's sliders, and the player's own presets for that section. Which
		// settings a section holds is found by itself: the sliders drawn under it the first time (each nudged once to see
		// which setting it is)
		struct SectionCtx
		{
			Config*     c = nullptr;
			std::string head;            // its folder under Presets\Sections
			const void* body = nullptr;  // which page
		};
		struct SectionInfo
		{
			bool                                            recording = false, done = false;
			std::vector<std::pair<int, std::ptrdiff_t>>     offs;   // 0 float, 1 bool, 2 int - where in the settings
			std::vector<std::string>                        keys;
		};
		struct SectionUI
		{
			char                     name[64] = {};
			std::vector<std::string> files;
			bool                     looked = false;
		};
		SectionCtx                                   g_sec;
		bool                                         g_headRigged = true;   // z88: the head a page is drawn for has DeepFit's rig (no mouth bones of its own) - true for the main set
		int                                          g_headKind = -1;   // 1.2.16b: the head a page is drawn for: 1 a snout (Muzzle bones), 0 not, -1 the main set (all shown)
		std::unordered_map<std::string, SectionInfo> g_secs;
		std::unordered_map<std::string, SectionUI>   g_secUI;
		SectionInfo*                                 g_cur = nullptr;
		bool                                         g_secChanged = false;

		void Track(int type, void* p)
		{
			if (!g_cur || !g_cur->recording || !g_sec.c)
				return;
			const auto off = static_cast<char*>(p) - reinterpret_cast<char*>(g_sec.c);
			if (off >= 0 && off < static_cast<std::ptrdiff_t>(sizeof(Config)))
				g_cur->offs.emplace_back(type, off);
		}

		// the section's sliders were drawn once: nudge each and see which setting moved
		void FinishSection()
		{
			if (g_cur && g_cur->recording && g_sec.c) {
				Config&    c = *g_sec.c;
				const auto kv0 = c.keyValues(true);
				for (auto& [type, off] : g_cur->offs) {
					void* p = reinterpret_cast<char*>(&c) + off;
					float of = 0.0f;
					bool  ob = false;
					int   oi = 0;
					if (type == 0) { of = *static_cast<float*>(p); *static_cast<float*>(p) = of + 1000.5f; }
					else if (type == 1) { ob = *static_cast<bool*>(p); *static_cast<bool*>(p) = !ob; }
					else { oi = *static_cast<int*>(p); *static_cast<int*>(p) = oi + 1000; }
					const auto kv1 = c.keyValues(true);
					if (type == 0) *static_cast<float*>(p) = of;
					else if (type == 1) *static_cast<bool*>(p) = ob;
					else *static_cast<int*>(p) = oi;
					for (std::size_t i = 0; i < kv0.size() && i < kv1.size(); ++i)
						if (kv0[i].second != kv1[i].second) {
							if (std::find(g_cur->keys.begin(), g_cur->keys.end(), kv0[i].first) == g_cur->keys.end())
								g_cur->keys.push_back(kv0[i].first);
							break;
						}
				}
				g_cur->recording = false;
				g_cur->done = true;
			}
			g_cur = nullptr;
		}

		std::string SafeName(std::string n)
		{
			for (auto& ch : n)
				if (std::strchr("\\/:*?\"<>|", ch)) ch = '_';
			return n;
		}
		std::string SectionDir(const char* section) { return "Data/SKSE/Plugins/DeepFit/Presets/Sections/" + SafeName(g_sec.head) + "/" + SafeName(section); }

		void Preset(Config& c, int which);

		// the built-in set for this head: a head profile with its own defaults (Heads\Defaults) uses those as Default, and
		// Subtle / Extreme as the same steps from it as the men's built-in ones take; any other head the men's built-in ones
		void Builtin(Config& t, int which)
		{
			const std::string df = Config::defaultsFile(t.ownFile);
			Config            d = t;
			if (df.empty() || !d.loadFile(df, true)) {
				Preset(t, which);
				return;
			}
			if (which == 1) {
				for (auto& [k, v] : d.keyValues(true))
					t.applyKey(k, v);
				return;
			}
			Config hs = t, hd = t, he = t;
			Preset(hs, 0);
			Preset(hd, 1);
			Preset(he, 2);
			const auto ks = hs.keyValues(true), kd = hd.keyValues(true), ke = he.keyValues(true), kD = d.keyValues(true);
			for (std::size_t i = 0; i < kD.size() && i < kd.size(); ++i) {
				std::string v = kD[i].second;
				if (ks[i].second != kd[i].second || ke[i].second != kd[i].second) {
					try {
						const float s = std::stof(which == 0 ? ks[i].second : ke[i].second), m = std::stof(kd[i].second), mine = std::stof(kD[i].second);
						char b[32];
						std::snprintf(b, sizeof(b), "%.2f", std::fabs(m) > 1e-4f ? mine * s / m : s);
						v = b;
					} catch (...) {}
				}
				t.applyKey(kD[i].first, v);
			}
		}

		void SectionPresets(const char* section, SectionInfo& s)
		{
			Config&    c = *g_sec.c;
			SectionUI& ui = g_secUI[g_sec.head + "|" + section];
			auto       take = [&](const Config& from) {
                const auto kv = from.keyValues(true);
                for (auto& [k, v] : kv)
                    if (std::find(s.keys.begin(), s.keys.end(), k) != s.keys.end())
                        c.applyKey(k, v);
                g_secChanged = true;
			};
			ImGuiMCP::PushID(section);
			ImGuiMCP::SetNextItemWidth(220.0f);
			if (ImGuiMCP::BeginCombo(T("Section preset"), T("Choose..."))) {
				if (!ui.looked) {
					ui.looked = true;
					ui.files.clear();
					std::error_code ec;
					for (auto it = std::filesystem::directory_iterator(SectionDir(section), ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
						if (it->is_regular_file(ec) && it->path().extension() == ".ini")
							ui.files.push_back(it->path().stem().string());
				}
				static const char* kB[] = { "Subtle", "Default", "Extreme" };
				for (int i = 0; i < 3; ++i)
					if (ImGuiMCP::Selectable(T(kB[i]))) {
						Config t = c;
						Builtin(t, i);
						take(t);
					}
				if (!ui.files.empty())
					ImGuiMCP::Separator();
				for (auto& n : ui.files)
					if (ImGuiMCP::Selectable(n.c_str())) {
						Config t = c;
						if (t.loadFile(SectionDir(section) + "/" + n + ".ini", true)) {
							take(t);
							logs::info("DeepFit: section preset \"{}\" ({}, {}) loaded", n, section, g_sec.head);
						}
					}
				ImGuiMCP::EndCombo();
			} else
				ui.looked = false;
			ImGuiMCP::SameLine();
			ImGuiMCP::SetNextItemWidth(140.0f);
			ImGuiMCP::InputText("##secname", ui.name, sizeof(ui.name));
			ImGuiMCP::SameLine();
			if (ImGuiMCP::SmallButton(T("Save section")) && ui.name[0]) {
				std::error_code ec;
				std::filesystem::create_directories(SectionDir(section), ec);
				std::ofstream out(SectionDir(section) + "/" + SafeName(ui.name) + ".ini", std::ios::binary | std::ios::trunc);
				out << "; DeepFit section preset - " << section << " (" << g_sec.head << ")\r\n";
				for (auto& [k, v] : c.keyValues(true))
					if (std::find(s.keys.begin(), s.keys.end(), k) != s.keys.end())
						out << k << " = " << v << "\r\n";
				logs::info("DeepFit: section preset \"{}\" ({}, {}) saved", ui.name, section, g_sec.head);
				ui.name[0] = 0;
				ui.looked = false;
			}
			Help("Sets just the sliders in this section: Subtle, Default or Extreme for this head (a head with its own defaults - the Argonian and Khajiit ones - starts from those), or one you saved. Type a name and press \"Save section\" to keep this section's sliders as a preset for this head, in Data\\SKSE\\Plugins\\DeepFit\\Presets\\Sections.");
			ImGuiMCP::PopID();
		}

		// (z69: while searching, only a setting that matches is drawn)
		bool FindShow(const char* label)
		{
			if (!g_findActive) return true;
			g_lastShown = FindMatches(label);
			if (g_lastShown) { FindHeading(); ++g_findHits; }
			return g_lastShown;
		}
		bool Check(const char* label, bool* v) { if (!FindShow(label)) return false; Track(1, v); if (!g_secOpen) return false; return ImGuiMCP::Checkbox(T(label), v); }
		bool Slider(const char* label, float* v, float lo, float hi, const char* fmt) { if (!FindShow(label)) return false; Track(0, v); if (!g_secOpen) return false; return ImGuiMCP::SliderFloat(T(label), v, lo, hi, T(fmt)); }
		// 1.2.16c: where the maw's own settings are - people asked for them without finding the page
		void PointToMaw()
		{
			if (FindHide()) return;
			ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.8f, 0.35f, 1.0f }, "%s",
				T(">> Tongue, teeth, the mouth's texture and colours: the \"Tongue, teeth & mouth look\" page."));
		}
		// z88: each section folds - the ones most people change open, the rest closed until wanted (less clutter)
		bool BasicSection(std::string_view t)
		{
			static const char* kOpen[] = { "Both lips", "Upper lip", "Lower lip", "Corners", "Opening", "How much", "Volume" };
			for (auto* o : kOpen) if (t == o) return true;
			return false;
		}
		void Section(const char* t)
		{
			FinishSection();
			g_secOpen = true;
			if (g_findActive) {   // z69: (searching: its name heads the first match from it)
				g_findSection = t;
				g_findHeadShown = false;
				return;
			}
			if (!g_sec.c) {   // (a page that is not one head's settings: a plain heading, as before)
				ImGuiMCP::SeparatorText(T(t));
				return;
			}
			const std::string hdr = std::string(T(t)) + "###sec_" + t;
			ImGuiMCP::Indent(8.0f);
			g_secOpen = ImGuiMCP::CollapsingHeader(hdr.c_str(), BasicSection(t) ? ImGuiMCP::ImGuiTreeNodeFlags_DefaultOpen : 0);
			ImGuiMCP::Unindent(8.0f);
			auto& s = g_secs[std::to_string(reinterpret_cast<std::uintptr_t>(g_sec.body)) + "|" + t];
			g_cur = &s;
			if (!s.done) {
				s.recording = true;
				s.offs.clear();
				return;
			}
			if (!s.keys.empty() && g_secOpen)
				SectionPresets(t, s);
		}
		// z91: inside a section, the group's less-used settings folded under it (kept next to the rest of their group)
		bool g_subOuter = true, g_subOpened = false;
		void SubFold(const char* t)
		{
			g_subOuter = g_secOpen;
			g_subOpened = false;
			if (g_findActive || !g_secOpen) return;
			g_subOpened = ImGuiMCP::TreeNode((std::string(T(t)) + "###sub_" + t).c_str());
			g_secOpen = g_subOpened;
		}
		void EndSubFold()
		{
			if (g_findActive) return;
			if (g_subOpened) ImGuiMCP::TreePop();
			g_secOpen = g_subOuter;
			g_subOpened = false;
		}
		// z91: settings that do not depend on the head (face reactions, sounds, extra push, swallows and gags, after he
		// pulls out) are set once for every head - drawn only in the "Every head" block at the top of their page
		bool g_sharedBody = false;
		bool SharedHere() { return g_sharedBody; }
		// a page's body drawn for one head: its sections get the drop-down
		bool Body(bool (*body)(Config&, bool), Config& c, bool fem, const std::string& head)
		{
			g_sec = SectionCtx{ &c, head, reinterpret_cast<const void*>(body) };
			g_secChanged = false;
			g_secOpen = true;
			bool ch = body(c, fem);
			FinishSection();
			g_secOpen = true;
			g_sec = SectionCtx{};
			return ch || g_secChanged;
		}

		// 0.4.0: presets - the throat and mouth sliders set together.
		// 0.4.2: Default is Nick's tuned set; Subtle is a softer version of it, Extreme a stronger one (the teeth placement,
		// what is read and how it is measured are left as they are)
		void Preset(Config& c, int which)
		{
			//                         subtle  default  extreme
			auto v = [which](float s, float d, float e) { return which == 0 ? s : which == 2 ? e : d; };
			c.mouthExtra = v(1.20f, 2.06f, 3.50f);
			c.jawUnits = v(3.60f, 2.70f, 2.00f);
			c.lipUnits = v(9.00f, 7.70f, 6.00f);
			c.widenUnits = v(3.00f, 2.30f, 1.70f);
			c.upperLipMax = v(0.90f, 1.20f, 1.80f);
			c.lowerLipMax = v(1.40f, 1.90f, 2.80f);
			c.cornerMax = v(0.70f, 0.90f, 1.40f);
			c.stretch = v(0.00f, 0.08f, 0.25f);
			c.lipCloseMax = 4.00f;
			c.upperLipDown = v(0.45f, 0.61f, 0.80f);
			c.lowerLipUp = 0.0f;
			c.lipRound = v(0.70f, 0.60f, 0.45f);
			c.mouthWideGain = v(0.80f, 1.00f, 1.40f);
			c.mouthWideMax = v(0.60f, 0.80f, 1.30f);
			c.cornerOpen = v(0.14f, 0.20f, 0.30f);
			c.cheekGain = v(0.60f, 1.00f, 1.60f);
			c.cheekMax = v(1.00f, 1.60f, 2.40f);
			c.cheekInner = v(1.80f, 1.50f, 1.20f);
			c.throatFrom = 6.10f;
			c.throatBand = 1.86f;
			c.throatFill = v(0.80f, 1.00f, 1.00f);
			c.throatRest = v(2.40f, 2.00f, 1.40f);
			c.throatShapeGain = v(1.10f, 1.60f, 2.40f);
			c.throatShapeMax = v(2.00f, 3.00f, 4.00f);
			c.throatWideUnits = v(3.00f, 3.00f, 2.20f);
			c.throatWideExtra = v(0.15f, 0.30f, 0.60f);
			c.throatDetail = v(1.20f, 1.60f, 2.20f);
			c.throatMotion = v(0.20f, 0.40f, 0.80f);
			c.throatMotionLen = 6.00f;
			c.gulpSize = v(0.80f, 1.20f, 1.80f);
			c.gagJaw = v(15.0f, 25.0f, 45.0f);
			c.gagSqueeze = v(0.25f, 0.40f, 0.60f);
			c.shapeRidge = v(0.40f, 0.60f, 0.90f);
			c.shapeKnob = v(0.50f, 0.70f, 1.00f);
			c.faceEyes = v(0.35f, 0.53f, 0.80f);
			c.faceBrows = v(0.35f, 0.53f, 0.80f);
			c.faceGag = v(0.35f, 0.53f, 0.85f);
			c.lipDrag = v(0.30f, 0.53f, 0.80f);
			c.lipDragSpeed = 34.0f;
			c.recoverHold = v(0.80f, 1.00f, 1.60f);
			c.recoverOpen = v(0.20f, 0.29f, 0.45f);
		}

		// 0.4.4: custom presets - Data\SKSE\Plugins\DeepFit\Presets\Male (or Female)\<name>.ini, the per-head settings only
		// (made with "Save as preset", shared between players, e.g. for a UBE or 3BA head built for DeepFit)
		std::string PresetDir(bool fem) { return std::string("Data/SKSE/Plugins/DeepFit/Presets/") + (fem ? "Female" : "Male"); }

		std::vector<std::string> PresetFiles(bool fem)
		{
			std::vector<std::string> out;
			std::error_code          ec;
			for (auto it = std::filesystem::directory_iterator(PresetDir(fem), ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
				if (!it->is_regular_file(ec))
					continue;
				auto ext = it->path().extension().string();
				for (auto& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				if (ext == ".ini")
					out.push_back(it->path().stem().string());
			}
			std::sort(out.begin(), out.end());
			return out;
		}

		bool PresetsFor(Config& c, bool fem)
		{
			bool ch = false;
			ImGuiMCP::PushID(fem ? "presets_f" : "presets_m");
			ImGuiMCP::Text("%s", T("Built in:"));
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button(T("Subtle"))) { Builtin(c, 0); ch = true; }   // 0.6.9q: a head profile's own defaults
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button(T("Default"))) { Builtin(c, 1); ch = true; }   // 0.6.9q: a head profile's own defaults
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button(T("Extreme"))) { Builtin(c, 2); ch = true; }   // 0.6.9q: a head profile's own defaults
			Help("Sets the mouth, lips, cheeks, throat, swallow / gag, face and lip-drag sliders together - Default is the tuned set, Subtle softer, Extreme stronger. Fine-tune them below afterwards. Teeth placement and what DeepFit reads are left as they are.");
			static std::vector<std::string> files[2];
			static bool                     looked[2] = { false, false };
			if (!looked[fem]) {
				looked[fem] = true;
				files[fem] = PresetFiles(fem);
			}
			ImGuiMCP::Text("%s", T("Your presets:"));
			if (files[fem].empty()) {
				ImGuiMCP::SameLine();
				ImGuiMCP::TextDisabled("%s", T("none yet"));
			}
			for (auto& n : files[fem]) {
				ImGuiMCP::SameLine();
				if (ImGuiMCP::Button(n.c_str())) {
					if (c.loadFile(PresetDir(fem) + "/" + n + ".ini", true)) {
						ch = true;
						logs::info("DeepFit: preset \"{}\" loaded ({})", n, fem ? "women" : "men");
					}
				}
			}
			ImGuiMCP::SameLine();
			if (ImGuiMCP::SmallButton(T("Refresh")))
				looked[fem] = false;
			static char name[2][64] = { "", "" };
			ImGuiMCP::InputText(T("Name"), name[fem], sizeof(name[fem]));
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button(T("Save as preset")) && name[fem][0]) {
				std::string n = name[fem];
				for (auto& ch2 : n)
					if (std::strchr("\\/:*?\"<>|", ch2)) ch2 = '_';
				std::error_code ec;
				std::filesystem::create_directories(PresetDir(fem), ec);
				if (c.saveTo(PresetDir(fem) + "/" + n + ".ini", true))
					logs::info("DeepFit: preset \"{}\" saved ({})", n, fem ? "women" : "men");
				looked[fem] = false;
				name[fem][0] = 0;
			}
			Help("Saves every per-head setting (mouth, lips, face, throat, sounds) as a preset file in Data\\SKSE\\Plugins\\DeepFit\\Presets\\Male (or Female). Share the file with a head you built for DeepFit (a UBE or 3BA head, say) - others put it in the same folder and load it here.");
			ImGuiMCP::PopID();
			return ch;
		}

		// 1.2.1: a custom head (added from the menu) can be dropped again - asked twice, then its file is deleted
		void DeleteCustomButton(const HeadProfile& h)
		{
			static std::string pending;
			ImGuiMCP::SameLine();
			if (pending != h.file) {
				if (ImGuiMCP::SmallButton(T("Delete this custom head")))
					pending = h.file;
				return;
			}
			ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.6f, 0.3f, 1.0f }, "%s", T("Delete it?"));
			ImGuiMCP::SameLine();
			if (ImGuiMCP::SmallButton(T("Yes, delete"))) {
				if (Heads::DeleteCustom(h.file))
					DeepFit::RequestHeadReload();
				pending.clear();
			}
			ImGuiMCP::SameLine();
			if (ImGuiMCP::SmallButton(T("No")))
				pending.clear();
		}

		// 1.2.1: every head in the load order that no head profile covers (a custom race's head - UBE and the like), with a
		// search box: "Add" makes it a custom head profile for every race its head parts are for
		void CustomHeadFinder()
		{
			static std::vector<HeadCandidate> list;
			static int                        listGen = -1;
			static char                       search[128] = {};
			static std::string                told;
			if (!ImGuiMCP::CollapsingHeader(T("Add a custom head")))
				return;
			ImGuiMCP::PushID("customheads");
			static int  hphGen = -1;   // 1.2.4
			static bool hphAsked = false;
			if (!hphAsked) {   // the first time it is opened: look for supported head copies too (DeepFit's own look at the game's start does when it is on)
				hphAsked = true;
				if (!Heads::HphAuto())
					DeepFit::RequestHphScan();
			}
			{
				bool on = Heads::HphAuto();
				if (ImGuiMCP::Checkbox(T("Add supported head copies by itself"), &on))
					Heads::SetHphAuto(on);
				Help("At each game start (once it has settled) DeepFit looks for heads other mods ship that are copies of a head DeepFit supports (High Poly Head's, so far) without the mouth bones - Children of Dawn's Beauty and the like - and adds each new one under Supported head copies > its head type > its mod. Each starts with your settings for the head it copies, as they are now. A copy you delete is not added again.");
				ImGuiMCP::SameLine();
				if (DeepFit::HphScanning())
					ImGuiMCP::TextDisabled("%s", T("Checking..."));
				else if (ImGuiMCP::SmallButton(T("Check now")))
					DeepFit::RequestHphScan(true);
				Help("Looks through every head again now (not only the ones not looked at before) and adds the supported head copies it finds - except ones you deleted.");
			}
			if (listGen != Heads::Generation() || hphGen != Heads::HphScanGeneration() || ImGuiMCP::SmallButton(T("Look again"))) {
				list = Heads::Unsupported();
				listGen = Heads::Generation();
				hphGen = Heads::HphScanGeneration();
			}
			ImGuiMCP::TextWrapped("%s", T("Heads in your load order that DeepFit has no head profile for (a custom race's head - UBE and the like). Add one to give it its own settings for every race it is made for; it then has its own drop-down above, under Custom heads, and can be deleted there. DeepFit fits the mouth bones the head has (High Poly Head's, or bones with the same names) - a head without them gets no fitting."));
			ImGuiMCP::TextWrapped("%s", T("Copies of a supported head (High Poly Head's, so far) that another mod ships in its own folder without the mouth bones - Children of Dawn's Beauty and the like - are marked in green: \"Add as a supported head copy\" lets DeepFit move them with its own bones and morphs, the same way as the head they copy - on pre-made NPC faces too, without changing that mod's files."));
			static bool onlyMovable = true;   // 1.2.5
			ImGuiMCP::Checkbox(T("Only heads DeepFit can move"), &onlyMovable);
			Help("On: only copies of a head DeepFit supports (marked in green) - the ones it can move as they are. Off: every head in your load order that has no head profile yet (a custom race's head, say), for adding by hand.");
			ImGuiMCP::InputTextWithHint("##search", T("Search (head, race or mesh)..."), search, sizeof(search));
			std::string q = search;
			for (auto& c : q) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			int shown = 0;
			if (ImGuiMCP::BeginChild("##list", ImGuiMCP::ImVec2(0.0f, 260.0f), true)) {
				for (std::size_t i = 0; i < list.size(); ++i) {
					const auto& c = list[i];
					std::string races;
					for (auto& r : c.races) races += (races.empty() ? "" : ", ") + r;
					std::string hay = c.name + " " + c.mesh + " " + races;
					for (auto& ch : hay) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					if (!q.empty() && hay.find(q) == std::string::npos)
						continue;
					if (onlyMovable && c.hphKind < 0)
						continue;
					if (++shown > 200)
						break;
					ImGuiMCP::PushID(static_cast<int>(i));
					const auto& kinds = Heads::HphKinds();
					const bool  hph = c.hphKind >= 0 && c.hphKind < static_cast<int>(kinds.size());
					if (hph) {   // 1.2.4: a supported head's copy without the mouth bones - added with DeepFit's rig
						if (ImGuiMCP::SmallButton(T("Add as a supported head copy"))) {
							std::string file;
							if (Heads::AddHphCopy(c, file)) {
								told = std::string(T("Added: ")) + std::filesystem::path(file).filename().string() + T(" - if its face does not move yet, restart the game once.");
								DeepFit::RequestHeadReload();
							} else
								told = T("Could not write the head file.");
						}
					} else if (ImGuiMCP::SmallButton(T("Add"))) {
						std::string file;
						if (Heads::AddCustom(c, file)) {
							told = std::string(T("Added: ")) + std::filesystem::path(file).filename().string();
							DeepFit::RequestHeadReload();
						} else
							told = T("Could not write the head file.");
					}
					ImGuiMCP::SameLine();
					ImGuiMCP::Text("%s%s%s", c.name.c_str(), c.sex == 1 ? T(" (women)") : c.sex == -1 ? T(" (men and women)") : "", c.seen ? T("  - seen in game") : "");
					if (hph)
						ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 0.5f, 0.85f, 0.5f, 1.0f }, "    %s%s %s", T("Supported head copy without the mouth bones - DeepFit can move it: "), kinds[c.hphKind].type.c_str(), kinds[c.hphKind].name.c_str());
					ImGuiMCP::TextDisabled("    %s | %s", c.mesh.c_str(), races.c_str());
					ImGuiMCP::PopID();
				}
				if (shown == 0)
					ImGuiMCP::TextDisabled("%s", list.empty() ? T("Every head in your load order already has a head profile.") :
					                             onlyMovable ? T("No copies of a supported head without a profile (untick the box above to see every other head).") : T("Nothing matches the search."));
			}
			ImGuiMCP::EndChild();
			if (!told.empty())
				ImGuiMCP::TextDisabled("%s", told.c_str());
			ImGuiMCP::PopID();
		}

		void HeadBlockImpl(std::size_t i, bool (*body)(Config&, bool));   // 1.2.4 (below): one head profile's drop-down
		// each page: the men's settings, then the same for women's heads in a drop-down at the bottom
		void Page(bool (*body)(Config&, bool))
		{
			auto& m = Config::get();
			// 0.4.6: the main (men's / human) set in a drop-down too, like the women's and each head profile's (open at first)
			// 1.2.6: only a safety fallback now - High Poly Head's human man has his own profile like every other head
			if (ImGuiMCP::CollapsingHeader(T("No-profile fallback (men)"))) {
				ImGuiMCP::TextWrapped("%s", T("A safety fallback only: used for a man's head that has no head profile at all. Every head DeepFit supports has its own drop-down below - change those. Saved to DeepFit.ini."));
				ImGuiMCP::PushID("men");
				if (Body(body, m, false, "Men"))
					m.save();
				ImGuiMCP::PopID();
			}
			ImGuiMCP::Spacing();
			// 0.6.6: the general women's set is not shown (every woman's head DeepFit fits has its own profile below); it is
			// still used, as it was last set, for a woman's head built for DeepFit that has no profile
			if (false && ImGuiMCP::CollapsingHeader(T("Women's heads (built for DeepFit)"))) {
				auto& f = Config::female();
				if (m.malesOnly)
					ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.75f, 0.3f, 1.0f }, "%s", T("Women's heads are off - switch on \"Women's heads too\" on the Info page to use these."));
				ImGuiMCP::TextDisabled("%s", T("Used for women whose head is built for DeepFit; saved to DeepFit_Female.ini."));
				ImGuiMCP::PushID("female");
				if (Body(body, f, true, "Women"))
					f.save();
				ImGuiMCP::PopID();
			}
			// 0.4.6: every head profile (Heads\*.ini) - its own settings, saved into its file
			// 1.2.1: in folders by head type (High Poly Head, the game's own heads, other, custom heads); a custom head can be
			// deleted, and any head the load order has that no profile covers can be added (CustomHeadFinder, at the bottom)
			auto& heads = Heads::All();
			int   gi = 0;
			for (const auto& group : Heads::Groups()) {
				std::vector<std::size_t> in;
				for (std::size_t i = 0; i < heads.size(); ++i)
					if (!heads[i].hidden && heads[i].group == group)
						in.push_back(i);
				if (in.empty())
					continue;
				const std::string glabel = std::string(T(group.c_str())) + " (" + std::to_string(in.size()) + ")###grp" + std::to_string(gi++);
				if (!ImGuiMCP::CollapsingHeader(glabel.c_str()))
					continue;
				ImGuiMCP::Indent();
				// 1.2.4: custom heads in folders - their kind (High Poly Head, UBE...), then the mod each comes from
				std::vector<std::size_t> order = in;
				std::map<std::string, std::map<std::string, std::vector<std::size_t>>> tree;
				const bool nested = group == Heads::kGroupCustom || group == Heads::kGroupCopies;
				if (nested) {
					for (auto i : in)
						tree[heads[i].type.empty() ? std::string("Other") : heads[i].type][heads[i].source.empty() ? std::string("Added by hand") : heads[i].source].push_back(i);
					order.clear();
				}
				auto headBlock = [&](std::size_t i) { HeadBlockImpl(i, body); };
				if (nested) {
					int ti = 0;
					for (auto& [type, bySrc] : tree) {
						std::size_t n = 0;
						for (auto& [src, v] : bySrc) n += v.size();
						const std::string tl = std::string(T(type.c_str())) + " (" + std::to_string(n) + ")###ctype" + std::to_string(ti++);
						if (!ImGuiMCP::TreeNode(tl.c_str()))
							continue;
						int si = 0;
						for (auto& [src, v] : bySrc) {
							const std::string sl = src + " (" + std::to_string(v.size()) + ")###csrc" + std::to_string(ti) + "_" + std::to_string(si++);
							if (!ImGuiMCP::TreeNode(sl.c_str()))
								continue;
							std::sort(v.begin(), v.end(), [&](std::size_t a, std::size_t b) { return heads[a].name < heads[b].name; });   // 1.2.5
							for (auto i : v)
								headBlock(i);
							ImGuiMCP::TreePop();
						}
						ImGuiMCP::TreePop();
					}
				}
				for (auto i : order)
					headBlock(i);
				ImGuiMCP::Unindent();
			}
			ImGuiMCP::Spacing();
			CustomHeadFinder();
		}

		void HeadBlockImpl(std::size_t i, bool (*body)(Config&, bool))
		{
			{
				auto& heads = Heads::All();
				{
					auto&       h = heads[i];
					// 1.2.5: a supported head copy's name already says whose head it is ("Human female (...)") - its "Sex = any"
					// (so a woman's face on a record set to male is fitted too) is not shown as "(men and women)"
					const bool  copy = h.custom && !h.rigTri.empty();
					std::string label = h.name + (copy ? std::string() : h.sex == 1 ? std::string(T(" (women)")) : h.sex == -1 ? std::string(T(" (men and women)")) : std::string()) + "###head" + std::to_string(i);
					if (!ImGuiMCP::CollapsingHeader(label.c_str()))
						return;
					std::string who;
					for (auto& r : h.races) who += (who.empty() ? "" : ", ") + r;
					for (auto& m : h.meshes) who += (who.empty() ? "" : ", ") + m;
					ImGuiMCP::TextDisabled("%s %s", T("Used for:"), who.empty() ? T("(nothing set - add Races or HeadMeshes to its file)") : who.c_str());
					ImGuiMCP::TextDisabled("%s %s", T("Saved to"), std::filesystem::path(h.file).filename().string().c_str());
					ImGuiMCP::PushID(static_cast<int>(1000 + i));
					g_headKind = std::any_of(h.bones.begin(), h.bones.end(), [](const HeadBone& b) { return b.name.rfind("Muzzle", 0) == 0; }) ? 1 : 0;
					g_headRigged = !h.rig.empty() || !h.rigTri.empty();   // z88
					if (Body(body, h.cfg, h.sex == 1, h.name + (h.sex == 1 ? " (women)" : "")))
						h.cfg.save();
					g_headKind = -1;
					g_headRigged = true;
					// 0.5.2: this head back to its own defaults (as shipped - Heads\Defaults - or as installed)
					if (ImGuiMCP::SmallButton(T("This head back to its defaults")))
						h.cfg.resetDefaults();
					{   // 1.2.16
						bool lockIt = h.locked;
						ImGuiMCP::SameLine();
						if (ImGuiMCP::Checkbox(T("Locked###lock"), &lockIt))
							Heads::SetLocked(i, lockIt);
						Help("Locked: calibrating, group defaults and learning never change this head (your own tuning stays). The sliders here still work.");
					}
					if (h.custom)   // 1.2.1: only a head added from the menu - the heads DeepFit ships stay
						DeleteCustomButton(h);
					// 1.2.4: a supported head copy: its settings taken again from the head it copies, as that is set now (asked twice)
					if (const std::string src = Heads::CopySourceName(i); !src.empty()) {
						static std::size_t pending = static_cast<std::size_t>(-1);
						if (pending != i) {
							if (ImGuiMCP::SmallButton((std::string(T("Use my settings from ")) + src).c_str()))
								pending = i;
							Help("Replaces this head's settings with the ones you have now for the head it is a copy of. Handy when it was added before you had tuned that head (a new game, say).");
						} else {
							ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.6f, 0.3f, 1.0f }, "%s", T("Replace this head's settings with those? Its own changes are lost."));
							ImGuiMCP::SameLine();
							if (ImGuiMCP::SmallButton(T("Yes, replace"))) {
								Heads::CopySourceSettings(i);
								pending = static_cast<std::size_t>(-1);
							}
							ImGuiMCP::SameLine();
							if (ImGuiMCP::SmallButton(T("No")))
								pending = static_cast<std::size_t>(-1);
						}
					}
					ImGuiMCP::PopID();
				}
			}
		}

		bool LipsBody(Config& c, bool)
		{
			// 0.6.9n: grouped by what they move - both lips, the upper lip, the lower lip, the lower jaw, the corners, timing
			bool ch = false;
			// 1.2.16z: the lip ring's shape - each head its own (a man's and a woman's mouths are not the same size)
			if (false) {   // z70: the lip ring is retired
				Section("Lip ring");
			ch |= Check("Lip ring on this head", &c.ringHead);   // z66
			Help("Off: this head keeps the lip bones - the Upper lip, Lower lip and Corners settings below work again, and the ring's settings do nothing for it. The ring stays on for other heads.");
			ch |= Slider("Lip ring: lips spread round the sides", &c.ringSpread, 0.0f, 1.0f, "%.2f");
			ch |= Slider("Lip ring: lips turned out", &c.ringRoll, 0.0f, 1.0f, "%.2f");
			ch |= Slider("Lip ring: upper lip rises at most", &c.ringUplift, 0.0f, 3.0f, "%.2f units");
			ch |= Slider("Lip ring: cheek thickness", &c.ringCheek, 0.0f, 1.0f, "%.2f units");
			ch |= Slider("Lip ring: jaw's share of the opening", &c.ringJawShare, 0.0f, 1.0f, "%.2f");
			ch |= Slider("Lip ring: jaw opens at most", &c.ringJawCap, 0.5f, 3.0f, "x%.2f");
			ch |= Slider("Lip ring: opening squareness", &c.ringSquare, 2.0f, 5.0f, "%.2f");
			Help("2 lays the lips round the shaft in a plain oval; higher squares it off - a flatter lower lip and fuller sides (not a V).");
			ch |= Slider("Lip ring: corners stretch past the shaft", &c.ringCornerOut, 0.0f, 3.0f, "%.2f units");
			Help("How far his lip corners reach out beyond the shaft's sides - a wider mouth round it.");
			ch |= Slider("Lip ring: corners drawn back", &c.ringCornerBack, 0.0f, 2.0f, "%.2f units");   // z66
			Help("Draws his lip corners (and the sides of his lips) back into his face as his mouth opens, so the lips follow the curve of his face round the shaft instead of standing out like a duck's bill. Needs his ring shapes made again: one scene, then a game restart.");
			ch |= Slider("Lip ring: upper lip stands off the shaft", &c.ringUpperClear, -1.0f, 2.0f, "%.2f units");   // z42
			Help("The line his lips meet along is the bottom of his upper lip's red - this keeps it that far over the shaft's top so the red itself rests on the shaft instead of sinking into it. Below 0 presses his upper lip down onto the shaft (less of a pout).");
			ch |= Slider("Lip ring: lips pushed forward", &c.ringForward, -1.0f, 1.0f, "%.2f units");
			Help("His lips pushed forward along the shaft - his jaw and widening shapes draw them back into his mouth, and his upper lip caved in by its corners. Below 0 draws them back against his teeth (less of a duck lip) - that needs his ring shapes made again: one scene, then a game restart.");
			}
			Section("Shaft wrap");   // z43
			ch |= Check("Wrap his lips round the shaft", &c.wrapOn);
			Help("The last step each frame, after MFEE and PPA: any part of his lips and mouth that has ended up inside the shaft is pushed out onto its surface, and the line his lips meet along is held onto it. The shaft is read as one smooth tube along its bones, its thickness learned from its mesh. The lip settings above still make the mouth's shape - this only stops what is left from clipping.");
			if (c.wrapOn) {
				ch |= Slider("Wrap: gap kept off the shaft", &c.wrapPad, -0.5f, 1.0f, "%.2f units");
				ch |= Slider("Wrap: grip", &c.wrapGrip, 0.0f, 1.0f, "%.2f");
				Help("How strongly his lips' meeting line is pulled onto the shaft when it sits just off it (within the distance below). 0 = only pushed out, never pulled in.");
				ch |= Slider("Wrap: grip from", &c.wrapGripDist, 0.1f, 3.0f, "%.2f units off it");
				ch |= Slider("Wrap: upper lip reaches down", &c.wrapUpperGrip, 0.0f, 6.0f, "%.1f units further");
				Help("Where the shaft rides low in the mouth, the upper lip's line is drawn down onto it from this much further off (the inside of the mouth showed in the gap above the shaft). 0 = only from the distance above.");
				ch |= Check("Leave his real mouth bones at rest (test)", &c.wrapBonesRest);   // 1.2.19c
				Help("A test switch. On: a High Poly Head face's real mouth bones are left where they are and his mouth is opened by DeepFit's shapes alone - the way the player's head worked while DeepFit took it for the game head. Off: DeepFit moves the bones too (as before). Flip it during a scene: if his lips stop popping with it on, the bones were what the wrap fell out of step with. Game heads (the rig) aren't affected.");
				ch |= Check("Teeth ride with his lips", &c.teethOnLips);   // z99m
				Help("In a scene, DeepFit's teeth are carried along with his lips (upper teeth with his upper lip, lower with his lower) instead of moving on their own - for a head whose teeth float off its jaw as the mouth opens. The tongue is left as it is.");
				ch |= Slider("Lower lip: pulled down at most", &c.lowerLipCap, 0.0f, 8.0f, "%.1f units");
				Help("The lower lip's bones are never moved further down than this - past it they drag the chin out with them (the \"duck bill\"). The shaft wrap still keeps the lip on the outside of the shaft. 0 = no cap.");
				ch |= Slider("Wrap: drag along the shaft", &c.wrapDrag, 0.0f, 1.0f, "%.2f");
				Help("His lips are carried a little along with the shaft as it moves - drawn in on a thrust, pulled out after it as it withdraws.");
				ch |= Slider("Wrap: ripple", &c.wrapRipple, 0.0f, 1.0f, "%.2f");
				Help("How much the dragged lips spring back past where they sit when the shaft turns round. 0 = they settle without any bounce.");
				ch |= Slider("Wrap: upper lip reaches out along it", &c.wrapUpperReach, 0.0f, 2.0f, "%.2f units");   // z45
				Help("Where his upper lip touches the shaft it is drawn this far out of his mouth along it - a fuller upper lip over a thick one, most of all near its base. 0 = off.");
				ch |= Slider("Wrap: cheeks cover the inside of his mouth", &c.wrapCheek, 0.0f, 2.0f, "%.2f units");   // z52
				Help("Where the inside of his mouth would show through his cheeks or jaw, they swell out over it - this far at most (a filled cheek, not a swollen face); past it the inside of his mouth is pulled in instead. 0 = it is only pulled in.");
			}
			Section("Both lips");
			ch |= Slider("Lips close in onto a slim shaft (most)", &c.lipCloseMax, 0.0f, 4.0f, "%.2f units");
			Help("How far the lips may close in from where the open jaw left them, onto a shaft slimmer than the mouth. The \"closes onto the shaft\" settings below (upper lip, lower lip, corners) only work when this is above 0.");
			ch |= Slider("Lips sit off the shaft (+) or press into it (-)", &c.stretch, -1.0f, 1.0f, "%.2f");
			Help("How tight the lips sit on the shaft: above 0 they open a little wider than it (the lips stretched round it), below 0 they press into it.");
			ch |= Slider("Lip gap from the shaft", &c.lipMargin, 0.0f, 1.0f, "%.2f units");   // 1.2.16 (LipMargin - was only in the .ini)
			Help("The small gap his lips keep from the shaft's surface (Stretch past the shaft is added to it). Lower = they sit right on it; too low and the skin clips into the shaft.");
			ch |= Slider("Lips pucker into an O", &c.lipRound, 0.0f, 1.0f, "%.2f");
			Help("How much the lips push forward into an O. Lower = less of a pucker, more of a wide-open mouth (1 = as before 0.3.8).");
			ch |= Slider("Smooth the lips", &c.lipSmooth, 0.0f, 1.0f, "%.2f");
			Help("Each lip's bones are evened out against the ones next to them, so no single bone pokes out further than its neighbours (a spike at the side of a snout). On people's lips (three bones each) the two side bones are eased toward halfway between the corner and the middle - softens a hard point just in from each corner.");

			Section("Upper lip");
			ch |= Slider("Upper lip: furthest it moves", &c.upperLipMax, 0.0f, 3.0f, "%.1f units");
			Help("The most the upper lip bones may move, up off the shaft or down onto it. Raise it if the shaft goes through the upper lip; lower it if the lip lifts too far.");
			ch |= Slider("Upper lip: pulled down", &c.upperLipDown, -2.0f, 3.0f, "%.2f units");
			Help("While the mouth is full the upper lip is pulled down this far (its middle fully, the sides a little less) - the lip-round shape peaks it up towards the nose. Below 0 it is lifted instead (a cat's muzzle rising off the shaft).");
			ch |= Slider("Upper lip: press-down strength", &c.upperLipClose, 1.0f, 3.0f, "x%.2f");
			Help("How hard the upper lip comes down onto the shaft. On a shallow stroke the thinner front of the shaft rides low and the lip has further to come. Its bones are only half weighted in the head, so they move about twice as far as the lip should: raise it if the upper lip floats above the shaft (2 = about right for High Poly Head).");
			ch |= Slider("Nose rises with the upper lip", &c.noseFollow, 0.0f, 2.0f, "%.2f");   // 1.2.16 (NoseFollow / NoseMax)
			Help("The base of his nose rises by this share of how far his upper lip is pushed up (heads with a nose bone). Above 1 it rises further than the lip - the nose bone only moves part of the nose, so a big one may need 1.2-1.5.");
			ch |= Slider("Nose rises at most", &c.noseMax, 0.0f, 5.0f, "%.2f units");   // (1.2.16c: was 2 at most - a big one still went through the base of the nose)

			Section("Lower lip");
			ch |= Slider("Lower lip: furthest it moves", &c.lowerLipMax, 0.0f, 5.0f, "%.1f units");
			Help("The most the lower lip bones may push down past where the jaw left the lip. Lower it if a gap stays under the shaft (a snout tilted against the shaft reads it taller than it is).");
			ch |= Slider("Lower lip: pushed up", &c.lowerLipUp, 0.0f, 3.0f, "%.2f units");
			Help("While the mouth is full the lower lip is pushed up this far (its middle fully, the sides a little less), closer round the shaft.");
			ch |= Slider("Lower lip: press-up strength", &c.lowerLipClose, 1.0f, 3.0f, "x%.2f");
			Help("When the jaw opens further than the shaft needs (a thick knot, or a low \"Jaw: units per full opening (lower = wider)\"), the lower lip comes back up onto the shaft this many times harder. Raise it if a gap stays under the shaft.");
			ch |= Slider("Lower lip: feels the shaft further in", &c.lowerLipInward, 0.0f, 4.0f, "%.1f units");
			Help("The lower lip also feels the shaft this far further into the mouth, so a shaft sloping down into the mouth draws the front of the lip down to meet it, instead of the lip staying level with where the shaft crosses the lips. 0 = only at the lips.");
			ch |= Slider("Lower lip: rounded out", &c.lowerLipRound, 0.0f, 1.5f, "%.2f units");
			Help("As the jaw opens, the sides of the lower lip (between its middle and the corners) push out and down, so the opening is round instead of a diamond pinched in at the sides. 0 = off. Needs DeepFit's DF_LowerLipRound head shape.");

			Section("Corners");
			ch |= Slider("Corners: furthest they move", &c.cornerMax, 0.0f, 2.5f, "%.1f units");
			Help("The most the corner bones may move, in or out.");
			ch |= Slider("Corners: pull in at most", &c.cornerCloseMax, -1.0f, 6.0f, "%.2f units");
			Help("How far the mouth corners may close in towards the shaft's sides. A snout's corners sit far back from the shaft (a cat's mouth line is long), so they need further than the lips. -1 = the same as \"Lips close in onto a slim shaft (most)\".");
			ch |= Slider("Corners: pull-in strength", &c.cornerClose, 1.0f, 4.0f, "x%.2f");
			Help("The corners come in onto the sides of the shaft this many times harder. Raise it if the sides of the mouth stay open beside the shaft (the Khajiit's corner bones only carry a little of the lips - about 2.5 makes up for it).");
			ch |= Slider("Corners: widen to the shaft", &c.mouthWideGain, 0.0f, 2.5f, "x%.2f");
			Help("The corners pull out to the sides to the schlong's width (DeepFit's DF_MouthWide shape), so the mouth opens wide round it instead of puckering.");
			ch |= Slider("Corners: out at most", &c.mouthWideMax, 0.0f, 3.0f, "%.1f units");
			if (g_headRigged) {   // z88: only heads moved through DeepFit's rig (the rest have their own mouth bones - it does nothing for them)
				ch |= Slider("Corners: strength on a rigged head", &c.rigCornerGain, 0.5f, 5.0f, "x%.2f");   // 1.2.14
				Help("Heads DeepFit moves through rig morphs (copies of High Poly Head without the mouth bones, COR's heads, the game's own heads): their corners carry only about a quarter of their bone's move, so they barely close in or spread. Raise it (x3 or so) if the corners stay put.");
			}

			Section("Timing");
			ch |= Slider("Lips follow speed", &c.smoothSpeed, 4.0f, 40.0f, "%.0f");
			Help("How fast the lips and jaw bones catch up with the shaft (per second). Lower is smoother on a shaft that is thicker in some places than others (a snout's lips jerked from one size to the next); higher sticks closer. Each head keeps its own.");
			ch |= Slider("Jaw opens over at least", &c.openEase, 0.0f, 1.0f, "%.2f s");
			Help("As the tip goes in, the jaw opens no faster than this many seconds for the whole way, so it does not jump open in one frame. Too high and a thick part pushes into the lips before the jaw is open. 0 = off; about 0.2-0.35 for a snout.");
			ch |= Slider("Lips open at least", &c.minOpen, 0.0f, 3.0f, "%.2f units");   // 1.2.16 (was only in the head's .ini - MinOpen)
			Help("While anything is in his mouth his lips stay at least this far open - lower it if a thin part (the end of the shaft on a pull-out) leaves a gap under his lips.");
			ch |= Slider("Corners spread at least", &c.minCorner, 0.0f, 3.0f, "%.2f units");   // (MinCorner)
			Help("The same for the corners of his mouth.");
			ch |= Slider("Lips close slowly on the pull-out", &c.pullOutHold, 0.0f, 2.0f, "%.2f s");
			Help("As he pulls back, only the thin tip is between the lips for a moment and the mouth snapped shut onto it and open again. With this the lips and jaw close no faster than this many seconds - they still open at once round a thicker part. 0 = off; about 0.4-0.8 for a snout.");

			// 1.2.16b: the inside of the mouth (DeepFit's maw) on its own
			Section("Inside of the mouth");
			PointToMaw();   // 1.2.16c
			ch |= Slider("Inside of the mouth: corners tucked in", &c.mawCornerTuck, 0.0f, 1.0f, "%.2f units");   // 1.2.16
			ch |= Slider("Inside of the mouth: corners kept in as the lips spread", &c.mawCornerSpread, 0.0f, 2.0f, "%.2f units");   // 1.2.16c
			ch |= Slider("Inside of the mouth: top raised", &c.mawTopLift, 0.0f, 1.0f, "%.2f units");   // 1.2.16b
			ch |= Slider("Inside of the mouth: bottom lowered", &c.mawBottomDrop, 0.0f, 1.0f, "%.2f units");   // 1.2.16b
			Help("DeepFit's own mouth inside (the maw): how far its corners are drawn in toward the middle as his jaw opens, so they stay behind his lips' corners instead of poking out past them.");

			ch |= Slider("Upper teeth pushed back", &c.upperTeethBack, 0.0f, 2.0f, "%.2f units");   // 1.2.16b
			Help("While it is in his mouth, his upper teeth and gum draw back into his mouth (and a little up), behind his upper lip - for a head whose teeth stand out under the lip in a scene. Back to where they were once it is out. Needs DeepFit's mouth with its DF_TeethBack shape (the Khajiit maws); others ignore it. (Unlike \"Teeth back\" on the Mouth page, which moves the game's own mouth, this moves DeepFit's maw teeth and their gum.)");
			ch |= Slider("Lower teeth pushed down", &c.lowerTeethDown, 0.0f, 2.0f, "%.2f units");   // 1.2.16b
			Help("While it is in his mouth, his lower teeth and gum draw down into his jaw (and a little back), under his lower lip - for when they stand up loose above it. Back to where they were once it is out. Needs DeepFit's mouth with its DF_TeethDown shape (the Argonian and Khajiit maws); others ignore it.");

			// 1.2.16b: what the lips do as it moves (was spread over Upper lip and With each stroke)
			Section("Lip motion");
			ch |= Slider("Lips drag with the stroke", &c.lipDrag, 0.0f, 1.0f, "%.2f units");
			Help("His lips roll out a little as the shaft pulls back and tuck in as it pushes in. 0 = off.");
			ch |= Slider("Lips ripple along the jaw", &c.lipWave, 0.0f, 2.0f, "%.2f units");   // 1.2.16
			Help("With each stroke the lips roll out (pulling back) or tuck in (pushing in) - the front of the mouth first, then the sides and the corners a moment later, so it runs back along the jaw like a wave. Strongest on a snout's long mouth. 0 = off. [Bones: moves the head's mouth bones - High Poly Head and the game's heads; on a rigged-only head (COR, rigged copies) only as far as its rig has those bones.]");
			ch |= Slider("Lips bounce", &c.lipBounce, 0.0f, 1.0f, "%.2f");
			Help("When a stroke turns, the lips overshoot a little and settle, like loose flesh catching up. 0 = they just follow, 1 = loose. Works with the ripple above. It also springs the lips' reaction to a knot or flared head passing them. [Bones: moves the head's mouth bones - High Poly Head and the game's heads; on a rigged-only head (COR, rigged copies) only as far as its rig has those bones.]");
			ch |= Slider("Sucking pulse when still", &c.suckPulse, 0.0f, 1.0f, "%.2f units");
			Help("Held still or stroking slowly (under 2 units a second for over half a second): his side lips, corners and cheeks pull in onto the shaft and let go, every so often. 0 = off. [Bones: moves the head's mouth bones - High Poly Head and the game's heads; on a rigged-only head (COR, rigged copies) only as far as its rig has those bones.]");
			if (c.suckPulse > 0.0f)
				ch |= Slider("Sucking pulse every", &c.suckRate, 0.5f, 5.0f, "%.1f s");

			// 1.2.16c: the lips' own shape round the shaft - shapes made for each head on this PC from its own lips
			Section("Lip shaping");
			if (!FindHide()) ImGuiMCP::TextDisabled("%s", T("Shapes made for each head on your PC from its own lips. DeepFit makes them the first time it sees a head with this version; the game loads them at its next start - so a head you have seen before shows them from the game start after that."));
			ch |= Slider("Upper lip: fullness while stretched", &c.upperLipFull, 0.0f, 4.0f, "%.2f units");
			Help("Stretched over a thick shaft the upper lip goes flat. This keeps its red full and rounded - it comes in as the shaft goes in. 0 = off.");
			ch |= Slider("Lower lip: fullness while stretched", &c.lowerLipFull, 0.0f, 1.5f, "%.2f units");
			Help("The same for the lower lip, so both can be balanced. 0 = off.");
			ch |= Slider("Fullness follows thickness", &c.lipFullByThick, 0.0f, 1.0f, "%.2f");
			Help("1: the fuller the thicker the shaft is at the lips (a thin one leaves them almost as they are). 0: by how far the jaw is open. In between: some of each.");
			ch |= Slider("Fullness: thicker (0) - rolled out (1)", &c.lipFullRolled, 0.0f, 1.0f, "%.2f");
			Help("0: the lips thicken in place - their red grows taller and rounder but hardly comes forward off his face. 1: full and rolled out - pushed out round the shaft as well. In between: a mix of the two.");
			ch |= Slider("Lips pressed onto the shaft", &c.lipPress, 0.0f, 1.0f, "%.2f units");
			Help("The lips' inner edges drawn in onto the shaft where they touch it, so they grip it instead of standing off it with a gap. 0 = off.");
			ch |= Slider("Upper lip drawn along on the pull-out", &c.upperLipDrag, 0.0f, 1.0f, "%.2f units");
			ch |= Slider("Upper lip: pushed forward along the shaft", &c.upperLipOnto, 0.0f, 3.0f, "%.2f units");
			Help("While the shaft is in, his upper lip is pushed out along the shaft by this much, on top of the fitting (its middle the most, the sides 60%). Forced - aim it with the slider below.");
			ch |= Slider("Upper lip: pushed down onto the shaft", &c.upperLipOntoDown, -1.0f, 3.0f, c.upperLipOntoDown < 0.0f ? "with the forward push" : "%.2f units");
			Help("... and down onto it by this much. Leftmost = 0.6 x the forward push. Too much and it goes into the shaft (\"Lips never lag into the shaft\" on the Info page does not hold this one back).");
			Help("As the shaft pulls back, the upper lip is drawn forward along it (the lower lip already rolls out with \"Lips drag with the stroke\"); stronger the faster the stroke. 0 = off.");
			ch |= Slider("Creases at the corners", &c.cornerStrain, 0.0f, 1.0f, "%.2f");
			Help("Fine creases fan out from the corners as they are spread wide round a big one. 0 = off.");
			ch |= Slider("Corners drawn in round the shaft", &c.cornerPull, 0.0f, 2.0f, "%.2f");   // 1.2.16
			Help("Draws the skin round each corner of his mouth forward and in towards the front of his lips (a shape DeepFit makes for his face on this PC the first time he is in a scene). On a snout it brings the far-back corners onto the shaft; on a human mouth it rounds the mouth into an O round the shaft instead of a pointed oval. 0 = off. Works on any head, rigged ones (COR...) too.");

			// 1.2.16b: a snout's own settings, together - shown only for a head with Muzzle bones (Argonian, Khajiit); a
			// person's head has none of the shapes or bones they move
			if (g_headKind != 0) {
				Section("Snout (Argonian, Khajiit)");
				if (!FindHide()) ImGuiMCP::TextDisabled("%s", T("Only snouts (heads with Muzzle bones and their own shapes) - other heads ignore these."));
			ch |= Slider("Upper jaw tilts down", &c.upperJawDown, 0.0f, 1.0f, "%.2f");
			Help("A beast's whole upper snout tilts down onto the shaft as the jaw opens (1 = 10 degrees, about 1.8 units at the tip of an Argonian's). Only heads with DeepFit's DF_UpperJawDown shape (the Argonian High Poly Head) - others ignore it.");
			ch |= Slider("Lips wrap round the shaft", &c.lipWrap, 0.0f, 1.0f, "%.2f");   // 1.2.16b
			Help("The front of a snout's lips closes round the shaft in a ring the shaft's own size (plus \"Lip margin\") - thin or thick, it never closes past it. Comes in as the shaft goes in. Needs the head's own wrap shapes: the Argonian High Poly Heads have them; other heads ignore it. Keep \"Lips pucker into an O\" low with it (that lifts the upper lip).");
			ch |= Slider("Lips zip shut behind it", &c.lipZip, 0.0f, 1.0f, "%.2f");   // 1.2.16b
			Help("Behind the wrap, the lips along the jaw meet as they do with the mouth shut - sealed from the corners forward, however far the jaw is open. On an Argonian it fades out \"Corners pulled forward\" as it goes up (it does that job). Needs the head's own zip shape (the Argonian and Khajiit High Poly Heads).");
			ch |= Slider("Lower lip tip up", &c.lowerLipTip, 0.0f, 2.0f, "%.2f units");   // 1.2.16b
			Help("Raises only the front of a snout's lower lip onto the underside of the shaft, the rest of the lower lip left where it is - for when the tip hangs below the shaft with the jaw open. Comes in as the shaft goes in. Needs the head's own shape (the Argonian High Poly Heads); other heads ignore it.");
			ch |= Slider("Side lips close behind the shaft", &c.sideSeal, 0.0f, 1.0f, "%.2f");   // 1.2.16
			Help("A snout's lips run far back along the jaw; the shaft only fills the front, and behind it the sides hung open with the jaw. This brings the upper and lower side lips (the head's \"Muzzle\" bones) together wherever the shaft is not, so the mouth closes along the jaw line and round the shaft's sides. 1 = they meet; 0 = off. Only heads with Muzzle bones (Argonian, Khajiit) - others ignore it. [Bones: moves the head's mouth bones - High Poly Head and the game's heads; on a rigged-only head (COR, rigged copies) only as far as its rig has those bones.]");

				Section("Snout: lower jaw");
				if (!FindHide()) ImGuiMCP::TextDisabled("%s", T("Only heads with \"Lower Jaw\" bones (the Argonian and Khajiit High Poly Heads) - others ignore these."));
			ch |= Slider("Jaw drops with the lower lip", &c.jawFollow, 0.0f, 2.0f, "x%.2f");
			Help("The whole lower jaw drops (unhinges a little) this many times as far as the front of the lower lip has to go down, so the lip does not stretch on its own. Lower it if the jaw hangs open far below the shaft.");
			ch |= Slider("Jaw drops at most", &c.jawFollowMax, 0.0f, 5.0f, "%.1f units");
			Help("The furthest the jaw bones drop on top of the jaw-open shape.");
			ch |= Slider("Jaw fits the shaft's slope", &c.jawFitShaft, 0.0f, 1.0f, "%.2f");
			Help("Each lower jaw bone (front, middle, back) finds the underside of the shaft right above it and goes to it, so the front of the jaw bends up onto a shaft that slopes up out of the mouth while the back stays lower. 0 = they only follow the lower lip; 1 = they fit the shaft.");

			}
			// z90: settings that change how the shaft is read or fine-tune another setting - folded away at the bottom
			Section("Fine internals");
			if (!FindHide()) ImGuiMCP::TextDisabled("%s", T("How DeepFit reads the shaft and small refinements of the settings above. Most heads never need these changed."));
			ch |= Slider("Lips feel the shaft: along the mouth", &c.lipDepthSlab, 0.2f, 3.0f, "%.2f units");   // 1.2.16 (LipDepthSlab / LipLaneWidth - advanced)
			Help("Advanced: how far in and out from each lip DeepFit looks for the shaft. Wider = smoother on a low-detail shaft, but less exact.");
			ch |= Slider("Lips feel the shaft: across the lip", &c.lipLaneWidth, 0.2f, 3.0f, "%.2f units");
			ch |= Slider("Upper lip: skin below its bones", &c.upperLipSkin, 0.0f, 2.0f, "%.2f units");
			Help("How far this head's upper lip skin hangs below the points DeepFit moves - the lip is kept that much further up off the shaft so the skin itself clears it. Calibration measures it (the lip pressed into the shaft while its bones read clear of it). Raise it if the shaft goes through the upper lip.");
			ch |= Slider("Corners: out with the jaw", &c.cornerOpen, 0.0f, 0.4f, "%.2f");
			Help("The corners also go out by this share of how far the mouth is open.");
			ch |= Slider("Stroke speed for full drag", &c.lipDragSpeed, 5.0f, 60.0f, "%.0f units/s");
			if (c.wrapOn) {
				ch |= Slider("Wrap: slide the shaft's shape", &c.wrapShift, -3.0f, 3.0f, "%.2f units");
				Help("The shaft's learned thickness moved along it - forward (towards the tip) the lips meet a bulge or flare sooner, back later.");
				ch |= Slider("Wrap: shaft thickness", &c.wrapThick, 0.5f, 1.5f, "x%.2f");
				ch |= Slider("Wrap: reach from his mouth", &c.wrapReach, 1.0f, 15.0f, "%.1f units");
				ch |= Slider("Wrap: pushed out at most", &c.wrapMaxPush, 0.2f, 8.0f, "%.1f units");
				Help("Anything deeper inside the shaft than this is left alone (it fades off past it) - a shaft that is badly off his mouth would tear his face otherwise.");
				ch |= Slider("Wrap: read the shaft ahead", &c.wrapLead, 0.0f, 1.5f, "%.2f frames");
				Help("The shaft's position is read this share of a frame ahead from how it moved since the last one, so fast thrusts are not a frame behind.");
			}
			return ch;
		}

		bool MouthBody(Config& c, bool fem)
		{
			bool ch = false;
			if (SharedHere()) {   // z91: the "Every head" block - only what is the same for every head
				Section("After he pulls out");
				ch |= Slider("Mouth stays open for", &c.recoverHold, 0.0f, 3.0f, "%.1f s");
				Help("After the shaft leaves his mouth it stays a little open for a moment before it closes. 0 = closes straight away.");
				ch |= Slider("How open it stays", &c.recoverOpen, 0.0f, 1.0f, "%.2f");
				ch |= Check("Then he swallows", &c.recoverGulp);
				return ch;
			}
			PointToMaw();   // 1.2.16c
			if (!fem) {   // shared by both
				Section("Opening");
				ch |= Check("Mega mouth", &c.megaMouth);
				Help("As wide as the mouth morphs go, whatever the shaft. Off: the mouth opens to the shaft's own thickness where it passes the lips, and closes again round a slimmer part.");
				if (!FindShow("Mega mouth key:")) {
				} else if (DeepFit::CapturingKey()) {
					ImGuiMCP::Text("%s", T("Mega mouth key: press the key now (Esc to cancel)"));
				} else {
					ImGuiMCP::Text("%s %s", T("Mega mouth key:"), DeepFit::KeyText(c.megaKey, c.megaKeyMods));
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("Set key")))
						DeepFit::CaptureKey(true);
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("No key"))) {
						c.megaKey = 0;
						c.megaKeyMods = 0;
						ch = true;
					}
				}
				Help("Switches Mega mouth on and off in game. Press Set key, then the key - hold Shift, Ctrl and / or Alt with it for a combination (e.g. Alt+Shift+G). The key's switch is not saved; the key is.");
				ch |= Check("DeepFit opens the mouth", &c.mouthMorphs);
				Help("DeepFit drives the head's mouth morphs (PPA_JawWide, PPA_LipStretch, PPA_LipWiden) and its own. Off: only the lip bones move, and the morphs are left to PPA or another mod.");
			} else
				Section("Opening");
			ch |= Slider("Room round the shaft", &c.mouthExtra, 0.0f, 6.0f, "%.2f");
			Help("The mouth opens this much more than the shaft is thick.");
			ch |= Slider("Jaw: units per full opening (lower = wider)", &c.jawUnits, 1.0f, 20.0f, "%.1f");
			Help("How far the jaw morph at 100 opens the jaw. Lower = the jaw opens wider for the same shaft.");
			ch |= Check("Open the jaw only to the shaft's underside", &c.jawToUnderside);   // z56: (every head - it was only shown for snouts)
			Help("The jaw drops as far as the underside of the shaft is below the lower lip, not the shaft's whole height - a shaft riding high in the mouth (along the upper teeth) no longer leaves the jaw hanging open far below it.");
			if (c.jawToUnderside && g_headKind == 0)   // 1.2.17i: a head without a snout - this is meant for snouts
				ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.75f, 0.3f, 1.0f }, "%s", T("This head has no snout: with this on the jaw may barely open and the lower lip stay shut under the shaft. Meant for snouts (Argonians, Khajiit, beast heads)."));
			ch |= Slider("Lip rounding: units per full (lower = rounder)", &c.lipUnits, 1.0f, 16.0f, "%.1f");
			ch |= Slider("Corner spread: units per full (lower = wider)", &c.widenUnits, 0.5f, 10.0f, "%.1f");
			ch |= Slider("Face shapes: strongest allowed (MorphMax)", &c.morphMax, 0.0f, 300.0f, "%.0f");
			Help("MFEE caps the morphs too: its Max in MuFacialExpressionExtended.ini (100 as installed). Raise both for more than the morph's full size.");
			if (!fem && !FindHide()) {   // 0.4.1: MFEE's own cap - it reads it only when the game starts (it has no way to change it while playing)
				const float mx = MfeeMax();
				if (mx > 0.0f)
					ImGuiMCP::TextDisabled(T("MFEE's limit (its ini): %.0f"), mx);
				if (mx > 0.0f && mx < 299.5f) {
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("Raise MFEE's limit to 300")))
						SetMfeeMax(300.0f);
				} else if (mx >= 299.5f) {
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("Put MFEE's limit back to 100")))
						SetMfeeMax(100.0f);
				}
				if (g_mfeeChanged)
					ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.75f, 0.3f, 1.0f }, "%s", T("MFEE's limit is changed in its ini - restart the game for it to take effect (MFEE only reads it at start)."));
				else
					Help("MFEE has no way to change its limit while the game runs: the button writes it to MFEE's ini, and it takes effect after a restart. It is MFEE's limit for every morph it drives, not only DeepFit's.");
			}
			ch |= Check("Open to the shaft's real thickness", &c.lipsAlongShaft);
			Help("The mouth opens to the shaft measured straight across it. Off: measured straight up and down his face, so a shaft going in at an angle opens it wider (as before 0.4.1).");
			// (z53: "Follow PPA's aim into his mouth" removed - the shaft is read where PPA draws it; turned onto the middle of his lips
			// as well, it was read too high and his lips stood off it)
			Section("Head alignment");   // 1.2.16
			ch |= Check("Turn his head to meet the shaft", &c.headAim);
			if (!g_findActive || g_lastShown) {
				ImGuiMCP::SameLine();
				if (ImGuiMCP::Button(T("Put his head back")))
					DeepFit::ResetHeadTurn();
			}
			Help("Some animations tip his head off the line PPA aims the shaft along, so it comes down onto his nose or chin at a steep angle instead of going straight in. On: while the shaft is at his lips, his head (and some of his neck) turns so his mouth faces along it - from the point below back to the base of the shaft. A few degrees off is left as the animation has it.");
			if (c.headAim) {
				ch |= Slider("Turn at most", &c.headAimMaxDeg, 5.0f, 90.0f, "%.0f degrees");
				ch |= Slider("Strength", &c.headAimStrength, 0.0f, 1.0f, "%.2f");
				Help("Share of the miss taken out: 1 = all of it (up to the limit above), 0.5 = half way.");
				ch |= Slider("Keep his mouth on the middle of it", &c.headAimCentre, 0.0f, 1.0f, "%.2f");
				Help("Where the animation has the shaft off the middle of his mouth (low towards his chin, high under his nose or to one side), his head also moves his mouth onto it, so it stays centred on the shaft instead of only facing the same way. 1 = all the way (at most 15 degrees of turn), 0 = off.");
				ch |= Slider("Lift his upper lip off it", &c.headAimLipLift, 0.0f, 15.0f, "%.1f degrees");
				Help("While the shaft is in, his chin goes up this much more, so his upper lip rides higher on a thick one instead of clipping through its top on a thrust. 0 = off.");
				SubFold("More: head turning");
				ch |= Slider("Aim point behind his lips", &c.headAimInset, 0.0f, 4.0f, "%.1f units");
				Help("His mouth lines up along the shaft through the middle of his four lip points (upper, lower and both corners - well inside a snout); this moves that point further in. 0 = that middle.");
				ch |= Slider("Only when the shaft is within", &c.headAimNear, 1.0f, 15.0f, "%.1f units of his lips");
				ch |= Slider("Neck share", &c.headAimNeck, 0.0f, 1.0f, "%.2f");
				Help("How much of the turn his neck takes - the rest his head. More looks softer; 0 turns only the head.");
				ch |= Slider("Turn speed", &c.headAimSpeed, 0.5f, 10.0f, "%.1f");
				ch |= Slider("More for a thick one", &c.headAimThickLift, 0.0f, 10.0f, "%.1f degrees a unit");
				Help("His chin goes up this much more for every unit the shaft is over 4 units tall at his lips - a big one sits lower in his mouth, under his upper lip, and his jaw opens round it. 0 = the same lift for every size.");
				EndSubFold();
			}
			Section("Cheeks");
			ch |= Slider("Cheek bulge", &c.cheekGain, 0.0f, 3.0f, "x%.1f");
			Help("A shaft pushed to one side of his mouth bulges that cheek out (the head's cheek bones). 0 = off.");
			ch |= Slider("Cheek, at most", &c.cheekMax, 0.0f, 3.0f, "%.1f units");
			ch |= Slider("Room before the cheek", &c.cheekInner, 0.5f, 3.0f, "%.1f units");
			ch |= Slider("Cheeks fill as the corners spread", &c.cheekSpread, 0.0f, 1.0f, "%.2f");   // 1.2.16c
			Help("Both cheeks puff out as the lip corners stretch wide round a big one (this share of \"Cheek, at most\" with the corners fully spread), filling the hollow behind the corners. 0 = off.");
			Section("Teeth");
			ch |= Check("Teeth part while the mouth is full", &c.teethOpen);
			Help("The game's own teeth-open shape is set while the shaft is in his mouth, so the teeth part round it.");
			ch |= Check("Hide his teeth during a scene", &c.teethHide);
			Help("His teeth (the parts named in TeethParts) are hidden while he is in a scene and shown again after. Beast heads have it on: their jaw drops further than their teeth go with it.");
			ch |= Check("Hide his brows and lashes during a scene", &c.browsHide);   // 1.2.14
			Help("A failsafe: his eyebrows and eyelashes (the face parts with brows, eyebrow or lash in their name) are hidden while he is in a scene and shown again after - for a head whose brows break in scenes.");
			Section("Tongue");
			ch |= Slider("Tongue pushed down by the shaft", &c.tonguePush, 0.0f, 1.5f, "x%.2f");
			Help("DeepFit's own mouths: the tongue is pushed down where the shaft lies on it (the floor and lower gums of the mouth go down and bend with the lower jaw). 0 = the tongue stays as it is.");
			ch |= Slider("Tongue pushed down at most", &c.tongueMax, 0.0f, 4.0f, "%.1f units");
			ch |= Slider("Tongue height", &c.tongueHeight, 0.0f, 3.0f, "%.2f units");   // 1.2.16 (TongueHeight)
			Help("How far the top of his tongue sits above the floor of his mouth - how far a shaft above it pushes it down.");
			// (z89: "Tongue up to the shaft at most" removed - since 0.6.4 the tongue only goes down; it did nothing)
			ch |= Slider("Tongue licks", &c.tongueLick, 0.0f, 2.0f, "%.1f units");
			ch |= Slider("Licks a second", &c.tongueLickRate, 0.2f, 3.0f, "%.1f");
			Help("The tongue licks forward along the shaft, this far and this often, while the shaft is in his mouth. 0 = it lies still.");
			Section("Teeth in scenes");
			{
				static const char* kTeeth[] = { "Off", "While the mouth is full", "The whole scene" };
				if (FindShow("Move the teeth:")) {
					ImGuiMCP::Text("%s", T("Move the teeth:"));
					Track(2, &c.teethMove);
					for (int i = 0; i < 3; ++i) {
						ImGuiMCP::SameLine();
						if (ImGuiMCP::RadioButton(T(kTeeth[i]), c.teethMove == i)) {
							c.teethMove = i;
							ch = true;
						}
					}
				}
				Help("Moves his teeth down and back so they sit clear of the shaft, only in scenes: with his jaw (as far as his lips open - on the game's own mouth the teeth, tongue and the inside of the mouth move together, following his lips so they do not show through), or fully moved the whole scene. Outside scenes they are put back exactly where the game has them.");
				if (c.teethMove > 0) {
					ch |= Slider("Teeth down", &c.teethDown, -1.0f, 2.0f, "%.2f units");
					ch |= Slider("Teeth back", &c.teethBack, -1.0f, 2.0f, "%.2f units");
				}
			}
			return ch;   // (z91: "After he pulls out" - set once for every head, at the top of this page)
		}

		bool FaceBody(Config& c, bool)
		{
			bool ch = false;
			ch |= Check("His face reacts", &c.faceReact);
			Help("His eyes close and his brows lift the deeper it goes; in a gag his eyes clench and his brows knit. Goes over OStim's own expression, never below it.");
			if (c.faceReact) {
				ch |= Slider("Eyes close with depth", &c.faceEyes, 0.0f, 1.0f, "%.2f");
				ch |= Slider("Brows lift with depth", &c.faceBrows, 0.0f, 1.0f, "%.2f");
				ch |= Slider("Clench in a gag", &c.faceGag, 0.0f, 1.0f, "%.2f");
			}
			return ch;
		}

		bool ThroatBody(Config& c, bool)
		{
			bool ch = false;
			if (!SharedHere()) {   // z91: the throat's shape - each head's own (the rest is the "Every head" block)
			ch |= Check("Throat bulge, by the schlong's shape", &c.throatShape);
			Help("DeepFit's own throat morphs: ten thin bands down the front of his throat, from under his chin to just above the neck seam. Where the shaft is, the throat fills out to a straight line from chin to neck, then swells past it by how thick that part of the schlong is, so a flared head, a medial ring or a knot shows as it goes down.");
			if (c.throatShape) {
				if (!FindHide() && ImGuiMCP::Button(T("Throat back to recommended"))) {
					c.throatFrom = 6.1f; c.throatBand = 1.86f; c.throatFill = 1.0f; c.throatRest = 1.0f; c.throatShapeGain = 1.6f;
					c.throatDetail = 1.6f; c.throatShapeMax = 3.0f; c.throatWideExtra = 0.3f; c.throatWideUnits = 3.0f; c.throatMotion = 0.4f;
					ch = true;
				}
				Help("Where and how much: the throat starts 6.1 units past the lips and shows 18.6 units of the shaft, so a flared head, a ring or a knot each lands on its own part of his throat. Very short bands, a low \"Bulge, at most\" or \"Shape stands out\" at 1 make every schlong look the same.");
				Section("Where");
				if (!FindHide()) ImGuiMCP::TextDisabled(T("His throat shows the shaft from %.1f to %.1f units past his lips."), c.throatFrom, c.throatFrom + 10.0f * c.throatBand);
				ch |= Slider("Throat starts at", &c.throatFrom, 0.0f, 12.0f, "%.1f units deep");
				Help("How far past his lips the schlong has to be to reach the top of his throat (under his chin).");
				ch |= Slider("Shaft per band", &c.throatBand, 0.3f, 3.0f, "%.2f units");
				Help("How much of the shaft's length each of the ten bands stands for (smaller = the throat shows a shorter stretch of it, in more detail).");
				ch |= Check("Measure along the shaft", &c.throatAxisFit);
				Help("Measures the shaft along its own line, so one that goes in at an angle or bends reads its real thickness. Off: sliced straight back from his lips.");
				Section("How much");
				ch |= Slider("Bulge per thickness", &c.throatShapeGain, 0.2f, 4.0f, "x%.1f");
				ch |= Slider("Bulge, at most", &c.throatShapeMax, 0.5f, 9.0f, "%.1f units");
				Help("How far a bulge can stand out. The head's throat morphs go 3 units per 100 of MFEE's own limit (its Max in MuFacialExpressionExtended.ini, 100 by default = 3 units) - for more, raise that Max (200 = 6 units, 300 = 9 units).");
				if (c.throatShapeMax > DeepFit::ThroatUnitsLimit() + 0.05f && (!g_findActive || g_lastShown))
					ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.75f, 0.3f, 1.0f }, "%s", std::format("{} {:.0f} - {:.1f} {}", T("MFEE's Max is"), DeepFit::ThroatUnitsLimit() * 100.0f / 3.0f, DeepFit::ThroatUnitsLimit(), T("units is as far as the bulge goes until it is raised")).c_str());
				ch |= Slider("Stays as full as the shaft", &c.throatKeep, 0.0f, 1.5f, "%.2f");
				Help("Every part of his throat the shaft has reached stays at least this share as full as the shaft is thick at his lips - it fills as the shaft goes in and empties as it comes out, instead of following only the thick and thin parts going past (a horse's flared head made it swell as it came out and go flat as it went in).");
				ch |= Slider("Moves with each stroke", &c.throatMotion, 0.0f, 1.5f, "%.2f units");
				Help("His throat swells this much more while the shaft pushes in and eases off as it pulls out.");
				SubFold("More: throat shape");
				ch |= Slider("Fill out to the line", &c.throatFill, 0.0f, 1.0f, "%.2f");
				ch |= Slider("Room in an empty throat", &c.throatRest, 0.0f, 2.0f, "%.1f");
				Help("A schlong thinner than this (half its thickness, in units) passes without a bulge.");
				ch |= Slider("Shape stands out", &c.throatDetail, 1.0f, 3.0f, "x%.1f");
				Help("A flared head, medial ring or knot this many times more pronounced than the shaft itself (1 = exactly as the schlong is shaped).");
				ch |= Slider("Throat bulge: wider", &c.throatWideExtra, 0.0f, 1.0f, "%.2f");
				Help("Every bulge spreads further across his neck as soft shoulders round the shaft's own ridge (0 = as wide as the shaft, 1 = most of the front of his neck).");
				ch |= Slider("Spreads fully sideways at", &c.throatWideUnits, 0.3f, 3.0f, "%.1f units wider");
				Help("A schlong wider than it is tall spreads the bulge out to the sides; this much wider (half width over half height) spreads it all the way.");
				ch |= Slider("Ridged schlong's ridge", &c.shapeRidge, 0.0f, 2.0f, "%.2f units");
				ch |= Slider("Segmented schlong's knobs", &c.shapeKnob, 0.0f, 2.0f, "%.2f units");
				ch |= Slider("Flared head", &c.shapeFlare, 0.0f, 2.0f, "%.2f units");
				Help("A flared (horse) schlong's head swells this much more just behind the tip, even when his mesh does not read as flared.");
				ch |= Slider("A knot all the way in opens the mouth", &c.shapeKnotOpen, 0.0f, 4.0f, "%.1f units");
				Help("The schlong's shape (ridged, segmented, flared, knotted) comes from Anatomica when it is installed (the same shape its belly bulge uses), otherwise DeepFit finds it itself - see Info, \"Schlong shapes\".");
				ch |= Slider("Thinner just under the chin", &c.throatChinEase, 0.0f, 1.0f, "%.2f");
				Help("The bulge starts thin right under his chin and grows to its full size over the first few units down his throat, so his chin and the swelling below it don't fold into a notch as his jaw opens. 0 = full size right under the chin.");
				EndSubFold();
			}
				// z91: set once for every head (the "Every head" block at the top of this page)
				if (!FindHide()) { Section("Extra push, swallows and gags"); if (!FindHide()) ImGuiMCP::TextDisabled("%s", T("Set once for every head - in the \"Every head\" block at the top of this page.")); }
				return ch;
			}
			Section("Extra push");
			ch |= Check("Now and then it goes deeper", &c.extraPush);
			Help("At the deepest point of a stroke, now and then, the bulge goes further down his throat for a moment - as if pushed in harder - then eases back to where the shaft is.");
			if (c.extraPush) {
				if (!FindHide()) {   // z91: one-click how often
					ImGuiMCP::Text("%s", T("How often:"));
					auto pre = [&](const char* n, float chance, float hold) { ImGuiMCP::SameLine(); if (ImGuiMCP::SmallButton(T(n))) { c.extraChance = chance; c.extraHold = hold; ch = true; } };
					pre("Rarely", 0.12f, 1.0f); pre("Sometimes", 0.3f, 1.5f); pre("Often", 0.6f, 2.0f);
				}
				ch |= Slider("How much deeper", &c.extraDepth, 0.5f, 12.0f, "%.1f units");
				ch |= Slider("Chance each stroke", &c.extraChance, 0.0f, 1.0f, "%.2f");
				Help("0.25 = about one stroke in four; 1 = every stroke.");
				SubFold("More: extra push");
				ch |= Slider("Stays there for", &c.extraHold, 0.2f, 3.0f, "%.1f s");
				ch |= Slider("Throat swells meanwhile", &c.extraSwell, 0.0f, 2.0f, "%.2f units");
				Help("While pushed deeper, the throat also swells this much more.");
				EndSubFold();
			}
			Section("Swallow and gag");
			ch |= Check("Gags and swallows by themselves", &c.autoGagGulp);
			Help("DeepFit makes him gag on a fast, deep thrust and swallow when it is held deep. When Anatomica sends its own gags and gulps, those are used instead.");
			if (c.autoGagGulp && !FindHide()) {   // z91: one-click how often
				ImGuiMCP::Text("%s", T("How often:"));
				auto pre = [&](const char* n, float speed, float cool, float hold) { ImGuiMCP::SameLine(); if (ImGuiMCP::SmallButton(T(n))) { c.autoGagSpeed = speed; c.autoGagCooldown = cool; c.autoGulpHold = hold; ch = true; } };
				pre("Rarely###gagr", 40.0f, 6.0f, 3.0f); pre("Normal###gagn", 25.0f, 3.0f, 1.5f); pre("Often###gago", 14.0f, 1.5f, 0.8f);
				Help("Rarely: only a hard, fast thrust makes him gag, and only every few seconds. Often: he gags and swallows readily.");
			}
			ch |= Slider("Swallow size", &c.gulpSize, 0.0f, 3.0f, "%.1f units");
			Help("Each gulp runs down his throat as a ripple. 0 = off.");
			ch |= Slider("Gag: jaw drops", &c.gagJaw, 0.0f, 80.0f, "%.0f");
			Help("When he gags, his jaw drops a little further and his throat tightens for a moment.");
			SubFold("More: gag and swallow timing");
			ch |= Slider("Swallow time", &c.gulpTime, 0.3f, 2.0f, "%.1f s");
			ch |= Slider("Gag: throat tightens", &c.gagSqueeze, 0.0f, 1.0f, "%.2f");
			ch |= Slider("Gag: how long", &c.gagTime, 0.2f, 3.0f, "%.1f s");
			if (c.autoGagGulp) {
				ch |= Slider("Deep is past the throat's top by", &c.autoDeep, 0.0f, 10.0f, "%.1f units");
				ch |= Slider("Gag at a thrust of", &c.autoGagSpeed, 5.0f, 80.0f, "%.0f units/s");
				ch |= Slider("Time between gags", &c.autoGagCooldown, 0.5f, 10.0f, "%.1f s");
				ch |= Slider("Swallow when held deep for", &c.autoGulpHold, 0.5f, 5.0f, "%.1f s");
			}
			EndSubFold();
			return ch;
		}

		bool SoundsBody(Config& c, bool fem)
		{
			bool ch = false;
			ch |= Slider("Swallow", &c.soundGulp, 0.0f, 1.5f, "%.2f volume");
			if (!fem && (!g_findActive || g_lastShown)) {
				ImGuiMCP::SameLine();
				ImGuiMCP::TextDisabled(T("(%d files)"), DeepFit::SoundCount("gulp"));
			}
			ch |= Slider("Gag", &c.soundGag, 0.0f, 1.5f, "%.2f volume");
			if (!fem && (!g_findActive || g_lastShown)) {
				ImGuiMCP::SameLine();
				ImGuiMCP::TextDisabled(T("(%d files)"), DeepFit::SoundCount("gag"));
			}
			ch |= Slider("Breath after he pulls out", &c.soundGasp, 0.0f, 1.5f, "%.2f volume");
			if (!fem && (!g_findActive || g_lastShown)) {
				ImGuiMCP::SameLine();
				ImGuiMCP::TextDisabled(T("(%d files)"), DeepFit::SoundCount("gasp"));
			}
			if (!fem && !FindHide()) {   // 0.6.9l
				ImGuiMCP::TextDisabled(T("Knot (tied / it pops free): %d files"), DeepFit::SoundCount("knot"));
			}
			ch |= Check("Only DeepFit's own swallows", &c.soundOwnOnly);
			Help("Anatomica plays its own gulp sounds when it makes him swallow. On: DeepFit only sounds the swallows it makes itself (held deep, after he pulls out, after a finish). Off: every one, Anatomica's too. Gags always sound from DeepFit - Anatomica 2.7e and later stays quiet when DeepFit is installed, so there are never two.");
			if (!fem && !FindHide()) {
				ImGuiMCP::TextWrapped("%s", T("Sound files: WAV or XWM in Data\\Sound\\Fx\\DeepFit\\gulp, \\gag, \\gasp, \\cough and \\knot - any number, one picked at random each time (the optional DeepFit sound pack fills gag and knot). With none of its own for swallows or gags, Anatomica's are used. 0 volume = off."));
				if (ImGuiMCP::Button(T("Look for sound files again")))
					DeepFit::RescanSounds();
			}
			return ch;
		}

		// 1.2.15: the Calibrate page - a head's (or a whole head group's) mouth settings measured from its own shapes
		void __stdcall DrawCalibrate()
		{
			if (AdvancedHidden()) return;   // z79
			auto&              heads = Heads::All();
			static bool        feel = false;
			static std::string report;
			static int         pending = 0;   // the button waiting for "Yes": 1 calibrate head, 2 save as group default, 3 calibrate group
			// a button that asks "are you sure" first (true once confirmed)
			auto confirmed = [&](int id, const char* label, const char* question) {
				if (pending != id) {
					if (ImGuiMCP::Button(T(label)))
						pending = id;
					return false;
				}
				ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.6f, 0.3f, 1.0f }, "%s", T(question));
				ImGuiMCP::SameLine();
				const bool yes = ImGuiMCP::SmallButton((std::string(T("Yes")) + "###yes" + std::to_string(id)).c_str());
				ImGuiMCP::SameLine();
				if (yes || ImGuiMCP::SmallButton((std::string(T("No")) + "###no" + std::to_string(id)).c_str()))
					pending = 0;
				return yes;
			};
			// 1.2.16b: the page is the steps - each with its own buttons, the long explanations in the (?) tips
			const ImGuiMCP::ImVec4 stepCol{ 0.55f, 0.8f, 1.0f, 1.0f };
			auto step = [&](const char* title) {
				ImGuiMCP::Spacing();
				ImGuiMCP::TextColored(stepCol, "%s", T(title));
			};
			const int  tp = DeepFit::CalibrationTargetProfile();
			const bool running = DeepFit::SceneCalibrationRunning();
			static bool asDefault = false, allHeads = false, throat = true;

			// z99l: what this page is for - run on a head that was already right, it replaced the tuned settings with measured ones
			ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.75f, 0.3f, 1.0f }, "%s", T("Only use this if his mouth is out of proportion for his head (it opens far too wide or far too small)."));
			ImGuiMCP::TextWrapped("%s", T("Every head DeepFit knows already comes with tuned settings - calibrating replaces them with measured ones, which can be worse. For a mouth that is only a little off, use the Quick Tuning page instead. Undo below puts the settings back."));
			ImGuiMCP::Separator();
			ImGuiMCP::TextWrapped("%s", DeepFit::CalibrationTargetText().c_str());
			Help("Calibration works on one character: the one picked in the console (open it, click him, close it), else you. His head is the one he really has on - vanilla, High Poly Head, COR, UBE... - and the settings go to that head's profile.");
			if (tp < 0)
				ImGuiMCP::TextDisabled("%s", T("His head has no DeepFit head profile - nothing to calibrate."));

			// the whole thing in one press
			ImGuiMCP::SeparatorText(T("Full run"));
			if (tp >= 0 && !running) {
				if (confirmed(6, "Full run (steps 2 and 4 together)", "Calibrate his head now, then watch the rest of this scene and fit his lips and throat? (Undo puts them back)")) {
					DeepFit::RequestHeadCalibration(false, false, false);
					DeepFit::StartSceneCalibration(true);
				}
				Help("Step 2 (his head's shapes) right away, then step 4 with his throat for the rest of the scene. Press it during a steady blowjob animation, then do steps 5 and 6.");
			} else if (running)
				ImGuiMCP::TextDisabled("%s", T("Watching the scene - see step 4."));

			ImGuiMCP::SeparatorText(T("Step by step"));
			step("1. Pick who");
			ImGuiMCP::TextWrapped("%s", T("Open the console, click him, close it. No one picked: you."));

			step("2. Calibrate his head");
			Help("Finds his lips on his real face and measures how far his head's jaw-open, widen and stretch shapes move them. Sets Jaw / Lips / Corners units (and corner strength on a rigged head). It reads his head's shapes, not the shaft, so it finishes at once - any time his face is loaded (any scene, or you on the Testing page). It does not set taste: how tight the lips sit or how hard the corners close - step 4 and your eye do that.");
			if (tp >= 0) {
				if (confirmed(1, "Calibrate his head", allHeads ? "Calibrate his head and apply it to EVERY head of its group? (Undo puts them back)"
				                                                : "Calibrate his head? Its mouth settings are replaced (Undo puts them back)."))
					DeepFit::RequestHeadCalibration(feel, asDefault, allHeads);
				ImGuiMCP::SameLine();
				ImGuiMCP::Checkbox(T("Feel settings too"), &feel);
				Help("The reach and closing settings too (how far the lips and corners may move, close in, stretch past the shaft...). An Argonian or a Khajiit takes them from DeepFit's own Argonian / Khajiit head as shipped; anyone else from High Poly Head's human man as you have it, scaled to how wide his mouth is. More likely to need tuning by eye after.");
				ImGuiMCP::Checkbox(T("Make it his group's default"), &asDefault);
				Help("His head's settings also become its group's default (Heads\\Groups). A group is one head DeepFit ships and the copies made from it - e.g. Argonian (High Poly Head) with the Children of the Hist Argonian. Heads ticked to follow the group take it.");
				if (asDefault) {
					ImGuiMCP::SameLine();
					ImGuiMCP::Checkbox(T("Apply to every head of the group"), &allHeads);
					Help("Every head of his group takes the new default - heads you have fine-tuned included (Undo puts them back).");
				} else
					allHeads = false;
				if (const std::string st = DeepFit::HeadCalibrationStatus(); !st.empty())
					ImGuiMCP::TextWrapped("%s", st.c_str());
			}

			step("3. Start the scene");
			ImGuiMCP::TextWrapped("%s", T("An oral scene (OStim or SexLab) with him taking the shaft. Go to a steady blowjob animation - one that keeps the shaft in his mouth."));
			Help("After updating DeepFit, start a new scene (or load a save) first: his lip points are found when his face is first fitted, and a scene already running keeps the old ones.");

			step("4. Watch it - 20 seconds or more");
			Help("Every tenth of a second the shaft is in his mouth, DeepFit reads how far his upper lip, lower lip and corners sit from the shaft. At the end it takes the middle reading of each - a bad moment does not count - and nudges his head's settings toward lips that sit on the shaft. The longer and steadier, the further it may move a setting in one go (it needs at least 3 seconds). A lip found far off the shaft is left alone.");
			if (tp >= 0) {
				if (!running) {
					if (confirmed(5, "Watch this scene", "Watch his mouth for the rest of this scene, then adjust his head's settings? (Undo puts them back)"))
						DeepFit::StartSceneCalibration(throat);
					ImGuiMCP::SameLine();
					ImGuiMCP::Checkbox(T("His throat too"), &throat);
					Help("On deep strokes it also checks whether the shaft pokes out through his neck, and sets where the throat starts swelling and how much. Needs at least 3 seconds of deep strokes.");
				} else {
					if (ImGuiMCP::Button(T("Finish now")))
						DeepFit::FinishSceneCalibration();
					Help("Use what has been seen so far and set his head now. Or let the scene end (climax or stop it).");
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("Stop")))
						DeepFit::CancelSceneCalibration();
					Help("Stop watching and change nothing.");
				}
				if (const std::string st = DeepFit::SceneCalibrationStatus(); !st.empty())
					ImGuiMCP::TextWrapped("%s", st.c_str());
			}

			step("5. Check him in the next scene");
			ImGuiMCP::TextWrapped("%s", T("Better but not there: steps 3 and 4 again. Worse: undo. Happy: lock it."));
			if (Heads::CanUndoCalibration()) {
				if (confirmed(4, "Undo the last calibration", "Put back what the last calibration changed?"))
					Heads::UndoCalibration(report);
				ImGuiMCP::SameLine();
			}
			if (tp >= 0 && tp < static_cast<int>(heads.size())) {
				bool lockIt = heads[tp].locked;
				if (ImGuiMCP::Checkbox(T("Lock this head's settings"), &lockIt))
					Heads::SetLocked(static_cast<std::size_t>(tp), lockIt);
				Help("Locked: calibrating, group defaults and learning never change this head. You can still change its sliders yourself.");
			}

			step("6. Fine-tune by eye (optional)");
			Help("Calibration gets a head close enough - nothing beats your own eye for the last touches. Lock the head, fine-tune it with the sliders on the Lips and Mouth pages, then save it as its group's default to give every head of that group the same start. Fine-tune single heads after that (a follower's, or anyone who looks a little different).");
			ImGuiMCP::TextWrapped("%s", T("Lips and Mouth pages, then share it with his group:"));
			if (tp >= 0 && tp < static_cast<int>(heads.size())) {
				if (confirmed(2, "Save as his group's default", "Make these the group's default? The heads following it take them (Undo puts them back)."))
					Heads::SaveAsGroupDefault(static_cast<std::size_t>(tp), report);
				ImGuiMCP::SameLine();
				bool follow = heads[tp].followGroup;
				if (ImGuiMCP::Checkbox(T("His head follows its group"), &follow))
					Heads::SetFollowGroup(static_cast<std::size_t>(tp), follow);
				Help("On: his head takes its group's default whenever that is calibrated or saved, with its own measured mouth settings over them. Off: it keeps its own settings (a head you have fine-tuned).");
			}

			// 1.2.16z: fine-tuning in parts (after a full run), in the order they depend on each other. The part being watched
			// shows its own Finish now / Stop; each part's line says where it stands
			ImGuiMCP::SeparatorText(T("Fine-tune in parts (after the full run)"));
			Help("Each part watches a scene and changes only its own settings. The order matters: where the lips sit depends on how far the jaw opened, and the lips' shaping is only judged once they move right. Each part checks its own last change: if the next scene shows it made the lips worse, it puts it back by itself. Undo (step 5) puts back everything the last run changed.");
			if (tp >= 0) {
				const int runningPart = DeepFit::SceneCalibrationStages();   // (0: none; 31: a full run)
				if (const std::string ord = DeepFit::CalibrationOrderText(); !ord.empty())
					ImGuiMCP::TextColored(stepCol, "%s", ord.c_str());
				if (!running) {
					if (confirmed(7, "Calibrate all, in order", "Go through the five parts one after another - a scene for each, a part again until it settles? (Undo puts back each run)"))
						DeepFit::StartSceneCalibration(true, Heads::kStAll, true);
					Help("Jaw, then the lips' shaping, lip movement, corners and throat - each watched over a scene and run again (up to 4 scenes) until it settles, then the next. Start it, then play oral scenes with him; the part being watched shows Finish now / Stop.");
				}
				struct PartRow { int st; const char* why; };
				static const PartRow parts[] = {
					{ Heads::kStJaw, "How far his jaw opens for a shaft and drops with his lower lip, and how far the lower lip is pushed back up. Everything else sits on this." },
					{ Heads::kStShaping, "The lips' own shaping - \"Upper lip: skin below its bones\" and \"pushed down onto the shaft\" - first, so lip movement is set round the lips as they will look." },
					{ Heads::kStLips, "How his upper and lower lips move onto the shaft: pulled down, closing in, how far they may go, and how fast they follow it." },
					{ Heads::kStCorners, "How hard the corners close onto the shaft's sides, how far, and \"Corners drawn in round the shaft\" (an O, not a pointed oval)." },
					{ Heads::kStThroat, "Where his throat starts swelling and how much (needs deep strokes in the scene)." },
				};
				// (where each part stands: not run / set by the full run (yellow) / just ran (green) / step skipped (yellow) /
				// requires running again (red - a part before it was run again since))
				static const char*            kDisp[] = { "not run yet", "set by the full run", "just ran", "step skipped", "requires running again" };
				static const ImGuiMCP::ImVec4 kDispCol[] = { { 0.6f, 0.6f, 0.6f, 1.0f }, { 1.0f, 0.85f, 0.3f, 1.0f }, { 0.45f, 0.9f, 0.45f, 1.0f }, { 1.0f, 0.85f, 0.3f, 1.0f }, { 1.0f, 0.4f, 0.35f, 1.0f } };
				int pi = 0;
				for (const auto& pr : parts) {
					ImGuiMCP::PushID(9100 + pi);
					const auto ss = Heads::CalStageStatus(static_cast<std::size_t>(tp), pr.st);
					const int  d = std::clamp(ss.disp, 0, 4);
					const bool thisOne = running && runningPart == pr.st;
					ImGuiMCP::TextColored(thisOne ? stepCol : kDispCol[d], "%d. %s", ++pi, T(Heads::CalStageName(pr.st)));
					Help(pr.why);
					ImGuiMCP::SameLine();
					if (thisOne) {   // the part being watched: its own Finish now / Stop
						if (ImGuiMCP::SmallButton(T("Finish now")))
							DeepFit::FinishSceneCalibration();
						ImGuiMCP::SameLine();
						if (ImGuiMCP::SmallButton(T("Stop")))
							DeepFit::CancelSceneCalibration();
						ImGuiMCP::SameLine();
						ImGuiMCP::TextColored(stepCol, "%s", T("watching..."));
					} else {
						if (!running && ImGuiMCP::SmallButton(T("Run")))
							DeepFit::StartSceneCalibration(pr.st == Heads::kStThroat, pr.st, false);
						if (!running)
							ImGuiMCP::SameLine();
						ImGuiMCP::TextColored(kDispCol[d], "%s", T(kDisp[d]));
					}
					if (!ss.last.empty() && !thisOne)
						ImGuiMCP::TextDisabled("     %s", ss.last.c_str());
					ImGuiMCP::PopID();
				}
				if (running && runningPart == Heads::kStAll)
					ImGuiMCP::TextDisabled("%s", T("(a full run is watching this scene - see step 4)"));
				if (!running && ImGuiMCP::SmallButton(T("Start the parts over")))
					Heads::ResetCalStages(static_cast<std::size_t>(tp));
				Help("Forget where each part stands for this head (this session) - its settings are not changed.");
				if (const std::string st = DeepFit::SceneCalibrationStatus(); !st.empty() && running && runningPart != Heads::kStAll)
					ImGuiMCP::TextWrapped("%s", st.c_str());
			}

			if (ImGuiMCP::CollapsingHeader(T("Good to know###calnotes"))) {
				static const char* const notes[] = {
					"- Bad readings are learned too: if a head came out wrong, undo or reset it, then clear its rows on the Schlong shaping page (\"Clear this row\" or \"Forget every row of this group\") - or they keep pulling it back.",
					"- \"His face could not be read at rest\" means nothing was changed - DeepFit could not be sure where his lips are. Tell the author (with DeepFit.log, debug log on).",
					"- One character and one head at a time. It changes his head's profile, not one character's own.",
				};
				for (const char* st : notes)
					ImGuiMCP::TextWrapped("%s", T(st));
			}

			// 1.2.16: learning by itself - now on the Schlong shaping page
			ImGuiMCP::TextDisabled("%s", T("Per kind of schlong (thin / thick, knotted, flared...): the Schlong shaping page - it can learn by itself from your scenes."));

			// 1.2.16: sharing a tuned head
			if (tp >= 0 && tp < static_cast<int>(heads.size()) && ImGuiMCP::CollapsingHeader(T("Share his head's settings###calshare"))) {
				ImGuiMCP::TextWrapped("%s", T("Export writes his head's settings to Data\\SKSE\\Plugins\\DeepFit\\Shared\\<head>.ini - a small file you can give to others. Import takes such a file (dropped in that folder) for the same head."));
				if (ImGuiMCP::Button(T("Export his head's settings"))) {
					std::string where;
					report = Heads::ExportHead(static_cast<std::size_t>(tp), where) ? std::string(T("Exported to ")) + where : std::string(T("Could not write the file."));
				}
				const auto files = Heads::SharedFor(static_cast<std::size_t>(tp));
				for (std::size_t n = 0; n < files.size(); ++n)
					if (confirmed(100 + static_cast<int>(n), (std::string(T("Import ")) + files[n]).c_str(), "Replace his head's settings with this file's? (Undo puts them back)"))
						Heads::ImportHead(static_cast<std::size_t>(tp), files[n], report);
			}

			if (!report.empty()) {
				ImGuiMCP::Separator();
				ImGuiMCP::TextWrapped("%s", report.c_str());
			}
		}

		// 1.2.16: Schlong shaping - per head group (or a head with its own) and kind of shaft, on top of the head's settings
		void __stdcall DrawShaping()
		{
			if (AdvancedHidden()) return;   // z79
			auto&       heads = Heads::All();
			auto&       g = Config::get();
			static int  pending = 0;
			auto        confirmed = [&](int id, const char* label, const char* question) {
                if (pending != id) {
                    if (ImGuiMCP::Button(T(label)))
                        pending = id;
                    return false;
                }
                ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.6f, 0.3f, 1.0f }, "%s", T(question));
                ImGuiMCP::SameLine();
                const bool yes = ImGuiMCP::SmallButton((std::string(T("Yes")) + "###sy" + std::to_string(id)).c_str());
                ImGuiMCP::SameLine();
                if (yes || ImGuiMCP::SmallButton((std::string(T("No")) + "###sn" + std::to_string(id)).c_str()))
                    pending = 0;
                return yes;
			};
			ImGuiMCP::TextWrapped("%s", T("A thin shaft, a thick one, a knot or a flared head each sit differently in the same mouth. Each row below is a small correction for one kind of schlong, on top of the head's own settings (Lips / Mouth pages), for a head group - the same groups as the head settings (Argonian (High Poly Head), Human (vanilla)...). A head can have its own rows instead. DeepFit tells the kind apart by itself: how thick the shaft is at his lips, and its shape."));

			ImGuiMCP::SeparatorText(T("Learning"));
			{
				static const char* modes[] = { "Off", "You only", "Everyone", "Chosen characters" };
				int m = std::clamp(g.learnShaping, 0, 3);
				if (ImGuiMCP::BeginCombo(T("Learn from scenes of###lmode"), T(modes[m]))) {
					for (int k = 0; k < 4; ++k)
						if (ImGuiMCP::Selectable(T(modes[k]), k == m)) {
							g.learnShaping = k;
							g.save();
						}
					ImGuiMCP::EndCombo();
				}
				Help("While the shaft is in his mouth DeepFit reads where his lips sit on it; when the scene ends it moves that kind of schlong's row half way towards lips that sit on the shaft (at most 0.4 units a scene, 1.5 in all). Rows set by hand and locked are left alone, and so are locked heads.");
				if (g.learnShaping == 3) {
					ImGuiMCP::TextWrapped("%s %s", T("Chosen:"), g.learnFor.empty() ? T("(nobody yet)") : g.learnFor.c_str());
					std::string   name;
					const auto    id = DeepFit::ConsolePick(name);
					char          hex[16];
					std::snprintf(hex, sizeof(hex), "%08X", id);
					if (id) {
						const bool in = g.learnFor.find(hex) != std::string::npos;
						if (ImGuiMCP::Button((std::string(in ? T("Remove ") : T("Add ")) + name + " (" + hex + ")###lpick").c_str())) {
							if (in) {
								std::string out, tok;
								std::istringstream ss(g.learnFor);
								while (std::getline(ss, tok, ','))
									if (tok.find(hex) == std::string::npos && tok.find_first_not_of(' ') != std::string::npos)
										out += (out.empty() ? "" : ", ") + tok.substr(tok.find_first_not_of(' '));
								g.learnFor = out;
							} else
								g.learnFor += (g.learnFor.empty() ? "" : ", ") + std::string(hex);
							g.save();
						}
					} else
						ImGuiMCP::TextDisabled("%s", T("Pick a character in the console (open it, click him, close it) to add or remove him."));
				}
			}

			ImGuiMCP::SeparatorText(T("Rows"));
			// which rows: his head's (the console's pick, else you), or any group / head with its own
			static std::string key;
			const int          tp = DeepFit::CalibrationTargetProfile();
			if (key.empty() && tp >= 0)
				key = Heads::ShapingKey(static_cast<std::size_t>(tp));
			std::vector<std::string> keys = Heads::GroupKeys();
			for (std::size_t i = 0; i < heads.size(); ++i)
				if (heads[i].ownShaping && !heads[i].hidden)
					keys.push_back(Heads::ShapingKey(i));
			if (ImGuiMCP::BeginCombo(T("Head group###skey"), key.empty() ? T("(pick)") : key.c_str())) {
				for (auto& k : keys)
					if (ImGuiMCP::Selectable(k.c_str(), k == key))
						key = k;
				ImGuiMCP::EndCombo();
			}
			if (tp >= 0 && tp < static_cast<int>(heads.size())) {
				ImGuiMCP::TextDisabled("%s %s - %s", T("His head:"), heads[tp].name.c_str(), Heads::ShapingKey(static_cast<std::size_t>(tp)).c_str());
				ImGuiMCP::SameLine();
				if (ImGuiMCP::SmallButton(T("Show his rows")))
					key = Heads::ShapingKey(static_cast<std::size_t>(tp));
				bool own = heads[tp].ownShaping;
				if (ImGuiMCP::Checkbox(T("His head has its own shaping"), &own)) {
					Heads::SetOwnShaping(static_cast<std::size_t>(tp), own);
					key = Heads::ShapingKey(static_cast<std::size_t>(tp));
				}
				Help("Off: his head uses its group's rows (every head of the group learns into them and uses them). On: his head keeps rows of its own - for a head you tune apart, like a character's own head.");
			}
			ImGuiMCP::TextWrapped("%s", DeepFit::ShapingNowText().c_str());
			Help("What DeepFit reads in his mouth right now: how thick the shaft is at his lips and which row that is. Between two sizes both rows are used, blended by how close it is to each - so one just over the line does not jump to the next row.");
			if (key.empty())
				return;
			static std::string shareReport;
			if (ImGuiMCP::Button(T("Export this group's rows"))) {
				std::string where;
				shareReport = Heads::ExportShaping(key, where) ? std::string(T("Exported to ")) + where : std::string(T("Could not write the file."));
			}
			Help("Writes this group's rows to Data\\SKSE\\Plugins\\DeepFit\\Shared\\Shaping - <group>.ini - a small file you can give to others.");
			{
				const auto files = Heads::SharedShaping();
				for (std::size_t n = 0; n < files.size(); ++n)
					if (confirmed(100 + static_cast<int>(n), (std::string(T("Import ")) + files[n]).c_str(), "Replace this group's rows with the file's?")) {
						Heads::ImportShaping(key, files[n], shareReport);
					}
			}
			if (!shareReport.empty())
				ImGuiMCP::TextDisabled("%s", shareReport.c_str());
			for (int c = 0; c < 12; ++c) {
				const std::string cls = Heads::kShaftClasses[c];
				Heads::Learned    l = Heads::ShapingRow(key, cls);
				std::string       head = cls + (l.scenes > 0 ? std::format("  ({} {})", l.scenes, T("scenes")) : std::string()) + (l.locked ? std::string(T("  - locked")) : std::string()) + "###row" + cls;
				if (!ImGuiMCP::CollapsingHeader(head.c_str()))
					continue;
				ImGuiMCP::PushID(c + 5000);
				bool ch = false;
				ch |= Slider("Upper lip further down onto it", &l.up, -1.5f, 1.5f, "%+.2f units");
				ch |= Slider("Lower lip further up onto it (- the jaw drops more)", &l.lo, -1.5f, 1.5f, "%+.2f units");
				ch |= Slider("Corners further in (- spread more)", &l.corner, -1.5f, 1.5f, "%+.2f");
				ch |= Slider("Lips stand off it more (- hug it)", &l.stretch, -0.5f, 0.5f, "%+.2f units");
				ch |= Slider("Throat swells more", &l.throat, -0.5f, 1.0f, "%+.2f");
				ImGuiMCP::TextDisabled("%s", T("As a thicker part (a knot, a flared head, a ridge) passes his lips - set by hand, not learned:"));
				ch |= Slider("Lips bulge round it", &l.bulge, 0.0f, 1.5f, "%.2f");
				Help("His lips pushed out round it as it passes (DF_LipBulge - a shape DeepFit makes for his face the first time he is in a scene), and held round a knot while he is tied. [Shape: works on any head, rigged-only heads (COR...) too.]");
				ch |= Slider("Lips roll with it", &l.roll, 0.0f, 1.5f, "%.2f");
				Help("Dragged out: the lips' edges turn out with it; pushed in: they tuck in (DF_LipRollOut / In). A knot or flared head pulled out of his lips pops (the knot sound, and OStrands hangs strings of spit from his lips). [Shape: works on any head, rigged-only heads (COR...) too.]");
				ch |= Slider("Lips flutter on ridges", &l.ripple, 0.0f, 1.5f, "%.2f");
				Help("Each ridge crossing his lips makes them flutter (a shape), and the lips catch on it and slip (bones). [Shape: works on any head, rigged-only heads (COR...) too.] [Bones: moves the head's mouth bones - High Poly Head and the game's heads; on a rigged-only head (COR, rigged copies) only as far as its rig has those bones.]");
				ImGuiMCP::TextDisabled("%s", T("With it: a big part shoved in makes him gag, a knot or flared head going on into his throat makes him swallow round it (shapes - any head); tied round a knot his cheeks fill (cheek bones - not on a rigged-only head without them)."));
				ImGuiMCP::TextDisabled("%s", T("On deep strokes, on top of the above (by how deep he is):"));
				ch |= Slider("Deep: upper lip further down", &l.upD, -1.5f, 1.5f, "%+.2f units");
				ch |= Slider("Deep: lower lip further up", &l.loD, -1.5f, 1.5f, "%+.2f units");
				ch |= Slider("Deep: corners further in", &l.cornerD, -1.5f, 1.5f, "%+.2f");
				ch |= ImGuiMCP::Checkbox(T("Locked (learning leaves this row alone)"), &l.locked);
				if (ImGuiMCP::SmallButton(T("Clear this row"))) {
					l = Heads::KindDefaults(cls);
					ch = true;
				}
				if (ch)
					Heads::SetShapingRow(key, cls, l);
				ImGuiMCP::PopID();
			}
			if (confirmed(1, "Forget every row of this group", "Clear every row of this group (learned and set by hand)?"))
				Heads::ForgetShaping(key);
		}

		// z69: the Search page - every head-profile page's settings in one, only those that match
		bool SearchBody(Config& c, bool fem)
		{
			static const std::pair<const char*, bool (*)(Config&, bool)> kPages[] = {
				{ "Lips", LipsBody }, { "Mouth", MouthBody }, { "Face", FaceBody }, { "Throat", ThroatBody }, { "Sounds", SoundsBody }
			};
			bool ch = false;
			g_findActive = true;
			const int before = g_findHits;
			for (auto& [name, body] : kPages) {
				g_findPage = name;
				g_findSection.clear();
				g_findHeadShown = false;
				ImGuiMCP::PushID(name);   // (the same name on two pages - "Swallow" - kept apart)
				ch |= body(c, fem);
				ImGuiMCP::PopID();
				FinishSection();
			}
			g_findActive = false;
			g_lastShown = true;
			if (g_findHits == before)
				ImGuiMCP::TextDisabled("%s", T("Nothing here matches - a setting only shows while the switch it belongs to is on."));
			return ch;
		}
		// z79: the Simple page - one set of sliders for every head (each a share of what every head is tuned to)
		bool AdvancedHidden()
		{
			if (DeepFit::Simple().advanced)
				return false;
			ImGuiMCP::TextWrapped("%s", T("This page is part of the Advanced settings: every head's own fine-tuning. Most players never need it - the Quick Tuning page adjusts every head at once, or one head type."));
			if (ImGuiMCP::Button(T("Show the Advanced settings"))) {
				DeepFit::Simple().advanced = true;
				DeepFit::SaveSimple();
			}
			return true;
		}
		// z80: all heads, or one head's own set (heads by their folder: High Poly Head, the game's own, COR...) - the two multiply
		std::string g_simpleHead;   // the head profile file being adjusted (empty = all heads)
		void __stdcall DrawSimple()
		{
			auto&       sk = DeepFit::Simple();
			auto&       heads = Heads::All();
			bool        ch = false;
			ImGuiMCP::TextWrapped("%s", T("Every head (High Poly Head, the game's own heads, COR, Argonian, Khajiit...) comes tuned. Each slider moves a group of that head's settings together - 100% is the head as tuned, lower takes the group down towards off (0%), higher pushes it further (even settings the head leaves at 0). The Advanced settings are what these start from. Adjust all heads at once, or pick one head type to adjust only it."));
			ImGuiMCP::Spacing();
			// which head is picked
			int picked = -1;
			for (std::size_t i = 0; i < heads.size(); ++i)
				if (!g_simpleHead.empty() && DeepFit::SimpleKey(heads[i].file) == g_simpleHead) { picked = static_cast<int>(i); break; }
			if (picked < 0) g_simpleHead.clear();
			auto label = [&](std::size_t i) {
				std::string n = heads[i].name;
				std::string low = n;
				for (auto& ch2 : low) ch2 = static_cast<char>(std::tolower(static_cast<unsigned char>(ch2)));
				if (low.find("female") == std::string::npos && low.find("male") == std::string::npos && low.find("women") == std::string::npos)   // z83: which sex (some share a name)
					n += heads[i].sex == 1 ? T(" - female") : heads[i].sex == 0 ? T(" - male") : "";
				if (sk.heads.contains(DeepFit::SimpleKey(heads[i].file))) n += "  *";
				return n;
			};
			ImGuiMCP::SetNextItemWidth(360.0f);
			const std::string cur = picked < 0 ? std::string(T("All heads")) : label(static_cast<std::size_t>(picked));
			static char findBuf[64] = "";
			if (ImGuiMCP::BeginCombo(T("Adjust###simplehead"), cur.c_str())) {
				// z87: a name search over the heads (COR, Argonian, a mod's name...)
				ImGuiMCP::SetNextItemWidth(300.0f);
				ImGuiMCP::InputTextWithHint("##simplefind", T("Search heads (e.g. COR, Khajiit, female)..."), findBuf, sizeof(findBuf));
				const std::string want = FindLower(findBuf);
				auto matches = [&](std::size_t i) {
					if (want.empty()) return true;
					const std::string hay = FindLower((label(i) + " " + heads[i].group + " " + heads[i].type + " " + heads[i].source + " " + heads[i].file).c_str());
					return hay.find(want) != std::string::npos;
				};
				if (want.empty() && ImGuiMCP::Selectable(T("All heads"), picked < 0))
					g_simpleHead.clear();
				int gi = 0;
				for (const auto& group : Heads::Groups()) {
					std::vector<std::size_t> in;
					for (std::size_t i = 0; i < heads.size(); ++i)
						if (!heads[i].hidden && heads[i].group == group && matches(i))
							in.push_back(i);
					if (in.empty())
						continue;
					ImGuiMCP::SeparatorText(T(group.c_str()));
					for (auto i : in) {
						const std::string l = "   " + label(i) + "###sh" + std::to_string(gi) + "_" + std::to_string(i);
						if (ImGuiMCP::Selectable(l.c_str(), static_cast<int>(i) == picked))
							g_simpleHead = DeepFit::SimpleKey(heads[i].file);
					}
					++gi;
				}
				ImGuiMCP::EndCombo();
			}
			// z87: straight to the head of the character picked in the console - z95: else (or you picked) your own head
			{
				const auto sel = DeepFit::GetSelectedNpc();
				const int  n = static_cast<int>(heads.size());
				const bool npcHead = sel.profile >= 0 && sel.profile < n;
				const bool myHead = sel.myProfile >= 0 && sel.myProfile < n;
				if (npcHead) {
					ImGuiMCP::SameLine();
					const std::string b = std::string(T("Selected character's head")) + " (" + sel.name + ")###selhead";
					if (ImGuiMCP::SmallButton(b.c_str()))
						g_simpleHead = DeepFit::SimpleKey(heads[sel.profile].file);
					Help("Picks the head the character you clicked in the console (~) is fitted with, so you adjust exactly that one.");
				}
				if (myHead && !(npcHead && sel.myProfile == sel.profile)) {
					ImGuiMCP::SameLine();
					if (ImGuiMCP::SmallButton(T("Your head###myhead")))
						g_simpleHead = DeepFit::SimpleKey(heads[sel.myProfile].file);
					Help("Picks the head your own character is fitted with.");
				}
				if (!npcHead) {
					if (sel.any && sel.why.find("That is you") == std::string::npos && sel.why.find("not a character") == std::string::npos)
						ImGuiMCP::TextDisabled("%s", (sel.name + ": " + T("no head profile found for this character (it uses the fallback)")).c_str());
					else if (!sel.any)
						ImGuiMCP::TextDisabled("%s", T("(click a character in the console (~) to jump to their head)"));
				}
			}
			// (z99l: "Fit this character's head automatically" taken off this page - calibrating is on the Calibrate page only, at the
			// bottom of the menu: run on a head that was already right, it replaced its tuned settings)
			Help("All heads: one set of sliders for every head. Pick a head (grouped by mod - High Poly Head men, women, Argonian, Khajiit, the game's own heads, COR...) to adjust only that one, as heads are not all the same shape. A head's own sliders multiply with the All heads ones (All 120% x head 90% = 108%). Heads with their own set are marked *.");
			DeepFit::SimpleSet  tmp;
			DeepFit::SimpleSet* set = &sk.all;
			if (picked >= 0) {
				auto it = sk.heads.find(g_simpleHead);
				set = it != sk.heads.end() ? &it->second : &tmp;
			}
			auto& k = *set;
			ImGuiMCP::Spacing();
			auto pct = [&](const char* label, float* v, float lo, float hi, const char* help) {
				float p = *v * 100.0f;
				if (ImGuiMCP::SliderFloat(T(label), &p, lo, hi, "%.0f%%")) { *v = p / 100.0f; ch = true; }
				Help(help);
			};
			pct("Mouth opening", &k.open, 50.0f, 200.0f, "How wide the mouth opens for the same shaft. Higher = wider (more room round it), lower = tighter (the lips stretched over it). Scales: jaw, widen and lip units.");
			pct("Upper lip", &k.upper, 0.0f, 200.0f, "How far the upper lip comes down and closes onto the shaft, and how far it can move. Lower = it stays up off it; higher = pressed down onto it. Scales: upper lip close, down, most and onto, lip close most.");
			pct("Lower lip", &k.lower, 0.0f, 200.0f, "How far the lower lip comes up and closes onto the shaft, and how far it can move. Lower = it hangs open below it; higher = pressed up onto it. Scales: lower lip close, up and most, lip close most.");
			pct("Corners", &k.corners, 0.0f, 200.0f, "How hard the corners of the mouth close in onto the shaft's sides. Lower = a wider, rounder opening; higher = the corners pulled in tight. Scales: corner close (and its most), rig corner gain.");
			pct("Opening shape (round - square)", &k.shape, 0.0f, 200.0f, "The shape of the opening round the shaft. Higher = squarer and fuller at the sides (the lower lip's sides come down with the jaw - no V); lower = rounder and narrower. Scales: lower lip round, lip round, mouth widening.");
			pct("Lip fullness", &k.full, 0.0f, 200.0f, "How full and rounded the lips stay while stretched, and how far they turn out round the shaft. Scales: upper and lower lip fullness, lip press, ring roll.");
			pct("Throat bulge", &k.throat, 0.0f, 200.0f, "How much the throat swells as it goes deep. Scales: throat shape gain and most.");
			pct("Face reactions", &k.face, 0.0f, 200.0f, "How much his eyes and brows react to depth and gagging. Scales: eyes, brows, gag.");
			pct("Inside of the mouth", &k.inside, 0.0f, 200.0f, "How far the teeth and tongue move out of the way while the mouth is full. Scales: teeth down and back, tongue push and lick.");
			pct("Motion with each stroke", &k.motion, 0.0f, 200.0f, "How much the mouth moves with the strokes: the lips dragged along the shaft and rolling with it, the suck pulse, the ripple and the throat moving with each thrust. 0% = the mouth holds still round it. Scales: lip drag (and upper), lip wave, lip bounce, suck pulse, wrap drag and ripple, throat motion.");
			if (ImGuiMCP::Button(picked < 0 ? T("All back to 100% (as tuned)") : T("This head back to 100%"))) {
				k = DeepFit::SimpleSet{};
				ch = true;
			}
			// z87: one-click looks - every slider but the mouth opening set together
			ImGuiMCP::Text("%s", T("Quick looks:"));
			auto look = [&](const char* name, float v, float shape, const char* help) {
				ImGuiMCP::SameLine();
				if (ImGuiMCP::SmallButton(T(name))) {
					k.upper = k.lower = k.corners = k.full = k.throat = k.face = k.inside = k.motion = v;
					k.shape = shape;
					ch = true;
				}
				Help(help);
			};
			look("Subtle", 0.7f, 0.9f, "Everything a little softer: the lips hug less, less fullness, a smaller throat bulge, calmer face and motion.");
			look("As tuned", 1.0f, 1.0f, "Every slider (but the opening) back to 100%.");
			look("Bold", 1.35f, 1.15f, "Everything stronger: lips sealed tight, fuller, a bigger throat bulge, more face reaction and motion.");
			look("Extreme", 1.8f, 1.3f, "As far as it sensibly goes - for very large partners and exaggerated scenes.");
			if (picked >= 0) {
				const auto f = DeepFit::SimpleFor(heads[picked].file);
				ImGuiMCP::TextDisabled(T("With All heads: opening %.0f%%, upper lip %.0f%%, lower lip %.0f%%, corners %.0f%%, shape %.0f%%, fullness %.0f%%, throat %.0f%%, face %.0f%%, inside %.0f%%, motion %.0f%%"),
					f.open * 100.0f, f.upper * 100.0f, f.lower * 100.0f, f.corners * 100.0f, f.shape * 100.0f, f.full * 100.0f, f.throat * 100.0f, f.face * 100.0f, f.inside * 100.0f, f.motion * 100.0f);
			}
			if (picked >= 0 && ch) {   // kept only while it differs from 100%
				if (k.identity()) sk.heads.erase(g_simpleHead);
				else sk.heads[g_simpleHead] = k;
			}
			// z88: whole features on or off, and big partners - for every head
			ImGuiMCP::SeparatorText(T("Features (every head)"));
			auto feature = [&](const char* label, bool* off, const char* help) {
				bool on = !*off;
				// (z93: an id of its own - "Throat bulge" and "Face reactions" are also slider names above, and the same id
				// made a click on the box drag the slider)
				const std::string id = std::string(T(label)) + "###feat_" + label;
				if (ImGuiMCP::Checkbox(id.c_str(), &on)) { *off = !on; ch = true; }
				Help(help);
			};
			feature("Throat bulge", &sk.throatOff, "The throat swelling with the shaft's shape as it goes deep. Off: the throat stays as it is.");
			feature("Face reactions", &sk.faceOff, "The eyes closing and brows lifting with depth, and the face clenching in a gag.");
			feature("Sounds", &sk.soundsOff, "Swallows, gags and gasps.");
			feature("Cheeks fill round a thick shaft", &sk.cheekFillOff, "A very thick partner fills the cheeks and jaw out round it, instead of it and the inside of the mouth showing through them.");
			{
				float p = sk.big * 100.0f;
				if (ImGuiMCP::SliderFloat(T("Very large partners: how far heads stretch"), &p, 50.0f, 200.0f, "%.0f%%")) { sk.big = p / 100.0f; ch = true; }
				Help("How far a mouth may open and fill out for a very large partner. Lower = it stays natural-looking (some of the shaft may clip through); higher = the jaw opens past its full shape and the cheeks fill further, so nothing shows through. 100% = as tuned. Normal partners are hardly affected.");
			}
			ImGuiMCP::Separator();
			if (ImGuiMCP::Checkbox(T("Show the Advanced settings"), &sk.advanced))
				ch = true;
			Help("Off (recommended): the Quick Tuning page is all you need. On: the per-head pages (Search, Calibrate, Lips, Mouth, Schlong shaping, Face, Throat, Selected NPC, Testing) for fine-tuning one head at a time. These sliders still scale on top of anything changed there.");
			if (ch)
				DeepFit::SaveSimple();
		}
		void __stdcall DrawSearch()
		{
			if (AdvancedHidden()) return;   // z79
			ImGuiMCP::SetNextItemWidth(320.0f);
			ImGuiMCP::InputTextWithHint("##findsettings", T("Search settings (e.g. lower lip, corners, jaw)..."), g_findBuf, sizeof(g_findBuf));
			Help("Shows only the settings whose name - or the section they are in - has what you type, from the Lips, Mouth, Face, Throat and Sounds pages. \"lower lip\" shows every lower-lip setting; a setting's full name shows just that one. Open a head below to see its matches; they change that head's settings, the same as on their own page.");
			g_find = FindLower(g_findBuf);
			while (!g_find.empty() && g_find.back() == ' ') g_find.pop_back();
			while (!g_find.empty() && g_find.front() == ' ') g_find.erase(g_find.begin());
			if (g_find.empty()) {
				ImGuiMCP::TextDisabled("%s", T("Type part of a setting's name above."));
				return;
			}
			g_findHits = 0;
			Page(SearchBody);
		}
		void __stdcall DrawLips() { if (!AdvancedHidden()) Page(LipsBody); }   // z79: Advanced only
		// z91: a page's settings that are the same for every head, drawn once (the shared settings, saved to DeepFit.ini)
		void SharedBlock(bool (*body)(Config&, bool), const char* title, bool open)
		{
			if (!ImGuiMCP::CollapsingHeader(T(title), open ? ImGuiMCP::ImGuiTreeNodeFlags_DefaultOpen : 0))
				return;
			auto& m = Config::get();
			ImGuiMCP::PushID(title);
			g_sharedBody = true;
			if (Body(body, m, false, "Every head"))
				m.save();
			g_sharedBody = false;
			ImGuiMCP::PopID();
			ImGuiMCP::Spacing();
		}
		void __stdcall DrawMouthPage()
		{
			if (AdvancedHidden()) return;
			SharedBlock(MouthBody, "Every head: after he pulls out", false);
			Page(MouthBody);
		}
		void __stdcall DrawFace()
		{
			if (AdvancedHidden()) return;
			ImGuiMCP::TextWrapped("%s", T("His face's reactions are the same for every head - set once here."));
			SharedBlock(FaceBody, "Every head###faceshared", true);
		}
		void __stdcall DrawThroat()
		{
			if (AdvancedHidden()) return;
			SharedBlock(ThroatBody, "Every head: extra push, swallows and gags", true);
			Page(ThroatBody);
		}
		void __stdcall DrawSounds()
		{
			ImGuiMCP::TextWrapped("%s", T("The sounds are the same for every head - set once here."));
			SharedBlock(SoundsBody, "Every head###soundshared", true);
		}

		// 0.6.9p: each beard with a Hide / Show button - that beard only (and its extra parts), on that character only
		// 1.2.5: hidden in scenes only, or all the time
		void BeardHideRows(const std::string& key, const std::vector<std::pair<std::string, int>>& beards, const char* id)
		{
			ImGuiMCP::PushID(id);
			if (beards.empty())
				ImGuiMCP::TextDisabled("%s", T("No beard."));
			int n = 0;
			for (const auto& [name, mode] : beards) {
				ImGuiMCP::PushID(n++);
				if (mode != 1) {
					if (ImGuiMCP::SmallButton(T("Hide in scenes")))
						DeepFit::SetBeardHidden(key, name, 1);
					ImGuiMCP::SameLine();
				}
				if (mode != 2) {
					if (ImGuiMCP::SmallButton(T("Hide always")))
						DeepFit::SetBeardHidden(key, name, 2);
					ImGuiMCP::SameLine();
				}
				if (mode != 0) {
					if (ImGuiMCP::SmallButton(T("Show")))
						DeepFit::SetBeardHidden(key, name, 0);
					ImGuiMCP::SameLine();
				}
				ImGuiMCP::Text("%s%s", name.c_str(), mode == 2 ? T(" (hidden always)") : mode == 1 ? T(" (hidden in scenes)") : "");
				ImGuiMCP::PopID();
			}
			ImGuiMCP::PopID();
		}

		// 0.5.0: beards and facial hair - one set for every head (not per head type)
		void __stdcall DrawBeards()
		{
			auto& c = Config::get();
			bool  ch = false;
			ImGuiMCP::TextWrapped("%s", T("Note: a beard follows the mouth when the game animates it - when it moves as he talks or makes faces. A static part (one the game never moves - braids or a moustache left hanging when the rest of the beard moves) is given its own expression file by DeepFit and moves from the next game start. A beard DeepFit has not seen before follows the mouth from the next game start too (MFEE moves it, and reads its list when the game starts). \"Shave my beard for the scene\" hides it instead."));
			ImGuiMCP::Separator();
			ch |= Check("Shave my beard for the scene", &c.beardShave);
			Help("Your beard and moustache are hidden while a shaft is at your mouth in a scene, and come back after. Nothing is changed on your character (RaceMenu) - only hidden for the scene.");
			ch |= Check("Hold the beard on the face in scenes", &c.beardHold);   // z99z
			Help("While the shaft is at his mouth, DeepFit moves the beard with his lips, swelled cheeks and jaw (and keeps it over the bulge). With this on, those moves also go into the beard's own base shape, the one the game rebuilds it from every frame - with an animated beard (one with its own expressions) the game redrew it over DeepFit's moves and his face came through it in patches. Put back when the scene ends. Off: if a beard already sits fine without it.");
			ch |= Check("Beards follow the mouth", &c.beardFollow);
			Help("A beard moves with the face under it: the moustache with the upper lip, the chin beard down with the jaw and lower lip, the sides with the corners - as far as DeepFit moves that part of the face (its morphs and lip bones). The beard's own expressions and lip sync play as before.");
			ch |= Check("Beards follow the lip bones too", &c.beardBones);
			Help("The lips are mostly pushed by DeepFit's bones, not its morphs: with this the beard over each lip bone moves with it as well, so the moustache and chin beard stay on the lips instead of sinking into them. Takes effect from the next game start.");
			ch |= Slider("How much they follow", &c.beardStrength, 0.0f, 1.5f, "x%.2f");
			Help("1 = exactly as the face under it moves. Lower if a beard looks stretched, higher if it lags behind the lips. Takes effect from the next game start.");
			ch |= Slider("Solid parts follow", &c.beardSolidFollow, 0.0f, 1.5f, "x%.2f");   // 0.6.9j
			Help("Horns, tusks, hooks, spikes and studs worn as facial hair move as one piece, turning with the face under their root. This is how far they follow it: lower if they stand off his lip when his mouth opens, 0 = they stay where they are. Takes effect from the next game start.");
			ch |= Slider("Follow within", &c.beardReach, 0.5f, 8.0f, "%.1f units of the face");
			Help("Beard this close to the face follows it fully; further out it follows less, and not at all past twice this. Raise it for long beards that should swing down with the jaw, lower it if hair far from the mouth moves. Takes effect from the next game start.");
			Section("Your beard");
			ImGuiMCP::TextWrapped("%s", DeepFit::PlayerBeardText().c_str());
			{   // 0.6.9p
				const auto bl = DeepFit::PlayerBeardList();
				BeardHideRows(bl.key, bl.beards, "pcbeards");
				Help("Hide in scenes: that beard is hidden on you (with its extra parts) while you are in a scene, and comes back after. Hide always: hidden all the time. Your other beards stay. Show takes it off the list. Kept in Data\\SKSE\\Plugins\\DeepFit_HiddenBeards.ini. NPCs' beards: the Selected NPC page.");
			}
			Help("What DeepFit found on your character: each facial hair part, and whether it follows the mouth now, will from the next game start, or cannot (static). Updated every few seconds.");
			// 0.6.4
			if (ImGuiMCP::Button(T("Reload my beards in MFEE")))
				DeepFit::RequestBeardHandOver();
			Help("Your beards' files are made again and handed to MFEE, and your face takes them - a beard that does not follow the mouth yet should follow straight away, with no game restart. DeepFit already does this by itself when a beard's file is new or changed; this is for when it did not take. The log says whether MFEE took each one.");
			if (ch)
				c.save();
		}

		// 0.6.9i: how DeepFit works with OStrands and Anatomica - one set for every head and race
		void __stdcall DrawIntegrations()
		{
			ImGuiMCP::TextWrapped("%s", T(DeepFit::SkyrimNetText().c_str()));   // 0.6.9k
			Help("With SkyrimNet, DeepFit tells it what each DeepFit maw looks like (its tongue, teeth and colours) - for its prompts, as {{ deepfit_maw(actorUUID) }}. The DeepFit SkyrimNet pack puts it in each NPC's description, so NPCs can notice a forked tongue or filed teeth.");
			auto& c = Config::get();
			bool  ch = false;
			auto  sep = [](const char* t) { ImGuiMCP::SeparatorText(T(t)); };
			ImGuiMCP::TextWrapped("%s", T("DeepFit decides where things happen at the mouth - it opens it, fits his lips round the shaft and moves them - and the other mods use that: OStrands draws the drool and cum at his lips as DeepFit has placed them (how much is OStrands' own settings), and Anatomica leaves the mouth to DeepFit (its anus and other effects are its own). These settings are for every head and race."));
			sep("OStrands (drool and cum)");
			ImGuiMCP::TextDisabled("%s", T(DeepFit::OStrandsFound() ? "OStrands found: it draws the drool and cum at his lips (its own amounts)." :
			                                                              "OStrands (the build from the DeepFit or Anatomica installer) not found."));
			ch |= Check("DeepFit's own drool and cum too", &c.ownFluids);
			Help("Off (recommended): OStrands alone decides how much drool and cum there is - set it on OStrands' page (its Oral settings) - and DeepFit only gives it the place (his lips where DeepFit has moved them). On: DeepFit adds its own strands and spills on top of OStrands': drool from the corners while he sucks, a strand on his lip when the shaft comes out, a spill from the corners and dribbles after a finish, strings inside his open mouth.");
			if (c.ownFluids) {
				ch |= Check("Drool while he sucks", &c.drool);
				if (c.drool) {
					ch |= Slider("How much drool", &c.droolAmount, 0.0f, 3.0f, "%.2f");
					ch |= Slider("Drool length", &c.droolLength, 1.0f, 20.0f, "%.1f units");
				}
				ch |= Check("A strand on his lip when it comes out", &c.pullStrand);
				ch |= Check("A string from his lip to the tip", &c.finishRope);
				ch |= Slider("How much spills after a finish", &c.finishSpill, 0.0f, 3.0f, "%.2f");
				ch |= Check("Strings of it inside his mouth", &c.finishStrands);
				if (c.finishStrands)
					ch |= Slider("They hang for", &c.finishStrandLife, 2.0f, 60.0f, "%.0f s");
				ch |= Check("It runs down his chin onto his chest", &c.finishChest);
				ch |= Check("Out early: the rest lands on his face", &c.finishFacePulse);
				ch |= Check("Out of his nose too", &c.finishNose);
			}
			sep("Finish in his mouth");
			ch |= Check("Finish in his mouth", &c.finishOn);
			Help("When the man whose shaft is in his mouth comes (OStim's orgasm event, or DeepFit_Finish from another mod - Anatomica sends it with the amount), his face shows it: in his throat he swallows it down with a run of gulps; in his mouth his cheeks fill out, and once the shaft is out he swallows, spits it out or shows it first.");
			if (c.finishOn) {
				{   // z91: one-click styles (the sliders below still fine-tune them)
					ImGuiMCP::Text("%s", T("Style:"));
					auto pre = [&](const char* n, float spit, float show, float choke, bool gulps) {
						ImGuiMCP::SameLine();
						if (ImGuiMCP::SmallButton(T(n))) { c.finishSpitChance = spit; c.finishShowChance = show; c.finishChoke = choke; c.finishGulps = gulps; ch = true; }
					};
					pre("Swallows it all", 0.0f, 0.15f, 0.3f, true);
					pre("Mixed", 0.25f, 0.3f, 0.8f, true);
					pre("Messy", 0.5f, 0.35f, 1.4f, true);
					Help("Swallows it all: rarely spits, rarely chokes. Mixed: sometimes spits it out or shows it first. Messy: often spits or chokes on it.");
				}
				ch |= Check("He swallows it", &c.finishGulps);
				ch |= Slider("Cheeks puff out", &c.finishPuff, 0.0f, 2.0f, "%.2f units");
				ch |= Slider("Chance he spits it out", &c.finishSpitChance, 0.0f, 1.0f, "%.2f");
				Help("Not deep: once the shaft is out he opens his mouth to let it out instead of swallowing.");
				ch |= Slider("Chance he shows it first", &c.finishShowChance, 0.0f, 1.0f, "%.2f");
				Help("Not deep: once the shaft is out he holds his mouth open to show it, swallows, and opens again - empty.");
				ch |= Slider("He shows it for", &c.finishShowHold, 0.5f, 10.0f, "%.1f s");
				ch |= Slider("How likely he chokes", &c.finishChoke, 0.0f, 2.0f, "%.2f");
				Help("Deep: he may choke on it - a gag and a cough. More likely with a big load, when he is new to it (Anatomica's oral experience) and when he is already full from the last few.");
				ch |= Check("Lips stay parted after", &c.finishParted);
				ch |= Check("His eyes squeeze shut", &c.finishEyes);
				Help("After a deep finish his eyes squeeze shut, then he blinks them open (with \"His face reacts\" on).");
				ch |= Check("A werewolf gives more", &c.finishBySize);
				Help("A werewolf, werebear or Vampire Lord gives two and a half times a man's load: more pulses, a bigger, slower swallow, and he chokes more easily.");
				ch |= Check("Practice shows", &c.finishPractice);
				Help("With Anatomica: a man practised at it (its oral experience) chokes less than one new to it. Each finish also fills him: the next few soon after choke him more easily.");
			}
			sep("Size (TNG)");   // 0.6.9k
			ch |= Check("A bigger one makes him gag and choke more", &c.chanceBySize);
			Help("The partner's TNG size changes how often he gags on a deep thrust and how likely he chokes on a finish: XS hardly ever (a fifth as often), S half, M as set, L half as often again, XL twice. A werewolf, werebear or Vampire Lord counts as XL. Without TNG (or no size for him) as set.");
			if (c.chanceBySize)
				ch |= Slider("How much the size counts", &c.sizeChanceK, 0.0f, 2.0f, "%.2f");
			if (DeepFit::MncFound()) {   // 0.6.9k: only with More Nasty Critters
				sep("More Nasty Critters");
				ch |= Check("Their size from the shaft itself", &c.critMeasure);
				Help("Creatures have no TNG size: how often he gags and chokes, and whether his lips count as stretched, go by how thick the shaft DeepFit reads in his mouth is (instead of counting every creature as XL).");
				ch |= Check("A knot ties his jaw open", &c.critKnotTie);
				Help("A knotted finish (wolves, dogs - or Anatomica says it is knotted) deep in his mouth ties his jaw open round the knot for a while; then it pops free with a gag.");
				if (c.critKnotTie)
					ch |= Slider("Tied for", &c.critTieSecs, 1.0f, 60.0f, "%.0f s");
				ch |= Check("The load by kind", &c.critLoads);
				Help("How much each kind gives, instead of twice a man's: a horse four times, a dragon three and a half, giants, trolls and bears three, spiders and chaurus two and a half, a sabre cat twice, wolves and dogs one and a half, small ones (foxes, goats, skeevers) a little less than a man. More pulses, more gulps, and he chokes more easily.");
				ch |= Check("A flare seals his lips", &c.critFlareSeal);
				Help("A flared finish (a horse - or Anatomica says it is flared) opens his jaw wider and seals his lips round it: he can't spit it out or show it, he has to swallow it all.");
				ch |= Check("His belly swells", &c.critBelly);
				Help("Many big loads soon after one another swell his belly a little (a body morph, through RaceMenu's NiOverride), and it goes down again over a few minutes. The morph must exist on his body (BodySlide).");
				if (c.critBelly) {
					static char morph[64] = "";
					if (!morph[0])
						std::snprintf(morph, sizeof(morph), "%s", c.critBellyMorph.c_str());
					if (ImGuiMCP::InputText(T("Belly morph"), morph, sizeof(morph))) {
						c.critBellyMorph = morph;
						ch = true;
					}
					ch |= Slider("Belly at most", &c.critBellyMax, 0.0f, 1.0f, "%.2f");
				}
				ch |= Check("Thicker or thinner by kind", &c.critThick);
				Help("DeepFit's own strands and spills (\"DeepFit's own drool and cum too\" above): thicker and slower from horses, giants, trolls, dragons and spiders, thinner from wolves, dogs and small ones. OStrands' own amounts are set on its page.");
				ch |= Check("Name the kind for SkyrimNet", &c.critNames);
				Help("SkyrimNet's sentences say what it is - \"the stallion's huge flared cock\", \"the wolf's knotted cock\" - instead of the creature's name in game.");
			}
			sep("SkyrimNet");
			ch |= Check("Tell SkyrimNet what happens", &c.snEvents);
			Help("DeepFit sends a mod event once each go, saying how deep he took it (shallow, halfway, into his throat or all the way down), whether his lips were stretched wide round it (or a knot) and whether he gagged on it; and when he chokes, pulls off gasping for breath after a long or hard go, gets a finish, swallows, spits it out, shows it on his tongue, or is full (DeepFitSN_Depth, _Choke, _Breathless, _Finish, _Swallow, _Spit, _Show, _Full - sender: whose mouth, the text: what happened). The DeepFit SkyrimNet pack's triggers turn them into narration and memories for the NPCs nearby; other mods can use them too.");
			sep("Anatomica");
			ImGuiMCP::TextDisabled("%s", T(DeepFit::AnatomicaFound() ? "Anatomica found: it leaves the mouth to DeepFit (switched on by itself), reads where his lips are from DeepFit, and tells DeepFit of gags, gulps, the shaft's shape and a finish (with its amount)." :
			                                                               "Anatomica not found."));
			if (ch)
				c.save();
		}

		// 0.6.5: DeepFit's own Argonian maw - on / off, its tongue, and the colours of the inside of the mouth and the tongue
		bool MawPresetRow(DeepFit::NpcMawChoice& ed);   // 0.6.9k (below)
		void __stdcall DrawMawColour()
		{
			auto& c = Config::get();
			bool  ch = false, again = false;
			// 1.2.16c: said plainly at the top - people asked how to change the tongue / teeth without finding this page
			ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.8f, 0.35f, 1.0f }, "%s", T("INSIDE OF THE MOUTH - choose the tongue, the teeth, the mouth's texture and its colours here."));
			ImGuiMCP::TextWrapped("%s", T("What this page affects: DeepFit's own maw on your character - the inside of the mouth and the tongue (the teeth keep their own colour) - and on NPCs if you want. With High Poly Head: Argonian, Khajiit and human men and women (the elves too); other mouths are not changed. It needs DeepFit.esp in your load order."));
			ImGuiMCP::Separator();
			ImGuiMCP::TextWrapped("%s", DeepFit::MawText().c_str());
			if (Check("Use DeepFit's maw", &c.mawOn)) {
				ch = true;
				again = true;
			}
			Help("On: your mouth (the game's own, or DegenMaw) is swapped for DeepFit's maw - a full mouth inside, its teeth and a tongue you choose - and your face is built again. Off: your own mouth is given back. Switch it off and save before you remove DeepFit.esp.");
			// 0.6.9j
			{
				const char* when[] = { T("Always"), T("Only in scenes") };
				int         w = c.mawSceneOnly ? 1 : 0;
				if (ImGuiMCP::Combo(T("When"), &w, when, 2)) {
					c.mawSceneOnly = w == 1;
					ch = true;
					again = true;
				}
				Help("Always: DeepFit's maw and its teeth are his mouth all the time (talking too). Only in scenes: his own mouth (the game's, or none if his head has none) outside OStim / SexLab scenes, DeepFit's maw and teeth in them - both are on his face, one shown and the other hidden, so nothing is built again when a scene starts. For his own mouth all the time, switch \"Use DeepFit's maw\" off. NPCs with DeepFit's maw follow the same setting.");
			}
			const char* tongues[] = { T("Normal"), T("Long"), T("Forked"), T("Broad"), T("Pointed"), T("Thick"), T("Serpent") };
			if (ImGuiMCP::Combo(T("Tongue"), &c.mawTongue, tongues, 7)) {
				ch = true;
				again = true;
			}
			Help("The tongue in the maw: normal, long, forked, broad (wide and flat), pointed, thick (fuller and rounder) or serpent (long and thin, deeply forked). All of them stay inside the mouth.");
			const char* styles[] = { T("Natural"), T("Ribbed"), T("Soft"), T("Pebbled"), T("Veined"), T("Reptile"), T("Dragon"), T("Human") };
			if (ImGuiMCP::Combo(T("Texture"), &c.mawStyle, styles, 8)) {
				ch = true;
				again = true;
			}
			Help("The look of the inside of the mouth: natural (soft folds, ridges on the roof of the mouth, fine veins), ribbed (strong paired ridges down the roof and floor), soft (soft pillowy pads with creases between, glossy), pebbled (fine bumps over shallow ridges), veined (a net of raised branching veins), reptile (overlapping plates on the roof), dragon (deep chevron ridges on the roof, wet folds below, a dark throat - the default) or human (a person's mouth: smooth, a few soft ridges behind the front teeth). Coloured by the colours below - they now come out as picked (they used to come out much paler). Your face is built again when it changes.");
			const char* ttex[] = { T("Natural"), T("Velvet"), T("Smooth"), T("Rough"), T("Scaled"), T("Ridged"), T("Two-tone"), T("Dragon") };
			if (ImGuiMCP::Combo(T("Tongue texture"), &c.mawTongueTex, ttex, 8)) {
				ch = true;
				again = true;
			}
			Help("The tongue's own look: natural, velvet (dense fine bumps, matte), smooth (glossy, a groove down the middle), rough (bumps and backward barbs, like a cat's), scaled (small overlapping scales), ridged (ridges across it, like DegenMaw's mouth), two-tone (a pale body, a darker tip) or dragon (rows of hard backward chevron scutes, a ridge down the middle, a bare dark tip - the default). Your face is built again when it changes.");
			const char* teethNames[] = { T("As made"), T("Thick"), T("Fangs"), T("Extra fangs"), T("Brutal fangs"), T("Shark"), T("Serpent"), T("Tusks"), T("Werewolf"), T("Filed"), T("Human"), T("Hybrid"), T("Tegu") };
			if (ImGuiMCP::Combo(T("Teeth"), &c.mawTeeth, teethNames, 13)) {
				ch = true;
				again = true;
			}
			Help("The maw's teeth: as made, thick (sturdier teeth), fangs (long fangs: a human's canines, a Khajiit's sabre canines, an Argonian's two long fangs a side), extra fangs (a second, smaller pair beside them - an Argonian gets one every third tooth), brutal fangs (huge, thick fangs with the rest sharpened to jagged points), shark (rows of serrated triangles, a second row behind), serpent (two long front fangs, the rest tiny), tusks (lower tusks curving up in front of the upper lip), werewolf (big canines, heavy shearing back teeth), filed (every tooth filed to a point) or human (an Argonian's or Khajiit's teeth shaped like a man's - flat front teeth, small canines, square back teeth; a human maw's are already) hybrid (half and half: a man's flat front teeth with the beast's own fangs and back teeth) or tegu (an Argonian's only - an omnivore lizard's: curved grabbing teeth at the front, a bigger pair like canines, blunt rounded crushing teeth at the back). Your face is built again when it changes.");
			// 0.6.9f: the teeth's look
			{
				const char* looks[] = { T("Clean"), T("Slightly dirty"), T("Worn"), T("Gold caps"), T("Gappy"), T("Ivory"), T("Bone"), T("Pearl"), T("Nicotine"), T("Rotten"), T("Bloodstained"), T("Obsidian"), T("Silver caps"), T("Jewelled"), T("Tribal"), T("Glowing tips"), T("Venom") };
				if (ImGuiMCP::Combo(T("Teeth look"), &c.teethLook, looks, 17)) {
					ch = true;
					again = true;
				}
				Help("How the teeth look: clean (the default), slightly dirty (yellowed, stained at the gum line and between the teeth), worn (yellowed, chipped edges, fine cracks), gold caps (on the canines and a couple more), gappy (a few teeth missing), ivory (warm cream), bone (pale grey, matt), pearl (bright white, a blue sheen at the edge), nicotine (yellow-brown, darker between the teeth), rotten (grey-brown, decay spots), bloodstained (red at the gum line and between the teeth), obsidian (glossy black), silver caps (on the canines), jewelled (a small gem in the canines), tribal (dark etched lines on the front teeth), glowing tips (pale tips) or venom (green-yellow towards the tips). The gum is coloured as the inside of the mouth. Which looks NPCs may get is ticked per head below.");
			}
			// 0.6.9f: vampires' teeth - ticks
			{
				static const char* const vt[] = { "As made", "Thick", "Fangs", "Extra fangs", "Brutal fangs", "Shark", "Serpent", "Tusks", "Werewolf", "Filed", "Human", "Hybrid", "Tegu" };
				ImGuiMCP::Text("%s", T("Vampires' teeth"));
				ImGuiMCP::PushID("vampteeth");
				for (int i = 0; i < 13; ++i) {
					bool b = (c.vampTeeth >> i) & 1;
					if (i % 4)
						ImGuiMCP::SameLine();
					if (ImGuiMCP::Checkbox(T(vt[i]), &b)) {
						c.vampTeeth = b ? (c.vampTeeth | (1 << i)) : (c.vampTeeth & ~(1 << i));
						ch = true;
						again = true;
					}
				}
				ImGuiMCP::PopID();
				Help("Vampires (you, and NPCs with maws) only ever get the teeth ticked here, whatever is chosen above or picked for an NPC: your own choice if it is ticked, otherwise the first ticked; each NPC vampire one of those ticked. Nothing ticked: vampires get teeth as everyone else.");
			}
			ch |= Slider("Wetness", &c.mawWet, 0.0f, 1.0f, "%.2f");
			ch |= Slider("Brightness", &c.mawBright, 0.2f, 2.0f, "x%.2f");   // 0.6.9j
			Help("How bright the inside of the mouth and the tongue are (their colour times this): lower for a darker, less pink mouth. NPCs' maws too.");
			Help("How wet the inside of the mouth, the tongue and the teeth look - their shine. 0 is no shine at all (the teeth keep a faint sheen). Shows at once.");
			ch |= Check("NPCs get maws too", &c.npcMaws);
			Help("NPCs with High Poly Head faces the game builds in game (no pre-made FaceGen face) get DeepFit's maw too, each its own: a tongue, teeth, sometimes a coloured tip, and colours picked from its skin. The same NPC always gets the same one. NPCs with pre-made faces keep their own mouths. Which tongues and textures each head may get is ticked below.");
			if (c.npcMaws) {
				// 0.6.8: per head, the tongues and textures NPCs may get (some don't want forked tongues on humans)
				static const char* const heads[5] = { "Argonians (men and women)", "Human men", "Human women", "Khajiit men", "Khajiit women" };
				static const char* const tg[7] = { "Normal", "Long", "Forked", "Broad", "Pointed", "Thick", "Serpent" };
				static const char* const mt[8] = { "Natural", "Ribbed", "Soft", "Pebbled", "Veined", "Reptile", "Dragon", "Human" };
				static const char* const tt[8] = { "Natural", "Velvet", "Smooth", "Rough", "Scaled", "Ridged", "Two-tone", "Dragon" };
				static const char* const tl[17] = { "Clean", "Slightly dirty", "Worn", "Gold caps", "Gappy", "Ivory", "Bone", "Pearl", "Nicotine", "Rotten", "Bloodstained", "Obsidian", "Silver caps", "Jewelled", "Tribal", "Glowing tips", "Venom" };
				bool npcCh = false;
				auto ticks = [&](const char* title, int* mask, const char* const* names, int n) {
					ImGuiMCP::Text("%s", T(title));
					ImGuiMCP::PushID(title);
					for (int i = 0; i < n; ++i) {
						bool b = (*mask >> i) & 1;
						if (i % 4)
							ImGuiMCP::SameLine();
						if (ImGuiMCP::Checkbox(T(names[i]), &b)) {
							*mask = b ? (*mask | (1 << i)) : (*mask & ~(1 << i));
							npcCh = true;
						}
					}
					ImGuiMCP::PopID();
				};
				for (int k = 0; k < 5; ++k) {
					ImGuiMCP::PushID(k);
					if (ImGuiMCP::CollapsingHeader(T(heads[k]))) {
						ticks("Tongues NPCs may get", &c.npcTongues[k], tg, 7);
						ticks("Mouth textures NPCs may get", &c.npcMawTex[k], mt, 8);
						ticks("Tongue textures NPCs may get", &c.npcTongueTex[k], tt, 8);
						ticks("Teeth looks NPCs may get", &c.npcTeethLooks[k], tl, 17);   // 0.6.9g
					}
					ImGuiMCP::PopID();
				}
				ch |= Check("NPCs' colours from the presets", &c.npcPresets);
				Help("On: each NPC gets one of the colour presets (a little varied) instead of colours picked from its skin.");
				Help("For each head, the tongues and textures NPCs may be given (each NPC gets one of those ticked, always the same one). Nothing ticked: the ones chosen above. Your own maw is not limited by these.");
				if (npcCh) {
					ch = true;
					again = true;
				}
			}
			Section("Colours");
			if (DeepFit::AnatomicaFound()) {
				ch |= Check("Match my skin (Anatomica)", &c.mawSkinSmart);
				Help("The mouth and tongue colours are picked from your skin colour: turned round the colour wheel by the amounts below, so a red Argonian gets a purple mouth and a blue tongue. Off: the colours below are used as they are.");
			}
			const bool smart = c.mawSkinSmart && DeepFit::AnatomicaFound();
			if (smart) {
				ch |= Slider("Mouth: hue from my skin", &c.mawHueShift, -180.0f, 180.0f, "%.0f deg");
				ch |= Slider("Tongue: hue from my skin", &c.tongueHueShift, -180.0f, 180.0f, "%.0f deg");
				if (c.tipOn)
					ch |= Slider("Tip: hue from my skin", &c.tipHueShift, -180.0f, 180.0f, "%.0f deg");
			} else {
				ch |= ImGuiMCP::ColorEdit3(T("Inside of the mouth"), c.mawColour);
				ch |= ImGuiMCP::ColorEdit3(T("Tongue colour"), c.tongueColour);
				if (c.tipOn)
					ch |= ImGuiMCP::ColorEdit3(T("Tip colour"), c.tipColour);
				// 0.6.8b: fleshy presets (the mouth and the tongue together)
				static int preset = -1;
				const char* pv = preset >= 0 ? T(kMawPresets[preset].name) : T("Pick one...");
				if (ImGuiMCP::BeginCombo(T("Colour presets"), pv)) {
					for (int i = 0; i < kMawPresetCount; ++i)
						if (ImGuiMCP::Selectable(T(kMawPresets[i].name), preset == i)) {
							preset = i;
							for (int q = 0; q < 3; ++q) {
								c.mawColour[q] = kMawPresets[i].maw[q];
								c.tongueColour[q] = kMawPresets[i].tongue[q];
							}
							ch = true;
						}
					ImGuiMCP::EndCombo();
				}
				Help("Ready-made fleshy colours for the inside of the mouth and the tongue (Dragon is the default; Dusky mauve is DegenMaw's). Change either colour above afterwards if you like.");
				if (ImGuiMCP::Button(T("Default colours"))) {
					const Config d{};
					for (int q = 0; q < 3; ++q) {
						c.mawColour[q] = d.mawColour[q];
						c.tongueColour[q] = d.tongueColour[q];
						c.tipColour[q] = d.tipColour[q];
					}
					ch = true;
				}
			}
			Help("Colours show at once on your character.");
			// 0.6.9k: named maws for yourself too
			{
				DeepFit::NpcMawChoice me;
				me.tongue = c.mawTongue;
				me.teeth = c.mawTeeth;
				me.look = c.teethLook;
				me.mawTex = c.mawStyle;
				me.tongueTex = c.mawTongueTex;
				me.tip = c.tipOn;
				me.tipA = c.tipStrength;
				me.bright = 1.0f;
				me.wet = c.mawWet;
				for (int q = 0; q < 3; ++q) {
					me.col[0][q] = c.mawColour[q];
					me.col[1][q] = c.tongueColour[q];
					me.col[2][q] = c.tipColour[q];
				}
				ImGuiMCP::PushID("mypreset");
				if (MawPresetRow(me)) {
					c.mawTongue = me.tongue;
					c.mawTeeth = me.teeth;
					c.teethLook = me.look;
					c.mawStyle = me.mawTex;
					c.mawTongueTex = me.tongueTex;
					c.tipOn = me.tip;
					c.tipStrength = me.tipA;
					for (int q = 0; q < 3; ++q) {
						c.mawColour[q] = me.col[0][q];
						c.tongueColour[q] = me.col[1][q];
						c.tipColour[q] = me.col[2][q];
					}
					c.mawSkinSmart = false;   // (its colours as they are)
					ch = true;
					again = true;
				}
				ImGuiMCP::PopID();
				Help("For yourself, a preset's brightness and wetness are not used (the sliders above are everyone's).");
			}
			// 0.6.8: a second colour towards the tongue's tip
			if (Check("Colour the tongue's tip", &c.tipOn)) {
				ch = true;
				again = true;
			}
			Help("The tongue fades into a second colour towards its tip (a see-through layer over it). Your face is built again when it is switched on or off.");
			if (c.tipOn) {
				ch |= Slider("Tip strength", &c.tipStrength, 0.0f, 1.0f, "%.2f");
				Help("How strongly the tip colour covers the tongue. Shows at once.");
			}
			if (ch)
				c.save();
			if (again)
				DeepFit::RequestMawUpdate();
		}

		// 0.6.9k: a whole maw - its parts, looks and colours (the Selected NPC and Race defaults pages)
		bool MawEditor(DeepFit::NpcMawChoice& ed)
		{
			bool        ch = false;
			const char* tongues[] = { T("Normal"), T("Long"), T("Forked"), T("Broad"), T("Pointed"), T("Thick"), T("Serpent") };
			ch |= ImGuiMCP::Combo(T("Tongue"), &ed.tongue, tongues, 7);
			const char* teethNames[] = { T("As made"), T("Thick"), T("Fangs"), T("Extra fangs"), T("Brutal fangs"), T("Shark"), T("Serpent"), T("Tusks"), T("Werewolf"), T("Filed"), T("Human"), T("Hybrid"), T("Tegu") };
			ch |= ImGuiMCP::Combo(T("Teeth"), &ed.teeth, teethNames, 13);
			const char* looks[] = { T("Clean"), T("Slightly dirty"), T("Worn"), T("Gold caps"), T("Gappy"), T("Ivory"), T("Bone"), T("Pearl"), T("Nicotine"), T("Rotten"), T("Bloodstained"), T("Obsidian"), T("Silver caps"), T("Jewelled"), T("Tribal"), T("Glowing tips"), T("Venom") };
			ch |= ImGuiMCP::Combo(T("Teeth look"), &ed.look, looks, 17);
			const char* styles[] = { T("Natural"), T("Ribbed"), T("Soft"), T("Pebbled"), T("Veined"), T("Reptile"), T("Dragon"), T("Human") };
			ch |= ImGuiMCP::Combo(T("Texture"), &ed.mawTex, styles, 8);
			const char* ttex[] = { T("Natural"), T("Velvet"), T("Smooth"), T("Rough"), T("Scaled"), T("Ridged"), T("Two-tone"), T("Dragon") };
			ch |= ImGuiMCP::Combo(T("Tongue texture"), &ed.tongueTex, ttex, 8);
			Help("Changing the tongue, teeth or a texture builds the NPC's face again (a moment later); colours show at once.");
			ch |= ImGuiMCP::ColorEdit3(T("Inside of the mouth"), ed.col[0]);
			ch |= ImGuiMCP::ColorEdit3(T("Tongue colour"), ed.col[1]);
			if (ImGuiMCP::BeginCombo(T("Colour presets"), T("Pick one..."))) {
				for (int i = 0; i < kMawPresetCount; ++i)
					if (ImGuiMCP::Selectable(T(kMawPresets[i].name), false)) {
						for (int q = 0; q < 3; ++q) {
							ed.col[0][q] = kMawPresets[i].maw[q];
							ed.col[1][q] = kMawPresets[i].tongue[q];
						}
						ch = true;
					}
				ImGuiMCP::EndCombo();
			}
			ch |= ImGuiMCP::Checkbox(T("Colour the tongue's tip"), &ed.tip);
			if (ed.tip) {
				ch |= ImGuiMCP::ColorEdit3(T("Tip colour"), ed.col[2]);
				ch |= ImGuiMCP::SliderFloat(T("Tip strength"), &ed.tipA, 0.0f, 1.0f, "%.2f");
			}
			ch |= ImGuiMCP::SliderFloat(T("Brightness"), &ed.bright, 0.2f, 2.0f, "x%.2f");
			Help("How bright this maw's mouth and tongue are - on top of the Brightness on the \"Tongue, teeth & mouth look\" page.");
			bool ownWet = ed.wet >= 0.0f;
			if (ImGuiMCP::Checkbox(T("Its own wetness"), &ownWet)) {
				ed.wet = ownWet ? std::clamp(Config::get().mawWet, 0.0f, 1.0f) : -1.0f;
				ch = true;
			}
			if (ownWet) {
				ImGuiMCP::SameLine();
				ch |= ImGuiMCP::SliderFloat(T("Wetness"), &ed.wet, 0.0f, 1.0f, "%.2f");
			}
			Help("Off: the Wetness on the \"Tongue, teeth & mouth look\" page.");
			return ch;
		}
		// 0.6.9k: named maws - use one, save this one, delete one
		bool MawPresetRow(DeepFit::NpcMawChoice& ed)
		{
			static std::string pick;
			static char        name[64] = "";
			bool               used = false;
			const auto         names = DeepFit::MawPresetNames();
			if (std::find(names.begin(), names.end(), pick) == names.end())
				pick.clear();
			if (ImGuiMCP::BeginCombo(T("Maw presets"), pick.empty() ? T("Pick one...") : pick.c_str())) {
				for (const auto& n : names)
					if (ImGuiMCP::Selectable(n.c_str(), n == pick))
						pick = n;
				ImGuiMCP::EndCombo();
			}
			if (!pick.empty()) {
				ImGuiMCP::SameLine();
				if (ImGuiMCP::Button(T("Use")) && DeepFit::GetMawPreset(pick, ed))
					used = true;
				ImGuiMCP::SameLine();
				if (ImGuiMCP::Button(T("Delete"))) {
					DeepFit::SetMawPreset(pick, nullptr);
					pick.clear();
				}
			}
			ImGuiMCP::InputText(T("Preset name"), name, sizeof(name));
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button(T("Save as a preset")) && name[0]) {
				DeepFit::SetMawPreset(name, &ed);
				pick = name;
				name[0] = 0;
			}
			Help("A whole maw (tongue, teeth, their look, textures, colours, brightness and wetness) kept under a name, in Data\\SKSE\\Plugins\\DeepFit_MawPresets.ini - for yourself (the \"Tongue, teeth & mouth look\" page), any NPC or a race.");
			return used;
		}

		// 1.2.7: the picked NPC's head - which profile fits it and where it is in the menus, a few settings at the top, then
		// every page's settings for that head under "Fine tune" (the same settings as that head's drop-down on each page:
		// shared by every character with this head)
		void SelectedNpcHead(const DeepFit::SelectedNpc& s)
		{
			if (s.headMesh.empty())
				return;
			auto& heads = Heads::All();
			if (!ImGuiMCP::CollapsingHeader(T("His head"), ImGuiMCP::ImGuiTreeNodeFlags_DefaultOpen))
				return;
			ImGuiMCP::PushID("selhead");
			if (s.profile < 0 || s.profile >= static_cast<int>(heads.size())) {
				ImGuiMCP::TextWrapped("%s", T("No head profile fits this head - DeepFit uses its fallback settings (the \"No-profile fallback\" drop-down on each page)."));
				ImGuiMCP::TextDisabled("%s %s", T("Face mesh:"), s.headMesh.c_str());
				ImGuiMCP::PopID();
				return;
			}
			auto& h = heads[s.profile];
			ImGuiMCP::Text("%s %s", T("Head:"), h.name.c_str());
			// where it is in the menus: its folder, then (custom heads and copies) its kind and the mod it comes from
			std::string where = T(h.group.empty() ? "Heads" : h.group.c_str());
			if (h.group == Heads::kGroupCustom || h.group == Heads::kGroupCopies) {
				where += " > " + std::string(T(h.type.empty() ? "Other" : h.type.c_str()));
				where += " > " + (h.source.empty() ? std::string(T("Added by hand")) : h.source);
			}
			ImGuiMCP::TextDisabled("%s %s", T("In the menus:"), where.c_str());
			ImGuiMCP::TextDisabled("%s %s", T("Face mesh:"), s.headMesh.c_str());
			ImGuiMCP::TextDisabled("%s %s", T("Saved to"), std::filesystem::path(h.file).filename().string().c_str());
			// 1.2.7: changes for every character with this head, or for him alone (a scar, a piercing - a mouth a little
			// unlike the others): his own settings keep only what differs from the head's, the rest follow the head's
			static std::string modeKey;
			static int         mode = 0;   // 0 the head, 1 him alone
			static bool        dropAsk = false;
			Config*            own = s.beardKey.empty() ? nullptr : Heads::NpcConfig(s.beardKey, s.profile);
			if (modeKey != s.beardKey) {
				modeKey = s.beardKey;
				mode = own ? 1 : 0;
				dropAsk = false;
			}
			ImGuiMCP::Text("%s", T("Changes go to:"));
			ImGuiMCP::SameLine();
			if (ImGuiMCP::RadioButton(T("Every character with this head"), mode == 0))
				mode = 0;
			if (!s.beardKey.empty()) {
				ImGuiMCP::SameLine();
				if (ImGuiMCP::RadioButton(T("Only him"), mode == 1))
					mode = 1;
			}
			Help("Every character with this head: the head's settings (the same as its drop-down on each page). Only him: settings of his own over the head's - only what you change is kept for him, the rest still follow the head's as it is changed. Kept in Data\\SKSE\\Plugins\\DeepFit_NPCSettings.ini.");
			if (mode == 1 && !own)
				own = Heads::NpcMake(s.beardKey, s.profile, s.name);
			if (own) {
				const int n = Heads::NpcDiffCount(s.beardKey);
				ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 0.5f, 0.85f, 1.0f, 1.0f }, T("He has %d setting(s) of his own over his head's."), n);
				if (!dropAsk) {
					ImGuiMCP::SameLine();
					if (ImGuiMCP::SmallButton(T("Give him his head's settings again")))
						dropAsk = true;
				} else {
					ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.6f, 0.3f, 1.0f }, "%s", T("Forget his own settings? He uses his head's again."));
					ImGuiMCP::SameLine();
					if (ImGuiMCP::SmallButton(T("Yes, forget them"))) {
						Heads::NpcDrop(s.beardKey);
						own = nullptr;
						mode = 0;
						dropAsk = false;
					}
					ImGuiMCP::SameLine();
					if (ImGuiMCP::SmallButton(T("No")))
						dropAsk = false;
				}
			}
			if (mode == 0)
				ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.75f, 0.3f, 1.0f }, "%s", own ? T("Changing the head's settings: every character with this head (his own settings stay over them).") : T("Changing the head's settings: every character with this head uses them."));
			else
				ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 0.5f, 0.85f, 1.0f, 1.0f }, "%s", T("Changing his own settings: only this character."));
			Config& c = mode == 1 && own ? *own : h.cfg;
			bool    ch = false;
			// the few most often changed, at the top
			ImGuiMCP::SeparatorText(T("Quick settings"));
			ch |= Check("Teeth part while the mouth is full", &c.teethOpen);
			Help("The game's own teeth-open shape is set while the shaft is in his mouth, so the teeth part round it. Off: held shut through the scene.");
			ch |= Check("Hide his teeth during a scene", &c.teethHide);
			Help("His teeth (the parts named in TeethParts) are hidden while he is in a scene and shown again after.");
			ch |= Check("Hide his brows and lashes during a scene", &c.browsHide);   // 1.2.14
			Help("A failsafe: his eyebrows and eyelashes (the face parts with brows, eyebrow or lash in their name) are hidden while he is in a scene and shown again after - for a head whose brows break in scenes.");
			{
				static const char* kTeeth[] = { "Off", "While the mouth is full", "The whole scene" };
				ImGuiMCP::Text("%s", T("Move the teeth:"));
				for (int i = 0; i < 3; ++i) {
					ImGuiMCP::SameLine();
					if (ImGuiMCP::RadioButton(T(kTeeth[i]), c.teethMove == i)) {
						c.teethMove = i;
						ch = true;
					}
				}
				Help("Moves his teeth down and back so they sit clear of the shaft, only in scenes - with his jaw as his lips open, or fully the whole scene.");
			}
			// (z91: face reactions and gags / swallows are set once for every head now - the Face and Throat pages)
			if (ch)
				c.save();
			// every page's settings for this head
			ImGuiMCP::Spacing();
			if (ImGuiMCP::TreeNode(T("Fine tune"))) {
				struct P { const char* name; bool (*body)(Config&, bool); };
				static const P pages[] = { { "Lips", LipsBody }, { "Mouth", MouthBody }, { "Face", FaceBody }, { "Throat", ThroatBody }, { "Sounds", SoundsBody } };
				const std::string hn = h.name + (h.sex == 1 ? " (women)" : "");
				for (const auto& p : pages) {
					if (!ImGuiMCP::TreeNode(T(p.name)))
						continue;
					ImGuiMCP::PushID(p.name);
					ImGuiMCP::PushID(mode);
					const bool bodyCh = Body(p.body, c, h.sex == 1, hn);
					ImGuiMCP::PopID();
					if (bodyCh)
						c.save();
					ImGuiMCP::PopID();
					ImGuiMCP::TreePop();
				}
				ImGuiMCP::Spacing();
				if (&c == &h.cfg && ImGuiMCP::SmallButton(T("This head back to its defaults")))
					c.resetDefaults();
				ImGuiMCP::TreePop();
			}
			ImGuiMCP::PopID();
			ImGuiMCP::Separator();
		}

		// 0.6.9k: the NPC picked in the console - its maw chosen by hand
		void __stdcall DrawSelectedNpc()
		{
			if (AdvancedHidden()) return;   // z79
			static std::string           editKey;
			static DeepFit::NpcMawChoice ed;
			static int                   hold = 0;     // frames the edit is kept while the game catches up
			static int                   resync = 0;   // frames it is taken from the game again (after a re-roll)
			ImGuiMCP::TextWrapped("%s", T("Open the console (~), click an NPC and close the console. Here: his head (which head profile fits him, a few quick settings and its fine tuning), his beards, and his maw - kept for that NPC (in Data\\SKSE\\Plugins\\DeepFit_NPCs.ini). Only NPCs that get DeepFit's maw (High Poly Head faces built in game, no pre-made FaceGen face) can have it changed."));
			const auto s = DeepFit::GetSelectedNpc();
			if (!s.any) {
				ImGuiMCP::TextDisabled("%s", T("Nothing is picked in the console."));
				return;
			}
			ImGuiMCP::SeparatorText(s.name.empty() ? T("(no name)") : s.name.c_str());
			if (!s.race.empty())
				ImGuiMCP::Text("%s: %s", T("Race"), s.race.c_str());
			SelectedNpcHead(s);   // 1.2.7
			if (!s.beardKey.empty()) {   // 0.6.9p: its beards (any character, with DeepFit's maw or not)
				ImGuiMCP::SeparatorText(T("Beards"));
				BeardHideRows(s.beardKey, s.beards, "npcbeards");
				Help("Hide in scenes: that beard is hidden on this character (with its extra parts) while it is in a scene, and comes back after. Hide always: hidden all the time. Its other beards stay. Show takes it off the list. Kept in Data\\SKSE\\Plugins\\DeepFit_HiddenBeards.ini.");
				ImGuiMCP::Separator();
			}
			if (!s.ok) {
				ImGuiMCP::TextWrapped("%s", T(s.why.c_str()));
				return;
			}
			static const char* const heads[5] = { "Argonian", "Human man", "Human woman", "Khajiit man", "Khajiit woman" };
			static const char* const from[3] = { "picked for it", "its race's default", "chosen by hand" };
			ImGuiMCP::Text("%s - %s", T(heads[std::clamp(s.kind, 0, 4)]), s.own ? T("keeps its own mouth") : T(from[std::clamp(s.from, 0, 2)]));
			ImGuiMCP::PushID("selnpc");
			bool own = s.own;
			if (ImGuiMCP::Checkbox(T("Keep their own mouth"), &own))
				DeepFit::SetSelectedNpcOwn(s.key, own);
			Help("On: this NPC never gets DeepFit's maw - its own mouth is given back (its face is built again).");
			if (s.own) {
				ImGuiMCP::PopID();
				return;
			}
			if (hold > 0)
				--hold;
			if (resync > 0)
				--resync;
			if (editKey != s.key || resync > 0 || (s.from != 2 && hold == 0)) {
				editKey = s.key;
				ed = s.cur;
			}
			bool ch = MawEditor(ed);
			ImGuiMCP::Separator();
			ch |= MawPresetRow(ed);
			if (ch) {
				hold = 30;
				DeepFit::SetSelectedNpcMaw(s.key, &ed);
			}
			ImGuiMCP::Separator();
			if (ImGuiMCP::Button(T("Re-roll"))) {
				DeepFit::RerollSelectedNpc(s.key);
				hold = 0;
				resync = 30;
			}
			Help("A new maw picked at random for this NPC (from the ticks on the \"Tongue, teeth & mouth look\" page) - kept as chosen by hand, so you can change it from there.");
			if (s.from == 2) {
				ImGuiMCP::SameLine();
				if (ImGuiMCP::Button(T("Back to its default"))) {
					DeepFit::SetSelectedNpcMaw(s.key, nullptr);
					hold = 0;
					resync = 30;
				}
				Help("Forgets the hand-picked maw: the NPC gets its race's default again (Race defaults page), or one picked for it.");
			}
			ImGuiMCP::PopID();
		}

		// 0.6.9k: each race's maw - what its NPCs get when none was chosen for them by hand
		void __stdcall DrawRaceMaws()
		{
			ImGuiMCP::TextWrapped("%s", T("Each race's maw: what its NPCs get when none was chosen for them by hand (each NPC's colours a little varied). DeepFit starts each race of Skyrim with one close to its lore - change any of them, or add the race of the NPC picked in the console. Kept in Data\\SKSE\\Plugins\\DeepFit_Races.ini."));
			bool on = DeepFit::RaceMawsOn();
			if (ImGuiMCP::Checkbox(T("Use race defaults"), &on))
				DeepFit::SetRaceMawsOn(on);
			Help("Off: NPCs without a hand-picked maw get one picked at random (from the ticks on the \"Tongue, teeth & mouth look\" page), as before.");
			const auto sel = DeepFit::GetSelectedNpc();
			auto       races = DeepFit::GetRaceMaws();
			if (sel.ok && !sel.raceKey.empty() && std::none_of(races.begin(), races.end(), [&](const auto& r) { return r.key == sel.raceKey; })) {
				const std::string b = std::string(T("Add a default for")) + " " + (sel.race.empty() ? sel.raceKey : sel.race);
				if (ImGuiMCP::Button(b.c_str()))
					DeepFit::SetRaceMaw(sel.raceKey, sel.race, &sel.cur);
				Help("A race DeepFit has no default for (a modded race): starts from the selected NPC's current maw.");
			}
			static std::unordered_map<std::string, DeepFit::NpcMawChoice> eds;
			for (auto& r : races) {
				ImGuiMCP::PushID(r.key.c_str());
				const std::string title = r.label + (r.edited ? std::string(" *") : std::string());
				if (ImGuiMCP::CollapsingHeader((title + "###hdr").c_str())) {
					auto it = eds.find(r.key);
					if (it == eds.end())
						it = eds.emplace(r.key, r.c).first;
					auto& ed = it->second;
					bool  ch = MawEditor(ed);
					ch |= MawPresetRow(ed);
					if (ch)
						DeepFit::SetRaceMaw(r.key, r.label, &ed);
					if (r.edited && ImGuiMCP::Button(r.lore ? T("Back to the lore default") : T("Remove this race"))) {
						DeepFit::SetRaceMaw(r.key, "", nullptr);
						eds.erase(r.key);
					}
				} else
					eds.erase(r.key);   // (picked up again from the file when opened)
				ImGuiMCP::PopID();
			}
		}

		void __stdcall DrawTesting()
		{
			if (AdvancedHidden()) return;   // z79
			ImGuiMCP::TextWrapped("%s", T("A made-up schlong goes into the player's mouth, so you can tune the mouth and throat here without starting a scene. Not saved - switch it off when done. Needs a head built for DeepFit on the player."));
			auto& pv = DeepFit::GetPreview();
			Check("Show a test schlong in my mouth", &pv.on);
			if (pv.on) {
				Check("Show it", &pv.show);
				Help("A plain schlong is shown in his mouth where the test one is (only its thickness and depth - the shapes below are felt by the mouth and throat, not drawn).");
				Slider("Tip depth", &pv.depth, 0.5f, 30.0f, "%.1f units past the lips");
				{
					const auto ts = DeepFit::GetTngSizes();
					static const char* kSizes[] = { "XS", "S", "M", "L", "XL" };
					ImGuiMCP::Text("%s", T("Size:"));
					ImGuiMCP::SameLine();
					if (ImGuiMCP::RadioButton(T("Sliders"), pv.size < 0))
						pv.size = -1;
					ImGuiMCP::SameLine();
					if (ImGuiMCP::RadioButton(T("Mine (TNG)"), pv.size == 5)) {
						pv.size = 5;
						DeepFit::AskTng();
					}
					for (int i = 0; i < 5; ++i) {
						ImGuiMCP::SameLine();
						if (ImGuiMCP::RadioButton(kSizes[i], pv.size == i))
							pv.size = i;
					}
					Help("A plain schlong the size of one of TNG's size categories, or of the player's own TNG size. Each size uses your TNG size modifier for it - the multiplier set for that size in TNG's MCM (0.8 / 0.9 / 1.0 / 1.2 / 1.4 as TNG installs them); TNG's per-race multipliers are not included. Sliders: the height, width and shape below.");
					ImGuiMCP::TextDisabled("%s", T("Sizes follow your TNG size modifiers (TNG's MCM)."));
					if (pv.size == 5)
						ImGuiMCP::TextDisabled(T("Your TNG size: %s (x%.2f)%s"), ts.mine >= 0 ? kSizes[ts.mine] : "?", ts.scale[ts.mine >= 0 ? ts.mine : 2],
							ts.fromTng ? "" : T(" - TNG did not answer, M used"));
				}
				if (pv.size < 0) {
					Slider("Half its height", &pv.thick, 0.4f, 3.0f, "%.2f");
					Slider("Half its width", &pv.width, 0.4f, 3.5f, "%.2f");
					static const char* kShapes[] = { "Plain", "Horse (flare and medial ring)", "Knot", "Ridged", "Segmented", "Bump" };
					ImGuiMCP::Text("%s", T("Shape:"));
					for (int i = 0; i < 6; ++i) {
						if (i > 0)
							ImGuiMCP::SameLine();
						if (ImGuiMCP::RadioButton(T(kShapes[i]), pv.shape == i))
							pv.shape = i;
					}
					if (pv.shape == 5) {
						Slider("Bump along it", &pv.bumpAt, 0.0f, 1.0f, "%.2f (0 base, 1 tip)");
						Slider("Bump size", &pv.bumpSize, 0.1f, 1.5f, "x%.2f thicker");
					}
				}
				Check("Goes in and out", &pv.strokes);
				if (pv.strokes) {
					Slider("Stroke speed", &pv.speed, 0.1f, 3.0f, "%.2f a second");
					Slider("Stroke length", &pv.strokeLen, 0.05f, 0.8f, "%.2f of the depth");
				}
				Slider("Enters higher", &pv.up, -2.0f, 2.0f, "%.2f units");
				Slider("Enters to his right", &pv.side, -2.0f, 2.0f, "%.2f units");
				Slider("Tip up", &pv.pitch, -40.0f, 40.0f, "%.0f degrees");
				Slider("Tip to his right", &pv.yaw, -40.0f, 40.0f, "%.0f degrees");
				Help("Places and angles the test schlong in his mouth (negative = lower / to his left / tip down). The lips, cheeks and throat fit it where it is, the same as a real one.");
				if (ImGuiMCP::Button(T("Centre it"))) { pv.up = pv.side = pv.pitch = pv.yaw = 0.0f; }
				Check("Keep it in the middle of the open mouth", &pv.autoCentre);
				Help("The jaw opens downward, so the middle of his lips at rest ends up high in the open mouth: this lowers the test schlong by half of how far the jaw has dropped, keeping it in the middle of the opening. \"Enters higher\" moves it from there.");
				Slider("Tilt my head back", &pv.tilt, 0.0f, 45.0f, "%.0f degrees");
				Help("Tilts the player's head back (chin up) while testing, so the throat bulge is easier to see.");
			}

		}

		// 1.2.16z: in drop-downs by what each is for (it had grown into one long list)
		void __stdcall DrawInfo()
		{
			auto& c = Config::get();
			bool  ch = false;
			ImGuiMCP::TextWrapped("%s", T("Settings for every head. Each head's own settings are on the other pages, in its drop-down. Changes apply at once and are saved to DeepFit.ini."));
			ImGuiMCP::Spacing();
			if (ImGuiMCP::CollapsingHeader(T("General"), ImGuiMCP::ImGuiTreeNodeFlags_DefaultOpen)) {
				ch |= Check("Enabled", &c.enabled);
				bool women = !c.malesOnly;
				if (Check("Women's heads too", &women)) {
					c.malesOnly = !women;
					ch = true;
				}
				Help("Also fits women whose head is built for DeepFit (its mouth bones, weights and throat morphs) - High Poly Head's women with DeepFit's head - with their own settings: their head's drop-down at the bottom of each page. Off: only men's mouths.");
				ch |= Check("Only in OStim / SexLab scenes", &c.sceneOnly);
				Help("On: DeepFit only works on actors in an OStim or SexLab scene (and for a few seconds after, while the mouth closes) - nobody else is looked at, which keeps it light. Off: any mouth with a partner close by is fitted (other scene mods, the test page aside).");
				{   // 0.6.9q: the menu's language
					static std::vector<std::string> langs;
					static bool                     looked = false;
					const std::string               cur = c.language.empty() ? std::string(T("Automatic (the game's)")) : (c.language == "English" ? std::string("English") : c.language);
					ImGuiMCP::SetNextItemWidth(220.0f);
					if (ImGuiMCP::BeginCombo(T("Language"), cur.c_str())) {
						if (!looked) {
							looked = true;
							langs.clear();
							std::error_code ec;
							for (auto it = std::filesystem::directory_iterator("Data/SKSE/Plugins/DeepFit/Translations", ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
								if (it->is_regular_file(ec) && it->path().extension() == ".ini")
									langs.push_back(it->path().stem().string());
							std::sort(langs.begin(), langs.end());
						}
						auto pick = [&](const std::string& l) {
							c.language = l;
							c.save();
							g_trLoaded = false;   // read again with the new one, straight away
						};
						if (ImGuiMCP::Selectable(T("Automatic (the game's)"), c.language.empty()))
							pick("");
						if (ImGuiMCP::Selectable("English", c.language == "English"))
							pick("English");
						for (auto& l : langs)
							if (ImGuiMCP::Selectable(l.c_str(), c.language == l))
								pick(l);
						ImGuiMCP::EndCombo();
					} else
						looked = false;
					Help("The menu's language. Automatic: the game's own language (sLanguage in Skyrim.ini). English: always English. Or any translation in Data\\SKSE\\Plugins\\DeepFit\\Translations (Chinese.ini shows as Chinese) - add your own file there and it is listed. Changes at once.");
				}
				ch |= Check("Debug log", &c.debugLog);
				Help("Writes what DeepFit does to DeepFit.log (SKSE logs folder) - for finding problems.");
				ch |= Check("What each part takes (timing in the log)", &c.timingLog);
				// 1.2.17q: Compare - which setting makes his mouth work on you and not on an NPC
				ImGuiMCP::Spacing();
				ImGuiMCP::TextWrapped("%s", T("Compare with an NPC: start the NPC's scene, then press Compare. Every setting is written to DeepFit.log for you and him, and the ones that differ are given to him - all at first, then half at a time. Answer each step after watching his scene, until the one setting that makes the difference is found. He goes back to his own settings when you press Stop (nothing is saved)."));
				if (ImGuiMCP::Button(T("Compare")))
					DeepFit::CompareRequest(1);
				if (DeepFit::CompareActive()) {
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("Fixed")))
						DeepFit::CompareRequest(2);
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("Not fixed")))
						DeepFit::CompareRequest(3);
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("Stop")))
						DeepFit::CompareRequest(4);
				}
				if (const std::string st = DeepFit::CompareStatus(); !st.empty())
					ImGuiMCP::TextWrapped("%s", st.c_str());
				Help("Adds a few lines to DeepFit.log once a minute: how long each part of DeepFit's work took each frame (on average and in the slowest frame), how many mouths it fitted, and the setup it ran on. Costs next to nothing. Turn it on and send the log if DeepFit seems slow on your game - it shows which part to look at.");
				ImGuiMCP::Spacing();
			}
			if (ImGuiMCP::CollapsingHeader(T("While his mouth is full"), ImGuiMCP::ImGuiTreeNodeFlags_DefaultOpen)) {
				ch |= Check("Lips never lag into the shaft", &c.lipsNoClip);
				Help("The lips open to clear the shaft straight away (a thick part arriving on a fast stroke went through them while they eased); they still ease when closing in.");
				// z70: the lip ring is retired (it never fit any head as well as the lip bones and the shaft wrap) - no options for it

				ch |= Check("Lips feel the shaft", &c.lipLoop);
				Help("His real lips (as they are drawn, not the bones DeepFit moves) are read ten times a second while the shaft is in his mouth, and each lip - upper, lower and the corners - is nudged until it sits on the shaft (Lip margin + Stretch off it). Makes up for whatever his head's weighting and shapes do to his lips. Off: the lips are placed by their bones alone, as before.");
				if (c.lipLoop) {
					ch |= Slider("Lips feel the shaft: speed", &c.lipLoopGain, 0.05f, 1.0f, "%.2f");
					Help("How much of the gap (or the clip) each reading takes up. Higher settles faster; too high and the lips can wobble.");
				}
				ch |= Check("Hold his mouth while it is full", &c.holdMouth);
				Help("While the shaft is in, the scene's own mouth shapes (lip sync, a breath now and then) are held off his face, and the expressions that open the mouth (surprise, fear, shouting) are kept low - they moved his lips under DeepFit's fitting, and the lower lip went into the shaft. His eyes and brows still follow the scene's other expressions.");
				ImGuiMCP::Spacing();
			}
			if (ImGuiMCP::CollapsingHeader(T("Kind of scene (OStim)"))) {   // 1.2.16z
				ch |= Check("Follow the scene's kind", &c.sceneKinds);
				Help("OStim says what each scene is: deepthroating, a blowjob, or licking / rubbing on his face. DeepFit changes a little with it (below). SexLab scenes, and OStim scenes without one of these, are fitted as usual.");
				if (c.sceneKinds) {
					ch |= Slider("Deepthroating: throat bulge", &c.deepThroatK, 0.0f, 3.0f, "x%.2f");
					Help("In a deepthroating scene his throat swells this many times as much (1 = as in any other scene).");
					ch |= Slider("Licking: mouth opens", &c.lickOpenK, 0.0f, 2.0f, "x%.2f");
					Help("In a licking scene (or the schlong rubbed on his face) his mouth opens this many times as far for the same shaft at his lips - it is beside his mouth, not in it.");
				}
				ImGuiMCP::Spacing();
			}
			if (ImGuiMCP::CollapsingHeader(T("What DeepFit found"), ImGuiMCP::ImGuiTreeNodeFlags_DefaultOpen)) {
				{
					std::string race;
					float       ago = 0.0f;
					const std::string st = DeepFit::StatusText(&race, &ago);
					if (st.empty())
						ImGuiMCP::TextWrapped("%s", T("Nothing yet - it shows here once a shaft is in a fitted mouth."));
					else {
						ImGuiMCP::TextWrapped("%s", st.c_str());
						if (ago > 1.0f)
							ImGuiMCP::TextDisabled(T("(%.0f s ago)"), ago);
					}
					Help("How the last partner was read: a skeleton DeepFit knows, bones it guessed from their names (listed), or anything at his lips; and whether the shaft came from his mesh or was built round his bones. If a guessed one looks wrong, this is why.");
					if (!race.empty()) {
						float k = c.raceStrengthFor(race);
						char  lbl[160];
						std::snprintf(lbl, sizeof(lbl), "%s %s", T("Strength for"), race.c_str());
						if (ImGuiMCP::SliderFloat(lbl, &k, 0.2f, 2.0f, "x%.2f")) {
							c.setRaceStrength(race, k);
							ch = true;
						}
						Help("Scales how wide the mouth opens and how much the throat bulges for every partner of this race (1 = as the sliders below say). Saved per race in DeepFit.ini (RaceStrength).");
					}
					if (!c.raceStrength.empty()) {
						ImGuiMCP::TextDisabled("%s %s", T("Races set:"), c.raceStrength.c_str());
						ImGuiMCP::SameLine();
						if (ImGuiMCP::Button(T("Clear races"))) {
							c.clearRaces();
							ch = true;
						}
					}
				}

				ImGuiMCP::Spacing();
			}
			if (ImGuiMCP::CollapsingHeader(T("Reading his schlong"))) {
				ch |= Check("Guess unknown skeletons", &c.guessRigs);
				Help("A partner whose skeleton DeepFit does not know: his schlong bones are found from their names (Penis, Dick, Cock, Genital, Shaft, Knot, or the short \"XD 2\" style many rigs use).");
				ch |= Check("Read his schlong where PPA aims it", &c.readAfterPpa);
				Help("PPA bends his schlong into the mouth after the animation, later in the frame than DeepFit runs. On: DeepFit reads it as the last frame ended (where PPA put it, as you see it). Off: as the animation has it (before PPA's aim) - a scene where it is clearly in his mouth but the mouth does not open needs this on.");
				ch |= Check("Anything at his lips counts", &c.anyMeshAtLips);
				Help("Last resort for a partner where nothing is found at all: any part of his mesh that reaches the lips opens the mouth and fills the throat. Heavier, and his body near the face can be read too - leave it off unless you need it.");
				ch |= Slider("Shaft thickness when read from his bones", &c.boneShaftThick, 0.0f, 12.0f, c.boneShaftThick > 0.1f ? "%.1f units" : "as read");   // 1.2.16c
				Help("When a partner's schlong mesh reads wrong (the log says \"the mesh reads wrong here, the bones are used\"), DeepFit builds the shaft round his bones at the thickness it measured. Set this to use your own thickness instead - for a big schlong addon whose mesh is not read. Partners whose mesh reads fine are not changed. 0 = as read.");
				if (DeepFit::AnatomicaFound()) {
					ImGuiMCP::TextWrapped("%s", T("Anatomica is installed: it tells DeepFit each schlong's shape (its compatibility files, menu choices and More Nasty Critters), so DeepFit's own detection stays off and the two never disagree."));
				} else {
					ch |= Check("Find each schlong's shape", &c.detectShapes);
					Help("Without Anatomica, DeepFit finds the partner's schlong shape itself: a keyword on the schlong (DeepFit_Shape_Flared / _Knotted / _Ridged / _Segmented / _Tentacle / _Plain, or Anatomica's Anatomica_Shape_ ones), its name (horse, canine, knot, argonian, ...), then his race. What it found shows under \"What DeepFit found\".");
				}

				ImGuiMCP::Spacing();
			}
			if (ImGuiMCP::CollapsingHeader(T("Heads"))) {
				{
					const std::string mine = DeepFit::PlayerHeadText();
					if (!mine.empty())
						ImGuiMCP::TextWrapped("%s", mine.c_str());
					auto& heads = Heads::All();
					if (heads.empty())
						ImGuiMCP::TextDisabled("%s", T("No head profiles - every head uses DeepFit's own bones and the settings above."));
					// 1.2.5: in folders like the settings pages - DeepFit's own heads by kind, then the custom heads by type and mod
					// (a load order can have dozens of found copies), each sorted by name
					auto line = [](const HeadProfile& h) {
						std::string who;
						for (auto& r : h.races) who += (who.empty() ? "" : ", ") + r;
						for (auto& m : h.meshes) who += (who.empty() ? "" : ", ") + m;
						ImGuiMCP::BulletText("%s - %s (%zu %s)", h.name.c_str(), who.empty() ? "-" : who.c_str(), h.bones.size(), T("bones set"));
					};
					auto byName = [&](std::vector<std::size_t>& v) {
						std::sort(v.begin(), v.end(), [&](std::size_t a, std::size_t b) { return heads[a].name < heads[b].name; });
					};
					int fi = 0;
					for (const auto& group : Heads::Groups()) {
						std::vector<std::size_t> in;
						for (std::size_t i = 0; i < heads.size(); ++i)
							if (!heads[i].hidden && heads[i].group == group)
								in.push_back(i);
						if (in.empty())
							continue;
						const std::string gl = std::string(T(group.c_str())) + " (" + std::to_string(in.size()) + ")###hlist" + std::to_string(fi++);
						if (!ImGuiMCP::TreeNode(gl.c_str()))
							continue;
						if (group != Heads::kGroupCustom && group != Heads::kGroupCopies) {
							byName(in);
							for (auto i : in) line(heads[i]);
						} else {
							std::map<std::string, std::map<std::string, std::vector<std::size_t>>> tree;
							for (auto i : in)
								tree[heads[i].type.empty() ? std::string("Other") : heads[i].type][heads[i].source.empty() ? std::string("Added by hand") : heads[i].source].push_back(i);
							for (auto& [type, bySrc] : tree) {
								std::size_t n = 0;
								for (auto& [src, v] : bySrc) n += v.size();
								const std::string tl = std::string(T(type.c_str())) + " (" + std::to_string(n) + ")###hlt" + std::to_string(fi++);
								if (!ImGuiMCP::TreeNode(tl.c_str()))
									continue;
								for (auto& [src, v] : bySrc) {
									const std::string sl = src + " (" + std::to_string(v.size()) + ")###hls" + std::to_string(fi++);
									if (!ImGuiMCP::TreeNode(sl.c_str()))
										continue;
									byName(v);
									for (auto i : v) line(heads[i]);
									ImGuiMCP::TreePop();
								}
								ImGuiMCP::TreePop();
							}
						}
						ImGuiMCP::TreePop();
					}
					if (ImGuiMCP::Button(T("Reload head files")))
						DeepFit::RequestHeadReload();
					ImGuiMCP::SameLine();
					if (ImGuiMCP::Button(T("Refresh my head")))
						DeepFit::RequestPlayerRefresh();
					Help("After changing race or head (RaceMenu): DeepFit lets go of your old head and finds your new one's bones, head profile and teeth again at once - no scene needed.");
					{   // 1.2.16c: the files DeepFit made while playing (beards, guards, lip / corner shapes) - asked twice
						static bool        ask = false;
						static std::string done;
						if (!ask) {
							if (ImGuiMCP::Button(T("Remove the files DeepFit made")))
								ask = true;
						} else {
							ImGuiMCP::TextColored(ImGuiMCP::ImVec4{ 1.0f, 0.6f, 0.3f, 1.0f }, "%s", T("Remove them?"));
							ImGuiMCP::SameLine();
							if (ImGuiMCP::SmallButton(T("Yes, remove"))) {
								done = std::to_string(DeepFit::RemoveMadeFiles()) + " " + T("removed - restart the game; DeepFit makes them again as faces are seen.");
								ask = false;
							}
							ImGuiMCP::SameLine();
							if (ImGuiMCP::SmallButton(T("Cancel")))
								ask = false;
						}
						if (!done.empty())
							ImGuiMCP::TextWrapped("%s", done.c_str());
						Help("The files DeepFit writes while you play (in MO2: your overwrite folder) - beards' expression files, face-part guards, the lip and corner shapes made for each head, and the lists naming them. Use it before uninstalling DeepFit, or as a reset if beards or face parts behave oddly. They are made again as characters are seen in scenes. Added head copies and their settings are kept. Missing files are also tidied out of the lists by themselves at each game start.");
					}
					Help("Each head DeepFit fits can have a profile: a file in Data\\SKSE\\Plugins\\DeepFit\\Heads. It names the races (or head meshes) it is for, the head's bones and which way each pushes, and keeps that head's own settings (the drop-downs at the bottom of each page). To add a head, copy one of the files, change it and press Reload - nothing needs compiling. Heads without a profile use the settings above.");
				}

				ImGuiMCP::Spacing();
			}
			if (ImGuiMCP::CollapsingHeader(T("Presets"))) {
				{   // 0.6.9q: for any head - the men's (human) or a head profile (the women's heads among them)
					static int pick = -1;
					auto&      heads = Heads::All();
					if (pick >= static_cast<int>(heads.size()) || (pick >= 0 && heads[pick].hidden))
						pick = -1;
					auto label = [&](int i) {
						if (i < 0)
							return std::string(T("No-profile fallback (men)"));
						const auto& h = heads[i];
						return h.name + (h.sex == 1 ? std::string(T(" (women)")) : h.sex == -1 ? std::string(T(" (men and women)")) : std::string());
					};
					const std::string curLabel = label(pick);
					ImGuiMCP::SetNextItemWidth(260.0f);
					if (ImGuiMCP::BeginCombo(T("Head"), curLabel.c_str())) {
						for (int i = -1; i < static_cast<int>(heads.size()); ++i) {
							if (i >= 0 && heads[i].hidden)
								continue;
							const std::string l = label(i) + "##ph" + std::to_string(i);
							if (ImGuiMCP::Selectable(l.c_str(), pick == i))
								pick = i;
						}
						ImGuiMCP::EndCombo();
					}
					Help("Which head the presets below are for: the men's (human) heads, or one of the head profiles - the women's heads and the beast races. Default is that head's own defaults (as shipped); Subtle and Extreme the same steps softer and stronger.");
					if (pick < 0) {
						if (PresetsFor(c, false))
							ch = true;
					} else {
						auto& h = heads[pick];
						ImGuiMCP::PushID(2000 + pick);
						if (PresetsFor(h.cfg, h.sex == 1))
							h.cfg.save();
						ImGuiMCP::PopID();
					}
				}
				ImGuiMCP::Spacing();
			}
			if (ImGuiMCP::CollapsingHeader(T("Performance"))) {
				ch |= Slider("Fit every frame within", &c.farUpdate, 0.0f, 8000.0f, "%.0f units");
				Help("Men further than this from the camera (not you) are fitted ten times a second instead of every frame - their mouths are too small on screen to tell. 0 = everyone every frame. 2000 is about 28 metres.");
				ch |= Slider("Partners counted within", &c.maxPartnerDistance, 50.0f, 1000.0f, "%.0f units");   // 1.2.16 (MaxPartnerDistance)
				Help("How far a partner's pelvis may be from his head and still count (his schlong is read). Bigger only for very large partners.");
				{   // 1.2.16 (MorphLerpMs - a whole number)
					float ms = static_cast<float>(c.morphLerpMs);
					if (Slider("Face shape blend time", &ms, 0.0f, 200.0f, "%.0f ms")) {
						c.morphLerpMs = static_cast<int>(std::lround(ms));
						ch = true;
					}
				}
				Help("How long MFEE blends each change of his mouth's shapes. Higher = smoother but a little behind.");
				ch |= Check("Rigged faces: DeepFit moves the mouth itself (not MFEE)", &c.ownShapes);
				Help("Faces without mouth bones of their own (the game's heads, COR): DeepFit puts their mouth shapes on itself, in the face's own update, after the game and MFEE have drawn the face - nothing can overwrite them before it is drawn, and they change the same frame. Other mods' expressions still show under them. Off: MFEE moves them, as before. A face with a beard that follows the mouth stays with MFEE for now.");
				ch |= Check("Send the mouth's shapes straight to MFEE", &c.mfeeDirect);
				Help("Hands each shape to MFEE the moment DeepFit works it out, instead of queuing it through Papyrus (the game's script machine, often busy - the jaw opened a moment after the lips had moved for it, and the lower lip clipped into the shaft). Off: through Papyrus, as before. Needs a restart to change back once it has been used.");

				ImGuiMCP::Spacing();
			}
			if (ImGuiMCP::CollapsingHeader(T("For other mods"))) {
				ImGuiMCP::TextWrapped("%s", T("Other mods can switch Mega mouth with a mod event: SendModEvent(\"DeepFit_MegaMouth\", \"\", 1.0) on, 0.0 off, -1.0 back to the setting here. \"DeepFit_Mouth\" the same for DeepFit opening the mouth at all."));
				ImGuiMCP::Spacing();
			}
			ImGuiMCP::Separator();
			if (ImGuiMCP::Button(T("Reset to defaults")))
				c.resetDefaults();
			Help("Every setting on this page back to as installed (your Mega mouth key and the debug log stay). Each slider's default sits in the middle of its range.");
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button(T("Reset women's heads to defaults")))
				Config::female().resetDefaults();
			if (ch)
				c.save();
		}
	}

	void Register()
	{
		if (!SKSEMenuFramework::IsInstalled()) {
			logs::info("DeepFit: SKSE Menu Framework not found - settings in DeepFit.ini");
			return;
		}
		// 0.4.4: a page each, in this order
		SKSEMenuFramework::SetSection("DeepFit");
		SKSEMenuFramework::AddSectionItem("Quick Tuning", DrawSimple);   // z79: first - one set of sliders for every head (z87: was "Simple")
		SKSEMenuFramework::AddSectionItem("Search", DrawSearch);   // z69
		SKSEMenuFramework::AddSectionItem("Lips", DrawLips);
		SKSEMenuFramework::AddSectionItem("Mouth", DrawMouthPage);
		SKSEMenuFramework::AddSectionItem("Tongue, teeth & mouth look", DrawMawColour);   // 0.6.5 (1.2.16c: was "Mouth colour", last but a few - moved up and named for what is on it)
		SKSEMenuFramework::AddSectionItem("Schlong shaping", DrawShaping);   // 1.2.16
		SKSEMenuFramework::AddSectionItem("Face", DrawFace);
		SKSEMenuFramework::AddSectionItem("Throat", DrawThroat);
		SKSEMenuFramework::AddSectionItem("Beards", DrawBeards);   // 0.5.0
		SKSEMenuFramework::AddSectionItem("Sounds", DrawSounds);
		SKSEMenuFramework::AddSectionItem("Integrations", DrawIntegrations);   // 0.6.9i
		SKSEMenuFramework::AddSectionItem("Selected NPC", DrawSelectedNpc);   // 0.6.9k
		SKSEMenuFramework::AddSectionItem("Race defaults", DrawRaceMaws);   // 0.6.9k
		SKSEMenuFramework::AddSectionItem("Testing", DrawTesting);
		SKSEMenuFramework::AddSectionItem("Info", DrawInfo);
		SKSEMenuFramework::AddSectionItem("Calibrate", DrawCalibrate);   // 1.2.15 (z99l: last - only for a head whose mouth is out of proportion)
		logs::info("DeepFit: settings pages added to the SKSE Menu Framework");
	}
}
