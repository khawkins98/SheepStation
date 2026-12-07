// Actual launch-owner producer for private Rust/C++ boundary controls. This
// executable is never linked into the product and accepts no payload/hash data.
#include "nvram_launch_owner.h"
#include "../Unix/nvram_archive_producer_lock.hpp"
#include <sys/wait.h>
#include <type_traits>
#include "nvram_recovery_owner.h"
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <sys/file.h>
#include <unistd.h>
using namespace ns_nvram;
int main(int argc,char **argv) {
    if(argc!=3) return 2;
    std::string bundle=argv[1],mode=argv[2],directory=bundle+"/nvram-state";
    if(mode=="archive-lock-copy-control") {
        using full_state_detail::ArchiveProducerLock;
        static_assert(!std::is_copy_constructible<ArchiveProducerLock>::value,"local custody must not copy");
        int directory_fd=open(bundle.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(directory_fd<0)return 20;
        ArchiveProducerLock guard(directory_fd);
        if(guard.release()!=Error::conflict||guard.acquire()!=Error::ok)return 21;
        int contender=openat(directory_fd,".archive.lock",O_RDWR|O_NOFOLLOW|O_CLOEXEC);
        if(contender<0||flock(contender,LOCK_EX|LOCK_NB)!=-1||errno!=EWOULDBLOCK)return 22;
        pid_t child=fork();if(child<0)return 23;
        if(!child) {
            // Actual production release and destructor, with no allocator or
            // harness work in this raw child. Both must preserve parent custody.
            if(guard.release()!=Error::conflict)_exit(24);
            guard.~ArchiveProducerLock();
            _exit(0);
        }
        int status;if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status)!=0)return 25;
        if(flock(contender,LOCK_EX|LOCK_NB)!=-1||errno!=EWOULDBLOCK)return 26;
        if(guard.release()!=Error::ok||guard.release()!=Error::conflict)return 27;
        if(flock(contender,LOCK_EX|LOCK_NB))return 28;
        close(contender);close(directory_fd);
        std::cout<<"ARCHIVE-GUARD-COPY: live-owner=busy child-release=conflict child-destructor=parent-still-busy parent-release=acquired"<<std::endl;
        return 0;
    }
    if(mode!="seed" && mode!="hold-after-store-close" && mode!="advance" && mode!="inspect" && mode!="admit" && mode!="keep-current") return 2;
    int lease=open((bundle+"/.storage.lock").c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC);
    if(lease<0 || flock(lease,LOCK_EX|LOCK_NB)) return 3;
    std::ifstream input(directory+"/creation.intent.v1",std::ios::binary);
    Bytes raw(std::istreambuf_iterator<char>(input),{});CreationIntent intent;
    if(decode_creation_intent(raw,intent)!=Error::ok) return 4;
    if(mode=="inspect"||mode=="keep-current") {
        ColdRecoveryOwner recovery;std::shared_ptr<const RecoveryInspection> view;
        if(recovery.open(bundle,fcntl(lease,F_DUPFD_CLOEXEC,64))!=Error::ok||recovery.inspect(view)!=Error::ok||!view||
           !view->current.decoded||!view->current.banks_checked||view->current.codec_error!=Error::ok)return 8;
        if(mode=="keep-current") {Bytes plan;if(recovery.prepare_keep_current(plan)!=Error::ok)return 9;}
        recovery.close();close(lease);return 0;
    }
    LaunchOptions options;options.directory=directory;options.id=intent.id;
    options.context_sha256=intent.context_sha256;
    if(mode=="seed") options.create_transaction=intent.transaction;
    options.transition_fd=fcntl(lease,F_DUPFD_CLOEXEC,64);
    LaunchOwner owner;
    if(owner.open(options)!=Error::ok) return 5;
    if(mode=="advance") {
        auto flash=owner.borrow();DurableFlash::FirmwareTicket ticket;
        Bytes logical;if(flash->firmware_snapshot(logical)!=Error::ok||logical.size()<=100)return 6;
        if(flash->prepare_firmware_write(100,Bytes{uint8_t(logical[100]^1)},ticket)!=Error::ok || !ticket)return 6;
        auto receipt=flash->persist_firmware(ticket);
        if(receipt.error()!=Error::ok || flash->finish_firmware(receipt)!=Error::ok || flash->acknowledge_firmware(ticket,true)!=Error::ok)return 7;
    }
    owner.close();
    if(mode=="hold-after-store-close") {
        // The original OFD remains locked while the real native Store is closed.
        // A new owner must still refuse throughout the media-fence window.
        std::cout<<"store-closed-lease-held"<<std::endl;
        std::string release;std::getline(std::cin,release);
    }
    close(lease);return 0;
}
