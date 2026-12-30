#pragma once
// A seekable view of the launcher's loopback media cache. In particular, an
// index near the end of a large movie must not trigger a sequential download.
struct RangeStream final : Object<IStream> {
    struct Internet {
        HINTERNET h = nullptr;
        ~Internet() { if (h) WinHttpCloseHandle(h); }
    } session, server;
    wstring path;
    std::mutex guard;
    ULONGLONG length = 0, position = 0, offset = 0;
    std::vector<BYTE> page;
    static bool local(LPCWSTR url) {
        return wcsncmp(url, L"http://127.0.0.1:", 17) == 0 && wcsstr(url, L"/media/");
    }
    HRESULT init(LPCWSTR url) {
        wchar_t *end = nullptr;
        ULONG port = wcstoul(url + 17, &end, 10);
        if (!port || port > 65535 || *end != L'/') return E_INVALIDARG;
        path = end;
        length = wcstoull(wcsrchr(end, L'/') + 1, &end, 10);
        if (!length || length > INT64_MAX || (wcscmp(end, L".mkv") && wcscmp(end, L".mp4"))) return E_INVALIDARG;
        session.h = WinHttpOpen(L"Prisma", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
        if (!session.h) return HRESULT_FROM_WIN32(GetLastError());
        WinHttpSetTimeouts(session.h, 2000, 2000, 5000, 30000);
        server.h = WinHttpConnect(session.h, L"127.0.0.1", INTERNET_PORT(port), 0);
        return server.h ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    HRESULT fill() {
        constexpr ULONGLONG block = 524288;
        auto first = position / block * block;
        DWORD count = DWORD(std::min(block, length - first));
        Internet req;
        req.h = WinHttpOpenRequest(server.h, L"GET", path.c_str(), nullptr, nullptr, nullptr, 0);
        if (!req.h) return HRESULT_FROM_WIN32(GetLastError());
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        auto header = L"Range: bytes=" + std::to_wstring(first) + L"-" + std::to_wstring(first + count - 1);
        DWORD status = 0, size = sizeof(status);
        if (!WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
            !WinHttpSendRequest(req.h, header.c_str(), DWORD(header.size()), nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(req.h, nullptr) ||
            !WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 nullptr, &status, &size, nullptr))
            return HRESULT_FROM_WIN32(GetLastError());
        if (status != 206) return STG_E_READFAULT;
        page.resize(count);
        for (DWORD got = 0, n = 0; got < count; got += n) {
            if (!WinHttpReadData(req.h, page.data() + got, count - got, &n) || !n) {
                page.clear();
                return STG_E_READFAULT;
            }
        }
        offset = first;
        return S_OK;
    }
    STDMETHODIMP QueryInterface(REFIID id, void **out) override {
        return Object<IStream>::QueryInterface(id == IID_ISequentialStream ? IID_IStream : id, out);
    }
    STDMETHODIMP Read(void *dest, ULONG count, ULONG *read) override {
        if (read) *read = 0;
        if (count && !dest) return STG_E_INVALIDPOINTER;
        std::lock_guard<std::mutex> lock(guard);
        ULONG done = 0;
        try {
            while (done < count && position < length) {
                if (position < offset || position - offset >= page.size())
                    CHECK(fill());
                size_t at = size_t(position - offset);
                ULONG n = std::min(count - done, ULONG(page.size() - at));
                memcpy(static_cast<BYTE *>(dest) + done, page.data() + at, n);
                done += n;
                position += n;
                if (read) *read = done;
            }
        } catch (...) { return E_OUTOFMEMORY; }
        return done == count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER *out) override {
        std::lock_guard<std::mutex> lock(guard);
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        ULONGLONG base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? position : length;
        auto next = base + ULONGLONG(move.QuadPart);
        if (next > INT64_MAX) return STG_E_INVALIDFUNCTION;
        position = next;
        if (out) out->QuadPart = position;
        return S_OK;
    }
    STDMETHODIMP Stat(STATSTG *s, DWORD) override {
        if (!s) return E_POINTER;
        *s = {};
        s->type = STGTY_STREAM;
        s->cbSize.QuadPart = length;
        s->grfMode = STGM_READ;
        return S_OK;
    }
    STDMETHODIMP Write(const void *, ULONG, ULONG *) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    STDMETHODIMP CopyTo(IStream *, ULARGE_INTEGER, ULARGE_INTEGER *, ULARGE_INTEGER *) override { return E_NOTIMPL; }
    STDMETHODIMP Commit(DWORD) override { return S_OK; }
    STDMETHODIMP Revert() override { return E_NOTIMPL; }
    STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Clone(IStream **) override { return E_NOTIMPL; }
};
