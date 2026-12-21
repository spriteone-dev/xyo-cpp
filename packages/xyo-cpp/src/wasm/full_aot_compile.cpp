// Real resumable Scratch control flow. Source opcodes and graph edges are
// consumed here, at build time; emitted modules only execute fixed semantic
// helper calls, register loads/stores and compiled PC branches.
#include "full_aot.hpp"
#include "wasm_emit.hpp"
#include "../model/blocks.hpp"
#include "../core/sstr.hpp"
#include "../core/cast.hpp"
#include <array>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <string_view>
#include <vector>

namespace xyo::wasm {
namespace {
using H = FullHelper;
struct Node {
    enum Kind { Helper, Copy, Branch, Yield, Poll, Call, Return, Done, AsyncBegin, Terminal, DeleteClone, SoundBegin, HatBoundary } kind = Done;
    H helper = H::Constant;
    int binding = 0;
    uint32_t result = 0;
    std::array<uint32_t, 3> args{};
    uint32_t next = 0, other = 0;
    bool raw = false;
};
struct Procedure {
    uint32_t entry = 0;
    std::vector<uint32_t> params;
    std::vector<std::u16string> names;
    std::vector<std::string> ids;
    std::vector<Value> defaults;
    bool warp = false;
    bool building = false;
    bool built = false;
};
struct Operation { H helper; std::vector<std::string> inputs; };

const std::map<std::string, Operation>& operations() {
    static const std::map<std::string, Operation> table = {
        {"operator_add",{H::Add,{"NUM1","NUM2"}}},
        {"operator_subtract",{H::Subtract,{"NUM1","NUM2"}}},
        {"operator_multiply",{H::Multiply,{"NUM1","NUM2"}}},
        {"operator_divide",{H::Divide,{"NUM1","NUM2"}}},
        {"operator_mod",{H::Modulo,{"NUM1","NUM2"}}},
        {"operator_round",{H::Round,{"NUM"}}},
        {"operator_lt",{H::Less,{"OPERAND1","OPERAND2"}}},
        {"operator_gt",{H::Greater,{"OPERAND1","OPERAND2"}}},
        {"operator_equals",{H::Equal,{"OPERAND1","OPERAND2"}}},
        {"operator_and",{H::And,{"OPERAND1","OPERAND2"}}},
        {"operator_or",{H::Or,{"OPERAND1","OPERAND2"}}},
        {"operator_not",{H::Not,{"OPERAND"}}},
        {"operator_random",{H::Random,{"FROM","TO"}}},
        {"operator_join",{H::Join,{"STRING1","STRING2"}}},
        {"operator_letter_of",{H::Letter,{"LETTER","STRING"}}},
        {"operator_length",{H::Length,{"STRING"}}},
        {"operator_contains",{H::Contains,{"STRING1","STRING2"}}},
        {"data_variable",{H::Variable,{}}},
        {"data_setvariableto",{H::SetVariable,{"VALUE"}}},
        {"data_changevariableby",{H::ChangeVariable,{"VALUE"}}},
        {"data_addtolist",{H::ListAdd,{"ITEM"}}},
        {"data_deleteoflist",{H::ListDelete,{"INDEX"}}},
        {"data_deletealloflist",{H::ListClear,{}}},
        {"data_insertatlist",{H::ListInsert,{"INDEX","ITEM"}}},
        {"data_replaceitemoflist",{H::ListReplace,{"INDEX","ITEM"}}},
        {"data_itemoflist",{H::ListItem,{"INDEX"}}},
        {"data_itemnumoflist",{H::ListIndex,{"ITEM"}}},
        {"data_lengthoflist",{H::ListLength,{}}},
        {"data_listcontainsitem",{H::ListContains,{"ITEM"}}},
        {"data_listcontents",{H::ListContents,{}}},
        {"motion_movesteps",{H::Move,{"STEPS"}}},
        {"motion_gotoxy",{H::GotoXY,{"X","Y"}}},
        {"motion_setx",{H::SetX,{"X"}}}, {"motion_sety",{H::SetY,{"Y"}}},
        {"motion_changexby",{H::ChangeX,{"DX"}}}, {"motion_changeyby",{H::ChangeY,{"DY"}}},
        {"motion_turnright",{H::TurnRight,{"DEGREES"}}},
        {"motion_turnleft",{H::TurnLeft,{"DEGREES"}}},
        {"motion_pointindirection",{H::PointDir,{"DIRECTION"}}},
        {"motion_xposition",{H::GetX,{}}}, {"motion_yposition",{H::GetY,{}}},
        {"motion_direction",{H::GetDirection,{}}},
        {"motion_goto",{H::Goto,{"TO"}}},
        {"motion_pointtowards",{H::PointTowards,{"TOWARDS"}}},
        {"motion_ifonedgebounce",{H::Bounce,{}}},
        {"motion_setrotationstyle",{H::RotationStyle,{"STYLE"}}},
        {"looks_say",{H::Say,{"MESSAGE"}}}, {"looks_think",{H::Think,{"MESSAGE"}}},
        {"looks_show",{H::Show,{}}}, {"looks_hide",{H::Hide,{}}},
        {"looks_switchcostumeto",{H::Costume,{"COSTUME"}}},
        {"looks_nextcostume",{H::NextCostume,{}}},
        {"looks_switchbackdropto",{H::Backdrop,{"BACKDROP"}}},
        {"looks_nextbackdrop",{H::NextBackdrop,{}}},
        {"looks_changeeffectby",{H::ChangeEffect,{"EFFECT","CHANGE"}}},
        {"looks_seteffectto",{H::SetEffect,{"EFFECT","VALUE"}}},
        {"looks_cleargraphiceffects",{H::ClearEffects,{}}},
        {"looks_changesizeby",{H::ChangeSize,{"CHANGE"}}},
        {"looks_setsizeto",{H::SetSize,{"SIZE"}}}, {"looks_size",{H::GetSize,{}}},
        {"looks_costumenumbername",{H::CostumeName,{"NUMBER_NAME"}}},
        {"looks_backdropnumbername",{H::BackdropName,{"NUMBER_NAME"}}},
        {"looks_gotofrontback",{H::FrontBack,{"FRONT_BACK"}}},
        {"looks_goforwardbackwardlayers",{H::Layers,{"FORWARD_BACKWARD","NUM"}}},
        {"pen_penUp",{H::PenUp,{}}}, {"pen_penDown",{H::PenDown,{}}},
        {"pen_clear",{H::PenClear,{}}}, {"pen_stamp",{H::PenStamp,{}}},
        {"pen_setPenColorToColor",{H::PenColor,{"COLOR"}}},
        {"pen_setPenSizeTo",{H::PenSize,{"SIZE"}}},
        {"pen_changePenSizeBy",{H::PenChangeSize,{"SIZE"}}},
        {"pen_setPenColorParamTo",{H::PenParam,{"COLOR_PARAM","VALUE"}}},
        {"pen_changePenColorParamBy",{H::PenChangeParam,{"COLOR_PARAM","VALUE"}}},
        {"sensing_mousex",{H::MouseX,{}}}, {"sensing_mousey",{H::MouseY,{}}},
        {"sensing_mousedown",{H::MouseDown,{}}},
        {"sensing_keypressed",{H::KeyPressed,{"KEY_OPTION"}}},
        {"sensing_timer",{H::Timer,{}}}, {"sensing_resettimer",{H::ResetTimer,{}}},
        {"sensing_answer",{H::Answer,{}}}, {"sensing_username",{H::Username,{}}},
        {"sensing_loudness",{H::Loudness,{}}}, {"sensing_dayssince2000",{H::Days,{}}},
        {"sensing_current",{H::Current,{"CURRENTMENU"}}},
        {"sensing_touchingobject",{H::Touching,{"TOUCHINGOBJECTMENU"}}},
        {"sensing_touchingcolor",{H::TouchingColor,{"COLOR"}}},
        {"sensing_coloristouchingcolor",{H::ColorsTouching,{"COLOR","COLOR2"}}},
        {"sensing_distanceto",{H::Distance,{"DISTANCETOMENU"}}},
        {"sensing_of",{H::SensingOf,{"OBJECT","PROPERTY"}}},
        {"sensing_setdragmode",{H::DragMode,{"DRAG_MODE"}}},
        {"event_broadcast",{H::Broadcast,{"BROADCAST_INPUT"}}},
        {"control_create_clone_of",{H::Clone,{"CLONE_OPTION"}}},
        {"control_get_counter",{H::Counter,{}}},
        {"control_incr_counter",{H::IncrementCounter,{}}},
        {"control_clear_counter",{H::ClearCounter,{}}},
        {"sound_play",{H::PlaySound,{"SOUND_MENU"}}},
        {"sound_stopallsounds",{H::StopSounds,{}}},
        {"sound_setvolumeto",{H::SetVolume,{"VOLUME"}}},
        {"sound_changevolumeby",{H::ChangeVolume,{"VOLUME"}}},
        {"sound_volume",{H::Volume,{}}},
        {"sound_seteffectto",{H::SetSoundEffect,{"EFFECT","VALUE"}}},
        {"sound_changeeffectby",{H::ChangeSoundEffect,{"EFFECT","VALUE"}}},
        {"sound_cleareffects",{H::ClearSoundEffects,{}}},
    };
    return table;
}

// Fixed canonical music entry points. Binding is the compile-time semantic
// mode, never an opcode string looked up by the runtime.
const std::map<std::string, std::pair<int,std::vector<std::string>>>& musicOperations() {
    static const std::map<std::string, std::pair<int,std::vector<std::string>>> table={
        {"music_playNoteForBeats",{0,{"NOTE","BEATS"}}},
        {"music_playDrumForBeats",{1,{"DRUM","BEATS"}}},
        {"music_restForBeats",{2,{"BEATS"}}},
        {"music_setInstrument",{3,{"INSTRUMENT"}}},
        {"music_setTempo",{4,{"TEMPO"}}},
        {"music_changeTempo",{5,{"TEMPO"}}},
        {"music_getTempo",{6,{}}},
        {"music_midiSetInstrument",{7,{"INSTRUMENT"}}},
        {"music_midiPlayDrumForBeats",{8,{"DRUM","BEATS"}}},
    };
    return table;
}

class Compiler {
    Blocks& blocks_;
    std::string& error_;
    std::vector<Node> nodes_;
    uint32_t registers_ = 1;
    JsonArray variables_, literals_, calls_;
    std::map<uint32_t,double> numericLiterals_;
    std::set<uint32_t> booleans_;
    std::map<std::string, int> variablesByKey_;
    std::map<std::string, Procedure> procedures_;
    std::set<std::string> activeExpressions_, activeChains_;
    uint32_t expressionDepth_ = 0;
    // Lexical branch/loop frames above the current procedure activation.
    // This is compiled metadata for Scratch's bounded recursion detection.
    uint32_t controlDepth_ = 0;
public:
    Compiler(Blocks& b, std::string& e) : blocks_(b), error_(e) {}
    bool fail(const Block* b, std::string message) {
        if (error_.empty()) error_ = "full AOT: " + std::move(message) +
            (b ? " [" + b->opcode + " block=" + b->id + "]" : "");
        return false;
    }
    uint32_t reg() { return registers_++; }
    uint32_t node(Node n) { nodes_.push_back(std::move(n)); return uint32_t(nodes_.size()-1); }
    static JsonValue units(std::u16string_view s) {
        JsonArray a; for (char16_t u : s) a.emplace_back(int(u)); return a;
    }
    int literal(Value v) {
        JsonObject l;
        if (v.isString()) {
            const auto* s = v.asStrPtr();
            l["text"] = units(s ? s->view() : std::u16string_view{});
        } else {
            char out[17]; std::snprintf(out, sizeof(out), "%016llx", (unsigned long long)v.bits);
            l["bits"] = std::string(out);
        }
        literals_.emplace_back(std::move(l)); return int(literals_.size()-1);
    }
    uint32_t constant(Value v, uint32_t dst, uint32_t next) {
        // Expression input registers are fresh. Preserve the tagged string
        // for all other uses (join, comparison fallback, procedure arguments).
        double number;
        if (dst && v.isString() && cast::numericCompareOperand(v,number))
            numericLiterals_[dst] = number;
        Node n; n.kind=Node::Helper; n.helper=H::Constant; n.binding=literal(v); n.result=dst; n.next=next;
        return node(n);
    }
    uint32_t helper(H h, int binding, uint32_t dst, std::array<uint32_t,3> args, uint32_t next) {
        if (dst && h >= H::Less && h <= H::Not) booleans_.insert(dst);
        Node n; n.kind=Node::Helper; n.helper=h; n.binding=binding; n.result=dst; n.args=args; n.next=next;
        return node(n);
    }
    uint32_t branch(uint32_t value, uint32_t yes, uint32_t no, bool raw=false) {
        Node n; n.kind=Node::Branch; n.args[0]=value; n.next=yes; n.other=no; n.raw=raw; return node(n);
    }
    uint32_t copy(uint32_t source, uint32_t dest, uint32_t next) {
        Node n; n.kind=Node::Copy; n.args[0]=source; n.result=dest; n.next=next; return node(n);
    }
    int variable(const Block& b, const std::string& field, bool list) {
        auto f=b.fields.find(field);
        if (f==b.fields.end()) { fail(&b,"missing variable/list field " + field); return 0; }
        std::u16string name;
        if (f->second.value.isString()) {
            if (auto* s=f->second.value.asStrPtr()) name=s->view();
        } else {
            if (auto* s=cast::toString(f->second.value)) name=s->view();
        }
        const std::string key=f->second.id + ":" + jsonStringify(units(name)) + (list ? ":L" : ":V");
        auto old=variablesByKey_.find(key);
        if (old!=variablesByKey_.end()) return old->second;
        int idx=int(variables_.size());
        variables_.emplace_back(JsonObject{{"id",f->second.id},{"name",units(name)},{"list",list}});
        variablesByKey_[key]=idx; return idx;
    }
    const Block* input(const Block& b, const std::string& name) {
        const auto* in=b.inputs.find(name);
        if (!in) return nullptr;
        return blocks_.getBlock(in->block.empty() ? in->shadow : in->block);
    }
    uint32_t inputExpr(const Block& b, const std::string& name, uint32_t dst, uint32_t next, Procedure* proc) {
        if (const auto* in=input(b,name)) return expression(in,dst,next,proc);
        auto f=b.fields.find(name);
        if (f!=b.fields.end()) return constant(f->second.value,dst,next);
        return constant(Value::emptyStr(),dst,next);
    }
    static bool noopOpcode(std::string_view op) {
        return op=="looks_hideallsprites" || op=="looks_changestretchby" ||
            op=="looks_setstretchto" || op=="motion_scroll_right" ||
            op=="motion_scroll_up" || op=="motion_align_scene" ||
            op=="motion_xscroll" || op=="motion_yscroll" || op=="sensing_userid";
    }
    uint32_t discardInputs(const Block& b,uint32_t next,Procedure* proc) {
        uint32_t entry=next;
        for(auto i=b.inputs.items.rbegin();i!=b.inputs.items.rend();++i)
            entry=inputExpr(b,i->first,reg(),entry,proc);
        return entry;
    }
    uint32_t invoke(const Block& b, H h, const std::vector<std::string>& names,
                    int binding, uint32_t dst, uint32_t next, Procedure* proc,
                    Node::Kind kind=Node::Helper) {
        std::array<uint32_t,3> args{};
        for (size_t i=0;i<names.size();++i) args[i]=reg();
        uint32_t entry=helper(h,binding,dst,args,next);
        nodes_[entry].kind=kind;
        // Source input insertion order is Scratch's evaluation order, even
        // when the helper ABI requests a different named argument order.
        std::vector<size_t> order;
        for (const auto& item:b.inputs.items)
            for (size_t i=0;i<names.size();++i)
                if (names[i]==item.first) order.push_back(i);
        for (size_t i=0;i<names.size();++i)
            if (!b.inputs.has(names[i])) order.push_back(i);
        for (auto i=order.rbegin();i!=order.rend();++i)
            entry=inputExpr(b,names[*i],args[*i],entry,proc);
        return entry;
    }
    uint32_t expression(const Block* b, uint32_t dst, uint32_t next, Procedure* proc) {
        if (!b) return constant(Value::emptyStr(),dst,next);
        if (++expressionDepth_>1024 || !activeExpressions_.insert(b->id).second) {
            fail(b,"cyclic or excessively deep expression"); --expressionDepth_; return next;
        }
        struct Scope { Compiler& c; std::string id; ~Scope(){c.activeExpressions_.erase(id);--c.expressionDepth_;} } scope{*this,b->id};
        const auto& op=b->opcode;
        if (op=="procedures_call") return procedureCall(*b,dst,next,proc);
        if(auto music=musicOperations().find(op);music!=musicOperations().end())
            return invoke(*b,H::Music,music->second.second,music->second.first,dst,next,proc);
        if(noopOpcode(op))return discardInputs(*b,constant(Value::undefined(),dst,next),proc);
        if(op=="sensing_online")return constant(Value::boolean(true),dst,next);
        if(op=="sensing_loud") {
            uint32_t loudness=reg(),threshold=reg();
            return constant(Value::num(10),threshold,
                helper(H::Loudness,0,loudness,{},helper(H::Greater,0,dst,{loudness,threshold,0},next)));
        }
        if(op=="event_whentouchingobject")return invoke(*b,H::Touching,{"TOUCHINGOBJECTMENU"},0,dst,next,proc);
        if(op=="event_whengreaterthan") {
            auto f=b->fields.find("WHENGREATERTHANMENU");
            if(f==b->fields.end()){fail(b,"missing greater-than hat sensor");return next;}
            return invoke(*b,H::HatGreater,{"VALUE"},literal(f->second.value),dst,next,proc);
        }
        if (op=="argument_reporter_string_number" || op=="argument_reporter_boolean") {
            const auto f=b->fields.find("VALUE");
            std::u16string name;
            if (f!=b->fields.end() && f->second.value.isString() && f->second.value.asStrPtr()) name=f->second.value.asStrPtr()->view();
            // Parameter frames use a name map in Scratch; duplicate display
            // names overwrite earlier bindings, so the last argument wins.
            uint32_t parameter=0;
            if (proc) for (size_t i=proc->names.size();i>0;--i)
                if (proc->names[i-1]==name) {parameter=proc->params[i-1];break;}
            // Undefined arguments and unbound reporters use the exact core
            // fallback (including last key / compiler feature reporters).
            uint32_t mode=reg();
            Value nameValue=f==b->fields.end()?Value::emptyStr():f->second.value;
            if(!nameValue.isString())nameValue=Value::string(cast::toString(nameValue));
            uint32_t resolve=helper(H::ArgumentFallback,literal(nameValue),dst,{parameter,mode,0},next);
            return constant(Value{op=="argument_reporter_boolean"?uint64_t(1):uint64_t(0)},mode,resolve);
        }
        if (op=="operator_mathop") {
            auto f=b->fields.find("OPERATOR");
            if (f==b->fields.end()) {fail(b,"missing math operator"); return next;}
            return invoke(*b,H::Math,{"NUM"},literal(f->second.value),dst,next,proc);
        }
        auto mapped=operations().find(op);
        if (mapped!=operations().end()) {
            int binding=0;
            if (op.starts_with("data_")) binding=variable(*b,op=="data_variable"?"VARIABLE":"LIST",op!="data_variable");
            return invoke(*b,mapped->second.helper,mapped->second.inputs,binding,dst,next,proc);
        }
        // Numeric/text/colour and menu shadows are static exact Values.
        const bool literalOpcode = op=="text" || op=="colour_picker" || op.starts_with("math_") ||
            op.find("_menu_")!=std::string::npos || op.ends_with("_menu") ||
            op=="event_broadcast_menu" || op=="sensing_currentmenu" ||
            op=="looks_costume" || op=="looks_backdrops" || op=="motion_goto_menu" ||
            op=="motion_glideto_menu" || op=="motion_pointtowards_menu" ||
            op=="sensing_touchingobjectmenu" || op=="sensing_distancetomenu" ||
            op=="sensing_keyoptions" || op=="sensing_of_object_menu";
        if (literalOpcode && b->fields.size()==1) return constant(b->fields.begin()->second.value,dst,next);
        fail(b,"unsupported reporter; no interpreter fallback is permitted"); return next;
    }
    Procedure* procedure(const std::string& code, const Block& caller) {
        auto [it,added]=procedures_.try_emplace(code);
        auto& p=it->second;
        if (p.built || p.building) return &p;
        const auto defId=blocks_.getProcedureDefinition(code);
        const Block* def=blocks_.getBlock(defId);
        if (!def) { procedures_.erase(it); return nullptr; }
        const auto* cb=def->inputs.find("custom_block");
        const Block* proto=cb ? blocks_.getBlock(cb->block) : nullptr;
        if (!proto || !proto->mutation) {fail(&caller,"malformed procedure prototype");return nullptr;}
        proto->mutation->parseArgs();
        p.names=proto->mutation->argumentNames; p.ids=proto->mutation->argumentIds;
        p.defaults=proto->mutation->argumentDefaults; p.warp=proto->mutation->warp();
        if(p.names.size()!=p.ids.size()) {fail(&caller,"procedure argument names/IDs length mismatch");return nullptr;}
        for (size_t i=0;i<p.ids.size();++i) p.params.push_back(reg());
        p.entry=node(Node{}); p.building=true;
        uint32_t retValue=reg(); Node ret; ret.kind=Node::Return;ret.args[0]=retValue;
        uint32_t end=constant(Value::emptyStr(),retValue,node(ret));
        const uint32_t callerControlDepth=controlDepth_;
        controlDepth_=0;
        uint32_t start=chain(def->next,end,&p);
        controlDepth_=callerControlDepth;
        Node bridge; bridge.kind=Node::Copy;bridge.args[0]=0;bridge.result=0;bridge.next=start;
        nodes_[p.entry]=bridge;
        p.building=false;p.built=true;return &p;
    }
    uint32_t procedureCall(const Block& b,uint32_t dst,uint32_t next,Procedure* caller) {
        const std::string code=b.mutation?b.mutation->attr("proccode"):"";
        if (code.empty()) {fail(&b,"procedure call without proccode");return next;}
        Procedure* p=procedure(code,b);
        // Scratch/TurboWarp undefined procedure calls do not evaluate inputs.
        if (!p) return constant(b.mutation && b.mutation->isReporterCall()?Value::emptyStr():Value::undefined(),dst,next);
        std::vector<uint32_t> args; for(size_t i=0;i<p->params.size();++i) args.push_back(reg());
        JsonArray a,params;for(auto r:args)a.emplace_back(int(r));for(auto r:p->params)params.emplace_back(int(r));
        int index=int(calls_.size()); calls_.emplace_back(JsonObject{{"entry",int(p->entry)},{"resume",int(next)},
            {"result",int(dst)},{"args",std::move(a)},{"params",std::move(params)},
            {"warp",p->warp},{"depth",int(controlDepth_)}});
        Node n;n.kind=Node::Call;n.binding=index;uint32_t entry=node(n);
        // Procedure ABI names and source insertion order need not coincide.
        std::vector<size_t> order;
        for(const auto& input:b.inputs.items)for(size_t i=0;i<p->ids.size();++i)if(input.first==p->ids[i])order.push_back(i);
        for(size_t i=0;i<p->ids.size();++i)if(!b.inputs.has(p->ids[i]))order.push_back(i);
        for(auto i=order.rbegin();i!=order.rend();++i) {
            if(b.inputs.has(p->ids[*i]))entry=inputExpr(b,p->ids[*i],args[*i],entry,caller);
            else entry=constant(*i<p->defaults.size()?p->defaults[*i]:Value::emptyStr(),args[*i],entry);
        }
        return entry;
    }
    uint32_t loopYield(uint32_t next,bool force=false) {
        Node y;y.kind=Node::Yield;y.next=next;uint32_t yielding=node(y);
        if(force)return yielding;
        uint32_t warp=reg();return helper(H::IsWarp,0,warp,{},branch(warp,next,yielding,true));
    }
    uint32_t poll(H h,uint32_t next) {
        Node p;p.kind=Node::Poll;p.helper=h;p.next=next;return node(p);
    }
    uint32_t substack(const Block* first,uint32_t next,Procedure* proc) {
        if(!first)return next;
        ++controlDepth_;
        uint32_t entry=chain(first->id,next,proc);
        --controlDepth_;
        return entry;
    }
    uint32_t statement(const Block& b,uint32_t next,Procedure* proc) {
        const auto& op=b.opcode;
        if(auto music=musicOperations().find(op);music!=musicOperations().end())
            return invoke(b,H::Music,music->second.second,music->second.first,0,next,proc);
        if(noopOpcode(op))return discardInputs(b,next,proc);
        if(op=="procedures_definition")return next;
        if(op=="sensing_online" || op=="sensing_loud" || op=="operator_mathop" ||
           op=="argument_reporter_string_number" || op=="argument_reporter_boolean" ||
           op=="event_whengreaterthan" || op=="event_whentouchingobject")
            return expression(&b,reg(),next,proc);
        if(op=="procedures_call")return procedureCall(b,reg(),next,proc);
        if(op=="procedures_return") {
            uint32_t value=reg();Node ret;ret.kind=Node::Return;ret.args[0]=value;
            return inputExpr(b,"VALUE",value,node(ret),proc);
        }
        if(op=="control_if" || op=="control_if_else") {
            uint32_t condition=reg();
            auto* a=input(b,"SUBSTACK");auto* z=input(b,"SUBSTACK2");
            uint32_t yes=substack(a,next,proc);
            uint32_t no=substack(z,next,proc);
            return inputExpr(b,"CONDITION",condition,branch(condition,yes,no),proc);
        }
        if(op=="control_repeat" || op=="control_forever" || op=="control_repeat_until" || op=="control_while" || op=="control_for_each") {
            uint32_t header=node(Node{});
            uint32_t back=loopYield(header);
            const Block* sub=input(b,"SUBSTACK");
            uint32_t body=substack(sub,back,proc);
            if(op=="control_forever") {nodes_[header].kind=Node::Copy;nodes_[header].next=body;return header;}
            if(op=="control_repeat_until" || op=="control_while") {
                uint32_t condition=reg();
                uint32_t test=branch(condition,op=="control_while"?body:next,op=="control_while"?next:body);
                uint32_t expr=inputExpr(b,"CONDITION",condition,test,proc);
                nodes_[header].kind=Node::Copy;nodes_[header].next=expr;return header;
            }
            uint32_t counter=reg(),limit=reg(),zero=reg(),one=reg(),test=reg();
            if(op=="control_repeat") {
                uint32_t decrement=helper(H::Subtract,0,counter,{counter,one,0},body);
                uint32_t predicate=helper(H::Greater,0,test,{counter,zero,0},branch(test,decrement,next));
                nodes_[header].kind=Node::Copy;nodes_[header].next=predicate;
                uint32_t rounded=helper(H::LoopRound,0,counter,{limit,0,0},header);
                uint32_t init=inputExpr(b,"TIMES",limit,rounded,proc);
                return constant(Value::num(0),zero,constant(Value::num(1),one,init));
            }
            int binding=variable(b,"VARIABLE",false);
            uint32_t write=helper(H::SetVariable,binding,0,{counter,0,0},body);
            uint32_t inc=helper(H::Add,0,counter,{counter,one,0},write);
            uint32_t compare=helper(H::Less,0,test,{counter,limit,0},branch(test,inc,next));
            // for-each uses Cast.toNumber(VALUE), NOT Scratch's possibly
            // lexicographic comparison against a nonnumeric string.
            uint32_t rawLimit=reg();
            uint32_t numericLimit=helper(H::Add,0,limit,{rawLimit,zero,0},compare);
            // for-each re-evaluates VALUE on every iteration.
            uint32_t expr=inputExpr(b,"VALUE",rawLimit,numericLimit,proc);
            nodes_[header].kind=Node::Copy;nodes_[header].next=expr;
            return constant(Value::num(0),zero,constant(Value::num(0),counter,constant(Value::num(1),one,header)));
        }
        if(op=="control_wait_until") {
            uint32_t head=node(Node{}),condition=reg();
            uint32_t yield=loopYield(head,true);
            uint32_t expr=inputExpr(b,"CONDITION",condition,branch(condition,next,yield),proc);
            nodes_[head].kind=Node::Copy;nodes_[head].next=expr;return head;
        }
        if(op=="control_wait")return invoke(b,H::WaitBegin,{"DURATION"},0,0,poll(H::WaitPoll,next),proc);
        if(op=="event_broadcastandwait")return invoke(b,H::BroadcastWaitBegin,{"BROADCAST_INPUT"},0,0,poll(H::BroadcastWaitPoll,next),proc);
        if(op=="looks_switchbackdroptoandwait")return invoke(b,H::BackdropWaitBegin,{"BACKDROP"},0,0,poll(H::BackdropWaitPoll,next),proc);
        if(op=="pen_setPenHueToNumber")return invoke(b,H::PenLegacy,{"HUE"},0,0,next,proc);
        if(op=="pen_changePenHueBy")return invoke(b,H::PenLegacy,{"HUE"},1,0,next,proc);
        if(op=="pen_setPenShadeToNumber")return invoke(b,H::PenLegacy,{"SHADE"},2,0,next,proc);
        if(op=="pen_changePenShadeBy")return invoke(b,H::PenLegacy,{"SHADE"},3,0,next,proc);
        if(op=="motion_glidesecstoxy")return invoke(b,H::GlideBegin,{"SECS","X","Y"},0,0,poll(H::GlidePoll,next),proc);
        if(op=="motion_glideto")return invoke(b,H::GlideBegin,{"SECS","TO"},1,0,poll(H::GlidePoll,next),proc);
        // Bubble timers use Runtime::WaitEntry/PROMISE_WAIT, not the
        // polling wait_begin/wait_poll fields on JitCtx.
        if(op=="looks_sayforsecs" || op=="looks_thinkforsecs")return invoke(b,op=="looks_sayforsecs"?H::SayBegin:H::ThinkBegin,{"MESSAGE","SECS"},0,0,next,proc,Node::AsyncBegin);
        if(op=="sound_playuntildone")return invoke(b,H::PlaySoundBegin,{"SOUND_MENU"},0,0,next,proc,Node::SoundBegin);
        if(op=="sensing_askandwait")return invoke(b,H::AskBegin,{"QUESTION"},0,0,next,proc,Node::AsyncBegin);
        if(op=="control_all_at_once") { const auto* sub=input(b,"SUBSTACK");return substack(sub,next,proc); }
        if(op=="control_stop") {
            auto f=b.fields.find("STOP_OPTION");std::u16string value;
            if(f!=b.fields.end() && f->second.value.isString() && f->second.value.asStrPtr())value=f->second.value.asStrPtr()->view();
            if(value==u"this script" && proc) {
                // Scratch stops at the nearest procedures_call frame. The
                // caller continues AFTER its already-evaluated arguments;
                // reporter procedures retain their default empty-string return.
                uint32_t result=reg();Node ret;ret.kind=Node::Return;ret.args[0]=result;
                return constant(Value::emptyStr(),result,node(ret));
            }
            if(value!=u"all" && value!=u"this script" &&
               value!=u"other scripts in sprite" && value!=u"other scripts in stage")return next;
            H h=value==u"all"?H::StopAll:value==u"this script"?H::StopScript:H::StopOthers;
            uint32_t n=helper(h,0,0,{},next);
            if(h!=H::StopOthers)nodes_[n].kind=Node::Terminal;
            return n;
        }
        if(op=="control_delete_this_clone") {
            uint32_t n=helper(H::DeleteClone,0,0,{},next);nodes_[n].kind=Node::DeleteClone;return n;
        }
        if(op=="data_showvariable" || op=="data_hidevariable" || op=="data_showlist" || op=="data_hidelist") {
            bool list=op=="data_showlist" || op=="data_hidelist";
            uint32_t visible=reg();return constant(Value::boolean(op=="data_showvariable"||op=="data_showlist"),visible,
                helper(H::Monitor,variable(b,list?"LIST":"VARIABLE",list),0,{visible,0,0},next));
        }
        auto mapped=operations().find(op);
        if(mapped!=operations().end()) {
            int binding=0;
            if(op.starts_with("data_")) {
                bool list=op!="data_variable" && op!="data_setvariableto" && op!="data_changevariableby";
                binding=variable(b,list?"LIST":"VARIABLE",list);
            }
            return invoke(b,mapped->second.helper,mapped->second.inputs,binding,0,next,proc);
        }
        fail(&b,"unsupported statement; no interpreter fallback is permitted");return next;
    }
    uint32_t chain(const std::string& first,uint32_t next,Procedure* proc) {
        if(first.empty())return next;
        std::vector<const Block*> chain;
        std::set<std::string> seen;
        std::string id=first;
        while(!id.empty()) {
            const Block* b=blocks_.getBlock(id);
            if(!b) {fail(nullptr,"missing block " + id);return next;}
            if(!seen.insert(id).second || activeChains_.count(id)) {fail(b,"cyclic source chain");return next;}
            chain.push_back(b); id=b->next;
            if(chain.size()>100000) {fail(b,"source chain exceeds compiler capacity");return next;}
        }
        for(auto* b:chain)activeChains_.insert(b->id);
        uint32_t entry=next;
        for(auto i=chain.rbegin();i!=chain.rend();++i)entry=statement(**i,entry,proc);
        for(auto* b:chain)activeChains_.erase(b->id);
        return entry;
    }
    void emitLoad(Code& c,uint32_t r) {c.localGet(0);c.i64Load(3,r*8);}
    // The helper mailbox lives right after the register file: 8 bytes of
    // header + three i64 arg slots, all reached through the same ctx pointer.
    void emitMailbox(Code& c) {c.localGet(0);c.i32Const(int32_t(registers_)*8);c.i32Add();}
    // Share mailbox setup across slow paths. A separate stub per arity
    // avoids materializing undefined arguments at every numeric guard.
    std::array<uint32_t,4> helperStubs_{};
    void buildHelperStubs(Module& m) {
        using T = ValType;
        for (uint32_t argc=0; argc<=3; ++argc) {
            std::vector<T> params{T::I32,T::I64};
            params.resize(2+argc,T::I64);
            auto index = m.addFunc(m.type(params,{T::I64}));
            helperStubs_[argc] = index;
            auto& body=m.code(index);
            const auto base = registers_*8;
            body.localGet(0); body.localGet(1); body.i64Store(3,base);
            for (uint32_t i=0;i<3;++i) {
                body.localGet(0);
                if (i<argc) body.localGet(2+i);
                else body.i64Const(val::kUndefined);
                body.i64Store(3,base+8+i*8);
            }
            body.localGet(0); emitMailbox(body); body.call(0); body.drop();
            body.localGet(0); body.i64Load(3,base); body.end();
        }
    }
    void emitCall(Code& c,H h,int binding,std::array<uint32_t,3> args) {
        if (helperStubs_[0]) {
            size_t argc=args.size();
            while (argc && !args[argc-1]) --argc;
            c.localGet(0); c.i64Const((uint64_t(uint32_t(binding))<<32) | uint32_t(h));
            for (size_t i=0;i<argc;++i) {
                if (args[i]) emitLoad(c,args[i]); else c.i64Const(val::kUndefined);
            }
            c.call(helperStubs_[argc]); return;
        }
        emitMailbox(c);c.i32Const(int(h));c.i32Store(2,0);
        emitMailbox(c);c.i32Const(binding);c.i32Store(2,4);
        for(size_t i=0;i<args.size();++i) {
            emitMailbox(c);
            if(args[i])emitLoad(c,args[i]);else c.i64Const(int64_t(val::kUndefined));
            c.i64Store(3,8+i*8);
        }
        c.localGet(0);emitMailbox(c);c.call(0);c.drop(); // status i32 unused
        emitMailbox(c);c.i64Load(3,0);
    }
    void emitPc(Code& c,uint32_t pc) {c.localGet(0);c.i64Const(pc);c.i64Store(3,0);}
    void emitStatus(Code& c,int status){c.i32Const(status);c.return_();}
    // Tagged strings, booleans and Scratch NaN are all IEEE NaNs. Guard
    // before computing; the slow helper handles Scratch coercion exactly.
    void emitFastHelper(Code& c, const Node& n) {
        const auto slow = [&] {
            if (n.result) c.localGet(0);
            emitCall(c,n.helper,n.binding,n.args);
            if (n.result) c.i64Store(3,n.result*8); else c.drop();
        };
        if (n.helper == H::Constant || n.helper == H::IsWarp) {
            if (!n.result) return;
            c.localGet(0); c.localGet(0);
            if (n.helper == H::Constant) {
                c.i32Load(2,8*(registers_+kFullLiteralBase)); c.i64Load(3,8*n.binding);
            } else c.i64Load(3,8*(registers_+kFullWarp));
            c.i64Store(3,n.result*8);
            return;
        }
        const auto operand = [&](uint32_t reg) {
            auto known = numericLiterals_.find(reg);
            if (known != numericLiterals_.end()) c.f64Const(known->second);
            else if (booleans_.count(reg)) {
                // Arithmetic treats a comparison result as 0 or 1. Do not
                // rewrite its tagged register: string consumers still need it.
                emitLoad(c,reg); c.i64Const(val::kTrue); c.i64Eq(); c.f64ConvertI32U();
            } else { c.localGet(0); c.f64Load(3,reg*8); }
        };
        const auto numeric = [&](uint32_t local) {
            c.localGet(local); c.localGet(local); c.f64Eq();
        };
        const auto storeNumber = [&] {
            // Arithmetic may produce NaN: never publish its payload as a tag.
            c.localSet(3); c.localGet(3); c.i64ReinterpretF64();
            c.i64Const(val::kNan); numeric(3); c.select(); c.i64Store(3);
        };
        if (n.helper == H::Variable || n.helper == H::SetVariable || n.helper == H::ChangeVariable) {
            c.localGet(0); c.i32Load(2,8*(registers_+kFullSlots+n.binding)); c.localTee(2);
            c.if_();
            if (n.helper == H::Variable) {
                if (n.result) { c.localGet(0); c.localGet(2); c.i64Load(3); c.i64Store(3,n.result*8); }
            } else if (n.helper == H::SetVariable) {
                c.localGet(2); emitLoad(c,n.args[0]); c.i64Store(3);
            } else {
                c.localGet(2); c.f64Load(3); c.localSet(3);
                operand(n.args[0]); c.localSet(4);
                numeric(3); numeric(4); c.i32And(); c.if_();
                c.localGet(2); c.localGet(3); c.localGet(4); c.f64Add(); storeNumber();
                c.else_(); slow(); c.end();
            }
            c.else_(); slow(); c.end(); return;
        }
        if (n.helper == H::ArgumentFallback && n.args[0] && n.result) {
            emitLoad(c,n.args[0]); c.localTee(1); c.i64Const(val::kUndefined); c.i64Eq();
            c.if_(); slow(); c.else_();
            c.localGet(0); c.localGet(1); c.i64Store(3,n.result*8); c.end(); return;
        }
        const bool replace = n.helper == H::ListReplace && !n.result;
        if (replace || (n.result && (n.helper == H::ListItem || n.helper == H::ListLength))) {
            // Check the one-based index before converting it. Keywords,
            // tagged values, non-flat storage and wrapped indices use listGet.
            c.block(); c.block();
            if (replace) {
                // Older runtimes and instrumented lists leave this word zero.
                c.localGet(0); c.i32Load(2,8*(registers_+kFullSlots+n.binding)+4);
                c.i32Const(1); c.i32Ne(); c.brIf(0);
            }
            c.localGet(0); c.i32Load(2,8*(registers_+kFullSlots+n.binding));
            c.localTee(2); c.i32Eqz(); c.brIf(0);
            c.localGet(2); c.i32Load(2); c.localTee(2); c.i32Eqz(); c.brIf(0);
            if (n.helper == H::ListLength) {
                c.localGet(0); c.localGet(2); c.i32Load(2,kFullListLen);
                c.f64ConvertI32U(); c.f64Store(3,n.result*8);
            } else {
                c.localGet(2); c.i32Load(2,kFullListExtra); c.brIf(0);
                c.localGet(0); c.f64Load(3,n.args[0]*8); c.localTee(3);
                c.f64Const(1); c.f64Ge(); c.i32Eqz(); c.brIf(0);
                c.localGet(3); c.localGet(2); c.i32Load(2,kFullListLen);
                c.f64ConvertI32U(); c.f64Gt(); c.brIf(0);
                if (!replace) c.localGet(0);
                c.localGet(2); c.i32Load(2,kFullListItems);
                c.localGet(3); c.i32TruncF64U(); c.i32Const(1); c.i32Sub();
                c.i32Const(3); c.i32Shl(); c.i32Add();
                if (replace) {
                    emitLoad(c,n.args[1]); c.localTee(1); c.i64Store(3);
                    c.localGet(2); c.i32Const(1); c.i32Store8(0,kFullListDirty);
                    // Match SList::replace0's monotone numeric feedback,
                    // including Scratch's canonical numeric NaN.
                    c.localGet(1); c.f64ReinterpretI64(); c.localSet(4);
                    numeric(4); c.localGet(1); c.i64Const(val::kNan); c.i64Eq(); c.i32Or();
                    c.i32Eqz(); c.if_(); c.localGet(2); c.i32Const(0);
                    c.i32Store8(0,kFullListNumeric); c.end();
                } else { c.i64Load(3); c.i64Store(3,n.result*8); }
            }
            c.br(1); c.end(); slow(); c.end(); return;
        }
        if (n.result && (n.helper == H::Not || n.helper == H::And || n.helper == H::Or) &&
            booleans_.count(n.args[0]) && (n.helper == H::Not || booleans_.count(n.args[1]))) {
            c.localGet(0); c.i64Const(val::kTrue); c.i64Const(val::kFalse);
            emitLoad(c,n.args[0]); c.i64Const(val::kTrue); c.i64Eq();
            if (n.helper == H::Not) c.i32Eqz();
            else {
                emitLoad(c,n.args[1]); c.i64Const(val::kTrue); c.i64Eq();
                if (n.helper == H::And) c.i32And(); else c.i32Or();
            }
            c.select(); c.i64Store(3,n.result*8); return;
        }
        if (n.result && n.helper == H::Math) {
            std::u16string op;
            for (const auto& ch : literals_[n.binding].get("text").asArray())
                op += char16_t(ch.asNumber());
            if (op == u"floor" || op == u"ceiling" || op == u"abs" || op == u"sqrt") {
                operand(n.args[0]); c.localSet(3); numeric(3); c.if_();
                c.localGet(0); c.i32Const(n.result*8); c.i32Add(); c.localGet(3);
                if (op == u"floor") c.f64Floor();
                else if (op == u"ceiling") c.f64Ceil();
                else if (op == u"abs") c.f64Abs();
                else c.f64Sqrt();
                storeNumber(); c.else_(); slow(); c.end(); return;
            }
        }
        if (n.result && n.helper == H::Modulo) {
            // Texture coordinates often wrap an integral floor result by
            // a positive width. Guard both conversions before i32.rem_s;
            // the generic path handles fractions, tags and zero divisors.
            operand(n.args[0]); c.localSet(3);
            operand(n.args[1]); c.localSet(4);
            const auto integral = [&](uint32_t local) {
                c.localGet(local); c.localGet(local); c.f64Trunc(); c.f64Eq();
            };
            integral(3); integral(4); c.i32And();
            c.localGet(3); c.f64Abs(); c.f64Const(2147483648.0); c.f64Lt(); c.i32And();
            c.localGet(4); c.f64Const(0); c.f64Gt(); c.i32And();
            c.localGet(4); c.f64Const(2147483648.0); c.f64Lt(); c.i32And();
            c.if_();
            c.localGet(0);
            c.localGet(3); c.i32TruncF64S(); c.localGet(4); c.i32TruncF64S();
            c.i32RemS(); c.localSet(2);
            // Scratch adjusts negative remainders, but fmod(-n,n) is -0.
            c.localGet(2); c.f64ConvertI32S(); c.localGet(4); c.f64Add();
            c.localGet(2); c.f64ConvertI32S(); c.localGet(3); c.f64CopySign();
            c.localGet(2); c.i32Const(0); c.i32LtS(); c.select();
            c.f64Store(3,n.result*8);
            c.else_(); slow(); c.end(); return;
        }
        if (n.result && n.helper == H::LoopRound) {
            // An already integral count needs no JS rounding. Keep the
            // fallback for fractional counts close to a rounding boundary.
            operand(n.args[0]); c.localTee(3); c.localGet(3); c.f64Trunc(); c.f64Eq();
            c.if_(); c.localGet(0); c.localGet(3); c.f64Const(0); c.f64Max();
            c.f64Store(3,n.result*8); c.else_(); slow(); c.end(); return;
        }
        const bool arithmetic = n.helper >= H::Add && n.helper <= H::Divide;
        const bool comparison = n.helper >= H::Less && n.helper <= H::Equal;
        if (!n.result || (!arithmetic && !comparison)) { slow(); return; }
        operand(n.args[0]); c.localSet(3);
        operand(n.args[1]); c.localSet(4);
        numeric(3); numeric(4); c.i32And(); c.if_();
        c.localGet(0); c.i32Const(n.result*8); c.i32Add();
        if (comparison) { c.i64Const(val::kTrue); c.i64Const(val::kFalse); }
        c.localGet(3); c.localGet(4);
        switch (n.helper) {
        case H::Add: c.f64Add(); break;
        case H::Subtract: c.f64Sub(); break;
        case H::Multiply: c.f64Mul(); break;
        case H::Divide: c.f64Div(); break;
        case H::Less: c.f64Lt(); break;
        case H::Greater: c.f64Gt(); break;
        case H::Equal: c.f64Eq(); break;
        default: break;
        }
        if (comparison) { c.select(); c.i64Store(3); }
        else storeNumber();
        c.else_(); slow(); c.end();
    }
    JsonValue build(const Block* top, bool fastSlots) {
        if(!top) {fail(nullptr,"missing script entry");return {};}
        static const std::set<std::string> hats={"event_whenflagclicked","event_whenbroadcastreceived","event_whenkeypressed","event_whenthisspriteclicked","event_whenstageclicked","event_whenbackdropswitchesto","control_start_as_clone"};
        const bool edge=top->opcode=="event_whengreaterthan" || top->opcode=="event_whentouchingobject";
        if(!hats.count(top->opcode) && !edge) {fail(top,"unsupported hat; no interpreter predicate is permitted");return {};}
        uint32_t done=node(Node{});
        uint32_t entry=chain(top->next,done,nullptr);
        if(edge) {
            uint32_t predicate=reg(),rising=reg();
            // startHats evaluates an edge predicate immediately, but the
            // accepted script body must wait for the normal scheduler phase.
            Node boundary;boundary.kind=Node::HatBoundary;boundary.next=entry;
            uint32_t accepted=node(boundary);
            uint32_t test=helper(H::EdgeTest,0,rising,{predicate,0,0},branch(rising,accepted,done,true));
            entry=expression(top,predicate,test,nullptr);
        }
        if(!error_.empty())return {};
        Module m;m.importMemory("env","memory",1);
        uint32_t ht=m.type({ValType::I32,ValType::I32},{ValType::I32});
        m.importFunc("env",fastSlots ? "gSlots" : "g",ht);
        uint32_t ft=m.type({ValType::I32},{ValType::I32});uint32_t f=m.addFunc(ft);m.exportFunc("f",f);
        if (fastSlots && nodes_.size() >= 64) buildHelperStubs(m);
        auto& c=m.code(f);c.local(ValType::I64); // local1 is a non-GC raw helper result
        if (fastSlots) {
            c.local(ValType::I32); c.local(ValType::F64,2); c.local(ValType::I32);
            // Budget counts dispatches, not nodes. Each segment is confined
            // to one 64-PC window; all backwards edges pay one dispatch.
            c.i32Const(32); c.localSet(5); c.loop();
            c.localGet(5); c.i32Eqz(); c.if_(); emitStatus(c,0); c.end();
            c.localGet(5); c.i32Const(1); c.i32Sub(); c.localSet(5);
        }
        // Nodes are built from tail to head. Emit them in reverse so the
        // common continuation falls through, and dispatch resumed PCs once.
        // The outer block is the invalid-PC trap, not a valid continuation.
        const uint32_t count = uint32_t(nodes_.size());
        const auto batchHelper = [fastSlots](H h) {
            return h <= H::ListContents || h == H::IsWarp || h == H::LoopRound ||
                   h == H::ToBoolean || (fastSlots && (h == H::ArgumentFallback || (h >= H::Move && h <= H::GetDirection) ||
                       (h >= H::PenUp && h <= H::PenChangeParam)));
        };
        // Only open labels for PCs reachable other than by fallthrough.
        // This avoids a nested block for every arithmetic temporary, while
        // keeping the serialized PC numbers and control stack unchanged.
        std::vector<bool> label(count, !fastSlots);
        label[entry] = true;
        for (const auto& call : calls_) {
            label[uint32_t(call.get("entry").asNumber())] = true;
            label[uint32_t(call.get("resume").asNumber())] = true;
        }
        for (uint32_t pc=0; pc<count; ++pc) {
            const auto& n=nodes_[pc];
            if (n.kind == Node::Poll) label[pc] = true;
            if (n.kind == Node::Branch) label[n.other] = true;
            const bool falls = n.kind == Node::Copy || n.kind == Node::Branch ||
                               (n.kind == Node::Helper && batchHelper(n.helper));
            if (n.next < count && (!falls || pc%64 == 0 || n.next != pc-1)) label[n.next] = true;
        }
        std::vector<uint32_t> depths(count), outer(count);
        uint32_t labels = 0;
        for (uint32_t i=0; i<count; ++i) {
            outer[i] = labels;
            if (label[i]) ++labels;
        }
        c.block();
        for (uint32_t i=0; i<count; ++i) {
            if (label[i]) c.block();
            depths[i] = label[i] ? labels-1-outer[i] : labels;
        }
        emitLoad(c,0); c.i32WrapI64(); c.brTable(depths, labels);
        for (uint32_t pc = count; pc-- > 0;) {
            if (label[pc]) c.end();
            const Node& n = nodes_[pc];
            const uint32_t dispatch = outer[pc]+1;
            auto advance = [&] {
                // Bound work between scheduler budget checks, even in a
                // very long expression. Async operations always exit.
                if (pc % 64 && n.next == pc - 1) return;
                if (fastSlots && n.next < pc && n.next/64 == pc/64) {
                    c.br(outer[pc]-1-outer[n.next]); return;
                }
                emitPc(c,n.next);
                if (fastSlots) c.br(dispatch); else emitStatus(c,0);
            };
            switch(n.kind) {
            case Node::Done:emitStatus(c,2);break;
            case Node::Copy:
                if(n.result){c.localGet(0);emitLoad(c,n.args[0]);c.i64Store(3,n.result*8);}
                advance();break;
            case Node::Helper:
                if (fastSlots) emitFastHelper(c,n);
                else {
                    if(n.result)c.localGet(0);
                    emitCall(c,n.helper,n.binding,n.args);
                    if(n.result)c.i64Store(3,n.result*8);else c.drop();
                }
                if (batchHelper(n.helper)) {
                    advance();
                } else {
                    emitPc(c,n.next);emitStatus(c,0);
                }
                break;
            case Node::Branch:
                if (n.raw) emitLoad(c,n.args[0]);
                else if (fastSlots && booleans_.count(n.args[0])) {
                    emitLoad(c,n.args[0]); c.i64Const(val::kTrue); c.i64Eq(); c.i64ExtendI32U();
                }
                else if (fastSlots) {
                    emitLoad(c,n.args[0]); c.localTee(1); c.i64Const(val::kTrue); c.i64Eq();
                    c.localGet(1); c.i64Const(val::kFalse); c.i64Eq(); c.i32Or(); c.if_();
                    c.localGet(1); c.i64Const(val::kTrue); c.i64Eq(); c.i64ExtendI32U(); c.localSet(1);
                    c.else_(); emitCall(c,H::ToBoolean,0,n.args); c.localSet(1); c.end(); c.localGet(1);
                } else emitCall(c,H::ToBoolean,0,n.args);
                c.i64Eqz();
                if (fastSlots && n.other < pc && n.other/64 == pc/64) c.brIf(outer[pc]-1-outer[n.other]);
                else {
                    c.if_(); emitPc(c,n.other);
                    if (fastSlots) c.br(dispatch+1); else emitStatus(c,0);
                    c.end();
                }
                advance();break;
            case Node::Yield:emitPc(c,n.next);emitStatus(c,1);break;
            case Node::HatBoundary:emitPc(c,n.next);emitStatus(c,3);break;
            case Node::Poll:
                emitCall(c,n.helper,n.binding,{});c.localSet(1);
                c.localGet(1);c.i64Eqz();c.if_();emitPc(c,n.next);emitStatus(c,0);c.end();
                emitPc(c,pc);c.localGet(1);c.i64Const(1);c.i64Eq();c.if_();emitStatus(c,1);c.end();emitStatus(c,0);break;
            case Node::Call:
            case Node::Return:
                if (n.kind == Node::Call) emitCall(c,H::Call,n.binding,{});
                else emitCall(c,H::Return,0,n.args);
                // Only the runtime knows whether this transition requested
                // a recursive yield or completed the activation. Older slot
                // runtimes return tagged undefined, also ending the batch.
                if (fastSlots) { c.i64Const(1); c.i64Eq(); c.brIf(dispatch); }
                else c.drop();
                emitStatus(c,0); break;
            case Node::AsyncBegin:
                emitPc(c,n.next);emitCall(c,n.helper,n.binding,n.args);c.drop();emitStatus(c,1);break;
            case Node::SoundBegin:
                emitPc(c,n.next);emitCall(c,n.helper,n.binding,n.args);c.i32WrapI64();c.return_();break;
            case Node::Terminal:
                emitCall(c,n.helper,n.binding,n.args);c.drop();emitStatus(c,2);break;
            case Node::DeleteClone:
                emitCall(c,H::DeleteClone,0,{});c.i64Eqz();c.if_();
                emitPc(c,n.next);emitStatus(c,0);c.else_();emitStatus(c,2);c.end();break;
            }
        }
        c.end();
        if (fastSlots) c.end(); // dispatch loop
        c.unreachable();c.end();
        auto bytes=m.finish();static const char* hex="0123456789abcdef";std::string binary;
        binary.reserve(bytes.size()*2);for(auto b:bytes){binary+=hex[b>>4];binary+=hex[b&15];}
        return JsonObject{{"format",std::string("full-aot-v1")},{"module",std::move(binary)},
            {"fastSlots",fastSlots},{"registers",int(registers_)},{"entry",int(entry)},{"variables",std::move(variables_)},
            {"literals",std::move(literals_)},{"calls",std::move(calls_)}};
    }
};
} // namespace
JsonValue compileFullAot(Blocks& blocks,const Block* top,std::string& error,bool fastSlots) {
    error.clear();Compiler compiler(blocks,error);return compiler.build(top,fastSlots);
}
} // namespace xyo::wasm
