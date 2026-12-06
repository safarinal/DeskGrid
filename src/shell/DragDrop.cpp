#include "shell/DragDrop.h"
#include "util/WinUtil.h"

#include <shlwapi.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

namespace deskgrid::shell {

using Microsoft::WRL::ComPtr;

namespace {

CLIPFORMAT GetShellIdListFormat() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST));
    return cf;
}

CLIPFORMAT GetUrlWFormat() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"UniformResourceLocatorW"));
    return cf;
}

CLIPFORMAT GetUrlAFormat() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"UniformResourceLocator"));
    return cf;
}

CLIPFORMAT GetPreferredDropEffectFormat() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    return cf;
}

CLIPFORMAT GetPerformedDropEffectFormat() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PERFORMEDDROPEFFECT));
    return cf;
}

CLIPFORMAT GetLogicalPerformedDropEffectFormat() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_LOGICALPERFORMEDDROPEFFECT));
    return cf;
}

bool ReadDwordFromStgMedium(const STGMEDIUM* pMed, DWORD& outVal) {
    if (!pMed || !(pMed->tymed & TYMED_HGLOBAL) || !pMed->hGlobal) return false;
    void* ptr = GlobalLock(pMed->hGlobal);
    if (!ptr) return false;
    memcpy(&outVal, ptr, sizeof(DWORD));
    GlobalUnlock(pMed->hGlobal);
    return true;
}

HRESULT WriteDwordToStgMedium(DWORD val, STGMEDIUM* pMed) {
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!h) return E_OUTOFMEMORY;
    void* ptr = GlobalLock(h);
    if (!ptr) {
        GlobalFree(h);
        return E_OUTOFMEMORY;
    }
    memcpy(ptr, &val, sizeof(DWORD));
    GlobalUnlock(h);
    pMed->tymed = TYMED_HGLOBAL;
    pMed->hGlobal = h;
    pMed->pUnkForRelease = nullptr;
    return S_OK;
}

bool LooksLikeHttpUrl(const std::wstring& s) {
    return s.rfind(L"http://", 0) == 0 || s.rfind(L"https://", 0) == 0;
}

// Thin COM wrapper over the native Shell IDataObject that:
// 1) Exposes CF_DESKGRID_ITEM for internal same-window / cross-window transfers
// 2) Advertises CFSTR_PREFERREDDROPEFFECT = DROPEFFECT_MOVE for vaulted items so Windows Explorer
//    performs a true MOVE even across drives (E:\vault -> C:\Desktop) instead of leaving copies!
// 3) Tracks CFSTR_PERFORMEDDROPEFFECT / CFSTR_LOGICALPERFORMEDDROPEFFECT for Explorer Optimized Move!
class HybridDataObject final : public IDataObject {
public:
    HybridDataObject(ComPtr<IDataObject> inner, const InternalDragPayload& payload, bool preferMove)
        : inner_(std::move(inner)), payload_(payload), preferMove_(preferMove) {}

    DWORD PerformedEffect() const { return performedEffect_; }
    DWORD LogicalPerformedEffect() const { return logicalPerformedEffect_; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refCount_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(InterlockedDecrement(&refCount_));
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* pFmt, STGMEDIUM* pMed) override {
        if (!pFmt || !pMed) return E_INVALIDARG;
        if (pFmt->cfFormat == GetDeskGridDragFormat() && (pFmt->tymed & TYMED_HGLOBAL)) {
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(InternalDragPayload));
            if (!h) return E_OUTOFMEMORY;
            void* ptr = GlobalLock(h);
            if (!ptr) {
                GlobalFree(h);
                return E_OUTOFMEMORY;
            }
            memcpy(ptr, &payload_, sizeof(InternalDragPayload));
            GlobalUnlock(h);
            pMed->tymed = TYMED_HGLOBAL;
            pMed->hGlobal = h;
            pMed->pUnkForRelease = nullptr;
            return S_OK;
        }
        if (preferMove_ && pFmt->cfFormat == GetPreferredDropEffectFormat() && (pFmt->tymed & TYMED_HGLOBAL)) {
            return WriteDwordToStgMedium(DROPEFFECT_MOVE, pMed);
        }
        if (pFmt->cfFormat == GetPerformedDropEffectFormat() && (pFmt->tymed & TYMED_HGLOBAL) && performedEffect_ != DROPEFFECT_NONE) {
            return WriteDwordToStgMedium(performedEffect_, pMed);
        }
        if (pFmt->cfFormat == GetLogicalPerformedDropEffectFormat() && (pFmt->tymed & TYMED_HGLOBAL) && logicalPerformedEffect_ != DROPEFFECT_NONE) {
            return WriteDwordToStgMedium(logicalPerformedEffect_, pMed);
        }
        return inner_ ? inner_->GetData(pFmt, pMed) : DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC* pFmt, STGMEDIUM* pMed) override {
        return inner_ ? inner_->GetDataHere(pFmt, pMed) : E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* pFmt) override {
        if (!pFmt) return E_INVALIDARG;
        if (pFmt->cfFormat == GetDeskGridDragFormat() && (pFmt->tymed & TYMED_HGLOBAL)) {
            return S_OK;
        }
        if (preferMove_ && pFmt->cfFormat == GetPreferredDropEffectFormat() && (pFmt->tymed & TYMED_HGLOBAL)) {
            return S_OK;
        }
        if (pFmt->cfFormat == GetPerformedDropEffectFormat() && (pFmt->tymed & TYMED_HGLOBAL) && performedEffect_ != DROPEFFECT_NONE) {
            return S_OK;
        }
        if (pFmt->cfFormat == GetLogicalPerformedDropEffectFormat() && (pFmt->tymed & TYMED_HGLOBAL) && logicalPerformedEffect_ != DROPEFFECT_NONE) {
            return S_OK;
        }
        return inner_ ? inner_->QueryGetData(pFmt) : DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* in, FORMATETC* out) override {
        return inner_ ? inner_->GetCanonicalFormatEtc(in, out) : DATA_S_SAMEFORMATETC;
    }

    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* pFmt, STGMEDIUM* pMed, BOOL fRelease) override {
        if (pFmt && pMed) {
            DWORD val = DROPEFFECT_NONE;
            if (pFmt->cfFormat == GetPerformedDropEffectFormat() && ReadDwordFromStgMedium(pMed, val)) {
                performedEffect_ = val;
            } else if (pFmt->cfFormat == GetLogicalPerformedDropEffectFormat() && ReadDwordFromStgMedium(pMed, val)) {
                logicalPerformedEffect_ = val;
            }
        }
        if (inner_) {
            HRESULT hr = inner_->SetData(pFmt, pMed, fRelease);
            if (SUCCEEDED(hr)) return hr;
        }
        if (fRelease && pMed) {
            ReleaseStgMedium(pMed);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dwDir, IEnumFORMATETC** ppEnum) override {
        return inner_ ? inner_->EnumFormatEtc(dwDir, ppEnum) : E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC* pFmt, DWORD advf, IAdviseSink* pSink, DWORD* pdwConn) override {
        return inner_ ? inner_->DAdvise(pFmt, advf, pSink, pdwConn) : OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD dwConn) override {
        return inner_ ? inner_->DUnadvise(dwConn) : OLE_E_ADVISENOTSUPPORTED;
    }

    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA** ppEnum) override {
        return inner_ ? inner_->EnumDAdvise(ppEnum) : OLE_E_ADVISENOTSUPPORTED;
    }

private:
    LONG refCount_ = 1;
    ComPtr<IDataObject> inner_;
    InternalDragPayload payload_{};
    bool preferMove_ = false;
    DWORD performedEffect_ = DROPEFFECT_NONE;
    DWORD logicalPerformedEffect_ = DROPEFFECT_NONE;
};

class SimpleDropSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refCount_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(InterlockedDecrement(&refCount_));
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState) override {
        if (fEscapePressed) return DRAGDROP_S_CANCEL;
        if (!(grfKeyState & MK_LBUTTON)) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override {
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }

private:
    LONG refCount_ = 1;
};

static bool g_lastDragHandledInternally = false;

} // namespace

CLIPFORMAT GetDeskGridDragFormat() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"DeskGrid.InternalItem.v1"));
    return cf;
}

GridDropTarget::GridDropTarget(HWND hwnd, IDropTargetHost* host)
    : hwnd_(hwnd), host_(host) {}

HRESULT STDMETHODCALLTYPE GridDropTarget::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
        *ppv = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE GridDropTarget::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&refCount_));
}

ULONG STDMETHODCALLTYPE GridDropTarget::Release() {
    ULONG r = static_cast<ULONG>(InterlockedDecrement(&refCount_));
    if (r == 0) delete this;
    return r;
}

POINT GridDropTarget::ScreenToClientPt(POINTL pt) const {
    POINT p{ pt.x, pt.y };
    if (hwnd_) {
        ScreenToClient(hwnd_, &p);
    }
    return p;
}

bool GridDropTarget::CanAcceptDataObject(IDataObject* pDataObj, HWND targetHwnd, bool& outIsInternal, bool& outIsSameWindow, int& outCount) {
    outIsInternal = false;
    outIsSameWindow = false;
    outCount = 1;
    if (!pDataObj) return false;

    FORMATETC fmtInternal{ GetDeskGridDragFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (pDataObj->QueryGetData(&fmtInternal) == S_OK) {
        outIsInternal = true;
        outCount = 1;
        STGMEDIUM med{};
        if (SUCCEEDED(pDataObj->GetData(&fmtInternal, &med))) {
            if (auto* p = static_cast<const InternalDragPayload*>(GlobalLock(med.hGlobal))) {
                outIsSameWindow = (p->sourceHwnd == targetHwnd);
                GlobalUnlock(med.hGlobal);
            }
            ReleaseStgMedium(&med);
        }
        return true;
    }

    FORMATETC fmtCida{ GetShellIdListFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (pDataObj->QueryGetData(&fmtCida) == S_OK) {
        STGMEDIUM med{};
        if (SUCCEEDED(pDataObj->GetData(&fmtCida, &med))) {
            if (auto* cida = static_cast<CIDA*>(GlobalLock(med.hGlobal))) {
                outCount = std::max(1, static_cast<int>(cida->cidl));
                GlobalUnlock(med.hGlobal);
            }
            ReleaseStgMedium(&med);
        }
        return true;
    }

    FORMATETC fmtDrop{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (pDataObj->QueryGetData(&fmtDrop) == S_OK) {
        STGMEDIUM med{};
        if (SUCCEEDED(pDataObj->GetData(&fmtDrop, &med))) {
            UINT n = DragQueryFileW(static_cast<HDROP>(med.hGlobal), 0xFFFFFFFF, nullptr, 0);
            outCount = std::max(1, static_cast<int>(n));
            ReleaseStgMedium(&med);
        }
        return true;
    }

    FORMATETC fmtUrlW{ GetUrlWFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (pDataObj->QueryGetData(&fmtUrlW) == S_OK) {
        return true;
    }

    FORMATETC fmtUrlA{ GetUrlAFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (pDataObj->QueryGetData(&fmtUrlA) == S_OK) {
        return true;
    }

    return false;
}

DroppedContent GridDropTarget::ExtractDataObject(IDataObject* pDataObj) {
    DroppedContent out;
    if (!pDataObj) return out;

    // 1. Check internal DeskGrid transfer first
    FORMATETC fmtInternal{ GetDeskGridDragFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM med{};
    if (SUCCEEDED(pDataObj->GetData(&fmtInternal, &med))) {
        if (void* ptr = GlobalLock(med.hGlobal)) {
            memcpy(&out.internal, ptr, sizeof(InternalDragPayload));
            out.isInternal = true;
            GlobalUnlock(med.hGlobal);
        }
        ReleaseStgMedium(&med);
        if (out.isInternal) return out;
    }

    // 2. Prefer CFSTR_SHELLIDLIST (supports ALL Desktop items including This PC, Recycle Bin, Control Panel, UWP apps, AND real files!)
    FORMATETC fmtCida{ GetShellIdListFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (SUCCEEDED(pDataObj->GetData(&fmtCida, &med))) {
        if (auto* cida = static_cast<CIDA*>(GlobalLock(med.hGlobal))) {
            auto* base = reinterpret_cast<const uint8_t*>(cida);
            auto* parentPidl = reinterpret_cast<LPCITEMIDLIST>(base + cida->aoffset[0]);
            for (UINT i = 0; i < cida->cidl; ++i) {
                auto* childPidl = reinterpret_cast<LPCITEMIDLIST>(base + cida->aoffset[i + 1]);
                PIDLIST_ABSOLUTE full = ILCombine(parentPidl, childPidl);
                if (full) {
                    out.pidls.push_back(full);
                }
            }
            GlobalUnlock(med.hGlobal);
        }
        ReleaseStgMedium(&med);
        if (!out.pidls.empty()) return out;
    }

    // 3. Fallback: CF_HDROP (standard filesystem paths)
    FORMATETC fmtDrop{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (SUCCEEDED(pDataObj->GetData(&fmtDrop, &med))) {
        HDROP hDrop = static_cast<HDROP>(med.hGlobal);
        UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
            if (len > 0) {
                std::wstring path(len, L'\0');
                DragQueryFileW(hDrop, i, path.data(), len + 1);
                out.filePaths.push_back(std::move(path));
            }
        }
        ReleaseStgMedium(&med);
        if (!out.filePaths.empty()) return out;
    }

    // 4. Browser dragged URL (UniformResourceLocatorW / A)
    FORMATETC fmtUrlW{ GetUrlWFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (SUCCEEDED(pDataObj->GetData(&fmtUrlW, &med))) {
        if (auto* ptr = static_cast<const wchar_t*>(GlobalLock(med.hGlobal))) {
            std::wstring u(ptr);
            if (LooksLikeHttpUrl(u)) out.url = std::move(u);
            GlobalUnlock(med.hGlobal);
        }
        ReleaseStgMedium(&med);
    } else {
        FORMATETC fmtUrlA{ GetUrlAFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        if (SUCCEEDED(pDataObj->GetData(&fmtUrlA, &med))) {
            if (auto* ptr = static_cast<const char*>(GlobalLock(med.hGlobal))) {
                std::wstring u = util::Utf8ToWide(ptr);
                if (LooksLikeHttpUrl(u)) out.url = std::move(u);
                GlobalUnlock(med.hGlobal);
            }
            ReleaseStgMedium(&med);
        }
    }

    return out;
}

HRESULT STDMETHODCALLTYPE GridDropTarget::DragEnter(IDataObject* pDataObj, DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) {
    if (!pdwEffect) return E_INVALIDARG;
    int incomingCount = 1;
    bool isSameWindow = false;
    accepted_ = CanAcceptDataObject(pDataObj, hwnd_, isInternal_, isSameWindow, incomingCount);
    if (!accepted_) {
        *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }

    POINT cpt = ScreenToClientPt(pt);
    if (host_) {
        host_->OnOleDragEnter(cpt, isInternal_, isSameWindow, incomingCount, grfKeyState);
        DWORD eff = DROPEFFECT_MOVE;
        host_->OnOleDragOver(cpt, isInternal_, grfKeyState, eff);
        *pdwEffect = eff;
    } else {
        *pdwEffect = DROPEFFECT_COPY;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE GridDropTarget::DragOver(DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) {
    if (!pdwEffect) return E_INVALIDARG;
    if (!accepted_) {
        *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }
    POINT cpt = ScreenToClientPt(pt);
    DWORD eff = isInternal_ ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
    if (host_) {
        host_->OnOleDragOver(cpt, isInternal_, grfKeyState, eff);
    }
    *pdwEffect = eff;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE GridDropTarget::DragLeave() {
    accepted_ = false;
    isInternal_ = false;
    if (host_) {
        host_->OnOleDragLeave();
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE GridDropTarget::Drop(IDataObject* pDataObj, DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) {
    if (!pdwEffect) return E_INVALIDARG;
    if (!accepted_ || !host_) {
        *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }

    DroppedContent content = ExtractDataObject(pDataObj);
    const bool wasInternal = content.isInternal;
    POINT cpt = ScreenToClientPt(pt);
    DWORD eff = wasInternal ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
    bool ok = host_->OnOleDrop(cpt, std::move(content), pDataObj, grfKeyState, eff);
    if (ok && wasInternal) {
        g_lastDragHandledInternally = true;
    }
    *pdwEffect = ok ? eff : DROPEFFECT_NONE;
    accepted_ = false;
    isInternal_ = false;
    return S_OK;
}

bool IsPointOverWindowsDesktop(POINT screenPt) {
    HWND h = WindowFromPoint(screenPt);
    while (h) {
        wchar_t cls[64]{};
        if (GetClassNameW(h, cls, static_cast<int>(std::size(cls))) > 0) {
            if (wcscmp(cls, L"SHELLDLL_DefView") == 0 || wcscmp(cls, L"Progman") == 0) {
                return true;
            }
            if (wcscmp(cls, L"WorkerW") == 0 && FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
                return true;
            }
            if (wcscmp(cls, L"SysListView32") == 0) {
                HWND parent = GetParent(h);
                if (parent) {
                    wchar_t pcls[64]{};
                    if (GetClassNameW(parent, pcls, static_cast<int>(std::size(pcls))) > 0 &&
                        wcscmp(pcls, L"SHELLDLL_DefView") == 0) {
                        return true;
                    }
                }
            }
        }
        h = GetParent(h);
    }
    return false;
}

DragOutResult BeginGridItemDragOut(
    HWND sourceHwnd,
    const GridItem& item,
    int sourceIndex)
{
    DragOutResult result{};
    g_lastDragHandledInternally = false;

    ComPtr<IDataObject> shellDataObj;
    PIDLIST_ABSOLUTE pidl = ResolveItemPidl(item);
    if (pidl) {
        ComPtr<IShellFolder> parentFolder;
        PCUITEMID_CHILD childPidl = nullptr;
        if (SUCCEEDED(SHBindToParent(pidl, IID_PPV_ARGS(&parentFolder), &childPidl)) && parentFolder && childPidl) {
            parentFolder->GetUIObjectOf(
                sourceHwnd,
                1,
                &childPidl,
                IID_IDataObject,
                nullptr,
                reinterpret_cast<void**>(shellDataObj.ReleaseAndGetAddressOf()));
        }
        ILFree(pidl);
    }

    // Also pre-populate CFSTR_PREFERREDDROPEFFECT = DROPEFFECT_MOVE on inner shellDataObj so any
    // Shell target querying inner_ directly also honors MOVE across drives (E:\vault -> C:\Desktop)!
    if (item.isVaulted && shellDataObj) {
        FORMATETC fmtPref{ GetPreferredDropEffectFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medPref{};
        if (SUCCEEDED(WriteDwordToStgMedium(DROPEFFECT_MOVE, &medPref))) {
            if (FAILED(shellDataObj->SetData(&fmtPref, &medPref, TRUE))) {
                ReleaseStgMedium(&medPref);
            }
        }
    }

    InternalDragPayload payload{ sourceHwnd, item.runtimeId, sourceIndex };
    auto* rawHybrid = new HybridDataObject(shellDataObj, payload, item.isVaulted);
    ComPtr<IDataObject> hybridObj;
    hybridObj.Attach(rawHybrid);

    ComPtr<IDropSource> dropSource;
    dropSource.Attach(new SimpleDropSource());

    DWORD allowedEffects = DROPEFFECT_MOVE | DROPEFFECT_COPY | DROPEFFECT_LINK;
    DWORD finalEffect = DROPEFFECT_NONE;
    result.hr = DoDragDrop(hybridObj.Get(), dropSource.Get(), allowedEffects, &finalEffect);
    result.finalEffect = finalEffect;
    result.performedEffect = rawHybrid->PerformedEffect();
    result.logicalPerformedEffect = rawHybrid->LogicalPerformedEffect();
    result.handledInternally = g_lastDragHandledInternally;

    POINT endPt{};
    if (GetCursorPos(&endPt)) {
        result.droppedOnDesktop = IsPointOverWindowsDesktop(endPt);
    }
    return result;
}

} // namespace deskgrid::shell
