#ifndef NS_INPUT_PHASE_TRANSPORT_H
#define NS_INPUT_PHASE_TRANSPORT_H
#include "ns_input_phase.h"
#include <cstring>
#include <cstdio>

namespace ns_input_phase {
constexpr unsigned capacity=4096, phase_cap=32;
enum Kind { key, begin, end, cancel };
struct Record {
    Kind kind; uint64_t client, sequence, client_sequence, transaction, keys, pointers;
    uint32_t symbol; bool down;
    char endpoint[65];
};
struct Receipt {
    Record marker; NSInputPhaseSnapshot snapshot;
    const char *status; uint64_t consumed, watermark;
};
// One serialized source connection, finite process-lifetime records. Records
// are never overwritten, so SDL pointers cannot silently acquire new identities.
// Caller owns synchronization; no methods wait, touch queues, or write receipts.
struct Transport {
    Record records[capacity]{};
    struct ClientSource { uint64_t client, sequence; } clients[32]{};
    uint64_t advance(uint64_t client) {
        for (auto &c:clients) if (c.client==client && client) {
            if (c.sequence==UINT64_MAX) fail("client-sequence-wrap");
            else ++c.sequence;
            return c.sequence;
        }
        for (auto &c:clients) if (!c.client) { c={client,1}; return 1; }
        fail("client-sequence-cap"); return 0;
    }
    unsigned used=0, read=0, phases=0, markers=0;
    uint64_t source_keys=0, pointers=0, consumed_keys=0, owner=0, last_tx=0, acknowledged_tx=0;
    bool source_active=false, consumer_active=false, closed=false;
    const char *failure=nullptr;
    NSInputPhaseSnapshot s0{};
    uint64_t start_keys=0, start_consumed=0;
    void fail(const char *why) { if (!failure) failure=why; }
    Record *append(Kind kind, uint64_t client, uint64_t tx=0,
                   uint32_t symbol=0, bool down=false, const char *endpoint="") {
        if (closed) { fail("post-exit"); return nullptr; }
        if (used==capacity) { fail("record-cap"); return nullptr; }
        if (kind!=key) {
            if (markers==2*phase_cap) { fail("marker-cap"); return nullptr; }
            ++markers;
        }
        if (kind==begin) {
            if (source_active || consumer_active || client==0 || tx<=last_tx || last_tx!=acknowledged_tx)
                fail("duplicate-order-owner");
            if (phases==phase_cap) fail("phase-cap"); else ++phases;
            owner=client; last_tx=tx; source_active=true;
        } else if (kind==end || kind==cancel) {
            if (!source_active || client!=owner || tx!=last_tx) fail("end-order-owner");
            source_active=false;
        } else {
            if ((source_active || consumer_active) && (client!=owner || !source_active))
                fail("foreign-or-postclosure-key");
            ++source_keys; // capacity bounds this count away from wrap
        }
        Record &r=records[used++];
        r={kind,client,used,advance(client),tx,source_keys,pointers,symbol,down,{}};
        std::strncpy(r.endpoint,endpoint,64);
        return &r;
    }
    void pointer(uint64_t client) {
        advance(client);
        if ((source_active || consumer_active) && client!=owner) fail("foreign-pointer");
        if (pointers==UINT64_MAX) fail("pointer-wrap"); else ++pointers;
    }
    void disconnect(uint64_t client) {
        if ((source_active || consumer_active) && client==owner) fail("disconnect");
    }
    bool consume_key(uint32_t symbol, bool down, bool translated) {
        if (read==used || records[read].kind!=key) { fail("consumer-order"); return false; }
        Record &r=records[read++];
        if (r.symbol!=symbol || r.down!=down) fail("consumer-key-mismatch");
        if (!translated) fail("unhandled-translation");
        ++consumed_keys;
        return true;
    }
    Receipt consume_marker(const Record *r, const NSInputPhaseSnapshot &s) {
        Receipt result{}; result.snapshot=s; result.status="marker-order";
        if (read==used || r!=&records[read] || r->kind==key) {
            fail("marker-order"); return result;
        }
        result.marker=*r; ++read; result.consumed=consumed_keys; result.watermark=read;
        if (r->kind==begin) {
            if (consumer_active) fail("consumer-overlap");
            if (!s.valid) fail("lifetime");
            else if (!s.hardware) fail("mode-off");
            else if (s.p) fail("pending");
            else if (s.held) fail("held-key");
            if (r->keys!=consumed_keys) fail("begin-watermark");
            s0=s; start_keys=r->keys; start_consumed=consumed_keys;
            consumer_active=true;
            result.status=failure ? failure : "begun";
        } else {
            if (!consumer_active) fail("consumer-end-without-begin");
            if (r->kind==cancel) fail("cancelled");
            const char *check=ns_input_phase_check(s0,s,r->keys-start_keys,
                                                  consumed_keys-start_consumed);
            if (std::strcmp(check,"accounted")) fail(check);
            if (r->kind==end && std::strlen(r->endpoint)!=64) fail("missing-endpoint");
            consumer_active=false; acknowledged_tx=r->transaction;
            result.status=failure ? failure : "accounted";
        }
        return result;
    }
};
// Strict finite wire schema. The run is supplied independently at initialization;
// endpoint is a SHA256 of the original semantic packet, not a completion boolean.
inline bool hex(const char *s,unsigned n) {
    return std::strlen(s)==n && std::strspn(s,"0123456789abcdef")==n;
}
struct Control { Kind kind; uint64_t tx; char endpoint[65]; };
inline bool parse(const char *bytes, unsigned length, const char *run, Control &out) {
    if (!bytes || length==0 || length>=192 || std::memchr(bytes,0,length)) return false;
    char line[192]{}, nonce[33]{}, command[9]{}, transaction[21]{}, endpoint[65]{}, tail=0;
    std::memcpy(line,bytes,length);
    if (std::sscanf(line,"NS-INPUT-PHASE/1 %32s %8s %20s %64s %c",
                    nonce,command,transaction,endpoint,&tail)!=4 || std::strcmp(nonce,run)) return false;
    if (!hex(nonce,32) || std::strspn(transaction,"0123456789")!=std::strlen(transaction) ||
        !*transaction || (transaction[0]=='0')) return false;
    uint64_t tx=0;
    for (const char *p=transaction;*p;p++) {
        unsigned d=*p-'0'; if (tx>(UINT64_MAX-d)/10) return false; tx=tx*10+d;
    }
    Kind kind;
    if (!std::strcmp(command,"begin")) kind=begin;
    else if (!std::strcmp(command,"end")) kind=end;
    else if (!std::strcmp(command,"cancel")) kind=cancel;
    else return false;
    if (kind==end ? !hex(endpoint,64) : std::strcmp(endpoint,"-")) return false;
    out={kind,tx,{}}; if (kind==end) std::strcpy(out.endpoint,endpoint);
    return true;
}
}
#endif
