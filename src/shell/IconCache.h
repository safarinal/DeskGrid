#pragma once

#include <windows.h>
#include <d2d1_1.h>
#include <wrl/client.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "shell/ShellItemModel.h"

namespace deskgrid::shell {

constexpr UINT WM_DESKGRID_ICON_READY = WM_APP + 101;

// Shared ultra-low-memory LRU icon & thumbnail cache.
// - Decodes icons & thumbnails asynchronously on a single STA worker thread via IShellItemImageFactory.
// - Uploads to shared ID2D1Device so EVERY 4x4 window reuses the exact same GPU bitmap (zero duplication!).
// - Enforces a strict LRU cap (default 256 bitmaps = ~4MB max VRAM/RAM).
class IconCache {
public:
    explicit IconCache(size_t maxEntries = 256);
    ~IconCache();

    void Start();
    void Stop();

    // Must be called on UI thread. Returns cached D2D1Bitmap if ready, or schedules async load and returns nullptr.
    ID2D1Bitmap* GetOrRequest(
        ID2D1DeviceContext* uploadCtx,
        HWND notifyHwnd,
        const GridItem& item,
        int pixelSize);

    // Async high-res icon lookup for a running application (UWP AUMID -> exe Shell icon -> HWND HICON fallback).
    ID2D1Bitmap* GetOrRequestRunningAppIcon(
        ID2D1DeviceContext* uploadCtx,
        HWND notifyHwnd,
        const std::string& appKey,
        const std::wstring& exePath,
        const std::wstring& aumid,
        HWND sampleHwnd,
        int pixelSize);

    // Flush completed CPU buffers onto GPU bitmaps (call on UI thread when WM_DESKGRID_ICON_READY arrives).
    void ProcessReadyUploads(ID2D1DeviceContext* uploadCtx);

    // Drop all GPU bitmaps (e.g. on Direct2D device loss) or clear a specific key (e.g. Recycle Bin refresh).
    void InvalidateAllBitmaps();
    void InvalidateKey(const std::string& cacheKey);

private:
    struct PendingRequest {
        std::string key;
        bool isRunningApp = false;
        GridItem itemSnapshot;
        std::wstring exePath;
        std::wstring aumid;
        HWND sampleHwnd = nullptr;
        int pixelSize = 64;
        HWND notifyHwnd = nullptr;
    };

    struct DecodedBitmap {
        std::string key;
        int width = 0;
        int height = 0;
        std::vector<uint8_t> pbgraPixels;
        HWND notifyHwnd = nullptr;
    };

    struct CacheNode {
        std::string key;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    };

    void WorkerLoop();
    static bool DecodeShellIconToPbgra(const GridItem& item, int pixelSize, DecodedBitmap& out);
    static bool DecodeRunningAppIconToPbgra(const std::wstring& exePath, const std::wstring& aumid, HWND sampleHwnd, int pixelSize, DecodedBitmap& out);
    static bool ConvertHBitmapToPbgra(HBITMAP hBmp, DecodedBitmap& out);
    void EvictIfNeeded();

    size_t maxEntries_ = 256;
    std::thread worker_;
    bool running_ = false;

    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<PendingRequest> requestQueue_;
    std::unordered_map<std::string, bool> inFlight_;

    std::mutex readyMutex_;
    std::vector<DecodedBitmap> readyQueue_;

    // UI-thread-only LRU list & lookup map
    std::list<CacheNode> lru_;
    std::unordered_map<std::string, std::list<CacheNode>::iterator> map_;
};

} // namespace deskgrid::shell
