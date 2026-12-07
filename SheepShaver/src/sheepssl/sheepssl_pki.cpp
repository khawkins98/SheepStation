#include "sheepssl_pki.h"

#include <gnutls/crypto.h>
#include <gnutls/x509-ext.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <ctime>

namespace sheepssl {
namespace {

std::string read_file(const std::string &path)
{
    std::string out;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    fclose(f);
    return out;
}

// Written to a temporary name in the same directory, synced, then renamed
// over path: a crash or a full disk mid-write leaves the previous file (or
// none), never a truncated key or certificate that the next start would
// treat as missing and silently replace with a new CA.
bool write_file(const std::string &path, const gnutls_datum_t &d, bool secret)
{
    // mkstemp: an unpredictable new name, created O_EXCL with mode 0600, so a
    // key is never briefly readable under the umask and no pre-placed file
    // or symlink at a guessable name can receive it. A certificate is then
    // opened up to 0644.
    std::string tmpl = path + ".tmp.XXXXXX";
    const int fd = mkstemp(&tmpl[0]);
    if (fd < 0) return false;
    const std::string tmp = tmpl;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (!secret) fchmod(fd, 0644);
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); unlink(tmp.c_str()); return false; }
    bool ok = fwrite(d.data, 1, d.size, f) == d.size && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok) ok = rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) unlink(tmp.c_str());
    return ok;
}

gnutls_x509_privkey_t load_key(const std::string &path)
{
    const std::string pem = read_file(path);
    if (pem.empty()) return nullptr;
    gnutls_x509_privkey_t k = nullptr;
    gnutls_x509_privkey_init(&k);
    gnutls_datum_t d{reinterpret_cast<unsigned char *>(const_cast<char *>(pem.data())),
                     unsigned(pem.size())};
    // import2 takes PKCS#1 ("RSA PRIVATE KEY", what this file writes) and
    // unencrypted PKCS#8 ("PRIVATE KEY", what the OpenSSL prototype wrote).
    if (gnutls_x509_privkey_import2(k, &d, GNUTLS_X509_FMT_PEM, nullptr, GNUTLS_PKCS_PLAIN) < 0) {
        gnutls_x509_privkey_deinit(k);
        return nullptr;
    }
    return k;
}

bool save_key(const std::string &path, gnutls_x509_privkey_t k)
{
    gnutls_datum_t d{};
    if (gnutls_x509_privkey_export2(k, GNUTLS_X509_FMT_PEM, &d) < 0) return false;
    const bool ok = write_file(path, d, true);
    gnutls_free(d.data);
    return ok;
}

gnutls_x509_privkey_t gen_rsa(int bits)
{
    gnutls_x509_privkey_t k = nullptr;
    gnutls_x509_privkey_init(&k);
    if (gnutls_x509_privkey_generate(k, GNUTLS_PK_RSA, unsigned(bits), 0) < 0) {
        gnutls_x509_privkey_deinit(k);
        return nullptr;
    }
    return k;
}

void random_serial(gnutls_x509_crt_t crt)
{
    unsigned char raw[8];
    gnutls_rnd(GNUTLS_RND_NONCE, raw, sizeof raw);
    raw[0] &= 0x7f; // positive INTEGER; old DER parsers dislike sign surprises
    if (raw[0] == 0) raw[0] = 1; // and no leading zero byte (minimal DER)
    gnutls_x509_crt_set_serial(crt, raw, sizeof raw);
}

// PrintableString alphabet (X.680 41.4). Anything else, such as the '|' of
// a CN shell expression, needs T61String, which these browsers parse as
// Latin-1 for ASCII text.
bool printable(const std::string &s)
{
    for (unsigned char c : s) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == ' ' || c == '\'' || c == '(' ||
                        c == ')' || c == '+' || c == ',' || c == '-' || c == '.' || c == '/' ||
                        c == ':' || c == '=' || c == '?';
        if (!ok) return false;
    }
    return true;
}

std::string der_tlv(unsigned char tag, const std::string &value)
{
    std::string out(1, char(tag));
    const size_t n = value.size();
    if (n < 0x80) {
        out += char(n);
    } else if (n < 0x100) {
        out += char(0x81);
        out += char(n);
    } else {
        out += char(0x82);
        out += char(n >> 8);
        out += char(n & 0xff);
    }
    return out + value;
}

// Netscape certificate type (2.16.840.1.113730.1.1), a BIT STRING. Navigator
// 4 reads it to decide whether a CA may certify SSL servers. The bytes match
// what OpenSSL wrote for the step-1 certificates: sslCA = 03 02 02 04,
// server = 03 02 06 40.
const char kNsCertTypeOid[] = "2.16.840.1.113730.1.1";
const unsigned char kNsSslCa[] = {0x03, 0x02, 0x02, 0x04};
const unsigned char kNsServer[] = {0x03, 0x02, 0x06, 0x40};

// basicConstraints and keyUsage with the criticality the step-1 OpenSSL
// certificates had (CA: basicConstraints critical, keyUsage not; leaf:
// neither). GnuTLS's set_basic_constraints/set_key_usage always mark them
// critical, so they are encoded here and added by OID instead.
void add_bc_ku(gnutls_x509_crt_t crt, bool ca, bool bc_critical, unsigned usage)
{
    gnutls_datum_t d{};
    if (gnutls_x509_ext_export_basic_constraints(ca ? 1 : 0, -1, &d) >= 0) {
        gnutls_x509_crt_set_extension_by_oid(crt, "2.5.29.19", d.data, d.size, bc_critical ? 1 : 0);
        gnutls_free(d.data);
    }
    if (gnutls_x509_ext_export_key_usage(usage, &d) >= 0) {
        gnutls_x509_crt_set_extension_by_oid(crt, "2.5.29.15", d.data, d.size, 0);
        gnutls_free(d.data);
    }
}

} // namespace

Pki::Pki(const PkiOptions &o) : opt_(o) {}
Pki::~Pki()
{
    if (ca_key_) gnutls_x509_privkey_deinit(ca_key_);
    if (leaf_key_) gnutls_x509_privkey_deinit(leaf_key_);
    if (ca_cert_) gnutls_x509_crt_deinit(ca_cert_);
}

bool Pki::fail(const char *what, int rc)
{
    err_ = std::string(what) + ": " + gnutls_strerror(rc);
    return false;
}

gnutls_digest_algorithm_t Pki::md() const
{
    if (opt_.digest == "md5") return GNUTLS_DIG_MD5;
    if (opt_.digest == "sha256") return GNUTLS_DIG_SHA256;
    return GNUTLS_DIG_SHA1;
}

bool Pki::set_name(gnutls_x509_crt_t crt, const char *oid, const std::string &value)
{
    unsigned char tag;
    if (opt_.string_mask == "utf8only") tag = 0x0c;    // UTF8String
    else tag = printable(value) ? 0x13 : 0x14;          // PrintableString : T61String
    const std::string tlv = der_tlv(tag, value);
    const int rc = gnutls_x509_crt_set_dn_by_oid(crt, oid, 1, tlv.data(), unsigned(tlv.size()));
    return rc >= 0 || fail("set_dn_by_oid", rc);
}

std::string Pki::ca_der() const
{
    gnutls_datum_t d{};
    if (gnutls_x509_crt_export2(ca_cert_, GNUTLS_X509_FMT_DER, &d) < 0) return {};
    std::string out(reinterpret_cast<char *>(d.data), d.size);
    gnutls_free(d.data);
    return out;
}

bool Pki::load_or_create()
{
    mkdir(opt_.state_dir.c_str(), 0700);
    const std::string ca_key = opt_.state_dir + "/sheepssl-ca-key.pem";
    const std::string leaf_key = opt_.state_dir + "/sheepssl-leaf-key.pem";
    ca_key_ = load_key(ca_key);
    leaf_key_ = load_key(leaf_key);
    const std::string ca_pem = read_file(ca_pem_path());
    if (!ca_pem.empty()) {
        gnutls_x509_crt_init(&ca_cert_);
        gnutls_datum_t d{reinterpret_cast<unsigned char *>(const_cast<char *>(ca_pem.data())),
                         unsigned(ca_pem.size())};
        if (gnutls_x509_crt_import(ca_cert_, &d, GNUTLS_X509_FMT_PEM) < 0) {
            gnutls_x509_crt_deinit(ca_cert_);
            ca_cert_ = nullptr;
        }
    }
    if (!leaf_key_) {
        leaf_key_ = gen_rsa(opt_.leaf_bits);
        if (!leaf_key_ || !save_key(leaf_key, leaf_key_)) return fail("leaf key", GNUTLS_E_INTERNAL_ERROR);
    }
    if (ca_key_ && ca_cert_) {
        // The stored certificate must carry the stored key: a mismatch (one
        // file replaced, or restored from another host) would sign leaves no
        // browser that installed this CA can verify. Refuse rather than
        // regenerate, because a new CA silently invalidates every guest
        // browser's installed one; the witness line names the cause.
        unsigned char a[64], b[64];
        size_t al = sizeof a, bl = sizeof b;
        if (gnutls_x509_crt_get_key_id(ca_cert_, GNUTLS_KEYID_USE_SHA256, a, &al) < 0 ||
            gnutls_x509_privkey_get_key_id(ca_key_, GNUTLS_KEYID_USE_SHA256, b, &bl) < 0 || al != bl ||
            memcmp(a, b, al) != 0)
            return fail("CA certificate does not match its key", GNUTLS_E_CERTIFICATE_KEY_MISMATCH);
        return true;
    }

    if (ca_key_) gnutls_x509_privkey_deinit(ca_key_);
    ca_key_ = gen_rsa(opt_.ca_bits);
    if (!ca_key_ || !save_key(ca_key, ca_key_)) return fail("CA key", GNUTLS_E_INTERNAL_ERROR);
    gnutls_x509_crt_init(&ca_cert_);
    gnutls_x509_crt_set_version(ca_cert_, 3);
    random_serial(ca_cert_);
    // UTCTime only: every date stays before 2050, the form 2001-era DER
    // decoders were written for. GnuTLS picks UTCTime itself below 2050.
    const time_t now = time(nullptr);
    gnutls_x509_crt_set_activation_time(ca_cert_, now - 86400);
    gnutls_x509_crt_set_expiration_time(ca_cert_, now + 10L * 365 * 86400);
    if (!set_name(ca_cert_, GNUTLS_OID_X520_ORGANIZATION_NAME, "SheepStation") ||
        !set_name(ca_cert_, GNUTLS_OID_X520_COMMON_NAME, opt_.ca_cn))
        return false;
    int rc = gnutls_x509_crt_set_key(ca_cert_, ca_key_);
    if (rc < 0) return fail("CA set_key", rc);
    add_bc_ku(ca_cert_, true, true, GNUTLS_KEY_KEY_CERT_SIGN | GNUTLS_KEY_CRL_SIGN);
    gnutls_x509_crt_set_extension_by_oid(ca_cert_, kNsCertTypeOid, kNsSslCa, sizeof kNsSslCa, 0);
    unsigned char kid[64];
    size_t kid_len = sizeof kid;
    if (gnutls_x509_crt_get_key_id(ca_cert_, GNUTLS_KEYID_USE_SHA1, kid, &kid_len) >= 0)
        gnutls_x509_crt_set_subject_key_id(ca_cert_, kid, kid_len);
    // Self-signed: sign2 copies the issuer DN from the signer's subject as raw
    // DER, so the string types chosen above survive into the issuer field.
    rc = gnutls_x509_crt_sign2(ca_cert_, ca_cert_, ca_key_, md(), 0);
    if (rc < 0) return fail("CA sign", rc);
    gnutls_datum_t d{};
    if (gnutls_x509_crt_export2(ca_cert_, GNUTLS_X509_FMT_PEM, &d) < 0) return fail("CA export", rc);
    const bool ok = write_file(ca_pem_path(), d, false);
    gnutls_free(d.data);
    if (!ok) return fail("CA write", GNUTLS_E_FILE_ERROR);
    const std::string der = ca_der();
    gnutls_datum_t dd{reinterpret_cast<unsigned char *>(const_cast<char *>(der.data())),
                      unsigned(der.size())};
    write_file(opt_.state_dir + "/sheepssl-ca.der", dd, false);
    return true;
}

gnutls_x509_crt_t Pki::issue_leaf(const std::vector<std::string> &names)
{
    if (names.empty()) return nullptr;
    gnutls_x509_crt_t crt = nullptr;
    gnutls_x509_crt_init(&crt);
    gnutls_x509_crt_set_version(crt, 3);
    random_serial(crt);
    const time_t now = time(nullptr);
    gnutls_x509_crt_set_activation_time(crt, now - 86400);
    gnutls_x509_crt_set_expiration_time(crt, now + 365L * 86400);
    // X.520 caps commonName at 64 characters, so the shell expression takes
    // names in the caller's order (most recently resolved first) while they
    // fit; the rest stay SAN-only.
    std::string cn = names[0];
    if (opt_.cn_mode == "shexp" && names.size() > 1) {
        std::string alt = names[0];
        size_t used = 1;
        while (used < names.size() && alt.size() + 1 + names[used].size() + 2 <= 64)
            alt += "|" + names[used++];
        if (used > 1) cn = "(" + alt + ")";
    }
    bool ok = set_name(crt, GNUTLS_OID_X520_ORGANIZATION_NAME, "SheepStation bridge") &&
              set_name(crt, GNUTLS_OID_X520_COMMON_NAME, cn);
    ok = ok && gnutls_x509_crt_set_key(crt, leaf_key_) >= 0;
    // Non-critical extensions only: a verifier that predates one ignores it.
    add_bc_ku(crt, false, false, GNUTLS_KEY_DIGITAL_SIGNATURE | GNUTLS_KEY_KEY_ENCIPHERMENT);
    gnutls_x509_crt_set_extension_by_oid(crt, kNsCertTypeOid, kNsServer, sizeof kNsServer, 0);
    for (auto &n : names)
        ok = ok && gnutls_x509_crt_set_subject_alt_name(crt, GNUTLS_SAN_DNSNAME, n.data(),
                                                        unsigned(n.size()), GNUTLS_FSAN_APPEND) >= 0;
    unsigned char kid[64];
    size_t kid_len = sizeof kid;
    if (gnutls_x509_crt_get_subject_key_id(ca_cert_, kid, &kid_len, nullptr) >= 0)
        gnutls_x509_crt_set_authority_key_id(crt, kid, kid_len);
    int rc = ok ? gnutls_x509_crt_sign2(crt, ca_cert_, ca_key_, md(), 0) : GNUTLS_E_INTERNAL_ERROR;
    if (rc < 0) {
        fail("leaf sign", rc);
        gnutls_x509_crt_deinit(crt);
        return nullptr;
    }
    return crt;
}

} // namespace sheepssl
