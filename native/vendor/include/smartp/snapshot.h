// SmartP v2 — Pure C++17 battle snapshot data contract + built-in minimal JSON codec.
// ZERO <windows.h>, ZERO raw game pointers, ZERO third-party JSON dependencies.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace smartp {

enum class EncounterType : uint8_t {
    Unknown = 0,
    Normal = 1,
    AbnormalityFocused = 2
};

enum class AutoSelectMode : uint8_t {
    WinRate = 0,
    MaxDamage = 1
};

enum class DefenseType : uint8_t {
    Attack = 0,
    Guard = 1,
    Evade = 2,
    Counter = 3
};

enum class CoinOp : uint8_t {
    Add = 0,
    Sub = 1,
    Mul = 2
};

struct CoinView {
    CoinOp op = CoinOp::Add;
    int power = 0; // For Sub coins, magnitude is subtracted regardless of sign.
};

struct SkillView {
    int id = 0;
    int slotIndex = -1;
    int tier = 1; // 1, 2, 3
    DefenseType defType = DefenseType::Attack;
    std::string sinAffinity; // e.g. "ENVY", "WRATH", "LUST", "SLOTH", "GLUTTONY", "GLOOM", "PRIDE"
    int basePower = 0;
    std::vector<CoinView> coins;
    bool canDuel = true;
    bool usable = true;
    bool targetFixed = false;
    bool isDefenseSlot = false;

    // Optional extensions (defaulted for full compatibility):
    int skillLevelCorrection = 0;
    std::vector<std::string> tags; // e.g. "ChargeSpend", "TremorBurst", "SinkingDeluge"
    // Optional provider-resolved count events, in execution order (-1 per hit,
    // positive when count is granted). Empty means use conservative skill data.
    std::vector<int> ruptureSequence, sinkingSequence;
    bool IsEgo() const noexcept { return HasTag("EgoAwakening") || HasTag("EgoCorrosion") || id / 1000000 == 2; }

    bool IsAttack() const noexcept { return defType == DefenseType::Attack; }
    bool IsDefense() const noexcept { return defType != DefenseType::Attack; }

    bool HasTag(const std::string& tag) const noexcept {
        for (const auto& t : tags) {
            if (t == tag) return true;
        }
        return false;
    }
};

// BuffView convention (verified against Limbus Company BuffModel):
//   stack   : BuffModel.GetCurrentStack() — Potency ("强度") for dual-value statuses (Breath/Charge/Vibration/Sinking),
//             or primary value ("层数") for single-value buffs/stances (Agility/EnhanceZilu/NoirShieldUpDonQuixote/etc.).
//   turn    : BuffModel.GetCurrentTurn() — Count ("层数/回合") for dual-value statuses (e.g., Charge Count 0..20).
//   potency : optional explicit potency; if 0, GetBuffPotency() falls back to stack.
struct BuffView {
    std::string keyword;
    int stack = 0;
    int turn = 0;
    int potency = 0;
    bool active = true;
};

struct UnitView {
    int unitId = 0;
    uint64_t instanceId = 0;
    int personalityId = 0;
    bool isAlly = false;
    bool isAssistance = false;
    int hp = 0;
    int maxHp = 0;
    int sp = 0;
    bool alive = true;
    bool staggered = false;
    bool panic = false;
    bool canAct = true;
    int speed = 0;
    int offenseLevel = 0;
    int defenseLevel = 0;
    std::vector<std::string> keywords;
    std::vector<BuffView> buffs;

    // Optional runtime state flags (defaulted):
    int remainingCounters = 1;          // 1 = standard single counter remaining; >1 = spare; 0 = depleted
    bool cocoonPassiveConsumed = false; // 10816 Red-faction Ishmael once-per-battle death prevent used
    bool reloadTriggered = false;       // 10512 Thumb Meursault first-guard reload already triggered

    bool HasKeyword(const std::string& kw) const noexcept {
        for (const auto& k : keywords) {
            if (k == kw) return true;
        }
        return false;
    }

    const BuffView* FindBuff(const std::string& kw) const noexcept {
        for (const auto& b : buffs) {
            if (b.active && b.keyword == kw) return &b;
        }
        return nullptr;
    }

    int GetBuffStack(const std::string& kw) const noexcept {
        const BuffView* b = FindBuff(kw);
        return b ? b->stack : 0;
    }

    int GetBuffTurn(const std::string& kw) const noexcept {
        const BuffView* b = FindBuff(kw);
        return b ? b->turn : 0;
    }

    int GetBuffPotency(const std::string& kw) const noexcept {
        const BuffView* b = FindBuff(kw);
        if (!b) return 0;
        return b->potency != 0 ? b->potency : b->stack;
    }

    bool HasActiveBuff(const std::string& kw) const noexcept {
        const BuffView* b = FindBuff(kw);
        return b && (b->stack > 0 || b->potency > 0 || b->turn > 0);
    }

    bool IsActionable() const noexcept {
        return alive && !staggered && !panic && canAct;
    }
};

struct SlotView {
    int slotId = 0;
    uint64_t ownerInstanceId = 0;
    int ownerPersonalityId = 0;
    bool isAlly = false;
    int speed = 0;
    std::vector<SkillView> availableSkills;
    int equippedDefenseSkillIndex = -1;
    std::vector<int> currentTargetSlotIds;
    SkillView enemyPlannedSkill;

    // Optional extensions (defaulted):
    bool hasEnemyPlannedSkill = false;
    int bottomSkillTier = 0;
    uint64_t partInstanceId = 0; // Optional separate UnitView for a focused enemy part.

    const SkillView* GetEnemyPlannedSkill() const noexcept {
        if (hasEnemyPlannedSkill || enemyPlannedSkill.id != 0 ||
            enemyPlannedSkill.basePower > 0 || !enemyPlannedSkill.coins.empty()) {
            return &enemyPlannedSkill;
        }
        if (!availableSkills.empty()) {
            return &availableSkills[0];
        }
        return nullptr;
    }
};

struct Snapshot {
    int round = 1;
    EncounterType encounterType = EncounterType::AbnormalityFocused;
    bool isSchemaBuildMode = false;
    bool hasThreatData = true;
    bool hasBuffData = true;
    bool hasAwakenData = true;
    std::vector<SlotView> mySlots;
    std::vector<SlotView> enemySlots;
    std::vector<UnitView> units;
    std::map<int, std::vector<int>> threatIndex; // enemySlotId -> vector<mySlotId>

    // Optional extensions (defaulted):
    bool hasDeathPreventData = true;
    int envyResonanceCount = 0;
    int envyAbsoluteResonanceTotal = 0;

    const UnitView* FindUnitByInstance(uint64_t instanceId) const noexcept {
        for (const auto& u : units) {
            if (u.instanceId == instanceId) return &u;
        }
        return nullptr;
    }

    const UnitView* FindUnitForSlot(const SlotView& slot) const noexcept {
        if (!slot.isAlly && slot.partInstanceId != 0) {
            if (const UnitView* part = FindUnitByInstance(slot.partInstanceId)) return part;
        }
        if (slot.ownerInstanceId != 0) {
            if (const UnitView* u = FindUnitByInstance(slot.ownerInstanceId)) {
                return u;
            }
        }
        for (const auto& u : units) {
            if (u.isAlly == slot.isAlly && slot.ownerPersonalityId != 0 &&
                u.personalityId == slot.ownerPersonalityId) {
                return &u;
            }
        }
        return nullptr;
    }

    const SlotView* FindEnemySlot(int slotId) const noexcept {
        for (const auto& s : enemySlots) {
            if (s.slotId == slotId) return &s;
        }
        return nullptr;
    }

    const SlotView* FindMySlot(int slotId) const noexcept {
        for (const auto& s : mySlots) {
            if (s.slotId == slotId) return &s;
        }
        return nullptr;
    }

    std::map<int, std::vector<int>> BuildEffectiveThreatIndex() const {
        if (!threatIndex.empty()) return threatIndex;
        std::map<int, std::vector<int>> derived;
        for (const auto& es : enemySlots) {
            if (!es.currentTargetSlotIds.empty()) {
                derived[es.slotId] = es.currentTargetSlotIds;
            }
        }
        return derived;
    }

    void RebuildThreatIndexFromTargets() {
        threatIndex.clear();
        for (const auto& es : enemySlots) {
            if (!es.currentTargetSlotIds.empty()) {
                threatIndex[es.slotId] = es.currentTargetSlotIds;
            }
        }
    }

    bool HasTeamPersonality(int pid) const noexcept {
        for (const auto& u : units) {
            if (u.isAlly && u.alive && u.personalityId == pid) return true;
        }
        return false;
    }

    bool HasTeamKeyword(const std::string& kw) const noexcept {
        for (const auto& u : units) {
            if (u.isAlly && u.alive && u.HasKeyword(kw)) return true;
        }
        return false;
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// String helpers for enums
// ─────────────────────────────────────────────────────────────────────────────
inline const char* EncounterTypeToString(EncounterType t) noexcept {
    switch (t) {
        case EncounterType::Normal:             return "Normal";
        case EncounterType::AbnormalityFocused: return "AbnormalityFocused";
        default:                                return "Unknown";
    }
}

inline const char* AutoSelectModeToString(AutoSelectMode m) noexcept {
    switch (m) {
        case AutoSelectMode::MaxDamage: return "MaxDamage";
        default:                        return "WinRate";
    }
}

inline const char* DefenseTypeToString(DefenseType d) noexcept {
    switch (d) {
        case DefenseType::Guard:   return "Guard";
        case DefenseType::Evade:   return "Evade";
        case DefenseType::Counter: return "Counter";
        default:                   return "Attack";
    }
}

inline const char* CoinOpToString(CoinOp op) noexcept {
    switch (op) {
        case CoinOp::Sub: return "Sub";
        case CoinOp::Mul: return "Mul";
        default:          return "Add";
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Built-in minimal JSON codec (hand-written C++17 STL, zero external libs)
// ─────────────────────────────────────────────────────────────────────────────
namespace detail {

inline std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

inline std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    const char hex[] = "0123456789abcdef";
                    buf[0] = '\\'; buf[1] = 'u'; buf[2] = '0'; buf[3] = '0';
                    buf[4] = hex[(c >> 4) & 0xF];
                    buf[5] = hex[c & 0xF];
                    buf[6] = '\0';
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

struct JsonValue {
    enum class Type : uint8_t { Null, Bool, Int, Double, String, Array, Object };
    Type type = Type::Null;
    bool boolVal = false;
    int64_t intVal = 0;
    double doubleVal = 0.0;
    std::string strVal;
    std::vector<JsonValue> arrVal;
    std::map<std::string, JsonValue> objVal;

    const JsonValue* Get(const std::string& key) const noexcept {
        if (type != Type::Object) return nullptr;
        auto it = objVal.find(key);
        return it == objVal.end() ? nullptr : &it->second;
    }

    bool AsBool(bool def = false) const noexcept {
        if (type == Type::Bool) return boolVal;
        if (type == Type::Int) return intVal != 0;
        return def;
    }

    int64_t AsInt64(int64_t def = 0) const noexcept {
        if (type == Type::Int) return intVal;
        if (type == Type::Double) return static_cast<int64_t>(doubleVal);
        if (type == Type::Bool) return boolVal ? 1 : 0;
        if (type == Type::String && !strVal.empty()) {
            char* endp = nullptr;
            long long v = std::strtoll(strVal.c_str(), &endp, 10);
            if (endp && *endp == '\0') return static_cast<int64_t>(v);
        }
        return def;
    }

    int AsInt(int def = 0) const noexcept {
        return static_cast<int>(AsInt64(def));
    }

    uint64_t AsUInt64(uint64_t def = 0) const noexcept {
        if (type == Type::Int && intVal >= 0) return static_cast<uint64_t>(intVal);
        if (type == Type::String && !strVal.empty()) {
            char* endp = nullptr;
            unsigned long long v = std::strtoull(strVal.c_str(), &endp, 10);
            if (endp && *endp == '\0') return static_cast<uint64_t>(v);
        }
        return def;
    }

    std::string AsString(const std::string& def = "") const {
        if (type == Type::String) return strVal;
        return def;
    }
};

class MiniJsonParser {
public:
    explicit MiniJsonParser(const std::string& src) : src_(src) {}

    bool Parse(JsonValue& out, std::string& err) {
        SkipWs();
        // Skip UTF-8 BOM if present.
        if (pos_ + 3 <= src_.size() &&
            static_cast<unsigned char>(src_[pos_]) == 0xEF &&
            static_cast<unsigned char>(src_[pos_ + 1]) == 0xBB &&
            static_cast<unsigned char>(src_[pos_ + 2]) == 0xBF) {
            pos_ += 3;
            SkipWs();
        }
        if (!ParseValue(out, err)) return false;
        SkipWs();
        if (pos_ != src_.size()) {
            err = "Unexpected trailing characters at byte " + std::to_string(pos_);
            return false;
        }
        return true;
    }

private:
    void SkipWs() {
        while (pos_ < src_.size()) {
            const unsigned char c = static_cast<unsigned char>(src_[pos_]);
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool ParseValue(JsonValue& out, std::string& err) {
        SkipWs();
        if (pos_ >= src_.size()) {
            err = "Unexpected end of JSON input";
            return false;
        }
        const char c = src_[pos_];
        if (c == '{') return ParseObject(out, err);
        if (c == '[') return ParseArray(out, err);
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return ParseString(out.strVal, err);
        }
        if (c == 't' && src_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out.type = JsonValue::Type::Bool;
            out.boolVal = true;
            return true;
        }
        if (c == 'f' && src_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out.type = JsonValue::Type::Bool;
            out.boolVal = false;
            return true;
        }
        if (c == 'n' && src_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out.type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return ParseNumber(out, err);
        }
        err = std::string("Unexpected token '") + c + "' at byte " + std::to_string(pos_);
        return false;
    }

    bool ParseObject(JsonValue& out, std::string& err) {
        ++pos_; // '{'
        out.type = JsonValue::Type::Object;
        out.objVal.clear();
        SkipWs();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < src_.size()) {
            SkipWs();
            if (pos_ >= src_.size() || src_[pos_] != '"') {
                err = "Expected string key in object at byte " + std::to_string(pos_);
                return false;
            }
            std::string key;
            if (!ParseString(key, err)) return false;
            SkipWs();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                err = "Expected ':' after object key at byte " + std::to_string(pos_);
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!ParseValue(val, err)) return false;
            out.objVal[std::move(key)] = std::move(val);
            SkipWs();
            if (pos_ < src_.size() && src_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                return true;
            }
            err = "Expected ',' or '}' in object at byte " + std::to_string(pos_);
            return false;
        }
        err = "Unterminated object";
        return false;
    }

    bool ParseArray(JsonValue& out, std::string& err) {
        ++pos_; // '['
        out.type = JsonValue::Type::Array;
        out.arrVal.clear();
        SkipWs();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < src_.size()) {
            JsonValue elem;
            if (!ParseValue(elem, err)) return false;
            out.arrVal.push_back(std::move(elem));
            SkipWs();
            if (pos_ < src_.size() && src_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                return true;
            }
            err = "Expected ',' or ']' in array at byte " + std::to_string(pos_);
            return false;
        }
        err = "Unterminated array";
        return false;
    }

    static void AppendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool ParseString(std::string& out, std::string& err) {
        ++pos_; // '"'
        out.clear();
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    err = "Unterminated escape sequence";
                    return false;
                }
                char esc = src_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) {
                            err = "Incomplete \\u escape";
                            return false;
                        }
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = src_[pos_++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(10 + h - 'a');
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(10 + h - 'A');
                            else {
                                err = "Invalid hex digit in \\u escape";
                                return false;
                            }
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default:
                        err = std::string("Unknown escape '\\") + esc + "'";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated string";
        return false;
    }

    bool ParseNumber(JsonValue& out, std::string& err) {
        const size_t start = pos_;
        bool isFloat = false;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
            err = "Invalid number at byte " + std::to_string(start);
            return false;
        }
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            isFloat = true;
            ++pos_;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            isFloat = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        const std::string numStr = src_.substr(start, pos_ - start);
        if (isFloat) {
            out.type = JsonValue::Type::Double;
            out.doubleVal = std::strtod(numStr.c_str(), nullptr);
        } else {
            out.type = JsonValue::Type::Int;
            out.intVal = static_cast<int64_t>(std::strtoll(numStr.c_str(), nullptr, 10));
        }
        return true;
    }

    const std::string& src_;
    size_t pos_ = 0;
};

inline EncounterType ParseEncounterType(const JsonValue& v) {
    if (v.type == JsonValue::Type::Int) {
        if (v.intVal == 1) return EncounterType::Normal;
        if (v.intVal == 2) return EncounterType::AbnormalityFocused;
        return EncounterType::Unknown;
    }
    const std::string s = ToLowerAscii(v.AsString());
    if (s == "normal" || s == "general") return EncounterType::Normal;
    if (s == "abnormalityfocused" || s == "focused" || s == "abnormality") {
        return EncounterType::AbnormalityFocused;
    }
    return EncounterType::Unknown;
}

inline DefenseType ParseDefenseType(const JsonValue& v) {
    if (v.type == JsonValue::Type::Int) {
        switch (v.intVal) {
            case 1: return DefenseType::Guard;
            case 2: return DefenseType::Evade;
            case 3: return DefenseType::Counter;
            default: return DefenseType::Attack;
        }
    }
    const std::string s = ToLowerAscii(v.AsString());
    if (s == "guard") return DefenseType::Guard;
    if (s == "evade") return DefenseType::Evade;
    if (s == "counter") return DefenseType::Counter;
    return DefenseType::Attack;
}

inline CoinOp ParseCoinOp(const JsonValue& v) {
    if (v.type == JsonValue::Type::Int) {
        if (v.intVal == 1) return CoinOp::Sub;
        if (v.intVal == 2) return CoinOp::Mul;
        return CoinOp::Add;
    }
    const std::string s = ToLowerAscii(v.AsString());
    if (s == "sub" || s == "minus" || s == "-") return CoinOp::Sub;
    if (s == "mul" || s == "*") return CoinOp::Mul;
    return CoinOp::Add;
}

inline SkillView ParseSkillView(const JsonValue& obj) {
    SkillView sk;
    if (obj.type != JsonValue::Type::Object) return sk;
    if (const auto* v = obj.Get("id")) sk.id = v->AsInt();
    if (const auto* v = obj.Get("slotIndex")) sk.slotIndex = v->AsInt(-1);
    if (const auto* v = obj.Get("tier")) sk.tier = v->AsInt(1);
    if (const auto* v = obj.Get("defType")) sk.defType = ParseDefenseType(*v);
    if (const auto* v = obj.Get("sinAffinity")) sk.sinAffinity = v->AsString();
    if (const auto* v = obj.Get("basePower")) sk.basePower = v->AsInt();
    if (const auto* v = obj.Get("canDuel")) sk.canDuel = v->AsBool(true);
    if (const auto* v = obj.Get("usable")) sk.usable = v->AsBool(true);
    if (const auto* v = obj.Get("targetFixed")) sk.targetFixed = v->AsBool(false);
    if (const auto* v = obj.Get("isDefenseSlot")) sk.isDefenseSlot = v->AsBool(false);
    if (const auto* v = obj.Get("skillLevelCorrection")) sk.skillLevelCorrection = v->AsInt(0);
    auto readEvents = [&](const char* key, std::vector<int>& out) {
        const auto* a = obj.Get(key);
        if (!a || a->type != JsonValue::Type::Array || a->arrVal.size() > 128) return;
        for (const auto& e : a->arrVal) {
            if (e.type != JsonValue::Type::Int || e.intVal < -99 || e.intVal > 99) { out.clear(); return; }
            out.push_back(e.AsInt());
        }
    };
    readEvents("ruptureSequence", sk.ruptureSequence);
    readEvents("sinkingSequence", sk.sinkingSequence);
    if (const auto* arr = obj.Get("coins")) {
        if (arr->type == JsonValue::Type::Array) {
            for (const auto& c : arr->arrVal) {
                CoinView cv;
                if (const auto* opv = c.Get("op")) cv.op = ParseCoinOp(*opv);
                if (const auto* pv = c.Get("power")) cv.power = pv->AsInt();
                else if (const auto* sv = c.Get("scale")) cv.power = sv->AsInt();
                sk.coins.push_back(cv);
            }
        }
    }
    if (const auto* arr = obj.Get("tags")) {
        if (arr->type == JsonValue::Type::Array) {
            for (const auto& t : arr->arrVal) {
                if (t.type == JsonValue::Type::String) sk.tags.push_back(t.strVal);
            }
        }
    }
    return sk;
}

inline SlotView ParseSlotView(const JsonValue& obj, bool defaultAlly) {
    SlotView sl;
    sl.isAlly = defaultAlly;
    if (obj.type != JsonValue::Type::Object) return sl;
    if (const auto* v = obj.Get("slotId")) sl.slotId = v->AsInt();
    if (const auto* v = obj.Get("ownerInstanceId")) sl.ownerInstanceId = v->AsUInt64();
    if (const auto* v = obj.Get("ownerPersonalityId")) sl.ownerPersonalityId = v->AsInt();
    if (const auto* v = obj.Get("isAlly")) sl.isAlly = v->AsBool(defaultAlly);
    if (const auto* v = obj.Get("speed")) sl.speed = v->AsInt();
    if (const auto* v = obj.Get("equippedDefenseSkillIndex")) sl.equippedDefenseSkillIndex = v->AsInt(-1);
    if (const auto* v = obj.Get("bottomSkillTier")) sl.bottomSkillTier = v->AsInt(0);
    if (const auto* v = obj.Get("partInstanceId")) sl.partInstanceId = v->AsUInt64();
    if (const auto* arr = obj.Get("availableSkills")) {
        if (arr->type == JsonValue::Type::Array) {
            int idx = 0;
            for (const auto& skv : arr->arrVal) {
                SkillView sk = ParseSkillView(skv);
                if (sk.slotIndex < 0) sk.slotIndex = idx;
                sl.availableSkills.push_back(std::move(sk));
                ++idx;
            }
        }
    }
    if (const auto* arr = obj.Get("currentTargetSlotIds")) {
        if (arr->type == JsonValue::Type::Array) {
            for (const auto& tv : arr->arrVal) {
                sl.currentTargetSlotIds.push_back(tv.AsInt());
            }
        }
    }
    if (const auto* ep = obj.Get("enemyPlannedSkill")) {
        if (ep->type == JsonValue::Type::Object) {
            SkillView parsed = ParseSkillView(*ep);
            if (parsed.id != 0 || parsed.basePower > 0 || !parsed.coins.empty()) {
                sl.enemyPlannedSkill = std::move(parsed);
                sl.hasEnemyPlannedSkill = true;
            }
        }
    }
    return sl;
}

inline UnitView ParseUnitView(const JsonValue& obj) {
    UnitView u;
    if (obj.type != JsonValue::Type::Object) return u;
    if (const auto* v = obj.Get("unitId")) u.unitId = v->AsInt();
    if (const auto* v = obj.Get("instanceId")) u.instanceId = v->AsUInt64();
    if (const auto* v = obj.Get("personalityId")) u.personalityId = v->AsInt();
    if (const auto* v = obj.Get("isAlly")) u.isAlly = v->AsBool(false);
    if (const auto* v = obj.Get("isAssistance")) u.isAssistance = v->AsBool(false);
    if (const auto* v = obj.Get("hp")) u.hp = v->AsInt();
    if (const auto* v = obj.Get("maxHp")) u.maxHp = v->AsInt();
    if (const auto* v = obj.Get("sp")) u.sp = v->AsInt();
    if (const auto* v = obj.Get("alive")) u.alive = v->AsBool(true);
    if (const auto* v = obj.Get("staggered")) u.staggered = v->AsBool(false);
    if (const auto* v = obj.Get("panic")) u.panic = v->AsBool(false);
    if (const auto* v = obj.Get("canAct")) u.canAct = v->AsBool(true);
    if (const auto* v = obj.Get("speed")) u.speed = v->AsInt();
    if (const auto* v = obj.Get("offenseLevel")) u.offenseLevel = v->AsInt();
    if (const auto* v = obj.Get("defenseLevel")) u.defenseLevel = v->AsInt();
    if (const auto* v = obj.Get("remainingCounters")) u.remainingCounters = v->AsInt(1);
    if (const auto* v = obj.Get("cocoonPassiveConsumed")) u.cocoonPassiveConsumed = v->AsBool(false);
    if (const auto* v = obj.Get("reloadTriggered")) u.reloadTriggered = v->AsBool(false);
    if (const auto* arr = obj.Get("keywords")) {
        if (arr->type == JsonValue::Type::Array) {
            for (const auto& kw : arr->arrVal) {
                if (kw.type == JsonValue::Type::String) u.keywords.push_back(kw.strVal);
            }
        }
    }
    if (const auto* arr = obj.Get("buffs")) {
        if (arr->type == JsonValue::Type::Array) {
            for (const auto& bv : arr->arrVal) {
                BuffView b;
                if (const auto* v = bv.Get("keyword")) b.keyword = v->AsString();
                if (const auto* v = bv.Get("stack")) b.stack = v->AsInt();
                if (const auto* v = bv.Get("turn")) b.turn = v->AsInt();
                if (const auto* v = bv.Get("potency")) {
                    b.potency = v->AsInt();
                } else {
                    b.potency = b.stack;
                }
                if (const auto* v = bv.Get("active")) b.active = v->AsBool(true);
                u.buffs.push_back(std::move(b));
            }
        }
    }
    return u;
}

inline void WriteIndent(std::ostringstream& os, int indent, bool pretty) {
    if (!pretty) return;
    for (int i = 0; i < indent; ++i) os << "  ";
}

inline void SerializeSkill(std::ostringstream& os, const SkillView& sk, int indent, bool pretty) {
    const char* nl = pretty ? "\n" : "";
    os << "{" << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"id\": " << sk.id << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"slotIndex\": " << sk.slotIndex << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"tier\": " << sk.tier << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"defType\": " << JsonEscape(DefenseTypeToString(sk.defType)) << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"sinAffinity\": " << JsonEscape(sk.sinAffinity) << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"basePower\": " << sk.basePower << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"coins\": [";
    for (size_t i = 0; i < sk.coins.size(); ++i) {
        if (i > 0) os << ", ";
        os << "{\"op\": " << JsonEscape(CoinOpToString(sk.coins[i].op))
           << ", \"power\": " << sk.coins[i].power << "}";
    }
    os << "]," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"canDuel\": " << (sk.canDuel ? "true" : "false") << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"usable\": " << (sk.usable ? "true" : "false") << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"targetFixed\": " << (sk.targetFixed ? "true" : "false") << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"isDefenseSlot\": " << (sk.isDefenseSlot ? "true" : "false");
    if (sk.skillLevelCorrection != 0) {
        os << "," << nl;
        WriteIndent(os, indent + 1, pretty); os << "\"skillLevelCorrection\": " << sk.skillLevelCorrection;
    }
    auto writeEvents = [&](const char* key, const std::vector<int>& events) {
        if (events.empty()) return;
        os << "," << nl;
        WriteIndent(os, indent + 1, pretty);
        os << JsonEscape(key) << ": [";
        for (size_t i = 0; i < events.size(); ++i) {
            if (i) os << ", ";
            os << events[i];
        }
        os << "]";
    };
    writeEvents("ruptureSequence", sk.ruptureSequence);
    writeEvents("sinkingSequence", sk.sinkingSequence);
    if (!sk.tags.empty()) {
        os << "," << nl;
        WriteIndent(os, indent + 1, pretty); os << "\"tags\": [";
        for (size_t i = 0; i < sk.tags.size(); ++i) {
            if (i > 0) os << ", ";
            os << JsonEscape(sk.tags[i]);
        }
        os << "]";
    }
    os << nl;
    WriteIndent(os, indent, pretty); os << "}";
}

inline void SerializeSlot(std::ostringstream& os, const SlotView& sl, int indent, bool pretty) {
    const char* nl = pretty ? "\n" : "";
    os << "{" << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"slotId\": " << sl.slotId << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"ownerInstanceId\": " << "\"" << sl.ownerInstanceId << "\"," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"ownerPersonalityId\": " << sl.ownerPersonalityId << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"isAlly\": " << (sl.isAlly ? "true" : "false") << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"speed\": " << sl.speed << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"bottomSkillTier\": " << sl.bottomSkillTier << "," << nl;
    if (sl.partInstanceId) {
        WriteIndent(os, indent + 1, pretty); os << "\"partInstanceId\": \"" << sl.partInstanceId << "\"," << nl;
    }
    WriteIndent(os, indent + 1, pretty); os << "\"equippedDefenseSkillIndex\": " << sl.equippedDefenseSkillIndex << "," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"currentTargetSlotIds\": [";
    for (size_t i = 0; i < sl.currentTargetSlotIds.size(); ++i) {
        if (i > 0) os << ", ";
        os << sl.currentTargetSlotIds[i];
    }
    os << "]," << nl;
    WriteIndent(os, indent + 1, pretty); os << "\"availableSkills\": [";
    if (!sl.availableSkills.empty()) os << nl;
    for (size_t i = 0; i < sl.availableSkills.size(); ++i) {
        WriteIndent(os, indent + 2, pretty);
        SerializeSkill(os, sl.availableSkills[i], indent + 2, pretty);
        if (i + 1 < sl.availableSkills.size()) os << ",";
        os << nl;
    }
    if (!sl.availableSkills.empty()) WriteIndent(os, indent + 1, pretty);
    os << "]";
    if (!sl.isAlly || sl.hasEnemyPlannedSkill || sl.enemyPlannedSkill.id != 0 ||
        sl.enemyPlannedSkill.basePower > 0 || !sl.enemyPlannedSkill.coins.empty()) {
        os << "," << nl;
        WriteIndent(os, indent + 1, pretty); os << "\"enemyPlannedSkill\": ";
        SerializeSkill(os, sl.enemyPlannedSkill, indent + 1, pretty);
    }
    os << nl;
    WriteIndent(os, indent, pretty); os << "}";
}

} // namespace detail

inline std::string SerializeSnapshotJson(const Snapshot& snap, bool pretty = true) {
    std::ostringstream os;
    const char* nl = pretty ? "\n" : "";
    os << "{" << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"round\": " << snap.round << "," << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"encounterType\": " << detail::JsonEscape(EncounterTypeToString(snap.encounterType)) << "," << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"isSchemaBuildMode\": " << (snap.isSchemaBuildMode ? "true" : "false") << "," << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"hasThreatData\": " << (snap.hasThreatData ? "true" : "false") << "," << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"envyAbsoluteResonanceTotal\": " << snap.envyAbsoluteResonanceTotal << "," << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"envyResonanceCount\": " << snap.envyResonanceCount << "," << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"hasBuffData\": " << (snap.hasBuffData ? "true" : "false") << "," << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"hasAwakenData\": " << (snap.hasAwakenData ? "true" : "false") << "," << nl;
    detail::WriteIndent(os, 1, pretty); os << "\"hasDeathPreventData\": " << (snap.hasDeathPreventData ? "true" : "false") << "," << nl;

    detail::WriteIndent(os, 1, pretty); os << "\"units\": [";
    if (!snap.units.empty()) os << nl;
    for (size_t i = 0; i < snap.units.size(); ++i) {
        const auto& u = snap.units[i];
        detail::WriteIndent(os, 2, pretty); os << "{" << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"unitId\": " << u.unitId << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"instanceId\": " << "\"" << u.instanceId << "\"," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"personalityId\": " << u.personalityId << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"isAlly\": " << (u.isAlly ? "true" : "false") << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"isAssistance\": " << (u.isAssistance ? "true" : "false") << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"hp\": " << u.hp << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"maxHp\": " << u.maxHp << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"sp\": " << u.sp << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"alive\": " << (u.alive ? "true" : "false") << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"staggered\": " << (u.staggered ? "true" : "false") << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"panic\": " << (u.panic ? "true" : "false") << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"canAct\": " << (u.canAct ? "true" : "false") << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"speed\": " << u.speed << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"offenseLevel\": " << u.offenseLevel << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"defenseLevel\": " << u.defenseLevel << "," << nl;
    detail::WriteIndent(os, 3, pretty); os << "\"reloadTriggered\": " << (u.reloadTriggered ? "true":"false") << "," << nl;
    detail::WriteIndent(os, 3, pretty); os << "\"cocoonPassiveConsumed\": " << (u.cocoonPassiveConsumed ? "true":"false") << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"remainingCounters\": " << u.remainingCounters << "," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"keywords\": [";
        for (size_t k = 0; k < u.keywords.size(); ++k) {
            if (k > 0) os << ", ";
            os << detail::JsonEscape(u.keywords[k]);
        }
        os << "]," << nl;
        detail::WriteIndent(os, 3, pretty); os << "\"buffs\": [";
        for (size_t b = 0; b < u.buffs.size(); ++b) {
            if (b > 0) os << ", ";
            const auto& bf = u.buffs[b];
            os << "{\"keyword\": " << detail::JsonEscape(bf.keyword)
               << ", \"stack\": " << bf.stack
               << ", \"turn\": " << bf.turn
               << ", \"potency\": " << bf.potency
               << ", \"active\": " << (bf.active ? "true" : "false") << "}";
        }
        os << "]" << nl;
        detail::WriteIndent(os, 2, pretty); os << "}" << (i + 1 < snap.units.size() ? "," : "") << nl;
    }
    if (!snap.units.empty()) detail::WriteIndent(os, 1, pretty);
    os << "]," << nl;

    detail::WriteIndent(os, 1, pretty); os << "\"mySlots\": [";
    if (!snap.mySlots.empty()) os << nl;
    for (size_t i = 0; i < snap.mySlots.size(); ++i) {
        detail::WriteIndent(os, 2, pretty);
        detail::SerializeSlot(os, snap.mySlots[i], 2, pretty);
        if (i + 1 < snap.mySlots.size()) os << ",";
        os << nl;
    }
    if (!snap.mySlots.empty()) detail::WriteIndent(os, 1, pretty);
    os << "]," << nl;

    detail::WriteIndent(os, 1, pretty); os << "\"enemySlots\": [";
    if (!snap.enemySlots.empty()) os << nl;
    for (size_t i = 0; i < snap.enemySlots.size(); ++i) {
        detail::WriteIndent(os, 2, pretty);
        detail::SerializeSlot(os, snap.enemySlots[i], 2, pretty);
        if (i + 1 < snap.enemySlots.size()) os << ",";
        os << nl;
    }
    if (!snap.enemySlots.empty()) detail::WriteIndent(os, 1, pretty);
    os << "]," << nl;

    detail::WriteIndent(os, 1, pretty); os << "\"threatIndex\": {";
    size_t tIdx = 0;
    for (const auto& kv : snap.threatIndex) {
        if (tIdx++ > 0) os << ", ";
        os << detail::JsonEscape(std::to_string(kv.first)) << ": [";
        for (size_t j = 0; j < kv.second.size(); ++j) {
            if (j > 0) os << ", ";
            os << kv.second[j];
        }
        os << "]";
    }
    os << "}" << nl;
    os << "}";
    return os.str();
}

inline bool DeserializeSnapshotJson(const std::string& jsonText,
                                    Snapshot& outSnap,
                                    std::string* outError = nullptr) {
    detail::JsonValue root;
    std::string err;
    detail::MiniJsonParser parser(jsonText);
    if (!parser.Parse(root, err)) {
        if (outError) *outError = err;
        return false;
    }
    if (root.type != detail::JsonValue::Type::Object) {
        if (outError) *outError = "Snapshot root JSON value must be an object";
        return false;
    }

    Snapshot snap;
    if (const auto* v = root.Get("round")) snap.round = v->AsInt(1);
    if (const auto* v = root.Get("encounterType")) snap.encounterType = detail::ParseEncounterType(*v);
    if (const auto* v = root.Get("isSchemaBuildMode")) snap.isSchemaBuildMode = v->AsBool(false);
    if (const auto* v = root.Get("hasThreatData")) snap.hasThreatData = v->AsBool(true);
    if (const auto* v = root.Get("hasBuffData")) snap.hasBuffData = v->AsBool(true);
    if (const auto* v = root.Get("hasAwakenData")) snap.hasAwakenData = v->AsBool(true);
    if (const auto* v = root.Get("hasDeathPreventData")) snap.hasDeathPreventData = v->AsBool(true);
    if (const auto* v = root.Get("envyResonanceCount")) snap.envyResonanceCount = v->AsInt(0);
    if (const auto* v = root.Get("envyAbsoluteResonanceTotal")) snap.envyAbsoluteResonanceTotal = v->AsInt(0);

    if (const auto* arr = root.Get("units")) {
        if (arr->type == detail::JsonValue::Type::Array) {
            for (const auto& uv : arr->arrVal) {
                snap.units.push_back(detail::ParseUnitView(uv));
            }
        }
    }
    if (const auto* arr = root.Get("mySlots")) {
        if (arr->type == detail::JsonValue::Type::Array) {
            for (const auto& sv : arr->arrVal) {
                snap.mySlots.push_back(detail::ParseSlotView(sv, true));
            }
        }
    }
    if (const auto* arr = root.Get("enemySlots")) {
        if (arr->type == detail::JsonValue::Type::Array) {
            for (const auto& sv : arr->arrVal) {
                snap.enemySlots.push_back(detail::ParseSlotView(sv, false));
            }
        }
    }
    if (const auto* ti = root.Get("threatIndex")) {
        if (ti->type == detail::JsonValue::Type::Object) {
            for (const auto& kv : ti->objVal) {
                const int enemySlotId = std::atoi(kv.first.c_str());
                std::vector<int> targets;
                if (kv.second.type == detail::JsonValue::Type::Array) {
                    for (const auto& tv : kv.second.arrVal) {
                        targets.push_back(tv.AsInt());
                    }
                }
                snap.threatIndex[enemySlotId] = std::move(targets);
            }
        }
    }
    if (snap.threatIndex.empty()) {
        snap.RebuildThreatIndexFromTargets();
    }

    outSnap = std::move(snap);
    return true;
}

inline bool LoadSnapshotFromFile(const std::string& path,
                                 Snapshot& outSnap,
                                 std::string* outError = nullptr) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        if (outError) *outError = "Failed to open snapshot file: " + path;
        return false;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return DeserializeSnapshotJson(ss.str(), outSnap, outError);
}

inline bool SaveSnapshotToFile(const std::string& path,
                               const Snapshot& snap,
                               std::string* outError = nullptr) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        if (outError) *outError = "Failed to write snapshot file: " + path;
        return false;
    }
    ofs << SerializeSnapshotJson(snap, true) << "\n";
    return ofs.good();
}

} // namespace smartp
