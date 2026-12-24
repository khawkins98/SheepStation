// Private component guard only: include the real implementation once, without
// linking its object again. Public evaluate_span cannot exhaust 64 reads today.
#include "namespace_admission.cpp"
#include <cstdio>
#include <cstdlib>
using namespace newsheep::admission;
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr,"FAILED budget:%d %s\n",__LINE__,#x); std::abort(); } } while (0)
struct Calls { unsigned count; bool succeeds; };
static bool underlying(void *p,uint32_t pa,uint32_t *out)
{
    Calls &c=*static_cast<Calls*>(p); ++c.count;
    if(c.succeeds) *out=pa^0x12345678u;
    return c.succeeds;
}
int main()
{
    for(unsigned mode=0;mode<3;++mode) {
        Calls calls={0,false}; BudgetReader b={underlying,&calls,0,false};
        for(unsigned i=0;i<64;++i) {
            calls.succeeds=mode==0 || (mode==2 && (i&1));
            uint32_t value=0xabcdef01u;
            CHECK(budget_read_be32(&b,i*4,&value)==calls.succeeds);
            CHECK(value==(calls.succeeds?((i*4)^0x12345678u):0xabcdef01u));
            CHECK(b.attempted_reads==i+1 && calls.count==i+1 && !b.exhausted);
        }
        calls.succeeds=true; uint32_t value=0xabcdef01u;
        CHECK(!budget_read_be32(&b,256,&value));
        CHECK(value==0xabcdef01u && b.exhausted && b.attempted_reads==64 && calls.count==64);
        CHECK(!budget_read_be32(&b,260,&value)); CHECK(calls.count==64);
    }
    BudgetReader absent={nullptr,nullptr,0,false}; uint32_t value=0xabcdef01u;
    CHECK(!budget_read_be32(&absent,0,&value));
    CHECK(absent.attempted_reads==0 && !absent.exhausted && value==0xabcdef01u);
    std::printf("test_namespace_admission_budget: PASS private-component checks=%u; public exhaustion UNEXERCISED\n",checks);
}
