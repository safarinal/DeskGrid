#include "shell/IconCache.h"

#include <shobjidl.h>
#include <commoncontrols.h>
#include <shellapi.h>
#include <algorithm>

namespace deskgrid::shell {

using Microsoft::WRL::ComPtr;

IconCache::IconCache(size_t maxEntries) : maxEntries_(maxEntries) {}

IconCache::~IconCache() {
    Stop();
}

void IconCache::Start() {
    if (running_) return;
    running_ = true;
    worker_ = std::thread(&IconCache::WorkerLoop, this);
}

void IconCache::Stop() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (!running_) return;
        running_ = false;
        requestQueue_.clear();
        inFlight_.clear();
    }
    queueCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    std::lock_guard<std::mutex> rlock(readyMutex_);
    readyQueue_.clear();
    lru_.clear();
    map_.clear();
}

ID2D1Bitmap* IconCache::GetOrRequest(
    ID2D1DeviceContext* uploadCtx,
    HWND notifyHwnd,
    const GridItem& item,
    int pixelSize)
{
    ProcessReadyUploads(uploadCtx);

    const std::string key = item.CacheKey() + "@" + std::to_string(pixelSize);
    auto it = map_.find(key);
    if (it != map_.end()) {
        // Touch LRU: move to front
        lru_.splice(lru_.begin(), lru_, it->second);
        return it->second->bitmap.Get();
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (inFlight_.find(key) == inFlight_.end()) {
            inFlight_[key] = true;
            PendingRequest req;
            req.key = key;
            req.isRunningApp = false;
            req.itemSnapshot = item;
            req.pixelSize = pixelSize;
            req.notifyHwnd = notifyHwnd;
            requestQueue_.push_back(std::move(req));
            queueCv_.notify_one();
        }
    }
    return nullptr;
}

ID2D1Bitmap* IconCache::GetOrRequestRunningAppIcon(
    ID2D1DeviceContext* uploadCtx,
    HWND notifyHwnd,
    const std::string& appKey,
    const std::wstring& exePath,
    const std::wstring& aumid,
    HWND sampleHwnd,
    int pixelSize)
{
    ProcessReadyUploads(uploadCtx);

    const std::string key = "run:" + appKey + "@" + std::to_string(pixelSize);
    auto it = map_.find(key);
    if (it != map_.end()) {
        lru_.splice(lru_.begin(), lru_, it->second);
        return it->second->bitmap.Get();
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (inFlight_.find(key) == inFlight_.end()) {
            inFlight_[key] = true;
            PendingRequest req;
            req.key = key;
            req.isRunningApp = true;
            req.exePath = exePath;
            req.aumid = aumid;
            req.sampleHwnd = sampleHwnd;
            req.pixelSize = pixelSize;
            req.notifyHwnd = notifyHwnd;
            requestQueue_.push_back(std::move(req));
            queueCv_.notify_one();
        }
    }
    return nullptr;
}

void IconCache::ProcessReadyUploads(ID2D1DeviceContext* uploadCtx) {
    if (!uploadCtx) return;

    std::vector<DecodedBitmap> batch;
    {
        std::lock_guard<std::mutex> lock(readyMutex_);
        if (readyQueue_.empty()) return;
        batch.swap(readyQueue_);
    }

    for (auto& dec : batch) {
        if (dec.width <= 0 || dec.height <= 0 || dec.pbgraPixels.empty()) {
            continue;
        }
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        ComPtr<ID2D1Bitmap> bmp;
        HRESULT hr = uploadCtx->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(dec.width), static_cast<UINT32>(dec.height)),
            dec.pbgraPixels.data(),
            static_cast<UINT32>(dec.width * 4),
            props,
            &bmp);
        if (SUCCEEDED(hr) && bmp) {
            auto it = map_.find(dec.key);
            if (it != map_.end()) {
                it->second->bitmap = bmp;
                lru_.splice(lru_.begin(), lru_, it->second);
            } else {
                lru_.push_front(CacheNode{ dec.key, bmp });
                map_[dec.key] = lru_.begin();
                EvictIfNeeded();
            }
        }
    }
}

void IconCache::EvictIfNeeded() {
    while (lru_.size() > maxEntries_) {
        auto last = std::prev(lru_.end());
        map_.erase(last->key);
        lru_.pop_back();
    }
}

void IconCache::InvalidateAllBitmaps() {
    lru_.clear();
    map_.clear();
    std::lock_guard<std::mutex> lock(queueMutex_);
    inFlight_.clear();
}

void IconCache::InvalidateKey(const std::string& cacheKey) {
    for (auto it = lru_.begin(); it != lru_.end(); ) {
        if (it->key.rfind(cacheKey, 0) == 0) {
            map_.erase(it->key);
            it = lru_.erase(it);
        } else {
            ++it;
        }
    }
}

void IconCache::WorkerLoop() {
    // STA is required for reliable IShellItemImageFactory thumbnail/icon extraction.
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    while (true) {
        PendingRequest req;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [&] { return !running_ || !requestQueue_.empty(); });
            if (!running_) break;
            req = std::move(requestQueue_.front());
            requestQueue_.pop_front();
        }

        DecodedBitmap dec;
        dec.key = req.key;
        dec.notifyHwnd = req.notifyHwnd;
        bool ok = req.isRunningApp
            ? DecodeRunningAppIconToPbgra(req.exePath, req.aumid, req.sampleHwnd, req.pixelSize, dec)
            : DecodeShellIconToPbgra(req.itemSnapshot, req.pixelSize, dec);

        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            inFlight_.erase(req.key);
        }

        if (ok) {
            {
                std::lock_guard<std::mutex> rlock(readyMutex_);
                readyQueue_.push_back(std::move(dec));
            }
            if (req.notifyHwnd && IsWindow(req.notifyHwnd)) {
                PostMessageW(req.notifyHwnd, WM_DESKGRID_ICON_READY, 0, 0);
            }
        }
    }

    CoUninitialize();
}

namespace {
bool IsLightweightImageFile(const std::wstring& path) {
    if (path.empty()) return false;
    auto dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = path.substr(dot);
    return _wcsicmp(ext.c_str(), L".png") == 0
        || _wcsicmp(ext.c_str(), L".jpg") == 0
        || _wcsicmp(ext.c_str(), L".jpeg") == 0
        || _wcsicmp(ext.c_str(), L".bmp") == 0
        || _wcsicmp(ext.c_str(), L".gif") == 0
        || _wcsicmp(ext.c_str(), L".webp") == 0
        || _wcsicmp(ext.c_str(), L".ico") == 0;
}
} // namespace

bool IconCache::DecodeShellIconToPbgra(const GridItem& item, int pixelSize, DecodedBitmap& out) {
    PIDLIST_ABSOLUTE pidl = ResolveItemPidl(item);
    if (!pidl) return false;

    HBITMAP hBmp = nullptr;
    ComPtr<IShellItemImageFactory> factory;
    if (SUCCEEDED(SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&factory))) && factory) {
        SIZE sz{ pixelSize, pixelSize };
        // Use SIIGBF_ICONONLY for documents/PDF/PPTX/folders/apps so Windows never loads heavy
        // 60-80MB third-party WPS/Adobe/Office thumbnail handler DLLs into DeskGrid's lightweight process!
        // Keep real thumbnails for lightweight image formats (png/jpg/webp/bmp/gif).
        const SIIGBF flags = IsLightweightImageFile(item.filePath)
            ? (SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK)
            : (SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK);
        HRESULT hr = factory->GetImage(sz, flags, &hBmp);
        if (FAILED(hr) || !hBmp) {
            hr = factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hBmp);
        }
    }

    // Fallback via SHGetFileInfo + IImageList (handles rare broken shortcuts cleanly)
    HICON hFallbackIcon = nullptr;
    if (!hBmp) {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &sfi, sizeof(sfi), SHGFI_PIDL | SHGFI_ICON | SHGFI_LARGEICON)) {
            hFallbackIcon = sfi.hIcon;
        }
    }
    ILFree(pidl);

    if (!hBmp && hFallbackIcon) {
        // Draw HICON into a 32bpp DIB section
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = pixelSize;
        bi.bmiHeader.biHeight = -pixelSize;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HDC hdc = GetDC(nullptr);
        hBmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (hBmp && bits) {
            memset(bits, 0, static_cast<size_t>(pixelSize * pixelSize * 4));
            HDC memDc = CreateCompatibleDC(hdc);
            HGDIOBJ old = SelectObject(memDc, hBmp);
            DrawIconEx(memDc, 0, 0, hFallbackIcon, pixelSize, pixelSize, 0, nullptr, DI_NORMAL);
            SelectObject(memDc, old);
            DeleteDC(memDc);
        }
        ReleaseDC(nullptr, hdc);
        DestroyIcon(hFallbackIcon);
    }

    if (!hBmp) return false;
    return ConvertHBitmapToPbgra(hBmp, out);
}

bool IconCache::DecodeRunningAppIconToPbgra(
    const std::wstring& exePath,
    const std::wstring& aumid,
    HWND sampleHwnd,
    int pixelSize,
    DecodedBitmap& out)
{
    HBITMAP hBmp = nullptr;
    auto tryShellParsingName = [&](const std::wstring& parseName) {
        if (parseName.empty() || hBmp) return;
        ComPtr<IShellItemImageFactory> factory;
        if (SUCCEEDED(SHCreateItemFromParsingName(parseName.c_str(), nullptr, IID_PPV_ARGS(&factory))) && factory) {
            SIZE sz{ pixelSize, pixelSize };
            factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hBmp);
        }
    };

    // 1. Packaged / UWP app high-res icon via shell:AppsFolder\<AUMID>
    if (!aumid.empty()) {
        tryShellParsingName(L"shell:AppsFolder\\" + aumid);
    }

    // 2. Standard Win32 executable crisp multi-res icon (skip exe-first only for generic script/JVM hosts)
    bool preferWindowIcon = false;
    if (!exePath.empty()) {
        auto slash = exePath.find_last_of(L"\\/");
        std::wstring fname = (slash != std::wstring::npos) ? exePath.substr(slash + 1) : exePath;
        preferWindowIcon = (_wcsicmp(fname.c_str(), L"javaw.exe") == 0
            || _wcsicmp(fname.c_str(), L"java.exe") == 0
            || _wcsicmp(fname.c_str(), L"python.exe") == 0
            || _wcsicmp(fname.c_str(), L"pythonw.exe") == 0);
        if (!preferWindowIcon) {
            tryShellParsingName(exePath);
        }
    }

    // 3. Window HICON fallback (does NOT own the returned shared HICON handle)
    auto renderSharedHicon = [&](HICON hIcon) {
        if (!hIcon || hBmp) return;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = pixelSize;
        bi.bmiHeader.biHeight = -pixelSize;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HDC hdc = GetDC(nullptr);
        hBmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (hBmp && bits) {
            memset(bits, 0, static_cast<size_t>(pixelSize * pixelSize * 4));
            HDC memDc = CreateCompatibleDC(hdc);
            HGDIOBJ old = SelectObject(memDc, hBmp);
            DrawIconEx(memDc, 0, 0, hIcon, pixelSize, pixelSize, 0, nullptr, DI_NORMAL);
            SelectObject(memDc, old);
            DeleteDC(memDc);
        }
        ReleaseDC(nullptr, hdc);
    };

    if (!hBmp && sampleHwnd && IsWindow(sampleHwnd)) {
        DWORD_PTR res = 0;
        HICON hIcon = nullptr;
        if (SendMessageTimeoutW(sampleHwnd, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 60, &res) && res) {
            hIcon = reinterpret_cast<HICON>(res);
        }
        if (!hIcon) {
            hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(sampleHwnd, GCLP_HICON));
        }
        if (!hIcon && SendMessageTimeoutW(sampleHwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 60, &res) && res) {
            hIcon = reinterpret_cast<HICON>(res);
        }
        if (!hIcon) {
            hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(sampleHwnd, GCLP_HICONSM));
        }
        renderSharedHicon(hIcon);
    }

    // 4. Last fallback for generic hosts if window had no HICON
    if (!hBmp && preferWindowIcon) {
        tryShellParsingName(exePath);
    }

    if (!hBmp) return false;
    return ConvertHBitmapToPbgra(hBmp, out);
}

bool IconCache::ConvertHBitmapToPbgra(HBITMAP hBmp, DecodedBitmap& out) {
    if (!hBmp) return false;

    BITMAP bm{};
    if (!GetObjectW(hBmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        DeleteObject(hBmp);
        return false;
    }

    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    std::vector<uint8_t> pixels(static_cast<size_t>(w * h * 4), 0);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC hdc = GetDC(nullptr);
    int lines = GetDIBits(hdc, hBmp, 0, static_cast<UINT>(h), pixels.data(), &bmi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);
    DeleteObject(hBmp);

    if (lines <= 0) return false;

    // Detect whether alpha channel is populated and whether pixels are straight vs already premultiplied.
    bool hasNonZeroAlpha = false;
    bool exceedsAlpha = false;
    const size_t pixelCount = static_cast<size_t>(w * h);
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint8_t b = pixels[i * 4 + 0];
        const uint8_t g = pixels[i * 4 + 1];
        const uint8_t r = pixels[i * 4 + 2];
        const uint8_t a = pixels[i * 4 + 3];
        if (a != 0) hasNonZeroAlpha = true;
        if (r > a || g > a || b > a) exceedsAlpha = true;
    }

    if (!hasNonZeroAlpha) {
        // Legacy opaque thumbnail/bitmap with zeroed alpha byte -> mark opaque
        for (size_t i = 0; i < pixelCount; ++i) {
            pixels[i * 4 + 3] = 255;
        }
    } else if (exceedsAlpha) {
        // Straight BGRA -> premultiply for Direct2D D2D1_ALPHA_MODE_PREMULTIPLIED
        for (size_t i = 0; i < pixelCount; ++i) {
            const uint32_t a = pixels[i * 4 + 3];
            pixels[i * 4 + 0] = static_cast<uint8_t>((pixels[i * 4 + 0] * a + 127) / 255);
            pixels[i * 4 + 1] = static_cast<uint8_t>((pixels[i * 4 + 1] * a + 127) / 255);
            pixels[i * 4 + 2] = static_cast<uint8_t>((pixels[i * 4 + 2] * a + 127) / 255);
        }
    }

    out.width = w;
    out.height = h;
    out.pbgraPixels = std::move(pixels);
    return true;
}

} // namespace deskgrid::shell
