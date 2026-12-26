// Model a Windows PCH that has already loaded standard headers and min/max macros.
#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#include <utility>
#include <iostream>
#define min(a,b) (((a)<(b))?(a):(b))
#define max(a,b) (((a)>(b))?(a):(b))
#include "ai_shelf/session.hpp"
#include "ai_shelf/budget.hpp"
#include "ai_shelf_ui/ai_shelf_layout.hpp"
#undef min
#undef max
#define CHECK(x) do { if (!(x)) { std::cerr << "failure line " << __LINE__ << ": " << #x << "\n"; return 1; }} while(0)
int main() {
    using namespace hagemi::shelf;
    Gate allow{{false,false,false,true},true,false,true};
    Gate unknown{}, password = allow, secure = allow;
    password.privacy.is_password_field = true; secure.secure_or_remote = true;
    Session s(13);
    CHECK(!s.begin(1,unknown,"ni",0));
    CHECK(!s.begin(1,password,"ni",0));
    CHECK(!s.begin(1,secure,"ni",0));
    CHECK(!s.begin(1,allow,"ni\n",0));
    CHECK(!s.begin(1,allow,std::string(65,'a'),0));
    CHECK(s.begin(1,allow,"ni",0));
    CHECK(!s.due(1,allow,149));
    auto a=s.due(1,allow,150); CHECK(a && a->preedit=="ni");
    CHECK(s.revise(1,allow,"nihao",160));
    CHECK(!s.accept(a->key,{{"你好"}},1,allow,170));
    auto b=s.due(1,allow,310); CHECK(b && b->key.revision!=a->key.revision);
    Session other(14); CHECK(other.begin(1,allow,"nihao",160));
    auto c=other.due(1,allow,310); CHECK(c);
    CHECK(!s.accept(c->key,{{"你好"}},1,allow,311));
    CHECK(s.accept(b->key,{{"你好"},{"你好呀"}},1,allow,312));
    CHECK(s.visible(1,allow,312).size()==2);
    CHECK(!s.select(0,false,1,allow,313)); // native keys never consume shelf
    auto t=s.select(0,true,1,allow,314); CHECK(t);
    CHECK(!s.select(1,true,1,allow,315));
    auto bad=*t; bad.slot=1; CHECK(!s.consume(bad,1,allow,316));
    auto text=s.consume(*t,1,allow,317); CHECK(text && *text=="你好");
    CHECK(!s.consume(*t,1,allow,318));
    CHECK(s.visible(1,allow,318).empty());
    // Focus, changed revision, policy loss, and deadline invalidate even selected intents.
    CHECK(s.begin(2,allow,"ai",320)); auto d=s.due(2,allow,470); CHECK(d);
    CHECK(s.accept(d->key,{{"爱"}},2,allow,471));
    auto p=s.select(0,true,2,allow,472); CHECK(p);
    CHECK(!s.consume(*p,2,password,473));
    CHECK(s.visible(2,password,473).empty());
    CHECK(s.begin(2,allow,"ai",474)); auto e=s.due(2,allow,624); CHECK(e);
    CHECK(!s.accept(e->key,{{"爱"}},3,allow,625));
    CHECK(s.begin(2,allow,"ai",626)); auto f=s.due(2,allow,776); CHECK(f);
    CHECK(!s.accept(f->key,{{"爱"}},2,allow,1276)); CHECK(s.state()==State::Degraded);
    CHECK(s.revise(2,allow,"ai",1277)); auto g=s.due(2,allow,1427); CHECK(g);
    CHECK(!s.accept(g->key,{{"x\n"}},2,allow,1428));
    CHECK(!safe_candidate("\xc0\xaf"));
    CHECK(!safe_candidate("\xed\xa0\x80"));
    CHECK(!safe_candidate("\xe2\x80\xae"));
    CHECK(safe_candidate("哈gemi"));
    CHECK(s.begin(2,allow,"ai",1430)); auto h=s.due(2,allow,1580); CHECK(h);
    CHECK(!s.accept(h->key,{{"x"},{"x"}},2,allow,1581)); CHECK(s.visible(2,allow,1581).empty());
    CHECK(s.begin(2,allow,"ai",1582)); auto i=s.due(2,allow,1732); CHECK(i);
    CHECK(!s.accept(i->key,{{"1"},{"2"},{"3"},{"4"}},2,allow,1733));
    CHECK(s.begin(2,allow,"ai",1734)); auto j=s.due(2,allow,1884); CHECK(j);
    CHECK(s.accept(j->key,{{"爱"}},2,allow,1885)); auto k=s.select(0,true,2,allow,1886); CHECK(k);
    CHECK(s.revise(2,allow,"ai",1887)); CHECK(!s.consume(*k,2,allow,1888));
    Session exhausted(0); CHECK(!exhausted.begin(2,allow,"ai",1));
    Budget denied({0,0,100}); CHECK(!denied.reserve(1,0,1));
    Budget budget({5,30,100});
    for (uint64_t n=0;n<3;++n) {
        auto x=budget.reserve(1,n*100,5); CHECK(x);
        CHECK(!budget.reserve(1,n*100,1));
        CHECK(!budget.finish(*x+1,n*100,Budget::Outcome::Success));
        CHECK(budget.finish(*x,n*100,Budget::Outcome::Failure));
        CHECK(!budget.finish(*x,n*100,Budget::Outcome::Failure));
    }
    CHECK(!budget.reserve(1,60199,1));
    auto b1=budget.reserve(1,60200,15); CHECK(b1);
    CHECK(budget.finish(*b1,60200,Budget::Outcome::Cancelled));
    CHECK(!budget.reserve(1,60300,1)); // estimated tokens exhausted
    auto b2=budget.reserve(2,60300,1); CHECK(b2);
    CHECK(budget.finish(*b2,60300,Budget::Outcome::Success));
    CHECK(!budget.reserve(1,60400,1)); // cannot go back a day
    CHECK(!budget.reserve(2,60299,1)); // cannot go back in time
    std::cout<<"ai_shelf: offline state, scope, stale, one-shot and budget checks passed\n";
    return 0;
}
