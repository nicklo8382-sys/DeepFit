#include <unordered_set>
#include <set>
#include <deque>
#include <intrin.h>
#include "SKSEMenuFramework.h"
#include "Lang.h"
#include "OStrandsLink.h"
#include "During.h"
#include "Fluid.h"
#include "Extras.h"
#include "SoftButt.h"
#include "Engine.h"
#include "Colossal.h"
#include "Align.h"
#include "Mu.h"
#include "Virgin.h"
#include "Size.h"
#include "Bridge.h"
#include "Colour.h"
#include "Drip.h"
#include "SKEE.h"
#include "Wink.h"
#include "Maker.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <thread>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <array>
#include <format>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// ---------------------------------------------------------------------------------------------------------------
//  The gape engine (a port of the gape script's loop to C++, see make_gape2.py):
//   * penetration: another man's schlong bone inside this man's canal entrance (the canal is placed from bones that
//     are rigid with the pelvis - pelvis, both thigh joints, spine0 - measured on the Anatomica mesh)
//   * dilation builds while he is penetrated, holds after, then closes; more partners in a row = longer
//   * "Anatomica Gape" body morph written straight through RaceMenu's BodyMorph interface
//   * after the scene: tells the movement code (Wink) the gape and when to clench
//   * every few seconds: the anus colour / tint / swell / looseness / skin-blend ring through RaceMenu's Override
//     and Overlay interfaces (what the script's colour pass did)
//  ~10 checks a second for a handful of men: a few bone positions and some vector maths each - microseconds.
// ---------------------------------------------------------------------------------------------------------------
namespace {
    using clk = std::chrono::steady_clock;
    double Now() { return std::chrono::duration<double>(clk::now().time_since_epoch()).count(); }
    std::mt19937 g_rng{std::random_device{}()};
    float Rand(float a, float b) { return std::uniform_real_distribution<float>(a, b)(g_rng); }

    SKEE::IBodyMorphInterface* g_morph = nullptr;
    SKEE::IOverrideInterface* g_ovr = nullptr;
    SKEE::IOverlayInterface* g_ovl = nullptr;
    SKEE::INiTransformInterface* g_xf = nullptr;   // 2.7.4: node scales (the throat) without Papyrus
    std::uint32_t g_vMorph = 0, g_vOvr = 0, g_vOvl = 0;
    bool g_asked = false;

    constexpr const char* kEsp = "AnatomicaGape.esp";
    constexpr const char* K = "AnatomicaGape";   // the morph key everything of ours is stored under

    // 2.7.6h: the global looked up once, not every call - LookupForm finds Anatomica.esp by name in the whole plugin list each
    // time, and with a dozen of them read for every man every update it was most of the update (about 1.8 ms of 2.2 a tick)
    float Glob(RE::FormID id, float def) {
        static std::mutex mx;
        static std::unordered_map<RE::FormID, std::pair<RE::TESGlobal*, double>> cache;   // (the global, or when it was last not found)
        RE::TESGlobal* g = nullptr;
        {
            std::lock_guard lk(mx);
            auto it = cache.find(id);
            if (it != cache.end() && it->second.first) g = it->second.first;
            else if (it == cache.end() || Now() - it->second.second > 2.0) {   // (not found yet: looked for again every 2 s)
                auto* dh = RE::TESDataHandler::GetSingleton();
                g = dh ? dh->LookupForm<RE::TESGlobal>(id, kEsp) : nullptr;
                cache[id] = { g, Now() };
            }
        }
        return g ? g->value : def;
    }

    struct V {
        float x = 0, y = 0, z = 0;
        V() = default;
        V(float a, float b, float c) : x(a), y(b), z(c) {}
        V(const RE::NiPoint3& p) : x(p.x), y(p.y), z(p.z) {}
        RE::NiPoint3 ni() const { return {x, y, z}; }
        V operator+(const V& o) const { return {x + o.x, y + o.y, z + o.z}; }
        V operator-(const V& o) const { return {x - o.x, y - o.y, z - o.z}; }
        V operator*(float s) const { return {x * s, y * s, z * s}; }
    };
    float Dot(const V& a, const V& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    V Cross(const V& a, const V& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
    float Len(const V& a) { return std::sqrt(Dot(a, a)); }

    RE::NiAVObject* Node(RE::NiAVObject* root, const char* n) { return root ? root->GetObjectByName(RE::BSFixedString(n)) : nullptr; }

    // 2.7.2 performance: the bones the gape tick reads for every man, every tick, remembered instead of searched for
    // through his whole skeleton each time (a search walks every node of him - a few hundred - per bone).
    // Only for the gape tick (main thread, under g_mx): the per-frame steering keeps the plain search.
    // A remembered bone is used only while it still hangs under the same skeleton; looked up again every 5 s at most.
    struct NodeKey { const void* r; const char* n; bool operator==(const NodeKey&) const = default; };
    struct NodeKeyH { std::size_t operator()(const NodeKey& k) const { return std::hash<const void*>()(k.r) ^ (std::hash<const void*>()(k.n) * 31u); } };
    struct NodeMem { RE::NiPointer<RE::NiAVObject> root, obj; double at = -100.0; };
    std::unordered_map<NodeKey, NodeMem, NodeKeyH> g_nodes;
    double g_nodesNow = 0.0, g_nodesPruned = 0.0;
    RE::NiAVObject* NodeC(RE::NiAVObject* root, const char* n) {
        if (!root) return nullptr;
        auto& m = g_nodes[NodeKey{root, n}];
        if (m.root.get() == root && g_nodesNow - m.at < 5.0) {
            if (!m.obj) return nullptr;   // not on him (looked lately)
            if (m.obj.get() == root) return root;
            for (auto* p = m.obj->parent; p; p = p->parent)
                if (p == root) return m.obj.get();
        }
        m.root = RE::NiPointer<RE::NiAVObject>(root);
        m.obj = RE::NiPointer<RE::NiAVObject>(root->GetObjectByName(RE::BSFixedString(n)));
        m.at = g_nodesNow;
        return m.obj.get();
    }
    void PruneNodes() {   // let go of skeletons that are gone (3D unloaded / rebuilt)
        if (g_nodesNow - g_nodesPruned < 5.0) return;
        g_nodesPruned = g_nodesNow;
        for (auto it = g_nodes.begin(); it != g_nodes.end();)
            if (g_nodesNow - it->second.at > 6.0) it = g_nodes.erase(it); else ++it;
    }

    // the canal entrance of this man, from bones rigid with his pelvis
    struct Canal { bool ok = false; V h, a; float sc = 1.0f; V pelvis; V x, u, f; };
    Canal CanalOf(RE::Actor* act) {
        Canal c;
        auto* root = act->Get3D(false);
        auto* p = NodeC(root, "NPC Pelvis [Pelv]");
        auto* l = NodeC(root, "NPC L Thigh [LThg]");
        auto* r = NodeC(root, "NPC R Thigh [RThg]");
        auto* s = NodeC(root, "NPC Spine [Spn0]");
        if (!p || !l || !r || !s) return c;
        const V P = p->world.translate, L = l->world.translate, R = r->world.translate, S = s->world.translate;
        V x = R - L;
        const float lx = Len(x);
        if (lx < 1e-4f) return c;
        x = x * (1.0f / lx);
        c.sc = lx / 13.23f;
        V u = S - P;
        u = u - x * Dot(u, x);
        const float lu = Len(u);
        if (lu < 1e-4f) return c;
        u = u * (1.0f / lu);
        const V f = Cross(x, u);
        c.h = P + (u * 0.1604f + f * 7.4795f) * c.sc;
        c.a = u * -0.2664f + f * -0.9639f;
        c.pelvis = P;
        c.x = x; c.u = u; c.f = f;
        c.ok = true;
        return c;
    }
    // 2.6: how far his hips are bent (degrees, 0 = standing, 90 = thighs level as when sitting), both legs averaged.
    // 2.6c: measured against his body's real up (the canal frame's u leans back 54 degrees - standing read as 54 before)
    float HipBend(RE::Actor* act, const Canal& c) {
        auto* root = act->Get3D(false);
        const V up = c.u * 0.586230f + c.f * -0.810145f;   // the mesh's up (0,0,1) in that frame
        float sum = 0.0f; int n = 0;
        for (auto [t, k] : {std::pair{"NPC L Thigh [LThg]", "NPC L Calf [LClf]"}, std::pair{"NPC R Thigh [RThg]", "NPC R Calf [RClf]"}}) {
            auto* tn = NodeC(root, t); auto* kn = NodeC(root, k);
            if (!tn || !kn) continue;
            V d = V(kn->world.translate) - V(tn->world.translate);
            const float ld = Len(d);
            if (ld < 1e-3f) continue;
            sum += std::acos(std::clamp(-Dot(d * (1.0f / ld), up), -1.0f, 1.0f)) * 57.29578f; ++n;
        }
        return n ? sum / static_cast<float>(n) : 0.0f;
    }
    // the same frame on the Anatomica mesh (bind pose, BodySlide units): pelvis and its axes - for the belly bulge
    const V kMeshP{0.0f, 0.0f, 68.9113f}, kMeshX{1.0f, 0.0f, 0.0f}, kMeshU{0.0f, -0.810145f, 0.586230f}, kMeshF{0.0f, -0.586230f, -0.810145f};
    V ToMesh(const Canal& c, const V& w) {
        const V r = (w - c.pelvis) * (1.0f / c.sc);
        return kMeshP + kMeshX * Dot(r, c.x) + kMeshU * Dot(r, c.u) + kMeshF * Dot(r, c.f);
    }
    // the belly bulge may show through what he wears (During sex page: 0 only bare, 1 clothes too, 2 armour too)
    bool BulgeShows(RE::Actor* a, int through) {
        if (through >= 2 || Extras::Exposed(a)) return true;
        auto* body = a->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody);
        if (!body) return true;
        return through >= 1 && body->IsClothing();
    }
    // how deep o's schlong is in him: the tip (past the last bone) measured along his canal axis, and where it is
    struct Tip { bool ok = false; float depth = 0.0f; V p; };
    // 2.6m: the schlong's bones base to tip - a werewolf / Vampire Lord / werebear's hangs on its own bones (their
    // skeletons carry the human genital bones too, unused: he never counted as in, so the anus did not react)
    std::vector<const char*> ShaftBones(RE::Actor* o, RE::NiAVObject* root) {
        static const std::vector<const char*> kHuman{"NPC Genitals01 [Gen01]", "NPC Genitals02 [Gen02]", "NPC Genitals03 [Gen03]",
                                                     "NPC Genitals04 [Gen04]", "NPC Genitals05 [Gen05]", "NPC Genitals06 [Gen06]"};
        static const std::vector<std::vector<const char*>> kBeast{
            {"WWD 2", "WWD 3", "WWD 4", "WWD 5", "WWD 6", "WWD 7", "WWD 8", "WWD 9"},
            {"VLDick02", "VLDick03", "VLDick04", "VLDick05", "VLDick06"},
            {"BearD 4", "BearD 5", "BearD 6", "BearD 7", "BearD 8", "BearD 9"}};
        if (o && root && Colossal::BeastForm(o) != 0)
            for (auto& c : kBeast) if (Node(root, c.front()) && Node(root, c.back())) return c;
        // 2.7.4: a horse (Animated Beasts Cocks' horse skeleton: HS Base, HS 2 .. HS 7) - its schlong is on its own bones
        static const std::vector<const char*> kHorse{"HS 2", "HS 3", "HS 4", "HS 5", "HS 6", "HS 7"};
        if (o && root && Node(root, kHorse.front()) && Node(root, kHorse.back())) return kHorse;
        return kHuman;
    }
    // 2.7.4: a partner whose schlong Anatomica can steer into a mouth: a beast form, or a horse on its own schlong bones
    bool Steerable(RE::Actor* o) {
        if (!o) return false;
        if (Colossal::BeastForm(o) != 0) return true;
        auto* root = o->Get3D(false);
        return root && Node(root, "HS 2") && Node(root, "HS 7");
    }
    Tip TipIn(const Canal& c, RE::Actor* o) {
        Tip t;
        auto* root = o ? o->Get3D(false) : nullptr;
        const auto bones = ShaftBones(o, root);
        auto* g6 = NodeC(root, bones[bones.size() - 1]);
        auto* g5 = NodeC(root, bones[bones.size() - 2]);
        if (!g6 || !g5) return t;
        V d = V(g6->world.translate) - V(g5->world.translate);
        const float ld = Len(d);
        t.p = V(g6->world.translate) + (ld > 1e-4f ? d * (1.5f * c.sc / ld) : V{});
        t.depth = Dot(t.p - c.h, c.a) / c.sc;
        t.ok = true;
        return t;
    }
    // where o's schlong is: 2 = a bone in the first 8 units of the canal, within rad of its axis;
    // 1 = the tip still at the entrance (just outside it, PPA still spreading the ring round it); 0 = out
    int Inside(const Canal& c, RE::Actor* o, float rad) {
        auto* root = o->Get3D(false);
        if (!root) return 0;
        auto kGen = ShaftBones(o, root);   // 2.6m: tip first
        std::reverse(kGen.begin(), kGen.end());
        const float r = rad * c.sc, tol = -0.5f * r, r2 = r * r, tmax = 8.0f * c.sc;
        const float nearT = -3.0f * c.sc, nr2 = r2 * 2.6f;   // ~1.6x the radius, up to 3 units in front of the hole
        int best = 0;
        for (auto* nm : kGen) {
            auto* n = NodeC(root, nm);
            if (!n) continue;
            const V v = V(n->world.translate) - c.h;
            const float t = Dot(v, c.a);
            if (t > tmax) continue;
            const float d2 = Dot(v, v) - t * t;
            if (t >= tol && d2 < r2) return 2;
            if (t >= nearT && d2 < nr2) best = 1;
        }
        return best;
    }

    // ---- 2.6s: steering a beast form's schlong into the hole (PPA never guides werewolves / Vampire Lords / werebears)
    // The gape tick says who is in whom (g_guide: the beast -> the man he is in, how hard to steer); every frame, right after
    // the beast's animation has posed him (his UpdateAnimation, below), his schlong bones are turned a little - at the base,
    // then the middle - so the shaft runs into the hole and along the canal. Only the beast's own schlong bones are touched,
    // and the animation sets them again every frame (if it ever doesn't, the last pose we wrote is undone first).
    // 2.6w: the hole is measured on the main thread (the gape tick) and kept in the beast's own frame - the frame hook runs
    // while the game poses actors on other threads, and reading the other man's bones there (while an outfit change
    // rebuilt them) could crash the game with no log
    struct Guide { RE::FormID bottom = 0; double until = 0.0; float maxDeg = 45.0f; V hL, aL; float sc = 1.0f;
                   V aL2; float d1 = 1e9f; };   // 2.7a: a bent path - after d1 units along aL it goes on along aL2 (his mouth, then down his throat)
    std::mutex g_guideMx;
    std::unordered_map<RE::FormID, Guide> g_guide;
    std::atomic<int> g_guideN{0};   // how many are being steered (read every frame without the lock)
    constexpr int kSteer = 10;  // 2.6w: the schlong bones that may be bent (a werewolf has 8)
    struct GuideMem { RE::NiMatrix3 orig[kSteer], wrote[kSteer]; bool did[kSteer]{}; bool have = false; V bend[kSteer]; V h, a; bool hasHole = false; double logAt = -100.0; float worst = 0.0f; };
    std::unordered_map<RE::FormID, GuideMem> g_guideMem;   // under g_guideMx
    RE::NiMatrix3 AxisAngle(const V& axis, float ang) {
        const float c = std::cos(ang), sn = std::sin(ang), t = 1.0f - c;
        const float x = axis.x, y = axis.y, z = axis.z;
        RE::NiMatrix3 m;
        m.entry[0][0] = t * x * x + c;     m.entry[0][1] = t * x * y - sn * z; m.entry[0][2] = t * x * z + sn * y;
        m.entry[1][0] = t * x * y + sn * z; m.entry[1][1] = t * y * y + c;     m.entry[1][2] = t * y * z - sn * x;
        m.entry[2][0] = t * x * z - sn * y; m.entry[2][1] = t * y * z + sn * x; m.entry[2][2] = t * z * z + c;
        return m;
    }
    bool Same(const RE::NiMatrix3& a, const RE::NiMatrix3& b) {
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) if (std::abs(a.entry[i][j] - b.entry[i][j]) > 1e-5f) return false;
        return true;
    }
    // 2.6t: the bend is kept per bone as a small turn in its parent's frame and eased towards what this frame wants (it
    // was applied fresh every frame in 2.6s - with the hole read from the other actor's bones while they were being posed,
    // and switched off and on near the limits, the schlong shook). Off = eased back to none, never cut.
    void SteerNow(RE::Actor* beast, float dt) {
        Guide gd;
        const double now = Now();
        {
            std::lock_guard lk(g_guideMx);
            auto it = g_guide.find(beast->GetFormID());
            if (it == g_guide.end()) return;
            gd = it->second;
        }
        auto* root = beast->Get3D(false);
        if (!root) return;
        const auto chain = ShaftBones(beast, root);
        // 2.7b: a beast form whose schlong hangs on the human NPC Genitals bones (some werewolf bodies are built that way)
        // is steered too - PPA leaves beast forms out, so nothing else does it; it used to be skipped, so only the
        // animation (or physics) bent his tip
        if (chain.size() < 5 || (std::strstr(chain[0], "Genitals") && Colossal::BeastForm(beast) == 0)) return;
        {
            static std::unordered_set<RE::FormID> told;
            static std::mutex                     toldMx;   // (the animation update runs on several threads)
            std::lock_guard                       tl(toldMx);
            if (std::strstr(chain[0], "Genitals") && told.insert(beast->GetFormID()).second)
                logger::info("Anatomica guide: {:08X}'s schlong is on the NPC Genitals bones - steering those", beast->GetFormID());
        }
        const size_t nc = chain.size();
        // 2.6w (like PPA): the base turns so the shaft goes in through the middle of his hole; every bone past the entrance
        // then lies along his canal (pulled back onto its centre line as it goes), so the part inside him follows the canal
        // instead of cutting across it; the part still outside stays as the animation has it
        const int nb = static_cast<int>(std::min<size_t>(nc - 1, kSteer));   // bones with a segment after them
        RE::NiAVObject* n[kSteer] = {};
        for (int k = 0; k < nb; ++k) { n[k] = Node(root, chain[k]); if (!n[k] || !n[k]->parent) return; }
        auto* tipN = Node(root, chain.back());
        if (!tipN) return;
        std::lock_guard lk(g_guideMx);
        GuideMem& m = g_guideMem[beast->GetFormID()];
        // the animation sets these bones each frame; if it didn't, put back what it last gave (no bending on top of our bend)
        if (m.have) for (int k = 0; k < nb; ++k) if (m.did[k] && Same(n[k]->local.rotate, m.wrote[k])) n[k]->local.rotate = m.orig[k];
        m.have = false;
        for (auto& d : m.did) d = false;
        const bool on = now < gd.until;
        Canal c;
        V a2{}; float d1 = 1e9f;   // 2.7a: the second leg of a bent path (his throat)
        if (on && gd.sc > 0.0f) {   // his hole, from where the gape tick put it in our frame
            const auto& R = root->world;
            const RE::NiPoint3 h = R * gd.hL.ni();
            V a = V(R.rotate * gd.aL.ni());
            const float la = Len(a);
            if (la > 1e-4f) { c.h = V(h); c.a = a * (1.0f / la); c.sc = gd.sc; c.ok = true; }
            if (gd.d1 < 1e8f) {
                V b = V(R.rotate * gd.aL2.ni());
                const float lb = Len(b);
                if (lb > 1e-4f) { a2 = b * (1.0f / lb); d1 = gd.d1; }
            }
        }
        if (c.ok) {   // eased (the tick only measures it a dozen times a second)
            if (!m.hasHole) { m.h = c.h; m.a = c.a; m.hasHole = true; }
            const float kh = 1.0f - std::exp(-std::max(dt, 0.001f) / 0.08f);
            m.h = m.h + (c.h - m.h) * kh;
            V a2 = m.a + (c.a - m.a) * kh;
            const float la2 = Len(a2);
            if (la2 > 1e-4f) m.a = a2 * (1.0f / la2);
            c.h = m.h; c.a = m.a;
        }
        const float ke = 1.0f - std::exp(-std::max(dt, 0.001f) / 0.12f);   // the bend's own easing (~0.12 s)
        RE::NiUpdateData ud{};
        float worst = 0.0f;
        bool any = false;
        bool gate = c.ok;
        if (gate) {   // only with the tip at his hole or in him
            V tip(tipN->world.translate);
            if (Dot(tip - c.h, c.a) < -14.0f * c.sc) gate = false;   // 2.7a: from a little further out (was 9)
        }
        // a world turn taking direction u to direction v, at most cap radians, as a turn in the bone's parent's frame
        auto turnTo = [&](RE::NiAVObject* nd, V u, V v, float cap, float& angOut) -> V {
            angOut = 0.0f;
            const float lu = Len(u), lv = Len(v);
            if (lu < 1e-3f || lv < 1e-3f) return V{};
            u = u * (1.0f / lu); v = v * (1.0f / lv);
            V ax = Cross(u, v);
            const float la = Len(ax);
            const float ang = std::atan2(la, Dot(u, v));
            angOut = ang;
            if (la < 1e-5f || ang < 0.002f) return V{};
            ax = ax * (1.0f / la);
            const RE::NiMatrix3 PT = nd->parent->world.rotate.Transpose();
            return V(PT * ax.ni()) * std::min(ang, cap);
        };
        const float maxR = gd.maxDeg * 0.01745329f;
        for (int k = 0; k < nb; ++k) {
            V want{};
            if (gate) {
                const V p(n[k]->world.translate);
                auto* nxt = (k + 1 < static_cast<int>(nc)) ? Node(root, chain[k + 1]) : nullptr;
                const V q = nxt ? V(nxt->world.translate) : V(tipN->world.translate);
                const float seg = Len(q - p);
                const float dp = Dot(p - c.h, c.a);   // how far past the entrance this bone is (< 0 = still outside)
                if (k == 0) {
                    // the base: the point of the shaft as far from the base as the hole is, put on the hole's centre
                    const V entry = c.h + c.a * (0.4f * c.sc);
                    const float want_d = Len(entry - p);
                    float acc = 0.0f; V at = q;
                    V prevP = p;
                    for (size_t i = 1; i < nc; ++i) {
                        auto* ni = Node(root, chain[i]);
                        if (!ni) break;
                        const V pi(ni->world.translate);
                        const float l = Len(pi - prevP);
                        if (acc + l >= want_d && l > 1e-4f) { at = prevP + (pi - prevP) * ((want_d - acc) / l); acc = want_d; break; }
                        acc += l; prevP = pi; at = pi;
                    }
                    float ang = 0.0f;
                    want = turnTo(n[k], at - p, entry - p, maxR, ang);
                    if (ang > 2.4f) { gate = false; want = V{}; }   // 2.7a: more than ~140 degrees off (was 70): not going into him
                    worst = std::max(worst, ang);
                } else if (dp <= -0.5f * c.sc && seg > 1e-3f) {
                    // 2.7a: still outside him - this bone helps the base: its segment turns towards the entrance as well, so
                    // the whole outside part curves in (the base alone ran out of bend when he was well off the hole)
                    const V entry = c.h + c.a * (0.4f * c.sc);
                    float ang = 0.0f;
                    want = turnTo(n[k], q - p, entry - p, maxR * 0.7f, ang);
                    worst = std::max(worst, ang);
                } else if (dp > -0.5f * c.sc && seg > 1e-3f) {
                    // past the entrance: lie along the canal, aimed at the centre line a segment further in
                    // (2.7a: along a bent path when there is one - in through his mouth, then down his throat)
                    float along = std::max(dp, 0.0f);
                    const V bend = c.h + c.a * d1;
                    if (along > d1) along = d1 + std::max(0.0f, Dot(p - bend, a2));
                    const float to = along + seg;
                    const V aimPt = to <= d1 ? c.h + c.a * to : bend + a2 * (to - d1);
                    float ang = 0.0f;
                    want = turnTo(n[k], q - p, aimPt - p, maxR, ang);   // 2.6x: each as far as the base (it barely held the centre)
                    worst = std::max(worst, ang);
                }
            }
            m.bend[k] = m.bend[k] + (want - m.bend[k]) * ke;
            const float bl = Len(m.bend[k]);
            if (bl < 1e-4f) continue;
            any = true;
            m.orig[k] = n[k]->local.rotate;
            n[k]->local.rotate = AxisAngle(m.bend[k] * (1.0f / bl), bl) * n[k]->local.rotate;
            m.wrote[k] = n[k]->local.rotate;
            m.did[k] = true;
            m.have = true;
            for (size_t i = static_cast<size_t>(k); i < nc; ++i)   // the bones from here to the tip follow at once
                if (auto* qn = Node(root, chain[i])) qn->UpdateWorldData(&ud);
        }
        if (!any && !on) {   // eased all the way back and no longer asked for: forget him
            g_guideMem.erase(beast->GetFormID());
            g_guide.erase(beast->GetFormID());
            g_guideN = static_cast<int>(g_guide.size());
            return;
        }
        m.worst = std::max(m.worst, worst);
        if (now - m.logAt > 20.0 && m.worst > 0.0f) {
            m.logAt = now;
            const char* bn = beast->GetDisplayFullName();
            logger::info("Anatomica guide: {}'s schlong steered into the hole (it pointed up to {:.0f} degrees off the canal; bends at most {:.0f})",
                         bn ? bn : "?", m.worst * 57.29578f, gd.maxDeg);
            m.worst = 0.0f;
        }
    }

    namespace Live { void LiftHands(RE::Actor* a); namespace Detect { void Add(const std::string& kind, const std::string& what); } }   // (2.7.7m: Detect below)
    // the game's own call that poses an actor each frame: ours runs right after it
    struct AnimHook {
        static void Char(RE::Character* a, float dt) {
            g_charAnim(a, dt);
            if (a && g_guideN.load(std::memory_order_relaxed) > 0) SteerNow(a, dt);
            if (a && Wink::AnyDirect()) Wink::OnPosed(a);   // 2.7.4: the rim bones, on top of this frame's pose
            Live::LiftHands(a);   // 2.7.7f
        }
        static void Player(RE::PlayerCharacter* a, float dt) {
            g_playerAnim(a, dt);
            if (a && g_guideN.load(std::memory_order_relaxed) > 0) SteerNow(a, dt);
            if (a && Wink::AnyDirect()) Wink::OnPosed(a);   // 2.7.4
            Live::LiftHands(a);   // 2.7.7f
        }
        static inline REL::Relocation<decltype(Char)> g_charAnim;
        static inline REL::Relocation<decltype(Player)> g_playerAnim;
        static void Install() {
            REL::Relocation<std::uintptr_t> vc{RE::VTABLE_Character[0]};
            REL::Relocation<std::uintptr_t> vp{RE::VTABLE_PlayerCharacter[0]};
            g_charAnim = vc.write_vfunc(0x7D, Char);
            g_playerAnim = vp.write_vfunc(0x7D, Player);
            logger::info("Anatomica guide: hooked the actor animation update (beast schlongs steered into the hole)");
        }
    };

    // the belly-bulge sliders (2.5: 56): Seg 1-6, Head 1-6, Knot, Flare 1-6, Ridge 1-6, Bead 1-6, Big 1-6, Big Head 1-6,
    // Hook 1-6, Knot 2, Tentacle 1-6
    constexpr int kSeg = 0, kHead = 6, kKnot1 = 12, kFlare = 13, kRidge = 19, kBead = 25, kBig = 31, kBigHead = 37, kHook = 43,
                  kKnot2 = 49, kTent = 50, kBelly = 56, kDeepSeg = 57, kDeepHead = 59, kDeepFlare = 61,
                  kDeepBig = 63, kDeepBigHead = 65, kDeepTent = 67,
                  kDeepRidge = 69, kDeepBead = 71, kDeepHook = 73, kNB = 75;
    const std::vector<std::string>& BulgeNames() {
        static const std::vector<std::string> n = [] {
            std::vector<std::string> v(kNB);
            auto fam = [&](int at, const char* f) { for (int i = 0; i < 6; ++i) v[at + i] = std::format("Anatomica Bulge {} {}", f, i + 1); };
            fam(kSeg, "Seg"); fam(kHead, "Head"); fam(kFlare, "Flare"); fam(kRidge, "Ridge"); fam(kBead, "Bead"); fam(kBig, "Big");
            fam(kBigHead, "Big Head"); fam(kHook, "Hook"); fam(kTent, "Tentacle");
            v[kKnot1] = "Anatomica Bulge Knot"; v[kKnot2] = "Anatomica Bulge Knot 2"; v[kBelly] = "Anatomica Bulge Belly";
            for (int i = 0; i < 2; ++i) {   // 2.5k super deep: two more sections and their heads
                v[kDeepSeg + i] = std::format("Anatomica Bulge Deep Seg {}", i + 1);
                v[kDeepHead + i] = std::format("Anatomica Bulge Deep Head {}", i + 1);
                v[kDeepFlare + i] = std::format("Anatomica Bulge Deep Flare {}", i + 1);
                v[kDeepBig + i] = std::format("Anatomica Bulge Deep Big {}", i + 1);          // 2.5l: Colossal
                v[kDeepBigHead + i] = std::format("Anatomica Bulge Deep Big Head {}", i + 1);
                v[kDeepTent + i] = std::format("Anatomica Bulge Deep Tentacle {}", i + 1);    // 2.5l: Long tentacle
                v[kDeepRidge + i] = std::format("Anatomica Bulge Deep Ridge {}", i + 1);      // 2.5s: Ridged, Segmented, Hooked
                v[kDeepBead + i] = std::format("Anatomica Bulge Deep Bead {}", i + 1);
                v[kDeepHook + i] = std::format("Anatomica Bulge Deep Hook {}", i + 1);
            }
            return v;
        }();
        return n;
    }
    struct St {
        float dil = 0.0f, ep = 0.0f;
        RE::FormID lastP = 0;
        bool was = false, init = false;
        double worked = 0.0, winkAt = 0.0, partnerNear = 0.0;
        float sent = -1.0f, dilSent = -1.0f, g = 0.0f;
        bool inScene = false;
        float sz = 1.0f;          // partner size (TNG): how far he opens this round
        RE::FormID szFirst = 0;   // the round's first partner (his size can still be on its way from TNG)
        float donut = 0.0f, donutSent = -1.0f;   // During sex page: the puffy rim while he is taken
        int donutStyleSent = -1;                 // 2.5m: which slider carries it (Ring / Donut)
        float depth = -100.0f;                   // how deep the schlong in him is (last tick), for the withdraw
        float pout = 0.0f, canal = 0.0f, bulge[kNB]{};   // During sex page: rim, open inside, belly bulge (BulgeNames)
        float imp[kNB]{};                        // 2.5 imprint: the shape as it last was
        float bulgeReach = 0.0f;                 // 2.5: how deep his strokes have been reaching (the head's travel)
        float grow = 0.0f, fillHold = 0.0f;      // 2.5 build-up: how far grown (0-1), how far the held shaft reaches
        double moveT = 0.0;                      // 2.5 travelling: its phase (radians)
        float moveAct = 0.0f;                    // 2.7.6i: how much he is moving (0 still - 1 stroking), eased
        double lastPush = -100.0; float strokeT = 1.2f;   // 2.5g: when the last thrust began, the time between thrusts
        float tw = 0.0f, twWant = 0.0f; double twNext = 0.0;   // 2.5 twitching
        float bellyG = 0.0f, rndB = 0.0f, hipF = 0.0f;
        double hipLog = 0.0;                     // 2.6: last hip-bend log line        // 2.5f stomach: how far risen (0-1), this stroke's variation
        bool deep = false;                       // 2.5k: this scene goes super deep (rolled when a scene's bulge starts)
        float deepRolledAt = -2.0f;              // 2.5t: the setting it was rolled with (-1 = off): rolled again when it changes
        float pulse = 0.0f, bulgeDil = 0.0f;     // thrust pulse; how worked he was while it bulged (lingering)
        float hole = 0.0f, holeSent = -100.0f;
        float beastHole = 0.0f;                  // 2.6q: the hole opened round a beast form's schlong (Anatomica Gape, AnatomicaDuring)
        bool directFail = false;                 // 2.7.4: his bones did not take the Direct move: the morphs again (this session)
        float rimRest = 0.0f, failFor = 0.0f;    // 2.7.4: his rim bones' radius at rest (mesh units); how long the bones haven't followed
        float fitMax = 0.0f, fitR = 0.0f, fitPpa = 0.0f; double fitLogAt = -100.0; RE::FormID fitLogged = 0;   // 2.7.4: for the log
        double bulgeSentAt = -100.0;             // 2.7.4b: when the belly bulge last went on the body
        float fitOpen = 0.0f;                    // 2.7.4b: how far the bones open him beyond what he already is (eased, follows the lip)
        float fit4[4]{};                         // 2.7.4d: the same per side (right, up, left, down) - his hole takes the shaft's shape
        RE::FormID beastLogged = 0; double beastLogAt = -100.0; float beastMax = 0.0f, beastR = 0.0f; bool beastGuess = false;
        double inLast = -100.0;                  // last time a schlong was found in him by the bones
        bool held = false;                       // kept in by the hold this tick
        float reachMax = 0.0f;                   // how deep the tip has been lately (the inside stays open behind it)
        float ringPos = 0.0f;                    // the rim carried along by the shaft (units, + = out of him)
        float depthAvg = -100.0f;                // where the strokes are centred (slow average of the depth)
        float rndH = 0.0f, rndA = 0.0f;          // this stroke's bulge randomness
        float lastVel = 0.0f;
        bool ringSwellCleared = false;
        double bulgeLast = -100.0;               // last time it bulged
        float poutSent = -100.0f, canalSent = -100.0f, bulgeSent[kNB];
        St() { std::fill(std::begin(bulgeSent), std::end(bulgeSent), -100.0f); }
        double testBulge = 0.0; int testShape = 1;   // Testing page: show the bulge
        double busyAt = -100.0;                  // 2.7.2: last time anything was going on with him (taken, gaping, bulging, settling)
        float acc = 0.0f;                        // 2.7.2: time saved up while he is on the slow tick
    };
    std::mutex g_mx;
    std::unordered_map<RE::FormID, St> g_st;
    std::mutex g_gapeMx;                                 // only for GapeOf (the status page asks under other locks)
    std::unordered_map<RE::FormID, float> g_gape;
    struct DuringNow { float depth = -100.0f, hole = 0.0f, ring = 0.0f, off = -1.0f; bool held = false; };
    std::unordered_map<RE::FormID, DuringNow> g_during;   // for the status window
    std::unordered_map<RE::FormID, Engine::Bulge> g_bulgeNow;   // 2.5o: for SkyrimNet (under g_gapeMx)
    std::string g_lastDeep;                                      // 2.5s: the last super deep roll (During sex page)
    std::atomic<bool> g_queued{false};
    double g_last = 0.0, g_lastCol = 0.0;

    // ---- 2.7.2 performance (General page)
    Engine::PerfSettings g_perf;
    // body rebuilds asked this tick: one per man however many morphs changed, the man being taken straight away,
    // everyone else a few per tick, nearest first (a man waiting moves up)
    std::mutex g_rbMx;
    struct RbWant { bool urgent = false; double since = 0.0; };
    std::unordered_map<RE::FormID, RbWant> g_rb;
    void Rebuild(RE::Actor* a, bool urgent) {
        if (!a || !g_morph) return;
        if (a->IsPlayerRef()) Live::Detect::Add("Anatomica asked RaceMenu to rebuild him", urgent ? "at once" : "soon");   // 2.7.7m
        std::lock_guard l(g_rbMx);
        auto [it, fresh] = g_rb.try_emplace(a->GetFormID());
        if (fresh) it->second.since = Now();
        it->second.urgent |= urgent;
    }
    // what the minute's timing line says
    std::atomic<long> g_chg[5];   // 2.7.4b: body-morph changes per family this minute: bulge, canal, pout, gape, ring style
    struct PerfStat {
        double from = 0.0, ms = 0.0, msMax = 0.0; int ticks = 0;
        long fast = 0, slow = 0, slowRan = 0, off = 0;
        long rb = 0, rbQueued = 0; double rbWait = 0.0;
        long colLooked = 0, colDone = 0, colSkipped = 0;
    } g_ps;
    // colour pass: what each man was last given
    struct ColMem { std::vector<std::int32_t> v; bool exposed = false; const void* root = nullptr; double at = -100.0; };
    std::unordered_map<RE::FormID, ColMem> g_colMem;

    float Smooth(float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }

    // 2.7.5 Live body shapes: Anatomica's own body shapes (the belly bulges, the rim drawn out, the canal, the gape, the
    // puffy ring styles) written straight into the body's vertex buffers by Anatomica itself - no RaceMenu rebuild of the
    // whole body for each change. RaceMenu keeps every other shape: what it last built is the base, and ours go on top.
    // When RaceMenu rebuilds the body (another mod's shape, an outfit change) its new buffers are found and ours written
    // again. (Tested 20 Dec 2026: the whole body in about 0.15 ms; see "Body shapes without RaceMenu - Claude's notes.md".)
    // 2.7.5b: written in the frame's drawing pass (the menu framework's HUD pass, on the thread that draws, while it owns
    // the D3D context) - written from the game's task they crashed the graphics driver twice in 30 minutes.
    // 2.7.5c: by priority - the men chosen (your scene, your followers, everyone) are blended every frame, the rest within
    // reach at the update rate (12 a second), further away twice a second; anything that goes wrong switches it off for the
    // session and RaceMenu takes the shapes back (the log says why).
    std::string Lower(std::string x);   // (below)
    namespace Live {
        struct BufDesc { std::uint32_t byteWidth, usage, bindFlags, cpuAccess, misc, stride; };
        template <class R, class... A> R VCall(void* obj, int idx, A... a) {
            auto fn = reinterpret_cast<R(__stdcall*)(void*, A...)>((*reinterpret_cast<void***>(obj))[idx]);
            return fn(obj, a...);
        }
        void* Context() { auto* r = reinterpret_cast<std::uint8_t*>(RE::BSGraphics::Renderer::GetSingleton()); return r ? *reinterpret_cast<void**>(r + 0x10 + 0x40) : nullptr; }
        bool GetDesc(void* buf, BufDesc& d) { if (!buf) return false; VCall<void>(buf, 10, &d); return true; }   // ID3D11Buffer::GetDesc
        struct Box { std::uint32_t left, top, front, right, bottom, back; };   // D3D11_BOX (a buffer: bytes left to right)
        // UpdateSubresource - 2.7.6: only the bytes that changed (from off, size bytes)
        void Upload(void* ctx, void* vb, const void* data, std::uint32_t off, std::uint32_t size) {
            const Box bx{ off, 0u, 0u, off + size, 1u, 1u };
            VCall<void>(ctx, 48, vb, 0u, static_cast<const void*>(&bx), data, 0u, 0u);
        }
        // (a fault in the driver call is caught, not a crash: the live shapes stop and the log says so)
        int SafeUpload(void* ctx, void* vb, const void* data, std::uint32_t off, std::uint32_t size) {
            __try { Upload(ctx, vb, data, off, size); return 0; } __except (1) { return 1; }
        }
        void AddRef(void* p) { if (p) VCall<unsigned long>(p, 1); }
        void Release(void* p) { if (p) VCall<unsigned long>(p, 2); }
        float Half2F(std::uint16_t h) {
            const std::uint32_t s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF;
            std::uint32_t f;
            if (e == 0) { if (m == 0) f = s; else { const float v = std::ldexp(static_cast<float>(m), -24); return (h & 0x8000) ? -v : v; } }
            else if (e == 31) f = s | 0x7F800000u | (m << 13);
            else f = s | ((e + 112) << 23) | (m << 13);
            float out; std::memcpy(&out, &f, 4); return out;
        }
        std::uint16_t F2Half(float v) {
            std::uint32_t f; std::memcpy(&f, &v, 4);
            const std::uint32_t s = (f >> 16) & 0x8000u; int e = static_cast<int>((f >> 23) & 0xFF) - 112; std::uint32_t m = f & 0x7FFFFF;
            if (e <= 0) return static_cast<std::uint16_t>(s);
            if (e >= 31) return static_cast<std::uint16_t>(s | 0x7BFF);
            m += 0x1000;
            if (m & 0x800000) { m = 0; if (++e >= 31) return static_cast<std::uint16_t>(s | 0x7BFF); }
            return static_cast<std::uint16_t>(s | (e << 10) | (m >> 13));
        }
        // skinned bodies hold full floats even without the full-precision flag: told by the position block's size
        bool FullPos(std::uint64_t raw) { return ((raw >> 44) & 0x400) != 0 || ((raw >> 6) & 0x3C) >= 16; }

        struct Morph { std::vector<std::uint16_t> idx; std::vector<RE::NiPoint3> d; };
        using ShapeMorphs = std::unordered_map<std::string, Morph>;
        std::unordered_map<std::string, std::unordered_map<std::string, ShapeMorphs>> g_tri;   // .tri -> shape -> Anatomica's morphs
        // a BodySlide .tri (PIRT): shapes -> morphs -> (index, short xyz * mult); only Anatomica's morphs are kept
        std::mutex g_tm;   // 2.7.7b: (g_tri - read ahead off the main thread too)
        const std::unordered_map<std::string, ShapeMorphs>& Tri(const std::string& rel) {
            std::lock_guard tl(g_tm);
            auto [it, fresh] = g_tri.try_emplace(Lower(rel));
            if (!fresh) return it->second;
            auto& out = it->second;
            std::ifstream f("Data\\meshes\\" + rel, std::ios::binary);
            if (!f) { logger::info("Anatomica live shapes: {} - could not be opened (not loose? its body's shapes stay with RaceMenu)", rel); return out; }
            std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
            std::size_t o = 0;
            auto need = [&](std::size_t n) { return o + n <= b.size(); };
            if (!need(6) || std::memcmp(b.data(), "PIRT", 4) != 0) { logger::info("Anatomica live shapes: {} - not a BodySlide .tri", rel); return out; }
            o = 4;
            auto u16 = [&]() { std::uint16_t v; std::memcpy(&v, &b[o], 2); o += 2; return v; };
            auto str = [&]() { const std::size_t L = static_cast<std::uint8_t>(b[o++]); if (!need(L)) return std::string(); std::string x(&b[o], L); o += L; return x; };
            const int ns = u16();
            int kept = 0;
            for (int si = 0; si < ns && need(3); ++si) {
                const std::string sh = str();
                if (!need(2)) break;
                const int nm = u16();
                for (int mi = 0; mi < nm && need(1); ++mi) {
                    const std::string mn = str();
                    if (!need(6)) return out;
                    float mult; std::memcpy(&mult, &b[o], 4); o += 4;
                    const int nv = u16();
                    if (!need(static_cast<std::size_t>(nv) * 8)) return out;
                    if (mn.rfind("Anatomica", 0) == 0 && std::isfinite(mult)) {
                        auto& m = out[sh][mn];
                        m.idx.resize(nv); m.d.resize(nv);
                        for (int i = 0; i < nv; ++i) {
                            std::int16_t xyz[3]; m.idx[i] = u16(); std::memcpy(xyz, &b[o], 6); o += 6;
                            m.d[i] = { xyz[0] * mult, xyz[1] * mult, xyz[2] * mult };
                        }
                        ++kept;
                    } else
                        o += static_cast<std::size_t>(nv) * 8;
                }
            }
            logger::info("Anatomica live shapes: {} - {} of Anatomica's shapes read", rel, kept);
            return out;
        }
        std::string BodyTri(RE::NiAVObject* geo) {
            for (auto* n = geo; n; n = n->parent) {
                if (auto* x = n->GetExtraData<RE::NiStringExtraData>("BODYTRI"); x && x->value) return x->value;
                if (n->parent && n->parent->parent == nullptr) break;
            }
            return {};
        }
        // the shapes Anatomica sends every few frames - the ones worth taking off RaceMenu
        // (not "AnatomicaLoose": looseness is kept with the save by RaceMenu, and changes only now and then)
        bool Takes(std::string_view n, std::string_view key) {
            if (key == "AnatomicaLoose") return false;
            // 2.7.5b: and the puffy ring styles while he is taken (its "AnatomicaDuring" key only - the lasting swell after sex is
            // kept with the save by RaceMenu)
            if ((key == "AnatomicaDuring" || key == "AnatomicaSwell") && (n == "Anatomica Ring" || n == "Anatomica Donut" || n == "Anatomica Rosebud" || n == "Anatomica Lips" || n == "Anatomica Pucker"))
                return true;
            return n.starts_with("Anatomica Bulge") || n == "Anatomica Pout" || n == "Anatomica Canal" || n == "Anatomica Gape";
        }
        std::recursive_mutex g_lx;   // (the menu and the drawing pass reach these from their own threads)

        using Tot = std::vector<std::pair<std::string, float>>;   // shape -> total weight (its keys summed, as RaceMenu does)
        // 2.7.6: what one buffer's shapes touch - the vertices they move and their neighbours (the range written), and the
        // triangles round them (their lighting is turned with the surface, so a stretched belly is lit as a round one)
        struct Topo {
            std::uint32_t lo = 0, hi = 0;                       // the vertices written: [lo, hi)
            std::vector<std::uint32_t> vn;                      // the vertices whose lighting is turned
            std::vector<std::array<std::uint32_t, 3>> tris;     // the triangles with a moved vertex
            std::vector<std::int32_t> slot;                     // vertex (from lo) -> its place in vn, -1 none
            std::vector<RE::NiPoint3> s0;                       // each vn's surface direction on the base (face directions summed)
            std::vector<std::pair<std::uint32_t, std::uint32_t>> runs;   // 2.7.6b: the stretches really touched (bytes from lo: start, length) - the belly and the rim are far apart
        };
        struct Buf {
            std::shared_ptr<void> hold;   // the vertex buffer, held (AddRef) for as long as we may write it
            RE::NiPointer<RE::BSGeometry> geo; RE::BSGraphics::TriShape* tri = nullptr; void* vb = nullptr;
            std::vector<std::uint8_t> base; std::uint32_t stride = 0, n = 0; bool full = false;
            const ShapeMorphs* m = nullptr; bool written = false;
            const ShapeMorphs* mo = nullptr;   // 2.7.8i: the shapes as the .tri has them (m may be the smoothed copy) - what RaceMenu built in
            const ShapeMorphs* topoFor = nullptr; Topo t;                 // 2.7.6
            std::uint32_t nOff = 0, tOff = 0; bool hasN = false, hasT = false;   // the normal / tangent bytes (lighting)
            // 2.7.6j: what was last sent (only what changed since is sent again), and the shapes its lighting was worked out for
            mutable std::vector<std::uint8_t> last; mutable int sinceFull = 0;
            mutable std::vector<std::pair<std::string, float>> litW; mutable bool litOk = false;
            // 2.7.7: hands pressing into his butt - the vertices that may be pressed (on his butt bones and two rings round them),
            // their skinning (this part's bones, as the whole skin numbers them), where they sit on the base, and how far each is
            // pressed in (in the buffer's own space, before skinning)
            struct Dent {
                std::vector<std::uint32_t> idx; std::vector<std::array<std::uint16_t, 4>> bone; std::vector<std::array<float, 4>> w;
                std::vector<RE::NiPoint3> p, d, n; std::vector<float> k; bool any = false; int ver = 0;   // (2.7.7d: n - its skin's outward direction, bind space)   // (k: how much it may be pressed - none at the hole's rim)
            };
            mutable Dent dent; mutable int litDent = -1; bool dentTried = false;
            mutable int dentSent = -1;   // 2.7.7h: (the dents last written)
            std::vector<std::pair<std::string, float>> baked;   // 2.7.7f: the shapes RaceMenu built into this buffer (its base holds them)
            bool bakedRead = false;
        };
        RE::NiPoint3 PosAt(const std::uint8_t* p, bool full) {
            if (full) { float f[3]; std::memcpy(f, p, 12); return { f[0], f[1], f[2] }; }
            std::uint16_t h[3]; std::memcpy(h, p, 6); return { Half2F(h[0]), Half2F(h[1]), Half2F(h[2]) };
        }
        RE::NiPoint3 Cross(const RE::NiPoint3& a, const RE::NiPoint3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
        float Dot3(const RE::NiPoint3& a, const RE::NiPoint3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
        // the moved vertices, their triangles (from what the game draws: each part's index data), the range to write
        void MakeTopo(Buf& b, RE::NiSkinPartition* sp) {
            b.topoFor = b.m;
            b.t = Topo{};
            if (!b.m || b.n == 0) return;
            std::vector<char> mv(b.n, 0);
            std::uint32_t lo = b.n, hi = 0;
            for (auto& [nm, m] : *b.m)
                for (auto i : m.idx) if (i < b.n) { mv[i] = 1; lo = std::min<std::uint32_t>(lo, i); hi = std::max<std::uint32_t>(hi, i + 1u); }
            for (auto i : b.dent.idx) if (i < b.n) { mv[i] = 1; lo = std::min<std::uint32_t>(lo, i); hi = std::max<std::uint32_t>(hi, i + 1u); }   // 2.7.7
            if (b.mo && b.mo != b.m)   // 2.7.8i: and the .tri's own shapes (what RaceMenu built in is taken off there)
                for (auto& [nm, m] : *b.mo)
                    for (auto i : m.idx) if (i < b.n) { mv[i] = 1; lo = std::min<std::uint32_t>(lo, i); hi = std::max<std::uint32_t>(hi, i + 1u); }
            if (hi <= lo) return;
            auto& T = b.t;
            bool idxOk = sp != nullptr;
            for (std::uint32_t pi = 0; idxOk && pi < sp->numPartitions; ++pi) {
                auto* ts = sp->partitions[pi].buffData;
                const std::uint32_t nt = sp->partitions[pi].triangles;
                if (!ts || !ts->rawIndexData || nt == 0) continue;
                const std::uint16_t* ix = ts->rawIndexData;
                for (std::uint32_t k = 0; k < nt; ++k) {
                    const std::uint32_t a = ix[k * 3], c = ix[k * 3 + 1], d = ix[k * 3 + 2];
                    if (a >= b.n || c >= b.n || d >= b.n) { idxOk = false; break; }   // (not the whole body's numbering: no lighting)
                    if (mv[a] || mv[c] || mv[d]) T.tris.push_back({ a, c, d });
                }
            }
            if (!idxOk) T.tris.clear();
            for (auto& tr : T.tris) for (auto v : tr) { lo = std::min(lo, v); hi = std::max(hi, v + 1u); }
            T.lo = lo; T.hi = hi;
            {   // 2.7.6b: only the stretches touched are uploaded (a gap of more than 48 untouched vertices splits them)
                std::vector<char> w(hi - lo, 0);
                for (std::uint32_t i = lo; i < hi; ++i) if (mv[i]) w[i - lo] = 1;
                for (auto& tr : T.tris) for (auto v : tr) w[v - lo] = 1;
                std::uint32_t i = 0;
                while (i < hi - lo) {
                    while (i < hi - lo && !w[i]) ++i;
                    if (i >= hi - lo) break;
                    std::uint32_t j = i, last = i;
                    while (j < hi - lo && j - last <= 48) { if (w[j]) last = j; ++j; }
                    T.runs.emplace_back(i * b.stride, (last + 1 - i) * b.stride);
                    i = last + 1;
                }
            }
            if (T.tris.empty() || !b.hasN) return;
            T.slot.assign(hi - lo, -1);
            for (auto& tr : T.tris) for (auto v : tr) if (T.slot[v - lo] < 0) { T.slot[v - lo] = static_cast<std::int32_t>(T.vn.size()); T.vn.push_back(v); }
            T.s0.assign(T.vn.size(), RE::NiPoint3{});
            for (auto& tr : T.tris) {
                const auto p0 = PosAt(b.base.data() + static_cast<std::size_t>(tr[0]) * b.stride, b.full), p1 = PosAt(b.base.data() + static_cast<std::size_t>(tr[1]) * b.stride, b.full),
                           p2 = PosAt(b.base.data() + static_cast<std::size_t>(tr[2]) * b.stride, b.full);
                const auto f = Cross(p1 - p0, p2 - p0);
                for (auto v : tr) T.s0[T.slot[v - lo]] += f;
            }
        }
        float UnB(std::uint8_t v) { return v / 127.5f - 1.0f; }
        std::uint8_t ToB(float f) { return static_cast<std::uint8_t>(std::clamp(std::lround((f + 1.0f) * 127.5f), 0L, 255L)); }
        // the lighting turned with the surface: each vertex's normal, tangent and bitangent turned by how far its surface turned
        void Relight(const Buf& b, std::vector<std::uint8_t>& v) {
            const auto& T = b.t;
            const std::uint32_t lo = T.lo, hi = T.hi;
            auto posOf = [&](std::uint32_t i) {
                const std::uint8_t* p = (i >= lo && i < hi) ? v.data() + static_cast<std::size_t>(i - lo) * b.stride : b.base.data() + static_cast<std::size_t>(i) * b.stride;
                return PosAt(p, b.full);
            };
            std::vector<RE::NiPoint3> s1(T.vn.size(), RE::NiPoint3{});
            for (auto& tr : T.tris) {
                const auto p0 = posOf(tr[0]), p1 = posOf(tr[1]), p2 = posOf(tr[2]);
                const auto f = Cross(p1 - p0, p2 - p0);
                for (auto x : tr) s1[T.slot[x - lo]] += f;
            }
            for (std::size_t k = 0; k < T.vn.size(); ++k) {
                const float l0 = T.s0[k].Length(), l1 = s1[k].Length();
                if (l0 < 1e-8f || l1 < 1e-8f) continue;
                const RE::NiPoint3 a = T.s0[k] / l0, c = s1[k] / l1;
                RE::NiPoint3 ax = Cross(a, c);
                const float sn = ax.Length(), cs = Dot3(a, c);
                if (sn < 1e-4f || !std::isfinite(sn)) continue;   // (hardly turned)
                ax = ax / sn;
                auto rot = [&](const RE::NiPoint3& x) { return x * cs + Cross(ax, x) * sn + ax * (Dot3(ax, x) * (1.0f - cs)); };
                std::uint8_t* p = v.data() + static_cast<std::size_t>(T.vn[k] - lo) * b.stride;
                std::uint8_t* pn = p + b.nOff;
                const RE::NiPoint3 nn = rot({ UnB(pn[0]), UnB(pn[1]), UnB(pn[2]) });
                pn[0] = ToB(nn.x); pn[1] = ToB(nn.y); pn[2] = ToB(nn.z);
                if (b.hasT) {
                    std::uint8_t* pt = p + b.tOff;
                    const RE::NiPoint3 tt = rot({ UnB(pt[0]), UnB(pt[1]), UnB(pt[2]) });
                    pt[0] = ToB(tt.x); pt[1] = ToB(tt.y); pt[2] = ToB(tt.z);
                    float bx;   // the bitangent: x in the position's 4th value, y in the normal's, z in the tangent's
                    if (b.full) std::memcpy(&bx, p + 12, 4); else { std::uint16_t h; std::memcpy(&h, p + 6, 2); bx = Half2F(h); }
                    const RE::NiPoint3 bb = rot({ bx, UnB(pn[3]), UnB(pt[3]) });
                    if (b.full) std::memcpy(p + 12, &bb.x, 4); else { const std::uint16_t h = F2Half(bb.x); std::memcpy(p + 6, &h, 2); }
                    pn[3] = ToB(bb.y); pt[3] = ToB(bb.z);
                }
            }
        }
        // 2.7.7: the vertices of this part that hands may press: weighted to his butt bones (3%+), and two rings of their
        // neighbours (a dent's edge fades out). Read from the base copy and this part's own bone list
        void MakeDent(Buf& b, RE::NiSkinInstance* si, RE::NiSkinPartition* sp, std::uint32_t pi, std::uint64_t raw) {
            b.dentTried = true;
            b.dent = Buf::Dent{};
            if (!si || !si->skinData || !si->bones || !sp || pi >= sp->numPartitions || b.base.empty()) return;
            if (!((raw >> 44) & 0x40)) return;   // (no skinning in its vertices)
            const std::uint32_t skinOff = static_cast<std::uint32_t>((raw >> 26) & 0x3C);
            if (skinOff + 12 > b.stride) return;
            const std::uint32_t nb = si->skinData->GetBoneCount();
            std::vector<char> butt(nb, 0), anus(nb, 0);
            bool anyButt = false;
            for (std::uint32_t k = 0; k < nb; ++k) {
                auto* bo = si->bones[k];
                const char* nm = bo && bo->name.c_str() ? bo->name.c_str() : "";
                if (!std::strcmp(nm, "NPC L Butt") || !std::strcmp(nm, "NPC R Butt")) { butt[k] = 1; anyButt = true; }
                // 2.7.7l: his hips, waist, lower back and thighs too - hands hold him there far more than on his butt, and with only
                // his butt pressable a hand on his hip was never measured (no dent, no lift: the log had it "sunk in" 2.8 at most)
                else if (std::strstr(nm, "Pelvis") || std::strstr(nm, "Spine [Spn0]") || std::strstr(nm, "Spine1") || std::strstr(nm, "Thigh") ||
                         std::strstr(nm, "Spine2") || std::strstr(nm, "Breast"))   // (2.7.8h: his chest and upper back too - hugs and hands on his chest)
                    butt[k] = 1;
                if (std::strstr(nm, "Anus") || std::strstr(nm, "Genital") || std::strstr(nm, "Calf")) { anus[k] = 1; butt[k] = 0; }   // (the hole's rim: never pressed - it would part from the rim pieces)
            }
            if (!anyButt) return;
            // 2.7.7f: chosen from the whole shape, the same in every one of its buffers - chosen per buffer (only the triangles that
            // buffer draws), a vertex on the edge between two buffers was pressed in one and not the other: the skin tore along it
            // (dark slivers), and the tear stayed after the scene. Each vertex's skin is read from the buffer that draws it (each
            // buffer's own bone numbering)
            std::vector<std::uint32_t> owner(b.n, 0xFFFFFFFFu);
            std::vector<std::uint32_t> tris;   // (all of its triangles)
            for (std::uint32_t q = 0; q < sp->numPartitions; ++q) {
                auto& pq = sp->partitions[q];
                const std::uint16_t* ix = (pq.buffData && pq.buffData->rawIndexData) ? pq.buffData->rawIndexData : pq.triList;
                if (!ix || pq.triangles == 0) continue;
                const std::uint32_t ni = static_cast<std::uint32_t>(pq.triangles) * 3u;
                for (std::uint32_t t = 0; t + 2 < ni; t += 3) {
                    const std::uint32_t a = ix[t], c = ix[t + 1], d = ix[t + 2];
                    if (a >= b.n || c >= b.n || d >= b.n) continue;
                    tris.push_back(a); tris.push_back(c); tris.push_back(d);
                    for (std::uint32_t v : {a, c, d}) if (owner[v] == 0xFFFFFFFFu) owner[v] = q;
                }
            }
            if (tris.empty()) return;
            auto read = [&](std::uint32_t i, std::array<std::uint16_t, 4>& bo, std::array<float, 4>& w) {
                const std::uint32_t q = owner[i];
                if (q == 0xFFFFFFFFu) return false;
                auto& pq = sp->partitions[q];
                const std::uint8_t* src = (q == pi) ? b.base.data() : (pq.buffData ? pq.buffData->rawVertexData : nullptr);
                if (!src) return false;
                const std::uint8_t* v = src + static_cast<std::size_t>(i) * b.stride + skinOff;
                std::uint16_t hw[4]; std::memcpy(hw, v, 8);
                float tot = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    w[k] = Half2F(hw[k]);
                    const std::uint8_t local = v[8 + k];
                    bo[k] = (pq.bones && local < pq.numBones) ? pq.bones[local] : 0xFFFF;
                    if (!(w[k] > 0.0f) || bo[k] >= nb) { w[k] = 0.0f; bo[k] = 0xFFFF; }
                    tot += w[k];
                }
                if (tot > 0.0f) for (auto& x : w) x /= tot;
                return tot > 0.0f;
            };
            std::vector<char> sel(b.n, 0);
            for (std::uint32_t i = 0; i < b.n; ++i) {
                if (owner[i] == 0xFFFFFFFFu) continue;
                std::array<std::uint16_t, 4> bo; std::array<float, 4> w;
                if (!read(i, bo, w)) continue;
                float bw = 0.0f;
                for (int k = 0; k < 4; ++k) if (bo[k] != 0xFFFF && butt[bo[k]]) bw += w[k];
                if (bw >= 0.03f) sel[i] = 1;
            }
            // 2.7.8g: how far out from the pressable skin each vertex is (0 = on it, 1 / 2 = the two rings round it) - the rings were
            // pressed in full, and at the edge of the second the skin stepped from a full dent to none: a hole (his leg by his calf)
            std::vector<std::uint8_t> lvl(b.n, 3);
            for (std::uint32_t i = 0; i < b.n; ++i) if (sel[i]) lvl[i] = 0;
            for (int ring = 0; ring < 2; ++ring) {
                std::vector<char> nx(sel);
                for (std::size_t t = 0; t + 2 < tris.size(); t += 3) {
                    const std::uint32_t a = tris[t], c = tris[t + 1], d = tris[t + 2];
                    if (sel[a] || sel[c] || sel[d]) nx[a] = nx[c] = nx[d] = 1;
                }
                for (std::uint32_t i = 0; i < b.n; ++i) if (nx[i] && !sel[i]) lvl[i] = static_cast<std::uint8_t>(ring + 1);
                sel.swap(nx);
            }
            for (std::uint32_t i = 0; i < b.n; ++i) {
                if (!sel[i]) continue;
                std::array<std::uint16_t, 4> bo; std::array<float, 4> w;
                if (!read(i, bo, w)) continue;
                float aw = 0.0f;
                for (int k = 0; k < 4; ++k) if (bo[k] != 0xFFFF && anus[bo[k]]) aw += w[k];
                float kk = 1.0f - std::clamp((aw - 0.1f) / 0.2f, 0.0f, 1.0f);   // (full below 10% rim bones, none from 30%)
                {   // 2.7.8g: fading out over the edge - by how much of it hangs on the pressable bones, and over the two rings
                    float bw2 = 0.0f;
                    for (int k = 0; k < 4; ++k) if (bo[k] != 0xFFFF && butt[bo[k]]) bw2 += w[k];
                    kk *= lvl[i] == 0 ? std::clamp(0.35f + bw2 * 1.3f, 0.35f, 1.0f) : (lvl[i] == 1 ? 0.25f : 0.08f);
                }
                if (kk <= 0.0f) continue;
                b.dent.idx.push_back(i); b.dent.bone.push_back(bo); b.dent.w.push_back(w); b.dent.k.push_back(kk);
                b.dent.p.push_back(PosAt(b.base.data() + static_cast<std::size_t>(i) * b.stride, b.full));
            }
            b.dent.d.assign(b.dent.idx.size(), RE::NiPoint3{});
            {   // 2.7.7d: each one's skin direction (the body has no normals of its own: from its triangles, area-weighted)
                std::unordered_map<std::uint32_t, std::size_t> at;
                for (std::size_t q = 0; q < b.dent.idx.size(); ++q) at[b.dent.idx[q]] = q;
                std::vector<RE::NiPoint3> nn(b.dent.idx.size(), RE::NiPoint3{});
                for (std::size_t t = 0; t + 2 < tris.size(); t += 3) {
                    const std::uint32_t a = tris[t], c = tris[t + 1], d = tris[t + 2];
                    const auto fa = at.find(a), fc = at.find(c), fd = at.find(d);
                    if (fa == at.end() && fc == at.end() && fd == at.end()) continue;
                    const RE::NiPoint3 pa = PosAt(b.base.data() + static_cast<std::size_t>(a) * b.stride, b.full);
                    const RE::NiPoint3 pc = PosAt(b.base.data() + static_cast<std::size_t>(c) * b.stride, b.full);
                    const RE::NiPoint3 pd = PosAt(b.base.data() + static_cast<std::size_t>(d) * b.stride, b.full);
                    const RE::NiPoint3 fn = (pc - pa).Cross(pd - pa);
                    if (fa != at.end()) nn[fa->second] += fn;
                    if (fc != at.end()) nn[fc->second] += fn;
                    if (fd != at.end()) nn[fd->second] += fn;
                }
                for (auto& v : nn) { const float l = v.Length(); v = l > 1e-8f ? v * (1.0f / l) : RE::NiPoint3{}; }
                b.dent.n = std::move(nn);
            }
        }
        bool Near(const Tot& a, const Tot& b, float eps);   // (below)
        // 2.7.6j: the lighting of the last frame sent, put back as it was (the shapes barely changed since it was worked out)
        void ReuseLight(const Buf& b, std::vector<std::uint8_t>& v) {
            for (auto vi : b.t.vn) {
                const std::size_t o = static_cast<std::size_t>(vi - b.t.lo) * b.stride;
                if (o + b.stride > v.size() || o + b.stride > b.last.size()) continue;
                std::memcpy(v.data() + o + b.nOff, b.last.data() + o + b.nOff, 4);
                if (b.hasT) {
                    std::memcpy(v.data() + o + b.tOff, b.last.data() + o + b.tOff, 4);
                    if (b.full) std::memcpy(v.data() + o + 12, b.last.data() + o + 12, 4); else std::memcpy(v.data() + o + 6, b.last.data() + o + 6, 2);
                }
            }
        }
        // the base with the shapes on it - 2.7.6: only the range the shapes touch ([t.lo, t.hi)), its lighting turned too
        std::vector<std::uint8_t> Build(const Buf& b, const Tot& tot) {
            const auto& T = b.t;
            if (T.hi <= T.lo || static_cast<std::size_t>(T.hi) * b.stride > b.base.size()) return {};
            std::vector<std::uint8_t> v(b.base.begin() + static_cast<std::ptrdiff_t>(T.lo) * b.stride, b.base.begin() + static_cast<std::ptrdiff_t>(T.hi) * b.stride);
            // 2.7.7f: RaceMenu now keeps the live values too (a rebuild by anyone - an overlay, an equip - makes the new buffer with
            // the shapes already in it, instead of one frame of him flat: the bulge flicker); what it built in is taken off here
            // (2.7.8i: taken off with the shapes RaceMenu used - the .tri's own, not the smoothed copy: taken off with the smoothed
            // one, RaceMenu's steep bulge stayed in the base under it and the smoothing never showed)
            Tot eff;
            for (auto& [bn, bv] : b.baked) eff.emplace_back("\x01" + bn, -bv);
            for (auto& [n, t] : tot) eff.emplace_back(n, t);
            for (auto& [name0, t] : eff) {
                const bool orig = !name0.empty() && name0[0] == '\x01';
                const std::string name = orig ? name0.substr(1) : name0;
                const ShapeMorphs* src = orig && b.mo ? b.mo : b.m;
                auto mf = src->find(name);
                if (mf == src->end() || !std::isfinite(t)) continue;
                const auto& m = mf->second;
                for (std::size_t i = 0; i < m.idx.size(); ++i) {
                    if (m.idx[i] < T.lo || m.idx[i] >= T.hi) continue;
                    auto* p = v.data() + static_cast<std::size_t>(m.idx[i] - T.lo) * b.stride;
                    if (b.full) { float f[3]; std::memcpy(f, p, 12); f[0] += m.d[i].x * t; f[1] += m.d[i].y * t; f[2] += m.d[i].z * t; std::memcpy(p, f, 12); }
                    else { std::uint16_t h[3]; std::memcpy(h, p, 6); for (int k = 0; k < 3; ++k) h[k] = F2Half(Half2F(h[k]) + (&m.d[i].x)[k] * t); std::memcpy(p, h, 6); }
                }
            }
            if (b.dent.any) {   // 2.7.7: the hands' dents, on top of the shapes
                const auto& D = b.dent;
                for (std::size_t k = 0; k < D.idx.size() && k < D.d.size(); ++k) {
                    const auto& d = D.d[k];
                    if (d.x == 0.0f && d.y == 0.0f && d.z == 0.0f) continue;
                    const std::uint32_t i = D.idx[k];
                    if (i < T.lo || i >= T.hi) continue;
                    auto* p = v.data() + static_cast<std::size_t>(i - T.lo) * b.stride;
                    if (b.full) { float f[3]; std::memcpy(f, p, 12); f[0] += d.x; f[1] += d.y; f[2] += d.z; std::memcpy(p, f, 12); }
                    else { std::uint16_t h[3]; std::memcpy(h, p, 6); h[0] = F2Half(Half2F(h[0]) + d.x); h[1] = F2Half(Half2F(h[1]) + d.y); h[2] = F2Half(Half2F(h[2]) + d.z); std::memcpy(p, h, 6); }
                }
            }
            if (g_perf.liveNormals && b.hasN && !T.vn.empty()) {
                // 2.7.6j: worked out again only once the shapes have moved on a little (most frames of a slow stroke reuse it)
                // (2.7.7: and when the hands' dents changed)
                if (b.litOk && b.last.size() == v.size() && Near(tot, b.litW, 0.02f) && b.litDent == b.dent.ver) ReuseLight(b, v);
                else { Relight(b, v); b.litW = tot; b.litOk = true; b.litDent = b.dent.ver; }
            }
            return v;
        }
        struct Act {
            std::unordered_map<std::string, std::unordered_map<std::string, float>> vals;   // shape -> key -> value
            std::unordered_set<std::string> cleared;   // shape|key taken off RaceMenu
            std::unordered_map<std::string, float> mirror;   // 2.7.7f: shape|key -> the value RaceMenu holds (kept in step)
            std::unordered_set<std::string> covered;   // 2.7.6e: the shapes his found buffers really hold (the rest stay with RaceMenu)
            std::unordered_map<std::string, double> coveredAt;   // 2.7.7m: when each was last held
            std::string desc;                          // 2.7.6e: (what was found on him, for the log - written when it changes)
            std::vector<Buf> bufs;
            bool dirty = true, needRb = false, active = false;
            int ok = -1;               // his body has Anatomica's shapes and buffers Anatomica can write: -1 not looked yet
            const void* root = nullptr; double scanAt = -100.0, wroteAt = -100.0;
            int tier = 1;              // 0 blended every frame, 1 the update rate, 2 twice a second
            Tot from, to; double blendAt = 0.0, blendFor = 0.08; bool blendDone = true;   // (tier 0: blended from - to)
            Tot shown;                 // 2.7.6c: what was last written (put straight back if the game rebuilds his body)
            double writeAt = 0.0;      // 2.7.6c: (when it was written - the rate cap)
            std::unordered_map<std::string, std::pair<float, float>> spr;   // 2.7.6 (tier 0, soft settle): each shape's place and speed
            double simAt = 0.0, flatAt = 0.0;                               // (the last step; the last time a shape showed)
        };
        std::unordered_map<RE::FormID, Act> g_act;
        // 2.7.6k: buffers let go of (a rebuilt body's old pieces) are kept here and dropped in the main update, never in the
        // drawing pass - the last hold on a body piece let go while the game was drawing could free it under the renderer
        std::vector<Buf> g_grave;
        long g_writes = 0, g_rescans = 0, g_fallback = 0, g_smoothFrames = 0; double g_logAt = 0.0;
        // the drawing pass's queue (tiers 1 and 2)
        std::mutex g_qx;
        struct QE { std::shared_ptr<void> hold; std::vector<std::uint8_t> data; std::uint32_t off = 0; std::vector<std::pair<std::uint32_t, std::uint32_t>> runs; };   // (runs empty: all of data)
        std::unordered_map<void*, QE> g_queue;
        // 2.7.6: tier 0 built off the drawing thread - a worker woken by each frame's drawing pass builds the next frame
        std::mutex g_wm; std::condition_variable g_wcv; bool g_wake = false; std::atomic<bool> g_quit{false}; bool g_worker = false;
        void Worker();
        long g_drawn = 0; double g_drawUs = 0.0; double g_bytes = 0.0;
        std::atomic<double> g_drainAt{0.0};
        bool g_hud = false;
        std::atomic<bool> g_failed{false};
        std::string g_why;   // why it switched itself off (the menu says it too)

        void Fail(const std::string& why) {
            if (g_failed.exchange(true)) return;
            g_why = why;
            logger::warn("Anatomica live shapes: switched off for this session - {}. RaceMenu has the shapes back.", why);
        }
        void __stdcall Drain();
        void EqWatchOn();   // 2.7.7e (below)
        bool On() {
            if (!g_perf.live || !g_morph || g_failed) return false;
            if (!g_hud) {   // (the drawing pass that writes them: no menu framework, no live shapes)
                if (!SKSEMenuFramework::IsInstalled()) { Fail("SKSE Menu Framework is not installed (its drawing pass writes them)"); return false; }
                SKSEMenuFramework::AddHudElement(Drain);
                g_hud = true;
                EqWatchOn();   // 2.7.7e
                if (!g_worker) {
                    g_worker = true;
                    std::atexit([] { g_quit = true; { std::lock_guard l(g_wm); g_wake = true; } g_wcv.notify_all(); });
                    std::thread(Worker).detach();
                }
                g_drainAt = Now();
                logger::info("Anatomica live shapes: on - written in the menu framework's drawing pass");
            }
            return true;
        }
        bool HasBulge(RE::Actor* a) {   // 2.7.6f: his belly bulge written live (its update rate)
            if (!On() || !a) return false;
            std::lock_guard lk(g_lx);
            auto it = g_act.find(a->GetFormID());
            if (it == g_act.end() || it->second.ok != 1) return false;
            for (auto& n : it->second.covered) if (n.starts_with("Anatomica Bulge")) return true;
            return false;
        }
        bool Has(RE::Actor* a) {
            if (!On() || !a) return false;
            std::lock_guard lk(g_lx);
            auto it = g_act.find(a->GetFormID());
            return it != g_act.end() && it->second.ok == 1 && it->second.covered.contains("Anatomica Pout");   // (2.7.6f: asked for the pout)
        }
        void Queue(const Buf& b, std::vector<std::uint8_t>&& data, std::uint32_t off, const std::vector<std::pair<std::uint32_t, std::uint32_t>>* runs = nullptr) {
            if (data.empty()) return;
            std::lock_guard q(g_qx);
            auto& e = g_queue[b.vb];
            if (!e.data.empty() && e.off == off && e.data.size() == data.size()) {   // (the same stretch waiting: replaced)
                e.data = std::move(data); e.hold = b.hold;
                if (!runs || runs->empty()) e.runs.clear();
                else if (!e.runs.empty()) {   // 2.7.6j: both lots of changes sent (the waiting one was never uploaded)
                    std::vector<std::pair<std::uint32_t, std::uint32_t>> all = e.runs;
                    all.insert(all.end(), runs->begin(), runs->end());
                    std::sort(all.begin(), all.end());
                    std::vector<std::pair<std::uint32_t, std::uint32_t>> m;
                    for (auto& [st, ln] : all) {
                        if (!m.empty() && st <= m.back().first + m.back().second) m.back().second = std::max(m.back().first + m.back().second, st + ln) - m.back().first;
                        else m.emplace_back(st, ln);
                    }
                    e.runs.swap(m);
                }
                return;
            }
            if (!e.data.empty() && (e.off != off || e.data.size() != data.size())) {   // (a different range waiting: the two joined)
                const std::uint32_t lo = std::min(e.off, off), hi = std::max<std::uint32_t>(e.off + static_cast<std::uint32_t>(e.data.size()), off + static_cast<std::uint32_t>(data.size()));
                if (lo + (hi - lo) <= b.base.size()) {
                    std::vector<std::uint8_t> j(b.base.begin() + lo, b.base.begin() + hi);
                    std::memcpy(j.data() + (e.off - lo), e.data.data(), e.data.size());
                    std::memcpy(j.data() + (off - lo), data.data(), data.size());
                    e.data = std::move(j); e.off = lo; e.hold = b.hold; e.runs.clear(); return;
                }
            }
            e.hold = b.hold;
            e.data = std::move(data);
            e.off = off;
            if (runs) e.runs = *runs; else e.runs.clear();
        }
        // 2.7.6j: only the vertices that changed since the last frame sent (a slow stroke moves a few hundred, not the whole
        // belly) - once every 120 sends it all goes again, in case the game wrote the buffer in between
        long g_deltaSaved = 0;
        // 2.7.6l: what was sent, for the log - every vertex changed, those kept as they were (moved too little), and the bytes
        // of the small sends against the whole-region ones (after a rebuild, and every 120 sends)
        long long g_vChanged = 0, g_vKept = 0;
        double    g_deltaB = 0.0, g_fullB = 0.0;
        long      g_fullN = 0;
        // exact = false (a frame in the middle of a blend): a vertex that moved less than 0.005 units since what the card holds
        // is left as the card holds it - the edge of the bulge, barely moving, was sent again every frame with the rest of it
        // (a whole vertex each: its position, lighting and skin together). The last frame of a blend is exact, so nothing is
        // left off by the end
        void QueueBuilt(const Buf& b, const Tot& w, bool exact = true) {
            auto v = Build(b, w);
            b.dentSent = b.dent.ver;
            if (v.empty()) return;
            const std::uint32_t off = b.t.lo * b.stride;
            if (b.last.size() == v.size() && ++b.sinceFull < 120) {
                std::vector<std::pair<std::uint32_t, std::uint32_t>> runs;
                const std::uint32_t st = b.stride, n = static_cast<std::uint32_t>(v.size() / st);
                const bool keepTiny = !exact && g_perf.liveSkipTiny;
                std::int64_t r0 = -1, rl = -1;
                for (std::uint32_t i = 0; i < n; ++i) {
                    std::uint8_t* const vi = v.data() + static_cast<std::size_t>(i) * st;
                    const std::uint8_t* const li = b.last.data() + static_cast<std::size_t>(i) * st;
                    if (std::memcmp(vi, li, st) == 0) continue;
                    if (keepTiny) {
                        const RE::NiPoint3 d = PosAt(vi, b.full) - PosAt(li, b.full);
                        if (d.x * d.x + d.y * d.y + d.z * d.z < 0.005f * 0.005f) { std::memcpy(vi, li, st); ++g_vKept; continue; }
                    }
                    ++g_vChanged;
                    if (r0 >= 0 && i - rl > 16) { runs.emplace_back(static_cast<std::uint32_t>(r0) * st, static_cast<std::uint32_t>(rl - r0 + 1) * st); r0 = -1; }
                    if (r0 < 0) r0 = i;
                    rl = i;
                }
                if (r0 >= 0) runs.emplace_back(static_cast<std::uint32_t>(r0) * st, static_cast<std::uint32_t>(rl - r0 + 1) * st);
                if (runs.empty()) { ++g_deltaSaved; return; }   // (nothing changed: nothing sent)
                for (auto& r : runs) g_deltaB += r.second;
                b.last = v;
                Queue(b, std::move(v), off, &runs);
                return;
            }
            b.sinceFull = 0;
            b.last = v;
            for (auto& r : b.t.runs) g_fullB += r.second;
            ++g_fullN;
            Queue(b, std::move(v), off, &b.t.runs);
        }
        Tot Lerp(const Tot& a, const Tot& b, float k) {
            std::unordered_map<std::string, std::pair<float, float>> m;
            for (auto& [n, v] : a) m[n].first = v;
            for (auto& [n, v] : b) m[n].second = v;
            Tot out;
            for (auto& [n, ab] : m) { const float v = ab.first + (ab.second - ab.first) * k; if (std::abs(v) > 1e-5f) out.emplace_back(n, v); }
            return out;
        }
        long g_skipFrames = 0;   // 2.7.6c
        // (every shape within a hair of what was written)
        bool Near(const Tot& a, const Tot& b, float eps) {
            std::unordered_map<std::string, float> m;
            for (auto& [n, v] : b) m[n] = v;
            for (auto& [n, v] : a) { auto it = m.find(n); const float o = it == m.end() ? 0.0f : it->second; if (std::abs(v - o) > eps) return false; if (it != m.end()) m.erase(it); }
            for (auto& [n, v] : m) if (std::abs(v) > eps) return false;
            return true;
        }
        // tier 0's shapes now: blended from the last update to this one, or (soft settle) each shape on a spring towards it
        Tot Step(Act& st, double now, bool& done) {
            const float jig = std::clamp(g_perf.liveJiggle, 0.0f, 1.0f);
            const double dt = std::clamp(now - st.simAt, 0.0, 0.1);
            st.simAt = now;
            if (jig <= 1e-3f) {
                st.spr.clear();
                const float k = st.blendFor > 1e-4 ? static_cast<float>(std::clamp((now - st.blendAt) / st.blendFor, 0.0, 1.0)) : 1.0f;
                done = k >= 1.0f;
                return Lerp(st.from, st.to, k);
            }
            if (st.spr.empty()) for (auto& [n, v] : st.from) st.spr[n] = { v, 0.0f };   // (starts where it shows)
            std::unordered_map<std::string, float> tg;
            for (auto& [n, v] : st.to) { tg[n] = v; st.spr.try_emplace(n, 0.0f, 0.0f); }
            const float w = 2.0f * 3.14159265f * 3.5f;          // 3.5 swings a second
            const float z = 1.0f - 0.8f * jig;                  // damping: 1 none past the target .. 0.2 a few wobbles
            const int steps = std::max(1, static_cast<int>(std::ceil(dt * 240.0)));
            const float h = static_cast<float>(dt) / steps;
            done = true;
            Tot out;
            for (auto it = st.spr.begin(); it != st.spr.end();) {
                auto& [x, vel] = it->second;
                const float t = tg.contains(it->first) ? tg[it->first] : 0.0f;
                for (int i = 0; i < steps; ++i) { vel += (w * w * (t - x) - 2.0f * z * w * vel) * h; x += vel * h; }
                if (!std::isfinite(x) || !std::isfinite(vel)) { x = t; vel = 0.0f; }
                const bool still = std::abs(t - x) < 1e-3f && std::abs(vel) < 1e-2f;
                if (still) { x = t; vel = 0.0f; } else done = false;
                if (std::abs(x) > 1e-5f) out.emplace_back(it->first, x);
                if (still && std::abs(t) < 1e-5f) it = st.spr.erase(it); else ++it;
            }
            return out;
        }
        // 2.7.6: the worker - each frame (woken by the drawing pass) the blended men's next shapes built, for the next pass to upload
        void Worker() {
            for (;;) {
                {
                    std::unique_lock l(g_wm);
                    g_wcv.wait_for(l, std::chrono::milliseconds(50), [] { return g_wake; });
                    g_wake = false;
                }
                if (g_quit) return;
                if (g_failed || !g_perf.live) continue;
                std::lock_guard lk(g_lx);
                if (g_quit) return;
                const double now = Now();
                for (auto& [id, st] : g_act) {
                    if (st.tier != 0 || st.ok != 1 || st.blendDone || st.bufs.empty()) continue;
                    bool done = false;
                    const Tot w = Step(st, now, done);
                    // 2.7.6c (Performance options): skipped when it barely changed, or over the rate cap - never the last one
                    bool write = true;
                    bool dentNew = false;   // 2.7.7h: the hands' dents changed - written even when his shapes barely did
                    for (auto& b : st.bufs) if (b.dent.ver != b.dentSent) { dentNew = true; break; }
                    if (!done && !dentNew) {
                        if (g_perf.liveMaxRate > 0 && now - st.writeAt < 1.0 / g_perf.liveMaxRate - 0.002) write = false;
                        if (write && g_perf.liveSkipTiny && Near(w, st.shown, 0.003f)) write = false;
                    }
                    if (write) {
                        st.shown = w; st.writeAt = now;
                        for (auto& b : st.bufs) QueueBuilt(b, w, done);
                        ++g_smoothFrames;
                    } else
                        ++g_skipFrames;
                    if (done) st.blendDone = true;
                }
            }
        }
        // each frame, in the drawing pass: what is waiting uploaded (only the bytes that changed), then the worker woken
        void Scan(RE::Actor* actor, Act& st, double now);
        bool Valid(const Act& st, RE::Actor* actor, bool count = true);
        long g_quickBack = 0;   // 2.7.6c: (the minute's log: shapes put straight back in the drawing pass after a rebuild)
        // 2.7.7: hands pressing into his butt. Each frame in the drawing pass (the game's main thread, his bones as drawn): the
        // hands and fingers of everyone near him as balls; each pressable vertex of his butt that a ball reaches is pushed out of
        // it (and the skin round it drawn in a little), worked back into the buffer's own space through his skinning, eased in and
        // out, and written with his shapes. A hand the animation puts too deep no longer sinks through his butt - it leaves a dent
        struct Ball {
            RE::NiPointer<RE::NiAVObject> n; float r; int side;
            RE::NiPointer<RE::NiAVObject> n2{}; float t = 0.0f;   // 2.7.7m: (a point along or past two bones - his palm, a fingertip)
            RE::NiPoint3 Pos() const { const RE::NiPoint3 a = n->world.translate; return n2 ? a + (n2->world.translate - a) * t : a; }
            int finger = -1; bool onHand = true;   // 2.7.8b: (which finger it is on; on the hand - turned with the wrist - or the forearm)
        };
        struct Balls { const void* root = nullptr; double at = -100.0; std::vector<Ball> b; RE::NiPointer<RE::NiAVObject> pelvis, hand[2], arm[2], idx[2], pinky[2], upper[2], fbase[2][5], ftip[2][5];
                       std::vector<RE::NiPointer<RE::NiAVObject>> gen; };   // (2.7.8d: his schlong's bones, base to tip)   // (2.7.8b: each finger's first joint and its tip)   // (2.7.8a: upper - the upper arm, turned at the shoulder to lift)   // (2.7.7u: idx, pinky - the first knuckles, for the palm's facing)   // (2.7.7o: arm - his forearm, the bone the lift moves)
        std::unordered_map<RE::FormID, Balls> g_balls;
        long g_dentFrames = 0, g_dentVerts = 0; float g_dentDeep = 0.0f; double g_dentUs = 0.0;
        Balls& BallsOf(RE::Actor* a, double now) {
            auto& h = g_balls[a->GetFormID()];
            auto* root = a->Get3D(false);
            if (h.root != root || now - h.at > 5.0) {
                h.root = root; h.at = now; h.b.clear(); h.pelvis.reset(); h.arm[0].reset(); h.arm[1].reset(); h.upper[0].reset(); h.upper[1].reset();
                h.idx[0].reset(); h.idx[1].reset(); h.pinky[0].reset(); h.pinky[1].reset();
                if (root) {
                    static const char* kHand[2] = {"NPC L Hand [LHnd]", "NPC R Hand [RHnd]"};
                    static const char* kS[2] = {"L", "R"};
                    for (int sd = 0; sd < 2; ++sd) {
                        if (auto* o = root->GetObjectByName(RE::BSFixedString(kHand[sd]))) { h.b.push_back({RE::NiPointer<RE::NiAVObject>(o), 2.0f, sd}); h.hand[sd] = RE::NiPointer<RE::NiAVObject>(o); }
                        // 2.7.7m: every finger joint (their first was missed: Finger10, 20 ...), each fingertip (past its last joint) and
                        // the palm - the hand's bone is at the wrist, the joints stop short of the tips: a palm and fingertips buried in
                        // his hip were never seen (the log: "sunk in" 2.8 at most with the whole hand inside him)
                        RE::NiAVObject* fj[5][3]{};
                        for (int f = 0; f <= 4; ++f)
                            for (int j = 0; j <= 2; ++j)
                                if (auto* o = root->GetObjectByName(RE::BSFixedString(std::format("NPC {} Finger{}{} [{}F{}{}]", kS[sd], f, j, kS[sd], f, j)))) {
                                    fj[f][j] = o;
                                    h.b.push_back({RE::NiPointer<RE::NiAVObject>(o), f == 0 ? 0.6f : 0.5f, sd});
                                    h.b.back().finger = f;   // 2.7.8b
                                }
                        for (int f = 0; f <= 4; ++f) {   // 2.7.8b
                            RE::NiAVObject* fb = fj[f][0] ? fj[f][0] : fj[f][1];
                            RE::NiAVObject* ft = fj[f][2] ? fj[f][2] : fj[f][1];
                            h.fbase[sd][f] = RE::NiPointer<RE::NiAVObject>(fb);
                            h.ftip[sd][f] = RE::NiPointer<RE::NiAVObject>(ft != fb ? ft : nullptr);
                        }
                        if (fj[1][0]) h.idx[sd] = RE::NiPointer<RE::NiAVObject>(fj[1][0]);     // 2.7.7u
                        if (fj[4][0]) h.pinky[sd] = RE::NiPointer<RE::NiAVObject>(fj[4][0]);
                        for (int f = 0; f <= 4; ++f)
                            if (fj[f][1] && fj[f][2]) { h.b.push_back({RE::NiPointer<RE::NiAVObject>(fj[f][1]), 0.45f, sd, RE::NiPointer<RE::NiAVObject>(fj[f][2]), 1.9f}); h.b.back().finger = f; }
                        // 2.7.7o: his wrist and the end of his forearm (a palm laid flat on skin sinks at the wrist first), and the forearm
                        // itself as what the lift moves - moving the hand alone bent it at the wrist and the heel of the hand stayed in
                        static const char* kArm[2] = {"NPC L Forearm [LLar]", "NPC R Forearm [RLar]"};
                        static const char* kTw[2] = {"NPC L ForearmTwist2 [LLt2]", "NPC R ForearmTwist2 [RLt2]"};
                        if (auto* fa = root->GetObjectByName(RE::BSFixedString(kArm[sd]))) h.arm[sd] = RE::NiPointer<RE::NiAVObject>(fa);
                        static const char* kUp[2] = {"NPC L UpperArm [LUar]", "NPC R UpperArm [RUar]"};   // 2.7.8a
                        if (auto* ua = root->GetObjectByName(RE::BSFixedString(kUp[sd]))) h.upper[sd] = RE::NiPointer<RE::NiAVObject>(ua);
                        if (auto* tw = root->GetObjectByName(RE::BSFixedString(kTw[sd])); tw && h.hand[sd]) {
                            // (2.7.7x: 2.1 - a man's wrist is about 4 units through; at 1.5 the heel of his hand and his wrist were
                            // measured as lying on the skin while the drawn hand was still a unit or more inside it)
                            h.b.push_back({RE::NiPointer<RE::NiAVObject>(tw), 2.1f, sd});
                            h.b.back().onHand = false;   // 2.7.8b (the forearm)
                            h.b.push_back({h.hand[sd], 2.1f, sd, RE::NiPointer<RE::NiAVObject>(tw), 0.5f});
                        }
                        if (h.hand[sd] && fj[2][0]) {
                            h.b.push_back({h.hand[sd], 2.0f, sd, RE::NiPointer<RE::NiAVObject>(fj[2][0]), 0.35f});   // (2.7.7x: the palm's pads - 1.5 / 1.4 were the bone's line, not the palm's skin)
                            h.b.push_back({h.hand[sd], 1.8f, sd, RE::NiPointer<RE::NiAVObject>(fj[2][0]), 0.7f});
                        }
                    }
                    if (auto* o = root->GetObjectByName(RE::BSFixedString("NPC Pelvis [Pelv]"))) h.pelvis = RE::NiPointer<RE::NiAVObject>(o);
                    h.gen.clear();   // 2.7.8d
                    if (auto* o = root->GetObjectByName(RE::BSFixedString("NPC GenitalsBase [GenBase]"))) h.gen.emplace_back(o);
                    for (int g = 1; g <= 6; ++g)
                        if (auto* o = root->GetObjectByName(RE::BSFixedString(std::format("NPC Genitals0{} [Gen0{}]", g, g)))) h.gen.emplace_back(o);
                }
            }
            return h;
        }
        bool Inv3(const RE::NiMatrix3& m, RE::NiMatrix3& o) {
            const auto& e = m.entry;
            const float c00 = e[1][1] * e[2][2] - e[1][2] * e[2][1], c01 = e[1][2] * e[2][0] - e[1][0] * e[2][2], c02 = e[1][0] * e[2][1] - e[1][1] * e[2][0];
            const float det = e[0][0] * c00 + e[0][1] * c01 + e[0][2] * c02;
            if (std::fabs(det) < 1e-8f || !std::isfinite(det)) return false;
            const float id = 1.0f / det;
            o.entry[0][0] = c00 * id; o.entry[0][1] = (e[0][2] * e[2][1] - e[0][1] * e[2][2]) * id; o.entry[0][2] = (e[0][1] * e[1][2] - e[0][2] * e[1][1]) * id;
            o.entry[1][0] = c01 * id; o.entry[1][1] = (e[0][0] * e[2][2] - e[0][2] * e[2][0]) * id; o.entry[1][2] = (e[0][2] * e[1][0] - e[0][0] * e[1][2]) * id;
            o.entry[2][0] = c02 * id; o.entry[2][1] = (e[0][1] * e[2][0] - e[0][0] * e[2][1]) * id; o.entry[2][2] = (e[0][0] * e[1][1] - e[0][1] * e[1][0]) * id;
            return true;
        }
        // 2.7.7f: a hand the animation puts deeper into his butt than the dent may go is lifted back onto his skin - the move is
        // worked out here (the drawing pass, from where his skin is) and put on the hand's bone right after the game poses that
        // actor next frame (its fingers go with it); measured from where the animation had the hand, so it does not chase itself
        struct Lift {
            RE::NiPointer<RE::NiAVObject> hand[2]; RE::NiPoint3 cur[2], applied[2];
            // 2.7.7u: the hand itself turned at the wrist so its palm lies along his skin (a world turn, as axis x angle, eased)
            RE::NiPointer<RE::NiAVObject> wrist[2]; RE::NiPoint3 rot[2], rotApplied[2];
            // 2.7.7z: what was written into each bone (and the pose under it), so a second call in the same frame (the late hook below)
            // builds on the animation's pose, not on its own lift again
            RE::NiPoint3 wroteT[2], baseT[2]; RE::NiMatrix3 wroteR[2], baseR[2]; bool haveT[2]{}, haveR[2]{};
            // 2.7.8a: the upper arm, turned at the shoulder so the whole arm carries the lift (moving the forearm alone broke the arm at
            // the elbow - it bent the wrong way)
            RE::NiPointer<RE::NiAVObject> upper[2]; RE::NiMatrix3 wroteU[2], baseU[2]; bool haveU[2]{};
            // 2.7.8b: the turns as put on (shoulder place and turn, wrist place) - so where the animation had each ball is worked out
            // exactly (the lift's own share taken back off); and each finger turned up out of his skin at its first joint
            RE::NiPoint3 uS[2], uR[2], wW[2]; bool uOn[2]{};
            RE::NiPointer<RE::NiAVObject> fing[2][5]; RE::NiPoint3 fAxis[2][5]; float fAng[2][5]{};
            RE::NiMatrix3 wroteF[2][5], baseF[2][5]; bool haveF[2][5]{};
        };
        RE::NiMatrix3 AxisAngleM(const RE::NiPoint3& v) {   // 2.7.7u: (Rodrigues: a turn of |v| about v)
            RE::NiMatrix3 m;
            const float a = v.Length();
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) m.entry[r][c] = r == c ? 1.0f : 0.0f;
            if (a < 1e-6f) return m;
            const float x = v.x / a, y = v.y / a, z = v.z / a, c = std::cos(a), s = std::sin(a), t = 1.0f - c;
            m.entry[0][0] = t * x * x + c;     m.entry[0][1] = t * x * y - s * z; m.entry[0][2] = t * x * z + s * y;
            m.entry[1][0] = t * x * y + s * z; m.entry[1][1] = t * y * y + c;     m.entry[1][2] = t * y * z - s * x;
            m.entry[2][0] = t * x * z - s * y; m.entry[2][1] = t * y * z + s * x; m.entry[2][2] = t * z * z + c;
            return m;
        }
        std::mutex g_liftx;
        std::unordered_map<RE::FormID, Lift> g_lift;
        float g_liftMost = 0.0f; long g_liftFrames = 0; long g_atSchlong = 0;   // (2.7.8d)
        long g_schlongBones = 0; float g_schlongNear = 1e9f;   // 2.7.8e: (the log: his schlong's bones found, the nearest hand point to its root)
        void LiftHands(RE::Actor* a) {   // (the pose hook - any thread)
            if (!a || g_failed) return;
            std::unique_lock l(g_liftx, std::try_to_lock);
            if (!l.owns_lock()) return;
            auto it = g_lift.find(a->GetFormID());
            if (it == g_lift.end()) return;
            auto& L = it->second;
            for (int sd = 0; sd < 2; ++sd) {
                L.applied[sd] = RE::NiPoint3{};
                L.uOn[sd] = false;   // 2.7.8b
                auto* h = L.hand[sd].get();
                if (!h || !h->parent || L.cur[sd].SqrLength() < 1e-6f) continue;
                if (auto* u = L.upper[sd].get(); u && u->parent && L.wrist[sd]) {   // 2.7.8a: the arm turned at the shoulder
                    const RE::NiPoint3 v = L.wrist[sd]->world.translate - u->world.translate;
                    const float vl = v.Length();
                    RE::NiPoint3 ax = v.Cross(L.cur[sd]);
                    const float al = ax.Length();
                    if (vl > 2.0f && al > 1e-6f) {
                        const float ang = std::atan(L.cur[sd].Length() / vl);
                        const RE::NiMatrix3& P = u->parent->world.rotate;
                        const RE::NiMatrix3 now = u->local.rotate;
                        bool mine = L.haveU[sd];
                        for (int r = 0; r < 3 && mine; ++r) for (int c2 = 0; c2 < 3; ++c2) if (std::abs(now.entry[r][c2] - L.wroteU[sd].entry[r][c2]) > 1e-5f) { mine = false; break; }
                        const RE::NiMatrix3 base = mine ? L.baseU[sd] : now;
                        u->local.rotate = P.Transpose() * AxisAngleM(ax * (ang / al)) * P * base;
                        L.baseU[sd] = base; L.wroteU[sd] = u->local.rotate; L.haveU[sd] = true;
                        L.uS[sd] = u->world.translate; L.uR[sd] = ax * (ang / al); L.uOn[sd] = true;   // 2.7.8b
                        RE::NiUpdateData ud{};
                        u->Update(ud);
                        L.applied[sd] = L.cur[sd];
                        continue;
                    }
                }
                const RE::NiTransform& pw = h->parent->world;
                if (pw.scale < 1e-4f) continue;
                {   // 2.7.7z: on the animation's pose (this call may come twice a frame - once after the pose is made, once just before
                    // he is drawn: the animation wrote the arm again after the first, and the lift never showed)
                    const RE::NiPoint3 now = h->local.translate;
                    const bool mine = L.haveT[sd] && (now - L.wroteT[sd]).SqrLength() < 1e-8f;
                    const RE::NiPoint3 base = mine ? L.baseT[sd] : now;
                    h->local.translate = base + (pw.rotate.Transpose() * L.cur[sd]) * (1.0f / pw.scale);
                    L.baseT[sd] = base; L.wroteT[sd] = h->local.translate; L.haveT[sd] = true;
                }
                // 2.7.7i: and its place (and its fingers') worked out now - this frame's were already worked out by the time the pose
                // is done, and the next pose put the hand back, so the lift never showed (the log: lifted the full 10 units, every
                // frame, and the hand still through his butt). As the schlong guide does
                RE::NiUpdateData ud{};
                h->Update(ud);
                L.applied[sd] = L.cur[sd];
            }
            for (int sd = 0; sd < 2; ++sd) {   // 2.7.7u: then the hand turned at the wrist (its fingers with it)
                L.rotApplied[sd] = RE::NiPoint3{};
                auto* w = L.wrist[sd].get();
                if (!w || !w->parent || L.rot[sd].SqrLength() < 1e-8f) continue;
                const RE::NiMatrix3& P = w->parent->world.rotate;
                {   // 2.7.7z: (as above)
                    const RE::NiMatrix3 now = w->local.rotate;
                    bool mine = L.haveR[sd];
                    for (int r = 0; r < 3 && mine; ++r) for (int c2 = 0; c2 < 3; ++c2) if (std::abs(now.entry[r][c2] - L.wroteR[sd].entry[r][c2]) > 1e-5f) { mine = false; break; }
                    const RE::NiMatrix3 base = mine ? L.baseR[sd] : now;
                    w->local.rotate = P.Transpose() * AxisAngleM(L.rot[sd]) * P * base;
                    L.baseR[sd] = base; L.wroteR[sd] = w->local.rotate; L.haveR[sd] = true;
                }
                RE::NiUpdateData ud{};
                w->Update(ud);
                L.rotApplied[sd] = L.rot[sd];
                L.wW[sd] = w->world.translate;   // 2.7.8b
            }
            for (int sd = 0; sd < 2; ++sd)   // 2.7.8b: then each finger turned up out of his skin at its first joint
                for (int f = 0; f < 5; ++f) {
                    auto* fn = L.fing[sd][f].get();
                    if (!fn || !fn->parent || L.fAng[sd][f] < 1e-4f) continue;
                    const RE::NiMatrix3& P = fn->parent->world.rotate;
                    const RE::NiMatrix3 now = fn->local.rotate;
                    bool mine = L.haveF[sd][f];
                    for (int r = 0; r < 3 && mine; ++r) for (int c2 = 0; c2 < 3; ++c2) if (std::abs(now.entry[r][c2] - L.wroteF[sd][f].entry[r][c2]) > 1e-5f) { mine = false; break; }
                    const RE::NiMatrix3 base = mine ? L.baseF[sd][f] : now;
                    fn->local.rotate = P.Transpose() * AxisAngleM(L.fAxis[sd][f] * L.fAng[sd][f]) * P * base;
                    L.baseF[sd][f] = base; L.wroteF[sd][f] = fn->local.rotate; L.haveF[sd][f] = true;
                    RE::NiUpdateData ud{};
                    fn->Update(ud);
                }
        }
        // 2.7.7g: only for a man in a scene, and never his own hands - standing after the scene, his hands by his sides reached
        // into his butt and thighs: dents every frame (2,400 vertices, 5.8 ms) and his own hands pushed 4 units out - the prints
        // that stayed and moved about after the scene
        std::unordered_set<RE::FormID> g_inScene;
        struct OwnerStat { long frames = 0, balls = 0, touching = 0; float need = 0.0f; };
        std::map<RE::FormID, OwnerStat> g_ownerStat;   // 2.7.7h: whose hands were near, and how deep the animation put them
        void SceneState(RE::FormID id, bool in) { std::lock_guard lk(g_lx); if (in) g_inScene.insert(id); else g_inScene.erase(id); }
        // 2.7.7v: every man in a scene has his skin read for hands to press and rest on - not only the one Anatomica shapes (the one
        // being taken). His partner's hands sank into his own thighs, belly and hips: nothing of that skin was known, so nothing
        // lifted those hands out or dented under them
        void Touchable(RE::Actor* a) {
            if (!a || !g_perf.handPress || !a->Is3DLoaded()) return;
            // 2.7.8a: only if the lock is free - the hands' dents hold it in the drawing pass (~7 ms a frame), and this waited for them
            // on the game's thread every tick: "start" took 3-6 ms a tick (up to 20) all through a scene with hands on him
            std::unique_lock lk(g_lx, std::try_to_lock);
            if (!lk.owns_lock()) return;
            auto& st = g_act[a->GetFormID()];
            const double now = Now();
            if (st.ok == -1 || (st.ok == 0 && now - st.scanAt > 5.0)) Scan(a, st, now);
        }
        double g_dentAt = 0.0;
        namespace Detect { void Tick(double now); }   // 2.7.7l (below)
        void Dents(double now) {   // (g_lx held)
            const float dt = static_cast<float>(std::clamp(now - g_dentAt, 0.0, 0.1));
            g_dentAt = now;
            const auto t0 = std::chrono::steady_clock::now();
            // the hands that may reach: everyone loaded reach a man with pressable vertices (the player too - his own hands)
            std::vector<RE::Actor*> owners;
            if (g_perf.handPress) {
                if (auto* pc = RE::PlayerCharacter::GetSingleton(); pc && pc->Is3DLoaded()) owners.push_back(pc);
                if (auto* pl = RE::ProcessLists::GetSingleton())
                    for (auto& hnd : pl->highActorHandles) { auto ap = hnd.get(); if (ap && ap.get() && ap->Is3DLoaded() && !ap->IsDead()) owners.push_back(ap.get()); }
            }
            const float mx = std::clamp(g_perf.handPressMax, 0.2f, 6.0f), soft = std::clamp(g_perf.handPressSoft, 0.0f, 4.0f);
            auto ss = [](float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); };
            std::map<std::pair<RE::FormID, int>, std::pair<float, RE::NiPoint3>> liftNeed;   // 2.7.7f: (most past the dent, which way)
            std::map<std::pair<RE::FormID, int>, std::pair<float, float>> liftSum;           // 2.7.8j: (sum of each point's need, sum of its square)
            struct FingerNeed { float pen[5]{ -1e9f, -1e9f, -1e9f, -1e9f, -1e9f }; RE::NiPoint3 n[5]; bool seen[5]{}; };
            std::map<std::pair<RE::FormID, int>, FingerNeed> fingerNeed;   // 2.7.8b: each finger's deepest point as drawn now
            for (auto& [id, st] : g_act) {
                if (st.ok != 1 || st.bufs.empty()) continue;
                bool has = false;
                for (auto& b : st.bufs) if (!b.dent.idx.empty()) { has = true; break; }
                if (!has) continue;
                auto* a = RE::TESForm::LookupByID<RE::Actor>(id);
                struct RB { RE::NiPoint3 c, ca; float r; RE::FormID who; int side; int finger; };
                std::vector<RB> reach;
                if (g_perf.handPress && a && a->Is3DLoaded() && g_inScene.contains(id)) {
                    auto& me = BallsOf(a, now);
                    if (me.pelvis) {
                        const RE::NiPoint3 pv = me.pelvis->world.translate;
                        for (auto* o : owners) {
                            if (o == a || o->GetPosition().GetDistance(a->GetPosition()) > 250.0f) continue;   // (2.7.7g: not his own)
                            auto& ob = BallsOf(o, now);
                            auto& os = g_ownerStat[o->GetFormID()]; ++os.frames;
                            RE::NiPoint3 ap[2]{}, uS[2]{}, uR[2]{}, wW[2]{}, wR[2]{}; bool uOn[2]{};
                            { std::lock_guard l(g_liftx); if (auto it = g_lift.find(o->GetFormID()); it != g_lift.end()) for (int q = 0; q < 2; ++q) {
                                ap[q] = it->second.applied[q]; uS[q] = it->second.uS[q]; uR[q] = it->second.uR[q]; uOn[q] = it->second.uOn[q];
                                wW[q] = it->second.wW[q]; wR[q] = it->second.rotApplied[q]; } }
                            // 2.7.8g: a hand any part of which is at his schlong is left wholly to the animation - only its points there were
                            // left, and the rest of it (wrist, palm on his thigh) was lifted and turned: the lift moved the whole arm and
                            // pulled the hand off his schlong, a handjob could never close
                            bool handAt[2]{};
                            for (auto& B : ob.b) {
                                if (!B.n) continue;
                                const RE::NiPoint3 bp = B.Pos();
                                for (std::size_t g = 0; g + 1 < me.gen.size() && !handAt[B.side]; ++g) {
                                    if (!me.gen[g] || !me.gen[g + 1]) continue;
                                    const RE::NiPoint3 a0 = me.gen[g]->world.translate, ab = me.gen[g + 1]->world.translate - a0;
                                    const float l2 = ab.SqrLength();
                                    const float t = l2 > 1e-6f ? std::clamp((bp - a0).Dot(ab) / l2, 0.0f, 1.0f) : 0.0f;
                                    if ((bp - (a0 + ab * t)).Length() < B.r + 3.5f) handAt[B.side] = true;
                                }
                            }
                            for (auto& B : ob.b) {
                                if (!B.n) continue;
                                const RE::NiPoint3 bp = B.Pos();
                                if (handAt[B.side]) { ++g_atSchlong; continue; }   // 2.7.8g
                                // 2.7.8d: a hand at his schlong (holding it, stroking it) is left as the animation has it - near his thighs and
                                // belly it was lifted off them, fought the animation for the schlong and slid about
                                bool atSchlong = false;
                                for (std::size_t g = 0; g + 1 < me.gen.size() && !atSchlong; ++g) {
                                    if (!me.gen[g] || !me.gen[g + 1]) continue;
                                    const RE::NiPoint3 a0 = me.gen[g]->world.translate, ab = me.gen[g + 1]->world.translate - a0;
                                    const float l2 = ab.SqrLength();
                                    const float t = l2 > 1e-6f ? std::clamp((bp - a0).Dot(ab) / l2, 0.0f, 1.0f) : 0.0f;
                                    if ((bp - (a0 + ab * t)).Length() < B.r + 3.5f) atSchlong = true;
                                }
                                if (!me.gen.empty() && me.gen[0]) g_schlongNear = std::min(g_schlongNear, (bp - me.gen[0]->world.translate).Length());   // 2.7.8e (log)
                                if (atSchlong) { ++g_atSchlong; continue; }
                                if (bp.GetDistance(pv) < 48.0f) {   // (2.7.7l: 32 - his waist too)
                                    // 2.7.8b: where the animation had it - the wrist's turn and the shoulder's turn taken back off exactly
                                    // (taking the hand's lift off every ball alike was wrong once the arm turned at the shoulder: a fingertip
                                    // moves further than the wrist - the lift chased itself and his hand jittered)
                                    RE::NiPoint3 ca = bp - ap[B.side];
                                    if (uOn[B.side]) {
                                        RE::NiPoint3 q2 = bp;
                                        if (B.onHand && wR[B.side].SqrLength() > 1e-10f) q2 = wW[B.side] + AxisAngleM(wR[B.side] * -1.0f) * (q2 - wW[B.side]);
                                        ca = uS[B.side] + AxisAngleM(uR[B.side] * -1.0f) * (q2 - uS[B.side]);
                                    }
                                    reach.push_back({bp, ca, B.r, o->GetFormID(), B.side, B.finger});
                                    ++os.balls;
                                }
                            }
                        }
                    }
                }
                bool any = false;
                // 2.7.7s: each ball's nearest skin point (and how far under it the animation had the ball) - the lift was measured only
                // where a vertex lay within the ball's own small radius of its centre's line: a hand put 9 deep was lifted 1.6
                std::vector<float> nearD(reach.size(), 1e30f), nearPen(reach.size(), 0.0f);
                std::vector<RE::NiPoint3> nearN(reach.size());
                // 2.7.7w: and the nearest skin to where the ball is DRAWN now (the lift and the wrist's turn on it) - the lift was worked
                // out from the animation's place alone (the lift taken back off, the turn not): the turn at the wrist put the fingers
                // further in than that read, and the hand came out "lifted 2.96" with its fingers still through his butt
                std::vector<float> nearDc(reach.size(), 1e30f), nearPenC(reach.size(), 0.0f);
                std::vector<RE::NiPoint3> nearNc(reach.size());
                RE::NiPoint3 pelvisW{};
                std::vector<RE::NiPoint3> genP;   // 2.7.8e: his schlong's bones as drawn (base to tip)
                if (a) { auto& me = BallsOf(a, now); if (me.pelvis) pelvisW = me.pelvis->world.translate;
                         for (auto& gb : me.gen) if (gb) genP.push_back(gb->world.translate);
                         g_schlongBones = std::max<long>(g_schlongBones, static_cast<long>(genP.size())); }
                std::map<const void*, std::vector<RE::NiPoint3>> wantOf;   // 2.7.7m: (worked out once a shape - its buffers hold the same skin)
                for (auto& b : st.bufs) {
                    auto& D = b.dent;
                    if (D.idx.empty() || (!D.any && reach.empty())) continue;
                    if (D.n.size() != D.idx.size()) continue;
                    auto* si = b.geo ? b.geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
                    auto* sd = si ? si->skinData.get() : nullptr;
                    std::vector<RE::NiPoint3> want(D.idx.size(), RE::NiPoint3{});
                    const void* wk = static_cast<const void*>(b.geo.get());
                    auto wf = wantOf.find(wk);
                    const bool reuse = wf != wantOf.end() && wf->second.size() == want.size();
                    if (reuse) want = wf->second;
                    if (!reuse && !reach.empty() && sd && si->bones) {
                        const std::uint32_t nb = sd->GetBoneCount();
                        std::vector<RE::NiTransform> M(nb);
                        std::vector<char> ok(nb, 0);
                        auto mOf = [&](std::uint16_t k) -> const RE::NiTransform* {
                            if (k >= nb) return nullptr;
                            if (!ok[k]) {
                                auto* bo = si->bones[k];
                                if (!bo) return nullptr;
                                const RE::NiTransform& W = (si->boneWorldTransforms && si->boneWorldTransforms[k]) ? *si->boneWorldTransforms[k] : bo->world;
                                M[k] = W * sd->GetBoneDataSkinToBone(k); ok[k] = 1;
                            }
                            return &M[k];
                        };
                        // 2.7.7l: only the skin near a hand worked out fully - his whole hips and thighs are pressable now; each vertex
                        // placed first by its strongest bone alone (one transform) and skipped when no ball is anywhere near it
                        // 2.7.7m: a box round each hand (one box round both took in everything between them - 15 ms a frame)
                        struct Box { RE::NiPoint3 lo{ 1e30f, 1e30f, 1e30f }, hi{ -1e30f, -1e30f, -1e30f }; };
                        std::map<std::pair<RE::FormID, int>, Box> boxes;
                        {
                            const float pad = mx + (g_perf.handLift ? std::clamp(g_perf.handLiftMax, 0.0f, 15.0f) : 0.0f) + soft + 2.0f;
                            for (auto& RBk : reach) {
                                auto& bx = boxes[{ RBk.who, RBk.side }];
                                for (const RE::NiPoint3* c : { &RBk.c, &RBk.ca }) {
                                    bx.lo.x = std::min(bx.lo.x, c->x - RBk.r - pad); bx.lo.y = std::min(bx.lo.y, c->y - RBk.r - pad); bx.lo.z = std::min(bx.lo.z, c->z - RBk.r - pad);
                                    bx.hi.x = std::max(bx.hi.x, c->x + RBk.r + pad); bx.hi.y = std::max(bx.hi.y, c->y + RBk.r + pad); bx.hi.z = std::max(bx.hi.z, c->z + RBk.r + pad);
                                }
                            }
                        }
                        for (std::size_t q = 0; q < D.idx.size(); ++q) {
                            {
                                int kb = -1; float wb = 0.0f;
                                for (int k = 0; k < 4; ++k) if (D.w[q][k] > wb) { wb = D.w[q][k]; kb = k; }
                                if (kb < 0) continue;
                                const auto* m0 = mOf(D.bone[q][kb]);
                                if (!m0) continue;
                                const RE::NiPoint3 x0 = *m0 * D.p[q];
                                bool inBox = false;
                                for (auto& [bk, bx] : boxes)
                                    if (x0.x >= bx.lo.x && x0.y >= bx.lo.y && x0.z >= bx.lo.z && x0.x <= bx.hi.x && x0.y <= bx.hi.y && x0.z <= bx.hi.z) { inBox = true; break; }
                                if (!inBox) continue;
                                // 2.7.7t: the lift measured here, from this cheap placing (each ball's nearest skin), and the full skinning
                                // done only for skin near enough a ball to be pressed - with the hand settings at their highest every vertex
                                // in a 27-unit box round each hand was skinned in full: 6,400 a frame, 13 ms
                                RE::NiPoint3 nw0 = m0->rotate * D.n[q];
                                const float nl0 = nw0.Length();
                                if (nl0 > 1e-6f) {
                                    nw0 = nw0 * (1.0f / nl0);
                                    if (nw0.Dot(x0 - pelvisW) < 0.0f) nw0 = nw0 * -1.0f;
                                }
                                bool pressNear = false;
                                for (std::size_t bi = 0; bi < reach.size(); ++bi) {
                                    const auto& RBk = reach[bi];
                                    if (g_perf.handLift && nl0 > 1e-6f) {
                                        const RE::NiPoint3 ca = RBk.ca - x0;
                                        const float d2 = ca.SqrLength();
                                        if (d2 < nearD[bi]) { nearD[bi] = d2; nearN[bi] = nw0; nearPen[bi] = RBk.r - ca.Dot(nw0); }
                                        const RE::NiPoint3 cc = RBk.c - x0;   // 2.7.7w
                                        const float d2c = cc.SqrLength();
                                        if (d2c < nearDc[bi]) { nearDc[bi] = d2c; nearNc[bi] = nw0; nearPenC[bi] = RBk.r - cc.Dot(nw0); }
                                    }
                                    const float reachP = RBk.r + soft + mx + 2.0f;
                                    if ((RBk.c - x0).SqrLength() < reachP * reachP) pressNear = true;
                                }
                                if (!pressNear) continue;
                            }
                            RE::NiPoint3 x{}; RE::NiMatrix3 A; for (auto& row : A.entry) for (auto& e : row) e = 0.0f;
                            float wt = 0.0f;
                            for (int k = 0; k < 4; ++k) {
                                if (D.w[q][k] <= 0.0f) continue;
                                const auto* m = mOf(D.bone[q][k]);
                                if (!m) continue;
                                x += (*m * D.p[q]) * D.w[q][k];
                                for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) A.entry[r][c] += m->rotate.entry[r][c] * m->scale * D.w[q][k];
                                wt += D.w[q][k];
                            }
                            if (wt < 0.5f) continue;
                            // 2.7.7d: pressed IN, along his skin - a finger the animation sinks under his skin was a ball whose centre
                            // lay below it, and the skin over it was pushed away from that centre: outward, over the finger (no dent)
                            RE::NiPoint3 nw = A * D.n[q];
                            { const float nl = nw.Length(); if (nl < 1e-6f) continue; nw = nw * (1.0f / nl); }
                            if (nw.Dot(x - pelvisW) < 0.0f) nw = nw * -1.0f;   // (outward: away from his middle)
                            // 2.7.8e: never round the root of his schlong - "away from his middle" points the wrong way in his groin, and
                            // a hand there (a handjob) pulled his groin skin out towards it in a flap
                            if (genP.size() >= 2) {
                                bool nearRoot = false;
                                for (std::size_t g = 0; g < std::min<std::size_t>(genP.size(), 3) && !nearRoot; ++g)
                                    if ((x - genP[g]).Length() < 6.0f) nearRoot = true;
                                if (nearRoot) continue;
                            }
                            float depth = 0.0f;
                            // 2.7.7j: a ball deeper under this vertex's skin than any hand could be pressed or lifted is on the far
                            // side of him (its line through his body passes the hand): not this skin's (the log had hands "sunk in"
                            // 49 units - his other cheek's skin - and the lift was pulled every way at once)
                            const float deepest = mx + (g_perf.handLift ? std::clamp(g_perf.handLiftMax, 0.0f, 15.0f) : 0.0f) + 2.0f;
                            for (auto& RBk : reach) {
                                const RE::NiPoint3& c = RBk.c; const float r = RBk.r;
                                // (2.7.7t: the lift is measured above, from every vertex in the box)
                                const RE::NiPoint3 cv = c - x;
                                const float h = cv.Dot(nw);                     // the ball's centre above his skin (below: < 0)
                                const RE::NiPoint3 lat = cv - nw * h;
                                const float l = lat.Length();
                                if (l >= r + soft || h > r + 0.05f || h < -(deepest + r)) continue;
                                float dd = 0.0f;
                                if (l < r) dd = std::max(0.0f, std::sqrt(r * r - l * l) - h);   // (down to the ball's underside)
                                else if (soft > 0.0f) dd = 0.35f * std::max(0.0f, r - h) * ss(1.0f - (l - r) / soft);   // (the skin round it drawn in)
                                depth = std::max(depth, dd);
                            }
                            if (depth < 1e-4f) continue;
                            RE::NiPoint3 push = nw * -std::min(depth, mx);
                            RE::NiMatrix3 Ai;
                            if (!Inv3(A, Ai)) continue;
                            want[q] = Ai * push * D.k[q];
                        }
                        wantOf[wk] = want;
                    }
                    // eased: in quickly, out a little slower (a hand lifting off leaves the skin to come back, not snap)
                    const float kin = 1.0f - std::exp(-dt / 0.03f), kout = 1.0f - std::exp(-dt / 0.10f);
                    float moved = 0.0f, deep = 0.0f; long n = 0; bool bany = false;
                    for (std::size_t q = 0; q < D.idx.size(); ++q) {
                        auto& d = D.d[q]; const auto& w = want[q];
                        const RE::NiPoint3 old = d;
                        d += (w - d) * (w.SqrLength() >= d.SqrLength() ? kin : kout);
                        if (w.SqrLength() == 0.0f && d.SqrLength() < 1e-6f) d = RE::NiPoint3{};
                        moved = std::max(moved, (d - old).Length());
                        const float dl = d.Length();
                        if (dl > 0.0f) { bany = true; ++n; deep = std::max(deep, dl); }
                    }
                    const bool was = D.any;
                    D.any = bany;
                    if (bany) { any = true; g_dentVerts += n; g_dentDeep = std::max(g_dentDeep, deep); }
                    if (moved > 0.004f || (was && !bany)) {
                        ++D.ver;
                        if (st.blendDone || st.tier != 0) { QueueBuilt(b, st.shown); b.written = true; }   // (while he is blended every frame the worker writes it with his shapes; 2.7.7f: otherwise always - after the scene the last dent stayed on him)
                    }
                }
                if (g_perf.handLift) {   // 2.7.7s: the hands' lifts from their balls' nearest skin
                    const float from = 0.25f * mx;   // (2.7.8i: back to 0.25 - at 0.35 his wrist sank into him again; the hand far off is left to the
                                                     // "only over his skin" check below)
                    const float deepest = mx + std::clamp(g_perf.handLiftMax, 0.0f, 15.0f) + 2.0f;
                    for (std::size_t bi = 0; bi < reach.size(); ++bi) {
                        if (nearD[bi] > 1e29f || std::sqrt(nearD[bi]) > deepest + reach[bi].r) continue;
                        {   // 2.7.8h: only over his skin - a hand off to the side of the nearest pressable skin (on his chest in a hug, the
                            // skin found was his belly's, far below) read that skin's facing and was lifted and turned every which way
                            const float along = reach[bi].r - nearPen[bi];
                            const float lat2 = nearD[bi] - along * along;
                            if (lat2 > (reach[bi].r + 2.5f) * (reach[bi].r + 2.5f)) continue;
                        }
                        float need = nearPen[bi];
                        // 2.7.7w: or what the drawn hand says - how far in it is drawn now, plus the lift already on it (along his skin's
                        // facing there): the deeper of the two
                        // (2.7.8b: the drawn hand's depth no longer added - with the animation's place worked out exactly it only fed the
                        // lift back into itself)
                        if (reach[bi].finger >= 0 && nearDc[bi] < 1e29f && std::sqrt(nearDc[bi]) <= deepest + reach[bi].r) {   // 2.7.8b
                            auto& fnd = fingerNeed[{reach[bi].who, reach[bi].side}];
                            const int fi2 = reach[bi].finger;
                            fnd.pen[fi2] = std::max(fnd.pen[fi2], nearPenC[bi]);
                            if (nearPenC[bi] > 0.0f) fnd.n[fi2] += nearNc[bi] * nearPenC[bi];
                            fnd.seen[fi2] = true;
                        }
                        if (need > 0.0f) { auto& os2 = g_ownerStat[reach[bi].who]; ++os2.touching; os2.need = std::max(os2.need, need); }
                        if (need > from) {
                            auto& lx = liftNeed[{reach[bi].who, reach[bi].side}];
                            if (need - from > lx.first) lx.first = need - from;
                            lx.second += nearN[bi] * (need - from);
                            auto& ls = liftSum[{reach[bi].who, reach[bi].side}];
                            ls.first += need - from; ls.second += (need - from) * (need - from);
                        }
                    }
                }
                if (any) { st.flatAt = now; ++g_dentFrames; }
            }
            {   // 2.7.7f: the hands' lifts, eased (up quickly, back down a little slower)
                const float lmax = g_perf.handLift ? std::clamp(g_perf.handLiftMax, 0.0f, 15.0f) : 0.0f;
                const float kin = 1.0f - std::exp(-dt / 0.12f), kout = 1.0f - std::exp(-dt / 0.3f);   // (2.7.8a: slower - the hands twitched)
                std::lock_guard l(g_liftx);
                for (auto& [k, v] : liftNeed) {
                    auto& L = g_lift[k.first];
                    if (!L.hand[k.second]) if (auto* o = RE::TESForm::LookupByID<RE::Actor>(k.first)) { auto& bb = BallsOf(o, now); L.hand[k.second] = bb.arm[k.second] ? bb.arm[k.second] : bb.hand[k.second]; }   // (2.7.7o: his forearm, if found)
                    if (!L.wrist[k.second]) if (auto* o = RE::TESForm::LookupByID<RE::Actor>(k.first)) L.wrist[k.second] = BallsOf(o, now).hand[k.second];   // 2.7.7u
                    if (!L.upper[k.second]) if (auto* o = RE::TESForm::LookupByID<RE::Actor>(k.first)) L.upper[k.second] = BallsOf(o, now).upper[k.second];   // 2.7.8a
                }
                for (auto& [k, v] : fingerNeed) {   // 2.7.8b: each finger turned up out of his skin at its first joint, a step at a time
                    auto* o = RE::TESForm::LookupByID<RE::Actor>(k.first);
                    if (!o) continue;
                    auto& bb = BallsOf(o, now);
                    auto& L = g_lift[k.first];
                    for (int f = 0; f < 5; ++f) {
                        if (!v.seen[f] || !bb.fbase[k.second][f] || !bb.ftip[k.second][f]) continue;
                        L.fing[k.second][f] = bb.fbase[k.second][f];
                        float& ang = L.fAng[k.second][f];
                        if (v.pen[f] > 0.05f && v.n[f].SqrLength() > 1e-8f) {
                            const RE::NiPoint3 dir = bb.ftip[k.second][f]->world.translate - bb.fbase[k.second][f]->world.translate;
                            RE::NiPoint3 nn = v.n[f]; nn.Unitize();
                            RE::NiPoint3 ax = dir.Cross(nn);
                            const float al = ax.Length(), dl = dir.Length();
                            if (al > 1e-5f && dl > 0.5f) {
                                L.fAxis[k.second][f] = ax * (1.0f / al);
                                ang = std::min(ang + (f == 0 ? 0.3f : 0.15f) * std::atan(v.pen[f] / dl), f == 0 ? 0.5f : 0.75f);   // (2.7.8i: the thumb at its old step and up to 29 degrees - it still pressed in)   // (2.7.8h: half the step)   // (at most about 43 degrees; 2.7.8c: the thumb 17 - turned at its root it swung right out)
                            }
                        } else if (v.pen[f] < -0.6f)   // (2.7.8h: and held while it rests on the skin - it went in, came out, let go and
                                                        // went in again: the hand went back and forth on his leg)
                            ang = std::max(0.0f, ang - dt * 2.0f);   // (2.7.8c: back down quicker once it is out - moving to the next pose the turn
                                                                      // stayed on the moving hand and the fingers stood up the wrong way)
                    }
                }
                for (auto it = g_lift.begin(); it != g_lift.end();) {
                    auto& L = it->second;
                    bool live = false;
                    for (int sd = 0; sd < 2; ++sd) {
                        RE::NiPoint3 want{};
                        if (auto f = liftNeed.find({it->first, sd}); f != liftNeed.end() && lmax > 0.0f) {
                            const float dl = f->second.second.Length();
                            // 2.7.8j: not the deepest point alone - half that, half the points' depth-weighted average - and less still when
                            // the skin under the hand faces many ways (a hand round his thigh: its points' facings cancel out, the way to lift
                            // swung from side to side with his leg and the hand went back and forth, always at the full lift, the palm off
                            // his skin). The fingers' own turns take what is left.
                            float mag = f->second.first;
                            if (auto sm = liftSum.find(f->first); sm != liftSum.end() && sm->second.first > 1e-5f) {
                                const float avg = sm->second.second / sm->second.first;
                                const float agree = std::clamp(dl / sm->second.first, 0.0f, 1.0f);   // 1: all one way
                                mag = (0.5f * mag + 0.5f * avg) * Smooth(std::clamp((agree - 0.3f) / 0.5f, 0.0f, 1.0f));
                            }
                            if (dl > 1e-5f) want = f->second.second * (std::min(mag, lmax) / dl);
                        }
                        L.cur[sd] += (want - L.cur[sd]) * (want.SqrLength() >= L.cur[sd].SqrLength() ? kin : kout);
                        {   // 2.7.7u: the palm laid along his skin - the palm's facing (from the wrist and the first knuckles of the
                            // index and little fingers, as the animation had them: the turn already put on taken back off) turned to face
                            // straight into him, at most 35 degrees. The wrist was what stayed in him: the hand was lifted at the forearm
                            // and kept the animation's angle, the heel of the hand still down in his skin
                            RE::NiPoint3 wantR{};
                            auto f = liftNeed.find({it->first, sd});
                            if (f != liftNeed.end() && f->second.second.SqrLength() > 1e-8f)
                                if (auto* o = RE::TESForm::LookupByID<RE::Actor>(it->first)) {
                                    auto& bb = BallsOf(o, now);
                                    if (bb.hand[sd] && bb.idx[sd] && bb.pinky[sd]) {
                                        const RE::NiPoint3 wr = bb.hand[sd]->world.translate;
                                        RE::NiPoint3 pn = (bb.idx[sd]->world.translate - wr).Cross(bb.pinky[sd]->world.translate - wr);
                                        const float pl = pn.Length();
                                        if (pl > 1e-4f) {
                                            pn = pn * (1.0f / pl);
                                            pn = AxisAngleM(L.rotApplied[sd] * -1.0f) * pn;   // (as the animation had it)
                                            if (L.uOn[sd]) pn = AxisAngleM(L.uR[sd] * -1.0f) * pn;   // 2.7.8g: (and the shoulder's turn - left on, the palm's turn chased it: the hand jittered)
                                            RE::NiPoint3 n = f->second.second; n.Unitize();     // (his skin's outward facing there)
                                            const RE::NiPoint3 in = n * -1.0f;
                                            if (pn.Dot(in) < 0.0f) pn = pn * -1.0f;              // (whichever side of the hand faces him)
                                            RE::NiPoint3 ax = pn.Cross(in);
                                            const float sa = ax.Length(), ca = std::clamp(pn.Dot(in), -1.0f, 1.0f);
                                            if (sa > 1e-4f) {
                                                const float ang = std::min(std::atan2(sa, ca), 35.0f * 0.0174533f);
                                                wantR = ax * (ang / sa);
                                            }
                                        }
                                    }
                                }
                            L.rot[sd] += (wantR - L.rot[sd]) * (wantR.SqrLength() >= L.rot[sd].SqrLength() ? kin : kout);
                            if (wantR.SqrLength() == 0.0f && L.rot[sd].SqrLength() < 1e-6f) L.rot[sd] = RE::NiPoint3{};
                            if (L.rot[sd].SqrLength() > 0.0f || L.rotApplied[sd].SqrLength() > 0.0f) live = true;
                        }
                        if (want.SqrLength() == 0.0f && L.cur[sd].SqrLength() < 1e-4f) L.cur[sd] = RE::NiPoint3{};
                        if (L.cur[sd].SqrLength() > 0.0f || L.applied[sd].SqrLength() > 0.0f) live = true;
                        g_liftMost = std::max(g_liftMost, L.cur[sd].Length());
                    }
                    for (int sd = 0; sd < 2; ++sd) for (int f = 0; f < 5; ++f) if (L.fAng[sd][f] > 1e-4f) { live = true; if (!fingerNeed.contains({it->first, sd})) L.fAng[sd][f] = std::max(0.0f, L.fAng[sd][f] - dt * 3.0f); }   // 2.7.8b (2.7.8c: quicker)
                    if (live) ++g_liftFrames;
                    if (!live) it = g_lift.erase(it); else ++it;
                }
            }
            g_dentUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        }
        // 2.7.7b: nothing worth putting back (every shape under 1%, no dent): a rebuilt body is left as the game made it
        bool Flat(const Act& st) {
            for (auto& [n, v] : st.shown) if (std::abs(v) >= 0.01f) return false;
            for (auto& b : st.bufs) if (b.dent.any) return false;
            return true;
        }
        int Flush(void* ctx) {   // the queue written to the card
            int faults = 0;
            std::unordered_map<void*, QE> q;
            { std::lock_guard l(g_qx); q.swap(g_queue); }
            for (auto& [vb, e] : q) {
                if (e.runs.empty()) { faults += SafeUpload(ctx, vb, e.data.data(), e.off, static_cast<std::uint32_t>(e.data.size())); g_bytes += e.data.size(); }
                else
                    for (auto& [st, len] : e.runs) {
                        if (static_cast<std::size_t>(st) + len > e.data.size()) continue;
                        faults += SafeUpload(ctx, vb, e.data.data() + st, e.off + st, len);
                        g_bytes += len;
                    }
                ++g_drawn;
            }
            return faults;
        }
        // 2.7.7b: the drawing pass runs after the world is drawn - a body rebuilt during the frame was drawn once flat before it
        // was put back (the belly bulge flickering off now and then). Right after the game poses him, before anything is drawn,
        // his buffers are checked too and a rebuilt body gets its shapes back at once (only on the thread that draws: the card
        // is written from no other)
        std::atomic<std::thread::id> g_drawTid{};
        std::atomic<long> g_early{0}, g_offThread{0};
        // 2.7.7d: the pose update runs on other threads (the log: never on the drawing one), so instead a task is queued at the
        // end of each drawing pass: it runs in the next frame's task pass - after the rebuilds other mods queued during this
        // frame (RaceMenu rebuilds in that same queue, in order) and before anything is drawn - and puts a rebuilt body's
        // shapes straight back
        void Early() {
            if (!g_hud || g_failed) return;
            if (std::this_thread::get_id() != g_drawTid.load(std::memory_order_relaxed)) { ++g_offThread; return; }
            std::unique_lock lk(g_lx, std::try_to_lock);
            if (!lk.owns_lock()) return;
            bool any = false;
            for (auto& [id, st] : g_act) {
                if (st.ok != 1 || st.bufs.empty() || Flat(st)) continue;
                auto* a = RE::TESForm::LookupByID<RE::Actor>(id);
                if (!a || !a->Is3DLoaded() || Valid(st, a, false)) continue;
                Scan(a, st, Now());
                if (st.ok != 1) continue;
                for (auto& b : st.bufs) { QueueBuilt(b, st.shown); b.written = true; }
                ++g_early; any = true;
            }
            if (any)
                if (void* ctx = Context())
                    if (const int f = Flush(ctx)) Fail(std::format("the graphics driver refused a write ({} faults caught)", f));
        }
        void __stdcall Drain() {
            const double now = Now();
            g_drainAt = now;
            g_drawTid.store(std::this_thread::get_id(), std::memory_order_relaxed);
            if (g_failed) return;
            void* ctx = Context();
            if (!ctx) return;
            const auto t0 = std::chrono::steady_clock::now();
            int faults = 0;
            {   // 2.7.6c: the game rebuilt a body showing shapes this frame (dressing after a scene, an outfit, an overlay): its new
                // buffers found and the shapes put straight back now - left to the next update (up to 80 ms) the belly went flat and
                // came back (100 - 0 - 100). (The drawing pass runs on the game's main thread: the same one the update runs on.)
                std::unique_lock lk(g_lx, std::try_to_lock);
                if (lk.owns_lock())
                    for (auto& [id, st] : g_act) {
                        if (st.ok != 1 || st.bufs.empty() || st.shown.empty() || Flat(st)) continue;   // (2.7.7b: and not flat)
                        auto* a = RE::TESForm::LookupByID<RE::Actor>(id);
                        if (!a || !a->Is3DLoaded() || Valid(st, a)) continue;
                        Scan(a, st, now);
                        if (st.ok != 1) continue;
                        for (auto& b : st.bufs) { QueueBuilt(b, st.shown); b.written = true; }
                        ++g_quickBack;
                    }
                if (lk.owns_lock()) Dents(now);   // 2.7.7
                Detect::Tick(now);   // 2.7.7l
            }
            faults += Flush(ctx);
            g_drawUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            { std::lock_guard l(g_wm); g_wake = true; }
            g_wcv.notify_one();
            if (faults) Fail(std::format("the graphics driver refused a write ({} faults caught in one frame)", faults));
            if (auto* ti = SKSE::GetTaskInterface()) ti->AddTask([] { Early(); });   // 2.7.7d
        }
        // 2.7.8h: the shaft's bulge sections smoothed over his skin, once per body mesh. Measured on the HIMBO body: the Seg, Big,
        // Ridge, Bead and Tentacle sections rise by up to 3x an edge's length from one vertex to the next (a cliff - the hard
        // edges seen with Colossal, the flared shape and the rest); the heads, knots and the lower belly are already soft (under 1).
        // Two passes of a 3-unit average over the vertices round each one (zeros round the shape included, so it spreads onto the
        // skin round it), then raised back towards its old height (at most 1.4x): their steepest rise falls from 2.4-3.0 to 0.8-1.2.
        // The smoothed set is a new copy kept for the session (the old one stays as it was: the draw thread may be reading it).
        const ShapeMorphs* Smoothed(const ShapeMorphs* m, RE::NiSkinPartition* sp) {
            static std::mutex mx;
            static std::unordered_map<const ShapeMorphs*, std::unique_ptr<ShapeMorphs>> done;
            std::lock_guard l(mx);
            if (auto it = done.find(m); it != done.end()) return it->second ? it->second.get() : m;
            auto soften = [](const std::string& nm) {
                return nm.rfind("Anatomica Bulge", 0) == 0 && nm.find("Head") == std::string::npos && nm.find("Flare") == std::string::npos &&
                       nm.find("Hook") == std::string::npos && nm.find("Knot") == std::string::npos && nm.find("Belly") == std::string::npos;
            };
            bool any = false;
            for (auto& [nm, mo] : *m) if (soften(nm)) { any = true; break; }
            if (!any) { done[m] = nullptr; return m; }
            auto* t = sp && sp->numPartitions ? sp->partitions[0].buffData : nullptr;
            if (!t || !t->rawVertexData) return m;   // (tried again next look)
            const auto t0 = std::chrono::steady_clock::now();
            std::uint64_t raw = 0; std::memcpy(&raw, &sp->partitions[0].vertexDesc, 8);
            const std::uint32_t stride = static_cast<std::uint32_t>(raw & 0xF) * 4, n = sp->vertexCount;
            const bool full = FullPos(raw);
            if (stride < 12 || n == 0) { done[m] = nullptr; return m; }
            std::vector<RE::NiPoint3> P(n);
            for (std::uint32_t i = 0; i < n; ++i) P[i] = PosAt(t->rawVertexData + static_cast<std::size_t>(i) * stride, full);
            constexpr float R = 3.0f, R2 = R * R;
            auto cell = [&](const RE::NiPoint3& q, int dx, int dy, int dz) {
                const std::int64_t x = static_cast<std::int64_t>(std::floor(q.x / R)) + dx, y = static_cast<std::int64_t>(std::floor(q.y / R)) + dy,
                                   z = static_cast<std::int64_t>(std::floor(q.z / R)) + dz;
                return ((x & 0x1FFFFF) << 42) | ((y & 0x1FFFFF) << 21) | (z & 0x1FFFFF);
            };
            std::unordered_map<std::int64_t, std::vector<std::uint32_t>> grid;
            for (std::uint32_t i = 0; i < n; ++i) grid[cell(P[i], 0, 0, 0)].push_back(i);
            std::unordered_map<std::uint32_t, std::vector<std::pair<std::uint32_t, float>>> nbr;   // each vertex's neighbours and weights
            auto nbrOf = [&](std::uint32_t i) -> const std::vector<std::pair<std::uint32_t, float>>& {
                auto [it, fresh] = nbr.try_emplace(i);
                if (fresh)
                    for (int dx = -1; dx <= 1; ++dx) for (int dy = -1; dy <= 1; ++dy) for (int dz = -1; dz <= 1; ++dz)
                        if (auto g = grid.find(cell(P[i], dx, dy, dz)); g != grid.end())
                            for (auto u : g->second) {
                                const RE::NiPoint3 d = P[u] - P[i];
                                const float d2 = d.x * d.x + d.y * d.y + d.z * d.z;
                                if (d2 < R2) { const float w = 1.0f - d2 / R2; it->second.emplace_back(u, w * w); }
                            }
                return it->second;
            };
            auto pass = [&](const std::unordered_map<std::uint32_t, RE::NiPoint3>& src) {
                std::unordered_set<std::uint32_t> cand;
                for (auto& [i, d] : src) for (auto& [u, w] : nbrOf(i)) cand.insert(u);
                std::unordered_map<std::uint32_t, RE::NiPoint3> out;
                for (auto i : cand) {
                    RE::NiPoint3 acc{}; float W = 0.0f;
                    for (auto& [u, w] : nbrOf(i)) { W += w; if (auto f = src.find(u); f != src.end()) acc += f->second * w; }
                    if (W > 0.0f) out[i] = acc * (1.0f / W);
                }
                return out;
            };
            auto copy = std::make_unique<ShapeMorphs>(*m);
            int nSoft = 0;
            for (auto& [nm, mo] : *copy) {
                if (!soften(nm) || mo.idx.empty()) continue;
                std::unordered_map<std::uint32_t, RE::NiPoint3> src;
                float pk = 0.0f;
                for (std::size_t q = 0; q < mo.idx.size(); ++q)
                    if (mo.idx[q] < n) { src[mo.idx[q]] = mo.d[q]; pk = std::max(pk, mo.d[q].Length()); }
                if (pk <= 1e-4f) continue;
                auto out = pass(pass(src));
                float npk = 0.0f;
                for (auto& [i, d] : out) npk = std::max(npk, d.Length());
                if (npk <= 1e-4f) continue;
                const float k = std::min(pk / npk, 1.4f);
                std::vector<std::pair<std::uint32_t, RE::NiPoint3>> v(out.begin(), out.end());
                std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first < b.first; });
                mo.idx.clear(); mo.d.clear();
                for (auto& [i, d] : v) {
                    const RE::NiPoint3 dd = d * k;
                    if (dd.Length() > 1e-3f) { mo.idx.push_back(static_cast<std::uint16_t>(i)); mo.d.push_back(dd); }
                }
                ++nSoft;
            }
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            logger::info("Anatomica live shapes: {} of the bulge's shaft sections smoothed over his skin ({:.0f} ms, once for this body)", nSoft, ms);
            auto* res = copy.get();
            done[m] = std::move(copy);
            return res;
        }
        // his body's shapes with Anatomica's morphs in their BODYTRI, every copy drawn over them (RaceMenu's overlays, PPA's
        // fluid, the sheen - the same vertices), and each distinct vertex buffer they draw from (each skin partition has its own)
        void Scan(RE::Actor* actor, Act& st, double now) {
            st.scanAt = now;
            ++g_rescans;
            auto* root = actor ? actor->Get3D(false) : nullptr;
            st.root = root;
            std::vector<Buf> keep;
            if (!root) { for (auto& ob : st.bufs) if (ob.tri) g_grave.push_back(std::move(ob)); st.bufs.clear(); st.ok = 0; return; }
            std::vector<std::pair<std::uint32_t, const ShapeMorphs*>> bodies;
            std::map<std::string, std::string> found;   // 2.7.6e: each of his shapes with a BODYTRI - what became of it (the log)
            std::vector<std::pair<std::string, const ShapeMorphs*>> pieces;   // 2.7.6f: each piece with Anatomica's shapes in it
            std::unordered_set<std::string> written;                          // ... and those with a buffer found
            std::unordered_set<RE::BSGraphics::TriShape*> kept;               // 2.7.6h: the buffers really written (a piece sharing one counts as written)
            // 2.7.6g: the .tri files named on his body - a piece of the same mesh without the BODYTRI link on its own way up
            // (3BA_Anus / 3BA_AnusRim) is looked up by name in them too
            std::vector<std::string> tris;
            RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geo) {
                if (const auto tr = BodyTri(geo); !tr.empty() && std::find(tris.begin(), tris.end(), tr) == tris.end()) tris.push_back(tr);
                return RE::BSVisit::BSVisitControl::kContinue;
            });
            RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geo) {
                auto* si = geo->GetGeometryRuntimeData().skinInstance.get();
                auto* sp = si ? si->skinPartition.get() : nullptr;
                if (!sp) return RE::BSVisit::BSVisitControl::kContinue;
                const std::string gn = geo->name.c_str() ? geo->name.c_str() : "";
                auto tri = BodyTri(geo);
                if (tri.empty())
                    for (auto& tr : tris)
                        if (auto& tt = Tri(tr); tt.contains(gn) && !tt.at(gn).empty()) { tri = tr; found[gn] = "(its .tri found through the body) "; break; }
                if (tri.empty()) return RE::BSVisit::BSVisitControl::kContinue;
                const auto& t = Tri(tri);
                if (auto f = t.find(gn); f != t.end() && !f->second.empty()) { bodies.emplace_back(sp->vertexCount, &f->second); pieces.emplace_back(gn, &f->second); }
                else if (t.size()) found[gn] = "none of Anatomica's shapes under this name in its .tri";
                return RE::BSVisit::BSVisitControl::kContinue;
            });
            std::unordered_set<RE::BSGraphics::TriShape*> seen;
            int skipped = 0;
            RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geo) {
                auto* si = geo->GetGeometryRuntimeData().skinInstance.get();
                auto* sp = si ? si->skinPartition.get() : nullptr;
                if (!sp || sp->numPartitions == 0) return RE::BSVisit::BSVisitControl::kContinue;
                const ShapeMorphs* m = nullptr;
                for (auto& [n, sm] : bodies) if (n == sp->vertexCount) { m = sm; break; }
                if (!m) return RE::BSVisit::BSVisitControl::kContinue;
                const ShapeMorphs* mOrig = m;   // 2.7.8i
                m = Smoothed(m, sp);   // 2.7.8h
                const std::string gn = geo->name.c_str() ? geo->name.c_str() : "";
                int got = 0, noRaw = 0, noVb = 0, shared = 0, bad = 0;
                for (std::uint32_t pi = 0; pi < sp->numPartitions; ++pi) {
                    auto* t = sp->partitions[pi].buffData;
                    if (!t || !t->rawVertexData) { ++noRaw; continue; }
                    if (!t->vertexBuffer) { ++noVb; continue; }
                    if (!seen.insert(t).second) { ++shared; if (kept.contains(t)) ++got; continue; }   // (2.7.6h: written through the shape above - RaceMenu's overlay copy came first and the body read as not written)
                    std::uint64_t raw = 0; std::memcpy(&raw, &sp->partitions[pi].vertexDesc, 8);
                    const std::uint32_t stride = static_cast<std::uint32_t>(raw & 0xF) * 4, n = sp->vertexCount;
                    BufDesc d{};
                    if (stride < 12 || !GetDesc(t->vertexBuffer, d) || d.usage != 0 || d.byteWidth < stride * n) { ++skipped; ++bad; continue; }
                    ++got;
                    Buf b;
                    for (auto& old : st.bufs)   // the same buffer as before: its base and what was written are kept
                        if (old.tri == t && old.vb == t->vertexBuffer) { b = std::move(old); b.geo = RE::NiPointer<RE::BSGeometry>(geo); break; }   // (2.7.6b: and the shape that holds it now)
                    if (!b.tri) {
                        b.geo = RE::NiPointer<RE::BSGeometry>(geo); b.tri = t; b.vb = t->vertexBuffer;
                        AddRef(b.vb);
                        b.hold = std::shared_ptr<void>(b.vb, [](void* p) { Release(p); });
                        b.base.assign(t->rawVertexData, t->rawVertexData + static_cast<std::size_t>(stride) * n);
                        b.stride = stride; b.n = n; b.full = FullPos(raw);
                        // 2.7.6: where its lighting is (normal: x y z + the bitangent's y; tangent: x y z + its z)
                        const std::uint64_t fl = raw >> 44;
                        b.nOff = static_cast<std::uint32_t>((raw >> 14) & 0x3C); b.tOff = static_cast<std::uint32_t>((raw >> 18) & 0x3C);
                        b.hasN = (fl & 0x8) && b.nOff >= (b.full ? 16u : 8u) && b.nOff + 4 <= stride;
                        b.hasT = b.hasN && (fl & 0x10) && b.tOff >= (b.full ? 16u : 8u) && b.tOff + 4 <= stride;
                    }
                    if (b.m != m || !b.bakedRead) {   // 2.7.7f: what RaceMenu built into it - written on top of, not added again
                        b.baked.clear(); b.bakedRead = true;
                        if (g_morph && actor)
                            for (auto& [nm, mo] : *m) {
                                const float bv = g_morph->GetBodyMorphs(actor, nm.c_str());
                                if (std::abs(bv) > 1e-5f && std::isfinite(bv)) b.baked.emplace_back(nm, bv);
                            }
                    }
                    b.m = m; b.mo = mOrig;
                    {   // 2.7.7k: a rebuilt body (new buffers, same mesh) takes what was worked out for the last one - worked out again
                        // each time (the vertices written, the triangles round them, the pressable skin) it cost up to 16 ms a look, and
                        // something rebuilds his body 20-30 times a minute
                        struct TopoCache { Topo t; Buf::Dent dent; bool dentTried = false; };
                        static std::unordered_map<std::string, TopoCache> cache;
                        const std::string key = std::format("{}|{}|{}|{}|{}|{}", static_cast<const void*>(m), b.n, b.stride, pi, sp->numPartitions, g_perf.handPress ? 1 : 0);
                        const bool fresh = !b.dentTried && b.topoFor != m;
                        auto hit = fresh && !b.hasN ? cache.find(key) : cache.end();
                        if (hit != cache.end()) {
                            b.t = hit->second.t;
                            b.dent = hit->second.dent;
                            b.dent.p.resize(b.dent.idx.size());
                            for (std::size_t q = 0; q < b.dent.idx.size(); ++q)
                                b.dent.p[q] = b.dent.idx[q] < b.n ? PosAt(b.base.data() + static_cast<std::size_t>(b.dent.idx[q]) * b.stride, b.full) : RE::NiPoint3{};
                            b.dent.d.assign(b.dent.idx.size(), RE::NiPoint3{});
                            b.dent.any = false;
                            b.dentTried = hit->second.dentTried;
                            b.topoFor = m;
                        } else {
                            if (g_perf.handPress && !b.dentTried) { MakeDent(b, si, sp, pi, raw); b.topoFor = nullptr; }   // 2.7.7
                            if (b.topoFor != m) MakeTopo(b, sp);
                            if (fresh && !b.hasN) {
                                if (cache.size() > 64) cache.clear();
                                auto& e = cache[key];
                                e.t = b.t; e.dent = b.dent; e.dent.d.clear(); e.dent.any = false; e.dentTried = b.dentTried;
                            }
                        }
                    }
                    kept.insert(t);
                    keep.push_back(std::move(b));
                }
                if (got == static_cast<int>(sp->numPartitions)) written.insert(gn);   // (2.7.6h: every part of it)
                auto& fd = found[gn];
                if (!fd.empty()) fd += "; ";
                fd += std::format("{} of {} parts written", got, sp->numPartitions);
                if (noRaw) fd += std::format(", {} with no vertex copy", noRaw);
                if (noVb) fd += std::format(", {} with no buffer", noVb);
                if (shared) fd += std::format(", {} shared with a shape above", shared);
                if (bad) fd += std::format(", {} not writable", bad);
                return RE::BSVisit::BSVisitControl::kContinue;
            });
            // 2.7.6e: the shapes these buffers hold - only those are taken off RaceMenu (the puffy ring styles live on the
            // 3BA_Anus / 3BA_AnusRim pieces: when they were not found the styles were taken off RaceMenu and drawn nowhere)
            // 2.7.6f: and only when every piece holding it was found - Gape, Pout, Puffy and Wink are on the body AND the
            // 3BA_Anus / 3BA_AnusRim pieces: written on the body alone, the rim stayed put while the skin round it moved
            st.covered.clear();
            for (auto& b : keep) if (b.m) for (auto& [nm2, mo] : *b.m) st.covered.insert(nm2);
            for (auto& [gn, sm] : pieces)
                if (!written.contains(gn))
                    for (auto& [nm2, mo] : *sm) st.covered.erase(nm2);
            for (auto& nm2 : st.covered) st.coveredAt[nm2] = now;   // 2.7.7m
            {
                std::string dsc;
                for (auto& [gn, why] : found) dsc += std::format("{}{}: {}", dsc.empty() ? "" : " | ", gn, why);
                if (dsc != st.desc) {
                    st.desc = dsc;
                    const char* nm = actor->GetDisplayFullName();
                    if (!dsc.empty()) logger::info("Anatomica live shapes: {} ({:08X}) - {}", nm ? nm : "?", actor->GetFormID(), dsc);
                }
            }
            const int was = st.ok;
            for (auto& ob : st.bufs) if (ob.tri) g_grave.push_back(std::move(ob));   // 2.7.6k (dropped in the main update)
            st.bufs = std::move(keep);
            st.ok = st.bufs.empty() ? 0 : 1;
            if (was != st.ok) {
                const char* nm = actor->GetDisplayFullName();
                if (st.ok == 1) logger::info("Anatomica live shapes: {} ({:08X}) - {} body buffers found{}", nm ? nm : "?", actor->GetFormID(), st.bufs.size(),
                                             skipped ? std::format(", {} left alone (not writable)", skipped) : std::string());
                else logger::info("Anatomica live shapes: {} ({:08X}) - no body with Anatomica's shapes in it ({}){}: RaceMenu keeps his shapes", nm ? nm : "?", actor->GetFormID(),
                                  bodies.empty() ? "none in its BODYTRI .tri" : "its buffers can't be written", skipped ? std::format(", {} buffers not writable", skipped) : std::string());
            }
        }
        // 2.7.7b: his body's .tri files read ahead on a thread of their own as soon as he is looked after - read when his first
        // shape was set, at the start of a scene, they held the game up ~30 ms
        std::unordered_set<RE::FormID> g_warmed;
        std::unordered_set<RE::FormID> g_prescanned;
        long g_prescans = 0;
        void Warm(RE::Actor* a) {
            if (!a || !g_perf.live || g_failed) return;
            if (g_warmed.contains(a->GetFormID())) {   // 2.7.7d: and his body found ahead too, once its files are read (that took ~30 ms too)
                if (g_prescanned.contains(a->GetFormID()) || !On()) return;
                std::unique_lock tl(g_tm, std::try_to_lock);
                if (!tl.owns_lock()) return;   // (still being read)
                tl.unlock();
                g_prescanned.insert(a->GetFormID());
                std::lock_guard lk(g_lx);
                auto& st = g_act[a->GetFormID()];
                if (st.ok == -1 && a->Get3D(false)) { Scan(a, st, Now()); ++g_prescans; }
                return;
            }
            auto* root = a->Get3D(false);
            if (!root) return;
            g_warmed.insert(a->GetFormID());
            std::vector<std::string> tris;
            RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* geo) {
                if (const auto tr = BodyTri(geo); !tr.empty() && std::find(tris.begin(), tris.end(), tr) == tris.end()) tris.push_back(tr);
                return RE::BSVisit::BSVisitControl::kContinue;
            });
            for (auto& tr : tris) {
                { std::lock_guard tl(g_tm); if (g_tri.contains(Lower(tr))) continue; }
                std::thread([tr] { Tri(tr); }).detach();
            }
        }
        // still the buffers the game draws? (RaceMenu's rebuild makes new ones)
        long g_whyRoot = 0, g_whyPart = 0, g_whyVb = 0, g_whyAge = 0;   // 2.7.5d: why the body was looked for again (the minute's log)
        // 2.7.7e: what keeps replacing his body's pieces (~20 times a minute, mostly not Anatomica) - every equip / unequip on a man
        // showing shapes is noted, and each replaced piece logged against the last one (OStim puts things on and off mid-scene:
        // a light, OCum's node, TNG's cover - each can make RaceMenu apply its overlays again)
        // 2.7.7l: "Find what rebuilds his body" - for a minute everything that happens to the player is noted (things put on and
        // off, his animation events, every mod event sent, spells and hits on him, every RaceMenu shape value that changes and
        // under which key - the key names the mod - and every piece of his 3D replaced, added or taken away). Each time his body
        // or its overlays are replaced, what happened in the second before is counted; at the end the log ranks what came before
        // the replacements most often, against how often it happens anyway
        namespace Detect {
            std::mutex x;
            bool on = false;
            double startAt = 0.0, until = 0.0;
            RE::FormID who = 0;
            struct Ev { double at; std::string key; };
            std::deque<Ev> recent;
            struct Stat { long total = 0, before = 0; };
            std::map<std::string, Stat> stats;
            std::vector<double> pending;   // (replacements waiting for what came just after them too)
            long repl = 0;
            std::vector<std::string> detail;
            std::map<std::string, float> morphs; double morphAt = 0.0; bool morphFirst = true;
            std::map<std::string, std::pair<const void*, const void*>> geos; bool geoFirst = true; const void* root = nullptr;
            std::string state = "";
            void AddL(const std::string& key, double now) {   // (x held)
                recent.push_back({ now, key });
                ++stats[key].total;
                while (!recent.empty() && now - recent.front().at > 4.0) recent.pop_front();
            }
            void Add(const std::string& kind, const std::string& what) {
                std::lock_guard l(x);
                if (on) AddL(kind + ": " + what, Now());
            }
            struct AG : RE::BSTEventSink<RE::BSAnimationGraphEvent> {
                RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent* e, RE::BSTEventSource<RE::BSAnimationGraphEvent>*) override {
                    if (e && e->tag.c_str()) Add("his animation event", e->tag.c_str());
                    return RE::BSEventNotifyControl::kContinue;
                }
            } g_ag;
            struct ME : RE::BSTEventSink<SKSE::ModCallbackEvent> {
                RE::BSEventNotifyControl ProcessEvent(const SKSE::ModCallbackEvent* e, RE::BSTEventSource<SKSE::ModCallbackEvent>*) override {
                    if (e && e->eventName.c_str()) Add("mod event", e->eventName.c_str());
                    return RE::BSEventNotifyControl::kContinue;
                }
            } g_me;
            struct MA : RE::BSTEventSink<RE::TESMagicEffectApplyEvent> {
                RE::BSEventNotifyControl ProcessEvent(const RE::TESMagicEffectApplyEvent* e, RE::BSTEventSource<RE::TESMagicEffectApplyEvent>*) override {
                    if (!e || !e->target || e->target->GetFormID() != who) return RE::BSEventNotifyControl::kContinue;
                    auto* f = RE::TESForm::LookupByID(e->magicEffect);
                    const char* nm = f ? f->GetName() : nullptr;
                    Add("spell effect on him", (nm && *nm) ? std::string(nm) : std::format("{:08X}", e->magicEffect));
                    return RE::BSEventNotifyControl::kContinue;
                }
            } g_ma;
            struct HT : RE::BSTEventSink<RE::TESHitEvent> {
                RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* e, RE::BSTEventSource<RE::TESHitEvent>*) override {
                    if (e && e->target && e->target->GetFormID() == who) Add("hit on him", "");
                    return RE::BSEventNotifyControl::kContinue;
                }
            } g_ht;
            struct MV : SKEE::IBodyMorphInterface::MorphValueVisitor {
                std::map<std::string, float>* out = nullptr;
                void Visit(RE::TESObjectREFR*, const char* nm, const char* key, float v) override {
                    if (out && nm && key) (*out)[std::string(key) + "\x1f" + nm] = v;
                }
            };
            // 2.7.7q: who asks RaceMenu to rebuild him - RaceMenu's UpdateModelWeight hooked (its interface's own slot, so every
            // SKSE plugin's call through RaceMenu's interface passes here), and the asking module named from where the call came
            // from: a mod's DLL by name; "skee64.dll" is RaceMenu itself or a Papyrus script through NiOverride
            std::string ModuleOf(const void* a) {
                std::uintptr_t p = reinterpret_cast<std::uintptr_t>(a) & ~static_cast<std::uintptr_t>(0xFFFF);
                for (int i = 0; i < 2048 && p; ++i, p -= 0x10000) {
                    const auto* b = reinterpret_cast<const std::uint8_t*>(p);
                    if (b[0] != 'M' || b[1] != 'Z') continue;
                    const std::int32_t lf = *reinterpret_cast<const std::int32_t*>(b + 0x3C);
                    if (lf <= 0 || lf > 0x1000 || b[lf] != 'P' || b[lf + 1] != 'E' || b[lf + 2] || b[lf + 3]) continue;
                    const std::uint8_t* opt = b + lf + 24;
                    if (*reinterpret_cast<const std::uint16_t*>(opt) != 0x20B) return "?";
                    const std::uint32_t expRva = *reinterpret_cast<const std::uint32_t*>(opt + 112);
                    if (expRva) {
                        const std::uint32_t nameRva = *reinterpret_cast<const std::uint32_t*>(b + expRva + 12);
                        if (nameRva) return std::string(reinterpret_cast<const char*>(b + nameRva));
                    }
                    return std::format("a module at {:X}", p);
                }
                return "?";
            }
            using UmwFn = void (*)(SKEE::IBodyMorphInterface*, RE::TESObjectREFR*, bool);
            UmwFn g_umwOrig = nullptr;
            void UmwHook(SKEE::IBodyMorphInterface* self, RE::TESObjectREFR* refr, bool immediate) {
                if (refr && refr->IsPlayerRef()) Add("RaceMenu asked to rebuild him by", ModuleOf(_ReturnAddress()));
                if (g_umwOrig) g_umwOrig(self, refr, immediate);
            }
            int VtIndexOf(const void* thunk) {   // (MSVC's call stub for a virtual function: [jmp rel32 ->] mov rax,[rcx]; jmp [rax+N])
                const auto* c = static_cast<const std::uint8_t*>(thunk);
                for (int hop = 0; hop < 3 && c[0] == 0xE9; ++hop) c = c + 5 + *reinterpret_cast<const std::int32_t*>(c + 1);
                if (c[0] == 0x48 && c[1] == 0x8B && c[2] == 0x01) {
                    if (c[3] == 0xFF && c[4] == 0x60) return c[5] / 8;
                    if (c[3] == 0xFF && c[4] == 0xA0) return *reinterpret_cast<const std::int32_t*>(c + 5) / 8;
                }
                return -1;
            }
            void HookUmw() {
                static bool tried = false;
                if (tried || !g_morph) return;
                tried = true;
                auto pmf = &SKEE::IBodyMorphInterface::UpdateModelWeight;
                void* raw = nullptr;
                std::memcpy(&raw, &pmf, sizeof(raw));
                const int idx = raw ? VtIndexOf(raw) : -1;
                if (idx < 4 || idx > 60) { logger::info("Anatomica detect everything: RaceMenu's rebuild call could not be watched (slot {})", idx); return; }
                void** vt = *reinterpret_cast<void***>(g_morph);
                g_umwOrig = reinterpret_cast<UmwFn>(vt[idx]);
                void* mine = reinterpret_cast<void*>(&UmwHook);
                REL::safe_write(reinterpret_cast<std::uintptr_t>(&vt[idx]), &mine, sizeof(mine));
                logger::info("Anatomica detect everything: watching RaceMenu's rebuild call (slot {}, {})", idx, ModuleOf(g_umwOrig));
            }
            // 2.7.7r: no plugin asked through RaceMenu's interface (the hook above saw none of 21 rebuilds) - so a Papyrus script:
            // NiOverride.UpdateModelWeight is bound to Anatomica's own while recording, which names the script and function that
            // called it (from its running stack) and then does what RaceMenu's did
            std::string PapCaller(RE::VMStackID a_id) {
                auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
                if (!vm) return "?";
                RE::BSSpinLockGuard g(vm->runningStacksLock);
                auto it = vm->allRunningStacks.find(a_id);
                if (it == vm->allRunningStacks.end() || !it->second) return "?";
                std::string out;
                int n = 0;
                for (auto* f = it->second->top; f && n < 3; f = f->previousFrame) {
                    auto* fn = f->owningFunction.get();
                    if (!fn || fn->GetIsNative()) continue;
                    out += std::format("{}{}.{}", n ? " <- " : "", fn->GetObjectTypeName().c_str(), fn->GetName().c_str());
                    ++n;
                }
                return out.empty() ? "?" : out;
            }
            // 2.7.7s: and a rebuild that would change nothing is skipped - Curse of Life asks for five every ~12 s (pregnancy belly,
            // its ovi shapes, cum inflation, weight gain, breast size) whether anything changed or not: 46 rebuilds a minute of the
            // whole body, the belly's twitch. Skipped when none of his shape values (Anatomica's own left out - they are live) and
            // not his weight changed since the last one done
            std::mutex g_umwMx;
            std::unordered_map<RE::FormID, std::pair<std::uint64_t, double>> g_umwLast;
            long g_umwSkipped = 0, g_umwDone = 0;
            void PapUmw(RE::BSScript::IVirtualMachine*, RE::VMStackID a_id, RE::StaticFunctionTag*, RE::TESObjectREFR* a_ref) {
                if (!a_ref || !g_morph) return;
                std::uint64_t h = 1469598103934665603ull;
                {
                    std::map<std::string, float> m;
                    MV mv; mv.out = &m;
                    g_morph->VisitMorphValues(a_ref, mv);
                    for (auto& [k, v] : m) {
                        if (k.rfind("Anatomica", 0) == 0) continue;
                        for (char ch : k) h = (h ^ static_cast<std::uint8_t>(ch)) * 1099511628211ull;
                        h = (h ^ static_cast<std::uint32_t>(std::lround(v * 1000.0f))) * 1099511628211ull;
                    }
                    if (auto* act = a_ref->As<RE::Actor>())
                        if (auto* npc = act->GetActorBase()) h = (h ^ static_cast<std::uint32_t>(std::lround(npc->weight * 100.0f))) * 1099511628211ull;
                    if (auto* r3 = a_ref->Get3D(false)) h = (h ^ reinterpret_cast<std::uintptr_t>(r3)) * 1099511628211ull;
                }
                bool same = false;
                {
                    std::lock_guard l(g_umwMx);
                    auto& L = g_umwLast[a_ref->GetFormID()];
                    const double t = Now();
                    same = L.second > 0.0 && L.first == h && t - L.second < 120.0;
                    if (!same) L = { h, t };
                    if (same) ++g_umwSkipped; else ++g_umwDone;
                }
                if (a_ref->IsPlayerRef()) Add(same ? "a Papyrus script's rebuild skipped (nothing changed)" : "a Papyrus script asked RaceMenu to rebuild him", PapCaller(a_id));
                if (same) return;
                if (g_umwOrig) g_umwOrig(g_morph, a_ref, false); else g_morph->UpdateModelWeight(a_ref, false);
            }
            void WatchPapyrus() {
                static bool done = false;
                if (done || !g_morph) return;
                done = true;
                if (auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton()) {
                    vm->RegisterFunction("UpdateModelWeight", "NiOverride", PapUmw);
                    logger::info("Anatomica: Papyrus scripts' NiOverride.UpdateModelWeight goes through Anatomica now (rebuilds that change nothing are skipped)");
                }
            }
            void Start() {
                auto* pc = RE::PlayerCharacter::GetSingleton();
                if (!pc || !pc->Is3DLoaded()) { state = "the player isn't loaded"; return; }
                HookUmw();   // 2.7.7q
                WatchPapyrus();   // 2.7.7r
                static bool sinks = false;
                if (!sinks) {
                    sinks = true;
                    if (auto* src = SKSE::GetModCallbackEventSource()) src->AddEventSink(&g_me);
                    if (auto* h = RE::ScriptEventSourceHolder::GetSingleton()) { h->AddEventSink<RE::TESMagicEffectApplyEvent>(&g_ma); h->AddEventSink<RE::TESHitEvent>(&g_ht); }
                }
                {
                    std::lock_guard l(x);
                    on = true; who = pc->GetFormID(); startAt = Now(); until = startAt + 60.0;
                    recent.clear(); stats.clear(); pending.clear(); repl = 0; detail.clear();
                    morphs.clear(); morphFirst = true; morphAt = 0.0; geos.clear(); geoFirst = true; root = nullptr;
                    state = "recording - 60 s";
                }
                pc->AddAnimationGraphEventSink(&g_ag);
                logger::info("Anatomica detect everything: recording the player for 60 s");
            }
            void Report() {   // (x held)
                const double dur = std::max(1.0, Now() - startAt);
                logger::info("Anatomica detect everything: report - {:.0f} s, his body or its overlays replaced {} times ({:.1f} a minute)", dur, repl, repl * 60.0 / dur);
                std::vector<std::pair<std::string, Stat>> v(stats.begin(), stats.end());
                std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second.before != b.second.before ? a.second.before > b.second.before : a.second.total > b.second.total; });
                int n = 0;
                for (auto& [k, st] : v) {
                    if (st.before == 0 || ++n > 40) break;
                    logger::info("Anatomica detect everything:   {:>3} of the {} replacements came within 1 s after - {} (happened {} times in all, {:.1f} a minute)",
                                 st.before, repl, k, st.total, st.total * 60.0 / dur);
                }
                for (auto& d : detail) logger::info("Anatomica detect everything:   {}", d);
                logger::info("Anatomica detect everything: end of report");
                state = std::format("done - replaced {} times; the report is in AnatomicaMenu.log", repl);
            }
            void Tick(double now) {   // (the drawing pass)
                {   // 2.7.7s: Papyrus rebuild requests watched from the start (not only while recording) - so the ones that change
                    // nothing are always skipped
                    static double firstAt = 0.0;
                    static bool bound = false;
                    if (!bound) {
                        if (firstAt <= 0.0) firstAt = now;
                        else if (now - firstAt > 10.0 && g_morph) { bound = true; HookUmw(); WatchPapyrus(); }
                    }
                }
                std::unique_lock l(x);
                if (!on) return;
                auto* a = RE::TESForm::LookupByID<RE::Actor>(who);
                auto* r = a ? a->Get3D(false) : nullptr;
                if (r != root) { if (root) AddL("his whole 3D rebuilt", now); root = r; geoFirst = true; }
                if (r) {   // every piece of him: replaced, added, taken away
                    std::map<std::string, std::pair<const void*, const void*>> g;
                    std::map<std::string, int> seen;
                    RE::BSVisit::TraverseScenegraphGeometries(r, [&](RE::BSGeometry* geo) {
                        const char* nm = geo->name.c_str();
                        std::string k = (nm && *nm) ? nm : "(no name)";
                        if (k.starts_with("Strand") || k.starts_with("GlintShape")) return RE::BSVisit::BSVisitControl::kContinue;   // 2.7.7n: (OStrands' pooled pieces - hung on and off, not rebuilt)
                        if (int c = seen[k]++; c) k += std::format(" #{}", c + 1);
                        auto* si = geo->GetGeometryRuntimeData().skinInstance.get();
                        auto* sp = si ? si->skinPartition.get() : nullptr;
                        const void* buf = (sp && sp->numPartitions) ? static_cast<const void*>(sp->partitions[0].buffData) : nullptr;
                        g[k] = { static_cast<const void*>(geo), buf ? buf : static_cast<const void*>(sp) };
                        return RE::BSVisit::BSVisitControl::kContinue;
                    });
                    if (!geoFirst) {
                        bool body = false;
                        for (auto& [k, p] : g) {
                            auto it = geos.find(k);
                            if (it == geos.end()) { AddL("piece added: " + k, now); if (k.find("Body") != std::string::npos) body = true; }
                            else if (it->second != p) {
                                AddL("piece rebuilt: " + k, now);
                                if (k.find("Body") != std::string::npos) body = true;
                            }
                        }
                        for (auto& [k, p] : geos) if (!g.contains(k)) AddL("piece taken away: " + k, now);
                        if (body) { ++repl; pending.push_back(now); }
                    }
                    geos.swap(g); geoFirst = false;
                }
                if (a && g_morph && now - morphAt > 0.25) {   // RaceMenu's shape values, by key (the key is the mod's own name)
                    morphAt = now;
                    std::map<std::string, float> m;
                    MV mv; mv.out = &m;
                    g_morph->VisitMorphValues(a, mv);
                    if (!morphFirst) {
                        std::map<std::string, int> ch;
                        for (auto& [k, val] : m) { auto it = morphs.find(k); if (it == morphs.end() || std::abs(it->second - val) > 1e-4f) ++ch[k.substr(0, k.find('\x1f'))]; }
                        for (auto& [k, val] : morphs) if (!m.contains(k)) ++ch[k.substr(0, k.find('\x1f'))];
                        for (auto& [key, c] : ch) AddL("RaceMenu shape values changed under key " + key, now);
                    }
                    morphs.swap(m); morphFirst = false;
                }
                // a replacement is scored once the half second after it is in too (pieces rebuilt in the same moment)
                while (!pending.empty() && now - pending.front() > 0.5) {
                    const double t = pending.front(); pending.erase(pending.begin());
                    std::set<std::string> ks;
                    for (auto& e : recent) if (e.at >= t - 1.0 && e.at <= t + 0.5) ks.insert(e.key);
                    for (auto& k : ks) ++stats[k].before;
                    if (detail.size() < 12) {
                        std::string d = std::format("replacement {} at {:.1f} s - around it:", detail.size() + 1, t - startAt);
                        int c = 0;
                        for (auto& k : ks) { if (++c > 14) { d += " ..."; break; } d += " [" + k + "]"; }
                        detail.push_back(std::move(d));
                    }
                }
                if (now >= until) {
                    on = false;
                    Report();
                    l.unlock();
                    if (a) a->RemoveAnimationGraphEventSink(&g_ag);
                } else state = std::format("recording - {:.0f} s left, replaced {} times so far", until - now, repl);
            }
        }
        struct EqNote { double at = -100.0; std::string what; bool on = false; };
        std::mutex g_eqx;
        std::unordered_map<RE::FormID, EqNote> g_lastEq;
        long g_eqEvents = 0, g_replAfterEq = 0, g_replNoEq = 0; int g_replLogged = 0;
        struct EqWatch : RE::BSTEventSink<RE::TESEquipEvent> {
            RE::BSEventNotifyControl ProcessEvent(const RE::TESEquipEvent* e, RE::BSTEventSource<RE::TESEquipEvent>*) override {
                if (!e || !e->actor) return RE::BSEventNotifyControl::kContinue;
                auto* f = RE::TESForm::LookupByID(e->baseObject);
                const char* nm = f ? f->GetName() : nullptr;
                std::string what = (nm && *nm) ? nm : (f ? std::format("{:08X}", f->GetFormID()) : std::string("?"));
                std::lock_guard l(g_eqx);
                auto& n = g_lastEq[e->actor->GetFormID()];
                n.at = Now(); n.what = what; n.on = e->equipped;
                ++g_eqEvents;
                if (e->actor->GetFormID() == Detect::who) Detect::Add(e->equipped ? "put on him" : "taken off him", what);   // 2.7.7l
                return RE::BSEventNotifyControl::kContinue;
            }
        };
        void EqWatchOn() {
            static bool on = false;
            if (on) return;
            if (auto* h = RE::ScriptEventSourceHolder::GetSingleton()) { static EqWatch w; h->AddEventSink<RE::TESEquipEvent>(&w); on = true; }
        }
        void NoteReplaced(RE::Actor* a, const char* piece) {
            EqNote n;
            { std::lock_guard l(g_eqx); if (auto it = g_lastEq.find(a->GetFormID()); it != g_lastEq.end()) n = it->second; }
            const double ago = Now() - n.at;
            if (ago < 1.0) ++g_replAfterEq; else ++g_replNoEq;
            if (g_replLogged < 8) {
                ++g_replLogged;
                logger::info("Anatomica live shapes: {} replaced on {:08X} - last thing put on or off him: {}",
                             piece, a->GetFormID(), ago < 30.0 ? std::format("{} {} {:.2f} s before", n.what, n.on ? "put on" : "taken off", ago) : std::string("nothing in the last 30 s"));
            }
        }
        std::map<std::string, int> g_whyNames;   // 2.7.7b: which piece was replaced (the minute's log: what keeps replacing them)
        bool Valid(const Act& st, RE::Actor* actor, bool count) {
            if (!actor || actor->Get3D(false) != st.root) { if (count) ++g_whyRoot; return false; }
            for (auto& b : st.bufs) {
                auto* si = b.geo ? b.geo->GetGeometryRuntimeData().skinInstance.get() : nullptr;
                auto* sp = si ? si->skinPartition.get() : nullptr;
                bool found = false, vbOk = false;
                for (std::uint32_t i = 0; sp && i < sp->numPartitions; ++i)
                    if (sp->partitions[i].buffData == b.tri) { found = true; vbOk = b.tri->vertexBuffer == b.vb; break; }
                if (!found) {
                    if (count) {
                        const char* pn = b.geo && b.geo->name.c_str() ? b.geo->name.c_str() : "?";
                        ++g_whyPart; ++g_whyNames[pn];
                        NoteReplaced(actor, pn);   // 2.7.7e
                    }
                    return false;
                }
                if (!vbOk) { if (count) ++g_whyVb; return false; }
            }
            return true;
        }
        // RaceMenu's SetMorph for one of Anatomica's shapes: kept here instead (true), or RaceMenu's to do (false: this body
        // can't be written - another body without the shapes, or the option off)
        bool Set(RE::Actor* a, const char* name, const char* key, float v) {
            if (!On() || !a || !Takes(name, key)) return false;
            std::lock_guard lk(g_lx);
            auto& st = g_act[a->GetFormID()];
            const double now = Now();
            if (st.ok == -1 || (st.ok == 0 && now - st.scanAt > 5.0)) Scan(a, st, now);
            if (st.ok != 1 || !st.covered.contains(name)) {   // (2.7.6e: a shape none of his found buffers hold: RaceMenu's)
                // 2.7.7m: unless he held it a moment ago - right after RaceMenu rebuilds him, his 3BA_Anus pieces come a little after his
                // body, and in between the ring and gape shapes were handed to RaceMenu, which asked another rebuild, and so on: his
                // body was rebuilt in bursts of four every ~12 s (the belly's twitch). Kept here: RaceMenu holds its value anyway
                // (below), and it is written again as soon as his pieces are found
                auto ca = st.coveredAt.find(name);
                if (ca == st.coveredAt.end() || now - ca->second > 3.0) {
                    ++g_fallback;
                    if (a->IsPlayerRef()) Detect::Add("a shape left to RaceMenu", std::string(name) + " (" + key + ")");
                    return false;
                }
            }
            // 2.7.7f: kept in RaceMenu too (its value only - no rebuild asked): whoever rebuilds his body next builds the shapes into
            // the new buffer (taken off again when it is written). Before, they were taken off RaceMenu, and every rebuild by
            // something else showed one frame of him without them
            {
                const std::string ck = std::string(name) + "|" + key;
                auto mi = st.mirror.find(ck);
                const float was = mi == st.mirror.end() ? std::numeric_limits<float>::quiet_NaN() : mi->second;
                if (!(std::abs(v - was) <= 0.003f) || (v == 0.0f && was != 0.0f)) { g_morph->SetMorph(a, name, key, v); st.mirror[ck] = v; }   // (2.7.7l: 0.01 - closer, so a rebuild shows less of a jump)
            }
            float& cur = st.vals[name][key];
            if (std::abs(cur - v) > 1e-5f) { cur = v; st.dirty = true; }
            return true;
        }
        bool Get(RE::Actor* a, const char* name, const char* key, float& out) {
            if (!On() || !a || !Takes(name, key)) return false;
            std::lock_guard lk(g_lx);
            auto it = g_act.find(a->GetFormID());
            if (it == g_act.end() || it->second.ok != 1 || !it->second.covered.contains(name)) return false;   // (2.7.6e: not held here: RaceMenu's value)
            out = 0.0f;
            if (auto m = it->second.vals.find(name); m != it->second.vals.end())
                if (auto k = m->second.find(key); k != m->second.end()) out = k->second;
            return true;
        }
        // which men are blended every frame: your scene (anyone within 2 m of you), and your followers or everyone (the
        // Performance page), nearest first, at most so many; within reach the update rate, past it twice a second
        void Tiers(RE::Actor* player) {
            std::vector<std::pair<float, Act*>> cand;
            const auto pp = player ? player->GetPosition() : RE::NiPoint3{};
            const float reach = std::max(g_perf.liveReach, 1.0f) * 70.0f;
            for (auto& [id, st] : g_act) {
                auto* a = RE::TESForm::LookupByID<RE::Actor>(id);
                if (!a || !player) { st.tier = 1; continue; }
                const float d = a == player ? 0.0f : a->GetPosition().GetDistance(pp);
                st.tier = d > reach ? 2 : 1;
                const bool mine = d < 140.0f;   // (you, and anyone in your scene)
                const bool follower = a->IsPlayerTeammate();
                if (st.active && st.tier == 1 && (mine || (g_perf.liveScope >= 1 && follower) || g_perf.liveScope >= 2)) cand.emplace_back(d, &st);
            }
            std::sort(cand.begin(), cand.end(), [](auto& x, auto& y) { return x.first < y.first; });
            const std::size_t n = std::min<std::size_t>(cand.size(), static_cast<std::size_t>(std::clamp(g_perf.liveSmoothMax, 0, 6)));
            for (std::size_t i = 0; i < n; ++i) cand[i].second->tier = 0;
        }
        // once a tick (main thread): every man whose shapes changed, or whose body RaceMenu rebuilt
        void Apply(double now) {
            {   // 2.7.6k: the old pieces let go of since the last update - dropped here (the main update, not the drawing pass)
                std::lock_guard lk(g_lx);
                g_grave.clear();
            }
            if (!On()) return;
            if (g_hud && now - g_drainAt.load() > 3.0) {   // the drawing pass stopped (no frames drawn with our pass for 3 s while the game runs)
                std::lock_guard q(g_qx);
                if (!g_queue.empty()) { Fail("the menu framework's drawing pass stopped running (nothing written for 3 s)"); return; }
            }
            std::lock_guard lk(g_lx);
            if (g_act.empty()) return;
            Tiers(RE::PlayerCharacter::GetSingleton());
            for (auto it = g_act.begin(); it != g_act.end();) {
                auto& st = it->second;
                auto* actor = RE::TESForm::LookupByID<RE::Actor>(it->first);
                if (!actor) { it = g_act.erase(it); continue; }
                if (!actor->Is3DLoaded()) {   // (unloaded: his shapes kept, written again when he is back)
                    st.bufs.clear(); st.ok = -1; st.root = nullptr; st.dirty = true;
                    ++it; continue;
                }
                if (st.needRb) { if (actor->IsPlayerRef()) Detect::Add("Anatomica rebuilt him", "live shapes handed back"); g_morph->UpdateModelWeight(actor, false); st.needRb = false; }
                if (st.ok == -1) Scan(actor, st, now);
                if (st.ok != 1) { ++it; continue; }
                Tot tot;
                for (auto& [n, keys] : st.vals) {
                    float t = 0.0f;
                    for (auto& [k, v] : keys) t += v;
                    if (std::abs(t) > 1e-5f && std::isfinite(t)) tot.emplace_back(n, t);
                }
                const bool any = !tot.empty();
                if (!any && !st.active && !st.dirty) { ++it; continue; }   // flat and written flat: nothing to do
                if (st.tier == 2 && any && now - st.wroteAt < 0.5) { ++it; continue; }   // (far away: twice a second)
                bool rebuilt = false;
                const bool stillOk = Valid(st, actor);
                if (stillOk && now - st.scanAt > 3.0) ++g_whyAge;
                if (!stillOk || now - st.scanAt > 3.0 || (any && st.bufs.empty())) {   // (and every 3 s: an outfit or overlay change; 2.7.6: and its buffers let go while flat)
                    const auto before = st.bufs.size();
                    Scan(actor, st, now);
                    rebuilt = true;
                    if (st.ok != 1) { (void)before; ++it; continue; }
                    if (!stillOk && !st.shown.empty() && !Flat(st))   // 2.7.6i (2.7.7b: and not flat): (rebuilt: what he showed back on at once, not a frame later)
                        for (auto& b : st.bufs) { QueueBuilt(b, st.shown); b.written = true; }
                }
                if (st.tier == 0) {   // blended every frame in the drawing pass, from where it is now to the new shapes
                    if (st.dirty || rebuilt) {
                        const float k = st.blendFor > 1e-4 ? static_cast<float>(std::clamp((now - st.blendAt) / st.blendFor, 0.0, 1.0)) : 1.0f;
                        st.from = st.blendDone ? st.to : Lerp(st.from, st.to, k);
                        st.to = tot;
                        st.blendAt = now;
                        st.blendFor = 0.09;   // (a little over the 80 ms between updates - never a stop)
                        st.blendDone = false;
                        if (rebuilt) { st.spr.clear(); st.from = tot; }   // (new buffers: no swing from before)
                        for (auto& b : st.bufs) b.written = true;
                        ++g_writes;
                    }
                } else {
                    const bool wasBlending = !st.blendDone;   // (just left the blended men mid-blend: its end state written now)
                    st.from = st.to = tot; st.blendDone = true; st.spr.clear();
                    for (auto& b : st.bufs) {
                        if (!st.dirty && !rebuilt && !wasBlending && b.written) continue;
                        QueueBuilt(b, tot);
                        st.shown = tot;
                        ++g_writes;
                        b.written = true;
                    }
                }
                st.wroteAt = now;
                st.dirty = false;
                st.active = any;
                if (any || !st.blendDone) st.flatAt = now;
                else if (now - st.flatAt > 10.0) { st.bufs.clear(); st.bufs.shrink_to_fit(); }   // flat for 10 s: his base copies let go (2.7.6: not between strokes)
                ++it;
            }
            if (g_perf.log && now - g_logAt > 60.0) {
                if (g_logAt > 0.0 && (g_writes || g_fallback || g_drawn)) {
                    int t0 = 0, t1 = 0, t2 = 0;
                    for (auto& [id, st] : g_act) (st.tier == 0 ? t0 : st.tier == 1 ? t1 : t2) += st.active ? 1 : 0;
                    logger::info("Anatomica live shapes (last 60 s): {} updates asked, {} buffer writes in the drawing pass ({:.1f} ms all told, {:.1f} MB, {} blended frames), "
                                 "{} looks for the body (rebuilt / changed), {} shapes left to RaceMenu | men showing shapes: {} blended every frame, {} at the update rate, {} far away",
                                 g_writes, g_drawn, g_drawUs / 1000.0, g_bytes / 1048576.0, g_smoothFrames, g_rescans, g_fallback, t0, t1, t2);
                    if (g_rescans)
                        logger::info("Anatomica live shapes: the body looked for again because - his 3D replaced {}, a skin part replaced {}, its vertex buffer replaced {}, the 3 s check {} ({} put straight back in the same frame)",
                                     g_whyRoot, g_whyPart, g_whyVb, g_whyAge, g_quickBack);
                    if (g_replAfterEq || g_replNoEq)   // 2.7.7e
                        logger::info("Anatomica live shapes: of the pieces replaced, {} came within 1 s of something put on or taken off him, {} with nothing ({} equips / unequips seen in all)",
                                     g_replAfterEq, g_replNoEq, g_eqEvents);
                    if (!g_whyNames.empty() || g_early || g_offThread || g_prescans) {   // 2.7.7b
                        std::string nm;
                        for (auto& [n, c] : g_whyNames) nm += std::format("{}{} x{}", nm.empty() ? "" : ", ", n, c);
                        logger::info("Anatomica live shapes: pieces replaced - {} | put back before he was drawn: {} (the early check ran off the drawing thread {} times) | bodies found ahead of their first shape: {}",
                                     nm.empty() ? "none" : nm, g_early.load(), g_offThread.load(), g_prescans);
                    }
                    if (g_skipFrames || g_deltaSaved)
                        logger::info("Anatomica live shapes: {} smoothed frames not written (barely changed, or over the rate cap), {} sends with no vertex changed",
                                     g_skipFrames, g_deltaSaved);
                    if (g_dentFrames)
                        logger::info("Anatomica live shapes: hands pressing - {} frames with a dent (about {} vertices pressed each), deepest {:.2f}, {:.3f} ms a frame with one",
                                     g_dentFrames, g_dentVerts / std::max(1L, g_dentFrames), g_dentDeep, g_dentUs / 1000.0 / std::max(1L, g_dentFrames));
                    if (!g_ownerStat.empty()) {   // 2.7.7h
                        std::string o;
                        for (auto& [fid, os] : g_ownerStat) {
                            auto* ao = RE::TESForm::LookupByID<RE::Actor>(fid);
                            const char* nm = ao ? ao->GetDisplayFullName() : nullptr;
                            o += std::format("{}{} {:08X}: near on {} frames, {} hand / finger points in reach, touching him {} times, sunk in up to {:.2f}",
                                             o.empty() ? "" : " | ", nm ? nm : "?", fid, os.frames, os.balls, os.touching, os.need);
                        }
                        logger::info("Anatomica live shapes: hands near him - {}", o);
                        g_ownerStat.clear();
                    }
                    if (g_liftFrames)   // 2.7.7f
                        logger::info("Anatomica live shapes: hands lifted onto his skin on {} frames, by {:.2f} at most ({} hand points at his schlong left as they are; his schlong's bones found {}, nearest hand point to its root {:.1f})", g_liftFrames, g_liftMost, g_atSchlong, g_schlongBones, g_schlongNear);
                    if (g_vChanged || g_vKept || g_fullN)
                        logger::info("Anatomica live shapes: sent - {:.1f} MB in small sends ({} vertices changed, {} more moved too little and were kept as they were), {:.1f} MB in {} whole-region sends (after a rebuild, or every 120)",
                                     g_deltaB / 1048576.0, g_vChanged, g_vKept, g_fullB / 1048576.0, g_fullN);
                }
                g_logAt = now; g_writes = 0; g_drawn = 0; g_drawUs = 0.0; g_bytes = 0.0; g_rescans = 0; g_fallback = 0; g_smoothFrames = 0;
                g_whyRoot = g_whyPart = g_whyVb = g_whyAge = 0; g_quickBack = 0; g_whyNames.clear(); g_early = 0; g_offThread = 0; g_prescans = 0; g_replAfterEq = g_replNoEq = g_eqEvents = 0; g_replLogged = 0; g_skipFrames = 0; g_deltaSaved = 0;
                g_vChanged = g_vKept = 0; g_deltaB = g_fullB = 0.0; g_fullN = 0;
                g_dentFrames = 0; g_dentVerts = 0; g_dentDeep = 0.0f; g_dentUs = 0.0; g_liftFrames = 0; g_liftMost = 0.0f; g_atSchlong = 0; g_schlongBones = 0; g_schlongNear = 1e9f;
            }
        }
        // 2.7.6i: right after Anatomica asks RaceMenu to rebuild a man (his shapes RaceMenu keeps: looseness, the lasting swell,
        // a rim on morphs) - if the rebuild has already replaced his buffers, the live shapes go back on before the frame is drawn
        // (left to the drawing pass, a rebuild late in the frame showed one frame of him flat: the bulge "reset" now and then)
        void AfterRebuild(RE::Actor* a) {
            if (!On() || !a) return;
            std::lock_guard lk(g_lx);
            auto it = g_act.find(a->GetFormID());
            if (it == g_act.end()) return;
            auto& st = it->second;
            if (st.ok != 1 || st.bufs.empty() || st.shown.empty() || Flat(st) || Valid(st, a)) return;
            Scan(a, st, Now());
            if (st.ok != 1) return;
            for (auto& b : st.bufs) { QueueBuilt(b, st.shown); b.written = true; }
            ++g_quickBack;
        }
        // the option turned off (or it switched itself off): RaceMenu gets the shapes back, and our writes are undone
        void Off() {
            std::lock_guard lk(g_lx);
            for (auto& [id, st] : g_act) {
                auto* a = RE::TESForm::LookupByID<RE::Actor>(id);
                if (!a || !g_morph) continue;
                bool any = false;
                for (auto& [n, keys] : st.vals)
                    for (auto& [k, v] : keys) if (std::abs(v) > 1e-5f) { g_morph->SetMorph(a, n.c_str(), k.c_str(), v); any = true; }
                if (!g_failed && Valid(st, a)) for (auto& b : st.bufs) if (b.written) Queue(b, std::vector<std::uint8_t>(b.base), 0u);
                if (any) g_morph->UpdateModelWeight(a, false);
            }
            g_act.clear();
        }
        // a failure seen this tick: put everything back once
        void AfterFail() {
            static bool done = false;
            if (!g_failed || done) return;
            done = true;
            Off();
        }
        void Reset() { std::lock_guard lk(g_lx); g_act.clear(); }   // a save loaded: new bodies, all sent again
    }

    // true: one of Anatomica's live shapes, written by Anatomica itself - no body rebuild needed for it (2.7.5)
    bool SetMorph(RE::Actor* a, const char* name, const char* key, float v) {
        if (Live::Set(a, name, key, v)) return true;
        if (g_morph) g_morph->SetMorph(a, name, key, v);
        return false;
    }
    float GetMorph(RE::Actor* a, const char* name, const char* key) {
        float v = 0.0f;
        if (Live::Get(a, name, key, v)) return v;
        return g_morph ? g_morph->GetMorph(a, name, key) : 0.0f;
    }

    bool Allowed(RE::Actor* a, RE::Actor* player) {
        if (a == player) return true;
        const float who = Glob(0x80E, 2.0f);
        if (who < 0.5f) return false;
        if (who < 1.5f) return a->IsPlayerTeammate();
        return true;
    }

    // ---- one man, one tick
    // 2.7.6d: what each part of the update takes (Performance page: "What each part of the update takes"), written once a
    // minute with the setup's own counts - for finding what is slow on someone else's game
    namespace Prof {
        enum S { Find, Lock, Men, Virgin, Proc, Start, Canal, Partner, Gape, Direct, Ring, Depth, Bulge, Beast, Send, Busy,
                 Prune, Align, Mu, Bridge, Forget, Colour, Live, Rebuild, Tail, N };
        const char* const kName[N] = {"finding who is loaded", "waiting for the lock", "choosing the men", "virginity", "his update",
            "start", "the hole and canal", "finding his partner", "gape", "rim bones (Direct)", "puffy ring", "the tip and depth", "belly bulge",
            "beast gape", "sending the shapes", "busy check", "node cleanup", "bottoms lining up", "normal map (Mu)", "other mods (arousal, SkyrimNet)",
            "forgetting men out of reach", "colour pass", "live shapes", "body rebuilds", "the timing line"};
        std::array<double, N> us{}, tick{}, most{};
        long ticks = 0, actors = 0, men = 0;
        RE::FormID who = 0;   // (the man whose update is running)
        inline void Add(int s, double v) { us[s] += v; tick[s] += v; }
        struct Lap {
            bool on; std::chrono::steady_clock::time_point t; int cur;
            explicit Lap(int c) : on(g_perf.profile), cur(c) { if (on) t = std::chrono::steady_clock::now(); }
            void mark(int n) {
                if (!on) return;
                const auto x = std::chrono::steady_clock::now();
                Slow(cur, Add2(cur, std::chrono::duration<double, std::micro>(x - t).count()));
                t = x; cur = n;
            }
            static double Add2(int s, double v) { Add(s, v); return v; }
            static void Slow(int s, double v) {   // 2.7.6j: one part taking over 10 ms in one update - named in the log (who, which part)
                static double toldAt = -100.0;
                if (v < 10000.0 || Now() - toldAt < 10.0) return;
                toldAt = Now();
                const auto* a = RE::TESForm::LookupByID<RE::Actor>(who);
                logger::info("Anatomica timing: one slow part - {} took {:.1f} ms in one update ({})", kName[s], v / 1000.0,
                             a ? std::format("{} {:08X}", a->GetName(), who) : std::string("-"));
            }
            ~Lap() { if (on) Slow(cur, Add2(cur, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count())); }
        };
        void EndTick(std::size_t nAll) {
            if (!g_perf.profile) return;
            for (int i = 0; i < N; ++i) { most[i] = std::max(most[i], tick[i]); tick[i] = 0.0; }
            ++ticks; actors += static_cast<long>(nAll);
        }
        void Log(double secs) {
            if (!g_perf.profile || ticks == 0) { us.fill(0.0); most.fill(0.0); ticks = actors = men = 0; return; }
            const double t = static_cast<double>(ticks);
            auto part = [&](int a, int b) {
                std::string o;
                for (int i = a; i <= b; ++i) {
                    if (us[i] < 1.0 && most[i] < 1.0) continue;
                    o += std::format("{}{} {:.2f} ms ({:.2f} at most)", o.empty() ? "" : ", ", kName[i], us[i] / t / 1000.0, most[i] / 1000.0);
                }
                return o.empty() ? std::string("-") : o;
            };
            logger::info("Anatomica timing detail (last {:.0f} s, {} ticks; per tick on average, most in one tick): {}", secs, ticks, part(Find, Proc));
            logger::info("Anatomica timing detail - his update ({:.1f} men a tick): {}", static_cast<double>(men) / t, part(Start, Busy));
            logger::info("Anatomica timing detail - the rest: {}", part(Prune, Tail));
            logger::info("Anatomica timing detail - setup: {:.0f} actors loaded on average | live shapes {} | rim on bones (Direct) {} | colour pass every {:.0f} s | "
                         "slow check every {:.1f} s | body rebuilds a tick {}",
                         static_cast<double>(actors) / t, g_perf.live ? "on" : "off", g_perf.direct ? "on" : "off", static_cast<double>(Colour::Interval()),
                         static_cast<double>(g_perf.slowEvery), g_perf.rebuilds);
            us.fill(0.0); most.fill(0.0); ticks = actors = men = 0;
        }
    }

    void Process(RE::Actor* act, St& s, float dt, double now, const std::vector<RE::Actor*>& others, RE::Actor* player) {
        Prof::who = act ? act->GetFormID() : 0;
        Prof::Lap lap(Prof::Start);
        Live::Warm(act);   // 2.7.7b
        Live::SceneState(act->GetFormID(), s.inScene);   // 2.7.7g (last tick's)
        if (s.inScene) Live::Touchable(act);   // 2.7.7v
        if (!s.init) {   // pick up where a save left him
            s.init = true;
            s.dil = std::clamp(GetMorph(act, "AGDil", K), 0.0f, 1.0f);
            s.ep = std::clamp(GetMorph(act, "AGEp", K), 0.0f, 8.0f);
            s.sent = GetMorph(act, "Anatomica Gape", K);
            s.dilSent = s.dil;
            if (GetMorph(act, "Anatomica Wink", K) != 0.0f) { SetMorph(act, "Anatomica Wink", K, 0.0f); s.sent = -1.0f; }   // older version's wink morph
        }
        const float mx = Glob(0x801, 0.8f), build = std::max(Glob(0x802, 30.0f), 0.5f), hold0 = Glob(0x803, 5.0f);
        const float decay = std::max(Glob(0x804, 30.0f), 0.5f), during = Glob(0x805, 0.5f), multi = std::max(Glob(0x807, 2.0f), 1.0f);
        const float rad = Glob(0x808, 3.0f), duringHold = Glob(0x80C, 2.0f);
        const Virgin::Mods vm = Virgin::For(act->GetFormID());   // his virginity / experience (Virginity page)
        lap.mark(Prof::Canal);
        Canal c = CanalOf(act);
        if (c.ok) {   // the hole where his rim's bones really carry it (PPA drags it to the shaft), not where the pelvis alone puts it
            RE::NiPoint3 hc, hd;
            if (Fluid::HoleFrame(act, hc, hd)) {
                V a = V(hd) - V(hc);
                const float la = Len(a);
                if (la > 0.5f * c.sc) { c.h = V(hc); c.a = a * (1.0f / la); }
            }
        }
        lap.mark(Prof::Partner);
        // 2.7.7y: a partner whose schlong is in his MOUTH is not the one in him - a horse standing over him (he on his back, legs
        // drawn up, the horse in his mouth) lay along his body with its long shaft through his canal's tube: taken as in him, the
        // belly bulge was set and rewritten every frame (286 changes, 1 GB sent in a minute) and his whole body jittered
        auto inHisMouth = [&](RE::Actor* o) {
            auto* hd = Node(act->Get3D(false), "NPC Head [Head]");
            if (!hd || !c.ok) return false;
            // (2.7.8c: 11 round his head bone - at 7 his mouth, in front of and below the bone, was outside it: the horse in his mouth
            // still counted as in him and the belly bulge came back)
            return Fluid::InTube(o, hd->world.translate, RE::NiPoint3(0.0f, 0.0f, 1.0f), 11.0f * c.sc, -11.0f * c.sc, 11.0f * c.sc) >= 6;
        };
        RE::Actor* partner = nullptr;
        RE::Actor* atMan = nullptr;   // the man whose tip is at his entrance
        bool atEntrance = false;   // his tip is right at the hole (an almost-full pull-out): no left-over gape yet
        float nearest = 1e9f;
        // 2.7.6j: the man who was in him last update looked at first - still in him, the rest are not looked at
        if (c.ok && s.lastP)
            if (auto* lp = RE::TESForm::LookupByID<RE::Actor>(s.lastP); lp && lp != act && lp->Is3DLoaded() && !Align::SchlongOff(s.lastP) &&
                std::find(others.begin(), others.end(), lp) != others.end() && act->GetPosition().GetDistance(lp->GetPosition()) <= 90.0f &&
                Inside(c, lp, rad) == 2 && !inHisMouth(lp))
                partner = lp;
        if (c.ok && !partner)
            for (auto* o : others) {
                if (o == act) continue;
                if (Align::SchlongOff(o->GetFormID())) continue;   // 2.5x: a bottom whose schlong is switched off doesn't count as in him
                const float d = act->GetPosition().GetDistance(o->GetPosition());
                if (d > 90.0f) continue;
                if (inHisMouth(o)) continue;   // 2.7.7y
                Size::Cat(o);   // close enough to be his partner: ask TNG now, so his size is known when it starts
                if (s.lastP && o->GetFormID() == s.lastP) {
                    auto* oroot = o->Get3D(false);
                    if (auto* op = Node(oroot, "NPC Pelvis [Pelv]")) nearest = std::min(nearest, Len(V(op->world.translate) - c.pelvis));
                }
                const int in = Inside(c, o, rad);
                // 2.7.6h: two in him at once (a double): the one already in him stays the one - the first found used to win,
                // the pick swapped between them from update to update and the belly bulge jumped between their two depths
                if (in == 2) {
                    if (!partner || o->GetFormID() == s.lastP) partner = o;
                    if (o->GetFormID() == s.lastP) break;
                    continue;
                }
                if (in == 1 && s.was) { atEntrance = true; atMan = o; }   // only the man already in him (not someone walking past)
            }
        // the hold: the bone check alone flickers (a shaft a little off his canal's centre drops out of it every other
        // moment, and the hole then snapped shut and back). The man who was in him stays in as long as his tip is still
        // past the entrance and not far off to the side.
        // The bones are not where the schlong is: PPA bends the schlong MESH into his hole and leaves the bones where the
        // animation put them, so the bone check misses him (or finds him only on the odd thrust that lines up). The mesh is
        // the truth: whoever has enough of his schlong's actual surface inside the canal is in him (the one already in first).
        s.held = false;
        if (partner) s.inLast = now;
        else if (c.ok) {
            RE::Actor* best = nullptr;
            for (auto* o : others) {
                if (o == act || act->GetPosition().GetDistance(o->GetPosition()) > 90.0f) continue;
                if (Align::SchlongOff(o->GetFormID())) continue;
                if (Fluid::InTube(o, c.h.ni(), c.a.ni(), 3.2f * c.sc, -0.3f * c.sc, 9.0f * c.sc) < 6) continue;
                if (inHisMouth(o)) continue;   // 2.7.7y
                best = o;
                if (o->GetFormID() == s.lastP) break;
            }
            if (best) { partner = best; s.held = true; s.inLast = now; }
        }
        lap.mark(Prof::Gape);
        float g = 0.0f, gd = 0.0f;
        if (partner) {
            // ---- being penetrated: dilation builds; the ring is held open by PPA, not by the morph
            if (!s.was) {
                if (s.ep < 1.0f) s.ep = 1.0f;
                else if (partner->GetFormID() != s.lastP) s.ep += 1.0f;
                s.lastP = partner->GetFormID();
                s.was = true;
            }
            const Size::K sk = Size::For(partner);   // a bigger man opens him further and faster
            if (!s.szFirst || partner->GetFormID() == s.szFirst) { s.sz = sk.open; s.szFirst = partner->GetFormID(); }
            else s.sz = std::max(s.sz, sk.open);
            s.dil = std::min(1.0f, s.dil + dt / (build * vm.build * sk.build));
            s.worked = now;
            s.partnerNear = now;
            s.inScene = true;
            Colour::WorkedNow(act, s.dil, s.ep, partner);
            g = 0.0f;
        } else if (atEntrance) {
            // pulled almost all the way out: PPA still holds the ring round his tip - adding the left-over gape on
            // top of that is what made it go wide. Count it as still in (no building), the gape starts once he is out.
            s.worked = now;
            s.partnerNear = now;
            s.inScene = true;
            g = 0.0f;
        } else {
            s.was = false;
            // still in the scene: the partner's hips are right at his (a pause, a slow pull-out between strokes)
            if (nearest < 45.0f) s.partnerNear = now;
            s.inScene = s.worked > 0.0 && now - s.partnerNear < 1.5 && now - s.worked < 30.0;
            if (s.dil > 0.0f) {
                const float pm = std::pow(multi, std::clamp(s.ep - 1.0f, 0.0f, 3.0f));
                const float hold = s.inScene ? duringHold : hold0 * pm;
                const float t = static_cast<float>(now - s.worked);
                if (s.inScene) {
                    // during the scene: what is left when he slides out, held a moment, then easing shut
                    const float e = during * vm.open * s.sz * Smooth(s.dil);
                    const float in = Smooth(t / 0.4f);   // eased in over 0.4 s, not snapped open (a quick stroke back in never shows it)
                    g = e * in * (t < hold ? 1.0f : 1.0f - Smooth((t - hold) / decay));
                } else {
                    if (s.worked <= 0.0 || t >= hold) {
                        const float q = std::max(1.0f, Colour::CloseSlowFor(act));
                        s.dil -= dt * vm.close / (pm * decay * q);
                        if (s.dil <= 0.0f) { s.dil = 0.0f; s.ep = 0.0f; s.sz = 1.0f; s.szFirst = 0; }
                    }
                    g = mx * vm.open * s.sz * Smooth(s.dil);
                    // clenches (the movement code does the motion)
                    if (Glob(0x80D, 1.0f) > 0.5f && g > 0.05f) {
                        gd = g;
                        if (now >= s.winkAt) {
                            if (s.winkAt > 0.0) Wink::BlinkNow(act);
                            float lo = Glob(0x80F, 2.5f), hi = Glob(0x810, 7.0f);
                            if (hi < lo) hi = lo;
                            lo *= vm.clench; hi *= vm.clench;   // a virgin clenches more often
                            s.winkAt = now + Rand(lo, hi) + 1.9;
                        }
                    }
                }
            }
        }
        s.g = g;
        { std::lock_guard gl(g_gapeMx); g_gape[act->GetFormID()] = g; }
        Wink::SetGapeNow(act, gd);
        lap.mark(Prof::Direct);
        // 2.7.4 Direct: the opening goes on the rim bones (Wink, below) - the gape morph stays at 0, so no body rebuilds
        const bool direct = g_perf.direct && !s.directFail && g_morph != nullptr;
        bool update = false;
        if (direct) {
            if (s.sent != 0.0f) { if (!SetMorph(act, "Anatomica Gape", K, 0.0f)) update = true; s.sent = 0.0f; }
        } else {
            // a clench closes the gape morph itself for a moment (the bones alone get overwritten by anus physics)
            const float shown = g * (1.0f - std::clamp(Wink::ClosureNow(act->GetFormID()), 0.0f, 0.95f));
            if (std::abs(shown - s.sent) > 0.002f || (shown == 0.0f && s.sent != 0.0f)) {
                if (!SetMorph(act, "Anatomica Gape", K, shown)) update = true;
                s.sent = shown;
            }
        }
        // 2.7.4: his rim bones' radius now (mesh units) and what the Direct move adds to it - for fitting a thick partner
        // (what PPA has opened him already) and to check the bones really follow
        float rimNow = -1.0f;
        const float applied = direct ? Wink::DirectOpen(act->GetFormID()) : 0.0f;
        if (c.ok) {
            static const char* kRim[4] = {"NPC LB Anus2", "NPC RB Anus2", "NPC LT Anus2", "NPC RT Anus2"};
            auto* root = act->Get3D(false);
            V p[4]; bool ok = root != nullptr;
            for (int i = 0; ok && i < 4; ++i) { auto* n = Node(root, kRim[i]); ok = n != nullptr; if (ok) p[i] = V(n->world.translate); }
            if (ok) {
                const V ctr = (p[0] + p[1] + p[2] + p[3]) * 0.25f;
                rimNow = (Len(p[0] - ctr) + Len(p[1] - ctr) + Len(p[2] - ctr) + Len(p[3] - ctr)) * 0.25f / c.sc;
            }
        }
        if (rimNow > 0.0f && !partner && !atEntrance && applied < 0.01f && std::abs(s.ringPos) < 0.01f)
            s.rimRest = s.rimRest > 0.0f ? s.rimRest + (rimNow - s.rimRest) * 0.2f : rimNow;
        if (direct && rimNow > 0.0f && s.rimRest > 0.0f && !partner && !atEntrance && applied > 0.3f) {
            // after sex nothing else moves his rim: the bones should carry the whole opening (2 units per 1.0)
            // 2.7.4e: against what the bones really carry now (the breathing and a clench pull them in - it was 2 x the
            // opening, so a man breathing / clenching after sex was taken for one whose bones don't follow)
            const float asked = Wink::DirectAsked(act->GetFormID());
            if (asked > 0.5f && rimNow - s.rimRest < 0.3f * asked) s.failFor += dt; else s.failFor = 0.0f;
            if (s.failFor > 3.0f) {
                s.directFail = true;
                Wink::StopDirect(act->GetFormID());
                s.sent = -1.0f; s.holeSent = -100.0f; s.poutSent = -100.0f;   // the morphs take over at once
                logger::warn("Anatomica direct: the rim bones of {} ({:08X}) do not follow (radius {:.2f}, at rest {:.2f}, asked +{:.2f}) - "
                             "something else holds them; back to the morphs for him this session", act->GetName(), act->GetFormID(),
                             rimNow, s.rimRest, Wink::DirectAsked(act->GetFormID()));
            }
        }
        lap.mark(Prof::Ring);
        {   // During sex page: the rim swells into a puffy ring while he is taken, and settles a few seconds after
            const float amt = During::Donut();
            const float want = (amt > 0.0f && (partner || atEntrance || s.inScene)) ? amt * Smooth(s.dil) : 0.0f;
            if (want > s.donut) s.donut = std::min(want, s.donut + dt / 1.5f);
            else s.donut = std::max(want, s.donut - dt / 4.0f);
            const int style = During::DonutStyle();
            if (s.donutSent < 0.0f || std::abs(s.donut - s.donutSent) > 0.01f || (s.donut == 0.0f && s.donutSent > 0.0f) || style != s.donutStyleSent) {
                {
                    if (!s.ringSwellCleared) { SetMorph(act, "Anatomica Swell", "AnatomicaDuring", 0.0f); s.ringSwellCleared = true; }   // 2.4 test builds used Swell
                    static const char* kRingSl[5] = {"Anatomica Ring", "Anatomica Donut", "Anatomica Rosebud", "Anatomica Lips", "Anatomica Pucker"};
                    ++g_chg[4];
                    bool rb = false;
                    for (int i = 0; i < 5; ++i)   // 2.5n: the chosen ring shape (its own strength); the others off
                        if (i == style || i == s.donutStyleSent || s.donutStyleSent < 0)
                            rb |= !SetMorph(act, kRingSl[i], "AnatomicaDuring", i == style ? s.donut * During::DonutStyleStrength(i) : 0.0f);
                    if (rb) update = true;   // (2.7.5: live ring shapes need no rebuild)
                }
                s.donutSent = s.donut;
                s.donutStyleSent = style;
            }
        }
        if (std::abs(s.dil - s.dilSent) > 0.02f || (s.dil == 0.0f && s.dilSent != 0.0f)) {   // kept with the save
            SetMorph(act, "AGDil", K, s.dil);
            SetMorph(act, "AGEp", K, s.ep);
            s.dilSent = s.dil;
        }
        lap.mark(Prof::Depth);
        // During sex page: the hole sized to the schlong, the rim carried by the shaft, the inside opened, the belly bulge
        {
            const During::Want dw = During::Get();
            RE::Actor* in = partner ? partner : atMan;
            Tip tip;
            if (in && c.ok) {
                tip = TipIn(c, in);
                // the real tip: the deepest point of his schlong's mesh inside the canal (PPA bends the mesh, not the bones)
                float deep = 0.0f;
                if (Fluid::InTube(in, c.h.ni(), c.a.ni(), 3.2f * c.sc, -0.3f * c.sc, 14.0f * c.sc, &deep) >= 6) {
                    tip.ok = true;
                    tip.depth = deep / c.sc;
                    tip.p = c.h + c.a * deep;
                }
            }
            const float vel = (tip.ok && s.depth > -50.0f && dt > 0.0f) ? (tip.depth - s.depth) / dt : 0.0f;   // units / s, > 0 = pushing in
            s.depth = tip.ok ? tip.depth : -100.0f;
            s.reachMax = (tip.ok && in) ? std::max(tip.depth, s.reachMax - dt * 4.0f) : std::max(0.0f, s.reachMax - dt * 8.0f);
            auto ease = [&](float& v, float want, float up, float down) {
                v = want > v ? std::min(want, v + dt / up) : std::max(want, v - dt / down);
            };
            // the inside opened round the schlong by his size (the round Anatomica Canal); PPA opens and places the entrance
            ease(s.canal, (partner && dw.canal > 0.0f) ? dw.canal * std::clamp(Size::For(partner).open, 0.7f, 1.4f) : 0.0f, 0.25f, 0.8f);
            // the rim carried along by the shaft: in on the push, out on the withdraw, springing back to rest
            if (tip.ok && dw.ring) {
                // follows the stroke itself: deeper than where the strokes are centred = drawn in, shallower = pulled out
                if (s.depthAvg < -50.0f) s.depthAvg = tip.depth;
                s.depthAvg += (tip.depth - s.depthAvg) * std::min(1.0f, dt / 0.9f);
                const float maxOut = dw.maxOut * (1.0f + dw.grow * Smooth(s.dil));
                const float want = std::clamp(-(tip.depth - s.depthAvg) * dw.grip * 0.8f, -dw.maxIn, maxOut);
                s.ringPos += (want - s.ringPos) * std::min(1.0f, dt / 0.06f);
            } else {
                s.depthAvg = -100.0f;
                s.ringPos += (0.0f - s.ringPos) * std::min(1.0f, dt / 0.35f);
                if (std::abs(s.ringPos) < 0.01f) s.ringPos = 0.0f;
            }
            lap.mark(Prof::Bulge);
            // belly bulge: six sections that fill one after another from the base, a head at the front of the filled part
            // (six positions, neighbours blended) and knots low down. Each shape has its own slider family (BulgeNames).
            float bw[kNB]{};
            s.pulse = std::max(0.0f, s.pulse - dt / 0.22f);   // a fast push adds a quick extra bump that dies away at once
            if (vel > 4.0f) s.pulse = std::max(s.pulse, dw.pulse * std::clamp((vel - 4.0f) / 12.0f, 0.0f, 1.0f));
            if (vel > 2.0f && s.lastVel <= 2.0f) {   // a new push: this stroke's randomness
                const double gap = now - s.lastPush;
                if (gap > 0.25 && gap < 4.0) s.strokeT += (static_cast<float>(gap) - s.strokeT) * 0.35f;   // 2.5g: his pace
                s.lastPush = now;
                s.rndH = Rand(-1.0f, 1.0f) * dw.bulgeRandom;
                s.rndA = Rand(-1.0f, 1.0f) * dw.bulgeRandom;
                s.rndB = Rand(-1.0f, 1.0f);
            }
            s.lastVel = vel;
            // 2.5: how deep his strokes reach (slowly forgotten): the head travels over the whole stroke, not a fixed 10 units
            if (tip.ok && in) s.bulgeReach = std::max(tip.depth, s.bulgeReach - dt * 1.5f);
            bool bulging = false;
            const bool test = now < s.testBulge;
            if (test || (tip.ok && partner && dw.bulge > 0.0f && During::BulgeFor(act, player) && BulgeShows(act, dw.bulgeThrough))) {
                const int cat = test ? 4 : Size::Cat(partner);
                if (test || !dw.bulgeBig || cat >= 3) {
                    int shape = test ? s.testShape : dw.bulgeShape;
                    During::Knots kn;   // 2.5d/e: his schlong's knots (added to any shape, also a shape picked for everyone) and their strength
                    const int autoShape = partner ? During::AutoShape(partner, &kn) : During::kTip;
                    if (shape <= 0 || shape >= During::kShapeCount) shape = autoShape;
                    if (partner && !test) {   // 2.5z: which shape his partner gives him, and why (once per partner)
                        static std::unordered_map<RE::FormID, RE::FormID> logged;
                        if (auto& lp = logged[act->GetFormID()]; lp != partner->GetFormID()) {
                            lp = partner->GetFormID();
                            std::string why;
                            During::AutoShape(partner, nullptr, &why);
                            const char* an = act->GetDisplayFullName();
                            const char* pn = partner->GetDisplayFullName();
                            logger::info("Anatomica bulge: {} from {} - {} ({})", an ? an : "?", pn ? pn : "?", During::ShapeName(shape), why);
                        }
                    }
                    // how far in, past "shows from": 0 .. 1 = the whole path filled
                    const float range = std::max(10.0f, s.bulgeReach - dw.bulgeStart);
                    float p = test ? 0.55f + 0.45f * std::sin(static_cast<float>(now) * 1.6f)
                                   : std::clamp((tip.depth - dw.bulgeStart) / range, 0.0f, 1.0f);
                    // 2.7.6i: how much he is moving - travelling, twitching and the tentacle's sway follow it, so when they hold
                    // still the bulge holds still at the depth he is at (it kept on travelling as if he were still stroking)
                    {
                        const float want = test ? 1.0f : std::clamp((std::abs(vel) - 0.5f) / 3.0f, 0.0f, 1.0f);
                        s.moveAct += (want - s.moveAct) * std::min(1.0f, dt / (want > s.moveAct ? 0.15f : 0.8f));
                    }
                    // travelling: up and back at its own pace - 100% = once per thrust (his pace)
                    s.moveT += dt * s.moveAct * 6.2831853 * dw.travelSpeed / std::clamp(s.strokeT, 0.35f, 4.0f);
                    if (s.moveT > 6283.1853) s.moveT -= 6283.1853;
                    if (dw.travel[shape]) p = p + (0.5f - 0.5f * std::cos(static_cast<float>(s.moveT)) - p) * s.moveAct;   // (still: where he is)
                    if (dw.twitch[shape]) {
                        if (now >= s.twNext) { s.twWant = Rand(-0.14f, 0.14f) * (0.2f + 0.8f * s.moveAct); s.twNext = now + Rand(0.25f, 1.3f); }
                        s.tw += (s.twWant - s.tw) * std::min(1.0f, dt / 0.04f);   // a quick jump...
                        s.twWant *= std::max(0.0f, 1.0f - dt / 0.18f);             // ...that settles again
                        p = std::clamp(p + s.tw, 0.0f, 1.0f);
                    }
                    float A = (test ? 0.6f : dw.bulge * std::clamp(Size::For(partner).open, 0.7f, 1.5f) * Size::BeastBulge(partner)) *
                              (1.0f + s.pulse) * (1.0f + 0.4f * s.rndA);
                    if (dw.build[shape] && !test) {   // build-up: grows to the full shape over the build time
                        s.grow = std::min(1.0f, s.grow + dt / std::max(1.0f, dw.buildTime));
                        A *= 0.08f + 0.92f * Smooth(s.grow);
                    }
                    const float deepSet = dw.deep ? dw.deepChance : -1.0f;
                    if (now - s.bulgeLast > 30.0 || deepSet != s.deepRolledAt) {   // a new scene (or the setting changed mid-scene): super deep?
                        s.deepRolledAt = deepSet;
                        s.deep = dw.deep && Rand(0.0f, 1.0f) < dw.deepChance;
                        if (dw.deep) {
                            const char* nm = act->GetDisplayFullName();
                            std::lock_guard gl(g_gapeMx);
                            g_lastDeep = std::format("{}'s scene {} super deep ({:.0f}% chance).", nm ? nm : "?", s.deep ? "went" : "did not go", dw.deepChance * 100.0f);
                        }
                    }
                    int seg = kSeg, head = kHead, knots = 0;
                    float segK = 1.0f, headK = 0.6f, wob = 0.0f;
                    bool blend = true;   // shaft and head mixed as one (the head keeps its size as it slides)
                    switch (shape) {
                        case During::kTip: segK = dw.outline * 0.4f; headK = 1.0f; break;
                        case During::kHorse: segK = 1.15f; head = kFlare; headK = 1.2f; break;
                        case During::kKnot: knots = 1; break;
                        case During::kTentacle: segK = 0.65f; headK = 0.5f; wob = 0.5f; break;
                        case During::kRidged: seg = kRidge; break;
                        case During::kSegmented: seg = kBead; head = -1; blend = false; break;
                        case During::kColossal: seg = kBig; head = kBigHead; headK = 1.0f; break;
                        case During::kHooked: head = kHook; headK = 1.0f; break;
                        case During::kDoubleKnot: knots = 2; break;
                        case During::kBeaded: seg = kTent; head = -1; blend = false; break;   // 2.5c: sections, like the shaft
                        default: break;   // the whole shaft
                    }
                    segK *= dw.shaftK * kn.shaftK;   // 2.5s: the During sex page's strength x this schlong's own
                    headK *= dw.headK * kn.headK;
                    // 2.5k super deep: two more sections towards his chest (shapes built on the plain shaft, round or flared head)
                    // (2.5l: Colossal and Long tentacle too, on their own longer paths)
                    // (2.5s: every shape - Ridged, Segmented and Hooked have their own deep sections too)
                    const bool deepOk = test ? dw.deep : s.deep;
                    const int NS = deepOk ? 8 : 6;
                    const int deepSeg = seg == kBig ? kDeepBig : seg == kTent ? kDeepTent : seg == kRidge ? kDeepRidge : seg == kBead ? kDeepBead : kDeepSeg;
                    const int deepHead = head == kFlare ? kDeepFlare : head == kBigHead ? kDeepBigHead : head == kHook ? kDeepHook : kDeepHead;
                    auto segAt = [&](int k) { return k < 6 ? seg + k : deepSeg + (k - 6); };
                    // hooked, super deep: its normal end (Hook 6, with the hook) becomes the plain round head - the hook is at the deep end
                    auto headAt = [&](int h) { return (head == kHook && deepOk && h == 5) ? kHead + 5 : h < 6 ? head + h : deepHead + (h - 6); };
                    auto headF = [&](int h) { return (head == kHook && deepOk && h == 5) ? 0.6f : 1.0f; };
                    const float NSf = static_cast<float>(NS);
                    float filled = std::clamp(p * NSf + s.rndH * 0.6f, 0.0f, NSf);
                    if (wob > 0.0f) filled = std::clamp(filled + wob * s.moveAct * std::sin(static_cast<float>(now) * 2.3f + static_cast<float>(act->GetFormID() % 7)), 0.0f, NSf);
                    // build-up, hold when full: once grown, the shaft stays as far as it got and only the head moves
                    const bool hold = dw.build[shape] && dw.holdFull && s.grow >= 1.0f && !test;
                    if (hold) s.fillHold = std::max(s.fillHold, filled); else s.fillHold = 0.0f;
                    if (A > 0.0f && filled > 0.0f) {
                        const float hi = filled - 0.6f;   // head k sits 0.6 of a section back from the end of section k + 1
                        int h0 = 0; float fr = 0.0f;
                        if (hi > 0.0f) { h0 = std::min(NS - 2, static_cast<int>(hi)); fr = std::clamp(hi - static_cast<float>(h0), 0.0f, 1.0f); }
                        if (seg >= 0) {
                            if (hold || !blend || head < 0) {
                                const float f = hold ? std::max(filled, s.fillHold) : filled;
                                for (int k = 0; k < NS; ++k) bw[segAt(k)] = A * segK * std::clamp(f - static_cast<float>(k), 0.0f, 1.0f);
                            } else if (hi <= 0.0f) bw[seg] = A * segK * filled;
                            else {   // the mix each head was built against: sections before it full, its own at 0.6
                                for (int k = 0; k < h0; ++k) bw[segAt(k)] = A * segK;
                                bw[segAt(h0)] = A * segK * (0.6f + 0.4f * fr);
                                if (h0 + 1 < NS) bw[segAt(h0 + 1)] = A * segK * 0.6f * fr;
                            }
                        }
                        if (head >= 0) {
                            if (hi <= 0.0f) bw[head] = A * headK * std::clamp(filled / 0.6f, 0.0f, 1.0f);
                            else {
                                // 2.5c hooked: the last position carries the hook - bring it in only over the end of the stroke
                                const float fh = (shape == During::kHooked && h0 == NS - 2) ? fr * fr * fr : fr;
                                bw[headAt(h0)] = A * headK * headF(h0) * (1.0f - fh);
                                bw[headAt(h0 + 1)] = A * headK * headF(h0 + 1) * fh;
                            }
                        }
                        // knots: from the shape, or ticked for his schlong (2.5d); each its own strength
                        if (knots >= 1 || (kn.mask & 1)) bw[kKnot1] = A * kn.k1 * std::clamp((filled - 1.8f) / 0.8f, 0.0f, 1.0f);   // once it is in (2.5j: knot at 2.0)
                        if (knots >= 2 || (kn.mask & 2)) bw[kKnot2] = A * kn.k2 * std::clamp((filled - 3.6f) / 0.8f, 0.0f, 1.0f);
                        // 2.5f stomach: the whole lower belly rises over the scene (its own time), varying stroke to stroke
                        if (dw.belly > 0.0f) {
                            s.bellyG = std::min(1.0f, s.bellyG + dt / std::max(1.0f, dw.bellyTime));
                            bw[kBelly] = dw.bulge * dw.belly * Smooth(s.bellyG) * std::max(0.0f, 1.0f + 0.5f * dw.bellyRandom * s.rndB);
                        }
                        // 2.6: legs drawn up - the skin above his groin folds, so the bottom of the bulge fades (eased, not snapped)
                        {
                            const float bend = c.ok ? HipBend(act, c) : 0.0f;
                            // 2.7.8f: the big shapes (Colossal, the long tentacle) from 20 degrees sooner - their low end is the biggest and it
                            // pushed into the fold of his groin at bends the others pass (a ridge at 55 degrees)
                            const bool  bigShape = seg == kBig || seg == kTent;
                            // (2.7.8g: every shape 15 sooner and the big ones 35 - the 55-degree pose was still faded 0%, and a flared one did
                            // the same - over a longer, softer ramp)
                            const float from = dw.hipFrom - (bigShape ? 35.0f : 15.0f);
                            const float want = dw.hipFade ? Smooth(std::clamp((bend - from) / 50.0f, 0.0f, 1.0f)) : 0.0f;
                            if (!test && now - s.hipLog > 15.0) {   // for tuning "Starts fading at a hip bend of"
                                s.hipLog = now;
                                const char* an = act->GetDisplayFullName();
                                logger::info("Anatomica bulge: {} hip bend {:.0f} deg, bottom of the bulge faded {:.0f}%", an ? an : "?", bend, want * 100.0f);
                            }
                            s.hipF += (want - s.hipF) * std::min(1.0f, dt / 0.3f);
                            const float hf = s.hipF;
                            if (hf > 0.001f) {
                                // 2.7.7y: the failsafe stronger - legs drawn right up (on his back, knees to his chest) the low bulges
                                // still pushed his folded groin skin out into a fat lip: the two lowest sections and heads almost gone,
                                // the third half, the lower belly's rise mostly gone
                                // (2.7.8f: tapered over four sections, so what is left joins the bulge further in smoothly - no step where the
                                // faded low end meets the full deep part)
                                if (seg >= 0) { bw[segAt(0)] *= 1.0f - hf; bw[segAt(1)] *= 1.0f - 0.85f * hf; bw[segAt(2)] *= 1.0f - 0.55f * hf; bw[segAt(3)] *= 1.0f - 0.25f * hf; }
                                if (head >= 0) { bw[headAt(0)] *= 1.0f - hf; bw[headAt(1)] *= 1.0f - 0.8f * hf; bw[headAt(2)] *= 1.0f - 0.45f * hf; bw[headAt(3)] *= 1.0f - 0.2f * hf; }
                                bw[kBelly] *= 1.0f - 0.85f * hf;
                                bw[kKnot1] *= 1.0f - 0.6f * hf;   // 2.6c: the low knot folds with it too
                            }
                        }
                        bulging = true;
                        {   // 2.5o: what SkyrimNet can say about it
                            std::lock_guard gl(g_gapeMx);
                            auto& b = g_bulgeNow[act->GetFormID()];
                            if (now - b.since > 30.0 && !b.on) { b.roundMax = 0.0f; b.roundDeep = false; }
                            b.on = true; b.shape = shape; b.reach = filled; b.roundMax = std::max(b.roundMax, filled);
                            b.deep = deepOk; b.roundDeep = b.roundDeep || (deepOk && filled > 6.2f);
                            b.amount = A; b.belly = bw[kBelly]; b.imprint = 0.0f; b.partner = partner ? partner->GetFormID() : 0; b.since = now;
                        }
                    }
                }
            }
            if (bulging) {
                s.bulgeLast = now, s.bulgeDil = std::max(s.bulgeDil, s.dil);
                std::copy(std::begin(bw), std::end(bw), std::begin(s.imp));   // 2.5 imprint: the shape as it last was
            }
            const float linger = (now - s.bulgeLast < 30.0) ? std::max(0.8f, dw.linger * (0.5f + Smooth(s.bulgeDil))) : 0.8f;
            if (!bulging && now - s.bulgeLast > 30.0) s.bulgeDil = 0.0f;
            if (!bulging && now - s.bulgeLast > 3.0) { s.grow = 0.0f; s.fillHold = 0.0f; }
            if (!bulging) {   // 2.5o: no longer showing (the round's most is kept a while for memories)
                std::lock_guard gl(g_gapeMx);
                if (auto it = g_bulgeNow.find(act->GetFormID()); it != g_bulgeNow.end()) {
                    it->second.on = false;
                    float im = 0.0f;
                    if (dw.imprint && dw.bulge > 0.0f) {
                        const float age = static_cast<float>(now - s.bulgeLast) / (60.0f * std::max(0.5f, dw.imprintMin));
                        im = age < 1.0f ? dw.imprintAmt * (1.0f - Smooth(age)) : 0.0f;
                    }
                    it->second.imprint = im;
                }
            }
            if (!bulging) s.bellyG = std::max(0.0f, s.bellyG - dt / std::max(2.0f, 2.0f * dw.bellyTime));   // settles slowly   // build-up starts again next time
            if (!bulging && !(tip.ok && partner) && dw.imprint && dw.bulge > 0.0f) {   // 2.5 imprint: a faint copy that fades over the minutes set
                const float age = static_cast<float>(now - s.bulgeLast) / (60.0f * std::max(0.5f, dw.imprintMin));
                const float k = age < 1.0f ? dw.imprintAmt * (1.0f - Smooth(age)) : 0.0f;
                for (int i = 0; i < kNB; ++i) bw[i] = s.imp[i] * k;
            }
            bw[kBelly] = std::max(bw[kBelly], OStrandsLink::Belly(act->GetFormID()));   // 2.6e: full of what OStrands put in him
            for (int i = 0; i < kNB; ++i) ease(s.bulge[i], bw[i], 0.08f, bulging ? 0.25f : linger);
            // (the first time each session it is always sent: a save made mid-scene keeps the morphs it had)
            auto send = [&](const char* morph, float v, float& sent) {
                if (sent < -50.0f || std::abs(v - sent) > 0.02f || (std::abs(v) < 1e-4f && std::abs(sent) > 1e-4f)) {
                    const std::string_view mv(morph);   // 2.7.4b: which family changed (the timing line)
                    ++g_chg[mv.starts_with("Anatomica Bulge") ? 0 : mv == "Anatomica Canal" ? 1 : mv == "Anatomica Pout" ? 2 : 3];
                    if (!SetMorph(act, morph, "AnatomicaDuring", v)) update = true;   // (2.7.5: a live shape needs no rebuild)
                    sent = v;
                }
            };
            lap.mark(Prof::Beast);
            // 2.6q: PPA leaves werewolves / Vampire Lords / werebears out of its scenes (it never tracks them as a performer),
            // so nothing opened him round one. Anatomica opens the hole itself (the Anatomica Gape shape on its own key): as
            // wide as his schlong is where it passes through the hole now - a knot or a thick base opens it further as it
            // goes in - and closing as he pulls out. The gape shape moves the four rim bones out 2 units per 1.0.
            {
                float want = 0.0f;
                RE::Actor* bo = partner ? partner : atMan;
                if (dw.beastGuide && c.ok && bo && Colossal::BeastForm(bo) != 0) {   // 2.6s: steer him in, for the next half second
                    std::lock_guard gl(g_guideMx);
                    Guide gd2{act->GetFormID(), now + 0.5, dw.beastGuideMax};
                    if (auto* br = bo->Get3D(false)) {   // his hole in the beast's own frame (the frame hook must not read our bones)
                        const RE::NiTransform inv = br->world.Invert();
                        gd2.hL = V(inv * c.h.ni());
                        // 2.6x: which way inside him: up towards his stomach (his Spine1, a little to the front), as PPA's canal
                        // runs - the canal axis read off his rim pointed down at his pelvis (the schlong was bent low in him)
                        V dir = c.a;
                        if (auto* sp = Node(act->Get3D(false), "NPC Spine1 [Spn1]")) {
                            const V target = V(sp->world.translate) + c.f * (-2.5f * c.sc);   // (f points out of his back)
                            const V d = target - c.h;
                            const float ld = Len(d);
                            if (ld > 3.0f * c.sc && Dot(d, c.a) > -0.2f * ld) dir = d * (1.0f / ld);
                        }
                        gd2.aL = V(inv.rotate * dir.ni());
                        gd2.sc = c.sc;
                    } else gd2.sc = 0.0f;
                    g_guide[bo->GetFormID()] = gd2;
                    g_guideN = static_cast<int>(g_guide.size());
                }
                const bool beast = bo && Colossal::BeastForm(bo) != 0;
                // 2.7.4 (Direct): anyone thicker than PPA opens him (PPA stops at its widest, the shaft then cut through
                // the rim) - the hole is opened the rest of the way to his real thickness where it passes the rim
                // 2.7.4b: measured, not guessed: his lip as it really is now (his canal mesh as posed - PPA's spread and our
                // own bones both in it) against the shaft where it passes the rim; the bones open him a little further while
                // the lip is tighter than the shaft, and give back while it is wider. PPA spreads the ring by scaling its
                // bones, which their positions don't show (the first 2.7.4 build added to it and opened him twice over).
                // 2.7.4d: side by side - right, up, left and down of his hole, each opened as far as the shaft reaches that way
                // (only the shaft itself: his balls and the rest of him near the slice are left out), so the hole takes the
                // shaft's own shape and place instead of one even ring (the even ring was read off the widest slice and went
                // into a wide oval round a narrower shaft)
                bool fitting = false;
                V fitRt{}, fitUp{};
                if (direct && g_perf.fitGirth && c.ok && bo && !beast) {
                    V up = Cross(c.a, c.x); const float lu = Len(up);
                    if (lu > 1e-4f) {
                        up = up * (1.0f / lu);
                        const V rt = Cross(up, c.a);
                        fitRt = rt; fitUp = up;
                        const auto sl = Fluid::SlicesAt(bo, c.h.ni(), c.a.ni(), rt.ni(), up.ni(), {0.4f * c.sc}, 4, 3.0f * c.sc);
                        const Fluid::RimRead rd = Fluid::RimEdge(act, c.h.ni(), c.a.ni(), rt.ni(), up.ni(), {0.4f * c.sc}, 4, 0.5f * c.sc, false);
                        if (!sl.empty() && sl[0].r > 0.0f && sl[0].r < 4.5f * c.sc) {
                            float widest = 0.0f, lipMax = 0.0f;
                            for (int k = 0; k < 4; ++k) {
                                if (!rd.has[0][k]) continue;
                                const float lip = rd.q[0][k] / c.sc;                                 // his lip that way now
                                const float target = std::max(0.0f, sl[0].q[k] / c.sc) * 1.05f;     // the shaft that way, a little room
                                const float err = std::clamp(target - lip, -1.5f, 1.5f);
                                const float cap = std::max(0.0f, (target - 0.25f) / 2.0f + 0.3f);  // (never past what that side needs from shut)
                                s.fit4[k] = std::clamp(s.fit4[k] + 0.5f * err * std::min(1.0f, dt / 0.3f), 0.0f, std::min(4.0f, cap));
                                widest = std::max(widest, target); lipMax = std::max(lipMax, lip);
                                fitting = true;
                                s.fitMax = std::max(s.fitMax, s.fit4[k]);
                            }
                            s.fitR = std::max(s.fitR, widest); s.fitPpa = std::max(s.fitPpa, lipMax);
                        }
                    }
                    if ((bo->GetFormID() != s.fitLogged || now - s.fitLogAt > 20.0) && s.fitMax > 0.0f) {
                        const char* an = act->GetDisplayFullName();
                        const char* bn = bo->GetDisplayFullName();
                        logger::info("Anatomica fit: {} round {} ({:08X}) - his shaft reaches up to {:.1f} from the hole's centre, his lip up to {:.1f}; "
                                     "the bones opened a side up to {:.2f} more (now right {:.2f} up {:.2f} left {:.2f} down {:.2f})", an ? an : "?", bn ? bn : "?",
                                     bo->GetFormID(), s.fitR, s.fitPpa, s.fitMax, s.fit4[0], s.fit4[1], s.fit4[2], s.fit4[3]);
                        s.fitLogged = bo->GetFormID(); s.fitLogAt = now; s.fitMax = 0.0f; s.fitR = 0.0f; s.fitPpa = 0.0f;
                    }
                }
                if (!fitting) for (auto& f : s.fit4) f = std::max(0.0f, f - dt / 0.5f);   // out of him: give it back
                if (direct) Wink::SetDirectFit(act, fitRt.ni(), fitUp.ni(), s.fit4);
                if (dw.beastOpen && c.ok && beast) {
                    float r = Fluid::GirthAt(bo, (c.h + c.a * (0.4f * c.sc)).ni(), c.a.ni());
                    bool guess = false;
                    if (r > 4.5f * c.sc) r = -1.0f;   // 2.6s: a slice across him at a slant (he was off to the side) reads far too thick
                    if (r < 0.0f && partner) { r = 2.5f * c.sc; guess = true; }   // his mesh can't be read: a werewolf's usual thickness
                    if (r > 0.0f) {
                        constexpr float kRest = 0.5f;   // the closed hole's own radius (mesh units)
                        want = std::clamp((r / c.sc * dw.beastFit - kRest) / 2.0f, 0.0f, 4.0f);   // 2.6r: up to 300% fit
                        s.beastMax = std::max(s.beastMax, want);
                        s.beastR = std::max(s.beastR, r / c.sc);
                        s.beastGuess = guess;
                    }
                    if (bo->GetFormID() != s.beastLogged || now - s.beastLogAt > 20.0) {
                        if (s.beastMax > 0.0f) {
                            const char* an = act->GetDisplayFullName();
                            const char* bn = bo->GetDisplayFullName();
                            logger::info("Anatomica beast open: {} round {} ({:08X}) - PPA leaves him out, so Anatomica opens the hole: "
                                         "schlong up to {:.1f} units across at the hole{}, opened up to {:.2f} (fit {:.0f}%)",
                                         an ? an : "?", bn ? bn : "?", bo->GetFormID(), s.beastR * 2.0f,
                                         s.beastGuess ? " (his mesh could not be read: a usual werewolf size)" : "", s.beastMax, dw.beastFit * 100.0f);
                            s.beastLogged = bo->GetFormID(); s.beastLogAt = now; s.beastMax = 0.0f; s.beastR = 0.0f;
                        }
                    }
                }
                ease(s.beastHole, want, 0.15f, want > 0.0f ? 0.3f : 0.5f);   // opens on the push, closes on the pull-out
                if (s.beastHole < 0.005f && want == 0.0f) s.beastHole = 0.0f;
            }
            lap.mark(Prof::Send);
            if (direct) {   // 2.7.4: the opening (after sex, round a beast, round a thick one) and the pout on the rim bones
                if (s.holeSent != 0.0f) send("Anatomica Gape", 0.0f, s.holeSent);
                // 2.7.5: with live shapes the rim drawn out is its own shape again (written live, no rebuilds) - on the bones it
                // moved the whole ring stiffly and made a heart shape
                const bool livePout = Live::Has(act);
                if (livePout) send("Anatomica Pout", s.ringPos, s.poutSent);
                else if (s.poutSent != 0.0f) send("Anatomica Pout", 0.0f, s.poutSent);
                if (g + s.beastHole > 0.002f || std::abs(s.ringPos) > 0.002f || gd > 0.01f || applied > 0.002f ||
                    s.fit4[0] + s.fit4[1] + s.fit4[2] + s.fit4[3] > 0.002f)
                    Wink::SetDirect(act, g + s.beastHole, livePout ? 0.0f : s.ringPos, gd);
            } else {
                send("Anatomica Gape", s.beastHole, s.holeSent);   // 0 unless a beast form is in him (2.4 test builds used it for every man)
                send("Anatomica Pout", s.ringPos, s.poutSent);
            }
            send("Anatomica Canal", s.canal, s.canalSent);
            {   // 2.7.4b: the belly bulge goes on the body a few times a second at most, and only when it has visibly changed
                // (it was every tick - most of the body rebuilds in a scene); going flat is always sent at once
                float dmax = 0.0f; bool anyOn = false, anySent = false;
                for (int i = 0; i < kNB; ++i) {
                    const float was = s.bulgeSent[i] < -50.0f ? 0.0f : s.bulgeSent[i];
                    dmax = std::max(dmax, std::abs(s.bulge[i] - was));
                    if (s.bulge[i] > 1e-4f) anyOn = true;
                    if (was > 1e-4f) anySent = true;
                }
                const int rate = Live::HasBulge(act) ? 12 : std::clamp(g_perf.bulgeRate, 1, 12);   // (2.7.5: live - every update, it costs nothing)
                const double gap = rate >= 12 ? 0.0 : 1.0 / static_cast<double>(rate);   // 12 = every update (no limit)
                const bool flat = !anyOn && anySent;
                if (flat || (now - s.bulgeSentAt >= gap - 0.01 && dmax > (rate >= 12 ? 0.02f : 0.04f))) {
                    for (int i = 0; i < kNB; ++i) {
                        if (flat) s.bulge[i] = 0.0f;
                        send(BulgeNames()[i].c_str(), s.bulge[i], s.bulgeSent[i]);
                    }
                    s.bulgeSentAt = now;
                }
            }
            { std::lock_guard gl(g_gapeMx); g_during[act->GetFormID()] = {tip.ok ? tip.depth : -100.0f, s.canal, s.ringPos, -1.0f, s.held}; }
        }
        lap.mark(Prof::Busy);
        {   // 2.7.2: anything going on with him (the tick keeps him on the fast tick while there is)
            bool busy = partner || atEntrance || s.inScene || update || s.dil > 0.0f || s.donut > 0.0f || s.canal > 0.001f ||
                        std::abs(s.ringPos) > 0.001f || s.beastHole > 0.0f || now < s.testBulge;
            for (float b : s.bulge) if (b > 0.001f) { busy = true; break; }
            if (busy) s.busyAt = now;
        }
        if (update) Rebuild(act, partner != nullptr || atEntrance || s.inScene);
    }

    // ---- RaceMenu node overrides
    struct SetV : SKEE::IOverrideInterface::SetVariant {
        Type t = Type::None; std::int32_t i = 0; float f = 0.0f; std::string s;
        Type GetType() override { return t; }
        std::int32_t Int() override { return i; }
        float Float() override { return f; }
        const char* String() override { return s.c_str(); }
    };
    struct GetV : SKEE::IOverrideInterface::GetVariant {
        std::string s; std::int32_t i = 0; float f = 0.0f; bool got = false;
        void Int(const std::int32_t v) override { i = v; got = true; }
        void Float(const float v) override { f = v; got = true; }
        void String(const char* v) override { s = v ? v : ""; got = true; }
        void Bool(const bool) override {}
        void TextureSet(const RE::BGSTextureSet*) override {}
    };
    std::uint8_t Idx(int key, int index) { return (key == 9 || key == 6) ? static_cast<std::uint8_t>(std::clamp(index, 0, 254)) : 255; }
    void Put(RE::Actor* a, const char* node, int key, int index, SetV& v, bool persist) {
        const auto ix = Idx(key, index);
        if (persist) g_ovr->AddNodeOverride(a, false, node, static_cast<std::uint16_t>(key), ix, v);
        g_ovr->SetNodeProperty(a, false, node, static_cast<std::uint16_t>(key), ix, v, false);
    }
    void PutStr(RE::Actor* a, const char* node, int key, int index, const std::string& str, bool persist = true) { SetV v; v.t = SetV::Type::String; v.s = str; Put(a, node, key, index, v, persist); }
    void PutInt(RE::Actor* a, const char* node, int key, std::int32_t x, bool persist = true) { SetV v; v.t = SetV::Type::Int; v.i = x; Put(a, node, key, -1, v, persist); }
    void PutFloat(RE::Actor* a, const char* node, int key, float x, bool persist = true) { SetV v; v.t = SetV::Type::Float; v.f = x; Put(a, node, key, -1, v, persist); }
    void Remove(RE::Actor* a, const char* node, int key, int index) { g_ovr->RemoveNodeOverride(a, false, node, static_cast<std::uint16_t>(key), Idx(key, index)); }
    std::string GetStr(RE::Actor* a, const char* node, int key, int index) { GetV v; g_ovr->GetNodeOverride(a, false, node, static_cast<std::uint16_t>(key), Idx(key, index), v); return v.s; }
    float GetFloat(RE::Actor* a, const char* node, int key) { GetV v; g_ovr->GetNodeOverride(a, false, node, static_cast<std::uint16_t>(key), Idx(key, -1), v); return v.f; }

    constexpr const char* kBlendBase = "textures\\actors\\character\\male\\Anatomica\\colours\\anatomica_blend_base.dds";
    constexpr const char* kBlendOrig = "Actors\\Character\\Overlays\\Anatomica\\anatomica_blend.dds";

    std::string TintedRing(int rgb);   // (below)
    std::string Lower(std::string x);   // (below)
    // 2.7.4: the game draws no tint on these body paints (RaceMenu's tint override, key 7, leaves the white base white),
    // so a colour goes into the ring's texture instead - the same coloured copies the older-RaceMenu path uses.
    // swap 1 = his colour as it is (on the white base); swap 0 = his colour over the installed pink ring.
    // "" = not ready yet (being made) or it cannot be made: the caller keeps what he has.
    std::string BakedRing(int col, int swap) {
        if (col < 0) return {};
        int r = (col >> 16) & 255, g = (col >> 8) & 255, b = col & 255;
        if (swap != 1) { r = r * 239 / 255; g = g * 166 / 255; b = b * 173 / 255; }   // the installed ring's own pink, tinted
        const std::string tt = TintedRing((r << 16) | (g << 8) | b);
        if (tt.empty() || tt[0] == '\x01') return {};
        return tt;
    }
    // the RaceMenu body paint slot that holds Anatomica's ring: tint it, put it back, or add one
    void BlendOne(RE::Actor* a, int col, int swap, int add) {
        if (!g_ovl) return;
        if (add >= 0 && !g_ovl->HasOverlays(a)) g_ovl->AddOverlays(a, true);
        const std::uint32_t n = g_vOvl >= 2 ? g_ovl->GetOverlayCount(SKEE::IOverlayInterface::OverlayType::Normal, SKEE::IOverlayInterface::OverlayLocation::Body) : 6;
        int found = -1, freeSlot = -1;
        std::string cur;
        for (std::uint32_t i = 0; i < n && i < 64; ++i) {
            const std::string node = std::format("Body [Ovl{}]", i);
            const std::string tex = GetStr(a, node.c_str(), 9, 0);
            if (tex.find("anatomica_blend") != std::string::npos) { found = static_cast<int>(i); cur = tex; break; }
            if (freeSlot < 0 && (tex.empty() || tex.find("default.dds") != std::string::npos)) freeSlot = static_cast<int>(i);
        }
        if (found < 0) {   // no ring on him: add one in a free slot (NPC ring option)
            if (add < 0 || freeSlot < 0) return;
            const std::string baked = BakedRing(add, 1);   // 2.7.4
            if (baked.empty()) return;   // its colour is still being made: added on a later pass
            const std::string node = std::format("Body [Ovl{}]", freeSlot);
            PutStr(a, node.c_str(), 9, 0, baked);
            PutInt(a, node.c_str(), 7, 0xFFFFFF);
            PutFloat(a, node.c_str(), 8, 0.999f);   // 0.999 = a ring Anatomica added
            return;
        }
        const std::string node = std::format("Body [Ovl{}]", found);
        if (col == -4) {   // re-roll: a ring we added comes off; his own paint goes back to the installed look
            const float fa = GetFloat(a, node.c_str(), 8);
            if (fa > 0.9985f && fa < 0.9995f) {
                Remove(a, node.c_str(), 9, 0); Remove(a, node.c_str(), 7, -1); Remove(a, node.c_str(), 8, -1);
                return;
            }
            col = -1;
        }
        const bool isBase = cur.find("blend_base") != std::string::npos || cur.find("blend_tint_") != std::string::npos;   // 2.7.4: or a coloured copy
        if (col == -3) { if (!isBase) return; col = -1; }
        if (col < 0) {
            if (isBase) PutStr(a, node.c_str(), 9, 0, kBlendOrig);
            PutInt(a, node.c_str(), 7, 0xFFFFFF);
            return;
        }
        // 2.7.4: the colour in the texture (a tint on the white base drew a white ring); nothing changes while it is made
        const std::string baked = BakedRing(col, swap);
        if (baked.empty()) return;
        static std::unordered_map<RE::FormID, std::string> sent;   // put on once a session too (the file may have been made again since)
        auto& last = sent[a->GetFormID()];
        if (last != baked || Lower(cur).find(Lower(baked).substr(9)) == std::string::npos) { PutStr(a, node.c_str(), 9, 0, baked); last = baked; }
        PutInt(a, node.c_str(), 7, 0xFFFFFF);
    }

    void CumOverlayOne(RE::Actor* a, int level, int col, float alpha);   // (below: it needs the paint-slot helpers)

    // the inside (the canal, 3BA_Anus): its own colour texture (Colours page > Inside colour) and "always moist inside".
    // With RaceMenu's C++ override interface straight on it, else through NiOverride's Papyrus functions (older RaceMenu).
    struct InnerSent { std::string path = "\x02"; float moist = -1.0f; };
    std::unordered_map<RE::FormID, InnerSent> g_innerSent;
    void PapyrusNode(RE::Actor* a, const char* node, int key, int index, const std::string* str, float f, bool remove) {
        auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
        if (!vm) return;
        RE::TESObjectREFR* ref = a;
        RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
        if (remove) {
            auto* args = RE::MakeFunctionArguments(std::move(ref), false, RE::BSFixedString(node), static_cast<std::int32_t>(key), static_cast<std::int32_t>(index));
            vm->DispatchStaticCall("NiOverride", "RemoveNodeOverride", args, cb);
        } else if (str) {
            auto* args = RE::MakeFunctionArguments(std::move(ref), false, RE::BSFixedString(node), static_cast<std::int32_t>(key), static_cast<std::int32_t>(index), RE::BSFixedString(*str), true);
            vm->DispatchStaticCall("NiOverride", "AddNodeOverrideString", args, cb);
        } else {
            auto* args = RE::MakeFunctionArguments(std::move(ref), false, RE::BSFixedString(node), static_cast<std::int32_t>(key), static_cast<std::int32_t>(index), std::move(f), true);
            vm->DispatchStaticCall("NiOverride", "AddNodeOverrideFloat", args, cb);
        }
    }
    void InnerOne(RE::Actor* a) {
        auto* root = a->Get3D(false);
        if (!root || !Node(root, "3BA_Anus")) return;
        const auto* npc = a->GetActorBase();
        if (!npc || npc->GetSex() != RE::SEX::kMale) return;
        auto& st = g_innerSent[a->GetFormID()];
        const std::string in = Colour::InnerPath(a);
        if (in != "\x01" && in != st.path) {   // "\x01" = his new one is being made: keep what he has
            constexpr const char* kInstalledInner = "textures\\actors\\character\\male\\Anatomica\\anatomica.dds";
            if (g_ovr) {
                const std::string cur = GetStr(a, "3BA_Anus", 9, 0);
                if (in.empty()) {
                    if (!cur.empty()) { PutStr(a, "3BA_Anus", 9, 0, kInstalledInner, false); Remove(a, "3BA_Anus", 9, 0); }
                } else if (in != cur) PutStr(a, "3BA_Anus", 9, 0, in);
            } else if (in.empty()) {
                if (st.path != "\x02") { const std::string inst = kInstalledInner; PapyrusNode(a, "3BA_Anus", 9, 0, &inst, 0.0f, false); }
                PapyrusNode(a, "3BA_Anus", 9, 0, nullptr, 0.0f, true);
            } else {
                PapyrusNode(a, "3BA_Anus", 9, 0, &in, 0.0f, false);
            }
            if (!in.empty()) logger::info("Anatomica inside colour: {} ({:08X}) -> {}", a->GetName(), a->GetFormID(), in);
            st.path = in;
        }
        const float m = Colour::InnerMoist();
        if (std::abs(m - st.moist) > 0.005f) {
            const float gl = 30.0f + 170.0f * m, sp = 3.0f + 5.0f * m;   // the installed inside: glossiness 30, specular 3
            if (m > 0.001f) {
                if (g_ovr) { PutFloat(a, "3BA_Anus", 2, gl); PutFloat(a, "3BA_Anus", 3, sp); }
                else { PapyrusNode(a, "3BA_Anus", 2, -1, nullptr, gl, false); PapyrusNode(a, "3BA_Anus", 3, -1, nullptr, sp, false); }
            } else if (st.moist > 0.001f) {
                if (g_ovr) {
                    PutFloat(a, "3BA_Anus", 2, 30.0f, false); PutFloat(a, "3BA_Anus", 3, 3.0f, false);
                    Remove(a, "3BA_Anus", 2, -1); Remove(a, "3BA_Anus", 3, -1);
                } else {
                    PapyrusNode(a, "3BA_Anus", 2, -1, nullptr, 30.0f, false); PapyrusNode(a, "3BA_Anus", 3, -1, nullptr, 3.0f, false);
                    PapyrusNode(a, "3BA_Anus", 2, -1, nullptr, 0.0f, true); PapyrusNode(a, "3BA_Anus", 3, -1, nullptr, 0.0f, true);
                }
            }
            st.moist = m;
        }
    }

    // after-sex swelling as a raised ring (After sex page, "Ring-shaped"): Anatomica Ring under its own key
    std::unordered_map<RE::FormID, float> g_ringSwell;
    void RingSwellOne(RE::Actor* a) {
        if (!g_morph || !a) return;
        const auto* npc = a->GetActorBase();
        if (!npc || npc->GetSex() != RE::SEX::kMale) return;
        const float v = Colour::SwellRingNow(a);
        auto it = g_ringSwell.find(a->GetFormID());
        const float was = it == g_ringSwell.end() ? -1.0f : it->second;
        if (was >= 0.0f && std::abs(v - was) < 0.01f) return;   // (the first time each session it is always sent)
        // 2.7.7n: a live shape now (RaceMenu still keeps its value with the save) - it changed every ~9 s through a scene and each
        // change rebuilt his whole body
        if (!SetMorph(a, "Anatomica Ring", "AnatomicaSwell", v)) Rebuild(a, false);
        g_ringSwell[a->GetFormID()] = v;
    }

    // what the script's ColourOne did, for one man
    void ColourOne(RE::Actor* a, const std::vector<std::int32_t>* pre = nullptr) {
        auto* root = a->Get3D(false);
        if (!root || !NodeC(root, "3BA_AnusRim")) return;
        const auto* npc = a->GetActorBase();
        if (!npc || npc->GetSex() != RE::SEX::kMale) return;
        const std::vector<std::int32_t> v = pre ? *pre : Colour::LookNow(a);
        if (v.size() < 6) return;
        bool model = false;
        // texture of the rim
        if (v[0] == -1) Remove(a, "3BA_AnusRim", 9, 0);
        else if (v[0] == 0) {
            const std::string w = Colour::ColourPath(a);
            if (!w.empty() && w != GetStr(a, "3BA_AnusRim", 9, 0)) PutStr(a, "3BA_AnusRim", 9, 0, w);
        }
        // anus tint
        if (v[1] == -1) Remove(a, "3BA_AnusRim", 7, -1);
        else if (v[1] >= 0) PutInt(a, "3BA_AnusRim", 7, v[1]);
        // the old wet gloss (Fluid does the gloss now): clear what an older version left
        if (v[4] == -1) for (const char* nd : {"3BA_AnusRim", "3BA_Anus"}) { Remove(a, nd, 2, -1); Remove(a, nd, 3, -1); }
        InnerOne(a);   // the inside: its own colour texture, "always moist"

        if (v.size() > 9) {
            if (v[7] != -2 && g_morph) {
                const float f = static_cast<float>(v[7]) / 1000.0f;
                if (std::abs(GetMorph(a, "Anatomica Swell", K) - f) > 0.001f) { SetMorph(a, "Anatomica Swell", K, f); model = true; }
            }
            if (v[8] == -1) for (auto& nm : Colour::SchlongShapeNames(a)) { Remove(a, nm.c_str(), 2, -1); Remove(a, nm.c_str(), 3, -1); }
        }
        // lasting looseness: healed over game days
        if (g_morph) {
            const float lv = GetMorph(a, "Anatomica Gape", "AnatomicaLoose");
            const float lt = GetMorph(a, "AGLooseT", K);
            const float gt = RE::Calendar::GetSingleton() ? RE::Calendar::GetSingleton()->GetCurrentGameTime() : 0.0f;
            const float days = (lt > 0.0f && lt <= gt) ? gt - lt : 0.0f;
            const float nl = Colour::LooseNow(a, lv, days);
            if (std::abs(nl - lv) > 0.002f) { SetMorph(a, "Anatomica Gape", "AnatomicaLoose", nl); model = true; }
            if (nl > 0.0f && gt - lt > 0.04f) SetMorph(a, "AGLooseT", K, gt);
        }
        if (model) Rebuild(a, false);
        // RaceMenu skin-blend ring
        if (v[2] != -2) BlendOne(a, v[2], v[3], v.size() > 6 ? v[6] : -1);
    }

    // ---- the skin-blend ring, straight on the RaceMenu overlay's material (for RaceMenu versions whose override
    // interface we can't use). Not stored anywhere: it is checked again every colour pass and put back if the game
    // rebuilt him.
    constexpr const char* kRingOrigTex = "textures\\actors\\character\\Overlays\\Anatomica\\anatomica_blend.dds";
    std::string Lower(std::string x) { for (auto& ch : x) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); return x; }
    RE::BSLightingShaderMaterialBase* MatOf(RE::BSGeometry* geo) {
        auto* lsp = geo ? geo->lightingShaderProp_cast() : nullptr;
        return lsp ? static_cast<RE::BSLightingShaderMaterialBase*>(lsp->material) : nullptr;
    }
    std::string DiffuseOf(RE::BSGeometry* geo) {
        auto* m = MatOf(geo);
        const char* p = (m && m->textureSet) ? m->textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse) : nullptr;
        return p ? Lower(p) : std::string{};
    }
    bool IsTint(RE::BSLightingShaderMaterialBase* m) {
        return m && (m->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGenRGBTint || m->GetFeature() == RE::BSShaderMaterial::Feature::kHairTint);
    }
    // The ring's own texture, coloured in the file: the game does not draw a tint on these paint overlays (a white ring
    // although the material says reddish-brown), so the colour goes into the texture instead. The texture is DXT5:
    // every 4x4 block keeps two colours and blends between them, so scaling those two colours colours the whole block
    // (alpha untouched, mipmaps included) - same size, same detail, written once per colour.
    // Made in the background (Maker.cpp), straight at the chosen size: only the mip levels that are kept are read and
    // coloured (1024 = the base's 2nd level onward). Returns the path, kRingPending while it is being made, "" if it
    // cannot be made (the ring keeps the tint).
    constexpr const char* kRingPending = "\x01pending";
    bool MakeRing(int r, int gg, int b, int drop, bool strong, const std::filesystem::path& out, const std::string& tex) {
        std::ifstream in("Data/textures/actors/character/male/Anatomica/colours/anatomica_blend_base.dds", std::ios::binary);
        std::uint8_t hdr[128]{};
        if (!in.read(reinterpret_cast<char*>(hdr), 128) || std::memcmp(hdr, "DDS ", 4) != 0 || std::memcmp(hdr + 84, "DXT5", 4) != 0) {
            logger::info("Anatomica: the ring texture could not be read as a loose DXT5 file - the ring keeps the tint");
            return false;
        }
        std::uint32_t h = 0, w = 0, mips = 1;
        std::memcpy(&h, hdr + 12, 4); std::memcpy(&w, hdr + 16, 4); std::memcpy(&mips, hdr + 28, 4);
        mips = std::max(1u, mips);
        std::uint64_t skip = 0;
        for (int l = 0; l < drop && mips > 1; ++l) {   // the bigger levels: not read at all
            skip += static_cast<std::uint64_t>(std::max(1u, (w + 3) / 4)) * std::max(1u, (h + 3) / 4) * 16;
            w = std::max(1u, w / 2); h = std::max(1u, h / 2); --mips;
        }
        in.seekg(static_cast<std::streamoff>(128 + skip));
        std::vector<std::uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (d.size() < 16) return false;
        const float k[3] = {r / 255.0f, gg / 255.0f, b / 255.0f};
        auto tint = [&](std::uint8_t* p) {
            std::uint16_t c; std::memcpy(&c, p, 2);
            const int r5 = static_cast<int>(std::lround(((c >> 11) & 31) * k[0]));
            const int g6 = static_cast<int>(std::lround(((c >> 5) & 63) * k[1]));
            const int b5 = static_cast<int>(std::lround((c & 31) * k[2]));
            c = static_cast<std::uint16_t>((std::clamp(r5, 0, 31) << 11) | (std::clamp(g6, 0, 63) << 5) | std::clamp(b5, 0, 31));
            std::memcpy(p, &c, 2);
        };
        for (size_t o = 0; o + 16 <= d.size(); o += 16) { tint(&d[o + 8]); tint(&d[o + 10]); }   // colour half of each block
        if (strong)   // "Stronger skin-blend ring": the two alpha end values of each block doubled (the block keeps its mode)
            for (size_t o = 0; o + 16 <= d.size(); o += 16) {
                const int a0 = d[o], a1 = d[o + 1];
                int n0 = std::min(255, a0 * 2), n1 = std::min(255, a1 * 2);
                if (a0 > a1 && n0 <= n1) n1 = n0 - 1;   // 8-value blocks must stay a0 > a1
                d[o] = static_cast<std::uint8_t>(n0); d[o + 1] = static_cast<std::uint8_t>(std::max(0, n1));
            }
        const std::uint32_t lin = std::max(1u, (w + 3) / 4) * std::max(1u, (h + 3) / 4) * 16;
        std::memcpy(hdr + 12, &h, 4); std::memcpy(hdr + 16, &w, 4); std::memcpy(hdr + 20, &lin, 4); std::memcpy(hdr + 28, &mips, 4);
        std::error_code ec;
        std::filesystem::create_directories(out.parent_path(), ec);
        const auto tmp = std::filesystem::path(out).concat(".tmp");   // whole file or nothing: the game never sees half of one
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f || !f.write(reinterpret_cast<const char*>(hdr), 128) || !f.write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()))) return false;
        }
        std::filesystem::rename(tmp, out, ec);
        if (ec) return false;
        logger::info("Anatomica: made {}", tex);
        return true;
    }
    std::string TintedRing(int rgb) {
        auto q = [](int c) { return std::clamp((c + 4) / 8 * 8, 0, 255); };
        const int r = q((rgb >> 16) & 255), gg = q((rgb >> 8) & 255), b = q(rgb & 255);
        const int key = (r << 16) | (gg << 8) | b;
        const int drop = std::clamp(Colour::RingTexLevel(), 0, 2);   // smaller copies: the ring is a soft fade
        const bool strong = Colour::RingStrong();
        const std::string name = std::format("anatomica_blend_tint_{:06X}_{}{}.dds", key, 2048 >> drop, strong ? "_x2" : "");
        const std::filesystem::path out = std::filesystem::path("Data/textures/actors/character/male/Anatomica/gen") / name;
        const std::string tex = std::string("textures\\actors\\character\\male\\Anatomica\\gen\\") + name;
        switch (Maker::Of(tex)) {
            case Maker::State::done: return tex;
            case Maker::State::busy: return kRingPending;
            case Maker::State::failed: return {};
            default: break;
        }
        std::error_code ec;
        if (std::filesystem::exists(out, ec)) { Maker::MarkDone(tex); return tex; }
        Maker::Queue(tex, [r, gg, b, drop, strong, out, tex]() { return MakeRing(r, gg, b, drop, strong, out, tex); });
        return kRingPending;
    }
    bool IsTintedRing(const std::string& diffuse) { return diffuse.find("blend_tint_") != std::string::npos; }

    // tex: "" = keep; rgb < 0 = keep the tint; alpha < 0 = keep
    void RingLook(RE::BSGeometry* geo, const char* tex, int rgb, float alpha) {
        auto* lsp = geo ? geo->lightingShaderProp_cast() : nullptr;
        auto* mat = MatOf(geo);
        if (!lsp || !mat) return;
        const bool texChange = tex && *tex && DiffuseOf(geo).find(Lower(tex).substr(9)) == std::string::npos;
        const bool needTint = rgb >= 0 && !IsTint(mat);
        if (texChange || needTint) {
            RE::BSLightingShaderMaterialBase* nm = needTint ? RE::BSLightingShaderMaterialBase::CreateMaterial<RE::BSLightingShaderMaterialFacegenTint>()
                                                            : static_cast<RE::BSLightingShaderMaterialBase*>(mat->Create());
            if (!nm) return;
            nm->CopyMembers(mat);
            if (texChange) {
                if (auto* ts = RE::BSShaderTextureSet::Create()) {
                    for (std::uint32_t i = 0; i < RE::BSTextureSet::Texture::kTotal; ++i) {
                        const char* pth = mat->textureSet ? mat->textureSet->GetTexturePath(static_cast<RE::BSTextureSet::Texture>(i)) : nullptr;
                        if (pth && *pth) ts->SetTexturePath(static_cast<RE::BSTextureSet::Texture>(i), pth);
                    }
                    ts->SetTexturePath(RE::BSTextureSet::Texture::kDiffuse, tex);
                    nm->ClearTextures();
                    nm->OnLoadTextureSet(0, ts);
                }
            }
            if (needTint) {   // what RaceMenu does for a tinted paint: a face-tint material
                lsp->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kFace, false);
                lsp->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kFaceGenRGBTint, true);
            }
            lsp->SetMaterial(nm, true);
            lsp->SetupGeometry(geo);
            lsp->FinishSetupGeometry(geo);
            nm->~BSLightingShaderMaterialBase();
            RE::free(nm);
            mat = MatOf(geo);
        }
        if (rgb >= 0 && IsTint(mat)) {
            auto* t = static_cast<RE::BSLightingShaderMaterialFacegenTint*>(mat);
            t->tintColor.red = ((rgb >> 16) & 255) / 255.0f;
            t->tintColor.green = ((rgb >> 8) & 255) / 255.0f;
            t->tintColor.blue = (rgb & 255) / 255.0f;
        }
        if (alpha >= 0.0f && mat && std::abs(mat->materialAlpha - alpha) > 0.01f) lsp->SetMaterialAlpha(alpha);
    }
    std::unordered_map<RE::FormID, double> g_askedOverlays;
    void AskOverlays(RE::Actor* a) {   // NPCs only get RaceMenu's paint slots when something asks for them
        auto& t = g_askedOverlays[a->GetFormID()];
        if (t > 0.0 && Now() - t < 60.0) return;
        t = Now();
        if (g_ovl) { g_ovl->AddOverlays(a, true); return; }   // 2.7.4: straight through RaceMenu's interface (no Papyrus)
        auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
        if (!vm) return;
        RE::TESObjectREFR* ref = a;
        auto* args = RE::MakeFunctionArguments(std::move(ref));
        RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
        vm->DispatchStaticCall("NiOverride", "AddOverlays", args, cb);
    }
    // what we last put on each man's ring: nothing is touched again until the colour he should have changes, or the
    // game rebuilds his body / RaceMenu re-applies its paint (the ring's material is then a different one)
    struct RingDone { RE::NiAVObject* root = nullptr; RE::NiPointer<RE::BSGeometry> geo;   // held: a redress can rebuild the overlays
                      RE::BSShaderMaterial* mat = nullptr; int col = -9, swap = -9, add = -9; int tex = -1; };   // tex: size / strength settings
    std::unordered_map<RE::FormID, RingDone> g_ringDone;
    std::unordered_map<RE::FormID, std::string> g_ringLog;
    // one line in the log whenever what we find / do on a man's ring changes (to see why a ring stays white)
    void RingReport(RE::Actor* a, const char* what, RE::BSGeometry* geo, const Colour::RingWant& w) {
        std::string line = std::format("ring on {} ({:08X}): {} | wanted colour {} swap {} add {}", a->GetName(), a->GetFormID(), what,
                                       w.col >= 0 ? std::format("{:06X}", w.col) : std::string("none (his own paint)"), w.swap, w.add);
        if (geo) {
            auto* m = MatOf(geo);
            line += std::format(" | {} texture {} | {}", geo->name.c_str() ? geo->name.c_str() : "?", DiffuseOf(geo), IsTint(m) ? "tint material" : "plain material");
            if (IsTint(m) && m->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGenRGBTint) {
                auto* t = static_cast<RE::BSLightingShaderMaterialFacegenTint*>(m);
                line += std::format(" {:.2f} {:.2f} {:.2f}", t->tintColor.red, t->tintColor.green, t->tintColor.blue);
            }
            if (auto* lsp = geo->lightingShaderProp_cast()) line += std::format(" alpha {:.2f}", m ? m->materialAlpha : -1.0f), (void)lsp;
        }
        auto& last = g_ringLog[a->GetFormID()];
        if (last == line) return;
        last = line;
        logger::info("Anatomica {}", line);
    }
    // 2.6i: cum on his skin round the anus, as a RaceMenu body paint whose texture path has "cumoverlays" in it, so other
    // mods that look for cum overlays (DDF's cum conditions, cum-overlay mods) see it. level 0 = take it off.
    // 2.6j: with RaceMenu's override interface (v2+) it is kept with the save; otherwise (older RaceMenu, as on Nick's game)
    // it goes straight on the paint slot in the 3D, the way the ring does - redone every few seconds in case the body is rebuilt.
    void CumOverlayOne(RE::Actor* a, int level, int col, float alpha) {
        (void)col;   // (the game does not draw a tint on these paints; the texture is cream white)
        if (!a) return;
        static const char* kTex[3] = {"textures\\actors\\character\\overlays\\default.dds",
                                      "textures\\actors\\character\\male\\Anatomica\\cumoverlays\\anatomica_anal_1.dds",
                                      "textures\\actors\\character\\male\\Anatomica\\cumoverlays\\anatomica_anal_2.dds"};
        level = std::clamp(level, 0, 2);
        alpha = std::clamp(alpha, 0.05f, 1.0f);
        if (g_ovr && g_ovl) {
            if (level > 0 && !g_ovl->HasOverlays(a)) g_ovl->AddOverlays(a, true);
            const std::uint32_t n = g_vOvl >= 2 ? g_ovl->GetOverlayCount(SKEE::IOverlayInterface::OverlayType::Normal, SKEE::IOverlayInterface::OverlayLocation::Body) : 6;
            int found = -1, freeSlot = -1;
            for (std::uint32_t i = 0; i < n && i < 64; ++i) {
                const std::string node = std::format("Body [Ovl{}]", i);
                const std::string tex = Lower(GetStr(a, node.c_str(), 9, 0));
                if (tex.find("anatomica\\cumoverlays") != std::string::npos) { found = static_cast<int>(i); break; }
                if (freeSlot < 0 && (tex.empty() || tex.find("default.dds") != std::string::npos)) freeSlot = static_cast<int>(i);
            }
            if (level <= 0) {
                if (found < 0) return;
                const std::string node = std::format("Body [Ovl{}]", found);
                Remove(a, node.c_str(), 9, 0); Remove(a, node.c_str(), 8, -1);
                PutStr(a, node.c_str(), 9, 0, kTex[0], false); PutFloat(a, node.c_str(), 8, 0.0f, false);
                return;
            }
            const int slot = found >= 0 ? found : freeSlot;
            if (slot < 0) return;
            const std::string node = std::format("Body [Ovl{}]", slot);
            PutStr(a, node.c_str(), 9, 0, kTex[level]);
            PutFloat(a, node.c_str(), 8, alpha);
            return;
        }
        auto* root = a->Get3D(false);
        if (!root) return;
        RE::BSGeometry* ours = nullptr;
        RE::BSGeometry* freeSlot = nullptr;
        bool any = false;
        for (int i = 0; i < 32; ++i) {
            auto* o = Node(root, std::format("Body [Ovl{}]", i).c_str());
            auto* geo = o ? o->AsGeometry() : nullptr;
            if (!geo) continue;
            any = true;
            const std::string d = DiffuseOf(geo);
            if (d.find("anatomica\\cumoverlays") != std::string::npos) { ours = geo; break; }
            if (!freeSlot && (d.empty() || d.find("default.dds") != std::string::npos)) freeSlot = geo;
        }
        if (level <= 0) {
            if (ours) RingLook(ours, kTex[0], -1, 0.0f);
            return;
        }
        if (!ours && !any) { AskOverlays(a); return; }   // no paint slots yet: RaceMenu adds them, next pass puts it on
        RE::BSGeometry* geo = ours ? ours : freeSlot;
        if (geo) RingLook(geo, kTex[level], -1, alpha);
    }

    // 2.6j: OBlush's face blush (its "dd2blush" paint on the face) - made stronger for a moment, then put back
    struct BlushNow { RE::NiPointer<RE::BSGeometry> geo; float base = -1.0f; };
    std::unordered_map<RE::FormID, BlushNow> g_blush;
    bool BlushBoostOne(RE::Actor* a, float add) {
        auto* root = a ? a->Get3D(false) : nullptr;
        if (!root) return false;
        auto& b = g_blush[a->GetFormID()];
        if (add <= 0.0f) {   // back to OBlush's own strength
            if (b.geo && b.base >= 0.0f) if (auto* l = b.geo->lightingShaderProp_cast()) l->SetMaterialAlpha(b.base);
            g_blush.erase(a->GetFormID());
            return true;
        }
        if (!b.geo) {
            for (int i = 0; i < 32 && !b.geo; ++i) {
                auto* o = Node(root, std::format("Face [Ovl{}]", i).c_str());
                auto* geo = o ? o->AsGeometry() : nullptr;
                if (geo && DiffuseOf(geo).find("dd2blush") != std::string::npos) b.geo = RE::NiPointer<RE::BSGeometry>(geo);
            }
            if (!b.geo) { g_blush.erase(a->GetFormID()); return false; }   // OBlush is not blushing him right now
            auto* m = MatOf(b.geo.get());
            b.base = m ? m->materialAlpha : 0.5f;
        }
        if (auto* l = b.geo->lightingShaderProp_cast()) l->SetMaterialAlpha(std::clamp(b.base + add, 0.0f, 1.0f));
        return true;
    }

    void RingOne(RE::Actor* a) {
        auto* root = a->Get3D(false);
        if (!root) return;
        const Colour::RingWant w = Colour::RingNow(a);
        const int texSet = Colour::RingTexLevel() * 2 + (Colour::RingStrong() ? 1 : 0);   // changed in the menu: redo the ring
        if (auto it = g_ringDone.find(a->GetFormID()); it != g_ringDone.end()) {
            const RingDone& d = it->second;
            // still the ring he wears? (a rebuilt body puts a new overlay shape there)
            const bool same = !d.geo || Node(root, d.geo->name.c_str()) == d.geo.get();
            auto* lsp = d.geo ? d.geo->lightingShaderProp_cast() : nullptr;
            // 2.6k: his ring colour drifts a little as he flushes and calms (a new 1024 texture every 3 s made the game hitch);
            // small drifts (8 of 255 a channel) keep the ring he has
            auto close = [](int x, int y) {
                if (x == y) return true;
                if (x < 0 || y < 0) return false;
                for (int sh : {16, 8, 0}) if (std::abs(((x >> sh) & 255) - ((y >> sh) & 255)) > 8) return false;
                return true;
            };
            if (same && d.root == root && close(d.col, w.col) && d.swap == w.swap && close(d.add, w.add) && d.tex == texSet && (!d.geo || (lsp && lsp->material == d.mat))) return;
        }
        RingDone done{root, nullptr, nullptr, w.col, w.swap, w.add, texSet};
        struct Mark { RingDone& d; RE::FormID id; ~Mark() { if (d.geo) if (auto* l = d.geo->lightingShaderProp_cast()) d.mat = l->material; g_ringDone[id] = d; } } mark{done, a->GetFormID()};
        if (!Node(root, "3BA_AnusRim")) return;
        if (Colossal::BeastForm(a) != 0) return;   // 2.6m: a beast body's paint slots are laid out for its fur - the ring painted white patches on his arms and legs
        const auto* npc = a->GetActorBase();
        if (!npc || npc->GetSex() != RE::SEX::kMale) return;
        RE::BSGeometry* ring = nullptr;
        RE::BSGeometry* freeSlot = nullptr;
        bool any = false;
        for (int i = 0; i < 32; ++i) {
            auto* o = Node(root, std::format("Body [Ovl{}]", i).c_str());
            auto* geo = o ? o->AsGeometry() : nullptr;
            if (!geo) continue;
            any = true;
            const std::string d = DiffuseOf(geo);
            if (d.find("anatomica_blend") != std::string::npos) { ring = geo; break; }
            if (!freeSlot && (d.empty() || d.find("default.dds") != std::string::npos)) freeSlot = geo;
        }
        if (!ring) {
            if (w.add < 0) { RingReport(a, any ? "no Anatomica ring among his RaceMenu paints, none to add" : "no RaceMenu paint slots", nullptr, w); return; }
            if (!any) { RingReport(a, "no RaceMenu paint slots yet: asked RaceMenu for them", nullptr, w); AskOverlays(a); done.root = nullptr; return; }   // look again once RaceMenu has added them
            if (!freeSlot) {   // 2.6l: right after loading RaceMenu may still be filling its slots - look again a few times
                static std::unordered_map<RE::FormID, int> tries;
                if (++tries[a->GetFormID()] <= 10) { done.root = nullptr; if (tries[a->GetFormID()] == 1) RingReport(a, "no free RaceMenu paint slot yet: looking again", nullptr, w); return; }
                RingReport(a, "no free RaceMenu paint slot for a ring", nullptr, w); return;
            }
            const std::string tt = TintedRing(w.add);
            if (tt == kRingPending) { RingReport(a, "his ring colour is being made", nullptr, w); done.root = nullptr; return; }   // look again next pass
            if (!tt.empty()) RingLook(freeSlot, tt.c_str(), -1, 1.0f);   // a ring for a man without one (NPC ring option)
            else RingLook(freeSlot, kBlendBase, w.add, 1.0f);
            done.geo = RE::NiPointer<RE::BSGeometry>(freeSlot);
            RingReport(a, "added a ring in a free slot", freeSlot, w);
            return;
        }
        done.geo = RE::NiPointer<RE::BSGeometry>(ring);
        const bool isBase = DiffuseOf(ring).find("blend_base") != std::string::npos || IsTintedRing(DiffuseOf(ring));
        if (w.col < 0) {   // his own paint, as installed
            if (isBase) RingLook(ring, kRingOrigTex, IsTint(MatOf(ring)) ? 0xFFFFFF : -1, -1.0f);
            else if (IsTint(MatOf(ring))) RingLook(ring, nullptr, 0xFFFFFF, -1.0f);
            RingReport(a, "left as his own paint", ring, w);
            return;
        }
        if (w.swap == 1) {
            const std::string tt = TintedRing(w.col);
            if (tt == kRingPending) { RingReport(a, "his ring colour is being made", ring, w); done.root = nullptr; return; }   // keeps the ring he has for now
            if (!tt.empty()) {
                RingLook(ring, tt.c_str(), IsTint(MatOf(ring)) ? 0xFFFFFF : -1, -1.0f);   // the colour is in the texture now
                RingReport(a, "coloured (in the texture)", ring, w);
                return;
            }
        }
        RingLook(ring, w.swap == 1 ? kBlendBase : kRingOrigTex, w.col, -1.0f);
        RingReport(a, "coloured (tint)", ring, w);
    }

    void Tick() {
        g_queued = false;
        const double now = Now();
        const float dt = g_last > 0.0 ? static_cast<float>(std::min(now - g_last, 0.5)) : 0.0f;
        g_last = now;
        if (dt <= 0.0f) return;
        if (Colour::LoadPauseNow() > 0.05f) return;
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || !player->Is3DLoaded()) return;
        const bool on = Glob(0x806, 1.0f) > 0.5f;
        Prof::Lap tl(Prof::Find);   // 2.7.6d
        // everyone loaded nearby (partners can be anyone), and the men to look after
        std::vector<RE::Actor*> all{player};
        if (auto* pl = RE::ProcessLists::GetSingleton())
            for (auto& h : pl->highActorHandles) {
                auto p = h.get();
                if (p && p.get() != player && p->Is3DLoaded()) all.push_back(p.get());
                if (all.size() > 80) break;
            }
        const auto t0 = std::chrono::steady_clock::now();
        tl.mark(Prof::Lock);
        std::lock_guard lk(g_mx);
        tl.mark(Prof::Men);
        g_nodesNow = now;
        if (on && g_morph) {
            // 2.7.2: who gets looked at how often - a man with someone close (about to start, or at it), or still gaping /
            // settling near you: every tick. Further off, or no one near: every slowEvery (a scene starting is found
            // within that, then he is on the fast tick). Far away with nothing going on: not at all.
            const auto ppos = player->GetPosition();
            const float fast = std::max(g_perf.fast, 90.0f), nearR = std::max(g_perf.slowWithin, fast);
            for (auto* a : all) {
                const auto* npc = a->GetActorBase();
                if (!npc || npc->GetSex() != RE::SEX::kMale || a->IsDead()) continue;
                if (!Allowed(a, player)) continue;
                const float dp = a == player ? 0.0f : a->GetPosition().GetDistance(ppos);
                if (dp > 4000.0f) continue;
                St& s = g_st[a->GetFormID()];
                const bool busy = !s.init || now - s.busyAt < 3.0 || now - s.worked < 30.0 || now < s.testBulge;
                bool close = false;
                {
                    const auto pos = a->GetPosition();
                    for (auto* o : all)
                        if (o != a && o->GetPosition().GetDistance(pos) <= fast) { close = true; break; }
                }
                if (close && !busy && g_perf.dressed && !Extras::Exposed(a)) close = false;   // still dressed: nothing can start yet
                const int tier = (close || (busy && dp <= nearR)) ? 0 : (dp <= nearR || busy) ? 1 : 2;
                if (tier == 2) { s.acc = 0.0f; ++g_ps.off; continue; }
                if (tier == 1) {
                    ++g_ps.slow;
                    s.acc += dt;
                    if (s.acc < std::max(g_perf.slowEvery, 0.1f)) continue;
                    ++g_ps.slowRan;
                } else ++g_ps.fast;
                const float step = std::min(s.acc > 0.0f && tier == 1 ? s.acc : dt + s.acc, 1.0f);
                s.acc = 0.0f;
                tl.mark(Prof::Virgin);
                Virgin::Watch(a);   // virgin or not: known (and OVirginity asked) before anything happens
                tl.mark(Prof::Proc);
                if (g_perf.profile) ++Prof::men;
                Process(a, s, step, now, all, player);
                Prof::who = 0;
                tl.mark(Prof::Men);
            }
        }
        tl.mark(Prof::Prune);
        PruneNodes();
        tl.mark(Prof::Align);
        Align::Tick(all, dt, now);   // 2.5v: male / futa bottoms in vaginal animations, the bottom's schlong in PPA
        tl.mark(Prof::Mu);
        Mu::Tick(all, now);          // 2.5v: MuDynamicNormalMap updates when the bulge / gape has really changed
        tl.mark(Prof::Bridge);
        Bridge::Tick(player, all);   // other mods: arousal, SkyrimNet (paces itself)
        tl.mark(Prof::Forget);
        // men out of reach: forget them (their morph stays as it is, saved by RaceMenu)
        for (auto it = g_st.begin(); it != g_st.end();) {
            auto* a = RE::TESForm::LookupByID<RE::Actor>(it->first);
            if (!a || !a->Is3DLoaded()) { std::lock_guard gl(g_gapeMx); g_gape.erase(it->first); g_colMem.erase(it->first); it = g_st.erase(it); }
            else ++it;
        }
        tl.mark(Prof::Colour);
        // the colour pass (everything through RaceMenu's interface; or, with an older RaceMenu, just the ring here)
        if (now - g_lastCol > std::max(Colour::Interval(), 1.0f)) {
            g_lastCol = now;
            const bool full = g_ovr && g_ovl;
            // 2.7.2: a man still dressed is looked at again once he undresses (or every colourFull s); one showing only
            // when his look changed (or every colourFull s - healing looseness, an outfit change rebuilding him)
            auto one = [&](RE::Actor* a) {
                if (!a) return;
                if (!full) { RingOne(a); InnerOne(a); RingSwellOne(a); return; }
                if (!g_perf.colourSmart) { ColourOne(a); RingSwellOne(a); ++g_ps.colDone; return; }
                ++g_ps.colLooked;
                auto& m = g_colMem[a->GetFormID()];
                const bool ex = Extras::Exposed(a);
                const void* root = a->Get3D(false);
                // dressed: only when he undresses or his body is rebuilt (an outfit change); showing: on a change, and
                // every colourFull s anyway (looseness heals over game days - nothing in a hurry)
                const bool rebuilt = m.root != root || ex != m.exposed || m.at < 0.0;
                if (!ex && !rebuilt) { ++g_ps.colSkipped; return; }
                const bool stale = rebuilt || now - m.at > std::max(g_perf.colourFull, 10.0f);
                std::vector<std::int32_t> v = Colour::LookNow(a);
                if (!stale && v == m.v) { RingSwellOne(a); ++g_ps.colSkipped; return; }
                m.v = v; m.exposed = ex; m.root = root; m.at = now;
                ColourOne(a, &v);
                RingSwellOne(a);
                ++g_ps.colDone;
            };
            one(player);
            const auto men = Colour::Men();
            for (auto* a : men) one(a);
            SoftButt::Tick(player, men);   // Jiggle page: the SMP soft butt on the men chosen (off by default)
        }
        tl.mark(Prof::Live);
        Live::Apply(now);   // 2.7.5: the live shapes onto the bodies
        Live::AfterFail();
        tl.mark(Prof::Rebuild);   // 2.7.5c: (switched itself off: RaceMenu takes the shapes back)
        // 2.7.2: the body rebuilds asked this tick - the man being taken (and you) now, the rest a few per tick
        {
            std::vector<std::pair<float, RE::Actor*>> later;
            std::vector<RE::Actor*> nowList;
            {
                std::lock_guard l(g_rbMx);
                const auto ppos = player->GetPosition();
                for (auto it = g_rb.begin(); it != g_rb.end();) {
                    auto* a = RE::TESForm::LookupByID<RE::Actor>(it->first);
                    if (!a || !a->Is3DLoaded()) { it = g_rb.erase(it); continue; }
                    if (it->second.urgent || a == player || g_perf.rebuilds <= 0) { nowList.push_back(a); g_ps.rbWait = std::max(g_ps.rbWait, now - it->second.since); it = g_rb.erase(it); continue; }
                    later.emplace_back(a->GetPosition().GetDistance(ppos) - static_cast<float>(now - it->second.since) * 3000.0f, a);
                    ++it;
                }
                std::sort(later.begin(), later.end(), [](auto& x, auto& y) { return x.first < y.first; });
                const std::size_t n = std::min<std::size_t>(later.size(), static_cast<std::size_t>(std::max(g_perf.rebuilds, 0)));
                for (std::size_t i = 0; i < n; ++i) {
                    auto f = g_rb.find(later[i].second->GetFormID());
                    if (f != g_rb.end()) { g_ps.rbWait = std::max(g_ps.rbWait, now - f->second.since); g_rb.erase(f); }
                    nowList.push_back(later[i].second);
                }
                g_ps.rbQueued += static_cast<long>(later.size() - n);
            }
            for (auto* a : nowList) { g_morph->UpdateModelWeight(a, false); Live::AfterRebuild(a); }
            g_ps.rb += static_cast<long>(nowList.size());
        }
        tl.mark(Prof::Tail);
        Prof::EndTick(all.size());
        // 2.7.2: the timing line (General page)
        {
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (g_ps.from <= 0.0) g_ps.from = now;
            g_ps.ms += ms; g_ps.msMax = std::max(g_ps.msMax, ms); ++g_ps.ticks;
            if (now - g_ps.from >= 60.0) {
                if (g_perf.log && g_ps.ticks > 0) {
                    const double t = static_cast<double>(g_ps.ticks);
                    logger::info("Anatomica timing (last {:.0f} s): tick {:.2f} ms on average, {:.2f} ms at most ({} ticks) | men per tick: "
                                 "{:.1f} fast, {:.1f} slow ({} slow checks), {:.1f} left alone | body rebuilds {} ({} waits, longest {:.2f} s) | "
                                 "colour: {} looked at, {} applied, {} unchanged / dressed",
                                 now - g_ps.from, g_ps.ms / t, g_ps.msMax, g_ps.ticks, g_ps.fast / t, g_ps.slow / t, g_ps.slowRan, g_ps.off / t,
                                 g_ps.rb, g_ps.rbQueued, g_ps.rbWait, g_ps.colLooked, g_ps.colDone, g_ps.colSkipped);
                    logger::info("Anatomica timing: body shapes changed - belly bulge {}, canal {}, pout {}, gape (beast) {}, ring style {} | rim moved with bones: {}",
                                 g_chg[0].exchange(0), g_chg[1].exchange(0), g_chg[2].exchange(0), g_chg[3].exchange(0), g_chg[4].exchange(0),
                                 g_perf.direct ? "yes (Direct)" : "no (Classic)");
                }
                Prof::Log(now - g_ps.from);
                g_ps = PerfStat{};
                g_ps.from = now;
            }
        }
    }

    void Loop() {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            if (!g_asked) continue;
            auto* ui = RE::UI::GetSingleton();
            if (ui && ui->GameIsPaused()) { g_last = 0.0; continue; }
            if (g_queued.exchange(true)) continue;
            if (auto* t = SKSE::GetTaskInterface()) t->AddTask([]() { Tick(); });
            else g_queued = false;
        }
    }

    std::int32_t EngineModeNative(RE::StaticFunctionTag*) { return Engine::Mode(); }
}

namespace Engine {
    // the fit outline over the game (During sex page > Show the fit outline)

    // 2.7.7z: the hands' lift put on again late in the frame - in his face's own update, after his whole pose is final (as DeepFit's
    // head aim does). Put on only right after the animation, the arm was posed again afterwards and the lift never showed (the log said
    // "lifted 6", the hand never moved)
    struct LateHook {
        static void Update(RE::BSFaceGenNiNode* a, RE::NiUpdateData& d, std::uint32_t x) {
            g_orig(a, d, x);
            if (!a || Live::g_failed) return;
            RE::TESObjectREFR* ref = nullptr;
            for (RE::NiAVObject* o = a; o && !ref; o = o->parent) ref = o->GetUserData();
            if (auto* act = ref ? ref->As<RE::Actor>() : nullptr) Live::LiftHands(act);
        }
        static inline REL::Relocation<decltype(Update)> g_orig;
        static void Install() {
            REL::Relocation<std::uintptr_t> vt{ RE::VTABLE_BSFaceGenNiNode[0] };
            g_orig = vt.write_vfunc(0x2C, Update);
            logger::info("Anatomica live shapes: hooked faces' own update (the hands' lift put on after the pose is final)");
        }
    };
    void Install() { std::thread(Loop).detach(); AnimHook::Install(); LateHook::Install(); }
    // 2.7a: a beast's schlong in his mouth - steered in through his lips and then down his throat, the way it is into him
    void GuideMouth(RE::Actor* beast, RE::Actor* bottom, const RE::NiPoint3& lips, const RE::NiPoint3& inward, const RE::NiPoint3& down, float d1, float sc) {
        if (!beast || !bottom || !Steerable(beast)) return;   // 2.7.4: horses too (PPA leaves their mouth aim short - it went in at his chin)
        const ::During::Want dw = ::During::Get();
        if (!dw.beastGuide) return;
        auto* br = beast->Get3D(false);
        if (!br) return;
        const RE::NiTransform inv = br->world.Invert();
        Guide g{bottom->GetFormID(), Now() + 0.5, dw.beastGuideMax};
        g.hL = V(inv * lips);
        g.aL = V(inv.rotate * inward);
        g.aL2 = V(inv.rotate * down);
        g.d1 = d1;
        g.sc = sc;
        std::lock_guard gl(g_guideMx);
        g_guide[beast->GetFormID()] = g;
        g_guideN = static_cast<int>(g_guide.size());
    }
    // 2.7a: the tip of a beast's own schlong (werewolf / Vampire Lord / werebear bones) - false for anyone else
    bool BeastTip(RE::Actor* a, RE::NiPoint3& tip) {
        if (!a || !Steerable(a)) return false;   // 2.7.4: and a horse's
        auto* root = a->Get3D(false);
        if (!root) return false;
        const auto ch = ShaftBones(a, root);
        if (ch.size() < 3 || std::strstr(ch[0], "Genitals")) return false;
        auto* t = Node(root, ch.back());
        auto* b = Node(root, ch[ch.size() - 2]);
        if (!t || !b) return false;
        RE::NiPoint3 d = t->world.translate - b->world.translate;
        const float l = d.Unitize();
        tip = t->world.translate + d * std::min(l, 3.0f);
        return true;
    }
    void BodyMorph(RE::Actor* a, const char* name, const char* key, float v) { if (g_morph && a) g_morph->SetMorph(a, name, key, v); }
    float MorphSum(RE::Actor* a, const char* name) { return (g_morph && a) ? g_morph->GetBodyMorphs(a, name) : 0.0f; }
    void ClearMorphKey(RE::Actor* a, const char* key) { if (g_morph && a) g_morph->ClearBodyMorphKeys(a, key); }
    void UpdateBody(RE::Actor* a) {
        if (!g_morph || !a) return;
        if (a->IsPlayerRef()) Live::Detect::Add("Anatomica rebuilt him", "another of its parts (UpdateBody)");   // 2.7.7n
        g_morph->UpdateModelWeight(a, false);
    }
    void CumOverlay(RE::Actor* a, int level, int col, float alpha) { CumOverlayOne(a, level, col, alpha); }
    // 2.6j: a Vampire Lord's thrall - a faint red glow over his skin (a RaceMenu body paint slot of its own; 0 = off)
    bool BondGlow(RE::Actor* a, float strength) {
        if (!g_ovr || !g_ovl || !a) return false;
        static const char* kGlow = "textures\\actors\\character\\male\\Anatomica\\bond_glow.dds";
        static const char* kNone = "textures\\actors\\character\\overlays\\default.dds";
        strength = std::clamp(strength, 0.0f, 1.0f);
        if (strength > 0.0f && !g_ovl->HasOverlays(a)) g_ovl->AddOverlays(a, true);
        const std::uint32_t n = g_vOvl >= 2 ? g_ovl->GetOverlayCount(SKEE::IOverlayInterface::OverlayType::Normal, SKEE::IOverlayInterface::OverlayLocation::Body) : 6;
        int found = -1, freeSlot = -1;
        for (std::uint32_t i = 0; i < n && i < 64; ++i) {
            const std::string node = std::format("Body [Ovl{}]", i);
            const std::string tex = Lower(GetStr(a, node.c_str(), 9, 0));
            if (tex.find("anatomica\\bond_glow") != std::string::npos) { found = static_cast<int>(i); break; }
            if (freeSlot < 0 && (tex.empty() || tex.find("default.dds") != std::string::npos)) freeSlot = static_cast<int>(i);
        }
        if (strength <= 0.0f) {
            if (found < 0) return true;
            const std::string node = std::format("Body [Ovl{}]", found);
            PutStr(a, node.c_str(), 9, 0, kNone, false); PutFloat(a, node.c_str(), 8, 0.0f, false); PutFloat(a, node.c_str(), 1, 0.0f, false);
            return true;
        }
        const int slot = found >= 0 ? found : freeSlot;
        if (slot < 0) return false;
        const std::string node = std::format("Body [Ovl{}]", slot);
        PutStr(a, node.c_str(), 9, 0, kGlow, false);
        PutInt(a, node.c_str(), 7, 0x9E1010, false);             // tint
        PutFloat(a, node.c_str(), 8, 0.12f + 0.25f * strength, false);   // alpha
        PutInt(a, node.c_str(), 0, 0xFF1A1A, false);             // emissive colour
        PutFloat(a, node.c_str(), 1, 0.8f * strength, false);    // emissive strength
        return true;
    }
    bool BlushBoost(RE::Actor* a, float add) { return BlushBoostOne(a, add); }
    std::vector<RE::FormID> DuringIds() {
        std::lock_guard gl(g_gapeMx);
        std::vector<RE::FormID> v;
        v.reserve(g_during.size());
        for (auto& [id, d] : g_during) v.push_back(id);
        return v;
    }

    void Connect() {
        if (g_asked) return;
        g_asked = true;
        SKEE::InterfaceExchangeMessage msg;
        auto* m = SKSE::GetMessagingInterface();
        if (!m || !m->Dispatch(SKEE::InterfaceExchangeMessage::kMessage_ExchangeInterface, &msg, sizeof(SKEE::InterfaceExchangeMessage*), "SKEE") || !msg.interfaceMap) {
            logger::warn("Anatomica engine: RaceMenu (SKEE) did not answer - the gape script does everything as before");
            return;
        }
        if (auto* p = msg.interfaceMap->QueryInterface("BodyMorph")) {
            g_vMorph = p->GetVersion();
            if (g_vMorph >= 3) g_morph = static_cast<SKEE::IBodyMorphInterface*>(p);
        }
        if (auto* p = msg.interfaceMap->QueryInterface("Override")) {
            g_vOvr = p->GetVersion();
            if (g_vOvr >= 2) g_ovr = static_cast<SKEE::IOverrideInterface*>(p);
        }
        if (auto* p = msg.interfaceMap->QueryInterface("Overlay")) {
            g_vOvl = p->GetVersion();
            if (g_vOvl >= 2) g_ovl = static_cast<SKEE::IOverlayInterface*>(p);
        }
        if (auto* p = msg.interfaceMap->QueryInterface("NiTransform")) {   // 2.7.4
            if (p->GetVersion() >= 3) g_xf = static_cast<SKEE::INiTransformInterface*>(p);
        }
        logger::info("Anatomica engine: RaceMenu BodyMorph v{} {}, Override v{} {}, Overlay v{} -> mode {}", g_vMorph, g_morph ? "used" : "not used",
                     g_vOvr, g_ovr ? "used" : "not used", g_vOvl, Mode());
    }

    void Reset() {
        std::lock_guard lk(g_mx);
        g_st.clear();
        g_ringDone.clear();
        g_ringSwell.clear();
        g_innerSent.clear();   // the inside is sent again once (its overrides are kept with the save)
        g_nodes.clear();
        g_colMem.clear();
        { std::lock_guard l(g_rbMx); g_rb.clear(); }
        { std::lock_guard gl(g_gapeMx); g_gape.clear(); g_during.clear(); }
        g_last = 0.0; g_lastCol = 0.0;
        Live::Reset();   // 2.7.5
    }

    int Mode() { return g_morph ? ((g_ovr && g_ovl) ? 3 : 1) : 0; }

    PerfSettings& Perf() { return g_perf; }
    bool PerfSection() {
        auto help = [](const char* t) {
            ImGuiMCP::SameLine();
            Tr::TextDisabled("(?)");
            if (ImGuiMCP::IsItemHovered()) {
                ImGuiMCP::BeginTooltip();
                ImGuiMCP::PushTextWrapPos(ImGuiMCP::GetFontSize() * 30.0f);
                Tr::TextUnformatted(t);
                ImGuiMCP::PopTextWrapPos();
                ImGuiMCP::EndTooltip();
            }
        };
        if (!Tr::CollapsingHeader("Performance###anperf")) return false;
        bool ch = false;
        auto& p = g_perf;
        Tr::TextWrapped("How much work Anatomica does for the men around you. The men close to someone get the fast "
                        "updates, men a little further away slow ones, and men far away none - unless something is still "
                        "going on with them (a gape closing, a bulge settling).");
        {
            float m = p.fast / 70.0f;
            if (Tr::SliderFloat("Fast updates: someone within", &m, 1.3f, 10.0f, "%.1f m")) { p.fast = m * 70.0f; ch = true; }
            help("A man with anyone this close to him is checked every 0.08 s (a scene starting, going on, or about to). "
                 "Scenes put the two right on top of each other, so a few metres is plenty.");
        }
        {
            float m = p.slowWithin / 70.0f;
            if (Tr::SliderFloat("Slow updates: within", &m, 3.0f, 57.0f, "%.0f m of you")) { p.slowWithin = std::max(m * 70.0f, p.fast); ch = true; }
            help("Men this close to you with no one near them are checked at the slow rate below; further away they are left "
                 "alone (a gape still closing keeps closing, at the slow rate).");
        }
        ch |= Tr::SliderFloat("Slow update every", &p.slowEvery, 0.2f, 2.0f, "%.1f s");
        help("A scene starting with a man on the slow updates is noticed within this long, then he is on the fast ones.");
        ch |= Tr::Checkbox("Dressed men: slow updates", &p.dressed);
        help("A man still wearing body armour or clothes can't be taken yet, so someone standing next to him doesn't put "
             "him on the fast updates. Revealing armour (Extras) counts as undressed.");
        ch |= Tr::SliderInt("Body rebuilds per tick", &p.rebuilds, 0, 8, p.rebuilds == 0 ? "all at once" : "%d");
        help("Every gape / bulge change has RaceMenu rebuild that man's body. The man being taken (and you) always get "
             "theirs straight away; everyone else this many per tick, nearest first. 0 = everyone straight away (as before).");
        ch |= Tr::Checkbox("Colour pass: only men showing, only when it changes", &p.colourSmart);
        help("Dressed men are skipped until they undress; a man whose look hasn't changed isn't sent it again.");
        if (p.colourSmart) {
            ImGuiMCP::Indent();
            {
                float mn = p.colourFull / 60.0f;
                if (Tr::SliderFloat("Men showing: looked at again every", &mn, 0.5f, 10.0f, "%.1f min")) { p.colourFull = mn * 60.0f; ch = true; }
            }
            help("Only for what changes slowly (looseness healing over game days). Changes from sex, an outfit change or "
                 "undressing are picked up straight away anyway; dressed men aren't looked at again until they undress.");
            ImGuiMCP::Unindent();
        }
        // 2.7.4
        if (!p.live) {   // (2.7.5: with live shapes the bulge costs nothing - always every update)
            ch |= Tr::SliderInt("Belly bulge: body updates a second", &p.bulgeRate, 1, 12, "%d");
            help("The belly bulge is a body shape: every change rebuilds his whole body, the biggest cost in a scene. It goes on "
                 "at most this often. 12 (default) = every update, so it follows his strokes; lower saves work on slower PCs "
                 "but the bulge moves in steps behind the strokes.");
        }
        ch |= Tr::Checkbox("Move the rim with its bones (Direct)", &p.direct);
        help("On (recommended): the gape, the opening round a beast or a thick partner and the rim drawn along with each "
             "stroke are moved with the rim's own bones every frame - smooth, and no body rebuilds. If something else holds "
             "his rim bones still, Anatomica notices and uses the body shapes for him instead (the log says so).\n"
             "Off (Classic): the body shapes, as before 2.7.4 - every change rebuilds his body.");
        if (p.direct) {
            ImGuiMCP::Indent();
            ch |= Tr::Checkbox("Experimental: the bones open him further round a thick partner", &p.fitGirth);
            help("Off by default. For a thick partner, raise \"The widest he can open\" on the During sex page instead: PPA then opens him "
                 "to the shaft itself (it measures it) and the hole keeps its shape. On: the rim bones push the rest of the way on top of "
                 "PPA - it can pull the hole out of shape.");
            ImGuiMCP::Unindent();
        }
        {   // 2.7.5
            const bool was = p.live;
            ch |= Tr::Checkbox("Live body shapes: Anatomica writes its shapes itself (no RaceMenu rebuilds)", &p.live);
            help("On (recommended): the belly bulges, the rim drawn out with each stroke, the canal, the gape and the puffy ring are "
                 "written straight into the body by Anatomica - smooth, and without RaceMenu rebuilding his whole body each time. "
                 "RaceMenu keeps every other shape. A body without Anatomica's shapes in it is left to RaceMenu.\n"
                 "If anything goes wrong it switches itself off for the session and says why here and in the log.\n"
                 "Off (Classic): RaceMenu does every shape, as before 2.7.5 - for a setup where live shapes misbehave.");
            if (was && !p.live) SKSE::GetTaskInterface()->AddTask([] { Live::Off(); });
            if (Live::g_failed) Tr::TextColored(ImGuiMCP::ImVec4{1.0f, 0.6f, 0.3f, 1.0f}, "%s", ("Switched itself off this session: " + Live::g_why + ". RaceMenu has the shapes.").c_str());
            if (p.live) {
                ImGuiMCP::Indent();
                static const char* kScope[3] = {"Your scene only", "Your scene and your followers", "Everyone"};
                int sc = std::clamp(p.liveScope, 0, 2);
                if (Tr::Combo("Smooth every frame for", &sc, kScope, 3)) { p.liveScope = sc; ch = true; }
                help("Who gets the smoothest shapes: blended every frame between updates, so the bulge and the rim move exactly with "
                     "each stroke. Everyone else showing shapes gets them at the update rate (12 a second - as smooth as before).");
                ch |= Tr::SliderInt("Smooth for at most", &p.liveSmoothMax, 0, 6, p.liveSmoothMax == 1 ? "%d man" : "%d men");
                help("How many men at once, nearest you first (each costs about 0.1-0.3 ms a frame while his shapes move). 0 = nobody: "
                     "everyone at the update rate.");
                {
                    float m = p.liveReach;
                    if (Tr::SliderFloat("Full rate within", &m, 5.0f, 60.0f, "%.0f m")) { p.liveReach = m; ch = true; }
                }
                help("Men showing shapes further from you than this get them twice a second (a scene across the room still shows, "
                     "for very little).");
                ch |= Tr::Checkbox("Skip writes that barely change", &p.liveSkipTiny);
                help("On (recommended): a frame whose shapes are almost exactly the last one's is not written again - you can't see the "
                     "difference, and it saves most of the writes while he holds still or moves slowly.");
                {
                    static const char* kRate[4] = {"Every frame", "60 a second", "45 a second", "30 a second"};
                    static const int   kRateV[4] = {0, 60, 45, 30};
                    int ri = 0;
                    for (int i = 0; i < 4; ++i) if (kRateV[i] == p.liveMaxRate) ri = i;
                    if (Tr::Combo("Smooth writes at most", &ri, kRate, 4)) { p.liveMaxRate = kRateV[ri]; ch = true; }
                }
                help("How often the smoothest men's shapes are written. Every frame is the smoothest; 60 or 30 a second costs less "
                     "on a busy CPU (each write is about 0.1-0.3 ms of work per man) and still looks smooth.");
                ch |= Tr::Checkbox("Lighting follows the shapes", &p.liveNormals);
                help("The light and shine on the belly, the rim and the ring turned with the surface as it stretches, so a bulge is lit "
                     "as a round shape instead of a flat one pushed out. Costs a little more each write. Off = the shapes move, the "
                     "lighting stays as the body was built.");
                {
                    float j = p.liveJiggle * 100.0f;
                    if (Tr::SliderFloat("Soft settle", &j, 0.0f, 100.0f, "%.0f%%")) { p.liveJiggle = j / 100.0f; ch = true; }
                }
                help("For the men smoothed every frame: the bulge, the rim and the ring overshoot a little and settle back like soft "
                     "flesh. 0% = none (they follow exactly), 30% a slight give, 100% a few wobbles each stroke.");
                ch |= Tr::Checkbox("Hands press into his skin", &p.handPress);   // 2.7.7 (2.7.7l: his hips, waist and thighs too)
                help("His partners' hands and fingers push dents into his butt, hips, waist and thighs where they touch, instead of "
                     "sinking through when an animation puts them a little too deep. The skin round the hand is drawn in with it.");
                if (p.handPress) {
                    ImGuiMCP::Indent();
                    ch |= Tr::SliderFloat("Pressed in at most", &p.handPressMax, 0.2f, 6.0f, "%.1f units");
                    help("How deep a dent can go. A hand placed deeper than this still shows through.");
                    ch |= Tr::SliderFloat("Skin drawn in round the hand", &p.handPressSoft, 0.0f, 4.0f, "%.1f units");
                    help("How far round the hand the skin is drawn in with the dent. 0 = only where the hand is.");
                    ch |= Tr::Checkbox("Lift hands onto his skin", &p.handLift);   // 2.7.7f
                    help("A hand the animation puts deeper than the dent can go is moved back out onto his skin (the whole hand, fingers and all), "
                         "so it rests on top instead of sinking in.");
                    if (p.handLift) ch |= Tr::SliderFloat("Lifted at most", &p.handLiftMax, 0.5f, 15.0f, "%.1f units");   // (2.7.7r: 15 - animations put hands 10+ deep)
                    ImGuiMCP::Unindent();
                }
                {   // 2.7.7l
                    bool rec; std::string st;
                    { std::lock_guard l(Live::Detect::x); rec = Live::Detect::on; st = Live::Detect::state; }
                    if (!rec && Tr::Button("Find what rebuilds his body (60 s)")) Live::Detect::Start();
                    if (!st.empty()) { ImGuiMCP::SameLine(); ImGuiMCP::TextUnformatted(st.c_str()); }
                    help("For a minute, notes everything that happens to you: things put on and taken off, your animation events, every mod "
                         "event, spells and hits, every RaceMenu shape value that changes (with the mod's key), and every piece of you that is "
                         "replaced. Then AnatomicaMenu.log lists what came right before your body was rebuilt, most often first. Start it "
                         "during a scene, or wherever the belly jumps.");
                }
                ImGuiMCP::Unindent();
            }
        }
        ch |= Tr::Checkbox("Timing line in the log once a minute", &p.log);
        if (p.log) {
            ImGuiMCP::Indent();
            ch |= Tr::Checkbox("What each part of the update takes", &p.profile);
            help("Adds a few lines to AnatomicaMenu.log once a minute: how long each part of Anatomica's update took (on average and "
                 "at most in one update), how many men it looked after, and the setup it ran on. Costs next to nothing. Turn it on and "
                 "send the log if Anatomica seems slow on your game - it shows which part to look at.");
            ImGuiMCP::Unindent();
        }
        help("AnatomicaMenu.log: how long Anatomica's update takes, how many men got fast / slow / no updates, body "
             "rebuilds and the colour pass.");
        if (Tr::Button("Performance defaults")) { p = PerfSettings{}; ch = true; }
        return ch;
    }

    void RegisterFuncs(RE::BSScript::IVirtualMachine* vm) {
        vm->RegisterFunction("EngineMode"sv, "AnatomicaNative"sv, EngineModeNative);
    }

    bool TestGape(RE::Actor* a, float dil) {
        if (!a || !g_morph) return false;
        std::lock_guard lk(g_mx);
        auto& s = g_st[a->GetFormID()];
        if (!s.init) { s.init = true; s.sent = -1.0f; }
        s.dil = std::clamp(dil, 0.0f, 1.0f);
        s.ep = std::max(s.ep, 1.0f);
        s.worked = Now();
        s.partnerNear = 0.0;
        s.was = false;
        return true;
    }

    bool SetLooseNow(RE::Actor* a, float v) {
        if (!a || !g_morph) return false;
        if (v <= 0.0f) g_morph->ClearMorph(a, "Anatomica Gape", "AnatomicaLoose");   // gone, not just 0
        else SetMorph(a, "Anatomica Gape", "AnatomicaLoose", v);
        const float gt = RE::Calendar::GetSingleton() ? RE::Calendar::GetSingleton()->GetCurrentGameTime() : 0.0f;
        SetMorph(a, "AGLooseT", K, v > 0.0f ? gt : 0.0f);   // healing counts from now
        if (a->IsPlayerRef()) Live::Detect::Add("Anatomica rebuilt him", "looseness set");   // 2.7.7n
        g_morph->UpdateModelWeight(a, false);
        return true;
    }
    std::string LastDeepRoll() { std::lock_guard gl(g_gapeMx); return g_lastDeep; }
    Engine::Bulge BulgeOf(RE::FormID id) {
        std::lock_guard gl(g_gapeMx);
        auto it = g_bulgeNow.find(id);
        return it == g_bulgeNow.end() ? Engine::Bulge{} : it->second;
    }
    Engine::During DuringOf(RE::FormID id) {
        std::lock_guard gl(g_gapeMx);
        auto it = g_during.find(id);
        if (it == g_during.end()) return {};
        return {it->second.depth, it->second.hole, it->second.ring, it->second.off, it->second.held};
    }
    bool TestBulge(RE::Actor* a, int shape) {
        if (!a || !g_morph) return false;
        std::lock_guard lk(g_mx);
        auto& s = g_st[a->GetFormID()];
        s.testBulge = Now() + 8.0;
        s.testShape = std::clamp(shape, 1, ::During::kShapeCount - 1);
        return true;
    }
    float GapeOf(RE::FormID id) {
        std::lock_guard gl(g_gapeMx);
        auto it = g_gape.find(id);
        return it == g_gape.end() ? -1.0f : it->second;
    }

    std::string Status() {
        auto yn = [](bool b) { return std::string(Lang::T(b ? "yes" : "no")); };
        return Lang::Fmt("RaceMenu interface: body morphs {}, overrides {}, overlays {} - {}", yn(g_morph), yn(g_ovr), yn(g_ovl),
                         std::string(Lang::T(Mode() == 3 ? "gape and colour run in the DLL" : (Mode() == 1 ? "gape and the skin-blend ring run in the DLL, the rest of the colour in the script" : "the script does everything"))));
    }

    bool NodeFloat(RE::Actor* a, const char* node, int key, float value) {
        if (!g_ovr || !a) return false;
        PutFloat(a, node, key, value, false);
        return true;
    }
    bool RingDirect() { return g_asked && !(g_ovr && g_ovl); }
    bool NodeRemove(RE::Actor* a, const char* node, int key, int index) {
        if (!g_ovr || !a) return false;
        Remove(a, node, key, index);
        return true;
    }

    // 2.7.4: who is being taken by this giver right now (inside him, or his hips at his within the last 'within' seconds) -
    // the climax events come straight to the DLL and are matched to the receivers this way (no script needed)
    std::vector<std::pair<RE::Actor*, RE::Actor*>> TakenNow(RE::Actor* giver, double within) {
        std::vector<std::pair<RE::Actor*, RE::Actor*>> out;
        const double now = Now();
        std::lock_guard lk(g_mx);
        for (auto& [id, s] : g_st) {
            if (!s.lastP || now - s.partnerNear > within) continue;
            if (giver && s.lastP != giver->GetFormID()) continue;
            auto* r = RE::TESForm::LookupByID<RE::Actor>(id);
            auto* p = giver ? giver : RE::TESForm::LookupByID<RE::Actor>(s.lastP);
            if (r && p && r != p) out.emplace_back(r, p);
        }
        return out;
    }

    // 2.7.4: the rest of what used to go through NiOverride's Papyrus functions, straight through RaceMenu's interfaces
    bool NodeString(RE::Actor* a, const char* node, int key, int index, const std::string& s, bool persist) {
        if (!g_ovr || !a) return false;
        PutStr(a, node, key, index, s, persist);
        return true;
    }
    bool AddOverlaysNow(RE::Actor* a) {
        if (!g_ovl || !a) return false;
        g_ovl->AddOverlays(a, true);
        return true;
    }
    bool NodeScale(RE::Actor* a, bool female, const char* node, const char* name, float scale, bool remove) {
        if (!g_xf || !a) return false;
        if (remove) g_xf->RemoveNodeTransformScale(a, false, female, node, name);
        else g_xf->AddNodeTransformScale(a, false, female, node, name, scale);
        g_xf->UpdateNodeTransforms(a, false, female, node);
        return true;
    }
}
