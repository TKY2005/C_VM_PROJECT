#include "Linker.hpp"
#include<functional>
#include<array>
#include<iostream>
#include<limits>
#include<sstream>

namespace tkyl {
namespace {
struct Pending : std::runtime_error { explicit Pending(const std::string& message):std::runtime_error(message){} };
struct InputRef { size_t object, section; uint32_t offset=0; };
struct Output {
    std::string name;
    std::vector<InputRef> inputs;
    uint8_t type=0, flags=0;
    uint32_t alignment=1, size=0;
    std::optional<uint32_t> address;
    OutputSection* rule=nullptr;
    tkyo::Bytes bytes;
};
bool glob(const std::string& pattern,const std::string& text) {
    size_t p=0,t=0,star=std::string::npos,retry=0;
    while(t<text.size()) {
        if(p<pattern.size()&&(pattern[p]=='?'||pattern[p]==text[t])){++p;++t;}
        else if(p<pattern.size()&&pattern[p]=='*'){star=p++;retry=t;}
        else if(star!=std::string::npos){p=star+1;t=++retry;}
        else return false;
    }
    while(p<pattern.size()&&pattern[p]=='*')++p;
    return p==pattern.size();
}
struct AddressValue { int64_t number = 0; int segment = -1; };
bool layoutSymbol(const std::string& name) {
    static const std::set<std::string> names{"__data_file_offset", "__code_memory_size",
        "__data_memory_size", "__load_alignment", "__entry_offset"};
    return names.count(name) != 0;
}
struct Model {
    std::vector<tkyo::ObjectFile> objects;
    std::vector<Output> outputs;
    std::map<std::pair<size_t,size_t>,std::pair<size_t,uint32_t>> contributions;
    std::map<std::string,std::pair<size_t,size_t>> globals;
    std::map<std::string,SymbolDefinition*> constants;
    std::map<std::string,size_t> names;
    std::map<OutputSection*,size_t> ruleOutputs;
    std::vector<size_t> otherOutputs;
    Setting* base=nullptr;
    Setting* entry=nullptr;
    std::optional<uint64_t> cursor=0x10000;
    uint64_t imageEnd=0;
    bool segmented = true;
    unsigned activeGroup = 0;
    std::array<std::optional<uint64_t>, 2> cursors{{16, 16}};
    std::map<std::string, int64_t> builtins;
};
unsigned outputGroup(const Model& model, const Output& output) {
    return model.segmented && !(output.flags & tkyo::Exec) ? 1 : 0;
}
void selectGroup(Model& model, unsigned group) {
    model.cursors[model.activeGroup] = model.cursor;
    model.activeGroup = group;
    model.cursor = model.cursors[group];
}
class Evaluator : public Visitor {
    Model& model;
    std::set<std::string> active;
    const Output& section(const std::string& name) const {
        auto found = model.names.find(name);
        if (found == model.names.end()) throw Pending("unknown output section: " + name);
        return model.outputs[found->second];
    }
    int segment(const Output& output) const {
        return model.segmented ? int(outputGroup(model, output)) : -1;
    }
    AddressValue symbolValue(const std::string& name) {
        auto builtin = model.builtins.find(name);
        if (builtin != model.builtins.end()) return {builtin->second, -1};
        auto c = model.constants.find(name);
        if (c != model.constants.end()) {
            if (!active.insert(name).second) throw Pending("cyclic linker symbol: " + name);
            try { auto value = evaluate(*c->second->expression); active.erase(name); return value; }
            catch (...) { active.erase(name); throw; }
        }
        auto found = model.globals.find(name);
        if (found == model.globals.end()) throw Pending("undefined symbol: " + name);
        return objectAddress(found->second.first, found->second.second);
    }
    int64_t binary(const std::string& op,int64_t a,int64_t b) {
        int64_t result=0;
        if(op=="+"){tkyo::require(!__builtin_add_overflow(a,b,&result),"expression overflow");return result;}
        if(op=="-"){tkyo::require(!__builtin_sub_overflow(a,b,&result),"expression overflow");return result;}
        if(op=="*"){tkyo::require(!__builtin_mul_overflow(a,b,&result),"expression overflow");return result;}
        if(op=="/"||op=="%") {tkyo::require(b && !(a==INT64_MIN&&b==-1),"division by zero or overflow");return op=="/"?a/b:a%b;}
        if(op=="<<"||op==">>"){tkyo::require(b>=0&&b<32,"invalid shift count");return op=="<<"?int64_t(uint64_t(uint32_t(a))<<b):int64_t(uint32_t(a)>>b);}
        if(op=="&")return a&b;
        if(op=="|")return a|b;
        if(op=="^")return a^b;
        if(op=="==")return a==b;
        if(op=="!=")return a!=b;
        if(op=="<")return a<b;
        if(op=="<=")return a<=b;
        if(op==">")return a>b;
        if(op==">=")return a>=b;
        if(op=="&&")return a&&b;
        if(op=="||")return a||b;
        throw std::runtime_error("unknown binary operator");
    }
public:
    explicit Evaluator(Model& model):model(model){}
    AddressValue objectAddress(size_t object, size_t index) {
        const auto& symbol = model.objects[object].symbols.at(index);
        if (symbol.section == tkyo::Undefined) return symbolValue(symbol.name);
        if (symbol.section == tkyo::Absolute) return {symbol.value, -1};
        auto contribution = model.contributions.find({object, symbol.section});
        tkyo::require(contribution != model.contributions.end(), "symbol's section was not selected: " + symbol.name);
        const auto& output = model.outputs[contribution->second.first];
        if (!output.address) throw Pending("section address not resolved: " + output.name);
        return {int64_t(*output.address) + contribution->second.second + symbol.value, segment(output)};
    }
    int64_t objectSymbol(size_t object, size_t index) { return objectAddress(object, index).number; }
    AddressValue evaluate(Expr& e) {
        if (e.kind == Expr::Number) return {e.number, -1};
        if (e.kind == Expr::Name) {
            if (e.text == ".") {
                if (!model.cursor) throw Pending("layout cursor is unresolved");
                return {int64_t(*model.cursor), model.segmented ? int(model.activeGroup) : -1};
            }
            if (!e.text.empty() && e.text[0] == '.') {
                const auto& output = section(e.text);
                if (!output.address) throw Pending("unresolved output section: " + e.text);
                return {*output.address, segment(output)};
            }
            return symbolValue(e.text);
        }
        if (e.kind == Expr::Call) {
            tkyo::require(e.children.size() == 1 && e.children[0]->kind == Expr::Name, "section built-ins require one section name");
            const auto& output = section(e.children[0]->text);
            if (e.text == "sizeof") return {output.size, -1};
            tkyo::require(e.text == "addr" || e.text == "endof", "unknown built-in: " + e.text);
            if (!output.address) throw Pending("unresolved output section: " + output.name);
            return {int64_t(*output.address) + (e.text == "endof" ? output.size : 0), segment(output)};
        }
        auto left = evaluate(*e.children[0]);
        if (e.kind == Expr::Unary) {
            if (e.text == "+") return left;
            if (e.text == "!") return {!left.number, -1};
            tkyo::require(left.segment < 0, "unary arithmetic on a segment address");
            if (e.text == "-") { tkyo::require(left.number != INT64_MIN, "unary overflow"); return {-left.number, -1}; }
            return {uint32_t(~uint32_t(left.number)), -1};
        }
        if (e.text == "@") {
            tkyo::require(e.children[1]->kind == Expr::Name && !e.children[1]->text.empty() && e.children[1]->text[0] == '.', "@ requires an allocated output section");
            const int group = segment(section(e.children[1]->text));
            tkyo::require(left.segment < 0 || left.segment == group, "cannot requalify an address into another segment");
            return {left.number, group}; // Qualification never adds the section's offset.
        }
        if (e.text == "&&" && !left.number) return {0, -1};
        if (e.text == "||" && left.number) return {1, -1};
        auto right = evaluate(*e.children[1]);
        tkyo::require(left.segment < 0 || right.segment < 0 || left.segment == right.segment, "expression mixes CS and DS addresses");
        int group = -1;
        if (e.text == "+") {
            tkyo::require(left.segment < 0 || right.segment < 0, "cannot add two segment addresses");
            group = left.segment >= 0 ? left.segment : right.segment;
        } else if (e.text == "-") {
            tkyo::require(left.segment >= 0 || right.segment < 0, "cannot subtract a segment address from an integer");
            group = right.segment >= 0 ? -1 : left.segment;
        } else if (e.text == "&" || e.text == "|" || e.text == "^" || e.text == "<<" || e.text == ">>") {
            tkyo::require(right.segment < 0, "address mask/shift must be an integer");
            group = left.segment;
        } else if (e.text == "*" || e.text == "/" || e.text == "%") {
            tkyo::require(left.segment < 0 && right.segment < 0, "arithmetic requires integer operands");
        }
        return {binary(e.text, left.number, right.number), group};
    }
    int64_t visit(Expr& e) override { return evaluate(e).number; }
};
class SettingsVisitor : public Visitor {
    Model& model;
public:
    explicit SettingsVisitor(Model& m):model(m){}
    int64_t visit(Setting& n) override { (n.name=="base"?model.base:model.entry)=&n;return 0; }
    int64_t visit(SymbolDefinition& n) override {
        tkyo::require(!model.globals.count(n.name),"linker symbol conflicts with object definition: "+n.name);
        tkyo::require(!layoutSymbol(n.name), "layout export symbol is reserved: " + n.name);
        model.constants[n.name]=&n;return 0;
    }
};
class SelectionVisitor : public Visitor {
    Model& model;
    std::set<std::pair<size_t,size_t>> claimed;
    std::string configPath;
    bool hasOthers=false;
    void add(Output& out,size_t o,size_t s) {
        const auto& in=model.objects[o].sections[s];
        if(out.inputs.empty()){out.type=in.type;out.flags=in.flags;}
        tkyo::require(out.type==in.type&&out.flags==in.flags,"incompatible sections combined into "+out.name);
        out.alignment=std::max(out.alignment,in.alignment);
        auto offset=tkyo::checked(tkyo::align(out.size,in.alignment));
        out.inputs.push_back({o,s,offset});out.size=tkyo::checked(uint64_t(offset)+in.memorySize);claimed.insert({o,s});
    }
    bool fileMatch(const std::string& pattern,const std::string& file) const {
        if(pattern=="*")return true;
        const auto input=std::filesystem::u8path(file);
        if(pattern.find('/')==std::string::npos&&pattern.find('\\')==std::string::npos)return glob(pattern,input.filename().generic_u8string());
        const auto candidate=(std::filesystem::u8path(configPath).parent_path()/std::filesystem::u8path(pattern)).lexically_normal();
        return glob(std::filesystem::absolute(candidate).generic_u8string(),std::filesystem::absolute(input).lexically_normal().generic_u8string());
    }
    void commit(Output out,OutputSection* rule) {
        // Missing sections are optional, but explicit placement still evaluates only for existing regions.
        if(out.inputs.empty())return;
        tkyo::require(!model.names.count(out.name),"duplicate output section: "+out.name);
        const size_t index=model.outputs.size();model.names[out.name]=index;
        if(rule)model.ruleOutputs[rule]=index;else model.otherOutputs.push_back(index);
        for(const auto& input:out.inputs)model.contributions[{input.object,input.section}]={index,input.offset};
        model.outputs.push_back(std::move(out));
    }
public:
    SelectionVisitor(Model& m,const std::string& path):model(m),configPath(path){}
    int64_t visit(Others&) override {tkyo::require(!hasOthers,"duplicate others clause");hasOthers=true;return 0;}
    int64_t visit(OutputSection& n) override {
        Output out;out.name=n.name;out.rule=&n;
        for(const auto& selector:n.selectors){
            std::vector<size_t> files;
            for(size_t o=0;o<model.objects.size();++o)if(fileMatch(selector.file,model.objects[o].path))files.push_back(o);
            const bool literal=selector.file.find_first_of("*?")==std::string::npos;
            tkyo::require(!literal||files.size()==1,"missing or ambiguous input selector: "+selector.file);
            for(auto o:files)for(size_t s=0;s<model.objects[o].sections.size();++s){
                const auto& section=model.objects[o].sections[s];
                if(!(section.flags&tkyo::Alloc)||claimed.count({o,s}))continue;
                for(const auto& pattern:selector.sections)if(glob(pattern,section.name)){add(out,o,s);break;}
            }
        }
        commit(std::move(out),&n);return 0;
    }
    void remaining(){
        std::vector<Output> others;std::map<std::string,size_t> names;
        for(size_t o=0;o<model.objects.size();++o)for(size_t s=0;s<model.objects[o].sections.size();++s){
            const auto& in=model.objects[o].sections[s];
        if(!(in.flags&tkyo::Alloc)||claimed.count({o,s}))continue;
            tkyo::require(hasOthers,"unselected allocated section: "+model.objects[o].path+":"+in.name);
            auto found=names.find(in.name);
            if(found==names.end()){names[in.name]=others.size();others.push_back({});others.back().name=in.name;found=names.find(in.name);}
            add(others[found->second],o,s);
        }
        for(auto& out:others)commit(std::move(out),nullptr);
    }
};
class PlacementVisitor : public Visitor {
    Model& model;
    Evaluator evaluator;
    void place(size_t index){
        auto& out=model.outputs[index];
        selectGroup(model, outputGroup(model, out));
        uint32_t alignment=out.alignment;
        if(out.rule&&out.rule->alignment){const auto a=out.rule->alignment->accept(evaluator);tkyo::require(a>0&&uint64_t(a)<=UINT32_MAX&&tkyo::powerOfTwo(uint32_t(a)),"invalid output alignment");alignment=std::max(alignment,uint32_t(a));}
        uint64_t address;
        const bool fixed=out.rule&&out.rule->address;
        if(fixed){auto qualified=evaluator.evaluate(*out.rule->address);
            tkyo::require(qualified.segment < 0 || qualified.segment == int(model.activeGroup), "placement uses the wrong segment");
            auto value=qualified.number;tkyo::require(value>=0,"negative section address");address=uint64_t(value);tkyo::require(address%alignment==0,"misaligned explicit section address: "+out.name);}
        else {if(!model.cursor)throw Pending("layout cursor unresolved before "+out.name);address=tkyo::align(*model.cursor,alignment);}
        tkyo::require(address<=UINT32_MAX&&uint64_t(out.size)+address<=0x100000000ull,"section exceeds address space: "+out.name);
        if(!out.address||*out.address!=address||out.alignment!=alignment)changed=true;
        out.address=uint32_t(address);out.alignment=alignment;
        if(!fixed)model.cursor=address+out.size;
    }
public:
    bool changed=false;
    PlacementVisitor(Model& m):model(m),evaluator(m){}
    int64_t visit(OutputSection& n) override {auto f=model.ruleOutputs.find(&n);
        if(f!=model.ruleOutputs.end())place(f->second);
        return 0;}
    int64_t visit(Others&) override {for(auto index:model.otherOutputs)place(index);return 0;}
    int64_t visit(Cursor& n) override {
        auto qualified=evaluator.evaluate(*n.expression);
        if(qualified.segment>=0)selectGroup(model,unsigned(qualified.segment));
        auto value=qualified.number;tkyo::require(value>=0&&uint64_t(value)<=0x100000000ull,"layout cursor exceeds address space");model.cursor=uint64_t(value);return 0;
    }
};
class AssertionVisitor : public Visitor {
    Evaluator evaluator;
public:
    explicit AssertionVisitor(Model& model):evaluator(model){}
    int64_t visit(Assertion& a) override {tkyo::require(a.expression->accept(evaluator)!=0,"linker assertion failed: "+a.message);return 0;}
    int64_t visit(SymbolDefinition& a) override {const auto value=a.expression->accept(evaluator);tkyo::require(value>=0&&uint64_t(value)<=UINT32_MAX,"linker symbol exceeds 32 bits: "+a.name);return 0;}
};
void visitNodes(Script& script,Visitor& visitor){
    for(auto& node:script.nodes)try{node->accept(visitor);}catch(const Pending&){throw;}catch(const std::exception& e){throw std::runtime_error(script.path+":"+std::to_string(node->row)+":"+std::to_string(node->column)+": "+e.what());}
}
}
tkyo::Bytes link(const Options& options, std::string* layoutOutput){
    tkyo::require(!options.inputs.empty(),"at least one object file is required");
    std::vector<tkyo::ObjectFile> objects;
    for(const auto& path:options.inputs){
        tkyo::require(!tkyo::sameFile(path,options.output),"input and output files must differ: "+path);
        try{objects.push_back(tkyo::decodeObject(tkyo::readFile(path),path));}
        catch(const std::exception& e){throw std::runtime_error(path+": "+e.what());}
    }
    return linkObjects(std::move(objects), options, layoutOutput);
}
tkyo::Bytes linkObjects(std::vector<tkyo::ObjectFile> objects, const Options& options, std::string* layoutOutput){
    tkyo::require(!objects.empty(),"at least one object file is required");
    Model model; model.objects = std::move(objects); model.segmented = options.segmented;
    size_t entryObject = model.objects.size();
    for (size_t o = 0; o < model.objects.size(); ++o) if (model.objects[o].entrySymbol != tkyo::NoEntrySymbol) {
        if (entryObject != model.objects.size()) throw std::runtime_error("multiple object entry symbols: " +
            model.objects[entryObject].path + " and " + model.objects[o].path);
        entryObject = o;
    }
    Script script;
    if(options.config.empty())script=defaultScript();
    else {tkyo::require(!tkyo::sameFile(options.config,options.output),"config and output files must differ");auto bytes=tkyo::readFile(options.config);script=parseScript(std::string(bytes.begin(),bytes.end()),options.config);}
    auto defaults=defaultScript();
    for(size_t o=0;o<model.objects.size();++o)for(size_t s=0;s<model.objects[o].symbols.size();++s){
        const auto& symbol=model.objects[o].symbols[s];
        if(!(symbol.info&tkyo::Global)||symbol.section==tkyo::Undefined)continue;
        tkyo::require(!layoutSymbol(symbol.name), "layout export symbol is reserved: " + symbol.name);
        tkyo::require(model.globals.emplace(symbol.name,std::make_pair(o,s)).second,"duplicate global definition: "+symbol.name);
    }
    SettingsVisitor settings(model);visitNodes(script,settings);
    Script& layout=script.hasSections?script:defaults;
    SelectionVisitor selection(model,script.path);visitNodes(layout,selection);selection.remaining();
    std::vector<Node*> layoutNodes;
    if(!script.hasSections)for(auto& node:script.nodes)if(dynamic_cast<Cursor*>(node.get()))layoutNodes.push_back(node.get());
    for(auto& node:layout.nodes)layoutNodes.push_back(node.get());
    std::vector<size_t> outputOrder;
    for(auto* node:layoutNodes) {
        if(auto* section=dynamic_cast<OutputSection*>(node)) {
            auto found=model.ruleOutputs.find(section);if(found!=model.ruleOutputs.end())outputOrder.push_back(found->second);
        } else if(dynamic_cast<Others*>(node)) outputOrder.insert(outputOrder.end(),model.otherOutputs.begin(),model.otherOutputs.end());
    }
    Evaluator evaluator(model);
    bool settled=false;
    std::string pending;
    for(unsigned pass=0;pass<64;++pass){
        const uint64_t initial = model.segmented ? 16 : 0x10000;
        model.activeGroup=0; model.cursors={{initial,initial}}; model.cursor=initial; pending.clear();
        try{if(model.base){const auto qualified=evaluator.evaluate(*model.base->expression);tkyo::require(qualified.segment<0,"base must be an integer; use a qualified cursor for one segment");const auto base=qualified.number;tkyo::require(base>=0&&uint64_t(base)<=UINT32_MAX,"base exceeds address space");model.cursor=uint64_t(base);}}
        catch(const Pending& e){pending=e.what();model.cursor.reset();}
        model.cursors={{model.cursor,model.cursor}};
        PlacementVisitor placement(model);
        for(auto* node:layoutNodes)try{node->accept(placement);}catch(const Pending& e){pending=e.what();
            if(dynamic_cast<Cursor*>(node))model.cursor.reset();
            if(auto* section=dynamic_cast<OutputSection*>(node);section&&!section->address)model.cursor.reset();
        }
        if(pending.empty()&&!placement.changed){settled=true;break;}
    }
    tkyo::require(settled,"unresolved or cyclic placement dependency"+(pending.empty()?std::string{}:": "+pending));
    std::vector<size_t> memoryOrder;
    for(size_t i=0;i<model.outputs.size();++i)memoryOrder.push_back(i);
    std::stable_sort(memoryOrder.begin(),memoryOrder.end(),[&](size_t a,size_t b){const auto ga=outputGroup(model,model.outputs[a]), gb=outputGroup(model,model.outputs[b]);
        return ga!=gb ? ga<gb : *model.outputs[a].address<*model.outputs[b].address;});
    std::array<uint64_t,2> previousEnd{{0,0}}, memorySize{{0,0}};
    std::array<uint32_t,2> groupAlignment{{1,1}};
    for(auto i:memoryOrder){const auto& out=model.outputs[i];
        const auto group=outputGroup(model,out); groupAlignment[group]=std::max(groupAlignment[group],out.alignment);
        if(out.size){tkyo::require(*out.address>=previousEnd[group],"overlapping output section: "+out.name);previousEnd[group]=uint64_t(*out.address)+out.size;memorySize[group]=previousEnd[group];model.imageEnd=std::max(model.imageEnd,previousEnd[group]);}}
    const uint64_t dataFileOffset=tkyo::align(memorySize[0],groupAlignment[1]);
    const uint32_t loadAlignment=std::max(groupAlignment[0],groupAlignment[1]);
    if(model.segmented) {
        model.builtins["__data_file_offset"]=int64_t(dataFileOffset);
        model.builtins["__code_memory_size"]=int64_t(memorySize[0]);
        model.builtins["__data_memory_size"]=int64_t(memorySize[1]);
        model.builtins["__load_alignment"]=loadAlignment;
    }
    uint32_t entry=0;
    try{
        if(model.entry){const auto qualified=evaluator.evaluate(*model.entry->expression);
            tkyo::require(qualified.segment!=1,"entry must be CS-relative");const auto value=qualified.number;tkyo::require(value>=0&&uint64_t(value)<=UINT32_MAX,"entry exceeds address space");entry=uint32_t(value);}
        else if(entryObject != model.objects.size()) {
            entry=tkyo::checked(uint64_t(evaluator.objectSymbol(entryObject,model.objects[entryObject].entrySymbol)));
        } else {
            bool found=false;
            for(const auto& out:model.outputs) if((out.flags&tkyo::Exec)&&out.type!=tkyo::Nobits&&out.size) {
                if(!found || *out.address<entry)entry=*out.address;
                found=true;
            }
            tkyo::require(found,"no executable stored bytes for entry point");
        }
    }catch(const Pending& e){throw std::runtime_error(std::string("entry: ")+e.what());}
    bool executable=false;
    for(const auto& out:model.outputs)if((out.flags&tkyo::Exec)&&out.type!=tkyo::Nobits&&entry>=*out.address&&uint64_t(entry)<uint64_t(*out.address)+out.size)executable=true;
    tkyo::require(executable,"entry point is not within executable stored bytes");
    model.builtins["__entry_offset"]=entry;
    AssertionVisitor assertions(model);visitNodes(script,assertions);
    for(auto& out:model.outputs){
        if(out.type==tkyo::Nobits)continue;
        out.bytes.resize(out.size,0);
        for(const auto& input:out.inputs){const auto& bytes=model.objects[input.object].sections[input.section].bytes;std::copy(bytes.begin(),bytes.end(),out.bytes.begin()+input.offset);}
    }
    for(size_t o=0;o<model.objects.size();++o)for(const auto& r:model.objects[o].relocations){
        auto target=model.contributions.at({o,r.section});auto& out=model.outputs[target.first];
        int64_t value;
        try{const auto symbol=evaluator.objectAddress(o,r.symbol);
            tkyo::require(!model.segmented || r.type!=tkyo::Abs32 || symbol.segment<0, "ABS32 cannot reference a movable segment symbol; reassemble without --absolute");
            value=symbol.number+r.addend;}
        catch(const Pending& e){throw std::runtime_error(model.objects[o].path+": "+e.what());}
        tkyo::require(value>=0&&uint64_t(value)<=UINT32_MAX,"32-bit relocation overflow in "+model.objects[o].path);
        tkyo::patch(out.bytes,uint64_t(target.second)+r.offset,uint32_t(value));
    }
    if(options.map){
        auto& mapOut=options.listLayout?std::cerr:std::cout;
        for(auto i:memoryOrder){const auto& out=model.outputs[i];mapOut<<out.name<<" => "<<(model.segmented?(outputGroup(model,out)?"DS:":"CS:"):"")<<"0x"<<std::hex<<*out.address<<" size=0x"<<out.size<<std::dec<<'\n';}
        for(const auto& global:model.globals) {
            const auto value=evaluator.objectAddress(global.second.first,global.second.second);
            mapOut<<global.first<<" => "<<(value.segment==0?"CS:":value.segment==1?"DS:":"")
                  <<"0x"<<std::hex<<value.number<<std::dec<<'\n';
        }
        for(const auto& constant:model.constants) {
            const auto value=evaluator.evaluate(*constant.second->expression);
            mapOut<<constant.first<<" => "<<(value.segment==0?"CS:":value.segment==1?"DS:":"")
                  <<"0x"<<std::hex<<value.number<<std::dec<<'\n';
        }
        mapOut<<"entry => 0x"<<std::hex<<entry<<std::dec<<'\n';
    }
    tkyo::Bytes result;
    if(options.flatten && model.segmented) {
        const uint64_t size=dataFileOffset+memorySize[1];
        tkyo::require(size<=options.maximumSize && size<=UINT32_MAX,"flat output exceeds size limit");
        result.resize(size_t(size),0);
        for(const auto& out:model.outputs) if(!out.bytes.empty()) {
            const uint64_t start=(outputGroup(model,out)?dataFileOffset:0)+*out.address;
            std::copy(out.bytes.begin(),out.bytes.end(),result.begin()+size_t(start));
        }
    }else if(options.flatten){
        auto first=std::find_if(memoryOrder.begin(),memoryOrder.end(),[&](size_t i){return model.outputs[i].size!=0;});
        tkyo::require(first!=memoryOrder.end(),"no allocated sections");const uint32_t base=*model.outputs[*first].address;
        const auto size=model.imageEnd-base;tkyo::require(size<=options.maximumSize&&size<=UINT32_MAX,"flat output exceeds size limit");result.resize(size_t(size),0);
        for(auto i:memoryOrder){const auto& out=model.outputs[i];
        if(!out.bytes.empty())std::copy(out.bytes.begin(),out.bytes.end(),result.begin()+(*out.address-base));}
    }else{
        std::vector<uint32_t> offsets(model.outputs.size(),0);uint64_t end=tkyo::ExecutableHeaderSize+uint64_t(outputOrder.size())*tkyo::LoadSize;
        for(auto i:outputOrder){const auto& out=model.outputs[i];if(!out.bytes.empty()){end=tkyo::align(end,out.alignment);offsets[i]=tkyo::checked(end);end+=out.bytes.size();}}
        tkyo::require(end<=options.maximumSize,"executable exceeds size limit");
        result={'T','K','Y',0};tkyo::put(result,tkyo::ExecutableVersion,2);tkyo::put(result,tkyo::ExecutableHeaderSize,2);tkyo::put(result,tkyo::checked(end));tkyo::put(result,options.segmented?tkyo::ExecutableSegmented:0);tkyo::put(result,entry);
        tkyo::put(result,tkyo::ExecutableHeaderSize);tkyo::put(result,tkyo::checked(outputOrder.size()));tkyo::put(result,0);tkyo::put(result,0);
        for(auto i:outputOrder){const auto& out=model.outputs[i];tkyo::put(result,offsets[i]);tkyo::put(result,tkyo::checked(out.bytes.size()));tkyo::put(result,*out.address);tkyo::put(result,out.size);tkyo::put(result,out.alignment);
            tkyo::put(result,1|(out.flags&6),1);tkyo::put(result,0,3);}
        for(auto i:outputOrder)if(!model.outputs[i].bytes.empty()){result.resize(offsets[i],0);result.insert(result.end(),model.outputs[i].bytes.begin(),model.outputs[i].bytes.end());}
    }
    if(layoutOutput) {
        LayoutMetadata layout;
        layout.segmented = model.segmented; layout.flat = options.flatten;
        layout.fileSize = tkyo::checked(result.size());
        layout.loadAlignment = loadAlignment; layout.entry = entry;
        if(model.segmented) {
            if(options.flatten) layout.dataFileOffset = tkyo::checked(dataFileOffset);
            layout.codeMemorySize = memorySize[0]; layout.dataMemorySize = memorySize[1];
        } else {
            for(auto i:memoryOrder) if(model.outputs[i].size) { layout.loadAddress = *model.outputs[i].address; break; }
            layout.absoluteMemorySize = model.imageEnd - layout.loadAddress;
        }
        *layoutOutput = encodeLayout(layout, options.layoutFormat);
    }
    return result;
}
}
