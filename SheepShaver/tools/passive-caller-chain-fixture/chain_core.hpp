// Isolated HOST ONLY prototype. No runtime caller or code-backing authority.
#ifndef NS_HOST_CHAIN_CORE_HPP
#define NS_HOST_CHAIN_CORE_HPP
#include <cstddef>
#include <cstdint>
namespace ns_chain {
constexpr std::size_t MAX_EVENTS=64, MAX_CODES=8;
constexpr uint32_t OUTER=0x00f10000, INTERNAL=0x00f104a8, WRITER=0x00f10604;
struct Identity { uint64_t cpu,thread,scope; uint32_t depth; };
struct Code { uint64_t instance,decode; uint32_t begin,end; };
enum class Kind { EDGE,ARRIVAL,CONTINUE,PRE,POST_ASSIGN,POST_NOTIFY,GAP,LOSS };
struct Event {
    Kind kind; Identity owner;
    uint64_t invocation,instance,decode,epoch;
    uint32_t pc,opcode,target; bool taken;
};
inline bool same(Identity a,Identity b) {
    return a.cpu==b.cpu&&a.thread==b.thread&&a.scope==b.scope&&a.depth==b.depth;
}
inline bool valid(Identity a) { return a.cpu&&a.thread&&a.scope&&a.depth&&a.depth<=64; }
// This checks compiled selected semantics only. XL register targets and branch
// conditions still need the fixture's independent execution oracle; these fields
// cannot establish current guest fetch/backing identity or runtime seam coverage.
inline bool selected(const Event &e) {
    if(!e.taken||(e.pc&3)||(e.target&3))return false;
    const uint32_t primary=e.opcode>>26;
    if(primary==18||primary==16) {
        const uint32_t mask=primary==18?0x03fffffc:0x0000fffc;
        const uint32_t sign=primary==18?0x02000000:0x00008000;
        uint32_t disp=e.opcode&mask;
        if(disp&sign)disp|=~(mask|3u);
        return e.target==((e.opcode&2)?disp:e.pc+disp);
    }
    const uint32_t xo=(e.opcode>>1)&1023;
    // BCCTR cannot decrement CTR: CTR is also its destination register.
    // Reject that reserved BO form rather than accepting a numeric target.
    return primary==19&&(xo==16||xo==528)&&!(e.opcode&0xe000)&&
        (xo!=528||((e.opcode>>21)&4));
}
class Core {
    Code codes_[MAX_CODES]{}; Event events_[MAX_EVENTS]{};
    std::size_t nc_=0,n_=0; Identity owner_{};
    uint64_t invocation_=0; bool begun_=false,pending_=false;
    uint32_t target_=0,current_pc_=0; uint64_t current_=0;
    unsigned edges_=0,phase_=0; uint32_t writer_op_=0;
    const char *failure_=nullptr;
    bool refuse(const char *why) { if(!failure_)failure_=why;return false; }
    const Code *code(uint64_t instance,uint64_t decode,uint32_t pc) const {
        for(std::size_t i=0;i<nc_;++i)
            if(codes_[i].instance==instance&&codes_[i].decode==decode&&pc>=codes_[i].begin&&pc<codes_[i].end)return &codes_[i];
        return nullptr;
    }
public:
    bool begin(Identity owner,uint64_t invocation,const Code *codes,std::size_t count) {
        if(begun_)return refuse("REFUSED_IDENTITY");
        begun_=true;
        if(!valid(owner)||!invocation)return refuse("REFUSED_IDENTITY");
        if(!codes||!count||count>MAX_CODES)return refuse("REFUSED_CODE_INSTANCE");
        for(std::size_t i=0;i<count;++i) {
            const auto &c=codes[i];
            if(!c.instance||!c.decode||c.begin>=c.end||(c.begin&3)||(c.end&3))return refuse("REFUSED_CODE_INSTANCE");
            for(std::size_t j=0;j<i;++j)
                if(c.instance==codes[j].instance||c.decode==codes[j].decode||
                   (c.begin<codes[j].end&&codes[j].begin<c.end))return refuse("REFUSED_CODE_INSTANCE");
            codes_[i]=c;
        }
        nc_=count;owner_=owner;invocation_=invocation;return true;
    }
    bool observe(const Event &e) {
        if(failure_)return false;
        if(!begun_||!same(e.owner,owner_)||e.invocation!=invocation_)return refuse("REFUSED_IDENTITY");
        // A gap is a poison boundary, not an ancestry reconstruction opportunity.
        // Numeric register restoration cannot clear it, even in the same scope.
        if(e.kind==Kind::LOSS||n_==MAX_EVENTS)return refuse("REFUSED_LOSS");
        events_[n_++]=e;
        if(e.kind==Kind::GAP||e.epoch)return refuse("REFUSED_TRANSFER_GAP");
        if(phase_==3)return refuse("REFUSED_ARRIVAL");
        const Code *c=code(e.instance,e.decode,e.pc);
        if(!c)return refuse("REFUSED_CODE_INSTANCE");
        if(e.kind==Kind::ARRIVAL) {
            if(!pending_||e.pc!=target_||e.pc!=c->begin)return refuse("REFUSED_ARRIVAL");
            pending_=false;current_=c->instance;current_pc_=e.pc;return true;
        }
        if(pending_)return refuse("REFUSED_ARRIVAL");
        if(current_&&(current_!=c->instance||e.pc<current_pc_))return refuse("REFUSED_CODE_INSTANCE");
        if(e.kind==Kind::EDGE) {
            const uint32_t targets[]={OUTER,INTERNAL,WRITER};
            const uint32_t sources[]={0x00f0ff00,0x00f10018,INTERNAL};
            if(phase_||edges_>=3||e.target!=targets[edges_]||e.pc!=sources[edges_]||!selected(e))return refuse("REFUSED_EDGE");
            pending_=true;target_=e.target;++edges_;return true;
        }
        if(e.kind==Kind::CONTINUE) {
            // Only a registered adjacent straight-line block crossing is modeled.
            // It cannot create a selector entry or replace a selected branch.
            if(!current_||phase_||e.pc!=c->end-4||e.target!=c->end||
               e.target==OUTER||e.target==INTERNAL||e.target==WRITER)return refuse("REFUSED_ARRIVAL");
            bool adjacent=false;
            for(std::size_t i=0;i<nc_;++i)if(codes_[i].begin==e.target)adjacent=true;
            if(!adjacent)return refuse("REFUSED_CODE_INSTANCE");
            pending_=true;target_=e.target;return true;
        }
        if(edges_!=3||!current_||e.pc!=WRITER)return refuse("REFUSED_ARRIVAL");
        const Kind phases[]={Kind::PRE,Kind::POST_ASSIGN,Kind::POST_NOTIFY};
        if(e.kind!=phases[phase_])return refuse("REFUSED_ARRIVAL");
        if(!phase_) {
            // This single synthetic helper opcode is the only qualified writer.
            // A generic fallback or an address match cannot mint writer coverage.
            if(e.opcode!=0x7d9903a6)return refuse("REFUSED_COVERAGE");
            writer_op_=e.opcode;
        }
        else if(e.opcode!=writer_op_)return refuse("REFUSED_CODE_INSTANCE");
        ++phase_;return true;
    }
    const char *verdict() const {
        return failure_?failure_:(phase_==3&&!pending_?"HOST_CHAIN_ONLY":"REFUSED_COVERAGE");
    }
    std::size_t size() const {return n_;}
    // Bounded index access; out-of-range returns inert zero storage, not memory.
    const Event &event(std::size_t i) const {static const Event empty{};return i<n_?events_[i]:empty;}
};
} // namespace ns_chain
#endif
