#include <string.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

static int qr_step(const char *name, int rc) {
    plog("qr: %s rc=%d err=0x%lx\n", name, rc, ERR_peek_last_error());
    return rc;
}

static int qr_try(EVP_PKEY *key, int pad, const unsigned char *in,
                  unsigned char *out, size_t *outlen) {
    ERR_clear_error();
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new(key, NULL);
    int ok = c != NULL
        && qr_step("init", EVP_PKEY_decrypt_init(c)) > 0
        && qr_step("padding", EVP_PKEY_CTX_set_rsa_padding(c, pad)) > 0;
    if (ok && pad == RSA_PKCS1_OAEP_PADDING)
        ok = qr_step("oaep_md", EVP_PKEY_CTX_set_rsa_oaep_md(c, EVP_sha256())) > 0
          && qr_step("mgf1_md", EVP_PKEY_CTX_set_rsa_mgf1_md(c, EVP_sha256())) > 0;
    if (ok)
        ok = qr_step("decrypt", EVP_PKEY_decrypt(c, out, outlen, in, 256)) > 0;
    EVP_PKEY_CTX_free(c);
    return ok;
}

/* Returns the plaintext length, or -1 on failure. */
static int qr_rsa_decrypt(EVP_PKEY *key, const char *b64,
                          unsigned char *out, size_t outcap) {
    unsigned char ct[258], em[256], msg[256];
    size_t len = sizeof msg;
    int n = -1;

    if (!key || strlen(b64) != 344 ||
        qr_step("base64", EVP_DecodeBlock(ct, (const unsigned char *)b64, 344)) != 258)
        return -1;

    if (qr_try(key, RSA_PKCS1_OAEP_PADDING, ct, msg, &len)) {
        n = (int)len;
    } else {
        len = sizeof em;
        if (qr_try(key, RSA_NO_PADDING, ct, em, &len) && len == 256)
            n = qr_step("oaep_check", RSA_padding_check_PKCS1_OAEP_mgf1(
                    msg, sizeof msg, em, 256, 256, NULL, 0,
                    EVP_sha256(), EVP_sha256()));
    }

    if (n >= 0 && (size_t)n <= outcap)
        memcpy(out, msg, n);
    else
        n = -1;
    OPENSSL_cleanse(em, sizeof em);
    OPENSSL_cleanse(msg, sizeof msg);
    return n;
}
