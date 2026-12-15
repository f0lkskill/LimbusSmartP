#pragma once
#include "smartp/decision.h"
#include <algorithm>
#include <iomanip>
#include <set>
#include <sstream>
#include <stdexcept>

namespace smartp::wire {
using detail::JsonValue;
inline std::string EncodePlan(const TurnPlan& p) {
    std::ostringstream out;
    out << std::setprecision(17) << "{\"round\":" << p.round
        << ",\"native\":" << (p.bypassedToNative ? "true":"false")
        << ",\"reason\":" << detail::JsonEscape(p.bypassReason)
        << ",\"hits\":" << p.ruleHitCount << ",\"repairs\":" << p.repairCount
        << ",\"demotions\":" << p.ruleDemotedCount << ",\"actions\":[";
    bool first = true;
    for (const auto& a : p.actions) {
        if (!first) out << ',';
        first = false;
        out << "{\"slot\":" << a.mySlotId << ",\"kind\":" << int(a.kind)
            << ",\"tier\":" << int(a.tier) << ",\"index\":" << a.chosenSkillIndex
            << ",\"skill\":" << a.chosenSkillId << ",\"target\":" << a.targetEnemySlotId
            << ",\"defense\":" << (a.useDefenseSkill ? "true":"false")
            << ",\"win\":" << a.winRate << ",\"l0\":" << a.l0WinRate
            << ",\"dealt\":" << a.expectedDealt << ",\"taken\":" << a.expectedTaken
            << ",\"net\":" << a.netScore << ",\"rule\":" << detail::JsonEscape(a.ruleId)
            << ",\"reason\":" << detail::JsonEscape(a.reason) << '}';
    }
    out << "],\"metrics\":[" << p.metrics.threatenedEnemySlots << ',' << p.metrics.clashedEnemySlots
        << ',' << p.metrics.favoredClashSlots << ',' << p.metrics.unopposedIncomingCount << ','
        << p.metrics.coverage << ',' << p.metrics.winCoverage << "],\"notes\":[";
    for (size_t i=0;i<p.notes.size();++i) { if(i) out << ','; out << detail::JsonEscape(p.notes[i]); }
    out << "]}";
    return out.str();
}

inline const JsonValue& Field(const JsonValue& v, const char* key) {
    const auto* field = v.Get(key);
    if (!field) throw std::runtime_error("Missing plan field");
    return *field;
}
inline double Number(const JsonValue& v) {
    if(v.type == JsonValue::Type::Double) return v.doubleVal;
    if(v.type == JsonValue::Type::Int) return static_cast<double>(v.intVal);
    throw std::runtime_error("Invalid number");
}
inline TurnPlan DecodePlan(const std::string& text,const Snapshot& snap, AutoSelectMode mode) {
    JsonValue root;
    std::string error;
    if(!detail::MiniJsonParser(text).Parse(root,error)) throw std::runtime_error("Invalid plan");
    TurnPlan p;
    p.mode=mode;
    p.round=Field(root,"round").AsInt(-1);
    if(p.round!=snap.round) throw std::runtime_error("Round mismatch");
    p.bypassedToNative=Field(root,"native").AsBool();
    p.bypassReason=Field(root,"reason").AsString();
    p.ruleHitCount=Field(root,"hits").AsInt();
    p.repairCount=Field(root,"repairs").AsInt();
    p.ruleDemotedCount=Field(root,"demotions").AsInt();
    const auto& actions=Field(root,"actions");
    if(actions.type!=JsonValue::Type::Array || actions.arrVal.size()!=snap.mySlots.size())
        throw std::runtime_error("Slot count mismatch");
    for(size_t i=0;i<actions.arrVal.size();++i) {
        const auto& x=actions.arrVal[i];
        const auto& slot=snap.mySlots[i];
        PlannedSlotAction a;
        a.mySlotId=Field(x,"slot").AsInt(-1);
        const auto kind=Field(x,"kind").AsInt(-1), tier=Field(x,"tier").AsInt(-1);
        if(a.mySlotId!=slot.slotId || kind<0 || kind>int(ActionKind::RuleForce) ||
           tier<0 || tier>int(DecisionTier::GlobalRepair)) throw std::runtime_error("Invalid action");
        a.kind=static_cast<ActionKind>(kind); a.tier=static_cast<DecisionTier>(tier);
        a.ownerInstanceId=slot.ownerInstanceId; a.ownerPersonalityId=slot.ownerPersonalityId;
        a.chosenSkillIndex=Field(x,"index").AsInt(-1); a.chosenSkillId=Field(x,"skill").AsInt();
        a.targetEnemySlotId=Field(x,"target").AsInt(-1); a.useDefenseSkill=Field(x,"defense").AsBool();
        if(a.kind!=ActionKind::Native) {
            const int idx=a.chosenSkillIndex;
            if (p.bypassedToNative || idx<0 || size_t(idx)>=slot.availableSkills.size())
                throw std::runtime_error("Invalid skill index");
            const auto& skill=slot.availableSkills[size_t(idx)];
            if(!skill.usable || skill.id!=a.chosenSkillId || skill.IsDefense()!=a.useDefenseSkill)
                throw std::runtime_error("Invalid selected skill");
            if(a.targetEnemySlotId<0 && skill.IsAttack()) throw std::runtime_error("Missing attack target");
            if(a.targetEnemySlotId>=0 && std::none_of(snap.enemySlots.begin(),snap.enemySlots.end(),
                [&](const SlotView& target){return target.slotId==a.targetEnemySlotId;}))
                throw std::runtime_error("Invalid target");
        }
        a.winRate=Number(Field(x,"win")); a.l0WinRate=Number(Field(x,"l0"));
        a.expectedDealt=Number(Field(x,"dealt")); a.expectedTaken=Number(Field(x,"taken"));
        a.netScore=Number(Field(x,"net")); a.ruleId=Field(x,"rule").AsString();
        a.reason=Field(x,"reason").AsString();
        p.actions.push_back(std::move(a));
    }
    const auto& m=Field(root,"metrics").arrVal;
    if(m.size()!=6) throw std::runtime_error("Invalid metrics");
    p.metrics={m[0].AsInt(),m[1].AsInt(),m[2].AsInt(),m[3].AsInt(),Number(m[4]),Number(m[5])};
    for(const auto& note:Field(root,"notes").arrVal) p.notes.push_back(note.AsString());
    return p;
}
}
