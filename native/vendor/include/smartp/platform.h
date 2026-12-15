#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smartp {

struct ModuleInfo {
    void* handle = nullptr;
    uintptr_t base = 0;
    size_t size = 0;
    std::string name;
    std::wstring fullPath;

    bool IsValid() const noexcept {
        return base != 0 && size != 0;
    }

    bool Contains(uintptr_t addr) const noexcept {
        if (!IsValid() || addr < base) {
            return false;
        }
        return (addr - base) < size;
    }

    bool ContainsRange(uintptr_t addr, size_t len) const noexcept {
        if (!IsValid() || len == 0 || addr < base) {
            return false;
        }
        const uintptr_t offset = addr - base;
        if (offset >= size) {
            return false;
        }
        return len <= (size - offset);
    }
};

struct PeSectionInfo {
    std::string name;
    uintptr_t virtualAddress = 0;
    uint32_t rva = 0;
    uint32_t virtualSize = 0;
    uint32_t rawSize = 0;
    uint32_t characteristics = 0;

    bool IsExecutable() const noexcept {
        // IMAGE_SCN_MEM_EXECUTE = 0x20000000
        return (characteristics & 0x20000000u) != 0;
    }

    bool IsReadable() const noexcept {
        // IMAGE_SCN_MEM_READ = 0x40000000
        return (characteristics & 0x40000000u) != 0;
    }

    bool IsWritable() const noexcept {
        // IMAGE_SCN_MEM_WRITE = 0x80000000
        return (characteristics & 0x80000000u) != 0;
    }

    bool Contains(uintptr_t addr) const noexcept {
        if (virtualAddress == 0 || virtualSize == 0 || addr < virtualAddress) {
            return false;
        }
        return (addr - virtualAddress) < virtualSize;
    }
};

struct ExportEntry {
    std::string name;
    uint16_t ordinal = 0;
    uint32_t rva = 0;
    uintptr_t address = 0;
    bool isForwarded = false;
    std::string forwardTarget;
};

// Memory validation helpers (implemented in src/platform/memory_guard.cpp).
bool IsCanonicalUserAddress(uintptr_t addr) noexcept;
bool IsReadableRange(const void* ptr, size_t size) noexcept;
bool IsReadablePtr(const void* ptr, size_t size = sizeof(void*)) noexcept;
bool IsWritableRange(void* ptr, size_t size) noexcept;
bool IsExecutablePtr(const void* ptr) noexcept;
bool IsExecutableInModule(const ModuleInfo& mod, uintptr_t addr) noexcept;

// Path & string helpers (implemented in src/platform/memory_guard.cpp).
std::wstring GetLocalAppDataSmartPDir();
std::wstring GetModuleDirectory(void* moduleHandle = nullptr);
std::string WideToUtf8(const std::wstring& wide);
std::wstring Utf8ToWide(const std::string& utf8);

// PE & export inspection helpers (implemented in src/platform/pe_exports.cpp).
bool GetModuleInfoByName(const char* moduleName, ModuleInfo& outInfo);
bool GetModuleInfoByWideName(const wchar_t* moduleName, ModuleInfo& outInfo);
bool GetModuleInfoByAddress(const void* addr, ModuleInfo& outInfo);

std::vector<PeSectionInfo> EnumeratePeSections(const ModuleInfo& mod);
bool FindPeSection(const ModuleInfo& mod, const char* sectionName, PeSectionInfo& outSection);

std::vector<ExportEntry> EnumeratePeExports(const ModuleInfo& mod);
uintptr_t FindPeExport(const ModuleInfo& mod, const char* exportName);

// Offline PE64 file inspection without loading the DLL into the current process.
bool VerifyPeFileHasExport(const std::wstring& peFilePath,
                           const char* exportName,
                           std::string* outError = nullptr);

}  // namespace smartp
