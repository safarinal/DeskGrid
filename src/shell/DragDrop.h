#pragma once

#include <windows.h>
#include <oleidl.h>
#include <shlobj.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "shell/ShellItemModel.h"

namespace deskgrid::shell {

// Custom clipboard payload identifying an internal drag originating from a DeskGrid 4x4 window.
struct InternalDragPayload {
    HWND sourceHwnd = nullptr;
    uint64_t itemRuntimeId = 0;
    int sourceIndex = -1;
};

CLIPFORMAT GetDeskGridDragFormat();

// Extracted items dropped onto a GridWindow from Explorer, Desktop, Browser, or another GridWindow.
struct DroppedContent {
    bool isInternal = false;
    InternalDragPayload internal{};
    std::vector<PIDLIST_ABSOLUTE> pidls; // Caller owns & must ILFree each!
    std::vector<std::wstring> filePaths;
    std::wstring url;
    std::wstring urlTitle;

    ~DroppedContent() {
        for (auto* p : pidls) {
            if (p) ILFree(p);
        }
    }
    DroppedContent() = default;
    DroppedContent(const DroppedContent&) = delete;
    DroppedContent& operator=(const DroppedContent&) = delete;
    DroppedContent(DroppedContent&& o) noexcept
        : isInternal(o.isInternal), internal(o.internal), pidls(std::move(o.pidls)),
          filePaths(std::move(o.filePaths)), url(std::move(o.url)), urlTitle(std::move(o.urlTitle)) {
        o.pidls.clear();
    }
};

// Callback interface implemented by GridWindow to react smoothly to OLE drag events.
class IDropTargetHost {
public:
    virtual ~IDropTargetHost() = default;
    virtual void OnOleDragEnter(POINT clientPt, bool isInternal, bool isSameWindow, int incomingCount, DWORD keyState) = 0;
    virtual void OnOleDragOver(POINT clientPt, bool isInternal, DWORD keyState, DWORD& outEffect) = 0;
    virtual void OnOleDragLeave() = 0;
    virtual bool OnOleDrop(POINT clientPt, DroppedContent&& content, IDataObject* rawDataObj, DWORD keyState, DWORD& outEffect) = 0;
};

// COM IDropTarget attached to each GridWindow via RegisterDragDrop().
class GridDropTarget final : public IDropTarget {
public:
    GridDropTarget(HWND hwnd, IDropTargetHost* host);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* pDataObj, DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override;
    HRESULT STDMETHODCALLTYPE DragOver(DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override;
    HRESULT STDMETHODCALLTYPE DragLeave() override;
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pDataObj, DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override;

private:
    static bool CanAcceptDataObject(IDataObject* pDataObj, HWND targetHwnd, bool& outIsInternal, bool& outIsSameWindow, int& outCount);
    static DroppedContent ExtractDataObject(IDataObject* pDataObj);
    POINT ScreenToClientPt(POINTL pt) const;

    LONG refCount_ = 1;
    HWND hwnd_ = nullptr;
    IDropTargetHost* host_ = nullptr;
    bool accepted_ = false;
    bool isInternal_ = false;
};

struct DragOutResult {
    HRESULT hr = E_FAIL;               // DRAGDROP_S_DROP vs DRAGDROP_S_CANCEL
    DWORD finalEffect = DROPEFFECT_NONE;
    DWORD performedEffect = DROPEFFECT_NONE;
    DWORD logicalPerformedEffect = DROPEFFECT_NONE;
    bool handledInternally = false;
    bool droppedOnDesktop = false;
};

// Starts an authentic Windows Shell OLE drag-out operation from a GridWindow item.
// Advertises CFSTR_PREFERREDDROPEFFECT = DROPEFFECT_MOVE for vaulted items so cross-volume drags
// (E:\vault -> C:\Users\...\Desktop) execute a true MOVE with zero leftover backup copies!
DragOutResult BeginGridItemDragOut(
    HWND sourceHwnd,
    const GridItem& item,
    int sourceIndex);

// Returns true if screenPt lies over the Windows Desktop (SysListView32 / SHELLDLL_DefView / Progman / WorkerW).
bool IsPointOverWindowsDesktop(POINT screenPt);

} // namespace deskgrid::shell
