// Time Attack (Settings > Gameplay, solo play only): a speedrun timer for each star, the personal best
// of each one, kept per save profile, and the best run's ghost.
//   - An attempt starts with each new scene (a stage entered, started again from the pause menu, or
//     after a death: a death ends the attempt, and the stage's restart is the next one). Its timer
//     starts on this player's Mario's first frame once the stage's opening is over: the galaxy's
//     fly-in (ScenarioStarter, from its making to its kill) and the mission's opening camera
//     (GameScene::exeScenarioOpeningCamera), with no cutscene running (DemoDirector +0x12).
//   - Its time is game time: the frames this player's Mario runs (60 a second), so it stops with the
//     pause menu (and the game's other stops, a message read), and the ghost, played back by the same
//     count, stays in step with it whatever the frame rate.
//   - It ends when the game takes the star Mario touched: the star-get demo it asks for (GameScene::
//     requestPowerStarGetDemo / requestGrandStarGetDemo), the star's id from the touch just before
//     (PowerStar::receiveOtherMsg "auto rush begin", 0x93, what a Power, Grand or Green Star gets; its
//     id at +0x90). With Odyssey mode or non-stop Green Stars on, a kept star asks for no demo, so
//     there the touch itself ends it.
//   - Records: <timeAttackDir>/records.txt, one line a star: "<galaxy> <mission> <star id> <frames>",
//     after a "version=1" line. A star is its galaxy, the mission played and the star got in it (a
//     mission's own star has its number; a Green Star or a hidden one has another).
//   - Ghosts: <timeAttackDir>/ghosts/<galaxy>_<mission>_<star id>.ghost, written with a new best. The
//     run is this player's pose every kGhostStep frames, each as the co-op state that carries it
//     (CoopNet::encodeState: the base matrix, Mario's skeleton's joints, his face's and hands' poses),
//     each sample XORed with the one before when the two are the same size (most of the bytes are the
//     same from one to the next), then compressed (zstd). Header, little-endian: "G2CGHOST", version
//     (u32), step (u32), the run's frames (u32), samples (u32), the samples' bytes before compression
//     (u64); from version 2 the look it was played in (TimeAttackGhostLook): the character (u32),
//     Toad's colour | Yoshi's colour << 8 (u32), and a mod character's mod folder and model archive
//     (each its length, u32, and bytes; empty for the others). Version 1 (no look) plays as Mario.
//     From version 3 the samples carry the power-up forms' own models too (ghostForm: Bee, Spring,
//     Boo, Cloud and Rock bodies, a costume's coil and helmet, a princess's Boo, a Boo's crown), and
//     the header lists them after the look: their count (u32), then each archive (its length, u32,
//     and bytes). Older ghosts list none and show their plain body in those forms. The list also names
//     the forms' accessories the run showed (BeeMarioWing, CloudMarioCap, CloudLuigiCap: coop_net.hpp
//     kCoopAccessoryArchives), which aren't in the samples: the ghost builds them and poses and animates
//     them from the form and pose as a remote player's (coop_players.cpp poseAccessories). A reader
//     from before them takes those names for forms with no copy and skips them (with copies there it
//     never poses them: no state names them), so the version stays 3;
//     a ghost saved before them shows the accessories of the Bee and Cloud bodies it lists (a costume's
//     Bee or Cloud, which lists no body, none).
//   - The ghost is shown by a co-op puppet made for it (coop_players.cpp: the puppet a remote player of
//     the ghost's character gets, from the puppets' own copies, made as the stage loads, in solo play
//     too while the ghost is on; Mario's when that character's copies aren't there; with the listed
//     forms' models, as a remote player's in that form, from copies of their own), posed from the
//     samples as a remote player's puppet is from their states, and see-through (clearIceModel, Ice's
//     clear look). Puppets
//     are parts models with no collision and no sensors: it touches nothing. Nothing of this goes on
//     the network: Time Attack's options are after kQolWireCount, and in a session it is off.

#include "characters.hpp"
#include "machine.hpp"
#include "mods.hpp"

#include <zstd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace g2c {

namespace {

namespace fs = std::filesystem;

constexpr u32 kGhostStep = 2;                    // a ghost sample every 2 frames (30 a second)
constexpr u32 kGhostMaxFrames = 60 * 60 * 20;    // runs over 20 minutes keep their time but no ghost
constexpr u32 kGhostVersion = 3, kRecordsVersion = 1;  // (ghost 2: its look in the header; 3: its power-up forms' models; 1 still read, as Mario)
constexpr u32 kGhostMaxForms = 32, kGhostFormNameMax = 64;  // (ghost 3: the forms' archives listed in its header)
constexpr u32 kMsgAutoRushBegin = 0x93;          // PowerStar::receiveOtherMsg: Mario touched the star
constexpr u32 kPowerStarId = 0x90;               // PowerStar: its id (s32)
constexpr u32 kMarioLife = 0x6B0, kMarioDeathCount = 0x6B4;  // MarioActor: health, frames to a death under way
constexpr u32 kDemoActive = 0x12;                // DemoDirector: a cutscene is running (MR::isDemoActive)
constexpr char kGhostMagic[8] = {'G', '2', 'C', 'G', 'H', 'O', 'S', 'T'};

enum Phase : u8 { kOff = 0, kWaiting, kRunning, kFinished, kDied };

// A star's key: "<galaxy> <mission> <star id>" (records.txt's line, less its time)
std::string starKey(const std::string& galaxy, s32 scenario, s32 star) { return galaxy + " " + std::to_string(scenario) + " " + std::to_string(star); }

// A stage with stars to time: a galaxy, not a World Map, the Starship or the menus.
bool timedStage(const std::string& galaxy, s32 scenario) {
    const std::string tail = "Galaxy";
    if (scenario < 1 || galaxy.size() <= tail.size() || galaxy.compare(galaxy.size() - tail.size(), tail.size(), tail) != 0) return false;
    return galaxy.rfind("WorldMap", 0) != 0 && galaxy.find("FaceShip") == std::string::npos && galaxy != "FileSelect";
}

// A power-up form's own model, as a state carries it (coop_players.cpp localParts, character_looks.cpp
// coopExtraParts): Mario's or Luigi's whole-body Bee, Spring, Boo, Cloud and Rock models (a costume's
// Spring coil and Rock helmet are HopperMario / RockMario with only those shapes shown), a princess's
// Boo (the Boo enemy, Teresa) and the crown or face a costume's Boo wears (booCrownOf).
bool ghostForm(const std::string& a) {
    for (int mode : {4, 5, 6, 12, 13})
        for (bool luigi : {false, true})
            if (const char* f = coopPowerBodyArchive(mode, luigi); f && a == f) return true;
    if (a == "Teresa") return true;
    for (int c = 0; c < static_cast<int>(Character::Count); c++)
        if (const char* crown = booCrownOf(static_cast<Character>(c)); crown && a == crown) return true;
    return false;
}

// The models of a state a ghost keeps: Mario's (or Luigi's) skeleton (what a Mario ghost shows, the
// look's fallback), the Yoshi he rides, the stage's ride (a Star Ball, a Fluzzard), the character's
// own model (its costume, the mods one, its fire outfit), which its puppet has, and from ghost version 3
// the power-up forms' own models (ghostForm: the puppet gets those the run showed); the co-op bubble is
// left out.
bool ghostPart(const std::string& a, int character) {
    static const char* const kParts[] = {"Mario", "Luigi", "MarioFace", "LuigiFace", "MarioHandL", "MarioHandR", "Yoshi", "YoshiHandL", "YoshiHandR", "Tamakoro", "GliBird"};
    if (std::any_of(std::begin(kParts), std::end(kParts), [&](const char* p) { return a == p; })) return true;
    const CharacterInfo& info = characterInfo(character);
    for (const char* p : {info.costume, info.modCostume, info.modFire})
        if (p && a == p) return true;
    return ghostForm(a);
}

// Luigi's skeleton in a pose (his Cloud cap is his own): his models, or a costume character played on Luigi
bool luigiPose(const PlayerState& s) {
    bool mario = false;
    for (const CoopPart& p : s.parts) {
        if (p.archive == "Luigi" || p.archive == "LuigiFace" || p.archive == "BeeLuigi" || p.archive == "CloudLuigi" || p.archive == "HopperLuigi" || p.archive == "RockLuigi") return true;
        mario = mario || p.archive == "Mario" || p.archive == "BeeMario" || p.archive == "CloudMario" || p.archive == "HopperMario" || p.archive == "RockMario";
    }
    return !mario && characterInfo(s.characterId).luigiBase;
}

void put32(std::string& out, u32 v) {
    for (int i = 0; i < 4; i++) out += static_cast<char>(v >> (8 * i));
}
u32 get32(const std::string& in, std::size_t at) {
    u32 v = 0;
    for (int i = 0; i < 4 && at + i < in.size(); i++) v |= static_cast<u32>(static_cast<u8>(in[at + i])) << (8 * i);
    return v;
}

// A ghost file's header (its look from version 2), and where its compressed samples start.
struct GhostHeader {
    u32 version = 0, step = 0, frames = 0, count = 0;
    u64 rawSize = 0;
    std::size_t dataAt = 0;
    Machine::TimeAttackGhostLook look;
};
bool readGhostHeader(const std::string& file, GhostHeader& h) {
    std::size_t at = sizeof kGhostMagic + 6 * 4;
    if (file.size() < at || std::memcmp(file.data(), kGhostMagic, sizeof kGhostMagic) != 0) return false;
    h.version = get32(file, 8), h.step = get32(file, 12), h.frames = get32(file, 16), h.count = get32(file, 20);
    h.rawSize = get32(file, 24) | static_cast<u64>(get32(file, 28)) << 32;
    h.look = {};
    if (h.version < 1 || h.version > kGhostVersion || h.step < 1 || h.step > 60 || h.rawSize > (256u << 20)) return false;
    if (h.version >= 2) {
        if (file.size() < at + 8) return false;
        const u32 character = get32(file, at), colours = get32(file, at + 4);
        at += 8;
        h.look.character = character < static_cast<u32>(Character::Count) ? static_cast<int>(character) : 0;
        h.look.toadColour = static_cast<u8>(colours), h.look.yoshiColour = static_cast<u8>(colours >> 8);
        for (std::string* text : {&h.look.mod, &h.look.model}) {
            if (file.size() < at + 4) return false;
            const u32 n = get32(file, at);
            at += 4;
            if (n > 256 || file.size() < at + n) return false;
            text->assign(file, at, n);
            at += n;
        }
    }
    if (h.version >= 3) {  // the forms' models: their count (u32), then each archive's name (its length, u32, and bytes)
        if (file.size() < at + 4) return false;
        const u32 count = get32(file, at);
        at += 4;
        if (count > kGhostMaxForms) return false;
        for (u32 k = 0; k < count; k++) {
            if (file.size() < at + 4) return false;
            const u32 n = get32(file, at);
            at += 4;
            if (n == 0 || n > kGhostFormNameMax || file.size() < at + n) return false;
            h.look.forms.emplace_back(file, at, n);
            at += n;
        }
    }
    h.dataAt = at;
    return true;
}

// A file written whole or not at all (a .tmp, then renamed over the old one).
bool writeWhole(const fs::path& path, const std::string& bytes) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path tmp = path.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!f) return false;
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(path, ec);
        fs::rename(tmp, path, ec);
    }
    return !ec;
}

std::string readWhole(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

fs::path ghostPath(const fs::path& dir, const std::string& galaxy, s32 scenario, s32 star) {
    std::string name;
    for (char c : galaxy) name += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    return dir / "ghosts" / (name + "_" + std::to_string(scenario) + "_" + std::to_string(star) + ".ghost");
}

// The ghost's samples (CoopNet::encodeState each) packed: each its size (u32) and bytes, XORed with the
// sample before when the two are the same size.
std::string packSamples(const std::vector<std::vector<u8>>& samples) {
    std::string raw;
    const std::vector<u8>* prev = nullptr;
    for (const std::vector<u8>& s : samples) {
        put32(raw, static_cast<u32>(s.size()));
        for (std::size_t i = 0; i < s.size(); i++) raw += static_cast<char>(prev && prev->size() == s.size() ? s[i] ^ (*prev)[i] : s[i]);
        prev = &s;
    }
    return raw;
}

bool unpackSamples(const std::string& raw, u32 count, std::vector<std::vector<u8>>& out) {
    out.clear();
    std::size_t at = 0;
    for (u32 k = 0; k < count; k++) {
        if (at + 4 > raw.size()) return false;
        const u32 n = get32(raw, at);
        at += 4;
        if (n > raw.size() - at) return false;
        std::vector<u8> s(raw.begin() + static_cast<std::ptrdiff_t>(at), raw.begin() + static_cast<std::ptrdiff_t>(at + n));
        if (!out.empty() && out.back().size() == n)
            for (u32 i = 0; i < n; i++) s[i] ^= out.back()[i];
        out.push_back(std::move(s));
        at += n;
    }
    return true;
}

// Between two quaternions (x y z w), normalized.
void nlerp4(const float a[4], const float b[4], float t, float out[4]) {
    const float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    const float sb = dot < 0 ? -1.0f : 1.0f;
    float l = 0;
    for (int i = 0; i < 4; i++) out[i] = a[i] + (b[i] * sb - a[i]) * t, l += out[i] * out[i];
    l = std::sqrt(l);
    for (int i = 0; i < 4; i++) out[i] = l > 1e-6f ? out[i] / l : (i == 3 ? 1.0f : 0.0f);
}

// A joint between two (CoopJoint's fixed point: the rotation x 32767, translation x 16, scale x 4096).
CoopJoint lerpJoint(const CoopJoint& a, const CoopJoint& b, float t) {
    CoopJoint o = a;
    float qa[4], qb[4], q[4];
    for (int i = 0; i < 4; i++) qa[i] = a.q[i] / 32767.0f, qb[i] = b.q[i] / 32767.0f;
    nlerp4(qa, qb, t, q);
    for (int i = 0; i < 4; i++) o.q[i] = static_cast<s16>(std::lround(std::clamp(q[i], -1.0f, 1.0f) * 32767.0f));
    for (int i = 0; i < 3; i++) {
        o.t[i] = static_cast<s16>(std::lround(a.t[i] + (b.t[i] - a.t[i]) * t));
        o.s[i] = static_cast<u16>(std::lround(a.s[i] + (static_cast<float>(b.s[i]) - a.s[i]) * t));
    }
    return o;
}

}  // namespace

struct TimeAttackState {
    // this scene's opening: a ScenarioStarter made (and killed: its fly-in over), the last VI frame
    // the fly-in or the opening camera ran
    bool starterMade = false, starterDone = false;
    u64 introVi = 0;
    // the attempt
    u8 phase = kOff;
    std::string galaxy;
    s32 scenario = 0;
    bool whereKnown = false;
    u32 frames = 0;
    std::vector<std::vector<u8>> samples;  // its ghost samples, every kGhostStep frames
    bool recording = false;                // ... taken from its first frame (no pose then: no ghost of it)
    std::map<int, u32> lookSamples;        // ... the character each was played as (the ghost keeps the most played one)
    std::set<std::string> forms;           // ... the power-up forms' own models they show (ghostForm)
    s32 touchedStar = 0;                   // the star Mario last touched, and when (VI frame)
    u64 touchedVi = 0;
    u32 best = 0;                          // the best for this mission's star before this attempt (0: none)
    u32 result = 0, beaten = 0;
    bool newBest = false;
    // records: this profile's bests, by starKey (from records.txt)
    fs::path loadedFrom;
    bool loaded = false;
    std::map<std::string, u32> records;
    // the ghost played in this attempt (its file's samples, decoded one by one as needed)
    std::vector<std::vector<u8>> ghost;
    u32 ghostStep = kGhostStep, ghostFrames = 0;
    bool ghostLoaded = false;
    std::size_t decodedAt[2] = {~std::size_t(0), ~std::size_t(0)};
    PlayerState decoded[2];
};

void Machine::installTimeAttack() {
    mTimeAttack = std::make_shared<TimeAttackState>();
    auto ta = mTimeAttack;
    auto publish = [this] { timeAttackPublish(); };

    // A new scene: a new attempt, waiting for the stage's opening to be over (the stage and mission come
    // with Mario's first frames: timeAttackWhere).
    hook("__ct__9GameSceneFv", [ta, publish](CpuContext&) {
        ta->starterMade = ta->starterDone = false, ta->introVi = 0;
        ta->phase = kWaiting, ta->whereKnown = false, ta->galaxy.clear(), ta->scenario = 0;
        ta->frames = 0, ta->samples.clear(), ta->lookSamples.clear(), ta->forms.clear(), ta->recording = false, ta->touchedStar = 0, ta->touchedVi = 0, ta->best = ta->result = ta->beaten = 0, ta->newBest = false;
        ta->ghost.clear(), ta->ghostLoaded = false, ta->ghostFrames = 0, ta->decodedAt[0] = ta->decodedAt[1] = ~std::size_t(0);
        publish();
        return false;
    });
    // the galaxy's fly-in (ScenarioStarter: made as the stage loads, killed when it hands over) and the
    // mission's opening camera
    hook("__ct__15ScenarioStarterFPCc", [ta](CpuContext&) {
        ta->starterMade = true;
        return false;
    });
    hook("kill__15ScenarioStarterFv", [ta](CpuContext&) {
        ta->starterDone = true;
        return false;
    });
    for (const char* fn : {"exeWaitToStart__15ScenarioStarterFv", "exeCinemaFrameBlank__15ScenarioStarterFv", "exeRailMove__15ScenarioStarterFv",
                           "exeRailMoveCanceled__15ScenarioStarterFv", "exeShowWelcomeLayout__15ScenarioStarterFv", "exeScenarioOpeningCamera__9GameSceneFv"})
        hook(fn, [this, ta](CpuContext&) {
            ta->introVi = mMmio.viFrames();
            return false;
        });

    // The star touched: the attempt's end. A new best is kept with its ghost.
    auto finish = [this, ta, publish](s32 star) {
        if (ta->phase != kRunning || !ta->whereKnown || !timeAttackOn()) return;
        if (star <= 0) star = ta->scenario;
        ta->phase = kFinished;
        const std::string key = starKey(ta->galaxy, ta->scenario, star);
        const auto it = ta->records.find(key);
        ta->result = ta->frames;
        ta->beaten = it != ta->records.end() ? it->second : 0;
        ta->newBest = !ta->beaten || ta->result < ta->beaten;
        char line[160];
        std::snprintf(line, sizeof line, "[time attack] %s star %d in %u frames (best %u)%s", ta->galaxy.c_str(), star, ta->result, ta->beaten, ta->newBest ? ": a new best" : "");
        log(line);
        if (ta->newBest) ta->records[key] = ta->result;
        if (ta->newBest && !timeAttackDir.empty()) {
            std::string text = "# Cosmic Co-op Time Attack: personal bests (galaxy, mission, star, frames at 60 a second)\nversion=" + std::to_string(kRecordsVersion) + "\n";
            for (const auto& [k, f] : ta->records) text += k + " " + std::to_string(f) + "\n";
            if (!writeWhole(timeAttackDir / "records.txt", text)) log("[time attack] " + (timeAttackDir / "records.txt").string() + " can't be written");
            if (ta->recording && !ta->samples.empty() && ta->result <= kGhostMaxFrames) {
                const std::string raw = packSamples(ta->samples);
                std::string packed(ZSTD_compressBound(raw.size()), '\0');
                const std::size_t n = ZSTD_compress(packed.data(), packed.size(), raw.data(), raw.size(), 6);
                if (!ZSTD_isError(n)) {
                    std::string file(kGhostMagic, sizeof kGhostMagic);
                    put32(file, kGhostVersion), put32(file, kGhostStep), put32(file, ta->result), put32(file, static_cast<u32>(ta->samples.size()));
                    put32(file, static_cast<u32>(raw.size())), put32(file, static_cast<u32>(static_cast<u64>(raw.size()) >> 32));
                    // its look: the character most of the run was played as, this player's colours, and
                    // for a mod's character its mod and model (its Custom slot may differ next time)
                    int character = 0;
                    u32 most = 0;
                    for (const auto& [ch, k] : ta->lookSamples)
                        if (k > most) character = ch, most = k;
                    const u32 toad = static_cast<u32>(std::clamp(qolValue(Qol::ToadColor), 0, 255)), yoshi = static_cast<u32>(std::clamp(qolValue(Qol::YoshiColor), 0, 255));
                    put32(file, static_cast<u32>(character)), put32(file, toad | yoshi << 8);
                    std::string mod, model;
                    if (isCustomCharacter(character) && characterInfo(character).costume)
                        mod = customCharacterFolder(character).filename().string().substr(0, 256), model = std::string(characterInfo(character).costume).substr(0, 256);
                    for (const std::string* text : {&mod, &model}) put32(file, static_cast<u32>(text->size())), file += *text;
                    // (version 3) the forms' models the samples show, for the puppet to build as the stage loads
                    put32(file, static_cast<u32>(ta->forms.size()));
                    for (const std::string& f : ta->forms) put32(file, static_cast<u32>(f.size())), file += f;
                    file.append(packed.data(), n);
                    const fs::path path = ghostPath(timeAttackDir, ta->galaxy, ta->scenario, star);
                    if (writeWhole(path, file)) log("[time attack] ghost kept: " + path.filename().string() + ", " + std::to_string(file.size() / 1024) + " KB");
                    else log("[time attack] " + path.string() + " can't be written");
                }
            }
        }
        ta->samples.clear();
        publish();
    };
    // The touch names the star; the game takes it with the star-get demo it then asks for (a touch it
    // doesn't take, a star not out yet, asks for none). A star kept by Odyssey mode or non-stop Green
    // Stars asks for no demo (qol_hooks.cpp answers the touch itself): with those on, the touch ends it.
    hook("receiveOtherMsg__9PowerStarFUlP9HitSensorP9HitSensor", [this, ta, finish](CpuContext& c) {
        if (c.gpr[4] != kMsgAutoRushBegin || !mMem->isMapped(c.gpr[3] + kPowerStarId, 4)) return false;
        ta->touchedStar = static_cast<s32>(mMem->read32(c.gpr[3] + kPowerStarId)), ta->touchedVi = mMmio.viFrames();
        if (qolValue(Qol::Odyssey) != 0 || qolValue(Qol::NonStopGreen) != 0) finish(ta->touchedStar);
        return false;
    });
    for (const char* fn : {"requestPowerStarGetDemo__9GameSceneFv", "requestGrandStarGetDemo__9GameSceneFv", "requestPowerStarGetDemo__17GameSceneFunctionFv",
                           "requestGrandStarGetDemo__17GameSceneFunctionFv", "requestPowerStarGetDemo__2MRFv", "requestGrandStarGetDemo__2MRFv"})
        hook(fn, [this, ta, finish](CpuContext&) {
            finish(ta->touchedVi && mMmio.viFrames() <= ta->touchedVi + 10 ? ta->touchedStar : 0);
            return false;
        });
}

// This profile's records (read once, again when the folder changes), and the star whose best and
// ghost a mission plays against: the mission's own star's (its number), else its quickest star's.
// Returns that best (0: none).
u32 Machine::timeAttackBestOf(const std::string& galaxy, s32 scenario, s32& star) {
    TimeAttackState* ta = mTimeAttack.get();
    star = scenario;
    if (!ta || timeAttackDir.empty()) return 0;
    if (!ta->loaded || ta->loadedFrom != timeAttackDir) {
        ta->loaded = true, ta->loadedFrom = timeAttackDir, ta->records.clear();
        std::istringstream in(readWhole(timeAttackDir / "records.txt"));
        int version = 0;
        for (std::string line; std::getline(in, line);) {
            if (line.empty() || line[0] == '#') continue;
            if (line.rfind("version=", 0) == 0) {
                version = std::atoi(line.c_str() + 8);
                continue;
            }
            std::istringstream l(line);
            std::string g;
            s32 sc = 0, st = 0;
            u32 frames = 0;
            if (version == static_cast<int>(kRecordsVersion) && (l >> g >> sc >> st >> frames) && frames > 0) ta->records[starKey(g, sc, st)] = frames;
        }
        log("[time attack] " + std::to_string(ta->records.size()) + " personal best(s) in " + (timeAttackDir / "records.txt").string());
    }
    auto best = ta->records.find(starKey(galaxy, scenario, scenario));
    if (best == ta->records.end()) {
        const std::string prefix = galaxy + " " + std::to_string(scenario) + " ";
        for (auto it = ta->records.lower_bound(prefix); it != ta->records.end() && it->first.rfind(prefix, 0) == 0; ++it)
            if (best == ta->records.end() || it->second < best->second) best = it, star = std::atoi(it->first.c_str() + prefix.size());
    }
    return best != ta->records.end() ? best->second : 0;
}

bool Machine::timeAttackGhostLook(const std::string& galaxy, s32 scenario, TimeAttackGhostLook& out) {
    out = {};
    if (!mTimeAttack || !timedStage(galaxy, scenario)) return false;
    s32 star = scenario;
    if (!timeAttackBestOf(galaxy, scenario, star)) return false;
    // (the header only: the samples are read by timeAttackWhere, once the attempt's stage is known)
    std::ifstream f(ghostPath(timeAttackDir, galaxy, scenario, star), std::ios::binary);
    std::string head(sizeof kGhostMagic + 6 * 4 + 8 + 2 * (4 + 256) + 4 + kGhostMaxForms * (4 + kGhostFormNameMax), '\0');
    f.read(head.data(), static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<std::size_t>(std::max<std::streamsize>(f.gcount(), 0)));
    GhostHeader h;
    if (!readGhostHeader(head, h)) return false;
    out = h.look;
    return true;
}

void Machine::timeAttackWhere(const std::string& galaxy, s32 scenario) {
    TimeAttackState* ta = mTimeAttack.get();
    if (!ta || (ta->whereKnown && galaxy == ta->galaxy && scenario == ta->scenario)) return;
    ta->galaxy = galaxy, ta->scenario = scenario, ta->whereKnown = !galaxy.empty();
    if (!ta->whereKnown || !timedStage(galaxy, scenario) || timeAttackDir.empty()) return;
    // the best to beat and its ghost
    s32 star = scenario;
    ta->best = timeAttackBestOf(galaxy, scenario, star);
    ta->ghost.clear(), ta->ghostLoaded = false, ta->decodedAt[0] = ta->decodedAt[1] = ~std::size_t(0);
    if (!ta->best) return;
    const std::string file = readWhole(ghostPath(timeAttackDir, galaxy, scenario, star));
    GhostHeader h;
    if (!readGhostHeader(file, h)) return;
    std::string raw(static_cast<std::size_t>(h.rawSize), '\0');
    const std::size_t n = ZSTD_decompress(raw.data(), raw.size(), file.data() + h.dataAt, file.size() - h.dataAt);
    if (ZSTD_isError(n) || n != h.rawSize || !unpackSamples(raw, h.count, ta->ghost)) {
        ta->ghost.clear();
        log("[time attack] the ghost of " + galaxy + " " + std::to_string(scenario) + " can't be read");
        return;
    }
    ta->ghostStep = h.step, ta->ghostFrames = h.frames, ta->ghostLoaded = !ta->ghost.empty();
    log("[time attack] ghost of " + galaxy + " " + std::to_string(scenario) + ": " + std::to_string(h.count) + " samples (version " + std::to_string(h.version) + ", character " +
        std::to_string(h.look.character) + (h.look.model.empty() ? "" : ", mod " + h.look.mod + " model " + h.look.model) + (h.look.forms.empty() ? "" : ", " + std::to_string(h.look.forms.size()) + " form model(s)") + ")");
}

void Machine::timeAttackFrame(u32 actor, const PlayerState* pose) {
    TimeAttackState* ta = mTimeAttack.get();
    if (!ta) return;
    if (!timeAttackOn()) {  // (turned off, or a session began: nothing is timed until the next scene)
        if (ta->phase != kOff) ta->phase = kOff, ta->samples.clear();
    } else if (ta->whereKnown && timedStage(ta->galaxy, ta->scenario)) {
        const u64 vi = mMmio.viFrames();
        const bool dead = mMem->isMapped(actor + kMarioDeathCount, 4) && (mMem->read32(actor + kMarioLife) == 0 || mMem->read32(actor + kMarioDeathCount) != 0);
        if (ta->phase == kWaiting) {
            // the opening over: the fly-in killed (or not run for half a second), the opening camera
            // not running, and no cutscene
            const bool flyIn = ta->starterMade && !ta->starterDone && !(ta->introVi && vi > ta->introVi + 30);
            const bool demo = mDemoDirector && vi <= mDemoDirVi + 2 && mMem->isMapped(mDemoDirector + kDemoActive, 1) && mMem->read8(mDemoDirector + kDemoActive) != 0;
            if (!flyIn && vi > ta->introVi + 2 && !demo && !dead) {
                ta->phase = kRunning, ta->frames = 0, ta->samples.clear(), ta->lookSamples.clear(), ta->forms.clear(), ta->recording = pose != nullptr;
                log("[time attack] " + ta->galaxy + " " + std::to_string(ta->scenario) + ": go");
            }
        }
        if (ta->phase == kRunning && dead) {
            ta->phase = kDied, ta->samples.clear();
            log("[time attack] died: the attempt ends");
        } else if (ta->phase == kRunning) {
            // this frame's pose (its sample before the count goes on: sample k is frame k * step)
            if (ta->recording && ta->frames % kGhostStep == 0 && ta->frames < kGhostMaxFrames) {
                if (pose) {
                    PlayerState s = *pose;
                    s.playerId = 0, s.tick = ta->frames, s.sounds.clear();
                    std::erase_if(s.parts, [&](const CoopPart& p) { return !ghostPart(p.archive, pose->characterId); });
                    // (the forms the sample carries: encodeState keeps the first kCoopMaxParts)
                    for (std::size_t k = 0; k < s.parts.size() && k < kCoopMaxParts; k++)
                        if (ghostForm(s.parts[k].archive) && s.parts[k].archive.size() <= kGhostFormNameMax && ta->forms.size() < kGhostMaxForms) ta->forms.insert(s.parts[k].archive);
                    // (and the accessory of the form it is in, Bee's wings or Cloud's cap: listed for the
                    // ghost to build, never in the samples; it is derived from the form and pose as it plays)
                    if (const char* acc = coopAccessoryArchive(pose->powerUpId, luigiPose(*pose)); acc && ta->forms.size() < kGhostMaxForms) ta->forms.insert(acc);
                    ta->samples.push_back(CoopNet::encodeState(s));
                    ta->lookSamples[pose->characterId]++;
                } else {
                    ta->samples.push_back(ta->samples.back());  // (no pose this frame: the last again)
                }
            }
            ta->frames++;
        }
    }
    timeAttackPublish();
}

// What the frontend's readout shows (timeAttackView), from the guest thread.
void Machine::timeAttackPublish() {
    const TimeAttackState* ta = mTimeAttack.get();
    if (!ta) return;
    TimeAttackView v;
    v.phase = timeAttackOn() && ta->whereKnown && timedStage(ta->galaxy, ta->scenario) ? ta->phase : 0;
    v.frames = ta->frames, v.best = ta->best, v.result = ta->result, v.beaten = ta->beaten, v.newBest = ta->newBest;
    v.ghost = ta->ghostLoaded && timeAttackGhostWanted();
    v.galaxy = ta->galaxy, v.scenario = ta->scenario;
    std::lock_guard<std::mutex> g(mTimeAttackLock);
    mTimeAttackView = std::move(v);
}

bool Machine::timeAttackGhost(PlayerState& out) {
    TimeAttackState* ta = mTimeAttack.get();
    if (!ta || !ta->ghostLoaded || !timeAttackGhostWanted() || (ta->phase != kRunning && ta->phase != kWaiting)) return false;
    // waiting: at its start; running: where it was this many frames in (at its end it stays where it got the star)
    const u32 f = ta->phase == kRunning ? ta->frames : 0;
    const std::size_t last = ta->ghost.size() - 1;
    const std::size_t i = std::min<std::size_t>(f / ta->ghostStep, last), j = std::min(i + 1, last);
    const float t = i == j ? 0.0f : static_cast<float>(f % ta->ghostStep) / static_cast<float>(ta->ghostStep);
    // the two samples around it, decoded (kept: the next frame mostly wants the same ones)
    auto get = [ta](std::size_t k) -> const PlayerState* {
        for (int s = 0; s < 2; s++)
            if (ta->decodedAt[s] == k) return &ta->decoded[s];
        const int s = ta->decodedAt[0] < ta->decodedAt[1] ? 0 : 1;  // (the older one goes)
        ta->decodedAt[s] = ~std::size_t(0);
        if (!CoopNet::decodeState(ta->ghost[k].data(), ta->ghost[k].size(), ta->decoded[s])) return nullptr;
        ta->decodedAt[s] = k;
        return &ta->decoded[s];
    };
    const PlayerState* a = get(i);
    const PlayerState* b = a ? get(j) : nullptr;
    if (!a || !b) return false;
    out = t < 0.5f ? *a : *b;  // (flags, power-up, face and hand poses: the nearer one)
    if (t <= 0.0f) return true;
    for (int k = 0; k < 3; k++) out.pos[k] = a->pos[k] + (b->pos[k] - a->pos[k]) * t;
    nlerp4(a->rotQuat, b->rotQuat, t, out.rotQuat);
    out.scale = a->scale + (b->scale - a->scale) * t;
    if (a->parts.size() == b->parts.size())
        for (std::size_t p = 0; p < a->parts.size() && p < out.parts.size(); p++) {
            const CoopPart &pa = a->parts[p], &pb = b->parts[p];
            if (pa.archive != pb.archive || pa.joints.size() != pb.joints.size() || out.parts[p].archive != pa.archive) continue;
            for (std::size_t q = 0; q < pa.joints.size(); q++) out.parts[p].joints[q] = lerpJoint(pa.joints[q], pb.joints[q], t);
        }
    return true;
}

}  // namespace g2c
