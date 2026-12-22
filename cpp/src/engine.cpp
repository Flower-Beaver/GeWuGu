// Sandboxie multi-instance console — C++ backend engine
#include "engine.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <psapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <tlhelp32.h>
#include <winternl.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <thread>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "advapi32.lib")

// ===========================================================================
// encoding / string helpers
// ===========================================================================
std::wstring U8ToW(const std::string& s) {
  if (s.empty()) return L"";
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w((size_t)n, L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

std::string WToU8(const std::wstring& w) {
  if (w.empty()) return "";
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s((size_t)n, '\0');
  if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

static std::string AcpToU8(const std::string& s) {
  if (s.empty()) return "";
  int n = MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w((size_t)n, L'\0');
  if (n > 0) MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), &w[0], n);
  return WToU8(w);
}

static std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return s.substr(a, b - a);
}

static std::string toLower(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}

static std::wstring toLowerW(std::wstring s) {
  for (auto& c : s) c = towlower(c);
  return s;
}

static std::vector<std::string> splitLines(const std::string& s) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= s.size()) {
    size_t p = s.find('\n', start);
    if (p == std::string::npos) { out.push_back(s.substr(start)); break; }
    out.push_back(s.substr(start, p - start));
    start = p + 1;
  }
  return out;
}

// ===========================================================================
// filesystem helpers
// ===========================================================================
static bool fileExistsW(const std::wstring& p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool dirExistsW(const std::wstring& p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::string readFileW(const std::wstring& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("无法读取文件: " + WToU8(p));
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static void writeFileW(const std::wstring& p, const std::string& data) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  if (!f) throw std::runtime_error("无法写入文件: " + WToU8(p));
  f.write(data.data(), (std::streamsize)data.size());
}

// ===========================================================================
// process / command helper
// ===========================================================================
struct RunResult { int code; std::string out; };

static RunResult runCapture(const std::wstring& cmdline, const std::wstring& cwd = L"") {
  SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
  HANDLE hRead = nullptr, hWrite = nullptr;
  if (!CreatePipe(&hRead, &hWrite, &sa, 0)) throw std::runtime_error("CreatePipe 失败");
  SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = hWrite;
  si.hStdError = hWrite;

  PROCESS_INFORMATION pi{};
  std::wstring cmd = cmdline;
  BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                           nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
  CloseHandle(hWrite);
  if (!ok) { CloseHandle(hRead); throw std::runtime_error("启动进程失败: " + WToU8(cmdline)); }

  std::string out;
  char buf[4096];
  DWORD n = 0;
  while (ReadFile(hRead, buf, sizeof(buf), &n, nullptr) && n > 0) {
    out.append(buf, n);
  }
  WaitForSingleObject(pi.hProcess, 15000);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  CloseHandle(hRead);
  return { (int)code, out };
}

std::wstring quoteW(const std::wstring& s) {
  std::wstring out;
  out.reserve(s.size() + 2);
  out.push_back(L'"');
  size_t backslashes = 0;
  for (wchar_t ch : s) {
    if (ch == L'\\') {
      ++backslashes;
    } else if (ch == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
      backslashes = 0;
    } else {
      if (backslashes) {
        out.append(backslashes, L'\\');
        backslashes = 0;
      }
      out.push_back(ch);
    }
  }
  if (backslashes) out.append(backslashes * 2, L'\\');
  out.push_back(L'"');
  return out;
}

// ===========================================================================
// process enumeration & metrics
// ===========================================================================
struct ProcEntry {
  DWORD pid = 0;
  DWORD ppid = 0;
  std::string exe;       // UTF-8
  std::wstring cmdline;
  DWORD threads = 0;
  unsigned long long cpuTime = 0;    // 100ns
  unsigned long long createTime = 0; // 1601 100ns
  SIZE_T memBytes = 0;
};

static std::wstring getProcessCommandLine(HANDLE h) {
  static auto fn = (NTSTATUS(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG))
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
  if (!fn) return L"";
  ULONG len = 0;
  fn(h, 60, nullptr, 0, &len); // ProcessCommandLineInformation
  if (len == 0 || len > 65536) return L"";
  std::vector<unsigned char> buf(len);
  ULONG ret = 0;
  if (fn(h, 60, buf.data(), len, &ret) < 0) return L"";
  auto* us = (UNICODE_STRING*)buf.data();
  if (us->Buffer && us->Length) return std::wstring(us->Buffer, us->Length / sizeof(wchar_t));
  return L"";
}

static std::vector<ProcEntry> enumProcEntries() {
  std::vector<ProcEntry> out;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return out;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  if (Process32FirstW(snap, &pe)) {
    do {
      ProcEntry e;
      e.pid = pe.th32ProcessID;
      e.ppid = pe.th32ParentProcessID;
      e.exe = WToU8(pe.szExeFile);
      e.threads = pe.cntThreads;
      HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, e.pid);
      if (h) {
        FILETIME fc{}, fe{}, fk{}, fu{};
        if (GetProcessTimes(h, &fc, &fe, &fk, &fu)) {
          e.cpuTime = (((unsigned long long)fk.dwHighDateTime << 32) | fk.dwLowDateTime)
                    + (((unsigned long long)fu.dwHighDateTime << 32) | fu.dwLowDateTime);
          e.createTime = ((unsigned long long)fc.dwHighDateTime << 32) | fc.dwLowDateTime;
        }
        PROCESS_MEMORY_COUNTERS pmc{};
        if (GetProcessMemoryInfo(h, &pmc, sizeof(pmc))) e.memBytes = pmc.WorkingSetSize;
        e.cmdline = getProcessCommandLine(h);
        CloseHandle(h);
      }
      out.push_back(std::move(e));
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  return out;
}

struct WinTitleCtx { DWORD pid; std::wstring best; };

static BOOL CALLBACK enumWinProc(HWND h, LPARAM lp) {
  WinTitleCtx* c = (WinTitleCtx*)lp;
  DWORD pid = 0;
  GetWindowThreadProcessId(h, &pid);
  if (pid != c->pid) return TRUE;
  if (!IsWindowVisible(h)) return TRUE;
  wchar_t buf[512];
  int n = GetWindowTextW(h, buf, 512);
  if (n > 0) {
    std::wstring s(buf, (size_t)n);
    if (s.size() > c->best.size()) c->best = s;
  }
  return TRUE;
}

static std::wstring windowTitleForPid(DWORD pid) {
  WinTitleCtx c{ pid, L"" };
  EnumWindows(enumWinProc, (LPARAM)&c);
  return c.best;
}

static unsigned long long dirSizeOf(const std::wstring& dir) {
  unsigned long long total = 0;
  std::wstring pat = dir + L"\\*";
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW(pat.c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return 0;
  do {
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
    std::wstring full = dir + L"\\" + fd.cFileName;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) total += dirSizeOf(full);
    } else {
      total += ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return total;
}

static LONGLONG qpcNow() { LARGE_INTEGER li; QueryPerformanceCounter(&li); return li.QuadPart; }
static LONGLONG qpcFreq() {
  static LONGLONG f = []() { LARGE_INTEGER li; QueryPerformanceFrequency(&li); return li.QuadPart; }();
  return f;
}

static std::map<DWORD, std::pair<unsigned long long, LONGLONG>> gCpuPrev;
static std::map<std::string, std::pair<unsigned long long, double>> gDiskCache;

// -------- GPU counters via PDH (GPU Engine utilization / GPU Process Memory) --------
static PDH_HQUERY gGpuQuery = nullptr;
static PDH_HCOUNTER gGpuUtil = nullptr;
static PDH_HCOUNTER gGpuMem = nullptr;
static bool gGpuInit = false;

static void gpuInitOnce() {
  if (gGpuInit) return;
  gGpuInit = true;
  if (PdhOpenQueryW(nullptr, 0, &gGpuQuery) != ERROR_SUCCESS) { gGpuQuery = nullptr; return; }
  if (PdhAddEnglishCounterW(gGpuQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &gGpuUtil) != ERROR_SUCCESS)
    gGpuUtil = nullptr;
  if (PdhAddEnglishCounterW(gGpuQuery, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &gGpuMem) != ERROR_SUCCESS)
    gGpuMem = nullptr;
  PdhCollectQueryData(gGpuQuery);
}

static void gpuSample(std::map<DWORD, double>& pct, std::map<DWORD, double>& vramBytes) {
  pct.clear();
  vramBytes.clear();
  gpuInitOnce();
  if (!gGpuQuery) return;
  PdhCollectQueryData(gGpuQuery);

  auto readCounter = [](PDH_HCOUNTER c, std::map<DWORD, double>& out) {
    if (!c) return;
    DWORD sz = 0, cnt = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &sz, &cnt, nullptr);
    if (st != PDH_MORE_DATA || sz == 0) return;
    std::vector<unsigned char> buf(sz);
    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &sz, &cnt,
                                     (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data()) != ERROR_SUCCESS) return;
    auto* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
    for (DWORD i = 0; i < cnt; ++i) {
      DWORD cs = items[i].FmtValue.CStatus;
      if (cs != PDH_CSTATUS_VALID_DATA && cs != PDH_CSTATUS_NEW_DATA) continue;
      std::wstring nm = items[i].szName ? items[i].szName : L"";
      auto p = nm.find(L"pid_");
      if (p == std::wstring::npos) continue;
      DWORD pid = (DWORD)wcstoul(nm.c_str() + p + 4, nullptr, 10);
      if (pid) out[pid] += items[i].FmtValue.doubleValue;
    }
  };
  readCounter(gGpuUtil, pct);
  readCounter(gGpuMem, vramBytes);
}

// ===========================================================================
// auto-close-launcher guard thread
// ===========================================================================
static std::atomic<bool> gGuardOn{ false };
static std::thread gGuardThread;
static std::map<DWORD, unsigned long long> gGuardReady;

static void guardStep() {
  auto procs = enumProcEntries();
  std::map<DWORD, const ProcEntry*> byPid;
  for (auto& p : procs) byPid[p.pid] = &p;

  unsigned long long now = GetTickCount64();
  for (auto& p : procs) {
    if (toLower(p.exe).find("jx3client") == std::string::npos) continue;
    std::wstring title = windowTitleForPid(p.pid);
    if (title.find(L"剑网3无界 -") == std::wstring::npos) { gGuardReady.erase(p.pid); continue; }
    auto pit = byPid.find(p.ppid);
    if (pit == byPid.end()) continue;
    const ProcEntry* parent = pit->second;
    if (toLower(parent->exe).find("seasungame") == std::string::npos) continue;

    auto it = gGuardReady.find(p.pid);
    if (it == gGuardReady.end()) { gGuardReady[p.pid] = now; continue; }
    if (now - it->second >= 3000) {
      HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, parent->pid);
      if (hp) { TerminateProcess(hp, 0); CloseHandle(hp); }
      gGuardReady.erase(p.pid);
    }
  }
  for (auto it = gGuardReady.begin(); it != gGuardReady.end();) {
    if (!byPid.count(it->first)) it = gGuardReady.erase(it);
    else ++it;
  }
}

static void guardLoop() {
  while (gGuardOn.load()) {
    guardStep();
    for (int i = 0; i < 30 && gGuardOn.load(); ++i) Sleep(100);
  }
  gGuardReady.clear();
}

static void setGuard(bool on) {
  if (on) {
    if (gGuardOn.load()) return;
    gGuardOn.store(true);
    if (gGuardThread.joinable()) gGuardThread.join();
    gGuardThread = std::thread(guardLoop);
  } else {
    gGuardOn.store(false);
    if (gGuardThread.joinable()) gGuardThread.join();
  }
}

// ===========================================================================
// Engine: settings / config / notes
// ===========================================================================
static Json defaultTemplate() {
  auto arrOf = [](std::initializer_list<const char*> items) {
    Json a = Json::array();
    for (auto s : items) a.push(Json::string(s));
    return a;
  };
  Json c = Json::object();
  c["config_level"] = Json::number(10);
  c["border_colors"] = arrOf({"#FF8C00,ttl", "#1E90FF,ttl", "#32CD32,ttl",
                              "#9370DB,ttl", "#FF1493,ttl", "#FFD700,ttl"});
  c["templates"] = arrOf({"AutoRecoverIgnore", "LingerPrograms", "BlockPorts"});
  c["read_paths"] = arrOf({
      "{GAME_ROOT}\\Game\\JX3_WJ\\bin\\vk_mb\\bin64_m\\*",
      "{GAME_ROOT}\\Game\\JX3_WJ\\Pakv4\\*",
      "{GAME_ROOT}\\Game\\JX3_WJ\\GameInfo.dat",
      "{GAME_ROOT}\\Game\\JX3_WJ\\Temp\\update\\*.patch*" });
  c["dont_copy_paths"] = arrOf({
      "{GAME_ROOT}\\Game\\JX3_WJ\\bin\\vk_mb\\zsCache\\*",
      "C:\\Windows\\System32\\CatRoot2\\*" });
  c["open_paths"] = arrOf({
      "%Local AppData%\\NVIDIA\\DXCache\\*",
      "%Local AppData%\\NVIDIA\\GLCache\\*",
      "%Local AppData%\\AMD\\DxCache\\*",
      "%Local AppData%\\AMD\\VkCache\\*",
      "%Local AppData%\\D3DSCache\\*" });
  c["copy_always_paths"] = arrOf({
      "{GAME_ROOT}\\Game\\JX3_WJ\\bin\\vk_mb\\cache\\mb_engine\\*",
      "{GAME_ROOT}\\Game\\JX3_WJ\\bin\\vk_mb\\temp\\*",
      "{GAME_ROOT}\\SeasunGame_*\\Cache\\WebCacheEx\\*" });
  c["copy_limit_kb"] = Json::number(1024);
  c["write_paths"] = Json::array();
  c["box_name_title"] = Json::string("y");
  c["recover_folders"] = arrOf({ "%Desktop%", "%Personal%" });
  c["auto_start"] = Json::boolean(false);
  c["start_program"] = Json::string("{GAME_ROOT}\\SeasunGame.exe");
  c["box_prefix"] = Json::string("JX3_");
  return c;
}

Engine::Engine(const std::wstring& overrideBaseDir) {
  if (!overrideBaseDir.empty()) {
    baseDir = overrideBaseDir;
  } else {
    wchar_t buf[2048];
    DWORD n = GetModuleFileNameW(nullptr, buf, 2048);
    std::wstring exe(buf, (size_t)n);
    size_t pos = exe.find_last_of(L"\\/");
    baseDir = (pos == std::wstring::npos) ? L"." : exe.substr(0, pos);
  }
  configPath = baseDir + L"\\config.json";
  settingsPath = baseDir + L"\\settings.json";
  notesPath = baseDir + L"\\notes.json";
  boxesPath = baseDir + L"\\boxes.json";
  templatePath = baseDir + L"\\templates\\jx3_template.ini";
  loadSettings();
  loadConfig();
  loadBoxMetas();
}

Engine::~Engine() {
  setGuard(false);
}

static bool isProcRunningByName(const std::string& exeLower) {
  for (const auto& p : enumProcEntries()) {
    if (toLower(p.exe) == exeLower) return true;
  }
  return false;
}

static void closeProcByName(const std::string& exeLower) {
  auto procs = enumProcEntries();
  std::vector<DWORD> pids;
  for (const auto& p : procs) {
    if (toLower(p.exe) == exeLower) pids.push_back(p.pid);
  }
  if (pids.empty()) return;
  for (DWORD pid : pids) {
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
      DWORD wp = 0;
      GetWindowThreadProcessId(h, &wp);
      if (wp == (DWORD)lp) PostMessageW(h, WM_CLOSE, 0, 0);
      return TRUE;
    }, (LPARAM)pid);
  }
  Sleep(600);
  for (DWORD pid : pids) {
    HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (hp) { TerminateProcess(hp, 0); CloseHandle(hp); }
  }
}

void Engine::onAppExit() {
  setGuard(false);
  bool shouldStop = false;
  std::wstring startExe;
  {
    std::lock_guard<std::mutex> lk(stateMu);
    shouldStop = autoStopSbie;
    startExe = sbieDir + L"\\Start.exe";
  }
  if (!shouldStop) return;
  Sleep(3000);
  if (fileExistsW(startExe)) {
    try { runCapture(quoteW(startExe) + L" /terminate_all"); } catch (...) {}
  }
  closeProcByName("sandman.exe");
}

static void ensureDirRecursiveW(const std::wstring& dir) {
  if (dir.empty() || dirExistsW(dir)) return;
  size_t pos = dir.find_last_of(L"\\/");
  if (pos != std::wstring::npos && pos > 2) {
    ensureDirRecursiveW(dir.substr(0, pos));
  }
  CreateDirectoryW(dir.c_str(), nullptr);
}

static std::wstring stripTrailingSlashW(std::wstring p) {
  while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
  return p;
}

std::wstring Engine::querySandboxRootFromIni() {
  std::wstring iniExe = sbieDir + L"\\SbieIni.exe";
  if (!fileExistsW(iniExe)) return L"";
  try {
    std::string raw = trim(sbie({ L"query", L"GlobalSettings", L"FileRootPath" }));
    if (raw.empty()) return L"";
    // Strip trailing \%SANDBOX% (case-insensitive)
    std::string low = toLower(raw);
    const std::string suffix = "\\%sandbox%";
    if (low.size() > suffix.size() && low.compare(low.size() - suffix.size(), suffix.size(), suffix) == 0) {
      raw = raw.substr(0, raw.size() - suffix.size());
    }
    // Expand %USER% if present (e.g. C:\Sandbox\%USER%)
    size_t upos = toLower(raw).find("%user%");
    if (upos != std::string::npos) {
      wchar_t ubuf[256];
      DWORD ulen = 256;
      if (GetUserNameW(ubuf, &ulen) && ulen > 1) {
        raw.replace(upos, 6, WToU8(std::wstring(ubuf)));
      }
    }
    return stripTrailingSlashW(U8ToW(raw));
  } catch (...) {
    return L"";
  }
}

void Engine::applySandboxRootToIni(const std::wstring& dir) {
  std::wstring clean = stripTrailingSlashW(dir);
  if (clean.empty()) return;
  ensureDirRecursiveW(clean);
  if (fileExistsW(sbieDir + L"\\SbieIni.exe")) {
    sbie({ L"set", L"GlobalSettings", L"FileRootPath", clean + L"\\%SANDBOX%" });
  }
  std::wstring startExe = sbieDir + L"\\Start.exe";
  if (fileExistsW(startExe)) {
    try { runCapture(quoteW(startExe) + L" /reload"); } catch (...) {}
  }
}

void Engine::loadSettings() {
  sbieDir = L"D:\\Sandboxie-Plus";
  gameRoot = L"D:\\SeasunGame";
  sandboxRoot.clear();
  autoStopSbie = false;
  autoCloseLauncher = false;
  onboarded = false;
  if (fileExistsW(settingsPath)) {
    try {
      Json j;
      if (Json::parse(readFileW(settingsPath), j) && j.isObj()) {
        if (j.at("sbie_dir").isStr() && !j.at("sbie_dir").s().empty()) sbieDir = U8ToW(j.at("sbie_dir").s());
        if (j.at("game_root").isStr() && !j.at("game_root").s().empty()) gameRoot = U8ToW(j.at("game_root").s());
        if (j.at("sandbox_root").isStr() && !j.at("sandbox_root").s().empty()) sandboxRoot = stripTrailingSlashW(U8ToW(j.at("sandbox_root").s()));
        autoStopSbie = j.at("auto_stop_sbie").asBool(false);
        autoCloseLauncher = j.at("auto_close_launcher").asBool(false);
        onboarded = j.at("onboarded").asBool(false);
      }
    } catch (...) {}
  }
  if (autoCloseLauncher) setGuard(true);
  if (sandboxRoot.empty()) {
    sandboxRoot = querySandboxRootFromIni();
  }
  if (sandboxRoot.empty()) {
    sandboxRoot = sbieDir + L"\\sandbox";
  }
}

void Engine::saveSettingsFile() {
  Json j = Json::object();
  j["sbie_dir"] = Json::string(WToU8(sbieDir));
  j["game_root"] = Json::string(WToU8(gameRoot));
  j["sandbox_root"] = Json::string(WToU8(sandboxRoot));
  j["auto_stop_sbie"] = Json::boolean(autoStopSbie);
  j["auto_close_launcher"] = Json::boolean(autoCloseLauncher);
  j["onboarded"] = Json::boolean(onboarded);
  writeFileW(settingsPath, j.dump(2));
}

std::string expandGameRoot(const std::string& s, const std::string& gameRootU8) {
  static const std::string token = "{GAME_ROOT}";
  std::string out = s;
  size_t pos = 0;
  while ((pos = out.find(token, pos)) != std::string::npos) {
    out.replace(pos, token.size(), gameRootU8);
    pos += gameRootU8.size();
  }
  return out;
}

std::string collapseGameRoot(const std::string& s, const std::string& gameRootU8) {
  if (gameRootU8.empty()) return s;
  std::string sLow = toLower(s);
  std::string rLow = toLower(gameRootU8);
  while (!rLow.empty() && (rLow.back() == '\\' || rLow.back() == '/')) rLow.pop_back();
  if (sLow.size() > rLow.size() + 1 && sLow.compare(0, rLow.size(), rLow) == 0 &&
      (s[rLow.size()] == '\\' || s[rLow.size()] == '/')) {
    return std::string("{GAME_ROOT}") + s.substr(rLow.size());
  }
  return s;
}

std::string Engine::expandStr(const std::string& s) const {
  return expandGameRoot(s, WToU8(gameRoot));
}

std::string Engine::collapseStr(const std::string& s) const {
  return collapseGameRoot(s, WToU8(gameRoot));
}

bool isValidBoxName(const std::string& name) {
  if (name.empty() || name.size() > 32) return false;
  for (unsigned char c : name) {
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
      return false;
  }
  return true;
}

std::string normalizeVersionedPaths(const std::string& s) {
  // Replace hardcoded launcher version e.g. "SeasunGame_2.0.0.567\" with wildcard "SeasunGame_*\"
  std::string out = s;
  std::string low = toLower(out);
  const std::string prefix = "seasungame_";
  size_t pos = 0;
  while ((pos = low.find(prefix, pos)) != std::string::npos) {
    size_t vStart = pos + prefix.size();
    size_t vEnd = vStart;
    while (vEnd < out.size() && (isdigit((unsigned char)out[vEnd]) || out[vEnd] == '.')) ++vEnd;
    if (vEnd > vStart && vEnd < out.size() && (out[vEnd] == '\\' || out[vEnd] == '/')) {
      out.replace(vStart, vEnd - vStart, "*");
      low = toLower(out);
      pos = vStart + 1;
    } else {
      pos = vStart;
    }
  }
  return out;
}

void Engine::loadConfig() {
  Json cfg;
  bool ok = false;
  if (fileExistsW(configPath)) {
    try { ok = Json::parse(readFileW(configPath), cfg) && cfg.isObj(); } catch (...) {}
  }
  if (!ok) {
    cfg = defaultTemplate();
    try { writeFileW(configPath, cfg.dump(2)); } catch (...) {}
  }
  Json def = defaultTemplate();
  for (const auto& kv : def.obj)
    if (!cfg.has(kv.first)) cfg[kv.first] = kv.second;

  const char* pathKeys[] = { "read_paths", "write_paths", "dont_copy_paths", "copy_always_paths", "open_paths" };
  for (auto k : pathKeys) {
    Json& a = cfg[k];
    if (a.isArr()) for (size_t i = 0; i < a.size(); ++i)
      if (a[i].isStr()) a[i] = Json::string(expandStr(normalizeVersionedPaths(a[i].s())));
  }
  if (cfg.at("start_program").isStr()) cfg["start_program"] = Json::string(expandStr(cfg.at("start_program").s()));
  config = cfg;
}

void Engine::saveConfigCollapsed(const Json& expandedCfg) {
  Json cfg = expandedCfg;
  const char* pathKeys[] = { "read_paths", "write_paths", "dont_copy_paths", "copy_always_paths", "open_paths" };
  for (auto k : pathKeys) {
    Json a = cfg.at(k);
    if (!a.isArr()) continue;
    for (size_t i = 0; i < a.size(); ++i)
      if (a[i].isStr()) a[i] = Json::string(collapseStr(a[i].s()));
    cfg[k] = a;
  }
  if (cfg.at("start_program").isStr()) cfg["start_program"] = Json::string(collapseStr(cfg.at("start_program").s()));
  writeFileW(configPath, cfg.dump(2));
  loadConfig();
}

static std::vector<std::string> strVecFromJson(const Json& j, const std::string& key) {
  std::vector<std::string> out;
  const Json& a = j.at(key);
  if (a.isArr()) {
    for (size_t i = 0; i < a.size(); ++i) {
      if (a[i].isStr()) {
        std::string t = trim(a[i].s());
        if (!t.empty()) out.push_back(t);
      }
    }
  }
  return out;
}

static Json strVecToJson(const std::vector<std::string>& v) {
  Json a = Json::array();
  for (const auto& s : v) a.push(Json::string(s));
  return a;
}

static BoxMeta metaFromJson(const Json& j) {
  BoxMeta m;
  if (!j.isObj()) return m;
  m.desc = j.at("desc").s();
  m.borderColor = j.at("border_color").s();
  m.boxNameTitle = j.at("box_name_title").s();
  m.startProgram = j.at("start_program").s();
  m.fileRootPath = j.at("file_root_path").s();
  m.copyLimitKb = j.at("copy_limit_kb").i(0);
  m.copyLimitSilent = j.at("copy_limit_silent").asBool(false);
  m.dropAdmin = j.at("drop_admin").asBool(false);
  m.fakeAdmin = j.at("fake_admin").asBool(false);
  m.autoDelete = j.at("auto_delete").asBool(false);
  m.neverDelete = j.at("never_delete").asBool(false);
  m.blockInternet = j.at("block_internet").asBool(false);
  m.blockNetFiles = j.at("block_net_files").asBool(false);
  m.blockCapture = j.at("block_capture").asBool(false);
  m.bgThrottle = j.at("bg_throttle").asBool(false);
  m.extraOpenPaths = strVecFromJson(j, "extra_open_paths");
  m.extraReadPaths = strVecFromJson(j, "extra_read_paths");
  m.extraClosedPaths = strVecFromJson(j, "extra_closed_paths");
  return m;
}

static Json metaToJson(const BoxMeta& m) {
  Json o = Json::object();
  o["desc"] = Json::string(m.desc);
  o["border_color"] = Json::string(m.borderColor);
  o["box_name_title"] = Json::string(m.boxNameTitle);
  o["start_program"] = Json::string(m.startProgram);
  o["file_root_path"] = Json::string(m.fileRootPath);
  o["copy_limit_kb"] = Json::number(m.copyLimitKb);
  o["copy_limit_silent"] = Json::boolean(m.copyLimitSilent);
  o["drop_admin"] = Json::boolean(m.dropAdmin);
  o["fake_admin"] = Json::boolean(m.fakeAdmin);
  o["auto_delete"] = Json::boolean(m.autoDelete);
  o["never_delete"] = Json::boolean(m.neverDelete);
  o["block_internet"] = Json::boolean(m.blockInternet);
  o["block_net_files"] = Json::boolean(m.blockNetFiles);
  o["block_capture"] = Json::boolean(m.blockCapture);
  o["bg_throttle"] = Json::boolean(m.bgThrottle);
  o["extra_open_paths"] = strVecToJson(m.extraOpenPaths);
  o["extra_read_paths"] = strVecToJson(m.extraReadPaths);
  o["extra_closed_paths"] = strVecToJson(m.extraClosedPaths);
  return o;
}

void Engine::loadBoxMetas() {
  boxMetas.clear();
  if (fileExistsW(boxesPath)) {
    try {
      Json j;
      if (Json::parse(readFileW(boxesPath), j) && j.isObj()) {
        for (const auto& kv : j.obj) boxMetas[kv.first] = metaFromJson(kv.second);
        return;
      }
    } catch (...) {}
  }
  // Auto-migrate legacy notes.json if present
  if (fileExistsW(notesPath)) {
    try {
      Json j;
      if (Json::parse(readFileW(notesPath), j) && j.isObj()) {
        for (const auto& kv : j.obj) {
          BoxMeta m;
          m.desc = kv.second.s();
          boxMetas[kv.first] = m;
        }
      }
    } catch (...) {}
  }
}

void Engine::saveBoxMetas() {
  Json j = Json::object();
  for (const auto& kv : boxMetas) j[kv.first] = metaToJson(kv.second);
  writeFileW(boxesPath, j.dump(2));
}

// ===========================================================================
// Sandboxie operations
// ===========================================================================
std::string Engine::sbie(const std::vector<std::wstring>& args) {
  std::wstring iniExe = sbieDir + L"\\SbieIni.exe";
  if (!fileExistsW(iniExe)) {
    throw std::runtime_error("未找到 SbieIni.exe，请在「配置与日志」中确认 Sandboxie-Plus 目录");
  }
  std::wstring cmd = quoteW(iniExe);
  for (const auto& a : args) cmd += L" " + quoteW(a);
  RunResult r = runCapture(cmd);
  if (r.code != 0) throw std::runtime_error("SbieIni 执行失败(" + std::to_string(r.code) + "): " + trim(AcpToU8(r.out)));
  return AcpToU8(r.out);
}

std::vector<std::string> Engine::listBoxes() {
  std::string out = sbie({ L"query", L"/boxes", L"*" });
  std::vector<std::string> res;
  for (const auto& line : splitLines(out)) {
    std::string t = trim(line);
    if (!t.empty()) res.push_back(t);
  }
  return res;
}

std::set<DWORD> Engine::queryBoxPids(const std::string& box) {
  std::set<DWORD> pids;
  std::wstring startExe = sbieDir + L"\\Start.exe";
  if (!fileExistsW(startExe)) return pids;
  std::wstring cmd = quoteW(startExe) + L" /box:" + U8ToW(box) + L" /listpids";
  try {
    RunResult r = runCapture(cmd);
    if (r.code != 0) return pids;
    auto lines = splitLines(r.out);
    // Line 0 is process count; subsequent lines are PIDs
    for (size_t i = 1; i < lines.size(); ++i) {
      std::string t = trim(lines[i]);
      if (t.empty()) continue;
      DWORD pid = (DWORD)strtoul(t.c_str(), nullptr, 10);
      if (pid != 0) pids.insert(pid);
    }
  } catch (...) {}
  return pids;
}

bool Engine::boxExists(const std::string& name) {
  auto boxes = listBoxes();
  return std::find(boxes.begin(), boxes.end(), name) != boxes.end();
}

void Engine::createBoxWithTemplate(const std::string& name, int index, const BoxMeta* meta) {
  std::wstring wname = U8ToW(name);
  if (boxExists(name)) sbie({ L"set", wname, L"*", L"" });
  sbie({ L"set", wname, L"Enabled", L"y" });
  sbie({ L"set", wname, L"ConfigLevel", std::to_wstring(config.at("config_level").i(10)) });

  std::string bnt = (meta && !meta->boxNameTitle.empty()) ? meta->boxNameTitle : config.at("box_name_title").s();
  if (!bnt.empty()) sbie({ L"set", wname, L"BoxNameTitle", U8ToW(bnt) });

  std::string color = "#FF8C00,ttl";
  if (meta && !meta->borderColor.empty()) {
    color = meta->borderColor;
  } else {
    const Json& colors = config.at("border_colors");
    if (colors.isArr() && colors.size() > 0) {
      const Json& c = colors[(size_t)(index % (int)colors.size())];
      if (c.isStr() && !c.s().empty()) color = c.s();
    }
  }
  sbie({ L"set", wname, L"BorderColor", U8ToW(color) });

  auto appendList = [&](const char* key, const wchar_t* setting) {
    const Json& a = config.at(key);
    if (!a.isArr()) return;
    for (size_t i = 0; i < a.size(); ++i) {
      if (a[i].isStr() && !a[i].s().empty())
        sbie({ L"append", wname, setting, U8ToW(a[i].s()) });
    }
  };
  appendList("recover_folders", L"RecoverFolder");
  appendList("templates", L"Template");
  appendList("read_paths", L"ReadFilePath");
  appendList("write_paths", L"WriteFilePath");
  appendList("dont_copy_paths", L"DontCopy");
  appendList("copy_always_paths", L"CopyAlways");
  appendList("open_paths", L"OpenFilePath");

  int cl = (meta && meta->copyLimitKb > 0) ? meta->copyLimitKb : config.at("copy_limit_kb").i(0);
  if (cl > 0) sbie({ L"set", wname, L"CopyLimitKb", std::to_wstring(cl) });

  if (meta) {
    if (!meta->fileRootPath.empty()) {
      std::wstring frp = stripTrailingSlashW(U8ToW(expandStr(meta->fileRootPath)));
      ensureDirRecursiveW(frp);
      sbie({ L"set", wname, L"FileRootPath", frp });
    }
    if (meta->copyLimitSilent) sbie({ L"set", wname, L"CopyLimitSilent", L"y" });
    if (meta->dropAdmin) sbie({ L"set", wname, L"DropAdminRights", L"y" });
    if (meta->fakeAdmin) sbie({ L"set", wname, L"FakeAdminRights", L"y" });
    if (meta->autoDelete) sbie({ L"set", wname, L"AutoDelete", L"y" });
    if (meta->neverDelete) sbie({ L"set", wname, L"NeverDelete", L"y" });
    if (meta->blockInternet) sbie({ L"append", wname, L"ClosedFilePath", L"InternetAccessDevices" });
    if (meta->blockNetFiles) sbie({ L"set", wname, L"BlockNetworkFiles", L"y" });
    if (meta->blockCapture) sbie({ L"set", wname, L"BlockScreenCapture", L"y" });
    for (const auto& p : meta->extraOpenPaths) {
      if (!p.empty()) sbie({ L"append", wname, L"OpenFilePath", U8ToW(expandStr(p)) });
    }
    for (const auto& p : meta->extraReadPaths) {
      if (!p.empty()) sbie({ L"append", wname, L"ReadFilePath", U8ToW(expandStr(p)) });
    }
    for (const auto& p : meta->extraClosedPaths) {
      if (!p.empty()) sbie({ L"append", wname, L"ClosedFilePath", U8ToW(expandStr(p)) });
    }
  }

  if (config.at("auto_start").asBool(false)) {
    std::string sp = (meta && !meta->startProgram.empty())
                         ? expandStr(meta->startProgram)
                         : config.at("start_program").s();
    if (!sp.empty()) sbie({ L"set", wname, L"StartProgram", U8ToW(sp) });
  }
}

// ===========================================================================
// template text (ini style) build / parse
// ===========================================================================
static std::vector<std::string> strArray(const Json& j, const std::string& key) {
  std::vector<std::string> out;
  const Json& a = j.at(key);
  if (a.isArr()) for (size_t i = 0; i < a.size(); ++i) if (a[i].isStr()) out.push_back(a[i].s());
  return out;
}

std::string Engine::buildTemplateText() const {
  std::string out;
  auto line = [&](const std::string& s) { out += s; out += "\n"; };

  line("; ================================================");
  line("; 剑网三无界 · 多开沙盒模板");
  line("; 保存后写入 config.json；{GAME_ROOT} 代表游戏安装目录");
  line("; ================================================");
  line("[Template]");
  line("ConfigLevel    = 10");
  {
    std::string v = config.at("box_name_title").s();
    if (v.empty()) v = "y";
    line("BoxNameTitle   = " + v);
  }
  {
    std::string v = config.at("box_prefix").s();
    if (v.empty()) v = "JX3_";
    line("BoxPrefix      = " + v);
  }
  line("CopyLimitKb    = " + std::to_string(config.at("copy_limit_kb").i(1024)));
  line("");
  auto emit = [&](const char* comment, const char* key, const char* tag) {
    line(std::string("; ") + comment);
    for (auto& p : strArray(config, key)) line(std::string(tag) + "   = " + collapseStr(p));
    line("");
  };
  emit("只读直通（静态资源零复制）", "read_paths", "ReadFilePath");
  emit("禁止迁移（大缓存与签名库零复制）", "dont_copy_paths", "DontCopy");
  emit("放行直通（共享显卡着色器缓存，免重复编译）", "open_paths", "OpenFilePath");
  emit("强制复制（每盒独立写，不弹提示）", "copy_always_paths", "CopyAlways");
  emit("隐藏真实文件（慎用）", "write_paths", "WriteFilePath");
  return out;
}

void Engine::writeTemplateFromConfig() {
  std::wstring dir = baseDir + L"\\templates";
  if (!dirExistsW(dir)) CreateDirectoryW(dir.c_str(), nullptr);
  writeFileW(templatePath, buildTemplateText());
}

Json parseTemplateIni(const std::string& text) {
  Json cfg = Json::object();
  cfg["read_paths"] = Json::array();
  cfg["dont_copy_paths"] = Json::array();
  cfg["open_paths"] = Json::array();
  cfg["copy_always_paths"] = Json::array();
  cfg["write_paths"] = Json::array();
  cfg["copy_limit_kb"] = Json::number(1024);
  cfg["box_name_title"] = Json::string("y");
  cfg["box_prefix"] = Json::string("JX3_");

  for (auto& lineRaw : splitLines(text)) {
    std::string l = trim(lineRaw);
    if (l.empty() || l[0] == ';' || l[0] == '#' || l[0] == '[') continue;
    size_t eq = l.find('=');
    if (eq == std::string::npos) continue;
    std::string k = toLower(trim(l.substr(0, eq)));
    std::string v = trim(l.substr(eq + 1));
    if (k == "readfilepath") cfg["read_paths"].push(Json::string(v));
    else if (k == "dontcopy") cfg["dont_copy_paths"].push(Json::string(v));
    else if (k == "openfilepath") cfg["open_paths"].push(Json::string(v));
    else if (k == "copyalways") cfg["copy_always_paths"].push(Json::string(v));
    else if (k == "writefilepath") cfg["write_paths"].push(Json::string(v));
    else if (k == "copylimitkb") cfg["copy_limit_kb"] = Json::number((double)atoi(v.c_str()));
    else if (k == "boxnametitle") cfg["box_name_title"] = Json::string(v);
    else if (k == "boxprefix") cfg["box_prefix"] = Json::string(v);
  }
  return cfg;
}

void Engine::applyIncomingConfig(const Json& incoming) {
  if (!incoming.isObj()) return;
  Json merged = config;
  static const char* keys[] = { "config_level", "border_colors", "templates", "read_paths",
                                "write_paths", "dont_copy_paths", "copy_always_paths", "open_paths",
                                "copy_limit_kb", "box_name_title", "recover_folders", "auto_start",
                                "start_program", "box_prefix" };
  for (auto k : keys)
    if (incoming.has(k)) merged[k] = incoming.at(k);
  saveConfigCollapsed(merged);
}

// ===========================================================================
// commands
// ===========================================================================
static void removeDirRecursiveW(const std::wstring& dir) {
  std::wstring pat = dir + L"\\*";
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW(pat.c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
      std::wstring full = dir + L"\\" + fd.cFileName;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
          RemoveDirectoryW(full.c_str());
        } else {
          removeDirRecursiveW(full);
        }
      } else {
        SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(full.c_str());
      }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  SetFileAttributesW(dir.c_str(), FILE_ATTRIBUTE_NORMAL);
  RemoveDirectoryW(dir.c_str());
}

static std::string normalizeBorderColor(std::string c) {
  c = trim(c);
  return c;
}

Json Engine::cmdListBoxes() {
  Json arr = Json::array();
  const Json& palette = config.at("border_colors");
  int idx = 0;
  for (const auto& n : listBoxes()) {
    auto it = boxMetas.find(n);
    BoxMeta m = (it != boxMetas.end()) ? it->second : BoxMeta{};
    if (m.borderColor.empty() && n != "DefaultBox" && palette.isArr() && palette.size() > 0) {
      m.borderColor = palette[(size_t)(idx % (int)palette.size())].s();
    }
    if (n != "DefaultBox") ++idx;
    Json o = metaToJson(m);
    o["name"] = Json::string(n);
    auto rit = lastRunning.find(n);
    o["status"] = Json::string(rit != lastRunning.end() && rit->second ? "运行中" : "已停止");
    arr.push(o);
  }
  return arr;
}

static void applyMetaFieldsFromArgs(BoxMeta& m, const Json& a, const std::string& gameRootU8) {
  if (a.has("desc")) m.desc = trim(a.at("desc").s());
  if (a.has("border_color")) m.borderColor = normalizeBorderColor(a.at("border_color").s());
  if (a.has("box_name_title")) m.boxNameTitle = trim(a.at("box_name_title").s());
  if (a.has("start_program")) m.startProgram = collapseGameRoot(trim(a.at("start_program").s()), gameRootU8);
  if (a.has("file_root_path")) m.fileRootPath = trim(a.at("file_root_path").s());
  if (a.has("copy_limit_kb")) m.copyLimitKb = a.at("copy_limit_kb").i(0);
  if (a.has("copy_limit_silent")) m.copyLimitSilent = a.at("copy_limit_silent").asBool(false);
  if (a.has("drop_admin")) m.dropAdmin = a.at("drop_admin").asBool(false);
  if (a.has("fake_admin")) m.fakeAdmin = a.at("fake_admin").asBool(false);
  if (a.has("auto_delete")) m.autoDelete = a.at("auto_delete").asBool(false);
  if (a.has("never_delete")) m.neverDelete = a.at("never_delete").asBool(false);
  if (a.has("block_internet")) m.blockInternet = a.at("block_internet").asBool(false);
  if (a.has("block_net_files")) m.blockNetFiles = a.at("block_net_files").asBool(false);
  if (a.has("block_capture")) m.blockCapture = a.at("block_capture").asBool(false);
  if (a.has("bg_throttle")) m.bgThrottle = a.at("bg_throttle").asBool(false);
  if (a.has("extra_open_paths")) m.extraOpenPaths = strVecFromJson(a, "extra_open_paths");
  if (a.has("extra_read_paths")) m.extraReadPaths = strVecFromJson(a, "extra_read_paths");
  if (a.has("extra_closed_paths")) m.extraClosedPaths = strVecFromJson(a, "extra_closed_paths");
}

Json Engine::cmdCreateBox(const Json& a) {
  std::string name = trim(a.at("name").s());
  int count = a.at("count").i(1);
  if (count < 1) count = 1;
  if (count > 10) count = 10;

  BoxMeta baseMeta;
  applyMetaFieldsFromArgs(baseMeta, a, WToU8(gameRoot));

  auto existing = listBoxes();
  std::set<std::string> used(existing.begin(), existing.end());
  int baseIdx = 0;
  for (const auto& b : existing) if (b != "DefaultBox") ++baseIdx;
  const Json& palette = config.at("border_colors");

  Json made = Json::array();
  if (count == 1) {
    if (name.empty()) throw std::runtime_error("沙盒名称不能为空");
    if (name == "DefaultBox") throw std::runtime_error("DefaultBox 是系统默认沙盒，不能用作新建名称");
    if (!isValidBoxName(name)) throw std::runtime_error("沙盒名称仅支持英文字母、数字和下划线（最长 32 位），例如 JX3_1");
    if (used.count(name)) throw std::runtime_error("沙盒「" + name + "」已存在，请换一个名称");
    BoxMeta m = baseMeta;
    if (m.borderColor.empty() && palette.isArr() && palette.size() > 0) {
      m.borderColor = palette[(size_t)(baseIdx % (int)palette.size())].s();
    }
    createBoxWithTemplate(name, baseIdx, &m);
    boxMetas[name] = m;
    made.push(Json::string(name));
  } else {
    std::string prefix = config.at("box_prefix").s();
    if (prefix.empty()) prefix = "JX3_";
    // If user typed a custom prefix-like base name (e.g. "JX3_3" -> "JX3_", or "ALT_"), extract stem
    if (!name.empty()) {
      size_t end = name.size();
      while (end > 0 && isdigit((unsigned char)name[end - 1])) --end;
      if (end > 0) prefix = name.substr(0, end);
    }
    if (!isValidBoxName(prefix + "1")) throw std::runtime_error("沙盒前缀仅支持英文字母、数字和下划线");
    int seq = 1;
    for (int k = 0; k < count; ++k) {
      while (used.count(prefix + std::to_string(seq))) ++seq;
      std::string bn = prefix + std::to_string(seq++);
      used.insert(bn);
      BoxMeta m = baseMeta;
      if (palette.isArr() && palette.size() > 0) {
        m.borderColor = palette[(size_t)((baseIdx + k) % (int)palette.size())].s();
      }
      createBoxWithTemplate(bn, baseIdx + k, &m);
      boxMetas[bn] = m;
      made.push(Json::string(bn));
    }
  }
  saveBoxMetas();
  return count == 1 ? made[0] : made;
}

Json Engine::cmdUpdateBox(const Json& a) {
  std::string name = trim(a.at("name").s());
  std::string newName = trim(a.at("newName").s());
  if (newName.empty()) newName = name;
  if (name == "DefaultBox" || newName == "DefaultBox") throw std::runtime_error("不能修改或重命名为 DefaultBox");
  if (!isValidBoxName(name) || !isValidBoxName(newName)) throw std::runtime_error("沙盒名称仅支持英文字母、数字和下划线（最长 32 位），例如 JX3_1");
  if (newName != name && boxExists(newName)) throw std::runtime_error("目标沙盒「" + newName + "」已存在");

  BoxMeta m = boxMetas.count(name) ? boxMetas[name] : BoxMeta{};
  applyMetaFieldsFromArgs(m, a, WToU8(gameRoot));

  createBoxWithTemplate(newName, 0, &m);
  if (newName != name) {
    if (boxExists(name)) sbie({ L"set", U8ToW(name), L"*", L"" });
    boxMetas.erase(name);
  }
  boxMetas[newName] = m;
  saveBoxMetas();
  return Json::boolean(true);
}

Json Engine::cmdDeleteBox(const Json& a) {
  std::string name = trim(a.at("name").s());
  if (!isValidBoxName(name) || name == "DefaultBox") {
    throw std::runtime_error("无效或受保护的沙盒名称");
  }
  bool cleanDir = a.at("clean_dir").asBool(false);
  auto mit = boxMetas.find(name);
  if (mit != boxMetas.end() && mit->second.neverDelete) {
    throw std::runtime_error("沙盒「" + name + "」已开启禁止删除保护（NeverDelete），请先在修改中关闭");
  }
  bool existed = boxExists(name);
  if (cleanDir) {
    // Terminate any running processes in this box before removing its directory
    try {
      std::wstring startExe = sbieDir + L"\\Start.exe";
      if (fileExistsW(startExe)) {
        runCapture(quoteW(startExe) + L" /box:" + U8ToW(name) + L" /terminate");
      }
    } catch (...) {}
    std::wstring boxDir;
    if (mit != boxMetas.end() && !mit->second.fileRootPath.empty()) {
      boxDir = stripTrailingSlashW(U8ToW(expandStr(mit->second.fileRootPath)));
    } else {
      boxDir = sandboxRoot + L"\\" + U8ToW(name);
    }
    if (!boxDir.empty() && boxDir.size() > 3 && dirExistsW(boxDir)) removeDirRecursiveW(boxDir);
  }
  if (existed) sbie({ L"set", U8ToW(name), L"*", L"" });
  boxMetas.erase(name);
  gDiskCache.erase(name);
  saveBoxMetas();
  return Json::boolean(existed);
}

static bool launchBoxInSandbox(const std::wstring& sbieDir, const std::string& box, const std::string& program) {
  std::wstring cmd = quoteW(sbieDir + L"\\Start.exe") + L" /box:" + U8ToW(box) + L" " + quoteW(U8ToW(program));
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::wstring cwd = sbieDir;
  std::wstring cmdMut = cmd;
  BOOL ok = CreateProcessW(nullptr, &cmdMut[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, cwd.c_str(), &si, &pi);
  if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
  return ok == TRUE;
}

Json Engine::cmdLaunch(const Json& a) {
  std::string box = trim(a.at("box").s());
  if (!isValidBoxName(box)) throw std::runtime_error("无效的沙盒名称");
  if (!fileExistsW(sbieDir + L"\\Start.exe")) {
    throw std::runtime_error("未找到 Start.exe，请检查 Sandboxie-Plus 安装目录");
  }
  std::string sp;
  auto it = boxMetas.find(box);
  if (it != boxMetas.end() && !it->second.startProgram.empty()) {
    sp = expandStr(it->second.startProgram);
  }
  if (sp.empty()) sp = config.at("start_program").s();
  if (sp.empty()) sp = WToU8(gameRoot + L"\\SeasunGame.exe");
  if (!fileExistsW(U8ToW(sp))) {
    throw std::runtime_error("找不到启动程序: " + sp + "，请检查游戏目录或该沙盒的启动程序配置");
  }
  bool ok = launchBoxInSandbox(sbieDir, box, sp);
  if (!ok) throw std::runtime_error("启动失败: " + box);
  return Json::boolean(true);
}

Json Engine::cmdStopBox(const Json& a) {
  std::string box = trim(a.at("box").s());
  if (!isValidBoxName(box)) throw std::runtime_error("无效的沙盒名称");
  std::wstring startExe = sbieDir + L"\\Start.exe";
  if (!fileExistsW(startExe)) throw std::runtime_error("未找到 Start.exe，请检查 Sandboxie-Plus 安装目录");
  RunResult r = runCapture(quoteW(startExe) + L" /box:" + U8ToW(box) + L" /terminate");
  if (r.code != 0) throw std::runtime_error("终止沙盒失败(" + std::to_string(r.code) + ")");
  return Json::boolean(true);
}

Json Engine::cmdLaunchAll() {
  if (!fileExistsW(sbieDir + L"\\Start.exe")) {
    throw std::runtime_error("未找到 Start.exe，请检查 Sandboxie-Plus 安装目录");
  }
  std::string defaultSp = config.at("start_program").s();
  if (defaultSp.empty()) defaultSp = WToU8(gameRoot + L"\\SeasunGame.exe");

  Json arr = Json::array();
  for (const auto& b : listBoxes()) {
    if (b == "DefaultBox") continue;
    std::string sp = defaultSp;
    auto it = boxMetas.find(b);
    if (it != boxMetas.end() && !it->second.startProgram.empty()) {
      sp = expandStr(it->second.startProgram);
    }
    if (!fileExistsW(U8ToW(sp))) {
      throw std::runtime_error("找不到启动程序: " + sp);
    }
    if (launchBoxInSandbox(sbieDir, b, sp)) arr.push(Json::string(b));
  }
  if (arr.size() == 0) {
    throw std::runtime_error("当前没有可启动的沙盒，请先新建沙盒");
  }
  return arr;
}

Json Engine::cmdStopAll() {
  std::wstring startExe = sbieDir + L"\\Start.exe";
  if (!fileExistsW(startExe)) throw std::runtime_error("未找到 Start.exe，请检查 Sandboxie-Plus 安装目录");
  std::wstring cmd = quoteW(startExe) + L" /terminate_all";
  RunResult r = runCapture(cmd);
  if (r.code != 0) throw std::runtime_error("终止沙盒进程失败(" + std::to_string(r.code) + ")");
  return Json::nullv();
}

Json Engine::cmdToggleGuard(const Json& a) {
  bool on = a.at("enabled").asBool(false);
  autoCloseLauncher = on;
  saveSettingsFile();
  setGuard(on);
  return Json::nullv();
}

Json Engine::cmdGetTemplate() { return config; }

Json Engine::cmdSaveTemplate(const Json& a) {
  applyIncomingConfig(a.at("cfg"));
  writeTemplateFromConfig();
  return Json::nullv();
}

Json Engine::cmdApplyTemplate(const Json& a) {
  std::vector<std::string> targets;
  const Json& bx = a.at("boxes");
  if (bx.isArr()) {
    for (size_t i = 0; i < bx.size(); ++i) {
      if (bx[i].isStr()) {
        std::string n = trim(bx[i].s());
        if (n != "DefaultBox" && isValidBoxName(n)) targets.push_back(n);
      }
    }
  } else {
    for (const auto& n : listBoxes()) {
      if (n == "DefaultBox") continue;
      targets.push_back(n);
    }
  }
  Json arr = Json::array();
  for (size_t i = 0; i < targets.size(); ++i) {
    auto it = boxMetas.find(targets[i]);
    const BoxMeta* mp = (it != boxMetas.end()) ? &it->second : nullptr;
    createBoxWithTemplate(targets[i], (int)i, mp);
    arr.push(Json::string(targets[i]));
  }
  return arr;
}

static std::string readTextFileAuto(const std::wstring& p, bool* wasUtf16Le = nullptr) {
  std::string raw = readFileW(p);
  if (wasUtf16Le) *wasUtf16Le = false;
  if (raw.size() >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) {
    if (wasUtf16Le) *wasUtf16Le = true;
    size_t wlen = (raw.size() - 2) / 2;
    std::wstring w(wlen, L'\0');
    if (wlen > 0) memcpy(&w[0], raw.data() + 2, wlen * 2);
    return WToU8(w);
  }
  if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF) {
    return raw.substr(3);
  }
  return raw;
}

static void writeTextFileAuto(const std::wstring& p, const std::string& utf8, bool asUtf16Le) {
  if (!asUtf16Le) {
    writeFileW(p, utf8);
    return;
  }
  // Normalize LF to CRLF for Windows Sandboxie.ini
  std::string crlf;
  crlf.reserve(utf8.size() + 64);
  for (size_t i = 0; i < utf8.size(); ++i) {
    if (utf8[i] == '\n' && (i == 0 || utf8[i - 1] != '\r')) crlf.push_back('\r');
    crlf.push_back(utf8[i]);
  }
  std::wstring w = U8ToW(crlf);
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  if (!f) throw std::runtime_error("无权限写入 " + WToU8(p) + "，请以管理员身份运行本工具，或在「修改沙盒」中编辑单个沙盒配置节（无需管理员权限）");
  unsigned char bom[2] = { 0xFF, 0xFE };
  f.write((const char*)bom, 2);
  if (!w.empty()) f.write((const char*)w.data(), (std::streamsize)(w.size() * sizeof(wchar_t)));
}

static std::string extractIniSection(const std::string& iniUtf8, const std::string& sectionName) {
  std::string target = toLower(trim(sectionName));
  std::string out;
  bool inSec = false;
  for (auto line : splitLines(iniUtf8)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::string t = trim(line);
    if (t.size() >= 2 && t.front() == '[' && t.back() == ']') {
      std::string sec = toLower(trim(t.substr(1, t.size() - 2)));
      inSec = (sec == target);
      if (inSec) { out += line; out += "\n"; }
      continue;
    }
    if (inSec) {
      out += line;
      out += "\n";
    }
  }
  return out;
}

Json Engine::cmdReadSbieIni() {
  const std::wstring iniPath = L"C:\\Windows\\Sandboxie.ini";
  Json o = Json::object();
  o["path"] = Json::string(WToU8(iniPath));
  o["text"] = Json::string(readTextFileAuto(iniPath));
  return o;
}

Json Engine::cmdWriteSbieIni(const Json& a) {
  const std::wstring iniPath = L"C:\\Windows\\Sandboxie.ini";
  std::string text = a.at("text").s();
  bool isU16 = true;
  if (fileExistsW(iniPath)) {
    try { readTextFileAuto(iniPath, &isU16); } catch (...) {}
  }
  writeTextFileAuto(iniPath, text, isU16);
  std::wstring startExe = sbieDir + L"\\Start.exe";
  if (fileExistsW(startExe)) {
    try { runCapture(quoteW(startExe) + L" /reload"); } catch (...) {}
  }
  return Json::nullv();
}

Json Engine::cmdReadBoxIni(const Json& a) {
  std::string box = trim(a.at("box").s());
  if (box.empty()) throw std::runtime_error("沙盒名称不能为空");
  const std::wstring iniPath = L"C:\\Windows\\Sandboxie.ini";
  std::string full = readTextFileAuto(iniPath);
  std::string sec = extractIniSection(full, box);
  Json o = Json::object();
  o["path"] = Json::string(WToU8(iniPath));
  o["section"] = Json::string(box);
  o["text"] = Json::string(sec);
  return o;
}

Json Engine::cmdWriteBoxIni(const Json& a) {
  std::string box = trim(a.at("box").s());
  if (box.empty() || !isValidBoxName(box)) throw std::runtime_error("无效的沙盒名称");
  if (box == "DefaultBox") throw std::runtime_error("不能直接修改 DefaultBox");
  std::string text = a.at("text").s();

  std::vector<std::pair<std::string, std::string>> entries;
  for (auto rawLine : splitLines(text)) {
    if (!rawLine.empty() && rawLine.back() == '\r') rawLine.pop_back();
    std::string l = trim(rawLine);
    if (l.empty() || l[0] == ';' || l[0] == '#' || l[0] == '[') continue;
    size_t eq = l.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim(l.substr(0, eq));
    std::string v = trim(l.substr(eq + 1));
    if (!k.empty()) entries.push_back({ k, v });
  }
  if (entries.empty()) throw std::runtime_error("配置节内容为空，未执行写入");

  std::wstring wbox = U8ToW(box);
  sbie({ L"set", wbox, L"*", L"" });
  for (const auto& kv : entries) {
    sbie({ L"append", wbox, U8ToW(kv.first), U8ToW(kv.second) });
  }
  std::wstring startExe = sbieDir + L"\\Start.exe";
  if (fileExistsW(startExe)) {
    try { runCapture(quoteW(startExe) + L" /reload"); } catch (...) {}
  }
  return Json::number((double)entries.size());
}

Json Engine::cmdReadTemplateFile() {
  if (!fileExistsW(templatePath)) writeTemplateFromConfig();
  return Json::string(readFileW(templatePath));
}

Json Engine::cmdWriteTemplateFile(const Json& a) {
  std::string text = a.at("text").s();
  std::wstring dir = baseDir + L"\\templates";
  if (!dirExistsW(dir)) CreateDirectoryW(dir.c_str(), nullptr);
  writeFileW(templatePath, text);
  Json cfg = parseTemplateIni(text);
  applyIncomingConfig(cfg);
  return Json::nullv();
}

static bool isSbieInfraProc(const std::string& exeLower) {
  return exeLower == "sandboxierpcss.exe" ||
         exeLower == "sandboxiedcomlaunch.exe" ||
         exeLower == "sandboxiecrypto.exe" ||
         exeLower == "sandboxiebits.exe" ||
         exeLower == "sandboxiewuau.exe" ||
         exeLower == "start.exe" ||
         exeLower == "sbieini.exe" ||
         exeLower == "conhost.exe" ||
         exeLower == "ctfmon.exe";
}

// Query max dedicated VRAM across GPU adapters via dxgi.dll (cached once, zero link dep)
static double queryTotalVramMB() {
  static double cached = -1.0;
  if (cached >= 0.0) return cached;
  cached = 0.0;
  HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
  if (!dxgi) return cached;
  using FnCreateFactory = HRESULT(WINAPI*)(REFIID, void**);
  auto fn = (FnCreateFactory)GetProcAddress(dxgi, "CreateDXGIFactory1");
  // Minimal COM vtable layout for IDXGIFactory1 & IDXGIAdapter1
  static const GUID IID_IDXGIFactory1_local = {0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
  struct DXGI_ADAPTER_DESC1_local {
    WCHAR Description[128];
    UINT VendorId;
    UINT DeviceId;
    UINT SubSysId;
    UINT Revision;
    SIZE_T DedicatedVideoMemory;
    SIZE_T DedicatedSystemMemory;
    SIZE_T SharedSystemMemory;
    LUID AdapterLuid;
    UINT Flags;
  };
  if (fn) {
    IUnknown* factory = nullptr;
    if (SUCCEEDED(fn(IID_IDXGIFactory1_local, (void**)&factory)) && factory) {
      auto vtbl = *(void***)factory;
      using FnEnumAdapters1 = HRESULT(STDMETHODCALLTYPE*)(void*, UINT, IUnknown**);
      auto enumAdapters1 = (FnEnumAdapters1)vtbl[12];
      for (UINT i = 0; i < 16; ++i) {
        IUnknown* adapter = nullptr;
        if (FAILED(enumAdapters1(factory, i, &adapter)) || !adapter) break;
        auto avtbl = *(void***)adapter;
        using FnGetDesc1 = HRESULT(STDMETHODCALLTYPE*)(void*, DXGI_ADAPTER_DESC1_local*);
        auto getDesc1 = (FnGetDesc1)avtbl[10];
        DXGI_ADAPTER_DESC1_local desc{};
        if (SUCCEEDED(getDesc1(adapter, &desc))) {
          double mb = (double)desc.DedicatedVideoMemory / 1048576.0;
          if (mb > cached) cached = mb;
        }
        adapter->Release();
      }
      factory->Release();
    }
  }
  FreeLibrary(dxgi);
  return cached;
}

static double queryDriveTotalMB(const std::wstring& dir) {
  if (dir.size() < 2 || dir[1] != L':') return 0.0;
  std::wstring root = dir.substr(0, 2) + L"\\";
  ULARGE_INTEGER avail{}, total{}, freeBytes{};
  if (GetDiskFreeSpaceExW(root.c_str(), &avail, &total, &freeBytes) && total.QuadPart > 0) {
    return (double)total.QuadPart / 1048576.0;
  }
  return 0.0;
}

// Apply or revert host-side background scheduling (BelowNormal + upper-half CPU affinity)
static std::set<DWORD> gThrottledPids;

static void syncBgThrottle(DWORD pid, bool enable) {
  if (enable) {
    if (gThrottledPids.count(pid)) return;
    HANDLE h = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return;
    BOOL priOk = SetPriorityClass(h, BELOW_NORMAL_PRIORITY_CLASS);
    DWORD_PTR procMask = 0, sysMask = 0;
    if (GetProcessAffinityMask(h, &procMask, &sysMask) && sysMask) {
      std::vector<int> bits;
      for (int b = 0; b < (int)(sizeof(DWORD_PTR) * 8); ++b) {
        if (sysMask & (((DWORD_PTR)1) << b)) bits.push_back(b);
      }
      if (bits.size() >= 8) {
        DWORD_PTR mask = 0;
        for (size_t i = bits.size() / 2; i < bits.size(); ++i) mask |= (((DWORD_PTR)1) << bits[i]);
        SetProcessAffinityMask(h, mask);
      }
    }
    CloseHandle(h);
    if (priOk) gThrottledPids.insert(pid);
  } else {
    if (!gThrottledPids.count(pid)) return;
    HANDLE h = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h) {
      SetPriorityClass(h, NORMAL_PRIORITY_CLASS);
      DWORD_PTR procMask = 0, sysMask = 0;
      if (GetProcessAffinityMask(h, &procMask, &sysMask) && sysMask) {
        SetProcessAffinityMask(h, sysMask);
      }
      CloseHandle(h);
    }
    gThrottledPids.erase(pid);
  }
}

// -------- monitor --------
Json Engine::cmdMonitor() {
  auto procs = enumProcEntries();
  auto boxes = listBoxes();
  int nCores = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  if (nCores <= 0) nCores = 1;

  // Prune exited PIDs from throttle tracker
  {
    std::set<DWORD> alive;
    for (const auto& p : procs) alive.insert(p.pid);
    for (auto it = gThrottledPids.begin(); it != gThrottledPids.end(); ) {
      if (!alive.count(*it)) it = gThrottledPids.erase(it);
      else ++it;
    }
  }

  LONGLONG nowQ = qpcNow();
  std::map<DWORD, double> gpuPct, vramBytes;
  gpuSample(gpuPct, vramBytes);

  MEMORYSTATUSEX msAll{};
  msAll.dwLength = sizeof(msAll);
  double totalRamMB = GlobalMemoryStatusEx(&msAll) ? ((double)msAll.ullTotalPhys / 1048576.0) : 0.0;
  double totalVramMB = queryTotalVramMB();

  std::map<std::string, bool> running;
  Json arr = Json::array();

  for (const auto& box : boxes) {
    if (box == "DefaultBox") continue;
    std::set<DWORD> boxPids = queryBoxPids(box);
    std::wstring token = toLowerW(L"/box:" + U8ToW(box));

    std::vector<const ProcEntry*> bp;
    std::vector<const ProcEntry*> userProcs;
    for (auto& p : procs) {
      bool inBox = boxPids.count(p.pid) > 0;
      if (!inBox && !p.cmdline.empty()) {
        std::wstring clLow = toLowerW(p.cmdline);
        size_t pos = clLow.find(token);
        if (pos != std::wstring::npos) {
          size_t endPos = pos + token.size();
          if (endPos == clLow.size() || clLow[endPos] == L' ' || clLow[endPos] == L'\t' || clLow[endPos] == L'"') {
            inBox = true;
          }
        }
      }
      if (!inBox) continue;
      bp.push_back(&p);
      if (!isSbieInfraProc(toLower(p.exe))) userProcs.push_back(&p);
    }

    const ProcEntry* mainp = nullptr;
    bool bgThrottle = false;
    {
      auto mit = boxMetas.find(box);
      if (mit != boxMetas.end()) bgThrottle = mit->second.bgThrottle;
    }
    for (auto* p : userProcs) {
      if (toLower(p->exe).find("jx3client") != std::string::npos) {
        syncBgThrottle(p->pid, bgThrottle);
        if (!mainp) mainp = p;
      }
    }
    if (!mainp) {
      for (auto* p : userProcs) {
        if (toLower(p->exe).find("seasungame") != std::string::npos) { mainp = p; break; }
      }
    }
    if (!mainp && !userProcs.empty()) mainp = userProcs[0];

    std::wstring title = mainp ? windowTitleForPid(mainp->pid) : L"";
    std::string login = "—";
    if (mainp) {
      if (title.find(L"剑网3无界 -") != std::wstring::npos) login = "已登录";
      else if (title.find(L"剑网3无界") != std::wstring::npos) login = "加载中";
      else login = "进程中";
    }

    double cpu = 0;
    unsigned long long memSum = 0;
    unsigned long long threads = 0;
    for (auto* p : bp) {
      auto it = gCpuPrev.find(p->pid);
      if (it != gCpuPrev.end() && nowQ > it->second.second && p->cpuTime >= it->second.first) {
        double dt = (double)(nowQ - it->second.second) / (double)qpcFreq();
        double dsec = (double)(p->cpuTime - it->second.first) / 1e7;
        if (dt > 0.01) cpu += dsec / dt * 100.0 / (double)nCores;
      }
      gCpuPrev[p->pid] = std::make_pair(p->cpuTime, nowQ);
      memSum += p->memBytes;
      threads += p->threads;
    }

    double vram = 0, gpu = 0;
    for (auto* p : bp) {
      auto g = gpuPct.find(p->pid);
      if (g != gpuPct.end()) gpu += g->second;
      auto v = vramBytes.find(p->pid);
      if (v != vramBytes.end()) vram += v->second;
    }
    vram /= 1048576.0;
    if (gpu > 100.0) gpu = 100.0;

    unsigned long long secs = 0;
    if (mainp && mainp->createTime) {
      FILETIME ftNow;
      GetSystemTimeAsFileTime(&ftNow);
      unsigned long long now100 = ((unsigned long long)ftNow.dwHighDateTime << 32) | ftNow.dwLowDateTime;
      if (now100 > mainp->createTime) secs = (now100 - mainp->createTime) / 10000000ull;
    }

    // sandbox folder size (cached 10s, supports per-box FileRootPath)
    std::wstring boxDir;
    {
      auto mit = boxMetas.find(box);
      if (mit != boxMetas.end() && !mit->second.fileRootPath.empty()) {
        boxDir = stripTrailingSlashW(U8ToW(expandStr(mit->second.fileRootPath)));
      } else {
        boxDir = sandboxRoot + L"\\" + U8ToW(box);
      }
    }
    double diskMB = 0;
    unsigned long long nowms = GetTickCount64();
    auto dit = gDiskCache.find(box);
    if (dit == gDiskCache.end() || nowms - dit->second.first > 10000) {
      std::wstring scanDir = boxDir;
      if (!dirExistsW(scanDir)) {
        std::wstring iniRoot = querySandboxRootFromIni();
        if (!iniRoot.empty()) {
          std::wstring alt = iniRoot + L"\\" + U8ToW(box);
          if (dirExistsW(alt)) scanDir = alt;
        }
      }
      unsigned long long bytes = dirSizeOf(scanDir);
      diskMB = (double)bytes / 1048576.0;
      gDiskCache[box] = std::make_pair(nowms, diskMB);
    } else {
      diskMB = dit->second.second;
    }

    double memMB = (double)memSum / 1048576.0;
    double memPct = (totalRamMB > 0.0) ? (memMB / totalRamMB * 100.0) : 0.0;
    double vramPct = (totalVramMB > 0.0) ? (vram / totalVramMB * 100.0) : 0.0;
    double driveTotalMB = queryDriveTotalMB(boxDir);
    double diskPct = (driveTotalMB > 0.0) ? (diskMB / driveTotalMB * 100.0) : 0.0;

    Json o = Json::object();
    o["box"] = Json::string(box);
    o["pid"] = Json::string(mainp ? std::to_string((unsigned long long)mainp->pid) : "");
    o["title"] = Json::string(WToU8(title));
    o["status"] = Json::string(mainp ? "运行中" : "已停止");
    o["login"] = Json::string(login);
    o["cpu"] = Json::number(cpu);
    o["mem_mb"] = Json::number(memMB);
    o["mem_pct"] = Json::number(memPct);
    o["total_ram_mb"] = Json::number(totalRamMB);
    o["vram_mb"] = Json::number(vram);
    o["vram_pct"] = Json::number(vramPct);
    o["total_vram_mb"] = Json::number(totalVramMB);
    o["gpu"] = Json::number(gpu);
    o["disk_mb"] = Json::number(diskMB);
    o["disk_pct"] = Json::number(diskPct);
    o["threads"] = Json::number((double)threads);
    o["uptime_sec"] = Json::number((double)secs);
    arr.push(o);
    running[box] = mainp != nullptr;
  }

  // prune cpu prev for dead pids
  for (auto it = gCpuPrev.begin(); it != gCpuPrev.end();) {
    bool found = false;
    for (auto& p : procs) if (p.pid == it->first) { found = true; break; }
    if (!found) it = gCpuPrev.erase(it); else ++it;
  }
  lastRunning = running;
  return arr;
}

// -------- system stats --------
static unsigned long long gSysPrevIdle = 0, gSysPrevKern = 0, gSysPrevUser = 0;

Json Engine::cmdSysStats() {
  Json o = Json::object();
  MEMORYSTATUSEX ms{};
  ms.dwLength = sizeof(ms);
  o["ram"] = Json::number(GlobalMemoryStatusEx(&ms) ? (double)ms.dwMemoryLoad : 0.0);

  FILETIME fi{}, fk{}, fu{};
  if (GetSystemTimes(&fi, &fk, &fu)) {
    auto u64 = [](const FILETIME& f) { return ((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime; };
    unsigned long long idle = u64(fi), kern = u64(fk), user = u64(fu);
    double cpu = 0;
    if (gSysPrevKern != 0 && kern >= gSysPrevKern && user >= gSysPrevUser && idle >= gSysPrevIdle) {
      unsigned long long didle = idle - gSysPrevIdle;
      unsigned long long total = (kern - gSysPrevKern) + (user - gSysPrevUser);
      if (total > 0) {
        cpu = 100.0 * (double)(total > didle ? total - didle : 0) / (double)total;
        if (cpu < 0) cpu = 0;
        if (cpu > 100) cpu = 100;
      }
    }
    o["cpu"] = Json::number(cpu);
    gSysPrevIdle = idle; gSysPrevKern = kern; gSysPrevUser = user;
  } else {
    o["cpu"] = Json::number(0);
  }
  bool sbieInstalled = fileExistsW(sbieDir + L"\\SbieIni.exe") && fileExistsW(sbieDir + L"\\Start.exe");
  bool sandmanUp = isProcRunningByName("sandman.exe");
  bool svcUp = isProcRunningByName("sbiesvc.exe");
  o["sbie_installed"] = Json::boolean(sbieInstalled);
  o["sandman_running"] = Json::boolean(sandmanUp);
  o["sbie_svc_running"] = Json::boolean(svcUp);
  return o;
}

Json Engine::cmdGetSettings() {
  Json o = Json::object();
  o["sbie_dir"] = Json::string(WToU8(sbieDir));
  o["game_root"] = Json::string(WToU8(gameRoot));
  o["sandbox_root"] = Json::string(WToU8(sandboxRoot));
  o["template_path"] = Json::string(WToU8(templatePath));
  o["sbie_ini_path"] = Json::string("C:\\Windows\\Sandboxie.ini");
  o["auto_stop_sbie"] = Json::boolean(autoStopSbie);
  o["auto_close_launcher"] = Json::boolean(autoCloseLauncher);
  o["onboarded"] = Json::boolean(onboarded);
  return o;
}

Json Engine::cmdCheckEnv() {
  struct EnvItem { const wchar_t* name; std::wstring path; };
  std::vector<EnvItem> items = {
    { L"SbieIni.exe", sbieDir + L"\\SbieIni.exe" },
    { L"Start.exe", sbieDir + L"\\Start.exe" },
    { L"SandMan.exe", sbieDir + L"\\SandMan.exe" },
    { L"SeasunGame.exe", gameRoot + L"\\SeasunGame.exe" },
  };
  bool all = true;
  Json arr = Json::array();
  for (const auto& it : items) {
    bool ok = fileExistsW(it.path);
    if (!ok) all = false;
    Json o = Json::object();
    o["name"] = Json::string(WToU8(it.name));
    o["path"] = Json::string(WToU8(it.path));
    o["ok"] = Json::boolean(ok);
    arr.push(o);
  }
  Json res = Json::object();
  res["ok"] = Json::boolean(all);
  res["items"] = arr;
  res["sbie_installed"] = Json::boolean(fileExistsW(sbieDir + L"\\SbieIni.exe") && fileExistsW(sbieDir + L"\\Start.exe"));
  res["sandman_running"] = Json::boolean(isProcRunningByName("sandman.exe"));
  res["sbie_svc_running"] = Json::boolean(isProcRunningByName("sbiesvc.exe"));
  return res;
}

Json Engine::cmdGetSummary() {
  Json o = Json::object();
  o["ini_path"] = Json::string("C:\\Windows\\Sandboxie.ini");
  o["config_path"] = Json::string(WToU8(configPath));
  o["settings_path"] = Json::string(WToU8(settingsPath));
  o["sandbox_root"] = Json::string(WToU8(sandboxRoot));
  int boxCount = 0;
  for (const auto& b : listBoxes()) if (b != "DefaultBox") ++boxCount;
  o["boxes"] = Json::number((double)boxCount);
  Json rules = Json::object();
  rules["read"] = Json::number((double)config.at("read_paths").size());
  rules["dont_copy"] = Json::number((double)config.at("dont_copy_paths").size());
  rules["open"] = Json::number((double)config.at("open_paths").size());
  rules["copy_always"] = Json::number((double)config.at("copy_always_paths").size());
  rules["write"] = Json::number((double)config.at("write_paths").size());
  o["rules"] = rules;
  return o;
}

Json Engine::cmdPickDirectory(HWND ownerHwnd) {
  std::wstring dir = pickFolderDialog(ownerHwnd);
  if (dir.empty()) return Json::nullv();
  return Json::string(WToU8(dir));
}

Json Engine::cmdPickFile(HWND ownerHwnd) {
  std::wstring f = pickFileDialog(ownerHwnd);
  if (f.empty()) return Json::nullv();
  return Json::string(WToU8(f));
}

Json Engine::cmdSavePaths(const Json& a) {
  if (a.has("sbieDir")) {
    std::wstring v = stripTrailingSlashW(U8ToW(trim(a.at("sbieDir").s())));
    if (!v.empty()) sbieDir = v;
  }
  if (a.has("gameRoot")) {
    std::wstring v = stripTrailingSlashW(U8ToW(trim(a.at("gameRoot").s())));
    if (!v.empty()) gameRoot = v;
  }
  if (a.has("sandboxRoot")) {
    std::wstring v = stripTrailingSlashW(U8ToW(trim(a.at("sandboxRoot").s())));
    if (!v.empty()) {
      sandboxRoot = v;
      applySandboxRootToIni(sandboxRoot);
    }
  }
  if (a.has("autoStopSbie")) autoStopSbie = a.at("autoStopSbie").asBool(false);
  if (a.has("onboarded")) onboarded = a.at("onboarded").asBool(false);
  saveSettingsFile();
  loadConfig();
  loadBoxMetas();
  return Json::nullv();
}

// -------- generic helpers --------
static bool clipboardSet(const std::wstring& text) {
  if (!OpenClipboard(nullptr)) return false;
  EmptyClipboard();
  size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (!h) { CloseClipboard(); return false; }
  void* p = GlobalLock(h);
  if (p) { memcpy(p, text.c_str(), bytes); GlobalUnlock(h); }
  SetClipboardData(CF_UNICODETEXT, h);
  CloseClipboard();
  return true;
}

static void shellOpen(HWND owner, const std::wstring& path) {
  bool isDir = dirExistsW(path);
  bool isFile = !isDir && fileExistsW(path);
  if (!isDir && !isFile) {
    throw std::runtime_error("路径不存在: " + WToU8(path));
  }
  // Open via PIDL through the existing Windows Explorer shell (avoids spawning a new explorer.exe that can hit 0xc0000142)
  PIDLIST_ABSOLUTE pidl = nullptr;
  if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_IDLIST;
    sei.hwnd = owner;
    sei.lpVerb = L"open";
    sei.lpIDList = pidl;
    sei.nShow = SW_SHOWNORMAL;
    BOOL ok = ShellExecuteExW(&sei);
    CoTaskMemFree(pidl);
    if (ok) return;
  }
  HINSTANCE r = ShellExecuteW(owner, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  if ((INT_PTR)r <= 32) {
    throw std::runtime_error("无法打开路径: " + WToU8(path));
  }
}

// ===========================================================================
// handle dispatch
// ===========================================================================
Json Engine::handle(const std::string& cmd, const Json& args, HWND ownerHwnd) {
  if (cmd == "pick_directory") return cmdPickDirectory(ownerHwnd);
  if (cmd == "pick_file") return cmdPickFile(ownerHwnd);
  std::lock_guard<std::mutex> lk(stateMu);
  if (cmd == "list_boxes") return cmdListBoxes();
  if (cmd == "create_box") return cmdCreateBox(args);
  if (cmd == "update_box") return cmdUpdateBox(args);
  if (cmd == "delete_box") return cmdDeleteBox(args);
  if (cmd == "launch_box") return cmdLaunch(args);
  if (cmd == "stop_box") return cmdStopBox(args);
  if (cmd == "launch_all") return cmdLaunchAll();
  if (cmd == "stop_all") return cmdStopAll();
  if (cmd == "toggle_guard") return cmdToggleGuard(args);
  if (cmd == "get_template") return cmdGetTemplate();
  if (cmd == "save_template") return cmdSaveTemplate(args);
  if (cmd == "apply_template") return cmdApplyTemplate(args);
  if (cmd == "monitor") return cmdMonitor();
  if (cmd == "sys_stats") return cmdSysStats();
  if (cmd == "get_settings") return cmdGetSettings();
  if (cmd == "check_env") return cmdCheckEnv();
  if (cmd == "get_summary") return cmdGetSummary();
  if (cmd == "save_paths") return cmdSavePaths(args);
  if (cmd == "read_template_file") return cmdReadTemplateFile();
  if (cmd == "write_template_file") return cmdWriteTemplateFile(args);
  if (cmd == "read_sbie_ini") return cmdReadSbieIni();
  if (cmd == "write_sbie_ini") return cmdWriteSbieIni(args);
  if (cmd == "read_box_ini") return cmdReadBoxIni(args);
  if (cmd == "write_box_ini") return cmdWriteBoxIni(args);
  if (cmd == "copy_text") {
    clipboardSet(U8ToW(args.at("text").s()));
    return Json::nullv();
  }
  if (cmd == "read_config_file") {
    if (!fileExistsW(configPath)) return Json::string("");
    return Json::string(readFileW(configPath));
  }
  if (cmd == "write_config_file") {
    std::string text = args.at("text").s();
    Json probe;
    if (!Json::parse(text, probe)) throw std::runtime_error("config.json 不是合法 JSON");
    writeFileW(configPath, text);
    loadConfig();
    return Json::nullv();
  }
  if (cmd == "open_tool_dir") {
    shellOpen(ownerHwnd, baseDir);
    return Json::nullv();
  }
  if (cmd == "open_path") {
    std::string which = args.at("which").s();
    std::wstring p = (which == "game") ? gameRoot : (which == "sandbox" ? sandboxRoot : sbieDir);
    if (which == "sandbox" && !dirExistsW(p)) ensureDirRecursiveW(p);
    shellOpen(ownerHwnd, p);
    return Json::nullv();
  }
  if (cmd == "open_dir") {
    shellOpen(ownerHwnd, U8ToW(args.at("path").s()));
    return Json::nullv();
  }
  if (cmd == "open_box_dir") {
    std::string box = trim(args.at("box").s());
    if (!isValidBoxName(box)) throw std::runtime_error("无效的沙盒名称");
    std::wstring p;
    auto it = boxMetas.find(box);
    if (it != boxMetas.end() && !it->second.fileRootPath.empty()) {
      p = stripTrailingSlashW(U8ToW(expandStr(it->second.fileRootPath)));
    } else {
      p = sandboxRoot + L"\\" + U8ToW(box);
    }
    if (!dirExistsW(p)) {
      p = sandboxRoot;
      if (!dirExistsW(p)) ensureDirRecursiveW(p);
    }
    shellOpen(ownerHwnd, p);
    return Json::nullv();
  }
  throw std::runtime_error("未知命令: " + cmd);
}

// ===========================================================================
// folder picker (UI thread)
// ===========================================================================
std::wstring pickFolderDialog(HWND ownerHwnd) {
  std::wstring result;
  IFileOpenDialog* dlg = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&dlg));
  if (FAILED(hr) || !dlg) return result;
  DWORD opts = 0;
  if (SUCCEEDED(dlg->GetOptions(&opts)))
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
  if (SUCCEEDED(dlg->Show(ownerHwnd))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dlg->GetResult(&item)) && item) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        result = path;
        CoTaskMemFree(path);
      }
      item->Release();
    }
  }
  dlg->Release();
  return result;
}

std::wstring pickFileDialog(HWND ownerHwnd) {
  std::wstring result;
  IFileOpenDialog* dlg = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&dlg));
  if (FAILED(hr) || !dlg) return result;
  DWORD opts = 0;
  if (SUCCEEDED(dlg->GetOptions(&opts)))
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
  COMDLG_FILTERSPEC filters[] = {
    { L"可执行程序 (*.exe;*.bat)", L"*.exe;*.bat" },
    { L"所有文件 (*.*)", L"*.*" }
  };
  dlg->SetFileTypes(2, filters);
  if (SUCCEEDED(dlg->Show(ownerHwnd))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dlg->GetResult(&item)) && item) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        result = path;
        CoTaskMemFree(path);
      }
      item->Release();
    }
  }
  dlg->Release();
  return result;
}
