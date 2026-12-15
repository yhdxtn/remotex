#include "credentials.h"

#include <windows.h>
#include <wincrypt.h>

namespace {
DATA_BLOB blob(const QByteArray &value)
{
    return {static_cast<DWORD>(value.size()),
            reinterpret_cast<BYTE *>(const_cast<char *>(value.constData()))};
}

QByteArray copyAndRelease(DATA_BLOB &output)
{
    QByteArray result(reinterpret_cast<const char *>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}
}

QByteArray protectSecret(const QByteArray &secret)
{
    if (secret.isEmpty())
        return {};
    auto input = blob(secret);
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"RemoteX profile", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output))
        return {};
    return copyAndRelease(output);
}

QByteArray unprotectSecret(const QByteArray &sealed)
{
    if (sealed.isEmpty())
        return {};
    auto input = blob(sealed);
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output))
        return {};
    return copyAndRelease(output);
}

