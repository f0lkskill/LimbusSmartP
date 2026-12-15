/* smartp_wire.cpp —— SmartP 快照 JSON 与 PLAN 解析。
 *
 * 这里刻意不链接 vendor 的决策核心：DLL 只需要一个很小的 JSON 编解码器。
 * 编码器输出与 engine.build_payload 相同的 Snapshot v1；解码器只认
 * plan.v1 用到的字段。
 */
#include "smartp_wire.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <vector>

namespace smartp {

namespace {

void AppendEscaped(std::string &out, const std::string &value) {
    out.push_back('"');
    for (unsigned char ch : value) {
        switch (ch) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (ch < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04X", ch);
                    out += buf;
                } else {
                    out.push_back((char)ch);
                }
                break;
        }
    }
    out.push_back('"');
}

class JsonWriter {
public:
    JsonWriter() { stack_.push_back(true); }
    void key(const char *name) {
        if (!stack_.back())
            out_ += ',';
        stack_.back() = false;
        out_ += '"';
        out_ += name;
        out_ += "\":";
    }
    void begin_object() {
        out_ += '{';
        stack_.push_back(true);
    }
    void end_object() {
        out_ += '}';
        stack_.pop_back();
    }
    void begin_array() {
        out_ += '[';
        stack_.push_back(true);
    }
    void end_array() {
        out_ += ']';
        stack_.pop_back();
    }
    void comma() {
        if (!stack_.back())
            out_ += ',';
        stack_.back() = false;
    }
    void string(const std::string &value) { AppendEscaped(out_, value); }
    void number(int value) { out_ += std::to_string(value); }
    void number(unsigned value) { out_ += std::to_string(value); }
    void number(long long value) { out_ += std::to_string(value); }
    void number(double value) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", value);
        out_ += buf;
    }
    void boolean(bool value) { out_ += value ? "true" : "false"; }
    const std::string &str() const { return out_; }

private:
    std::string out_;
    std::vector<bool> stack_;
};

const char *DefTypeName(int def_type) {
    switch (def_type) {
        case kDefGuard:
            return "Guard";
        case kDefEvade:
            return "Evade";
        case kDefCounter:
            return "Counter";
        default:
            return "Attack";
    }
}

void WriteSkill(JsonWriter &w, const SkillDetail &skill, int slot_index,
                bool usable, bool defense_slot, bool prescript_marked) {
    w.begin_object();
    w.key("id");
    w.number(skill.id);
    w.key("slotIndex");
    w.number(slot_index);
    w.key("tier");
    w.number(skill.tier ? skill.tier : 1);
    w.key("defType");
    w.string(DefTypeName(skill.def_type));
    w.key("sinAffinity");
    w.string(skill.sin);
    w.key("basePower");
    w.number(skill.power);
    w.key("coins");
    w.begin_array();
    for (const Coin &coin : skill.coins) {
        w.comma();
        w.begin_object();
        w.key("op");
        w.number(coin.op);
        w.key("power");
        w.number(coin.power);
        w.end_object();
    }
    w.end_array();
    w.key("canDuel");
    w.boolean(true);
    w.key("usable");
    w.boolean(usable);
    w.key("targetFixed");
    w.boolean(false);
    w.key("isDefenseSlot");
    w.boolean(defense_slot);
    w.key("tags");
    w.begin_array();
    if (prescript_marked) {
        w.comma();
        w.string("PrescriptMarked");
    }
    w.end_array();
    w.end_object();
}

void WriteSlot(JsonWriter &w, const Slot &slot) {
    w.begin_object();
    w.key("slotId");
    w.number(slot.slot_id);
    w.key("ownerInstanceId");
    w.string(std::to_string(slot.owner_instance_id));
    w.key("ownerPersonalityId");
    w.number(slot.owner_unit_id);
    w.key("isAlly");
    w.boolean(slot.is_ally);
    w.key("speed");
    w.number(slot.speed);
    w.key("availableSkills");
    w.begin_array();
    for (const SkillEntry &entry : slot.available) {
        w.comma();
        WriteSkill(w, entry.detail, entry.slot_index, entry.usable,
                   entry.is_defense_slot, entry.prescript_marked);
    }
    w.end_array();
    w.key("equippedDefenseSkillIndex");
    w.number(slot.equipped_defense_index);
    w.key("currentTargetSlotIds");
    w.begin_array();
    for (int target : slot.targets) {
        w.comma();
        w.number(target);
    }
    w.end_array();
    if (!slot.is_ally && slot.has_planned) {
        w.key("enemyPlannedSkill");
        WriteSkill(w, slot.planned, 0, true, false, false);
    }
    w.end_object();
}

/* ---------------- 最小 JSON 解析器（只用于 plan.v1） ---------------- */

struct JsonValue {
    enum class Type { Null, Bool, Int, Double, String, Array, Object };
    Type type = Type::Null;
    bool bool_value = false;
    long long int_value = 0;
    double double_value = 0.0;
    std::string string_value;
    std::vector<JsonValue> array;
    std::map<std::string, JsonValue> object;

    const JsonValue *Get(const std::string &key) const {
        if (type != Type::Object)
            return nullptr;
        auto it = object.find(key);
        return it == object.end() ? nullptr : &it->second;
    }
    bool AsBool(bool fallback = false) const {
        if (type == Type::Bool)
            return bool_value;
        if (type == Type::Int)
            return int_value != 0;
        return fallback;
    }
    long long AsInt64(long long fallback = 0) const {
        if (type == Type::Int)
            return int_value;
        if (type == Type::Double)
            return (long long)double_value;
        if (type == Type::Bool)
            return bool_value ? 1 : 0;
        return fallback;
    }
    int AsInt(int fallback = 0) const { return (int)AsInt64(fallback); }
    double AsDouble(double fallback = 0.0) const {
        if (type == Type::Double)
            return double_value;
        if (type == Type::Int)
            return (double)int_value;
        return fallback;
    }
    std::string AsString(const std::string &fallback = "") const {
        return type == Type::String ? string_value : fallback;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string &text) : text_(text) {}

    bool Parse(JsonValue &out, std::string &err) {
        Skip();
        if (!ParseValue(out, err))
            return false;
        Skip();
        if (pos_ != text_.size()) {
            err = "trailing data";
            return false;
        }
        return true;
    }

private:
    void Skip() {
        while (pos_ < text_.size() &&
               std::isspace((unsigned char)text_[pos_]))
            pos_++;
    }
    bool Fail(std::string &err, const char *what) {
        err = what;
        return false;
    }
    bool ParseValue(JsonValue &out, std::string &err) {
        if (pos_ >= text_.size())
            return Fail(err, "unexpected end");
        char ch = text_[pos_];
        if (ch == '{')
            return ParseObject(out, err);
        if (ch == '[')
            return ParseArray(out, err);
        if (ch == '"') {
            out.type = JsonValue::Type::String;
            return ParseString(out.string_value, err);
        }
        if (ch == 't' || ch == 'f') {
            bool value = ch == 't';
            const char *word = value ? "true" : "false";
            size_t len = std::strlen(word);
            if (text_.compare(pos_, len, word) != 0)
                return Fail(err, "invalid literal");
            pos_ += len;
            out.type = JsonValue::Type::Bool;
            out.bool_value = value;
            return true;
        }
        if (ch == 'n') {
            if (text_.compare(pos_, 4, "null") != 0)
                return Fail(err, "invalid literal");
            pos_ += 4;
            out = JsonValue();
            return true;
        }
        return ParseNumber(out, err);
    }
    bool ParseObject(JsonValue &out, std::string &err) {
        out = JsonValue();
        out.type = JsonValue::Type::Object;
        pos_++; /* { */
        Skip();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            pos_++;
            return true;
        }
        for (;;) {
            Skip();
            if (pos_ >= text_.size() || text_[pos_] != '"')
                return Fail(err, "object key expected");
            std::string key;
            if (!ParseString(key, err))
                return false;
            Skip();
            if (pos_ >= text_.size() || text_[pos_] != ':')
                return Fail(err, "colon expected");
            pos_++;
            Skip();
            JsonValue value;
            if (!ParseValue(value, err))
                return false;
            out.object[key] = std::move(value);
            Skip();
            if (pos_ >= text_.size())
                return Fail(err, "unclosed object");
            if (text_[pos_] == ',') {
                pos_++;
                continue;
            }
            if (text_[pos_] == '}') {
                pos_++;
                return true;
            }
            return Fail(err, "invalid object separator");
        }
    }
    bool ParseArray(JsonValue &out, std::string &err) {
        out = JsonValue();
        out.type = JsonValue::Type::Array;
        pos_++; /* [ */
        Skip();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            pos_++;
            return true;
        }
        for (;;) {
            Skip();
            JsonValue value;
            if (!ParseValue(value, err))
                return false;
            out.array.push_back(std::move(value));
            Skip();
            if (pos_ >= text_.size())
                return Fail(err, "unclosed array");
            if (text_[pos_] == ',') {
                pos_++;
                continue;
            }
            if (text_[pos_] == ']') {
                pos_++;
                return true;
            }
            return Fail(err, "invalid array separator");
        }
    }
    bool ParseString(std::string &out, std::string &err) {
        out.clear();
        if (pos_ >= text_.size() || text_[pos_] != '"')
            return Fail(err, "string expected");
        pos_++;
        while (pos_ < text_.size()) {
            unsigned char ch = (unsigned char)text_[pos_++];
            if (ch == '"')
                return true;
            if (ch != '\\') {
                out.push_back((char)ch);
                continue;
            }
            if (pos_ >= text_.size())
                return Fail(err, "bad escape");
            char esc = text_[pos_++];
            switch (esc) {
                case '"':
                    out.push_back('"');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '/':
                    out.push_back('/');
                    break;
                case 'b':
                    out.push_back('\b');
                    break;
                case 'f':
                    out.push_back('\f');
                    break;
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case 'u': {
                    if (pos_ + 4 > text_.size())
                        return Fail(err, "bad unicode escape");
                    unsigned code = 0;
                    for (int i = 0; i < 4; i++) {
                        char hex = text_[pos_++];
                        code <<= 4;
                        if (hex >= '0' && hex <= '9')
                            code |= (unsigned)(hex - '0');
                        else if (hex >= 'a' && hex <= 'f')
                            code |= (unsigned)(hex - 'a' + 10);
                        else if (hex >= 'A' && hex <= 'F')
                            code |= (unsigned)(hex - 'A' + 10);
                        else
                            return Fail(err, "bad unicode escape");
                    }
                    if (code < 0x80) {
                        out.push_back((char)code);
                    } else if (code < 0x800) {
                        out.push_back((char)(0xC0 | (code >> 6)));
                        out.push_back((char)(0x80 | (code & 0x3F)));
                    } else {
                        out.push_back((char)(0xE0 | (code >> 12)));
                        out.push_back((char)(0x80 | ((code >> 6) & 0x3F)));
                        out.push_back((char)(0x80 | (code & 0x3F)));
                    }
                    break;
                }
                default:
                    return Fail(err, "bad escape");
            }
        }
        return Fail(err, "unclosed string");
    }
    bool ParseNumber(JsonValue &out, std::string &err) {
        size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-')
            pos_++;
        while (pos_ < text_.size() &&
               std::isdigit((unsigned char)text_[pos_]))
            pos_++;
        bool is_double = false;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            is_double = true;
            pos_++;
            while (pos_ < text_.size() &&
                   std::isdigit((unsigned char)text_[pos_]))
                pos_++;
        }
        if (pos_ < text_.size() &&
            (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            is_double = true;
            pos_++;
            if (pos_ < text_.size() &&
                (text_[pos_] == '+' || text_[pos_] == '-'))
                pos_++;
            while (pos_ < text_.size() &&
                   std::isdigit((unsigned char)text_[pos_]))
                pos_++;
        }
        if (pos_ == start)
            return Fail(err, "number expected");
        std::string token = text_.substr(start, pos_ - start);
        if (is_double) {
            out.type = JsonValue::Type::Double;
            out.double_value = std::strtod(token.c_str(), nullptr);
        } else {
            out.type = JsonValue::Type::Int;
            out.int_value = std::strtoll(token.c_str(), nullptr, 10);
        }
        return true;
    }

    const std::string &text_;
    size_t pos_ = 0;
};

}  // namespace

std::string BuildPayloadJson(const Snapshot &snap) {
    bool abnormal = snap.state.abnormality;
    std::set<int> ally_ids;
    for (const Unit &unit : snap.units)
        if (unit.faction == kFactionPlayer)
            ally_ids.insert(unit.unit_id);

    JsonWriter w;
    w.begin_object();
    w.key("round");
    w.number(snap.round);
    w.key("encounterType");
    w.string(abnormal ? "AbnormalityFocused" : "Normal");
    w.key("isSchemaBuildMode");
    w.boolean(false);
    w.key("hasThreatData");
    w.boolean(true);
    w.key("hasBuffData");
    w.boolean(true);
    w.key("hasAwakenData");
    w.boolean(true);
    w.key("hasDeathPreventData");
    w.boolean(true);

    w.key("units");
    w.begin_array();
    for (const Unit &unit : snap.units) {
        w.comma();
        w.begin_object();
        w.key("unitId");
        w.number(unit.unit_id);
        w.key("instanceId");
        w.string(std::to_string(unit.instance_id));
        w.key("personalityId");
        w.number(unit.unit_id);
        w.key("isAlly");
        w.boolean(ally_ids.count(unit.unit_id) != 0);
        w.key("isAssistance");
        w.boolean(false);
        w.key("hp");
        w.number(unit.hp);
        w.key("maxHp");
        w.number(unit.max_hp);
        w.key("sp");
        w.number(unit.mp);
        w.key("alive");
        w.boolean(unit.dead == 0);
        w.key("staggered");
        w.boolean(unit.staggered != 0);
        w.key("panic");
        w.boolean(unit.panic != 0);
        w.key("canAct");
        w.boolean(unit.can_act);
        w.key("speed");
        w.number(unit.speed);
        w.key("offenseLevel");
        w.number(unit.offense_level);
        w.key("defenseLevel");
        w.number(unit.defense_level);
        w.key("keywords");
        w.begin_array();
        if (unit.eroded) {
            w.comma();
            w.string("EgoCorrosion");
        }
        w.end_array();
        w.key("buffs");
        w.begin_array();
        for (const Buff &buff : unit.buffs) {
            w.comma();
            w.begin_object();
            w.key("keyword");
            w.string(buff.keyword);
            w.key("stack");
            w.number(buff.stack);
            w.key("turn");
            w.number(buff.turn);
            w.key("potency");
            w.number(buff.stack);
            w.key("active");
            w.boolean(true);
            w.end_object();
        }
        w.end_array();
        w.end_object();
    }
    w.end_array();

    w.key("mySlots");
    w.begin_array();
    for (const Slot &slot : snap.slots) {
        if (!slot.is_ally)
            continue;
        w.comma();
        WriteSlot(w, slot);
    }
    w.end_array();

    w.key("enemySlots");
    w.begin_array();
    for (const Slot &slot : snap.slots) {
        if (slot.is_ally)
            continue;
        w.comma();
        WriteSlot(w, slot);
    }
    w.end_array();

    w.key("threatIndex");
    w.begin_object();
    for (const Slot &slot : snap.slots) {
        if (slot.is_ally || slot.targets.empty())
            continue;
        w.key(std::to_string(slot.slot_id).c_str());
        w.begin_array();
        for (int target : slot.targets) {
            w.comma();
            w.number(target);
        }
        w.end_array();
    }
    w.end_object();
    w.end_object();
    return w.str();
}

bool ParsePlanJson(const std::string &text, Plan &out, std::string &err) {
    JsonValue root;
    JsonParser parser(text);
    if (!parser.Parse(root, err))
        return false;
    if (root.type != JsonValue::Type::Object) {
        err = "plan root is not an object";
        return false;
    }
    const JsonValue *round = root.Get("round");
    const JsonValue *native = root.Get("native");
    const JsonValue *actions = root.Get("actions");
    if (!round || !native || !actions ||
        actions->type != JsonValue::Type::Array) {
        err = "plan missing round/native/actions";
        return false;
    }
    out = Plan();
    out.round = round->AsInt(0);
    out.native = native->AsBool(false);
    const JsonValue *reason = root.Get("reason");
    out.reason = reason ? reason->AsString() : "";
    const JsonValue *hits = root.Get("hits");
    const JsonValue *repairs = root.Get("repairs");
    const JsonValue *demotions = root.Get("demotions");
    out.hits = hits ? hits->AsInt(0) : 0;
    out.repairs = repairs ? repairs->AsInt(0) : 0;
    out.demotions = demotions ? demotions->AsInt(0) : 0;
    for (const JsonValue &item : actions->array) {
        if (item.type != JsonValue::Type::Object)
            continue;
        PlanAction action;
        const JsonValue *slot = item.Get("slot");
        const JsonValue *kind = item.Get("kind");
        if (!slot || !kind)
            continue;
        action.slot = slot->AsInt(-1);
        action.kind = kind->AsInt(0);
        const JsonValue *tier = item.Get("tier");
        const JsonValue *index = item.Get("index");
        const JsonValue *skill = item.Get("skill");
        const JsonValue *target = item.Get("target");
        const JsonValue *defense = item.Get("defense");
        const JsonValue *win = item.Get("win");
        const JsonValue *net = item.Get("net");
        const JsonValue *rule = item.Get("rule");
        const JsonValue *why = item.Get("reason");
        action.tier = tier ? tier->AsInt(0) : 0;
        action.index = index ? index->AsInt(-1) : -1;
        action.skill = skill ? skill->AsInt(0) : 0;
        action.target = target ? target->AsInt(-1) : -1;
        action.defense = defense ? defense->AsBool(false) : false;
        action.win = win ? win->AsDouble() : 0.0;
        action.net = net ? net->AsDouble() : 0.0;
        action.rule = rule ? rule->AsString() : "";
        action.reason = why ? why->AsString() : "";
        out.actions.push_back(std::move(action));
    }
    return true;
}

}  // namespace smartp
