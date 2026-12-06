#include "shell/ShellItemModel.h"
#include "util/WinUtil.h"

#include <ole2.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {

int g_failed = 0;

void Expect(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++g_failed;
    } else {
        std::cout << "[PASS] " << msg << "\n";
    }
}

void WriteText(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary);
    ofs << content;
}

std::string ReadText(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

} // namespace

int main() {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    std::cout << "[INFO] Starting test_storage...\n";
    if (FAILED(OleInitialize(nullptr))) {
        std::cerr << "OleInitialize failed\n";
        return 1;
    }

    const fs::path root = L"E:\\tmp\\deskgrid_storage_test";
    std::error_code ec;
    fs::remove_all(root, ec);

    const fs::path srcDir = root / L"src_vault";
    const fs::path dstDir = root / L"dst_vault";
    fs::create_directories(srcDir, ec);
    fs::create_directories(dstDir, ec);

    // 1. Multi-level non-empty folder containing nested subfolders & PDF/PPTX/TXT files
    const fs::path nestedFolder = srcDir / L"研究生资料.v1";
    WriteText(nestedFolder / L"周报汇总" / L"第五期汇报.pdf", "PDF_BYTES_12345");
    WriteText(nestedFolder / L"课件" / L"汇报.pptx", "PPTX_BYTES_67890");
    WriteText(nestedFolder / L"说明.txt", "UTF8_TEXT");

    {
        auto itemOpt = deskgrid::shell::CreateItemFromPath(nestedFolder.wstring(), L"", false);
        Expect(itemOpt.has_value(), "CreateItemFromPath succeeds on nested folder");
        if (itemOpt) {
            auto item = std::move(*itemOpt);
            item.isVaulted = true;
            Expect(fs::is_directory(item.filePath, ec), "Initial item is a directory");

            bool moved = deskgrid::shell::MoveVaultedItemToFolder(item, dstDir.wstring());
            Expect(moved, "MoveVaultedItemToFolder succeeds on nested non-empty folder");
            Expect(fs::exists(item.filePath, ec), "Moved folder exists at reported filePath");
            Expect(fs::is_directory(item.filePath, ec), "Moved folder MUST remain a directory (NOT inner child file!)");
            Expect(fs::path(item.filePath).filename() == L"研究生资料.v1", "Moved folder preserves exact folder name");
            Expect(!fs::exists(nestedFolder, ec), "Source folder removed (zero backup copy left)");
            Expect(ReadText(fs::path(item.filePath) / L"周报汇总" / L"第五期汇报.pdf") == "PDF_BYTES_12345",
                   "Nested .pdf inside moved folder preserves exact format & bytes");
            Expect(ReadText(fs::path(item.filePath) / L"课件" / L"汇报.pptx") == "PPTX_BYTES_67890",
                   "Nested .pptx inside moved folder preserves exact format & bytes");

            // Rename folder (must keep folder type and NOT mangle dot-containing folder names)
            bool renamed = deskgrid::shell::RenameGridItem(nullptr, item, L"研究生资料.v2");
            Expect(renamed, "RenameGridItem succeeds on folder with dot in name");
            Expect(fs::is_directory(item.filePath, ec), "Renamed folder remains a directory");
            Expect(fs::path(item.filePath).filename() == L"研究生资料.v2", "Renamed folder has exact name");
        }
    }

    // 2. Empty folder
    const fs::path emptyFolder = srcDir / L"空文件夹测试";
    fs::create_directories(emptyFolder, ec);
    {
        auto itemOpt = deskgrid::shell::CreateItemFromPath(emptyFolder.wstring(), L"", false);
        Expect(itemOpt.has_value(), "CreateItemFromPath succeeds on empty folder");
        if (itemOpt) {
            auto item = std::move(*itemOpt);
            item.isVaulted = true;
            bool moved = deskgrid::shell::MoveVaultedItemToFolder(item, dstDir.wstring());
            Expect(moved, "MoveVaultedItemToFolder succeeds on empty folder");
            Expect(fs::is_directory(item.filePath, ec), "Moved empty folder remains a directory");
            Expect(!fs::exists(emptyFolder, ec), "Source empty folder removed (zero leftover)");
        }
    }

    // 3. Regular file format preservation across move & rename
    const fs::path pdfFile = srcDir / L"paper_test.pdf";
    WriteText(pdfFile, "%PDF-1.7 TEST CONTENT");
    {
        auto itemOpt = deskgrid::shell::CreateItemFromPath(pdfFile.wstring(), L"", false);
        Expect(itemOpt.has_value(), "CreateItemFromPath succeeds on .pdf file");
        if (itemOpt) {
            auto item = std::move(*itemOpt);
            item.isVaulted = true;
            bool moved = deskgrid::shell::MoveVaultedItemToFolder(item, dstDir.wstring());
            Expect(moved, "MoveVaultedItemToFolder succeeds on .pdf file");
            Expect(!fs::is_directory(item.filePath, ec), "Moved .pdf remains a regular file");
            Expect(fs::path(item.filePath).extension() == L".pdf", "Moved .pdf keeps exact .pdf extension");
            Expect(ReadText(item.filePath) == "%PDF-1.7 TEST CONTENT", "Moved .pdf bytes untouched");
            Expect(!fs::exists(pdfFile, ec), "Source .pdf removed (zero leftover)");

            // Renaming without typing extension must preserve .pdf format!
            bool renamed = deskgrid::shell::RenameGridItem(nullptr, item, L"renamed_paper");
            Expect(renamed, "RenameGridItem succeeds on .pdf file");
            Expect(fs::path(item.filePath).filename() == L"renamed_paper.pdf", "Renamed file strictly preserves .pdf extension");
        }
    }

    fs::remove_all(root, ec);
    OleUninitialize();

    if (g_failed == 0) {
        std::cout << "\nALL FOLDER & FILE FORMAT PRESERVATION TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "\nFAILED TESTS: " << g_failed << "\n";
    return 1;
}
