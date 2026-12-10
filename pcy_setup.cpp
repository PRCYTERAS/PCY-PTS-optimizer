#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int IDR_PCY_EXE = 101;
constexpr int IDR_PCY_SOURCE = 102;
constexpr int IDR_PCY_README = 103;

struct PayloadFile {
    int resourceId;
    const wchar_t* filename;
    const wchar_t* displayName;
    const void* data = nullptr;
    DWORD size = 0;
};

static std::wstring localAppData() {
    std::vector<wchar_t> buffer(32768);
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    return std::wstring(buffer.data(), length);
}

static std::wstring defaultInstallPath() {
    const std::wstring root = localAppData();
    if (root.empty()) return L"C:\\PCY";
    return (fs::path(root) / L"Programs" / L"PCY").wstring();
}

static bool loadResource(PayloadFile& file) {
    HMODULE module = GetModuleHandleW(nullptr);
    HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(file.resourceId), RT_RCDATA);
    if (!resource) return false;
    HGLOBAL loaded = LoadResource(module, resource);
    if (!loaded) return false;
    file.data = LockResource(loaded);
    file.size = SizeofResource(module, resource);
    return file.data != nullptr && file.size != 0;
}

static void drawProgress(std::uint64_t completed, std::uint64_t total, int& lastPercent) {
    const int percent = total == 0 ? 100 : static_cast<int>((completed * 100) / total);
    if (percent == lastPercent) return;
    lastPercent = percent;
    constexpr int width = 42;
    const int filled = (percent * width) / 100;
    std::wcout << L"\r[" << std::wstring(static_cast<std::size_t>(filled), L'#')
               << std::wstring(static_cast<std::size_t>(width - filled), L'-')
               << L"] " << percent << L"%  (" << completed << L" / " << total << L" bayt)" << std::flush;
}

static bool writePayloadFile(const PayloadFile& file, const fs::path& destination,
                             std::uint64_t& completed, std::uint64_t total, int& lastPercent) {
    HANDLE output = CreateFileW(destination.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) return false;

    const auto* bytes = static_cast<const unsigned char*>(file.data);
    DWORD offset = 0;
    bool ok = true;
    while (offset < file.size) {
        const DWORD amount = std::min<DWORD>(64 * 1024, file.size - offset);
        DWORD written = 0;
        if (!WriteFile(output, bytes + offset, amount, &written, nullptr) || written != amount) {
            ok = false;
            break;
        }
        offset += written;
        completed += written;
        drawProgress(completed, total, lastPercent);
    }
    if (!FlushFileBuffers(output)) ok = false;
    CloseHandle(output);
    return ok;
}

static bool pathAlreadyInUserPath(const std::wstring& current, const std::wstring& target) {
    std::size_t begin = 0;
    while (begin <= current.size()) {
        const std::size_t end = current.find(L';', begin);
        std::wstring entry = current.substr(begin, end == std::wstring::npos ? end : end - begin);
        while (!entry.empty() && (entry.front() == L' ' || entry.front() == L'"')) entry.erase(entry.begin());
        while (!entry.empty() && (entry.back() == L' ' || entry.back() == L'"')) entry.pop_back();
        if (CompareStringOrdinal(entry.c_str(), static_cast<int>(entry.size()), target.c_str(),
                                 static_cast<int>(target.size()), TRUE) == CSTR_EQUAL)
            return true;
        if (end == std::wstring::npos) break;
        begin = end + 1;
    }
    return false;
}

static bool addToUserPath(const std::wstring& directory, DWORD& errorCode) {
    HKEY key = nullptr;
    const LONG openResult = RegCreateKeyExW(HKEY_CURRENT_USER, L"Environment", 0, nullptr, 0,
        KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr);
    if (openResult != ERROR_SUCCESS) { errorCode = static_cast<DWORD>(openResult); return false; }

    DWORD type = REG_EXPAND_SZ;
    DWORD bytes = 0;
    LONG queryResult = RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &bytes);
    if (queryResult != ERROR_SUCCESS && queryResult != ERROR_FILE_NOT_FOUND) {
        errorCode = static_cast<DWORD>(queryResult);
        RegCloseKey(key);
        return false;
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, L'\0');
    if (queryResult == ERROR_SUCCESS && bytes != 0) {
        queryResult = RegQueryValueExW(key, L"Path", nullptr, &type,
            reinterpret_cast<BYTE*>(buffer.data()), &bytes);
        if (queryResult != ERROR_SUCCESS) {
            errorCode = static_cast<DWORD>(queryResult);
            RegCloseKey(key);
            return false;
        }
    }
    std::wstring current(buffer.data());
    if (!pathAlreadyInUserPath(current, directory)) {
        if (!current.empty() && current.back() != L';') current.push_back(L';');
        current += directory;
    }
    if (current.size() > 32000) {
        errorCode = ERROR_BUFFER_OVERFLOW;
        RegCloseKey(key);
        return false;
    }
    const DWORD outputType = type == REG_SZ ? REG_SZ : REG_EXPAND_SZ;
    const DWORD outputBytes = static_cast<DWORD>((current.size() + 1) * sizeof(wchar_t));
    const LONG setResult = RegSetValueExW(key, L"Path", 0, outputType,
        reinterpret_cast<const BYTE*>(current.c_str()), outputBytes);
    RegCloseKey(key);
    if (setResult != ERROR_SUCCESS) { errorCode = static_cast<DWORD>(setResult); return false; }

    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
        reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 5000, &ignored);
    return true;
}

static void printBanner() {
    HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE);
    SetConsoleTextAttribute(console, FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY);
    std::wcout << L"==============================================================\n"
               << L"                 PCY OPTIMIZER KURULUM SİHİRBAZI\n"
               << L"==============================================================\n\n";
    SetConsoleTextAttribute(console, FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE);
    std::wcout << L"PCY Optimizer, kaynak kodunu ve LLVM IR dosyalarını optimize eder.\n"
               << L"Kurulum çevrimdışıdır; bu sihirbaz internetten dosya indirmez.\n\n";
}

} // namespace

int wmain() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    printBanner();

    std::array<PayloadFile, 3> files{{
        {IDR_PCY_EXE, L"pcy.exe", L"PCY çalıştırılabilir dosyası"},
        {IDR_PCY_SOURCE, L"pcy.cpp", L"PCY C++ kaynak kodu"},
        {IDR_PCY_README, L"README.md", L"PCY kullanım kılavuzu"}
    }};
    std::uint64_t totalBytes = 0;
    for (auto& file : files) {
        if (!loadResource(file)) {
            std::wcerr << L"Kurulum paketi doğrulanamadı: " << file.filename << L" kaynağı eksik.\n";
            return 2;
        }
        totalBytes += file.size;
    }

    const std::wstring defaultPath = defaultInstallPath();
    std::wcout << L"Kurulum konumu [Enter = " << defaultPath << L"]: ";
    std::wstring chosenPath;
    std::getline(std::wcin, chosenPath);
    if (chosenPath.empty()) chosenPath = defaultPath;
    fs::path installDirectory(chosenPath);
    if (installDirectory.empty() || installDirectory == installDirectory.root_path()) {
        std::wcerr << L"Geçersiz kurulum konumu.\n";
        return 2;
    }

    std::error_code fsError;
    fs::create_directories(installDirectory, fsError);
    if (fsError) {
        std::wcerr << L"Kurulum klasörü oluşturulamadı (Windows " << fsError.value() << L").\n";
        return 3;
    }

    std::wcout << L"\nDosyalar kuruluyor: " << installDirectory.wstring() << L"\n";
    std::uint64_t completed = 0;
    int lastPercent = -1;
    for (const auto& file : files) {
        std::wcout << L"\n" << file.displayName << L"...\n";
        if (!writePayloadFile(file, installDirectory / file.filename, completed, totalBytes, lastPercent)) {
            const DWORD error = GetLastError();
            std::wcerr << L"\nDosya yazılamadı: " << (installDirectory / file.filename).wstring()
                       << L" (Windows " << error << L").\n";
            return 4;
        }
    }
    if (lastPercent != 100) drawProgress(totalBytes, totalBytes, lastPercent);
    std::wcout << L"\n\nDosyalar başarıyla kuruldu.\n";

    std::wcout << L"PCY komutunu PATH üzerinden çalıştırmak için kullanıcı PATH'ine eklensin mi? [E/h]: ";
    std::wstring answer;
    std::getline(std::wcin, answer);
    if (answer.empty() || answer == L"e" || answer == L"E" || answer == L"y" || answer == L"Y") {
        DWORD error = 0;
        if (addToUserPath(installDirectory.wstring(), error))
            std::wcout << L"Kurulum klasörü kullanıcı PATH'ine eklendi. Yeni terminal açınca `pcy` komutunu kullanabilirsiniz.\n";
        else
            std::wcout << L"Uyarı: PATH güncellenemedi (Windows " << error << L"). pcy.exe dosyasını kurulum klasöründen açabilirsiniz.\n";
    }

    HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE);
    SetConsoleTextAttribute(console, FOREGROUND_GREEN | FOREGROUND_INTENSITY);
    std::wcout << L"\nPCY OPTIMIZER KURULUMU TAMAMLANDI\n";
    SetConsoleTextAttribute(console, FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE);
    std::wcout << L"Kurulum klasörü: " << installDirectory.wstring() << L"\n"
               << L"Kullanım: pcy <girdi.cpp|girdi.c|girdi.ll> -o <çıktı>\n\n";
    return 0;
}
