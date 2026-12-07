// SheepSSL: local CA and per-hostname leaf issuance, on
// GnuTLS (LGPL-2.1-or-later; maintainer decision 2026-12-03, #3725).
#pragma once
#include "sheepssl_gnutls.h"
#include <string>
#include <vector>

namespace sheepssl {

struct PkiOptions {
    std::string state_dir;      // CA and shared leaf key live here (mode 0700)
    int ca_bits = 2048;
    int leaf_bits = 2048;
    std::string digest = "sha1"; // sha1 | md5 | sha256 (sha256 is for host tests only)
    // Navigator 4.77 and IE5 both match the server name against the subject
    // CN only and ignore SAN; both accepted a CN=(a|b) shell expression
    // (#3725 guest measurement). "shexp" writes that form when a leaf covers
    // several names; SAN is still written for later clients.
    std::string cn_mode = "shexp"; // first | shexp
    // Guest measurement (#3725) installs several CAs side by side (RSA-1024 vs
    // 2048, SHA-1 vs MD5); distinct subjects keep the browsers' stores from
    // treating them as one CA with a changed key.
    std::string ca_cn = "SheepStation Local CA (this Mac only)";
    // ASN.1 string type for subject/issuer names. "nombstr" writes
    // PrintableString, or T61String when a value (such as a CN shell
    // expression with '|') needs it. "utf8only" writes UTF8String, which
    // Navigator 4.77 rejected as "improperly formatted DER-encoded message"
    // (#3725 guest measurement); it is kept only to reproduce that failure.
    // The names are written as pre-encoded DER (raw_flag=1), so the type is
    // exactly what this option says and never what a library default picks.
    std::string string_mask = "nombstr";
};

class Pki {
public:
    explicit Pki(const PkiOptions &o);
    ~Pki();
    bool load_or_create();
    // Returns a new leaf certificate (caller deinits) for exactly this name
    // set. Every leaf shares one key pair, so issuance costs one RSA signature
    // rather than one RSA key generation.
    gnutls_x509_crt_t issue_leaf(const std::vector<std::string> &names);
    gnutls_x509_privkey_t leaf_key() const { return leaf_key_; }
    gnutls_x509_crt_t ca_cert() const { return ca_cert_; }
    // DER bytes of the CA: what a guest browser downloads as
    // application/x-x509-ca-cert.
    std::string ca_der() const;
    std::string ca_pem_path() const { return opt_.state_dir + "/sheepssl-ca.pem"; }
    const std::string &last_error() const { return err_; }

private:
    PkiOptions opt_;
    gnutls_x509_privkey_t ca_key_ = nullptr;
    gnutls_x509_crt_t ca_cert_ = nullptr;
    gnutls_x509_privkey_t leaf_key_ = nullptr;
    std::string err_;
    gnutls_digest_algorithm_t md() const;
    bool fail(const char *what, int rc);
    bool set_name(gnutls_x509_crt_t crt, const char *oid, const std::string &value);
};

} // namespace sheepssl
