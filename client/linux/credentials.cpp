#include <libsecret/secret.h>
#include <sodium.h>
#include <QScopeGuard>
#include "../credentials.h"

namespace {
const SecretSchema schema = {
    "online.astrogate.RemoteX", SECRET_SCHEMA_NONE,
    {{"key", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}}
};

// One random profile key in the user's Secret Service. No plaintext fallback.
bool profileKey(unsigned char *key, bool create) {
    if (sodium_init() < 0) return false;
    GError *error = nullptr;
    auto clear = qScopeGuard([&] { g_clear_error(&error); });
    auto *stored = secret_password_lookup_sync(&schema, nullptr, &error, "key", "profile-v1", nullptr);
    if (error) return false;
    if (stored) {
        auto release = qScopeGuard([stored] { secret_password_free(stored); });
        const auto size = strlen(stored);
        return size == crypto_secretbox_KEYBYTES * 2 &&
               sodium_hex2bin(key, crypto_secretbox_KEYBYTES, stored, size, nullptr, nullptr, nullptr) == 0;
    }
    if (!create) return false;
    crypto_secretbox_keygen(key);
    char hex[crypto_secretbox_KEYBYTES * 2 + 1];
    auto wipe = qScopeGuard([&] { sodium_memzero(hex, sizeof(hex)); });
    sodium_bin2hex(hex, sizeof(hex), key, crypto_secretbox_KEYBYTES);
    return secret_password_store_sync(&schema, SECRET_COLLECTION_DEFAULT, "RemoteX", hex,
                                      nullptr, &error, "key", "profile-v1", nullptr);
}

constexpr auto overhead = crypto_secretbox_NONCEBYTES + crypto_secretbox_MACBYTES;
}

QByteArray protectSecret(const QByteArray &secret) {
    unsigned char key[crypto_secretbox_KEYBYTES];
    auto wipe = qScopeGuard([&] { sodium_memzero(key, sizeof(key)); });
    if (secret.isEmpty() || !profileKey(key, true)) return {};
    QByteArray sealed(secret.size() + overhead, Qt::Uninitialized);
    auto *nonce = reinterpret_cast<unsigned char *>(sealed.data());
    randombytes_buf(nonce, crypto_secretbox_NONCEBYTES);
    if (crypto_secretbox_easy(nonce + crypto_secretbox_NONCEBYTES,
                              reinterpret_cast<const unsigned char *>(secret.constData()),
                              secret.size(), nonce, key) != 0) return {};
    return sealed;
}

QByteArray unprotectSecret(const QByteArray &sealed) {
    unsigned char key[crypto_secretbox_KEYBYTES];
    auto wipe = qScopeGuard([&] { sodium_memzero(key, sizeof(key)); });
    if (sealed.size() <= overhead || !profileKey(key, false)) return {};
    const auto *nonce = reinterpret_cast<const unsigned char *>(sealed.constData());
    QByteArray secret(sealed.size() - overhead, Qt::Uninitialized);
    if (crypto_secretbox_open_easy(reinterpret_cast<unsigned char *>(secret.data()),
            nonce + crypto_secretbox_NONCEBYTES, sealed.size() - crypto_secretbox_NONCEBYTES,
            nonce, key) != 0) return {};
    return secret;
}
