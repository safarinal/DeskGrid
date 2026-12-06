#pragma once

#include <windows.h>
#include <shlobj.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "util/JsonLite.h"

namespace deskgrid::shell {

// Universal representation of ANY object that can live on the Windows Desktop:
// - Real files, folders, .lnk shortcuts, .url internet shortcuts
// - Virtual Shell Namespace objects (This PC, Recycle Bin, Control Panel, Network, User Folder)
// - UWP / Microsoft Store applications (shell:AppsFolder PIDLs)
struct GridItem {
    uint64_t runtimeId = 0;
    std::wstring displayName;          // Clean display label (matches Desktop naming)
    std::wstring filePath;             // Real filesystem path if file-backed (vault path if vaulted)
    std::string pidlBase64;            // Serialized absolute PIDL (universal fallback & virtual object key)
    std::wstring originalDesktopPath;  // Original Desktop path if vaulted (for 1-click restore)
    bool isVaulted = false;            // True if moved from User Desktop into window vault
    bool isVirtual = false;            // True if non-filesystem Shell object (This PC / Recycle Bin / UWP)

    std::string CacheKey() const {
        if (!filePath.empty()) {
            // Include path length & content so moved/renamed items refresh icons automatically
            return "P:" + std::string(reinterpret_cast<const char*>(filePath.data()), filePath.size() * sizeof(wchar_t));
        }
        return "I:" + pidlBase64;
    }

    deskgrid::json::Value ToJson() const;
    static std::optional<GridItem> FromJson(const deskgrid::json::Value& v);
};

// Serialization helpers for Windows PIDLs
std::string SerializePidlToBase64(LPCITEMIDLIST pidl);
PIDLIST_ABSOLUTE DeserializePidlFromBase64(const std::string& b64);

// Resolve a GridItem into a live absolute PIDL (caller frees with ILFree).
PIDLIST_ABSOLUTE ResolveItemPidl(const GridItem& item);

// Construct a GridItem from any absolute PIDL (handles User/Public Desktop vaulting vs non-Desktop reference vs virtual PIDL).
// STRICT SINGLE-OCCURRENCE RULE: if allowVaultDesktopMove == true and the item resides on User Desktop or Public Desktop
// but cannot be moved off Desktop (e.g. UAC cancelled or locked), returns std::nullopt instead of creating a duplicate clone!
std::optional<GridItem> CreateItemFromPidl(
    LPCITEMIDLIST pidl,
    const std::wstring& vaultDir,
    bool allowVaultDesktopMove,
    HWND ownerHwnd = nullptr);

// Construct a GridItem from a filesystem path.
std::optional<GridItem> CreateItemFromPath(
    const std::wstring& path,
    const std::wstring& vaultDir,
    bool allowVaultDesktopMove,
    HWND ownerHwnd = nullptr);

// Batch-move multiple Public Desktop items in ONE single IFileOperation (at most 1 UAC prompt for all items!).
// Only returns items that truly left C:\Users\Public\Desktop (never creates duplicates).
std::vector<GridItem> BatchVaultPublicDesktopItems(
    HWND ownerHwnd,
    const std::vector<std::wstring>& publicDesktopPaths,
    const std::wstring& vaultDir);

// Construct a .url shortcut file in vaultDir from a browser dragged URL.
std::optional<GridItem> CreateItemFromUrl(
    const std::wstring& url,
    const std::wstring& titleHint,
    const std::wstring& vaultDir);

// Move a vaulted item between two window vault folders (for cross-window transfer).
bool MoveVaultedItemToFolder(GridItem& item, const std::wstring& destVaultDir);

// Launch any item (files, folders, .lnk, .url, UWP apps, This PC, Recycle Bin, Control Panel).
bool LaunchGridItem(HWND hwnd, const GridItem& item);

// Restore a vaulted item back to %USERPROFILE%\Desktop.
bool RestoreItemToDesktop(GridItem& item);

// Delete item: if vaulted -> send to Recycle Bin (undoable); if reference/virtual -> remove from grid only.
bool DeleteOrRemoveItem(HWND hwnd, const GridItem& item);

// Permanently delete a vaulted file/folder with zero backup copy (does NOT go to Recycle Bin).
// Caller must verify path is inside the window vault directory and move succeeded!
bool PermanentlyDeleteVaultPath(const std::wstring& vaultFilePath);

// Rename item (renames vaulted file on disk via IFileOperation; updates display label for refs/virtuals).
bool RenameGridItem(HWND hwnd, GridItem& item, const std::wstring& newDisplayName);

// Open parent folder & select item in Windows File Explorer.
bool OpenItemLocation(const GridItem& item);

// Result of invoking the native Windows Shell right-click context menu.
enum class ContextMenuOutcome {
    None,
    ShellCommandExecuted,
    RequestRestoreToDesktop,
    RequestRemoveFromGrid,
    RequestRenameInline,
    RequestOpenLocation,
};

// Display the authentic Windows Shell IContextMenu (with 7-Zip, Open With, Properties, Empty Recycle Bin, etc.)
// augmented with DeskGrid quick actions.
ContextMenuOutcome ShowItemShellContextMenu(HWND hwnd, POINT screenPt, const GridItem& item);

// Drop files onto a target Shell item inside the grid (e.g. dropping a file onto Recycle Bin or a Folder/App).
bool DropDataObjectOntoItem(const GridItem& targetItem, IDataObject* dataObj, DWORD keyState, POINTL pt);

} // namespace deskgrid::shell
