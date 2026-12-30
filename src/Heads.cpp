#include <sstream>
#include "Heads.h"
#include "DeepFit.h"
#include <filesystem>
#include <mutex>
#include <map>
#include <array>
#include <set>
#include <atomic>
#include <fstream>

namespace
{
	std::vector<HeadProfile> g_heads;
	int                      g_gen = 0;
	std::mutex               g_seenLock;   // 1.2.1
	std::set<std::string>    g_seen;       // 1.2.1: face meshes DeepFit has looked at (lower case, '\\' separators)
	// 1.2.4: High Poly Head copies - the kinds DeepFit has a rig for, and what a scan found (face mesh -> kind, -1 none)
	std::vector<HphRigKind>    g_hphKinds;
	std::mutex                 g_hphLock;
	std::map<std::string, int> g_hphFound;
	int                        g_hphGen = 0;
	std::atomic<std::uint32_t> g_npcChg{ 1 }, g_headChg{ 1 };   // 1.2.7: characters' own settings / head settings changed

	std::string trim(const std::string& s)
	{
		auto a = s.find_first_not_of(" \t\r\n");
		auto b = s.find_last_not_of(" \t\r\n");
		return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
	}
	std::string lower(std::string s)
	{
		for (auto& c : s)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return s;
	}
	std::vector<std::string> list(const std::string& v)
	{
		std::vector<std::string> out;
		std::stringstream        ss(v);
		std::string              item;
		while (std::getline(ss, item, ',')) {
			item = lower(trim(item));
			if (!item.empty())
				out.push_back(item);
		}
		return out;
	}
	std::string fileName(std::string p)
	{
		for (auto& c : p)
			if (c == '/')
				c = '\\';
		auto s = p.find_last_of('\\');
		return lower(s == std::string::npos ? p : p.substr(s + 1));
	}

	// [Head] Name / Races / HeadMeshes / Sex, [Bones] "Bone Name = Kind, x, y, z"; the settings (any section, usually
	// [Settings]) are read by Config::loadFile
	bool readProfile(const std::filesystem::path& path, HeadProfile& h)
	{
		std::ifstream f(path);
		if (!f)
			return false;
		h.file = path.string();
		h.name = path.stem().string();
		std::string line, section;
		while (std::getline(f, line)) {
			auto hash = line.find_first_of(";#");
			if (hash != std::string::npos)
				line = line.substr(0, hash);
			line = trim(line);
			if (line.empty())
				continue;
			if (line.front() == '[' && line.back() == ']') {
				section = lower(trim(line.substr(1, line.size() - 2)));
				continue;
			}
			auto eq = line.find('=');
			if (eq == std::string::npos)
				continue;
			const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
			if (section == "head") {
				const std::string lk = lower(k);
				if (lk == "name")
					h.name = v;
				else if (lk == "races")
					h.races = list(v);
				else if (lk == "headmeshes")
					h.meshes = list(v);
				else if (lk == "jawdrop") {   // 0.4.6
					try { h.jawDrop = std::stof(v); } catch (...) {}
				} else if (lk == "jawphoneme") {   // 0.4.5
					static const char* kPh[] = { "aah", "bigaah", "bmp", "chjsh", "dst", "eee", "eh", "fv", "i", "k", "n", "oh", "oohq", "r", "th", "w" };
					const std::string ph = lower(v);
					for (int i = 0; i < 16; ++i)
						if (ph == kPh[i])
							h.jawPhoneme = i;
				} else if (lk == "jawbone") {   // 0.5.5
					h.jawBone = v;
				} else if (lk == "jawbonedeg") {
					try { h.jawBoneDeg = std::stof(v); } catch (...) {}
				} else if (lk == "upperlipat" || lk == "lowerlipat") {
					float*            dst = lk == "upperlipat" ? h.upperLipAt : h.lowerLipAt;
					std::stringstream ss(v);
					std::string       part;
					int               n = 0;
					while (n < 3 && std::getline(ss, part, ','))
						try { dst[n++] = std::stof(trim(part)); } catch (...) {}
					if (n == 3 && lk == "lowerlipat")
						h.hasLips = true;
				} else if (lk == "group") {   // 1.2.1
					h.group = v;
				} else if (lk == "custom") {   // 1.2.1
					const std::string s = lower(v);
					h.custom = s == "1" || s == "true" || s == "yes";
				} else if (lk == "headtri") {   // 1.2.4
					h.headTri = v;
				} else if (lk == "rigtri") {
					h.rigTri = v;
				} else if (lk == "settingsfrom") {   // 1.2.4
					h.settingsFrom = v;
				} else if (lk == "type") {
					h.type = v;
				} else if (lk == "ownshaping") {   // 1.2.16
					const std::string fv = lower(v);
					h.ownShaping = fv == "1" || fv == "true" || fv == "yes";
				} else if (lk == "locked") {   // 1.2.16
					const std::string fv = lower(v);
					h.locked = fv == "1" || fv == "true" || fv == "yes";
				} else if (lk == "followgroup") {   // 1.2.15
					const std::string fv = lower(v);
					h.followGroup = fv == "1" || fv == "true" || fv == "yes";
				} else if (lk == "source") {
					h.source = v;
				} else if (lk == "auto") {
					const std::string sv = lower(v);
					h.autoAdded = sv == "1" || sv == "true" || sv == "yes";
				} else if (lk == "hidden") {   // 0.5.7
					const std::string s = lower(v);
					h.hidden = s == "1" || s == "true" || s == "yes";
				} else if (lk == "sex") {
					const std::string s = lower(v);
					h.sex = s == "female" ? 1 : (s == "any" || s == "both") ? -1 : 0;
				}
			} else if (section == "rig") {   // 1.1
				if (lower(k) == "units") {
					try { h.rigUnits = std::max(0.5f, std::stof(v)); } catch (...) {}
					continue;
				}
				RigBone b;
				b.name = k;
				std::stringstream ss(v);
				std::string       part;
				int               n = 0;
				while (n < 3 && std::getline(ss, part, ','))
					try { b.at[n++] = std::stof(trim(part)); } catch (...) {}
				if (n == 3)
					h.rig.push_back(b);
			} else if (section == "bones") {
				HeadBone b;
				b.name = k;
				std::stringstream ss(v);
				std::string       part;
				std::vector<std::string> parts;
				while (std::getline(ss, part, ','))
					parts.push_back(trim(part));
				if (parts.size() < 4)
					continue;
				b.kind = parts[0];
				try {
					b.x = std::stof(parts[1]);
					b.y = std::stof(parts[2]);
					b.z = std::stof(parts[3]);
				} catch (...) {
					continue;
				}
				h.bones.push_back(b);
			}
		}
		return true;
	}
}

namespace Heads
{
	namespace { void loadHphKinds(); }   // 1.2.4 (below)

	const char* Dir() { return "Data/SKSE/Plugins/DeepFit/Heads"; }

	std::vector<HeadProfile>& All() { return g_heads; }
	int                       Generation() { return g_gen; }

	void Load()
	{
		std::vector<HeadProfile> heads;
		std::error_code          ec;
		if (std::filesystem::is_directory(Dir(), ec)) {
			std::vector<std::filesystem::path> files;
			for (auto& e : std::filesystem::directory_iterator(Dir(), ec))
				if (e.is_regular_file() && lower(e.path().extension().string()) == ".ini")
					files.push_back(e.path());
			std::sort(files.begin(), files.end());
			for (auto& p : files) {
				HeadProfile h;
				if (!readProfile(p, h))
					continue;
				// 1.2.16c: never a child's head - a copy added before this check (its file, name, meshes or rig in a
				// "child" folder) is not loaded, and no head takes a race named "child"
				{
					// 1.2.17d: judged by the game's own data only - the races the head is for. (1.2.16c also refused any profile whose file,
					// head name, meshes or rig said "child": "Children of the Hist / the Ash" heads - adult heads, named after their
					// mod - were found at every start, never loaded, and added again: "Custom - Children of the Hist - ... 44.ini".
					// A mod's or folder's name is not ours to judge by.) A race named for children ("ChildRace", not "Children of
					// ...") is taken off; a custom head left with no race is not used
					auto childRace = [](const std::string& r) { const std::string x = lower(r); return x.find("child") != std::string::npos && x.find("children") == std::string::npos; };
					const bool had = !h.races.empty();
					std::erase_if(h.races, childRace);
					if (h.custom && had && h.races.empty()) {
						static std::set<std::string> toldChild;   // z69: once a game
						if (toldChild.insert(p.filename().string()).second)
							logs::info("DeepFit: head profile {} is only for children's races - not used", p.filename().string());
						continue;
					}
				}
				// its settings: the main set (or the women's, for a woman's head), then its own per-head ones over it
				h.cfg = h.sex == 1 ? Config::female() : Config::get();
				h.cfg.isFemale = false;
				h.cfg.ownFile = h.file;
				h.cfg.loadFile(h.file, true);
				// 1.2.1: its folder in the menu - as the file says, or from its name
				if (h.custom)
					h.group = h.rigTri.empty() ? Heads::kGroupCustom : Heads::kGroupCopies;   // 1.2.5: copies in a folder of their own
				else if (h.group.empty()) {
					const std::string n = lower(h.name + " " + p.filename().string());
					h.group = n.find("high poly head") != std::string::npos ? Heads::kGroupHPH :
					          n.find("vanilla") != std::string::npos        ? Heads::kGroupGame :
					                                                          Heads::kGroupOther;
				}
				logs::info("DeepFit: head profile \"{}\" ({} races, {} head meshes, {} bones) from {}", h.name, h.races.size(), h.meshes.size(), h.bones.size(),
					p.filename().string());
				heads.push_back(std::move(h));
			}
		}
		g_heads = std::move(heads);
		++g_gen;
		if (g_hphKinds.empty())   // 1.2.4 (read once - the menu reads them every frame, so never swapped under it)
			loadHphKinds();
	}

	int Find(const std::string& raceEditorID, const std::string& headMesh, bool female)
	{
		const std::string race = lower(raceEditorID), mesh = fileName(headMesh);
		// 1.1: a HeadMeshes entry with a folder in it ("character assets\malehead.nif") matches the end of the mesh's path -
		// and wins over a bare file name, so the game's own malehead.nif and High Poly Head's are told apart
		{
			std::string path = lower(headMesh);
			for (auto& c : path)
				if (c == '/')
					c = '\\';
			// 1.2.4: a profile a mod ships for the head wins over one added in the menu or by DeepFit (a supported head copy's
			// rig) - the custom ones only when no other names the head's folder
			for (int pass = 0; pass < 2; ++pass)
			for (int i = 0; i < static_cast<int>(g_heads.size()); ++i) {
				const auto& h = g_heads[i];
				if (h.custom != (pass == 1))
					continue;
				if (h.sex != -1 && h.sex != (female ? 1 : 0))
					continue;
				for (auto m : h.meshes) {
					for (auto& c : m)
						if (c == '/')
							c = '\\';
					if (m.find('\\') == std::string::npos || m.size() > path.size())
						continue;
					if (path.compare(path.size() - m.size(), m.size(), m) == 0 && (path.size() == m.size() || path[path.size() - m.size() - 1] == '\\'))
						return i;
				}
			}
		}
		int               byRace = -1;
		for (int i = 0; i < static_cast<int>(g_heads.size()); ++i) {
			const auto& h = g_heads[i];
			if (h.sex != -1 && h.sex != (female ? 1 : 0))
				continue;
			// 1.2.6: a custom head (added in the menu or found as a supported copy) is only ever for its own mesh (matched
			// above) - never by its file name or its races: a copy's races took High Poly Head's own man (Hroldar - no
			// profile of his own then) onto a woman's rig, and his real mouth bones fought it every frame (his mouth flickered)
			if (h.custom)
				continue;
			// a head mesh named in the profile wins (custom races that use that head), then the race
			if (!mesh.empty() && std::find(h.meshes.begin(), h.meshes.end(), mesh) != h.meshes.end())
				return i;
			if (byRace < 0 && !race.empty() && (std::find(h.races.begin(), h.races.end(), race) != h.races.end() ||
			                                       std::find(h.races.begin(), h.races.end(), "*") != h.races.end()))
				byRace = i;
		}
		return byRace;
	}

	void SyncAll()
	{
		++g_headChg;   // 1.2.7: characters' own settings are built again over them
		for (auto& h : g_heads) {
			const auto mine = h.cfg.keyValues(true);
			const std::string file = h.cfg.ownFile;
			h.cfg = h.sex == 1 ? Config::female() : Config::get();
			h.cfg.isFemale = false;
			h.cfg.ownFile = file;
			for (auto& [k, v] : mine)
				h.cfg.applyKey(k, v);
		}
	}
	// 1.2.1 ---------------------------------------------------------------------------------------------------------------
	namespace
	{
		std::string normPath(std::string p)
		{
			p = lower(trim(p));
			for (auto& c : p)
				if (c == '/')
					c = '\\';
			if (p.rfind("meshes\\", 0) == 0)
				p = p.substr(7);
			return p;
		}
		// does a profile already cover this head? (a custom one by its mesh; an official one by a mesh with a folder in it,
		// or by its bare file name when every race of the head is one of the profile's)
		// 1.2.4: 2 = a custom profile or one naming its folder covers it; 1 = only an official one by its bare file name
		// (High Poly Head's "femalehead.nif" - another mod's copy of it in another folder counts); 0 = none
		int coverLevel(const std::string& path, const std::vector<std::string>& races, int sex)
		{
			const std::string name = fileName(path);
			int               level = 0;
			for (const auto& h : g_heads) {
				if (h.sex != -1 && sex != -1 && h.sex != sex)
					continue;
				for (auto m : h.meshes) {
					for (auto& c : m)
						if (c == '/')
							c = '\\';
					const bool folder = m.find('\\') != std::string::npos;
					const bool hit = folder ? (m.size() <= path.size() && path.compare(path.size() - m.size(), m.size(), m) == 0) : m == name;
					if (!hit)
						continue;
					if (h.custom || folder)
						return 2;
					// 1.2.5: High Poly Head's own heads (its KL folder) are taken by DeepFit's profile whatever races a race
					// mod added to their race list (at the game DeepFit finds them by the mesh anyway) - they showed in the
					// finder as having no profile
					if (path.rfind("kl\\high poly head\\", 0) == 0)
						return 2;
					const bool any = std::find(h.races.begin(), h.races.end(), "*") != h.races.end();
					if (any || std::all_of(races.begin(), races.end(), [&](const std::string& r) { return std::find(h.races.begin(), h.races.end(), r) != h.races.end(); }))
						level = 1;
				}
			}
			return level;
		}
		// 1.2.4: the mod a head part comes from - the plugin that first has it, without its extension
		std::string sourceOf(RE::BGSHeadPart* hp)
		{
			auto* f = hp ? hp->GetFile(0) : nullptr;
			std::string n = f ? std::string(f->GetFilename()) : std::string();
			if (auto dot = n.find_last_of('.'); dot != std::string::npos)
				n = n.substr(0, dot);
			return n.empty() ? std::string("Unknown mod") : n;
		}
		// 1.2.4: a custom head's kind, for its menu folder (a High Poly Head copy says so itself)
		std::string typeGuess(const std::string& mesh)
		{
			const std::string m = lower(mesh);
			if (m.find("ube") != std::string::npos)
				return "UBE";
			if (m.find("hph") != std::string::npos || m.find("high poly") != std::string::npos)
				return "High Poly Head";
			if (m.find("3ba") != std::string::npos || m.find("cbbe") != std::string::npos)
				return "CBBE / 3BA";
			if (m.find("himbo") != std::string::npos)
				return "HIMBO";
			return "Other";
		}
		// 1.2.4: a face head part's expression .tri (what MFEE's lines name - not its race or chargen one)
		std::string exprTri(RE::BGSHeadPart* hp)
		{
			const char* t = hp->morphs[RE::BGSHeadPart::MorphIndex::kDefaultMorph].GetModel();
			if (t && *t)
				return t;
			for (auto mi : { RE::BGSHeadPart::MorphIndex::kRaceMorph, RE::BGSHeadPart::MorphIndex::kChargenMorph })
				if (const char* o = hp->morphs[mi].GetModel(); o && *o)
					return o;
			return {};
		}
		// a .ini's sections as written (for copying a template's [Bones] / [Rig], a profile's [Settings])
		std::string sectionText(const std::string& file, const std::string& section)
		{
			std::ifstream f(file);
			std::string   line, out;
			bool          in = false;
			while (std::getline(f, line)) {
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				const std::string t = trim(line);
				if (!t.empty() && t.front() == '[' && t.back() == ']') {
					in = lower(trim(t.substr(1, t.size() - 2))) == lower(section);
					continue;
				}
				if (in)
					out += line + "\n";
			}
			return out;
		}
		// 1.2.12: a section of a .ini put back with other text (its other sections, and any lines before the first, kept)
		bool sectionReplace(const std::string& file, const std::string& section, const std::string& text)
		{
			std::vector<std::string> lines;
			{
				std::ifstream f(file);
				if (!f)
					return false;
				std::string line;
				while (std::getline(f, line)) {
					if (!line.empty() && line.back() == '\r')
						line.pop_back();
					lines.push_back(line);
				}
			}
			std::string out;
			bool        in = false, done = false;
			for (auto& line : lines) {
				const std::string t = trim(line);
				if (!t.empty() && t.front() == '[' && t.back() == ']') {
					in = lower(trim(t.substr(1, t.size() - 2))) == lower(section);
					out += line + "\n";
					if (in) {
						out += text;
						if (!text.empty() && text.back() != '\n') out += "\n";
						done = true;
					}
					continue;
				}
				if (!in)
					out += line + "\n";
			}
			if (!done)
				return false;
			std::ofstream f(file, std::ios::trunc);
			return static_cast<bool>(f << out);
		}
		constexpr const char* kHphIni = "Data\\SKSE\\Plugins\\MuFacialExpressionExtended\\DeepFit_HPHCopies.ini";
		// z99z: does another MFEE file (not DeepFit_HPHCopies.ini) already hand this rig .tri to this head .tri?
		bool mfeeHasLine(const std::string& baseTri, const std::string& rigTri)
		{
			const std::string kb = normPath(baseTri), kr = normPath(rigTri);
			std::error_code   ec;
			const std::filesystem::path dir = std::filesystem::path(kHphIni).parent_path();
			if (!std::filesystem::is_directory(dir, ec))
				return false;
			for (auto& e : std::filesystem::directory_iterator(dir, ec)) {
				if (!e.is_regular_file() || lower(e.path().extension().string()) != ".ini" || lower(e.path().filename().string()) == "deepfit_hphcopies.ini")
					continue;
				std::ifstream in(e.path());
				std::string   line;
				while (std::getline(in, line)) {
					if (auto hash = line.find_first_of(";#"); hash != std::string::npos)
						line = line.substr(0, hash);
					const auto eq = line.find('='), comma = line.find(',');
					if (eq == std::string::npos || comma == std::string::npos || comma < eq)
						continue;
					if (normPath(line.substr(eq + 1, comma - eq - 1)) == kb && normPath(line.substr(comma + 1)) == kr)
						return true;
				}
			}
			return false;
		}
		// its MFEE line put in (or taken out) - the rig .tri handed to the copy's own .tri (MFEE reads it at the game's start)
		bool hphIniLine(const std::string& baseTri, const std::string& rigTri, bool want)
		{
			std::vector<std::string> lines;
			{
				std::ifstream in(kHphIni);
				std::string   line;
				while (std::getline(in, line)) {
					if (!line.empty() && line.back() == '\r')
						line.pop_back();
					lines.push_back(line);
				}
			}
			const std::string key = normPath(baseTri);
			bool              has = false, changed = false;
			for (auto it = lines.begin(); it != lines.end();) {
				const auto eq = it->find('='), comma = it->find(',');
				const bool ours = eq != std::string::npos && comma != std::string::npos && comma > eq && normPath(it->substr(eq + 1, comma - eq - 1)) == key;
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
					lines.push_back("; DeepFit 1.2.4: High Poly Head copies without the mouth bones - their DeepFit rig .tri (written by DeepFit's menu)");
				lines.push_back("ExtensionFile = " + baseTri + ", " + rigTri);
				changed = true;
			}
			if (!changed)
				return true;
			std::error_code ec;
			std::filesystem::create_directories(std::filesystem::path(kHphIni).parent_path(), ec);
			std::ofstream out(kHphIni, std::ios::binary | std::ios::trunc);
			if (!out)
				return false;
			for (auto& l : lines)
				out << l << "\r\n";
			return true;
		}
		void loadHphKinds()
		{
			std::vector<HphRigKind> kinds;
			std::error_code         ec;
			if (std::filesystem::is_directory(Heads::HphDir(), ec))
				for (auto& e : std::filesystem::directory_iterator(Heads::HphDir(), ec)) {
					if (!e.is_regular_file() || lower(e.path().extension().string()) != ".ini")
						continue;
					HphRigKind k;
					k.file = e.path().string();
					k.name = e.path().stem().string();
					std::ifstream f(e.path());
					std::string   line, section;
					while (std::getline(f, line)) {
						if (auto hash = line.find_first_of(";#"); hash != std::string::npos)
							line = line.substr(0, hash);
						line = trim(line);
						if (line.empty())
							continue;
						if (line.front() == '[' && line.back() == ']') {
							section = lower(trim(line.substr(1, line.size() - 2)));
							continue;
						}
						const auto eq = line.find('=');
						if (eq == std::string::npos)
							continue;
						const std::string key = trim(line.substr(0, eq)), lk = lower(key), v = trim(line.substr(eq + 1));
						if (section == "template") {
							if (lk == "name")
								k.name = v;
							else if (lk == "tri")
								k.tri = v;
							else if (lk == "settings")
								k.settingsFrom = v;
							else if (lk == "jawdrop")
								k.jawDrop = v;
							else if (lk == "type")
								k.type = v;
							else if (lk == "sex")
								k.sex = lower(v) == "female" ? 1 : 0;
							else if (lk == "transfer") {   // 1.2.11
								k.tri = v;
								k.transfer = true;
							} else if (lk == "verts") {
								k.verts = std::atoi(v.c_str());
								std::stringstream ss(v);   // (COTR: and any more after a comma)
								std::string       part;
								bool              first = true;
								while (std::getline(ss, part, ',')) {
									if (!first) if (const int n2 = std::atoi(trim(part).c_str()); n2 > 0) k.vertsAlt.push_back(n2);
									first = false;
								}
							}
							else if (lk == "headtri")   // z99z
								k.gameTri = v;
							else if (lk == "size") {
								std::stringstream ss(v);
								std::string       part;
								for (int q = 0; q < 3 && std::getline(ss, part, ','); ++q)
									k.size[q] = static_cast<float>(std::atof(trim(part).c_str()));
							} else if (lk == "jawguide")
								k.feature = v;
							else if (lk == "lips") {   // 1.2.12
								std::stringstream ss(v);
								std::string       part;
								while (std::getline(ss, part, ','))
									k.lips.push_back(static_cast<float>(std::atof(trim(part).c_str())));
								if (k.lips.size() != 12)
									k.lips.clear();
							}
						} else if (section == "rig" && lk != "units" && k.firstBone.empty())
							k.firstBone = key;
					}
					if (!k.tri.empty() && !k.firstBone.empty())
						kinds.push_back(std::move(k));
				}
			std::sort(kinds.begin(), kinds.end(), [](const HphRigKind& a, const HphRigKind& b) { return a.name < b.name; });
			std::lock_guard lk(g_hphLock);
			g_hphKinds = std::move(kinds);
		}

		// 1.2.4: "HPH copies.ini" - the automatic look's switch, the face meshes it has looked at (and what each was), and the
		// ones a player deleted (never added by itself again)
		constexpr const char*      kHphState = "Data/SKSE/Plugins/DeepFit/HPH copies.ini";
		bool                       g_hphStateRead = false;
		bool                       g_hphAutoOn = true;
		std::map<std::string, std::string> g_hphChecked;   // face mesh -> kind name, or "none"
		std::string                g_hphKindsSeen;   // 1.2.11: the templates there were when [Checked] was written
		std::set<std::string>      g_hphIgnored;
		void hphStateLoad()
		{
			if (g_hphStateRead)
				return;
			g_hphStateRead = true;
			std::ifstream f(kHphState);
			std::string   line, section;
			while (std::getline(f, line)) {
				if (auto hash = line.find(';'); hash != std::string::npos)
					line = line.substr(0, hash);
				line = trim(line);
				if (line.empty())
					continue;
				if (line.front() == '[' && line.back() == ']') {
					section = lower(trim(line.substr(1, line.size() - 2)));
					continue;
				}
				const auto eq = line.find('=');
				if (eq == std::string::npos)
					continue;
				const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
				if (section == "settings" && lower(k) == "auto")
					g_hphAutoOn = !(v == "0" || lower(v) == "false" || lower(v) == "no");
				else if (section == "settings" && lower(k) == "kinds")
					g_hphKindsSeen = v;
				else if (section == "checked")
					g_hphChecked[normPath(k)] = v;
				else if (section == "ignore")
					g_hphIgnored.insert(normPath(k));
			}
		}
		void hphStateSave()
		{
			std::error_code ec;
			std::filesystem::create_directories(std::filesystem::path(kHphState).parent_path(), ec);
			std::ofstream f(kHphState, std::ios::binary | std::ios::trunc);
			if (!f)
				return;
			f << "; DeepFit 1.2.4 - High Poly Head copies (another mod's copies of High Poly Head's heads without the mouth bones)\r\n"
			  << "; Auto = 1: DeepFit looks for them at the game's start and adds the new ones. [Checked]: face meshes it has looked\r\n"
			  << "; at (delete a line to have it looked at again). [Ignore]: copies a player deleted - not added again by itself.\r\n\r\n"
			  << "[Settings]\r\nAuto = " << (g_hphAutoOn ? 1 : 0) << "\r\nKinds = " << g_hphKindsSeen << "\r\n\r\n[Checked]\r\n";
			for (auto& [m, k] : g_hphChecked)
				f << m << " = " << k << "\r\n";
			f << "\r\n[Ignore]\r\n";
			for (auto& m : g_hphIgnored)
				f << m << " = 1\r\n";
		}
		void hphIgnore(const std::string& mesh, bool on)
		{
			hphStateLoad();
			const std::string m = normPath(mesh);
			if (on ? g_hphIgnored.insert(m).second : g_hphIgnored.erase(m) > 0)
				hphStateSave();
		}

		// a look for copies, in steps: every face head part (one per face mesh) not in High Poly Head's own folder and not
		// taken by a custom profile or one naming its folder
		struct HphTodo
		{
			HeadCandidate c;
			int           cov = 0;
		};
		std::vector<HphTodo>       g_hphTodo;
		std::size_t                g_hphAt = 0;
		bool                       g_hphUseCache = false;
		std::map<std::string, int> g_hphNow;
		int                        g_hphLooked = 0;
		void hphBegin(bool useCache)
		{
			hphStateLoad();
			{   // 1.2.11: a template added since (a new head DeepFit can rig): the heads found to be nothing are looked at again
				std::string now;
				for (const auto& k : Heads::HphKinds())
					now += (now.empty() ? "" : "|") + k.name;
				if (now != g_hphKindsSeen) {
					for (auto it = g_hphChecked.begin(); it != g_hphChecked.end();)
						it = it->second == "none" ? g_hphChecked.erase(it) : std::next(it);
					g_hphKindsSeen = now;
				}
			}
			g_hphTodo.clear();
			g_hphAt = 0;
			g_hphNow.clear();
			g_hphLooked = 0;
			g_hphUseCache = useCache;
			auto* dh = RE::TESDataHandler::GetSingleton();
			if (!dh)
				return;
			std::map<std::string, std::size_t> at;
			for (auto* hp : dh->GetFormArray<RE::BGSHeadPart>()) {
				if (!hp || hp->type.get() != RE::BGSHeadPart::HeadPartType::kFace)
					continue;
				const char* model = hp->GetModel();
				if (!model || !*model)
					continue;
				const std::string path = normPath(model);
				if (path.rfind("kl\\high poly head\\", 0) == 0)
					continue;
				std::vector<std::string> races;
				bool                     adult = false;   // 1.2.5: a head only children's races use is never added (a child's head can
				                                          // have a woman's vertices - one was taken for a copy of hers)
				if (hp->validRaces)
					for (auto* f : hp->validRaces->forms)
						if (auto* r = f ? f->As<RE::TESRace>() : nullptr; r && r->GetFormEditorID() && *r->GetFormEditorID()) {
							races.push_back(lower(r->GetFormEditorID()));
							adult |= !r->data.flags.any(RE::RACE_DATA::Flag::kChild);
						}
				// 1.2.16c: nor one in a "child" folder or used by a race named so (a tester's SkyChild heads list adult
				// races too and its races do not set the child flag - three of its heads were added as copies)
				// (1.2.17d: by its races only - not its folder's name: "Children of the ..." mods' adult heads were turned away)
				bool childish = false;
				for (auto& r : races)
					childish |= r.find("child") != std::string::npos && r.find("children") == std::string::npos;
				if (!adult || childish)
					continue;
				const bool male = hp->flags.any(RE::BGSHeadPart::Flag::kMale), female = hp->flags.any(RE::BGSHeadPart::Flag::kFemale);
				const int  sex = female && !male ? 1 : (female && male ? -1 : 0);
				if (auto it = at.find(path); it != at.end()) {   // another head part on the same mesh: its races too
					auto& c = g_hphTodo[it->second].c;
					for (auto& r : races)
						if (std::find(c.races.begin(), c.races.end(), r) == c.races.end())
							c.races.push_back(r);
					continue;
				}
				const int cov = coverLevel(path, races, sex);
				if (cov == 2)
					continue;
				HphTodo t;
				t.cov = cov;
				t.c.mesh = path;
				t.c.sex = sex;
				t.c.races = races;
				t.c.name = hp->formEditorID.c_str() && *hp->formEditorID.c_str() ? hp->formEditorID.c_str() : fileName(path);
				t.c.tri = exprTri(hp);
				t.c.source = sourceOf(hp);
				at[path] = g_hphTodo.size();
				g_hphTodo.push_back(std::move(t));
			}
		}
		bool hphStep(int budget)
		{
			const auto& kinds = Heads::HphKinds();
			for (; g_hphAt < g_hphTodo.size() && budget > 0; ++g_hphAt) {
				auto& t = g_hphTodo[g_hphAt];
				int   kind = -1;
				if (auto it = g_hphChecked.find(t.c.mesh); g_hphUseCache && it != g_hphChecked.end()) {
					for (int i = 0; i < static_cast<int>(kinds.size()); ++i)
						if (kinds[i].name == it->second)
							kind = i;
				} else if (!t.c.tri.empty()) {
					--budget;
					++g_hphLooked;
					// its own sex's kinds first (the Argonian men's and women's heads have the same vertex count)
					for (int pass = 0; pass < 2 && kind < 0; ++pass) {
						std::vector<std::string> refs;
						std::vector<int>         idx;
						for (int i = 0; i < static_cast<int>(kinds.size()); ++i)
							if (!kinds[i].transfer && (pass == 0) == (t.c.sex == -1 || kinds[i].sex == t.c.sex)) {
								refs.push_back(kinds[i].tri);
								idx.push_back(i);
							}
						if (const int m = refs.empty() ? -1 : DeepFit::TriMatch(t.c.tri, refs); m >= 0)
							kind = idx[m];
					}
					// 1.2.11: no copy of a head with a rig: one of its own shape DeepFit can make a rig for (the same vertex count
					// and about the same size as the template says)
					if (kind < 0) {
						int   nv = 0;
						float sz[3]{};
						bool  read = false;
						for (int i = 0; i < static_cast<int>(kinds.size()) && kind < 0; ++i) {
							const auto& k = kinds[i];
							if (!k.transfer || k.verts <= 0 || (t.c.sex != -1 && k.sex != t.c.sex))
								continue;
							if (!read) {
								read = true;
								if (!DeepFit::TriInfo(t.c.tri, nv, sz))
									break;
							}
							if ((nv == k.verts || std::find(k.vertsAlt.begin(), k.vertsAlt.end(), nv) != k.vertsAlt.end()) && std::fabs(sz[0] - k.size[0]) < 0.6f && std::fabs(sz[1] - k.size[1]) < 0.6f && std::fabs(sz[2] - k.size[2]) < 0.6f)
								kind = i;
						}
					}
					if (kind >= 0 && DeepFit::GameFileHas(t.c.mesh, kinds[kind].firstBone))
						kind = -1;   // it kept High Poly Head's bones: it works as it is
					if (kind < 0 && Config::get().debugLog) {   // 1.2.11: what it is (for adding a template for a head many mods use)
						int   nv = 0;
						float sz[3]{};
						if (DeepFit::TriInfo(t.c.tri, nv, sz))
							logs::info("DeepFit: head copies - {} ({}, {}): no rig - {} vertices, size {:.2f} x {:.2f} x {:.2f}", t.c.mesh, t.c.name, t.c.source, nv, sz[0], sz[1], sz[2]);
					}
					g_hphChecked[t.c.mesh] = kind >= 0 ? kinds[kind].name : std::string("none");
				}
				t.c.hphKind = kind;
				t.c.hphCopy = t.cov == 1;
				g_hphNow[t.c.mesh] = kind;
			}
			return g_hphAt >= g_hphTodo.size();
		}
		void hphFinish(bool autoAdd)
		{
			int copies = 0, added = 0;
			for (auto& t : g_hphTodo) {
				if (t.c.hphKind < 0)
					continue;
				++copies;
				if (!autoAdd || g_hphIgnored.contains(t.c.mesh))
					continue;
				std::string file;
				if (Heads::AddHphCopy(t.c, file, true))
					++added;
			}
			logs::info("DeepFit: High Poly Head copies - {} head meshes, {} looked at now, {} copies without the bones{}", g_hphTodo.size(), g_hphLooked, copies,
				autoAdd ? ", " + std::to_string(added) + " added by itself" : std::string());
			{
				std::lock_guard lk(g_hphLock);
				g_hphFound = std::move(g_hphNow);
			}
			g_hphNow.clear();
			g_hphTodo.clear();
			hphStateSave();
			if (added > 0)
				Heads::Load();   // (receivers look again: Generation goes up)
			++g_hphGen;
		}
		// 1.2.4: a supported head copy given DeepFit's rig whose head now has the mouth bones itself (its mod or a patch added
		// them later): the real bones win - its profile is set aside (renamed .ini.replaced, its settings kept there), its MFEE
		// line taken out, and the head goes back to the profile that takes it with its bones
		void hphRetire()
		{
			int retired = 0;
			for (const auto& h : g_heads) {
				if (!h.custom || h.rigTri.empty() || h.rig.empty())
					continue;
				bool hasBones = false;
				for (const auto& m : h.meshes)
					hasBones |= m.find('\\') != std::string::npos && DeepFit::GameFileHas(m, h.rig.front().name);
				if (!hasBones)
					continue;
				std::error_code ec;
				const std::string to = h.file + ".replaced";
				std::filesystem::remove(to, ec);
				std::filesystem::rename(h.file, to, ec);
				if (ec) {
					logs::info("DeepFit: \"{}\" - its head has the mouth bones now, but its profile could not be set aside ({})", h.name, ec.message());
					continue;
				}
				if (!h.headTri.empty() &&
					std::none_of(g_heads.begin(), g_heads.end(), [&](const HeadProfile& o) { return o.file != h.file && normPath(o.headTri) == normPath(h.headTri); }))
					hphIniLine(h.headTri, h.rigTri, false);
				for (const auto& m : h.meshes) {
					g_hphChecked.erase(normPath(m));   // (looked at again - it is no copy without bones any more)
					hphIgnore(m, true);
				}
				++retired;
				logs::info("DeepFit: \"{}\" - its head has its own mouth bones now (its mod or a patch added them): DeepFit's rig for it is set aside ({}), the bones are used",
					h.name, std::filesystem::path(to).filename().string());
			}
			if (retired > 0) {
				hphStateSave();
				Heads::Load();
			}
		}
		void hphSizeSettings();   // 1.2.16 (below)
		std::filesystem::path sizedFile(const std::filesystem::path& dir, const std::string& fileName, int verts, const char* ext);   // 1.2.16 (below)
		// 1.2.12: a rig made on this PC (a head of its own shape) by an older DeepFit is made again from its template, so
		// what a newer one does better reaches heads added before it
		void hphRigRefresh()
		{
			const auto& kinds = Heads::HphKinds();
			int         redone = 0;
			for (const auto& h : g_heads) {
				if (!h.custom || h.rigTri.empty() || h.headTri.empty() || lower(h.rigTri).find("\\generated\\") == std::string::npos)
					continue;
				const std::filesystem::path file = std::filesystem::path("Data\\meshes") / h.rigTri;
				int ver = 1;
				{
					std::ifstream v(file.string() + ".ver");
					if (v) v >> ver;
				}
				if (ver >= DeepFit::kRigTriVersion)
					continue;
				const HphRigKind* k = nullptr;   // its template: the one whose name its own starts with ("COR male (...)")
				for (const auto& kk : kinds)
					if (kk.transfer && h.name.size() > kk.name.size() + 1 && lower(h.name.substr(0, kk.name.size() + 2)) == lower(kk.name + " ("))
						k = &kk;
				if (!k) {
					logs::info("DeepFit: \"{}\" - its rig was made by an older DeepFit, but no template matches it now - kept as it is", h.name);
					continue;
				}
				logs::info("DeepFit: \"{}\" - its rig was made by an older DeepFit - made again from \"{}\"", h.name, k->name);
				if (DeepFit::TransferRigTri(k->tri, h.headTri, h.rigTri, k->feature, "BigAah", k->lips) >= 0.0f) {
					// (its bones' places as the template has them now - they go with the rig)
					if (!sectionReplace(h.file, "Rig", sectionText(k->file, "Rig")))
						logs::info("DeepFit: \"{}\" - its bones' places could not be brought up to date in {}", h.name, h.file);
					++redone;
				}
			}
			if (redone > 0)
				Heads::Load();
		}
		std::string safeName(const std::string& s)
		{
			std::string o;
			for (char c : s)
				o += (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_') ? c : '_';
			return o.empty() ? std::string("head") : o;
		}
	}

	std::vector<std::string> Groups()
	{
		std::vector<std::string> out{ kGroupHPH, kGroupGame };
		for (const auto& h : g_heads)
			if (!h.hidden && h.group != kGroupCustom && h.group != kGroupCopies && std::find(out.begin(), out.end(), h.group) == out.end())
				out.push_back(h.group);
		out.push_back(kGroupCopies);
		out.push_back(kGroupCustom);
		return out;
	}

	void NoteSeen(const std::string& headMesh)
	{
		if (headMesh.empty())
			return;
		std::lock_guard lk(g_seenLock);
		g_seen.insert(normPath(headMesh));
	}

	std::vector<HeadCandidate> Unsupported()
	{
		std::vector<HeadCandidate> out;
		auto*                      dh = RE::TESDataHandler::GetSingleton();
		if (!dh)
			return out;
		std::map<std::string, HeadCandidate> byKey;
		for (auto* hp : dh->GetFormArray<RE::BGSHeadPart>()) {
			if (!hp || hp->type.get() != RE::BGSHeadPart::HeadPartType::kFace)
				continue;
			const char* model = hp->GetModel();
			if (!model || !*model)
				continue;
			const std::string path = normPath(model);
			const bool        male = hp->flags.any(RE::BGSHeadPart::Flag::kMale), female = hp->flags.any(RE::BGSHeadPart::Flag::kFemale);
			const int         sex = female && !male ? 1 : (female && male ? -1 : 0);
			std::vector<std::string> races;
			bool                     adult = false;   // 1.2.5: children's heads are never listed
			if (hp->validRaces)
				for (auto* f : hp->validRaces->forms)
					if (auto* r = f ? f->As<RE::TESRace>() : nullptr; r && r->GetFormEditorID() && *r->GetFormEditorID()) {
						const std::string ed = lower(r->GetFormEditorID());
						adult |= !r->data.flags.any(RE::RACE_DATA::Flag::kChild);
						if (std::find(races.begin(), races.end(), ed) == races.end())
							races.push_back(ed);
					}
			if (races.empty() || !adult)
				continue;
			// 1.2.4: a High Poly Head copy without the bones (found by a scan) is listed even when High Poly Head's profile
			// takes it by its file name - that profile finds no bones on it, so its face never moved
			const int cov = coverLevel(path, races, sex);
			int       kind = -1;
			{
				std::lock_guard lk(g_hphLock);
				if (auto it = g_hphFound.find(path); it != g_hphFound.end())
					kind = it->second;
			}
			if (cov == 2 || (cov == 1 && kind < 0))
				continue;

			auto& c = byKey[path + "|" + std::to_string(sex)];
			if (c.mesh.empty()) {
				c.mesh = path;
				c.sex = sex;
				c.name = hp->formEditorID.c_str() && *hp->formEditorID.c_str() ? hp->formEditorID.c_str() : fileName(path);
				c.tri = exprTri(hp);
				c.hphKind = kind;
				c.hphCopy = cov == 1;
				c.source = sourceOf(hp);
			}
			for (auto& r : races)
				if (std::find(c.races.begin(), c.races.end(), r) == c.races.end())
					c.races.push_back(r);
		}
		{
			std::lock_guard lk(g_seenLock);
			for (auto& [k, c] : byKey) {
				for (const auto& s : g_seen)
					if (s.size() >= c.mesh.size() && s.compare(s.size() - c.mesh.size(), c.mesh.size(), c.mesh) == 0)
						c.seen = true;
				out.push_back(c);
			}
		}
		std::sort(out.begin(), out.end(), [](const HeadCandidate& a, const HeadCandidate& b) {
			if (a.seen != b.seen)
				return a.seen;
			return lower(a.name) < lower(b.name);
		});
		return out;
	}

	bool AddCustom(const HeadCandidate& c, std::string& file)
	{
		std::error_code ec;
		std::filesystem::create_directories(Dir(), ec);
		std::filesystem::path p = std::filesystem::path(Dir()) / ("Custom - " + safeName(c.name) + (c.sex == 1 ? " (women)" : "") + ".ini");
		for (int n = 2; std::filesystem::exists(p, ec) && n < 100; ++n)
			p = std::filesystem::path(Dir()) / ("Custom - " + safeName(c.name) + " " + std::to_string(n) + ".ini");
		std::ofstream f(p);
		if (!f)
			return false;
		std::string races;
		for (auto& r : c.races)
			races += (races.empty() ? "" : ", ") + r;
		f << "; DeepFit head profile - a custom head added from the DeepFit menu (\"Add a custom head\" at the bottom of each page).\n"
		  << "; It starts with the main settings (the women's for a woman's head) and keeps its own once you change them.\n"
		  << "; DeepFit fits the bones the head has (High Poly Head's mouth bones or the same names); delete it from the menu to drop it.\n\n"
		  << "[Head]\n"
		  << "Name = " << c.name << "\n"
		  << "Group = " << kGroupCustom << "\n"
		  << "Custom = 1\n"
		  << "Races = " << races << "\n"
		  << "HeadMeshes = " << c.mesh << "\n"
		  << "Type = " << typeGuess(c.mesh) << "\n"
		  << "Source = " << c.source << "\n"
		  << "Sex = " << (c.sex == 1 ? "female" : c.sex == -1 ? "both" : "male") << "\n\n"
		  << "[Bones]\n\n"
		  << "[Settings]\n";
		file = p.string();
		logs::info("DeepFit: custom head \"{}\" added ({} races) - {}", c.name, c.races.size(), p.filename().string());
		return true;
	}

	bool DeleteCustom(const std::string& file)
	{
		HeadProfile h;
		if (!readProfile(file, h) || !h.custom)   // never an official one
			return false;
		std::error_code ec;
		const bool      ok = std::filesystem::remove(file, ec);
		// 1.2.4: a High Poly Head copy's MFEE line goes too - unless another profile still hands its .tri the rig
		if (ok && !h.headTri.empty() &&
			std::none_of(g_heads.begin(), g_heads.end(), [&](const HeadProfile& o) { return o.file != file && normPath(o.headTri) == normPath(h.headTri); }))
			hphIniLine(h.headTri, h.rigTri, false);
		if (ok && h.autoAdded)   // 1.2.4: not added again at the next game start
			for (auto& m : h.meshes)
				hphIgnore(m, true);
		logs::info("DeepFit: custom head \"{}\" {}", h.name, ok ? "deleted" : "could not be deleted");
		return ok;
	}

	// 1.2.4 ---------------------------------------------------------------------------------------------------------------
	const char* HphDir() { return "Data/SKSE/Plugins/DeepFit/HPH Rig"; }

	const std::vector<HphRigKind>& HphKinds()
	{
		if (g_hphKinds.empty())
			loadHphKinds();
		return g_hphKinds;
	}

	int HphScanGeneration() { return g_hphGen; }

	bool HphAuto()
	{
		hphStateLoad();
		return g_hphAutoOn;
	}
	void SetHphAuto(bool on)
	{
		hphStateLoad();
		g_hphAutoOn = on;
		hphStateSave();
	}

	// the menu's look: every head again (not the remembered results), all at once; "Check now" adds the new copies too
	// (not the ones a player deleted)
	void ScanHphCopies(bool add)
	{
		hphBegin(false);
		while (!hphStep(1 << 30)) {}
		hphFinish(add);
	}

	// (game thread, each frame once the game has settled) the look at the game's start: only head parts not looked at
	// before, three a frame; then the new copies are added
	bool HphAutoStep()
	{
		static int phase = 0;   // 0 not begun, 1 looking, 2 done (this game)
		if (phase == 2)
			return true;
		if (phase == 0) {
			hphRetire();   // 1.2.4: copies whose mod now ships the mouth bones go back to them
			hphRigRefresh();   // 1.2.12: rigs made by an older DeepFit made again
			hphSizeSettings();   // 1.2.16: settings for the head's size (COR / High Poly COTR)
			if (!HphAuto() || HphKinds().empty()) {
				phase = 2;
				return true;
			}
			hphBegin(true);
			phase = 1;
		}
		if (!hphStep(3))
			return false;
		hphFinish(true);
		phase = 2;
		return true;
	}

	namespace { std::string groupFile(const std::string& key); }   // 1.2.15 (below)

	bool AddHphCopy(const HeadCandidate& c, std::string& file, bool automatic)
	{
		const auto& kinds = HphKinds();
		if (c.hphKind < 0 || c.hphKind >= static_cast<int>(kinds.size()) || c.tri.empty())
			return false;
		const HphRigKind& k = kinds[c.hphKind];
		std::error_code   ec;
		std::filesystem::create_directories(Dir(), ec);
		const std::string base = "Custom - " + safeName(c.source) + " - " + safeName(c.name);
		// 1.2.11: a head of its own shape: its rig .tri made now, from the player's own copy of the head
		std::string rigTri = k.tri;
		if (k.transfer) {
			rigTri = "Actors\\Character\\FaceGenMorphs\\Morphs\\DeepFit\\Generated\\DF_Rig_" + safeName(c.source) + "_" + safeName(c.name) + ".tri";
			for (auto& ch : rigTri)
				if (ch == ' ' || ch == ',')
					ch = '_';
			if (DeepFit::TransferRigTri(k.tri, c.tri, rigTri, k.feature, "BigAah", k.lips) < 0.0f)
				return false;
		}
		std::filesystem::path p = std::filesystem::path(Dir()) / (base + ".ini");
		for (int n = 2; std::filesystem::exists(p, ec) && n < 100; ++n)
			p = std::filesystem::path(Dir()) / (base + " " + std::to_string(n) + ".ini");
		// its settings: the player's own for that head as they are now (its profile's file - what the menu saves into), so
		// a head tuned for their setup carries over; failing that, that profile as shipped (Heads\Defaults); failing that,
		// none here - it then starts from the main set like any new head
		std::string settings, from;
		bool        follow = false;
		// 1.2.15: its group has a default (the Calibrate page): it starts from that, and follows it
		HeadProfile keyOf;   // 1.2.16: its group as GroupKey names it (the head it copies, and its kind)
		keyOf.type = k.type;
		keyOf.settingsFrom = k.settingsFrom;
		const std::string gkey = GroupKey(keyOf);
		if (const std::string gf = groupFile(gkey); !k.settingsFrom.empty() && std::filesystem::exists(gf, ec)) {
			settings = sectionText(gf, "Settings");
			if (settings.find('=') != std::string::npos) {
				from = "the " + gkey + " group default";
				follow = true;
			} else
				settings.clear();
		}
		// 1.2.16: this copy's own shipped defaults (Heads\Defaults\<its file>, e.g. DeepFit's COR settings) come first,
		// before the head it copies - the same file the menu's "back to defaults" reads for it
		int   headVerts = 0;   // 1.2.16: its size (settings per size - hphSizeSettings)
		{
			float hsz[3]{};
			if (!DeepFit::TriInfo(c.tri, headVerts, hsz)) headVerts = 0;
		}
		if (!follow) {
			for (const auto& own : { sizedFile(std::filesystem::path(Dir()) / "Defaults", base + ".ini", headVerts, ".ini"), std::filesystem::path(Dir()) / "Defaults" / (base + ".ini") }) {
				if (headVerts <= 0 && own.filename().string().find(" verts)") != std::string::npos) continue;
				settings = std::filesystem::exists(own, ec) ? sectionText(own.string(), "Settings") : std::string();
				if (settings.find('=') != std::string::npos) {
					from = own.filename().string().find(" verts)") != std::string::npos ? "its own shipped defaults for its size" : "its own shipped defaults";
					break;
				}
				settings.clear();
			}
		}
		if (!follow && from.empty() && !k.settingsFrom.empty())
			for (const auto& f : { std::filesystem::path(Dir()) / k.settingsFrom, std::filesystem::path(Dir()) / "Defaults" / k.settingsFrom }) {
				settings = std::filesystem::exists(f, ec) ? sectionText(f.string(), "Settings") : std::string();
				if (settings.find('=') != std::string::npos) {
					from = f.parent_path().filename().string() == "Defaults" ? "shipped defaults" : "your settings";
					break;
				}
				settings.clear();
			}
		std::string races;
		for (auto& r : c.races)
			races += (races.empty() ? "" : ", ") + r;
		{
			std::ofstream f(p);
			if (!f)
				return false;
			f << "; DeepFit head profile - a copy of a supported head (" << k.type << ") without the mouth bones, added " << (automatic ? "by DeepFit at the game's start" : "from the DeepFit menu") << ".\n"
			  << "; DeepFit makes the bones itself and moves the face through the rig morphs in " << rigTri << (k.transfer ? " (made on this PC from this head)" : "") << "\n"
			  << "; (handed to its .tri by DeepFit_HPHCopies.ini, and to MFEE at once the first time the face is fitted).\n"
			  << "; Its settings start as " << k.type << " " << k.name << "'s (" << (from.empty() ? std::string("the main settings") : from) << "). Delete it from the menu to drop it (it is not added again).\n\n"
			  << "[Head]\n"
			  << "Name = " << k.name << " (" << c.name << ")\n"
			  << "Group = " << kGroupCustom << "\n"
			  << "Custom = 1\n"
			  << "Type = " << k.type << "\n"
			  << (follow ? "FollowGroup = 1\n" : "")
			  << "Source = " << c.source << "\n"
			  << (automatic ? "Auto = 1\n" : "")
			  << "Races = " << races << "\n"
			  << "HeadMeshes = " << c.mesh << "\n"
			  << "Sex = any\n"
			  << (k.jawDrop.empty() ? std::string() : "JawDrop = " + k.jawDrop + "\n")
			  << "HeadTri = " << c.tri << "\n"
			  << (headVerts > 0 ? "TunedVerts = " + std::to_string(headVerts) + "\n" : std::string())
			  << "RigTri = " << rigTri << "\n"
			  << (k.settingsFrom.empty() ? std::string() : "SettingsFrom = " + k.settingsFrom + "\n") << "\n"
			  << "[Bones]\n" << sectionText(k.file, "Bones") << "\n"
			  << "[Rig]\n" << sectionText(k.file, "Rig") << "\n"
			  << "[Settings]\n" << settings;
		}
		// z99z: a copy still on the game's own expression .tri (Sofia: her own folder's femalehead.nif, the game's FemaleHead.tri)
		// whose rig line another MFEE file already has (Game Heads') - no second line: it went into DeepFit_HPHCopies.ini for
		// every such copy, the same line twice for every head of the game's on that .tri
		const bool sharedTri = !k.gameTri.empty() && normPath(k.gameTri) == normPath(c.tri) && mfeeHasLine(c.tri, rigTri);
		if (!sharedTri && !hphIniLine(c.tri, rigTri, true)) {
			std::filesystem::remove(p, ec);
			return false;
		}
		if (!automatic)
			hphIgnore(c.mesh, false);
		file = p.string();
		logs::info("DeepFit: supported head copy \"{}\" ({}) added{} as {} {} (settings: {}) - {}; its rig .tri handed to {}", c.name, c.source, automatic ? " by itself" : "",
			k.type, k.name, from.empty() ? "the main set" : from, p.filename().string(), c.tri);
		return true;
	}

	namespace
	{
		const HeadProfile* copySource(std::size_t i)
		{
			if (i >= g_heads.size() || g_heads[i].rigTri.empty() || !g_heads[i].custom || g_heads[i].settingsFrom.empty())
				return nullptr;
			const std::string want = lower(g_heads[i].settingsFrom);
			for (const auto& h : g_heads)
				if (lower(std::filesystem::path(h.file).filename().string()) == want)
					return &h;
			return nullptr;
		}
	}

	std::string CopySourceName(std::size_t i)
	{
		if (i >= g_heads.size() || g_heads[i].rigTri.empty() || !g_heads[i].custom)
			return {};
		if (const auto* src = copySource(i))
			return src->name;
		return g_heads[i].settingsFrom.empty() ? std::string("No-profile fallback (men)") : std::string();   // (its head's profile is gone: nothing to take)
	}

	// 1.2.7 ---------------------------------------------------------------------------------------------------------------
	namespace
	{
		struct NpcOv
		{
			std::string                                      name, head;   // his name, his head profile's file (for reading)
			std::vector<std::pair<std::string, std::string>> keys;         // what differs from his head's
			Config                                           eff;          // his head's with those over it
			bool                                             active = false;
			int                                              profile = -1;
			std::uint32_t                                    builtAt = 0xFFFFFFFFu;
		};
		std::mutex                    g_npcLock;
		std::map<std::string, NpcOv>  g_npcOv;   // (entries are never erased - the game may hold a pointer to one)
		bool                          g_npcRead = false;
		constexpr const char*         kNpcFile = "Data/SKSE/Plugins/DeepFit_NPCSettings.ini";

		std::uint32_t stampNow() { return g_npcChg.load() * 2654435761u + g_headChg.load() * 40503u + static_cast<std::uint32_t>(g_gen); }

		void npcRead()   // (under g_npcLock)
		{
			if (g_npcRead)
				return;
			g_npcRead = true;
			std::ifstream in(kNpcFile);
			std::string   line;
			NpcOv*        cur = nullptr;
			while (std::getline(in, line)) {
				line = trim(line);
				if (line.empty() || line[0] == ';' || line[0] == '#')
					continue;
				if (line.front() == '[' && line.back() == ']') {
					cur = &g_npcOv[line.substr(1, line.size() - 2)];
					cur->active = true;
					continue;
				}
				const auto eq = line.find('=');
				if (!cur || eq == std::string::npos)
					continue;
				const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
				if (k == "Name")
					cur->name = v;
				else if (k == "Head")
					cur->head = v;
				else if (Config::isLookKey(k))
					cur->keys.emplace_back(k, v);
			}
		}
		void npcWrite()   // (under g_npcLock)
		{
			std::ofstream out(kNpcFile, std::ios::binary | std::ios::trunc);
			if (!out)
				return;
			out << "; DeepFit - characters' own settings (the Selected NPC page): only what differs from their head's settings.\r\n";
			out << "; Each section is a character's face (plugin|ID). Delete a section to give him his head's settings again.\r\n";
			for (auto& [key, o] : g_npcOv) {
				if (!o.active)
					continue;
				out << "\r\n[" << key << "]\r\n";
				if (!o.name.empty())
					out << "Name = " << o.name << "\r\n";
				if (!o.head.empty())
					out << "Head = " << o.head << "\r\n";
				for (auto& [k, v] : o.keys)
					out << k << " = " << v << "\r\n";
			}
		}
		const Config& headCfg(int profile)
		{
			return (profile >= 0 && profile < static_cast<int>(g_heads.size())) ? g_heads[profile].cfg : Config::get();
		}
		void npcBuild(const std::string& key, NpcOv& o, int profile)   // (under g_npcLock)
		{
			const std::uint32_t st = stampNow();
			if (o.builtAt == st && o.profile == profile)
				return;
			o.eff = headCfg(profile);
			o.eff.ownFile.clear();
			o.eff.isFemale = false;
			o.eff.npcKey = key;
			for (auto& [k, v] : o.keys)
				o.eff.applyKey(k, v);
			o.profile = profile;
			o.builtAt = st;
			if (profile >= 0 && profile < static_cast<int>(g_heads.size()))
				o.head = std::filesystem::path(g_heads[profile].file).filename().string();
		}
	}

	Config* NpcConfig(const std::string& key, int profile)
	{
		if (key.empty())
			return nullptr;
		std::lock_guard lk(g_npcLock);
		npcRead();
		auto it = g_npcOv.find(key);
		if (it == g_npcOv.end() || !it->second.active)
			return nullptr;
		npcBuild(key, it->second, profile);
		return &it->second.eff;
	}
	Config* NpcMake(const std::string& key, int profile, const std::string& name)
	{
		if (key.empty())
			return nullptr;
		std::lock_guard lk(g_npcLock);
		npcRead();
		auto& o = g_npcOv[key];
		if (!o.active) {
			o.active = true;
			o.keys.clear();
			o.builtAt = 0xFFFFFFFFu;
			++g_npcChg;
		}
		if (!name.empty())
			o.name = name;
		npcBuild(key, o, profile);
		npcWrite();
		logs::info("DeepFit: {} ({}) has settings of his own now", o.name, key);
		return &o.eff;
	}
	void NpcSave(const std::string& key)
	{
		std::lock_guard lk(g_npcLock);
		auto it = g_npcOv.find(key);
		if (it == g_npcOv.end() || !it->second.active)
			return;
		auto&      o = it->second;
		const auto mine = o.eff.keyValues(true), his = headCfg(o.profile).keyValues(true);
		o.keys.clear();
		for (std::size_t i = 0; i < mine.size() && i < his.size(); ++i)
			if (mine[i].second != his[i].second)
				o.keys.push_back(mine[i]);
		npcWrite();
	}
	void NpcDrop(const std::string& key)
	{
		std::lock_guard lk(g_npcLock);
		npcRead();
		auto it = g_npcOv.find(key);
		if (it == g_npcOv.end() || !it->second.active)
			return;
		it->second.active = false;
		it->second.keys.clear();
		++g_npcChg;
		npcWrite();
		logs::info("DeepFit: {} ({}) has his head's settings again", it->second.name, key);
	}
	int NpcDiffCount(const std::string& key)
	{
		std::lock_guard lk(g_npcLock);
		auto it = g_npcOv.find(key);
		return it == g_npcOv.end() || !it->second.active ? 0 : static_cast<int>(it->second.keys.size());
	}
	std::uint32_t NpcStamp() { return stampNow(); }
	void          HeadSettingsChanged() { ++g_headChg; }

	bool CopySourceSettings(std::size_t i)
	{
		if (CopySourceName(i).empty())
			return false;
		auto&        h = g_heads[i];
		const auto*  src = copySource(i);
		const auto   kv = src ? src->cfg.keyValues(true) : Config::get().keyValues(true);
		for (auto& [k, v] : kv)
			h.cfg.applyKey(k, v);
		h.cfg.save();
		logs::info("DeepFit: \"{}\" takes the settings of \"{}\" again", h.name, src ? src->name : std::string("the main set"));
		return true;
	}

	// 1.2.15 ---------------------------------------------------------------------------------------------------------------
	namespace
	{
		std::vector<std::pair<std::string, std::string>> g_undo;   // the files the last calibration changed, as they were
		std::string groupFile(const std::string& key)
		{
			std::string safe;
			for (char c : key)
				safe += (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_') ? c : '_';
			return (std::filesystem::path(Dir()) / "Groups" / ((safe.empty() ? std::string("Group") : safe) + ".ini")).string();
		}
		std::string fileText(const std::string& path)
		{
			std::ifstream in(path, std::ios::binary);
			return in ? std::string(std::istreambuf_iterator<char>(in), {}) : std::string("\x01missing");
		}
		void remember(const std::string& path)
		{
			for (auto& [p, t] : g_undo)
				if (p == path)
					return;
			g_undo.emplace_back(path, fileText(path));
		}
		// a [Head] key set in a profile file (added at the end of the section if it is not there)
		void setHeadKey(const std::string& file, const std::string& key, const std::string& value)
		{
			std::vector<std::string> lines;
			{
				std::ifstream in(file);
				std::string   l;
				while (std::getline(in, l)) {
					if (!l.empty() && l.back() == '\r') l.pop_back();
					lines.push_back(l);
				}
			}
			bool inHead = false, done = false;
			std::size_t insertAt = std::string::npos;
			for (std::size_t i = 0; i < lines.size(); ++i) {
				const std::string t = trim(lines[i]);
				if (!t.empty() && t.front() == '[' && t.back() == ']') {
					if (inHead && insertAt == std::string::npos) insertAt = i;
					inHead = lower(t) == "[head]";
					continue;
				}
				if (!inHead) continue;
				const auto eq = t.find('=');
				if (eq != std::string::npos && lower(trim(t.substr(0, eq))) == lower(key)) {
					lines[i] = key + " = " + value;
					done = true;
				}
			}
			if (!done) {
				if (insertAt == std::string::npos) insertAt = lines.size();
				while (insertAt > 0 && trim(lines[insertAt - 1]).empty()) --insertAt;   // (before the blank line ending [Head])
				lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertAt), key + " = " + value);
			}
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			for (auto& l : lines) out << l << "\r\n";
		}
		// 1.2.16: settings by the head's size. One template can fit heads of different vertex counts (COR's 3,127-vertex
		// heads and High Poly COTR's 12,206 - the same profile file), and settings tuned on one are wrong on the other (on High
		// Poly COTR's face COR's opened the mouth wide instead of tall). A profile notes the size it is set for ("TunedVerts");
		// shipped defaults may come per size ("Defaults\<file stem> (<n> verts).ini"); when the head under a profile changes
		// size, its settings are kept for that size ("<file stem> (<n> verts).tuning" beside it - not read as a profile) and
		// those for the new size put in: the player's own kept ones, else the shipped ones for that size.
		int tunedVertsOf(const std::string& file)
		{
			std::istringstream in(sectionText(file, "Head"));
			std::string        l;
			while (std::getline(in, l)) {
				const auto eq = l.find('=');
				if (eq != std::string::npos && lower(trim(l.substr(0, eq))) == "tunedverts")
					return std::atoi(trim(l.substr(eq + 1)).c_str());
			}
			return 0;
		}
		std::filesystem::path sizedFile(const std::filesystem::path& dir, const std::string& fileName, int verts, const char* ext)
		{
			const std::filesystem::path fn(fileName);
			return dir / (fn.stem().string() + " (" + std::to_string(verts) + " verts)" + ext);
		}
		void hphSizeSettings()
		{
			const auto& kinds = Heads::HphKinds();
			int         changed = 0;
			for (const auto& h : g_heads) {
				if (!h.custom || h.headTri.empty() || h.file.empty())
					continue;
				int   nv = 0;
				float sz[3]{};
				if (!DeepFit::TriInfo(h.headTri, nv, sz) || nv <= 0)
					continue;
				const HphRigKind* k = nullptr;   // (as hphRigRefresh: the template its name starts with)
				for (const auto& kk : kinds)
					if (kk.transfer && h.name.size() > kk.name.size() + 1 && lower(h.name.substr(0, kk.name.size() + 2)) == lower(kk.name + " ("))
						k = &kk;
				int was = tunedVertsOf(h.file);
				if (was <= 0) {   // (set before sizes were noted: for the template's first size, if it has more than one)
					if (!k || k->vertsAlt.empty()) {
						setHeadKey(h.file, "TunedVerts", std::to_string(nv));
						continue;
					}
					was = k->verts;
				}
				if (was == nv)
					continue;
				const std::filesystem::path file(h.file), dir = file.parent_path();
				const std::string           fname = file.filename().string();
				std::error_code             ec;
				// what it has now, kept for the size it was set for
				{
					std::ofstream keep(sizedFile(dir, fname, was, ".tuning"), std::ios::binary | std::ios::trunc);
					keep << "; DeepFit - " << h.name << "'s settings for its " << was << "-vertex head (kept when the head became " << nv << " vertices)\r\n[Settings]\r\n"
					     << sectionText(h.file, "Settings");
				}
				std::string settings, from;
				for (const auto& f : { sizedFile(dir, fname, nv, ".tuning"), sizedFile(dir / "Defaults", fname, nv, ".ini") }) {
					settings = std::filesystem::exists(f, ec) ? sectionText(f.string(), "Settings") : std::string();
					if (settings.find('=') != std::string::npos) {
						from = f.extension() == ".tuning" ? "your own kept for that size" : "the shipped ones for that size";
						break;
					}
					settings.clear();
				}
				if (!settings.empty())
					sectionReplace(h.file, "Settings", settings);
				setHeadKey(h.file, "TunedVerts", std::to_string(nv));
				logs::info("DeepFit: \"{}\" - its head is now {} vertices (its settings were for {}): {}; the old ones kept in {}", h.name, nv, was,
					from.empty() ? std::string("no settings for that size yet - kept as they were") : "settings put in from " + from,
					sizedFile(dir, fname, was, ".tuning").filename().string());
				++changed;
			}
			if (changed > 0)
				Heads::Load();
		}
		// 1.2.16: a head profile's settings as shipped (Heads\Defaults) - never as calibrated or tuned since (1.2.16: the ones for
		// the size of head it is set for first)
		bool shippedCfg(const std::string& fileName, Config& out)
		{
			const int tv = tunedVertsOf((std::filesystem::path(Dir()) / fileName).string());
			std::vector<std::filesystem::path> tryFiles;
			if (tv > 0) tryFiles.push_back(sizedFile(std::filesystem::path(Dir()) / "Defaults", fileName, tv, ".ini"));
			tryFiles.push_back(std::filesystem::path(Dir()) / "Defaults" / fileName);
			tryFiles.push_back(std::filesystem::path(Dir()) / fileName);
			for (const auto& f : tryFiles) {
				if (!std::filesystem::exists(f))
					continue;
				out = Config::get();
				out.ownFile.clear();
				out.npcKey.clear();
				if (out.loadFile(f.string(), true))
					return true;
			}
			return false;
		}
		int referenceHead()   // High Poly Head's human man - what every other head is scaled from
		{
			for (std::size_t i = 0; i < g_heads.size(); ++i)
				if (lower(std::filesystem::path(g_heads[i].file).filename().string()) == "human (high poly head).ini")
					return static_cast<int>(i);
			return -1;
		}
		struct Ref
		{
			DeepFit::MouthMeasure m;
			Config                cfg;
		};
		Ref reference()
		{
			Ref r;
			r.m.ok = true;   // (measured on it, 1.2.15: the fallback if it cannot be read)
			r.m.jaw = 4.28f; r.m.widen = 1.30f; r.m.stretch = 1.92f; r.m.span = 3.42f;   // (1.2.16: at the vertices nearest its lip and corner bones)
			// 1.2.16: as shipped (Heads\Defaults) - a calibration or a tuning of it never feeds into the next one
			if (!shippedCfg("Human (High Poly Head).ini", r.cfg)) {
				const int i = referenceHead();
				if (i >= 0)
					r.cfg = g_heads[i].cfg;
				r.cfg.jawUnits = 4.40f; r.cfg.lipUnits = 7.70f; r.cfg.widenUnits = 2.30f;
			}
			return r;
		}
		// 1.2.16: the feel of an Argonian or a Khajiit (the game's own races - not a custom beast race) comes from DeepFit's
		// own Argonian / Khajiit High Poly Head profile as shipped (Heads\Defaults), not from a man's scaled up
		bool beastFeel(const std::string& race, bool fem, Config& out, std::string& from)
		{
			const std::string r = lower(race);
			const char*       base = r.rfind("argonianrace", 0) == 0 ? "Argonian" : r.rfind("khajiitrace", 0) == 0 ? "Khajiit" : nullptr;
			if (!base)
				return false;
			const std::string name = std::string(base) + (fem ? " female" : "") + " (High Poly Head)";
			if (!shippedCfg(name + ".ini", out))
				return false;
			from = name;
			return true;
		}
		// the settings that follow from a head's measured mouth (and, with feel, the reach and closing ones). beast: the feel
		// of that race's own head (as it is - no scaling)
		void applyMeasure(Config& c, const DeepFit::MouthMeasure& m, const Ref& ref, bool feel, bool rigged, const Config* beast = nullptr)
		{
			c.jawUnits = ref.cfg.jawUnits * m.jaw / ref.m.jaw;
			if (m.widen > 0.05f) c.widenUnits = ref.cfg.widenUnits * m.widen / ref.m.widen;
			if (m.stretch > 0.05f) c.lipUnits = ref.cfg.lipUnits * m.stretch / ref.m.stretch;
			c.rigCornerGain = (rigged && m.cornerRig > 0.01f) ? std::clamp(0.34f / m.cornerRig, 1.0f, 2.0f) : 1.0f;   // (1.2.16: 0.8 gave COR 2.84 - square, boxy corners; 1.2 looked right)
			if (!feel)
				return;
			const float s = beast ? 1.0f : std::clamp(m.span / ref.m.span, 0.6f, 1.6f);   // how wide its mouth is against High Poly Head's man
			const Config& r = beast ? *beast : ref.cfg;
			c.upperLipMax = r.upperLipMax * s;
			c.lowerLipMax = r.lowerLipMax * s;
			c.cornerMax = r.cornerMax * s;
			c.minOpen = r.minOpen * s;
			c.minCorner = r.minCorner * s;
			c.lipCloseMax = r.lipCloseMax * s;
			c.cornerCloseMax = r.cornerCloseMax >= 0.0f ? r.cornerCloseMax * s : r.cornerCloseMax;
			c.mouthWideMax = r.mouthWideMax * s;
			c.lowerLipUp = r.lowerLipUp * s;
			c.upperLipDown = r.upperLipDown * s;
			c.lipMargin = r.lipMargin * s;
			c.stretch = r.stretch * s;
			c.mouthExtra = r.mouthExtra * s;
			c.upperLipClose = r.upperLipClose;
			c.lowerLipClose = r.lowerLipClose;
			c.cornerClose = r.cornerClose;
			// 1.2.16: a rigged head (COR...) moves its lips exactly as DeepFit's bones say - the High Poly Head's lips carry only
			// about half of theirs, so its pull-downs and harder closing (made up for that) overshot into the shaft on a rig
			// (the upper lip dragged down through it): halved, and closing no harder than the bones say
			if (rigged) {
				c.upperLipDown *= 0.5f;
				c.lowerLipUp *= 0.5f;
				c.upperLipClose = std::min(c.upperLipClose, 1.0f);
				c.lowerLipClose = std::min(c.lowerLipClose, 1.0f);
				c.upperLipMax = std::max(c.upperLipMax, 1.8f);
			}
			c.mouthWideGain = r.mouthWideGain;
			c.cornerOpen = r.cornerOpen;
			c.lipRound = r.lipRound;
		}
		std::string describe(const HeadProfile& h, const DeepFit::MouthMeasure& m, const Config& before)
		{
			std::string t = std::format("{}: jaw {:.2f} -> {:.2f}, lips {:.2f} -> {:.2f}, corners {:.2f} -> {:.2f}", h.name, before.jawUnits, h.cfg.jawUnits,
				before.lipUnits, h.cfg.lipUnits, before.widenUnits, h.cfg.widenUnits);
			if (m.cornerRig > 0.01f)
				t += std::format(", corner strength x{:.2f} -> x{:.2f}", before.rigCornerGain, h.cfg.rigCornerGain);
			return t;
		}
		bool loadGroup(const std::string& key, Config& out)
		{
			const std::string f = groupFile(key);
			if (!std::filesystem::exists(f))
				return false;
			out = Config::get();   // (the shared settings; its own per-head ones over them)
			out.ownFile.clear();
			out.npcKey.clear();
			return out.loadFile(f, true);
		}
		bool saveGroup(const std::string& key, const Config& c)
		{
			const std::string f = groupFile(key);
			std::error_code   ec;
			std::filesystem::create_directories(std::filesystem::path(f).parent_path(), ec);
			remember(f);
			if (!std::filesystem::exists(f)) {
				std::ofstream o(f, std::ios::binary);
				o << "; DeepFit 1.2.15 - the default settings of the head group \"" << key << "\" (the Calibrate page).\r\n"
				  << "; Heads of this group set to follow it (\"FollowGroup = 1\") take these, with their own measured mouth settings.\r\n\r\n[Settings]\r\n";
			}
			return c.saveTo(f, true);
		}
		// a follower takes the group default, then its own measured mouth settings
		void takeGroup(std::size_t i, const Config& g, const Ref& ref)
		{
			if (i < g_heads.size() && g_heads[i].locked)   // 1.2.16: a locked head keeps its own settings
				return;
			auto& h = g_heads[i];
			remember(h.file);
			for (auto& [k, v] : g.keyValues(true))
				h.cfg.applyKey(k, v);
			(void)ref;   // (1.2.16: other heads are not measured - only the character calibrated is)
			h.cfg.save();
		}
	}

	// 1.2.16: a group is one head DeepFit ships and the copies made from it - "Argonian (High Poly Head)", "Human female
	// (vanilla)" - never men and women, or humans, Argonians and Khajiit together; another kind of head (COR, UBE...)
	// keeps its kind in front: "COR - Human (High Poly Head)"
	// 1.2.16: schlong shaping (see Heads.h)
	const char* const kShaftClasses[12] = { "thin-plain", "normal-plain", "thick-plain", "thin-knot", "normal-knot", "thick-knot",
		"thin-flare", "normal-flare", "thick-flare", "thin-ridged", "normal-ridged", "thick-ridged" };
	namespace
	{
		std::recursive_mutex                                  g_learnLock;
		bool                                                  g_learnLoaded = false;
		std::atomic<std::uint32_t>                            g_shapingStamp{ 1 };
		std::map<std::string, std::map<std::string, Learned>> g_learn;   // shaping key -> class -> row
		const char* learnFile() { return "Data/SKSE/Plugins/DeepFit/Shaping.ini"; }
		void learnLoad()
		{
			if (g_learnLoaded)
				return;
			g_learnLoaded = true;
			std::ifstream in(learnFile());
			std::string   line, sec;
			while (std::getline(in, line)) {
				if (!line.empty() && line.back() == '\r') line.pop_back();
				if (line.empty() || line[0] == ';') continue;
				if (line[0] == '[') { sec = line.substr(1, line.find(']') - 1); continue; }
				const auto eq = line.find('=');
				if (eq == std::string::npos || sec.empty()) continue;
				std::string cls = line.substr(0, eq);
				while (!cls.empty() && cls.back() == ' ') cls.pop_back();
				Learned l;
				int     lockedI = 0;
				std::istringstream v(line.substr(eq + 1));
				v >> l.up >> l.lo >> l.corner >> l.stretch >> l.throat >> l.upD >> l.loD >> l.cornerD >> l.bulge >> l.roll >> l.ripple >> l.scenes >> lockedI;
				l.locked = lockedI != 0;
				g_learn[sec][cls] = l;
			}
		}
		void learnSave()
		{
			std::error_code ec;
			std::filesystem::create_directories(std::filesystem::path(learnFile()).parent_path(), ec);
			std::ofstream o(learnFile(), std::ios::binary | std::ios::trunc);
			o << "; DeepFit 1.2.16 - schlong shaping: per head group (or a head with its own) and kind of shaft - how much further each\r\n"
			  << "; lip comes onto the shaft (upper down, lower up, corners in), how far the lips stand off it (stretch), how much more\r\n"
			  << "; the throat swells, the same three again for deep strokes, how the lips bulge / roll / ripple as a thicker part passes\r\n"
			  << "; them, how many scenes it was learned from, and 1 if learning leaves\r\n"
			  << "; it alone. The Schlong shaping page.\r\n";
			for (auto& [sec, m] : g_learn) {
				o << "\r\n[" << sec << "]\r\n";
				for (auto& [cls, l] : m)
					o << cls << " = " << std::format("{:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {} {}", l.up, l.lo, l.corner, l.stretch, l.throat, l.upD,
						l.loD, l.cornerD, l.bulge, l.roll, l.ripple, l.scenes, l.locked ? 1 : 0) << "\r\n";
			}
			++g_shapingStamp;
		}
	}

	std::string ShaftClass(float tall, int shape)
	{
		const char* size = tall <= 0.1f ? "normal" : tall < 3.6f ? "thin" : tall < 5.6f ? "normal" : "thick";
		const char* kind = shape == 4 ? "knot" : shape == 3 ? "flare" : (shape == 6 || shape == 7) ? "ridged" : "plain";
		return std::string(size) + "-" + kind;
	}

	std::string ShapingKey(std::size_t i)
	{
		if (i >= g_heads.size())
			return {};
		const auto& h = g_heads[i];
		return h.ownShaping ? "Head - " + std::filesystem::path(h.file).filename().string() : GroupKey(h);
	}

	Learned KindDefaults(const std::string& cls)
	{
		Learned l;
		if (cls.find("knot") != std::string::npos) { l.bulge = 0.8f; l.roll = 0.6f; }
		else if (cls.find("flare") != std::string::npos) { l.bulge = 0.5f; l.roll = 0.8f; }
		else if (cls.find("ridged") != std::string::npos) { l.bulge = 0.2f; l.ripple = 0.6f; }
		else { l.bulge = 0.3f; l.roll = 0.3f; }
		return l;
	}

	Learned ShapingRow(const std::string& key, const std::string& cls)
	{
		std::lock_guard lk(g_learnLock);
		learnLoad();
		if (auto it = g_learn.find(key); it != g_learn.end())
			if (auto jt = it->second.find(cls); jt != it->second.end())
				return jt->second;
		return KindDefaults(cls);
	}

	void SetShapingRow(const std::string& key, const std::string& cls, const Learned& l)
	{
		std::lock_guard lk(g_learnLock);
		learnLoad();
		g_learn[key][cls] = l;
		learnSave();
	}

	void ForgetShaping(const std::string& key)
	{
		std::lock_guard lk(g_learnLock);
		learnLoad();
		g_learn.erase(key);
		learnSave();
	}

	std::uint32_t ShapingStamp() { return g_shapingStamp.load(); }

	Learned LearnedFor(std::size_t i, const std::string& cls) { return ShapingRow(ShapingKey(i), cls); }

	Learned BlendedFor(std::size_t i, float tall, int shape, std::string& dominant, float& share)
	{
		static const char*  sizes[3] = { "thin", "normal", "thick" };
		static const float  mid[3] = { 3.0f, 4.6f, 6.2f };   // (the middle of each: thin < 3.6, thick > 5.6 at his lips)
		const std::string   kind = ShaftClass(4.6f, shape).substr(7);   // ("normal-" + the shape)
		int   a = 0;
		float t = 0.0f;
		if (tall <= 0.1f) { a = 1; t = 0.0f; }
		else if (tall <= mid[0]) { a = 0; t = 0.0f; }
		else if (tall >= mid[2]) { a = 1; t = 1.0f; }
		else if (tall < mid[1]) { a = 0; t = (tall - mid[0]) / (mid[1] - mid[0]); }
		else { a = 1; t = (tall - mid[1]) / (mid[2] - mid[1]); }
		const Learned A = LearnedFor(i, std::string(sizes[a]) + "-" + kind), B = LearnedFor(i, std::string(sizes[a + 1]) + "-" + kind);
		dominant = std::string(sizes[t < 0.5f ? a : a + 1]) + "-" + kind;
		share = t < 0.5f ? 1.0f - t : t;
		auto mix = [&](float x, float y) { return x + (y - x) * t; };
		Learned r;
		r.up = mix(A.up, B.up); r.lo = mix(A.lo, B.lo); r.corner = mix(A.corner, B.corner);
		r.stretch = mix(A.stretch, B.stretch); r.throat = mix(A.throat, B.throat);
		r.upD = mix(A.upD, B.upD); r.loD = mix(A.loD, B.loD); r.cornerD = mix(A.cornerD, B.cornerD);
		r.bulge = mix(A.bulge, B.bulge); r.roll = mix(A.roll, B.roll); r.ripple = mix(A.ripple, B.ripple);
		r.scenes = std::max(A.scenes, B.scenes);
		return r;
	}

	bool ExportShaping(const std::string& key, std::string& where)
	{
		std::lock_guard lk(g_learnLock);
		learnLoad();
		std::string safe = key;
		for (auto& ch : safe)
			if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == ' ' || ch == '-' || ch == '_' || ch == '(' || ch == ')')) ch = '_';
		std::error_code ec;
		std::filesystem::create_directories("Data/SKSE/Plugins/DeepFit/Shared", ec);
		const std::string f = "Data/SKSE/Plugins/DeepFit/Shared/Shaping - " + safe + ".ini";
		std::ofstream o(f, std::ios::binary | std::ios::trunc);
		if (!o)
			return false;
		o << "; DeepFit 1.2.16 - shared schlong shaping rows for \"" << key << "\". Drop in Data\\SKSE\\Plugins\\DeepFit\\Shared and use Import on the\r\n"
		  << "; Schlong shaping page (any head group). Columns as in Shaping.ini.\r\n\r\n[Rows]\r\n";
		if (auto it = g_learn.find(key); it != g_learn.end())
			for (auto& [cls, l] : it->second)
				o << cls << " = " << std::format("{:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {} {}", l.up, l.lo, l.corner, l.stretch, l.throat, l.upD, l.loD,
					l.cornerD, l.bulge, l.roll, l.ripple, l.scenes, l.locked ? 1 : 0) << "\r\n";
		where = f;
		return true;
	}

	std::vector<std::string> SharedShaping()
	{
		std::vector<std::string> out;
		std::error_code ec;
		if (std::filesystem::is_directory("Data/SKSE/Plugins/DeepFit/Shared", ec))
			for (auto& e : std::filesystem::directory_iterator("Data/SKSE/Plugins/DeepFit/Shared", ec))
				if (e.is_regular_file() && e.path().filename().string().rfind("Shaping - ", 0) == 0)
					out.push_back(e.path().filename().string());
		return out;
	}

	bool ImportShaping(const std::string& key, const std::string& file, std::string& report)
	{
		std::ifstream in(std::filesystem::path("Data/SKSE/Plugins/DeepFit/Shared") / file);
		if (!in) {
			report = "Could not read " + file + ".";
			return false;
		}
		std::lock_guard lk(g_learnLock);
		learnLoad();
		std::string line;
		int         n = 0;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			const auto eq = line.find('=');
			if (line.empty() || line[0] == ';' || line[0] == '[' || eq == std::string::npos) continue;
			std::string cls = line.substr(0, eq);
			while (!cls.empty() && cls.back() == ' ') cls.pop_back();
			Learned l;
			int     lockedI = 0;
			std::istringstream v(line.substr(eq + 1));
			v >> l.up >> l.lo >> l.corner >> l.stretch >> l.throat >> l.upD >> l.loD >> l.cornerD >> l.bulge >> l.roll >> l.ripple >> l.scenes >> lockedI;
			l.locked = lockedI != 0;
			g_learn[key][cls] = l;
			++n;
		}
		learnSave();
		report = std::format("\"{}\": {} row(s) taken from {}.", key, n, file);
		return true;
	}

	void Learn(std::size_t i, const std::string& cls, float gapUp, float gapLo, float gapCorner, float deepUp, float deepLo, float deepCorner, int readings, std::string& report)
	{
		if (i >= g_heads.size() || g_heads[i].locked)   // (a locked head learns nothing)
			return;
		const Config& c = g_heads[i].cfg;
		const float   tgt = c.lipMargin + std::max(c.stretch, 0.0f);
		const std::string key = ShapingKey(i);
		std::lock_guard lk(g_learnLock);
		learnLoad();
		if (!g_learn[key].contains(cls))
			g_learn[key][cls] = KindDefaults(cls);
		Learned& l = g_learn[key][cls];
		if (l.locked) {
			report = std::format("{} - {} is set by hand (locked) - not changed", key, cls);
			return;
		}
		// each scene moves it half way towards what would have put the lips on the shaft, at most 0.4 a scene and 1.5 in all;
		// a reading far off (over 3 units - not his lip on the shaft) is left out
		auto step = [](float& v, float err) {
			if (std::fabs(err) > 3.0f || std::fabs(err) < 0.08f) return;
			v = std::clamp(v + std::clamp(0.5f * err, -0.4f, 0.4f), -1.5f, 1.5f);
		};
		if (!std::isnan(gapUp)) step(l.up, gapUp - tgt);
		if (!std::isnan(gapLo)) step(l.lo, gapLo - tgt);
		if (!std::isnan(gapCorner) && gapCorner != 0.0f) step(l.corner, gapCorner - tgt);
		// the deep strokes' own columns: what is still off on top of the above while he is deep
		if (!std::isnan(deepUp)) step(l.upD, deepUp - tgt);
		if (!std::isnan(deepLo)) step(l.loD, deepLo - tgt);
		if (!std::isnan(deepCorner) && deepCorner != 0.0f) step(l.cornerD, deepCorner - tgt);
		++l.scenes;
		learnSave();
		auto g = [](float v) { return std::isnan(v) ? std::string("-") : std::format("{:+.2f}", v); };
		report = std::format("learned for {} ({}, from {}): upper {:+.2f}, lower {:+.2f}, corners {:+.2f}; deep upper {:+.2f}, lower {:+.2f}, corners {:+.2f} ({} scenes; this one {} readings, the lips {} / {} / {} off the shaft, deep {} / {} / {}; - = too few readings)",
			key, cls, g_heads[i].name, l.up, l.lo, l.corner, l.upD, l.loD, l.cornerD, l.scenes, readings, g(gapUp), g(gapLo), g(gapCorner), g(deepUp), g(deepLo), g(deepCorner));
	}

	std::vector<std::pair<std::string, Learned>> LearnedAll(std::size_t i)
	{
		std::lock_guard lk(g_learnLock);
		learnLoad();
		std::vector<std::pair<std::string, Learned>> out;
		if (auto it = g_learn.find(ShapingKey(i)); it != g_learn.end())
			for (auto& kv : it->second)
				if (kv.second.set()) out.push_back(kv);
		return out;
	}

	void ForgetLearned(std::size_t i) { ForgetShaping(ShapingKey(i)); }

	void SetOwnShaping(std::size_t i, bool on)
	{
		if (i >= g_heads.size())
			return;
		setHeadKey(g_heads[i].file, "OwnShaping", on ? "1" : "0");
		g_heads[i].ownShaping = on;
		++g_shapingStamp;
	}

	constexpr float kSnoutLipDown = 1.0f;    // 1.2.16: furthest a snout's upper lip bones are pulled down
	constexpr float kSnoutLipClose = 2.6f;   //         and how hard its upper lip closes at most
	void ApplyLearned(Config& c, const Learned& l, float deep, bool rigged)
	{
		if (!l.set())
			return;
		deep = std::clamp(deep, 0.0f, 1.0f);
		const float up = l.up + l.upD * deep, lo = l.lo + l.loD * deep, corner = l.corner + l.cornerD * deep;
		c.upperLipDown += up;   // (+ = further down onto the shaft)
		// 1.2.16: a snout's upper lip bones sit on its sides - pulled down hard they drag the whole front of the snout down
		// with them (stretched from the nose). The front comes down by tilting the upper jaw instead (calibration).
		if (c.upperJawDown > 0.0f)
			c.upperLipDown = std::min(c.upperLipDown, kSnoutLipDown);
		c.upperLipDown = std::max(c.upperLipDown, c.upperLipMin);   // (1.2.16b: this head's floor)
		if (lo >= 0.0f)
			c.lowerLipUp += lo;
		else {   // the lower lip pressed into the shaft: the jaw drops further with it (a rigged head: the lip itself may go further), the lip pushed up less
			if (rigged)
				c.lowerLipMax = std::clamp(c.lowerLipMax + (-lo), 0.5f, 6.0f);
			else
				c.jawFollow = std::clamp(c.jawFollow + (-lo) / std::max(c.lowerLipMax, 1.0f), 0.0f, 2.0f);
			c.lowerLipUp = std::max(0.0f, c.lowerLipUp + lo);
		}
		if (corner > 0.0f)
			c.cornerClose = std::clamp(c.cornerClose * (1.0f + 0.4f * corner), 1.0f, 4.0f);
		else if (corner < 0.0f)   // (1.2.16b: closing in less, not "Corners spread units" lowered - see ApplySceneCalibration)
			c.cornerClose = std::clamp(c.cornerClose * (1.0f + 0.4f * corner), 1.0f, 4.0f);
		c.stretch = std::clamp(c.stretch + l.stretch, -1.0f, 1.0f);
		c.throatShapeGain = std::clamp(c.throatShapeGain * (1.0f + l.throat), 0.1f, 6.0f);
	}

	namespace { const char* sharedDir() { return "Data/SKSE/Plugins/DeepFit/Shared"; } }
	bool ExportHead(std::size_t i, std::string& where)
	{
		if (i >= g_heads.size())
			return false;
		const auto& h = g_heads[i];
		std::error_code ec;
		std::filesystem::create_directories(sharedDir(), ec);
		const auto stem = std::filesystem::path(h.file).stem().string();
		const std::string f = (std::filesystem::path(sharedDir()) / (stem + ".ini")).string();
		{
			std::ofstream o(f, std::ios::binary | std::ios::trunc);
			if (!o)
				return false;
			o << "; DeepFit 1.2.16 - shared head settings for \"" << h.name << "\" (" << std::filesystem::path(h.file).filename().string() << ").\r\n"
			  << "; Drop this file in Data\\SKSE\\Plugins\\DeepFit\\Shared and use Import on the Calibrate page with that head on.\r\n"
			  << "; Head = " << std::filesystem::path(h.file).filename().string() << "\r\n\r\n[Settings]\r\n";
		}
		if (!h.cfg.saveTo(f, true))
			return false;
		where = f;
		return true;
	}

	std::vector<std::string> SharedFor(std::size_t i)
	{
		std::vector<std::string> out;
		if (i >= g_heads.size())
			return out;
		const std::string mine = lower(std::filesystem::path(g_heads[i].file).filename().string());
		std::error_code ec;
		if (!std::filesystem::is_directory(sharedDir(), ec))
			return out;
		for (auto& e : std::filesystem::directory_iterator(sharedDir(), ec)) {
			if (!e.is_regular_file() || lower(e.path().extension().string()) != ".ini")
				continue;
			std::ifstream in(e.path());
			std::string   line;
			for (int n = 0; n < 6 && std::getline(in, line); ++n)
				if (const auto p = line.find("; Head = "); p != std::string::npos) {
					std::string hd = line.substr(p + 9);
					while (!hd.empty() && (hd.back() == '\r' || hd.back() == ' ')) hd.pop_back();
					if (lower(hd) == mine)
						out.push_back(e.path().filename().string());
					break;
				}
		}
		return out;
	}

	bool ImportHead(std::size_t i, const std::string& file, std::string& report)
	{
		if (i >= g_heads.size())
			return false;
		auto&  h = g_heads[i];
		Config in = h.cfg;
		in.ownFile.clear();
		in.npcKey.clear();
		if (!in.loadFile((std::filesystem::path(sharedDir()) / file).string(), true)) {
			report = "Could not read " + file + ".";
			return false;
		}
		g_undo.clear();
		remember(h.file);
		for (auto& [k, v] : in.keyValues(true))
			h.cfg.applyKey(k, v);
		h.cfg.save();
		report = h.name + ": settings taken from " + file + " (Undo puts them back).";
		return true;
	}

	std::string GroupKey(const HeadProfile& h)
	{
		const std::string stem = std::filesystem::path(!h.settingsFrom.empty() ? h.settingsFrom : h.file).stem().string();
		if (!h.type.empty() && h.type != "High Poly Head" && h.type != "The game's own heads")
			return h.type + " - " + stem;
		return stem;
	}

	std::vector<std::string> GroupKeys()
	{
		std::vector<std::string> out;
		for (const auto& h : g_heads)
			if (!h.hidden)
				if (const auto k = GroupKey(h); !k.empty() && std::find(out.begin(), out.end(), k) == out.end())
					out.push_back(k);
		std::sort(out.begin(), out.end());
		return out;
	}

	bool GroupDefaultExists(const std::string& key) { return std::filesystem::exists(groupFile(key)); }

	bool CalibrateHead(std::size_t i, bool feel, std::string& report)
	{
		if (i >= g_heads.size())
			return false;
		auto&      h = g_heads[i];
		const auto m = DeepFit::MeasureHead(i);
		if (!m.ok) {
			report = h.name + ": " + m.why;
			return false;
		}
		g_undo.clear();
		remember(h.file);
		const Ref    ref = reference();
		const Config before = h.cfg;
		applyMeasure(h.cfg, m, ref, feel, !h.rig.empty());
		h.cfg.save();
		report = describe(h, m, before) + (feel ? " (and its reach / closing settings, scaled to its mouth)" : "");
		logs::info("DeepFit: calibrated {} (measured from {}: jaw {:.2f}, widen {:.2f}, stretch {:.2f}, span {:.2f}, corner rig {:.2f})", report, m.tri, m.jaw,
			m.widen, m.stretch, m.span, m.cornerRig);
		return true;
	}

	bool CalibrateGroup(const std::string& key, bool feel, bool allHeads, std::string& report)
	{
		std::vector<std::size_t>                                    members;
		std::vector<std::pair<std::size_t, DeepFit::MouthMeasure>> measured;
		std::vector<std::string>                                    failed;
		for (std::size_t i = 0; i < g_heads.size(); ++i)
			if (!g_heads[i].hidden && GroupKey(g_heads[i]) == key) {
				members.push_back(i);
				if (auto m = DeepFit::MeasureHead(i); m.ok)
					measured.emplace_back(i, m);
				else
					failed.push_back(g_heads[i].name);
			}
		if (measured.empty()) {
			report = "No head of \"" + key + "\" could be measured" + (failed.empty() ? std::string(".") : " (" + failed.front() + "...).");
			return false;
		}
		g_undo.clear();
		const Ref ref = reference();
		// the group's default: as it was, or (new) the reference head's settings when it is in this group, else the first head's
		Config g;
		if (!loadGroup(key, g)) {
			const int r = referenceHead();
			g = (r >= 0 && GroupKey(g_heads[r]) == key) ? g_heads[r].cfg : g_heads[measured.front().first].cfg;
		}
		auto median = [&](float DeepFit::MouthMeasure::*f) {
			std::vector<float> v;
			for (auto& [i, m] : measured) v.push_back(m.*f);
			std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
			return v[v.size() / 2];
		};
		DeepFit::MouthMeasure mid;
		mid.ok = true;
		mid.jaw = median(&DeepFit::MouthMeasure::jaw);
		mid.widen = median(&DeepFit::MouthMeasure::widen);
		mid.stretch = median(&DeepFit::MouthMeasure::stretch);
		mid.span = median(&DeepFit::MouthMeasure::span);
		mid.cornerRig = median(&DeepFit::MouthMeasure::cornerRig);
		bool rigged = false;
		for (auto& [i, m] : measured) rigged |= !g_heads[i].rig.empty();
		applyMeasure(g, mid, ref, feel, rigged);
		saveGroup(key, g);
		int followers = 0;
		// (measuring only reads the heads' shapes - no head is changed unless it follows the default, or "every head" is ticked)
		for (auto i : members)
			if (allHeads || g_heads[i].followGroup) {
				takeGroup(i, g, ref);
				++followers;
			}
		report = std::format("\"{}\": its default set from {} measured head(s) - jaw {:.2f}, lips {:.2f}, corners {:.2f}{}; {} head(s) took it{}, {} kept their own settings{}",
			key, measured.size(), g.jawUnits, g.lipUnits, g.widenUnits, rigged ? std::format(", corner strength x{:.2f}", g.rigCornerGain) : std::string(), followers,
			allHeads ? " (every head of the group)" : " (those following the default)", members.size() - followers,
			failed.empty() ? std::string(".") : std::format(" ({} could not be measured).", failed.size()));
		logs::info("DeepFit: calibrated group {}", report);
		return true;
	}

	bool SaveAsGroupDefault(std::size_t i, std::string& report)
	{
		if (i >= g_heads.size())
			return false;
		g_undo.clear();
		const std::string key = GroupKey(g_heads[i]);
		const Config      g = g_heads[i].cfg;
		saveGroup(key, g);
		const Ref ref = reference();
		int       n = 0;
		for (std::size_t j = 0; j < g_heads.size(); ++j)
			if (j != i && !g_heads[j].hidden && g_heads[j].followGroup && GroupKey(g_heads[j]) == key) {
				takeGroup(j, g, ref);
				++n;
			}
		report = std::format("\"{}\"'s settings are now the \"{}\" default; {} following head(s) took them.", g_heads[i].name, key, n);
		return true;
	}

	void SetLocked(std::size_t i, bool on)
	{
		if (i >= g_heads.size())
			return;
		setHeadKey(g_heads[i].file, "Locked", on ? "1" : "0");
		g_heads[i].locked = on;
	}

	void SetFollowGroup(std::size_t i, bool on)
	{
		if (i >= g_heads.size())
			return;
		auto& h = g_heads[i];
		g_undo.clear();
		remember(h.file);
		setHeadKey(h.file, "FollowGroup", on ? "1" : "0");
		h.followGroup = on;
		Config g;
		if (on && loadGroup(GroupKey(h), g))
			takeGroup(i, g, reference());
	}

	namespace
	{
		// 1.2.16: settings that cannot be right for this kind of head, put right by either part of the calibration (and
		// said so in its report): a rigged head (COR...) moves its lips exactly as DeepFit's bones say, so the High Poly
		// Head's make-up for half-weighted lips overshoots on it; and a throat that hardly swells at all
		std::string sanity(HeadProfile& h)
		{
			Config&     c = h.cfg;
			std::string fixed;
			auto        set = [&](const char* name, float& v, float to) {
                if (std::fabs(v - to) < 0.005f) return;
                fixed += std::format("{}{} {:.2f} -> {:.2f}", fixed.empty() ? "" : ", ", name, v, to);
                v = to;
			};
			if (!h.rig.empty()) {
				if (c.upperLipClose > 1.0f) set("Upper lip closes", c.upperLipClose, 1.0f);
				if (c.lowerLipClose > 1.0f) set("Lower lip closes", c.lowerLipClose, 1.0f);
				if (c.upperLipDown > 0.8f) set("Upper lip pulled down", c.upperLipDown, 0.8f);
				if (c.upperLipMax < 1.8f) set("Upper lip: furthest it moves", c.upperLipMax, 1.8f);
				if (c.lowerLipMax < 2.5f) set("Lower lip: furthest it moves", c.lowerLipMax, 2.5f);
				if (c.rigCornerGain > 2.0f) set("Corner strength", c.rigCornerGain, 1.5f);   // 1.2.16 (1.2.16b: past 2 the corners overshoot)
			}
			if (c.upperLipDown < c.upperLipMin) set("Upper lip pulled down", c.upperLipDown, c.upperLipMin);   // 1.2.16b: this head's floor
			if (h.cfg.upperJawDown > 0.0f) {   // a snout (kSnoutLipDown)
				if (c.upperLipDown > kSnoutLipDown) set("Upper lip pulled down", c.upperLipDown, kSnoutLipDown);
				if (c.upperLipClose > kSnoutLipClose) set("Upper lip closes", c.upperLipClose, kSnoutLipClose);
				// 1.2.16b: its jaw bones dropped further than the inside of the mouth can stretch - it tears along its sides
				if (c.jawFollow > 1.2f) set("Jaw drops with the lower lip", c.jawFollow, 1.0f);
				if (c.jawFollowMax > 3.5f) set("Jaw drops at most", c.jawFollowMax, 3.2f);
			}
			if (c.throatShape && c.throatShapeGain < 0.8f) set("Throat swells per unit of shaft", c.throatShapeGain, 1.0f);
			if (c.minOpen > 1.0f) set("Lips open at least", c.minOpen, 1.0f);
			return fixed.empty() ? std::string() : " Also put right (they cannot be right for this head): " + fixed + ".";
		}
	}

	// 1.2.16z: calibration in parts (see Heads.h) - which settings each part may change
	namespace {
		using FM = float Config::*;
		const std::vector<FM>& stageFields(int st)
		{
			static const std::vector<FM> jaw{ &Config::jawUnits, &Config::jawFollow, &Config::jawFollowMax, &Config::lowerLipUp };
			static const std::vector<FM> lips{ &Config::upperLipDown, &Config::upperLipClose, &Config::upperLipMax, &Config::lowerLipClose, &Config::lowerLipMax,
				&Config::smoothSpeed, &Config::upperJawDown, &Config::lipWrap, &Config::lipZip };
			static const std::vector<FM> corners{ &Config::cornerClose, &Config::cornerCloseMax, &Config::cornerPull };
			static const std::vector<FM> throat{ &Config::throatFrom, &Config::throatShapeGain, &Config::throatShapeMax };
			static const std::vector<FM> shaping{ &Config::upperLipOntoDown, &Config::upperLipSkin };   // (1.2.16z: the skin - the lip as it looks)
			static const std::vector<FM> none;
			switch (st) {
			case kStJaw: return jaw;
			case kStLips: return lips;
			case kStCorners: return corners;
			case kStThroat: return throat;
			case kStShaping: return shaping;
			default: return none;
			}
		}
		struct StageMem { int state = 0; float err = -1.0f; bool have = false; Config before; std::string last; int disp = 0; };
		std::map<std::string, std::array<StageMem, 5>> g_stageMem;   // by head file - this session
		int stageIdx(int st) { return st == kStJaw ? 0 : st == kStShaping ? 1 : st == kStLips ? 2 : st == kStCorners ? 3 : 4; }   // (1.2.16z: in the order they run - shaping second)
	}
	const char* CalStageName(int st)
	{
		switch (st) {
		case kStJaw: return "Jaw";
		case kStLips: return "Lip movement";
		case kStCorners: return "Corners";
		case kStThroat: return "Throat";
		case kStShaping: return "Lip shaping";
		default: return "?";
		}
	}
	StageStatus CalStageStatus(std::size_t i, int st)
	{
		StageStatus out;
		if (i >= g_heads.size())
			return out;
		auto it = g_stageMem.find(g_heads[i].file);
		if (it == g_stageMem.end())
			return out;
		const auto& m = it->second[stageIdx(st)];
		out.state = m.state;
		out.last = m.last;
		out.disp = m.disp;
		return out;
	}
	void ResetCalStages(std::size_t i)
	{
		if (i < g_heads.size())
			g_stageMem.erase(g_heads[i].file);
	}

	bool ApplySceneCalibration(std::size_t i, float gapUp, float gapLo, float gapCorner, float shaftTall, float maxStep, const ThroatReading& th, std::string& report)
	{
		const float rawUp = gapUp;
		if (i >= g_heads.size())
			return false;
		if (g_heads[i].locked) {   // 1.2.16
			report = g_heads[i].name + " is locked - nothing changed (untick \"Lock this head's settings\" to calibrate it).";
			return false;
		}
		auto& h = g_heads[i];
		g_undo.clear();
		remember(h.file);
		Config&      c = h.cfg;
		const Config before = c;
		// 1.2.16z: his upper lip's skin read pressed into the shaft while its lip point (its bones) reads clear of it: the skin
		// hangs below the bones (High Poly Head's man: -1.1 into the shaft with its point +0.2 off, run after run - lifting
		// the lip by its settings moved the point, not the gap between them). "Upper lip: skin below its bones" takes that gap
		// (a step at a time) and the upper lip's other settings are left alone this run
		std::string upNote;
		// (1.2.16z: switched off after one test - set to 1.2 from it, his upper lip then floated 2.2 above the shaft: the lip's own
		// reading on High Poly Head's man is not where the skin is either. The slider is set by hand.)
		constexpr bool kSkinAuto = false;
		if (kSkinAuto && (th.stages & (kStLips | kStShaping)) && th.nUpPoint >= 30 && std::fabs(gapUp) < 6.0f && c.lipWrap <= 0.0f) {
			const float tgt0 = c.lipMargin + std::max(c.stretch, 0.0f);
			const float hang = th.upPoint - gapUp;   // (how far the skin sits below the point)
			if (gapUp < tgt0 - 0.12f && hang > 0.3f) {
				const float st0 = std::clamp(maxStep, 0.5f, 1.0f);
				const float add = std::min({ tgt0 - gapUp, hang, st0 });
				c.upperLipSkin = std::clamp(c.upperLipSkin + add, 0.0f, 2.0f);
				// (the bones may move that much further than "furthest it moves" - the fitting adds it to the most they go)
				upNote = std::format(" His upper lip's skin read {:+.2f} off the shaft while its point read {:+.2f} - the skin hangs below its bones.", gapUp, th.upPoint);
				gapUp = 99.0f;   // (its other settings left as they are this run)
			}
		}
		const float  tgt = c.lipMargin + std::max(c.stretch, 0.0f);   // where DeepFit means each lip to sit off the shaft
		// 1.2.16: a lip found far off the shaft (over 1.5 units) is not trusted - its lip point is likely not where the lips meet
		// the shaft on this head (a snout's corners sit far behind the shaft) - and each step is kept small (press again)
		constexpr float kFar = 1.5f;
		const bool   okU = std::fabs(gapUp) <= kFar, okL = std::fabs(gapLo) <= kFar, okC = gapCorner != 0.0f && std::fabs(gapCorner) <= kFar;
		const float  st = std::clamp(maxStep, 0.5f, 1.0f);   // (1.2.16: a whole scene's readings may move it further than a few seconds')
		// 1.2.16b: a beast's maw - its teeth stand right at his lips: his upper lip pulled down onto the shaft pressed into
		// his teeth (a Khajiit's), and his jaw opened only to the shaft raked it with them (an Argonian's). Both kept that
		// much further off it
		// (1.2.16b: the jaw only - aimed off the shaft with the upper lip too, a Khajiit's upper lip was pulled up off it run after
		// run, its corners flared out)
		const float  tgtU = tgt, tgtL = tgt + th.teethClear;
		const float  eU = okU ? std::clamp(gapUp - tgtU, -st, st) : 0.0f, eL = okL ? std::clamp(gapLo - tgtL, -st, st) : 0.0f,
		             eC = okC ? std::clamp(gapCorner - tgt, -st, st) : 0.0f;
		constexpr float tol = 0.12f;
		const bool   rigged = !h.rig.empty();
		// the jaw: both lips off the shaft - it opens further than DeepFit thinks it does (its units up); the lower lip
		// pressed into the shaft with nothing left to bring up - it opens less (down)
		const bool snoutJawRead = c.upperJawDown > 0.0f && th.nJaw >= 30;   // (1.2.16: a snout's jaw is set from its own reading below)
		if (snoutJawRead) {
		} else if (eU > tol && eL > tol)
			c.jawUnits = std::clamp(c.jawUnits * (1.0f + 0.5f * std::min(eU, eL) / std::max(shaftTall, 1.0f)), 1.0f, 20.0f);
		else if (eL < -tol && c.lowerLipUp <= 0.01f)
			c.jawUnits = std::clamp(c.jawUnits * (1.0f + 0.5f * eL / std::max(shaftTall, 1.0f)), 1.0f, 20.0f);
		// 1.2.16: the upper lip pressed well into the shaft (up to 6 units - the shaft clipping through it): it is pulled down
		// less and may rise further. (One standing far OFF it is still not trusted.)
		const bool wrapped = c.lipWrap > 0.0f;   // (1.2.16b: see below)
		const bool upIn = gapUp < -kFar && gapUp > -6.0f;
		if (upIn && !wrapped) {
			const float need = tgtU - gapUp;
			// 1.2.16z: with "Upper lip: pushed down onto the shaft" on, that push goes first (it is what pressed it in)
			if (const float downNow = c.upperLipOntoDown >= 0.0f ? c.upperLipOntoDown : 0.6f * c.upperLipOnto; downNow > 0.0f && c.upperJawDown <= 0.0f)
				c.upperLipOntoDown = std::max(0.0f, downNow - std::min(need, 2.0f * st));
			c.upperLipDown = std::clamp(c.upperLipDown - std::min(need * 0.7f, st), -2.0f, 3.0f);
			c.upperLipMax = std::clamp(c.upperLipMax + std::min(need, st), 0.5f, 4.0f);
		}
		if (!wrapped && gapUp < -0.3f && gapUp > -6.0f)   // (pressed in at all: room to rise)
			c.upperLipMax = std::clamp(std::max(c.upperLipMax, std::min(c.upperLipMax + 0.3f, 4.0f)), 0.5f, 4.0f);
		// 1.2.16b: a head whose lips wrap round the shaft (its own wrap shapes): where its lips sit is the wrap's doing - pressed
		// in, the wrap is eased off a step (below); its lip settings are left alone (pulled up off the shaft by them, the upper
		// lip bared the front of the gum)
		if (wrapped) {
		} else if (std::fabs(eU) > tol) {   // the upper lip down onto the shaft (or up off it)
			c.upperLipDown = std::clamp(c.upperLipDown + 0.7f * eU, -2.0f, 3.0f);
			if (eU > 0.0f) c.upperLipClose = std::clamp(c.upperLipClose * (1.0f + 0.5f * eU), 1.0f, 3.0f);
		}
		// 1.2.16z: "Upper lip: pushed down onto the shaft" - the upper lip still standing off the shaft once its bones are pulled
		// down about as far as they go: the forced push down takes the rest (half the gap a run); pressed into the shaft with
		// the push on: the push eases off first, before the lip's own settings
		if (!wrapped && c.upperJawDown <= 0.0f) {
			const float downNow = c.upperLipOntoDown >= 0.0f ? c.upperLipOntoDown : 0.6f * c.upperLipOnto;
			if (eU > tol && c.upperLipDown >= 2.5f)
				c.upperLipOntoDown = std::clamp(downNow + std::min(0.5f * eU, 0.5f * st), 0.0f, 3.0f);
			else if (eU < -tol && downNow > 0.0f)
				c.upperLipOntoDown = std::clamp(downNow + std::max(0.5f * eU, -0.5f * st), 0.0f, 3.0f);
		}
		// 1.2.16b: a beast's maw - its teeth and gum stand right behind his upper lip: pushed up further than this it rose
		// past them and his gum showed through his lip (a Khajiit's)
		if (th.teethClear > 0.0f && c.upperLipMax > 1.3f)
			c.upperLipMax = std::max(1.3f, std::min(c.upperLipMax, before.upperLipMax));
		if (c.upperJawDown > 0.0f) {   // (a snout: see kSnoutLipDown - the sanity pass below caps them)
			c.upperLipDown = std::min(c.upperLipDown, kSnoutLipDown);
			c.upperLipClose = std::min(c.upperLipClose, kSnoutLipClose);
		}
		// 1.2.16z: a head without a muzzle (no muzzle / snout / jaw bone found on him) - calibration never lifts his upper lip up off his teeth (below 0); read pressed into
		// the shaft run after run it went to -0.53 and his upper lip stood up above the shaft. (Set lower by hand, it is left.)
		if (!th.muzzle && c.upperJawDown <= 0.0f && c.upperLipDown < 0.0f && c.upperLipDown < before.upperLipDown)
			c.upperLipDown = std::min(before.upperLipDown, 0.0f);
		// 1.2.16b: this head's floor ("UpperLipMin": a Khajiit's upper lip pulled down less than 1.6 left his teeth bare above
		// the shaft) - never set below it
		if (c.upperLipDown < c.upperLipMin)
			c.upperLipDown = std::max(c.upperLipMin, std::min(before.upperLipDown, c.upperLipMin));
		// 1.2.16: a snout (its upper jaw tilts down): the upper lip standing off the shaft (up to 3 units - the front of the
		// snout held up over it) once its lip bones are pulled down as far as they go, or read too far off to trust them -
		// the whole upper jaw tilts down further onto the shaft (1 = 10 degrees; about 0.2 a unit, a step at a time)
		const bool snoutUp = c.upperJawDown > 0.0f && gapUp > tgtU + tol && gapUp < 3.0f && (c.upperLipDown >= kSnoutLipDown - 0.05f || !okU);
		if (snoutUp)
			c.upperJawDown = std::clamp(c.upperJawDown + std::min(0.2f * (gapUp - tgtU), 0.4f * st), 0.0f, 1.0f);
		// 1.2.16: a snout - its lower jaw is what meets the shaft: where the jaw alone puts the lower lip (not its lip bone,
		// which can push the lip up while the jaw hangs open below it). Open past the shaft: the jaw opens less for the same
		// shaft (Jaw units up); short of it, with the lip pressed in: more. Its lip bone is then left as it is.
		std::string jawNote;
		if (snoutJawRead) {
			const float eJ = std::clamp(th.jawGap - tgtL, -st, st);
			// (1.2.16b: the jaw dropped clear of the shaft for his teeth - his lip bone brings his lower lip back up onto it)
			const float eLip = okL ? std::clamp(gapLo - tgt, -st, st) : 0.0f;
			if (th.teethClear > 0.0f && eLip > tol && !wrapped)
				c.lowerLipUp = std::clamp(c.lowerLipUp + 0.7f * eLip, 0.0f, 3.0f);
			// (1.2.16b: the jaw clear of the shaft but the lip pressed into it - his lip closes less hard)
			if (eJ >= -tol && eLip < -tol)
				c.lowerLipClose = std::clamp(c.lowerLipClose * (1.0f + 0.3f * eLip), 1.0f, 3.0f);
			if (eJ > tol || (eJ < -tol && eL < -tol))
				c.jawUnits = std::clamp(c.jawUnits * (1.0f + 0.5f * eJ / std::max(shaftTall, 1.0f)), 1.0f, 20.0f);
			jawNote = std::format(" His jaw alone opens {:+.2f} past the shaft ({} readings).", th.jawGap, th.nJaw);
		} else if (!wrapped && std::fabs(eL) > tol) {   // the lower lip up onto it
			c.lowerLipUp = std::clamp(c.lowerLipUp + 0.7f * eL, 0.0f, 3.0f);
			if (eL > 0.0f) c.lowerLipClose = std::clamp(c.lowerLipClose * (1.0f + 0.5f * eL), 1.0f, 3.0f);
		}
		// 1.2.16: the lower lip pressed well into the shaft (the shaft running through his lower jaw - a snout's jaw shape
		// opens only so far): his jaw bones drop further with the lower lip ("Jaw drops with the lower lip" up, and "Jaw
		// drops at most" if it runs out). A pressed-in reading is trusted up to 6 units (one standing far OFF it is not).
		// (1.2.16b: not a snout whose jaw was read: its jaw already clears the shaft - its lower lip is pressed in by its own lip
		// bone, not a jaw opened too little. Raising the jaw's drop there each run tore the inside of the mouth apart)
		const bool jawIn = !snoutJawRead && gapLo < -0.3f && gapLo > -6.0f;
		if (jawIn) {
			const float need = tgtL - gapLo;   // (how far the lower jaw has to come down)
			if (rigged) {
				// 1.2.16: a rigged head (COR...): its lip and jaw are separate points driving its shapes - a jaw dropped
				// further than the lip may go left the middle of the lip folded up above it. The lip itself may go further.
				c.lowerLipMax = std::clamp(c.lowerLipMax + std::min(need, st), 0.5f, 6.0f);
			} else {
				c.jawFollow = std::clamp(c.jawFollow + std::min(need / std::max(c.lowerLipMax, 1.0f), st), 0.0f, 2.0f);
				if (need > 0.5f)
					c.jawFollowMax = std::clamp(c.jawFollowMax + std::min(need, st), 0.0f, 5.0f);
			}
		}
		bool cornersBeside = false;
		if (okC && std::fabs(eC) > tol) {
			if (eC > 0.0f && th.teethClear > 0.0f) {
				// (1.2.16b: a cat's or a snout's corners sit beside or behind the shaft - read off it however hard they close.
				// Closed harder each run, they pulled in past the skin of his upper lip next to them (left standing out as a
				// flap). Left as they are)
				cornersBeside = true;
			} else if (eC > 0.0f) {   // the corners stand off the shaft's sides: closed in harder (a rigged head's carry more of their bone)
				// 1.2.16z: closing as hard as they go (x3 or more) and still off its sides: "Corners drawn in round the shaft"
				// draws his face's corners in the rest (a person's mouth: an O round the shaft, not a pointed oval)
				if (c.cornerClose >= 3.0f && th.teethClear <= 0.0f)
					c.cornerPull = std::clamp(c.cornerPull + std::min(0.5f * eC, 0.5f * st), 0.0f, 2.0f);
				c.cornerClose = std::clamp(c.cornerClose * (1.0f + 0.4f * eC), 1.0f, 4.0f);
				// (1.2.16b: and may close in further - "Corners close in at most" was what held a Khajiit's corners out)
				if (c.cornerCloseMax > 0.0f)
					c.cornerCloseMax = std::clamp(c.cornerCloseMax + std::min(eC, st), 0.5f, 5.0f);
				// (1.2.16b: a cat's or a snout's corners sit behind the shaft - read off it however hard they close; closed
				// harder than this they dragged the corners of his upper lip out and down instead)
				if (th.teethClear > 0.0f) {
					c.cornerClose = std::min(c.cornerClose, std::max(2.5f, before.cornerClose < 2.5f ? 2.5f : std::min(before.cornerClose, 2.5f)));
					if (c.cornerCloseMax > 0.0f) c.cornerCloseMax = std::min(c.cornerCloseMax, 2.0f);
				}
				// (1.2.16b: a rigged head's corner strength is left as part 1 set it - raised here it went to 2, past the shaft)
			} else if (c.cornerPull > 0.0f && th.teethClear <= 0.0f) {   // 1.2.16z: pressed in with them drawn in: that eases off first
				c.cornerPull = std::clamp(c.cornerPull + std::max(0.5f * eC, -0.5f * st), 0.0f, 2.0f);
			} else {   // inside its sides: they close in less hard (and less far)
				// (1.2.16b: not "Corners spread units" any more - that is the head's own shape, measured in step 2: lowered
				// here (2.27 -> 1.7 on High Poly Head's man) the corners spread so far the inside of the mouth came out
				// through his cheeks)
				c.cornerClose = std::clamp(c.cornerClose * (1.0f + 0.4f * eC), 1.0f, 4.0f);
				if (c.cornerCloseMax > 0.0f)
					// (1.2.16z: never below 1 by calibration - read inside the shaft run after run (a full rolled-out lip
					// counted as his corners), it went 1.45 -> 0.87 -> 0.30 and his corners hardly closed at all)
					c.cornerCloseMax = std::clamp(c.cornerCloseMax + std::max(eC, -st), th.muzzle ? 0.3f : std::min(1.0f, before.cornerCloseMax), 5.0f);
			}
		}
		// 1.2.16z: the lips lagging behind the shaft - on fast strokes a lip read inside it more than 15% of the time: they follow
		// faster ("Smooth speed" up a quarter, at most 60)
		if (th.nFast >= 20 && th.nFastIn * 100 > th.nFast * 15)
			c.smoothSpeed = std::clamp(c.smoothSpeed * 1.25f, 5.0f, 60.0f);
		// 1.2.16: the throat (when ticked). Poking out just before the swelling starts: it starts sooner (Throat starts at,
		// down). Poking out along the swelling: it swells more per unit of shaft (and may swell further). The skin standing
		// well clear of the shaft (over a unit): it swells less. A step at a time, like the lips.
		std::string thNote;
		if (th.on) {
			if (th.nPre >= 30 && th.pre > 0.15f)
				c.throatFrom = std::clamp(c.throatFrom - std::min(th.pre + 0.5f, st * 2.0f), 2.0f, 20.0f);
			if (th.nPoke >= 30) {
				if (th.poke > 0.15f) {
					c.throatShapeGain = std::clamp(c.throatShapeGain * (1.0f + std::min(0.5f * th.poke, 0.5f * st)), 0.2f, 5.0f);
					c.throatShapeMax = std::clamp(std::max(c.throatShapeMax, c.throatShapeMax + std::min(th.poke, st)), 0.5f, 8.0f);
				} else if (th.poke < -1.0f && c.throatShapeGain > 1.0f)   // (1.2.16: never below 1 by itself - the skin it reads may be his chin or beard)
					c.throatShapeGain = std::max(1.0f, c.throatShapeGain * (1.0f - std::min(0.1f * (-th.poke - 1.0f), 0.15f)));
			}
			thNote = std::format(" Throat: the shaft's front {} before the swelling ({} readings) and {} along it ({} readings).",
				th.nPre ? std::format("{:+.2f} past his neck", th.pre) : std::string("never reached"), th.nPre,
				th.nPoke ? std::format("{:+.2f} past his neck", th.poke) : std::string("never reached"), th.nPoke);
		}
		// 1.2.16b: a snout's wrap / zip - its lips read pressed into the shaft with them on: they are eased off a step
		// (rather than the lips pulled away by the other settings)
		if (c.lipWrap > 0.0f && (gapUp < -0.3f || gapLo < -0.3f) && gapUp > -6.0f && gapLo > -6.0f)
			c.lipWrap = std::max(0.0f, c.lipWrap - 0.1f);
		if (c.lipZip > 0.0f && okC && gapCorner < -0.3f)
			c.lipZip = std::max(0.0f, c.lipZip - 0.1f);
		// 1.2.16z: his upper lip pushed forward along the shaft ("Upper lip: pushed down onto the shaft"'s forward half) with
		// none of the push down left stood straight out over the shaft like a beak (calibration took the down push 1.31 -> 0
		// for a lip that was in the shaft by its skin, not by the push): the down push is kept to at least 0.6 x the forward one
		if (!th.muzzle && c.upperLipOnto > 0.0f && c.upperLipOntoDown >= 0.0f) {
			const float floorD = std::min(0.6f * c.upperLipOnto, before.upperLipOntoDown >= 0.0f ? before.upperLipOntoDown : 0.6f * c.upperLipOnto);
			c.upperLipOntoDown = std::max(c.upperLipOntoDown, floorD);
		}
		// 1.2.16z: calibration in parts - only the parts asked for keep their changes; each checks its own last change first
		std::string stageNote;
		{
			const float far6 = 6.0f;
			auto absE = [](float g, float t) { return std::fabs(g - t); };
			float errOf[5] = { -1, -1, -1, -1, -1 };
			// (indexed by stageIdx: jaw, shaping, lips, corners, throat)
			if (std::fabs(gapLo) < far6) errOf[0] = absE(gapLo, tgtL);
			{
				float sum = 0.0f; int n = 0;
				if (std::fabs(rawUp) < far6) { sum += absE(rawUp, tgtU); ++n; }
				if (std::fabs(gapLo) < far6) { sum += absE(gapLo, tgtL); ++n; }
				if (n) errOf[2] = sum / n;
			}
			if (okC) errOf[3] = absE(gapCorner, tgt);
			if (th.on && (th.nPre >= 30 || th.nPoke >= 30)) errOf[4] = (th.nPre >= 30 ? std::max(th.pre, 0.0f) : 0.0f) + (th.nPoke >= 30 ? std::max(th.poke, 0.0f) : 0.0f);
			if (std::fabs(rawUp) < far6) errOf[1] = absE(rawUp, tgtU);
			auto& mem = g_stageMem[h.file];
			// where each part stands, for the Calibrate page: a full run sets them all; a part run by itself has just run, the
			// parts before it not run by themselves were skipped, and the parts after it that had run need running again
			if (th.stages == kStAll)
				for (auto& m : mem) m.disp = 1;
			else {
				int k = -1;
				for (int st : { kStJaw, kStShaping, kStLips, kStCorners, kStThroat }) if (th.stages == st) k = stageIdx(st);
				if (k >= 0)
					for (int j = 0; j < 5; ++j) {
						if (j == k) mem[j].disp = 2;
						else if (j < k && mem[j].disp != 2 && mem[j].disp != 4) mem[j].disp = 3;
						else if (j > k && (mem[j].disp == 2 || mem[j].disp == 3)) mem[j].disp = 4;
					}
			}
			for (int st : { kStJaw, kStLips, kStCorners, kStThroat, kStShaping }) {
				const auto& fs = stageFields(st);
				auto&       m = mem[stageIdx(st)];
				if (!(th.stages & st)) {   // not asked for: as it was
					for (auto f : fs) c.*f = before.*f;
					continue;
				}
				const float e = errOf[stageIdx(st)];
				if (st == kStThroat && !th.on) {   // (the throat was not watched this time)
					for (auto f : fs) c.*f = before.*f;
					continue;
				}
				if (e < 0.0f) {   // nothing to go on (a throat with no deep strokes, a lip never over the shaft)
					for (auto f : fs) c.*f = before.*f;
					m.state = 4;
					m.last = "no readings this scene";
					stageNote += std::format(" {}: no readings - unchanged.", CalStageName(st));
					continue;
				}
				// its own last change made it worse (further off than before it): put back, nothing new this time
				if (m.have && m.err >= 0.0f && e > m.err + 0.15f) {
					for (auto f : fs) c.*f = m.before.*f;
					m.state = 3;
					m.last = std::format("last change made it worse ({:.2f} -> {:.2f} off) - put back", m.err, e);
					m.have = false;
					stageNote += std::format(" {}: its last change made it worse ({:.2f} -> {:.2f} off) - put back.", CalStageName(st), m.err, e);
					continue;
				}
				bool changed = false;
				for (auto f : fs) changed |= std::fabs(c.*f - before.*f) > 0.005f;
				m.have = changed;
				m.before = before;
				m.err = e;
				m.state = changed ? 1 : 2;
				m.last = changed ? std::format("changed ({:.2f} off) - run it again in another scene", e) : std::format("settled ({:.2f} off)", e);
				if (!changed)
					stageNote += std::format(" {}: settled.", CalStageName(st));
			}
		}
		const std::string sane = sanity(h);
		c.save();
		std::string ch;
		auto note = [&](const char* n, float a, float b) { if (std::fabs(a - b) > 0.005f) ch += std::format("{}{} {:.2f} -> {:.2f}", ch.empty() ? "" : ", ", n, a, b); };
		note("Jaw units", before.jawUnits, c.jawUnits);
		note("Upper lip pulled down", before.upperLipDown, c.upperLipDown);
		if (c.cornerPull != before.cornerPull)   // 1.2.16z
			note("Corners drawn in round the shaft", before.cornerPull, c.cornerPull);
		if (c.smoothSpeed != before.smoothSpeed)
			note("How fast the lips follow", before.smoothSpeed, c.smoothSpeed);
		if (c.upperLipSkin != before.upperLipSkin)   // 1.2.16z
			note("Upper lip: skin below its bones", before.upperLipSkin, c.upperLipSkin);
		if (c.upperLipOntoDown != before.upperLipOntoDown)   // 1.2.16z
			note("Upper lip: pushed down onto the shaft", before.upperLipOntoDown >= 0.0f ? before.upperLipOntoDown : 0.6f * before.upperLipOnto, c.upperLipOntoDown);
		note("Upper lip closes", before.upperLipClose, c.upperLipClose);
		note("Upper lip: furthest it moves", before.upperLipMax, c.upperLipMax);
		note("Upper jaw tilts down", before.upperJawDown, c.upperJawDown);
		note("Lower lip pushed up", before.lowerLipUp, c.lowerLipUp);
		note("Lower lip closes", before.lowerLipClose, c.lowerLipClose);
		note("Jaw drops with the lower lip", before.jawFollow, c.jawFollow);
		note("Jaw drops at most", before.jawFollowMax, c.jawFollowMax);
		note("Lower lip: furthest it moves", before.lowerLipMax, c.lowerLipMax);
		note("Throat starts at", before.throatFrom, c.throatFrom);
		note("Throat swells per unit of shaft", before.throatShapeGain, c.throatShapeGain);
		note("Throat swells at most", before.throatShapeMax, c.throatShapeMax);
		note("Corners close", before.cornerClose, c.cornerClose);
		note("Corners close at most", before.cornerCloseMax, c.cornerCloseMax);
		note("Corner strength", before.rigCornerGain, c.rigCornerGain);
		note("Corners spread units", before.widenUnits, c.widenUnits);
		note("Lips wrap round the shaft", before.lipWrap, c.lipWrap);
		note("Lips zip shut behind it", before.lipZip, c.lipZip);
		std::string skipped;
		if (!okU && !upIn && !snoutUp && upNote.empty()) skipped += " upper lip";
		if (!okL && !jawIn) skipped += " lower lip";
		if (gapCorner != 0.0f && !okC) skipped += " corners";
		report = std::format("{}: upper lip {:+.2f}, lower lip {:+.2f}, corners {} off the shaft (aim {:.2f}). {}{}", h.name, rawUp, gapLo,
			gapCorner != 0.0f ? std::format("{:+.2f}", gapCorner) : std::string("not measured"), tgt,
			ch.empty() ? std::string("Nothing changed.") : "Changed: " + ch + ". Run it again in another scene to refine.",
			skipped.empty() ? std::string() : " Left alone (found over 1.5 units off the shaft - its lip points may not fit this head, e.g. a snout):" + skipped + ".");
		report += upNote;
		if (th.teethClear > 0.0f)
			jawNote += std::format(" His teeth stand at his lips - his jaw aimed {:.2f} further off the shaft.", th.teethClear);
		if (cornersBeside)
			jawNote += " His corners sit beside the shaft (a beast's mouth) - they were not closed in harder.";
		if (c.upperLipMin > -2.0f)
			jawNote += std::format(" Upper lip pulled down kept at {:.2f} or more (this head's floor).", c.upperLipMin);
		if (th.stages != kStAll) {   // 1.2.16z: which parts this run was for
			std::string parts;
			for (int st : { kStJaw, kStLips, kStCorners, kStThroat, kStShaping })
				if (th.stages & st) parts += std::string(parts.empty() ? "" : ", ") + CalStageName(st);
			report = "[" + parts + " only] " + report;
		} else
			report = "[all parts at once] " + report;
		report += jawNote + thNote + stageNote + sane;
		logs::info("DeepFit: in-scene calibration - {}", report);
		return true;
	}

	bool ApplyHeadMeasure(std::size_t i, const DeepFit::MouthMeasure& m, bool feel, bool asDefault, bool allHeads, const std::string& race, bool fem,
		std::string& report)
	{
		if (i >= g_heads.size() || !m.ok)
			return false;
		if (g_heads[i].locked) {   // 1.2.16
			report = g_heads[i].name + " is locked - nothing changed (untick \"Lock this head's settings\" to calibrate it).";
			return false;
		}
		auto& h = g_heads[i];
		g_undo.clear();
		remember(h.file);
		const Ref    ref = reference();
		const Config before = h.cfg;
		// 1.2.16: the feel - an Argonian's / a Khajiit's from that race's own head; anyone else's from a man's, scaled to the
		// mouth's width - unless the mouth is far from a man's (a custom beast race's snout): then it is left alone
		Config      beast;
		std::string beastFrom, feelNote;
		const bool  isBeast = feel && beastFeel(race, fem, beast, beastFrom);
		const float ratio = m.span / std::max(ref.m.span, 0.1f);
		if (feel && !isBeast && (ratio > 1.6f || ratio < 0.6f)) {
			feel = false;
			feelNote = std::format(" (its reach / closing settings left alone: its mouth is {:.1f} times as wide as a man's - set them by eye)", ratio);
		} else if (feel)
			feelNote = isBeast ? " (and its reach / closing settings, from " + beastFrom + " as shipped)" : " (and its reach / closing settings, scaled to its mouth)";
		applyMeasure(h.cfg, m, ref, feel, !h.rig.empty(), isBeast ? &beast : nullptr);
		const std::string sane = sanity(h);   // 1.2.16
		h.cfg.save();
		report = describe(h, m, before) + feelNote + sane;
		logs::info("DeepFit: calibrated {} (measured on the character, from {}: jaw {:.2f}, widen {:.2f}, stretch {:.2f}, span {:.2f}, corner rig {:.2f})", report, m.tri,
			m.jaw, m.widen, m.stretch, m.span, m.cornerRig);
		if (asDefault) {
			const std::string key = GroupKey(h);
			saveGroup(key, h.cfg);
			int n = 0;
			for (std::size_t j = 0; j < g_heads.size(); ++j)
				if (j != i && !g_heads[j].hidden && GroupKey(g_heads[j]) == key && (allHeads || g_heads[j].followGroup)) {
					takeGroup(j, h.cfg, ref);
					++n;
				}
			report += std::format(". Now the \"{}\" default; {} other head(s) took it{}.", key, n, allHeads ? " (every head of the group)" : " (those following it)");
		}
		return true;
	}

	bool CanUndoCalibration() { return !g_undo.empty(); }

	void UndoCalibration(std::string& report)
	{
		int n = 0;
		for (auto& [p, t] : g_undo) {
			std::error_code ec;
			if (t == "\x01missing")
				std::filesystem::remove(p, ec);
			else {
				std::ofstream o(p, std::ios::binary | std::ios::trunc);
				o << t;
			}
			++n;
		}
		g_undo.clear();
		Load();
		report = std::format("Undone ({} file(s) put back).", n);
	}
}
