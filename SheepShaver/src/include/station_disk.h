#pragma once
// Guest input is a bounded row protocol, never a pathname or host command.
// The emulator thread owns the transaction. Only the final operation writes.
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

namespace station_disk {
constexpr uint32_t magic = 0x53440101;
constexpr char prefix[] = "[SHEEPSTATION-SETTINGS]disk1:";
enum { Info=1, Export=2, Writable=4, Busy=8, Accepted=16, Failed=32 };
struct Device {
    uint64_t bytes;
    bool writable;
};
inline uint64_t number(const unsigned char *p, unsigned n) {
    uint64_t value=0;
    while(n--) value=(value<<8)|*p++;
    return value;
}
template<class Writer>
bool writeAll(const std::string &text, Writer send) {
    size_t offset=0;
    while(offset<text.size()){
        ssize_t n=send(text.data()+offset,text.size()-offset);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) return false;
        offset+=size_t(n);
    }
    return true;
}
struct Directory {
    int fd;
    struct stat identity{};
    unsigned grants=0;
    explicit Directory(const char *root):fd(-1) {
        if (!root || *root!='/') return;
        fd=open(root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(fd<0 || fstat(fd,&identity) || identity.st_uid!=geteuid() ||
           (identity.st_mode&077)) return;
        int grant=openat(fd,"allow",O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
        if(grant<0) return;
        struct stat st;
        char buf[32];
        if(!fstat(grant,&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() &&
           !(st.st_mode&022) && st.st_nlink==1) {
            ssize_t n=read(grant,buf,sizeof buf);
            if(n==5 && !memcmp(buf,"info\n",5)) grants=Info;
            if(n==12 && !memcmp(buf,"info+export\n",12)) grants=Info|Export;
        }
        close(grant);
    }
    ~Directory(){ if(fd>=0) close(fd); }
    bool save(const std::string &text) const {
        // Exclusive staging and linkat give no-clobber publication even if
        // another guest wins the race. Never open an old report for writing.
        const char *stage=".SheepDisk.partial";
        int f=openat(fd,stage,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
        if(f<0) return false;
        bool ok=writeAll(text,[f](const char *p,size_t n){return write(f,p,n);});
        if(close(f)) ok=false;
        if(ok) ok=linkat(fd,stage,fd,"SheepDisk.txt",0)==0;
        unlinkat(fd,stage,0);
        return ok;
    }
};

class Service {
    int64_t window=-1, deadline=0;
    unsigned calls=0, expected=0, rows=0;
    uint64_t data=0, resource=0, capacity=0;
    uint32_t serial=0, token=0;
    dev_t dev=0;
    ino_t ino=0;
    std::string report;
    bool row(const unsigned char *p,size_t n) {
        // opcode, transaction, ordinal, kind, data, resource, MacRoman name
        if(n<25 || n>87 || rows>=expected || number(p+5,2)!=rows || p[7]>1) return false;
        uint64_t d=number(p+8,8), r=number(p+16,8);
        if(d>data || r>resource) return false;
        data-=d; resource-=r; rows++;
        report+=p[7]?"Folder  ":"File    ";
        report+=std::to_string(d)+"  "+std::to_string(r)+"  ";
        for(size_t i=24;i<n;i++) {
            unsigned char c=p[i];
            if(c>=32 && c<127 && c!='\\') report+=char(c);
            else {
                char hex[5];
                snprintf(hex,sizeof hex,"\\x%02X",unsigned(c));
                report+=hex;
            }
        }
        report+='\n';
        return true;
    }
public:
    // Preserve the serial and rate limit so an old token cannot be reused.
    void reset(){token=expected=rows=0; data=resource=capacity=0; report.clear();}
    void dispatch(const char *root, Device disk, int64_t now,
                  const unsigned char *p,size_t n,uint32_t out[4]) {
        out[0]=magic; out[1]=out[2]=out[3]=0;
        // Bound filesystem work from a looping guest, including denied probes.
        if(window<0 || now-window>=1000){window=now;calls=0;}
        if(calls>=512){reset();out[1]=Busy;return;}
        calls++;
        Directory dir(root);
        if(!disk.bytes || !dir.grants){reset();return;}
        if(!(dir.grants&Export)) reset();
        if(n==1 && *p=='I') {
            out[1]=dir.grants|(disk.writable?Writable:0);
            out[2]=uint32_t(disk.bytes>>32); out[3]=uint32_t(disk.bytes);
            return;
        }
        if(!(dir.grants&Export)) return;
        out[1]=Failed;
        if(n==19 && *p=='B') {
            reset();
            expected=unsigned(number(p+1,2));
            if(expected>256) return;
            data=number(p+3,8); resource=number(p+11,8);
            rows=0; capacity=disk.bytes; deadline=now+10000;
            dev=dir.identity.st_dev; ino=dir.identity.st_ino;
            report="SheepDisk / guest-reported logical bytes\nRows: "+std::to_string(expected)+
                "\nData: "+std::to_string(data)+"\nResource: "+std::to_string(resource)+
                "\n\nKind    Data  Resource  Name (escaped MacRoman)\n";
            if(++serial==0) ++serial;
            token=serial;
            out[1]=Accepted; out[2]=token;
            return;
        }
        if(!token || n<5 || number(p+1,4)!=token || now>deadline ||
           disk.bytes!=capacity || dir.identity.st_dev!=dev || dir.identity.st_ino!=ino) {
            reset();return;
        }
        if(*p=='R' && row(p,n)){out[1]=Accepted;return;}
        if(*p=='E' && n==5 && rows==expected && !data && !resource && dir.save(report))
            out[1]=Accepted;
        reset();
    }
};
}
