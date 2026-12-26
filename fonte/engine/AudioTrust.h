#pragma once
#include <windows.h>
#include <wincrypt.h>
#include <string>
#include <vector>

namespace sound {
// The packaged OpenSSL backend does not read the Windows root store.
// Keep a session-local PEM of public TLS roots for HTTPS and its redirects.
class AudioTrust {
    std::wstring path;
    static bool serverRoot(PCCERT_CONTEXT cert, HCERTSTORE blocked) {
        if (auto match = CertFindCertificateInStore(blocked, X509_ASN_ENCODING, 0, CERT_FIND_EXISTING,
                                                    cert, nullptr)) {
            CertFreeCertificateContext(match);
            return false;
        }
        DWORD size = 0;
        if (!CertGetEnhancedKeyUsage(cert, 0, nullptr, &size))
            return false;
        std::vector<BYTE> bytes(size);
        auto usage = reinterpret_cast<PCERT_ENHKEY_USAGE>(bytes.data());
        if (!CertGetEnhancedKeyUsage(cert, 0, usage, &size))
            return false;
        if (!usage->cUsageIdentifier)
            return GetLastError() == DWORD(CRYPT_E_NOT_FOUND);
        for (DWORD i = 0; i < usage->cUsageIdentifier; ++i)
            if (!strcmp(usage->rgpszUsageIdentifier[i], szOID_PKIX_KP_SERVER_AUTH))
                return true;
        return false;
    }
    static std::string pem() {
        const DWORD flags = CERT_SYSTEM_STORE_CURRENT_USER | CERT_STORE_READONLY_FLAG;
        auto roots = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, flags, L"ROOT");
        auto blocked = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, flags, L"Disallowed");
        std::string data;
        if (roots && blocked) {
            PCCERT_CONTEXT cert = nullptr;
            while ((cert = CertEnumCertificatesInStore(roots, cert))) {
                if (!serverRoot(cert, blocked))
                    continue;
                DWORD size = 0;
                if (!CryptBinaryToStringA(cert->pbCertEncoded, cert->cbCertEncoded, CRYPT_STRING_BASE64HEADER,
                                          nullptr, &size))
                    continue;
                std::string item(size, '\0');
                if (CryptBinaryToStringA(cert->pbCertEncoded, cert->cbCertEncoded, CRYPT_STRING_BASE64HEADER,
                                         item.data(), &size))
                    data.append(item.data(), size);
            }
        }
        if (roots)
            CertCloseStore(roots, 0);
        if (blocked)
            CertCloseStore(blocked, 0);
        return data;
    }
  public:
    AudioTrust() = default;
    AudioTrust(const AudioTrust &) = delete;
    AudioTrust &operator=(const AudioTrust &) = delete;
    ~AudioTrust() {
        if (!path.empty())
            DeleteFileW(path.c_str());
    }
    const std::wstring &file() {
        if (!path.empty())
            return path;
        wchar_t dir[MAX_PATH + 1], id[40];
        GUID guid;
        DWORD count = GetTempPathW(DWORD(std::size(dir)), dir);
        if (!count || count >= std::size(dir) || FAILED(CoCreateGuid(&guid)) ||
            !StringFromGUID2(guid, id, int(std::size(id))))
            return path;
        auto data = pem();
        if (data.empty() || data.size() > MAXDWORD)
            return path;
        auto name = std::wstring(dir) + L"Prisma-" + id + L".pem";
        HANDLE out = CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (out == INVALID_HANDLE_VALUE)
            return path;
        DWORD written = 0;
        bool ok = WriteFile(out, data.data(), DWORD(data.size()), &written, nullptr) && written == data.size();
        CloseHandle(out);
        if (ok)
            path = std::move(name);
        else
            DeleteFileW(name.c_str());
        return path;
    }
};
} // namespace sound
