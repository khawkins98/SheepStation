// Synthetic test fixture only: production codecs versus the independent reader.
// No filesystem owner, creation journal, engine publication or guest runs here.
#include "nvram_store.h"
#include "nvram_firmware_format.h"
#include "nvram_firmware_transaction.h"
#include <fstream>
#include <iostream>
#include <iterator>
#include <cstring>
int main(int argc, char **argv) {
    using namespace ns_nvram;
    const std::string id="0123456789abcdef0123456789abcdef";
    if(argc == 1) {
        Bytes banks;
        using namespace ns_nvram_firmware;
        if(format_new_device(CreationContext::new_device,newsheep_format_v1,
                             Bytes(image_bytes,255),banks)!=FormatResult::ok)return 2;
        // Synthetic replacement of the free partition, like the independent
        // firmware transaction fixture. This is NOT guest/factory evidence.
        Bytes apl(0x13d0,0);apl[0]=0xa0;apl[2]=1;apl[3]=0x3d;
        std::memcpy(apl.data()+4,"APL,MacOS75",12);
        unsigned sum=0;
        for(unsigned i=0;i<16;++i)if(i!=1){sum+=apl[i];sum=(sum&255)+(sum>>8);}
        apl[1]=uint8_t(sum);
        const Bytes azul{0x99,0x99,0xcc,0xcc,0xff,0xff};
        std::copy(azul.begin(),azul.end(),apl.begin()+16+0x82);
        bool first=true;
        for(const Bytes &patch: {apl,Bytes{0xcc,0xcc,0xff,0xff,0x66,0x66}}) {
            ns_nvram_firmware_txn::Candidate next;
            if(ns_nvram_firmware_txn::build(banks,first?0xc30:0xc40+0x82,patch,next)!=
               ns_nvram_firmware_txn::Result::ok)return 3;
            banks=next.banks;
            first=false;
        }
        const std::string context="6b50f4c4631bf4394a8c120c27dc65fb290f6ccb1d46fc7dc721973dbed10571";
        Bytes payload(context.begin(),context.end());
        payload.insert(payload.end(),banks.begin(),banks.end());
        Bytes wire;
        if(encode_for_layout(Snapshot{id,9,payload},Layout::core99_parameter_banks,wire)!=Error::ok)return 4;
        std::cout.write(reinterpret_cast<const char*>(wire.data()),wire.size());
        return 0;
    }
    if(argc!=2)return 5;
    std::ifstream input(argv[1],std::ios::binary);
    Bytes wire(std::istreambuf_iterator<char>(input),{});
    Snapshot decoded;
    Error codec=decode_for_layout(wire,id,Layout::core99_parameter_banks,decoded);
    if(codec!=Error::ok) {std::cout<<"codec "<<unsigned(codec)<<"\n";return 0;}
    Bytes banks(decoded.payload.begin()+64,decoded.payload.end());
    ns_nvram_firmware_txn::Selection selection;
    auto selected=ns_nvram_firmware_txn::select(banks,selection);
    if(selected!=ns_nvram_firmware_txn::Result::ok)std::cout<<"banks invalid\n";
    else std::cout<<"selected "<<selection.bank<<" "<<selection.generation<<"\n";
}
