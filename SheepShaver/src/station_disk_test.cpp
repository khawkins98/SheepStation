#include "station_disk.h"
#include <cassert>
#include <cstdlib>
#include <fstream>
#include <iostream>

int main() {
    using namespace station_disk;
    char root[]="/tmp/station-disk.XXXXXX";
    assert(mkdtemp(root));
    const std::string dir(root), grant=dir+"/allow", file=dir+"/SheepDisk.txt";
    std::string saved;
    int attempts=0;
    assert(writeAll("abc",[&](const char *p,size_t)->ssize_t {
        if(++attempts==2){errno=EINTR;return -1;}
        saved+=*p;return 1;
    }) && saved=="abc");
    assert(!writeAll("x",[](const char *,size_t){return 0;}));
    assert(!writeAll("x",[](const char *,size_t){errno=ENOSPC;return -1;}));
    Service service;
    Device disk{UINT64_C(0x100000200),false};
    int64_t now=0;
    uint32_t reply[4];
    auto send=[&](const std::string &msg) {
        service.dispatch(root,disk,now,reinterpret_cast<const unsigned char *>(msg.data()),msg.size(),reply);
        assert(reply[0]==magic);
        return reply[1];
    };
    auto allow=[&](const char *s){std::ofstream(grant)<<s;};
    assert(!send("I") && !reply[2] && !reply[3]);
    allow("info\n");
    assert(send("I")==Info && reply[2]==1 && reply[3]==512);
    disk.writable=true;
    std::string begin(19,0);
    begin[0]='B';begin[2]=1;begin[10]=6;begin[18]=7;
    assert(!send(begin));
    allow("info+export\n");
    assert(send("I")== (Info|Export|Writable));
    std::string row(24,0),end(5,0);
    row[0]='R';row[15]=6;row[23]=7;row+="a\nb";
    end[0]='E';
    auto start=[&](){
        assert(send(begin)==Accepted);
        for(unsigned i=0;i<4;i++)row[4-i]=end[4-i]=char(reply[2]>>(8*i));
    };
    start();assert(send(row)==Accepted);
    const auto old=end;
    service.reset();
    assert(send(old)==Failed && access(file.c_str(),F_OK)!=0);
    start();assert(end!=old && send(end)==Failed);
    start();assert(send(row)==Accepted);
    allow("info\n");assert(!send(end));
    allow("info+export\n");assert(send(end)==Failed);
    start();now+=10001;assert(send(row)==Failed);
    start();row[6]=1;assert(send(row)==Failed);row[6]=0;
    start();row[15]=5;assert(send(row)==Accepted && send(end)==Failed);row[15]=6;
    start();assert(send(row)==Accepted && send(row)==Failed);
    start();assert(send(row+std::string(64,'x'))==Failed);
    start();assert(send(row.substr(0,24))==Failed);
    start();disk.bytes++;assert(send(row)==Failed);
    begin[1]=1;assert(send(begin)==Failed);begin[1]=0;
    assert(access(file.c_str(),F_OK)!=0);
    start();assert(send(row)==Accepted && send(end)==Accepted);
    std::ifstream in(file);
    std::string text((std::istreambuf_iterator<char>(in)),{});
    assert(text.find("a\\x0Ab\n")!=std::string::npos);
    start();assert(send(row)==Accepted && send(end)==Failed);
    assert(unlink(file.c_str())==0 && symlink(grant.c_str(),file.c_str())==0);
    start();assert(send(row)==Accepted && send(end)==Failed);
    assert(send("I")== (Info|Export|Writable));
    assert(chmod(root,0755)==0 && !send("I"));
    assert(chmod(root,0700)==0 && unlink(grant.c_str())==0);
    assert(symlink(file.c_str(),grant.c_str())==0 && !send("I"));
    for(int i=0;i<512;i++)send("I");
    assert(send("I")==Busy);
    now+=1000;assert(!send("I"));
    assert(!unlink(file.c_str()) && !unlink(grant.c_str()) && !rmdir(root));
    std::cout<<"Native disk permissions, framing, totals, expiry and no-clobber passed\n";
}
