#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * Hardware-accelerated SHA-256 stream over an open file descriptor via CommonCrypto.
 * Returns 1 on success, 0 on error.
 */
int sheeppkg_sha256_fd(int fd, uint8_t *out32) {
    if (fd < 0 || !out32) {
        return 0;
    }
    size_t buf_cap = 1024u * 1024u;
    uint8_t *buf = (uint8_t *)malloc(buf_cap);
    if (!buf) {
        return 0;
    }
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    ssize_t n;
    int ok = 1;
    while ((n = read(fd, buf, buf_cap)) > 0) {
        CC_SHA256_Update(&ctx, buf, (CC_LONG)n);
    }
    if (n < 0) {
        ok = 0;
    } else {
        CC_SHA256_Final(out32, &ctx);
    }
    free(buf);
    return ok;
}

/*
 * Host-side ECDSA P-256 SHA-256 digest verification (matching HybridBroker::verify_shsg_v1_signature
 * in SheepShaver/src/hybrid_broker.cpp). Uses kSecKeyAlgorithmECDSASignatureDigestX962SHA256
 * over a pre-hashed 32-byte SHA-256 digest and 65-byte uncompressed X9.63 public key.
 */
int sheeppkg_p256_verify_sha256_digest(
    const uint8_t *pubkey_x963,
    size_t pubkey_len,
    const uint8_t *digest32,
    size_t digest_len,
    const uint8_t *der_sig,
    size_t sig_len
) {
    if (!pubkey_x963 || pubkey_len != 65 || pubkey_x963[0] != 0x04) {
        return 0;
    }
    if (!digest32 || digest_len != 32 || !der_sig || sig_len == 0) {
        return 0;
    }

    CFDataRef key_data = CFDataCreate(kCFAllocatorDefault, pubkey_x963, (CFIndex)pubkey_len);
    if (!key_data) {
        return 0;
    }
    int key_bits = 256;
    CFNumberRef bits_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &key_bits);
    if (!bits_num) {
        CFRelease(key_data);
        return 0;
    }

    const void *attr_keys[] = { kSecAttrKeyType, kSecAttrKeyClass, kSecAttrKeySizeInBits };
    const void *attr_vals[] = { kSecAttrKeyTypeECSECPrimeRandom, kSecAttrKeyClassPublic, bits_num };
    CFDictionaryRef attrs = CFDictionaryCreate(
        kCFAllocatorDefault,
        attr_keys,
        attr_vals,
        3,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks
    );

    CFErrorRef cf_err = NULL;
    SecKeyRef pubkey = attrs ? SecKeyCreateWithData(key_data, attrs, &cf_err) : NULL;
    if (cf_err) {
        CFRelease(cf_err);
        cf_err = NULL;
    }
    if (attrs) CFRelease(attrs);
    CFRelease(bits_num);
    CFRelease(key_data);
    if (!pubkey) {
        return 0;
    }

    CFDataRef digest_data = CFDataCreate(kCFAllocatorDefault, digest32, (CFIndex)digest_len);
    CFDataRef sig_data = CFDataCreate(kCFAllocatorDefault, der_sig, (CFIndex)sig_len);
    int ok = 0;
    if (digest_data && sig_data) {
        Boolean vr = SecKeyVerifySignature(
            pubkey,
            kSecKeyAlgorithmECDSASignatureDigestX962SHA256,
            digest_data,
            sig_data,
            &cf_err
        );
        ok = (vr == true) ? 1 : 0;
    }
    if (cf_err) CFRelease(cf_err);
    if (sig_data) CFRelease(sig_data);
    if (digest_data) CFRelease(digest_data);
    CFRelease(pubkey);
    return ok;
}

/*
 * Ephemeral in-memory P-256 keypair generation for automated tests and test fixtures only
 * (never touches Keychain; never used as a production key store).
 * priv_x963_out must be >= 97 bytes; pub_x963_out must be >= 65 bytes.
 */
int sheeppkg_p256_test_generate_keypair(
    uint8_t *priv_x963_out,
    size_t *priv_len_inout,
    uint8_t *pub_x963_out,
    size_t *pub_len_inout
) {
    if (!priv_x963_out || !priv_len_inout || !pub_x963_out || !pub_len_inout) {
        return 0;
    }
    int key_bits = 256;
    CFNumberRef bits_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &key_bits);
    if (!bits_num) {
        return 0;
    }
    const void *attr_keys[] = { kSecAttrKeyType, kSecAttrKeySizeInBits, kSecAttrIsPermanent };
    const void *attr_vals[] = { kSecAttrKeyTypeECSECPrimeRandom, bits_num, kCFBooleanFalse };
    CFDictionaryRef attrs = CFDictionaryCreate(
        kCFAllocatorDefault,
        attr_keys,
        attr_vals,
        3,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks
    );
    CFRelease(bits_num);
    if (!attrs) {
        return 0;
    }

    CFErrorRef cf_err = NULL;
    SecKeyRef privkey = SecKeyCreateRandomKey(attrs, &cf_err);
    CFRelease(attrs);
    if (cf_err) {
        CFRelease(cf_err);
        cf_err = NULL;
    }
    if (!privkey) {
        return 0;
    }

    SecKeyRef pubkey = SecKeyCopyPublicKey(privkey);
    CFDataRef priv_ext = SecKeyCopyExternalRepresentation(privkey, &cf_err);
    if (cf_err) {
        CFRelease(cf_err);
        cf_err = NULL;
    }
    CFDataRef pub_ext = pubkey ? SecKeyCopyExternalRepresentation(pubkey, &cf_err) : NULL;
    if (cf_err) {
        CFRelease(cf_err);
        cf_err = NULL;
    }

    int ok = 0;
    if (priv_ext && pub_ext) {
        CFIndex priv_len = CFDataGetLength(priv_ext);
        CFIndex pub_len = CFDataGetLength(pub_ext);
        if (priv_len > 0 && (size_t)priv_len <= *priv_len_inout &&
            pub_len == 65 && (size_t)pub_len <= *pub_len_inout) {
            memcpy(priv_x963_out, CFDataGetBytePtr(priv_ext), (size_t)priv_len);
            memcpy(pub_x963_out, CFDataGetBytePtr(pub_ext), (size_t)pub_len);
            *priv_len_inout = (size_t)priv_len;
            *pub_len_inout = (size_t)pub_len;
            ok = 1;
        }
    }

    if (pub_ext) CFRelease(pub_ext);
    if (priv_ext) CFRelease(priv_ext);
    if (pubkey) CFRelease(pubkey);
    CFRelease(privkey);
    return ok;
}

int sheeppkg_p256_test_sign_sha256_digest(
    const uint8_t *priv_x963,
    size_t priv_len,
    const uint8_t *digest32,
    size_t digest_len,
    uint8_t *der_sig_out,
    size_t *sig_len_inout
) {
    if (!priv_x963 || priv_len != 97 || priv_x963[0] != 0x04) {
        return 0;
    }
    if (!digest32 || digest_len != 32 || !der_sig_out || !sig_len_inout) {
        return 0;
    }

    CFDataRef key_data = CFDataCreate(kCFAllocatorDefault, priv_x963, (CFIndex)priv_len);
    if (!key_data) {
        return 0;
    }
    int key_bits = 256;
    CFNumberRef bits_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &key_bits);
    if (!bits_num) {
        CFRelease(key_data);
        return 0;
    }

    const void *attr_keys[] = { kSecAttrKeyType, kSecAttrKeyClass, kSecAttrKeySizeInBits };
    const void *attr_vals[] = { kSecAttrKeyTypeECSECPrimeRandom, kSecAttrKeyClassPrivate, bits_num };
    CFDictionaryRef attrs = CFDictionaryCreate(
        kCFAllocatorDefault,
        attr_keys,
        attr_vals,
        3,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks
    );

    CFErrorRef cf_err = NULL;
    SecKeyRef privkey = attrs ? SecKeyCreateWithData(key_data, attrs, &cf_err) : NULL;
    if (cf_err) {
        CFRelease(cf_err);
        cf_err = NULL;
    }
    if (attrs) CFRelease(attrs);
    CFRelease(bits_num);
    CFRelease(key_data);
    if (!privkey) {
        return 0;
    }

    CFDataRef digest_data = CFDataCreate(kCFAllocatorDefault, digest32, (CFIndex)digest_len);
    CFDataRef sig_data = digest_data
        ? SecKeyCreateSignature(privkey, kSecKeyAlgorithmECDSASignatureDigestX962SHA256, digest_data, &cf_err)
        : NULL;
    if (cf_err) CFRelease(cf_err);
    if (digest_data) CFRelease(digest_data);
    CFRelease(privkey);
    if (!sig_data) {
        return 0;
    }

    int ok = 0;
    CFIndex sig_len = CFDataGetLength(sig_data);
    if (sig_len > 0 && (size_t)sig_len <= *sig_len_inout) {
        memcpy(der_sig_out, CFDataGetBytePtr(sig_data), (size_t)sig_len);
        *sig_len_inout = (size_t)sig_len;
        ok = 1;
    }
    CFRelease(sig_data);
    return ok;
}
