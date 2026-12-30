#include "Engine.cpp"
#include <cstdio>
using namespace sound;

HRESULT testPlayback(HWND window, const wchar_t *url, const Endpoint &ep) {
    void *raw = nullptr;
    CHECK(PR_Open(&raw, window, url, 0, 0, 1));
    std::unique_ptr<Player> player(static_cast<Player *>(raw));
    CHECK(PR_AudioPreferences(player.get(), 5, ep.id.c_str()));
    Snapshot s{};
    bool sought = false, switched = false;
    for (int i = 0; i < 600; i++) {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
            DispatchMessage(&msg);
        HRESULT hr = PR_Poll(player.get(), &s);
        CHECK(hr);
        if (hr == S_OK && i % 50 == 0)
            wprintf(L"%.2f %ls %ls\n", s.position, player->mode.c_str(), player->detail.c_str());
        if (hr == S_OK && player->decoded && player->decoded->nativeObjects && player->actual &&
            player->devices[player->actual].id == ep.id) {
            if (!switched && s.position > .6) {
                CHECK(PR_Command(player.get(), 7, 4));
                if (player->headphones || !player->multichannelPCM)
                    return E_FAIL;
                CHECK(PR_Command(player.get(), 7, 5));
                switched = true;
            } else if (switched && !sought && s.position > 1.5) {
                CHECK(PR_Command(player.get(), 2, 4));
                sought = true;
            } else if (sought && s.position > 5)
                return S_OK;
        }
        Sleep(15);
    }
    return E_FAIL;
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 2)
        return 2;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HWND window = CreateWindowW(L"STATIC", L"Prisma test", WS_POPUP, 0, 0, 640, 360, nullptr, nullptr,
                                nullptr, nullptr);
    HRESULT result = E_FAIL;
    for (auto &ep : endpoints()) {
        if (ep.label.find(L"JBL") == std::wstring::npos)
            continue;
        ComPtr<ISpatialAudioClient> client;
        UINT32 max = 0;
        auto hr = spatialClient(ep, client, max);
        wprintf(L"%ls spatial=%08X max=%u\n", ep.label.c_str(), unsigned(hr), max);
        if (SUCCEEDED(hr) && ep.label.find(L"Game") != std::wstring::npos)
            result = testPlayback(window, argv[1], ep);
    }
    DestroyWindow(window);
    CoUninitialize();
    wprintf(L"result=%08X\n", unsigned(result));
    return FAILED(result);
}
