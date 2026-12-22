// Sandboxie multi-instance console — native C++ backend engine
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <mutex>
#include "json.h"

struct BoxMeta {
  std::string desc;
  std::string borderColor;        // e.g. "#FF8C00,ttl" / "#FF8C00" / "#FF8C00,off"
  std::string boxNameTitle;       // "", "y", "n", "-" (empty = inherit template)
  std::string startProgram;       // empty = inherit template
  std::string fileRootPath;       // empty = inherit GlobalSettings FileRootPath
  int copyLimitKb = 0;            // 0 = inherit template
  bool copyLimitSilent = false;   // CopyLimitSilent=y
  bool dropAdmin = false;         // DropAdminRights=y
  bool fakeAdmin = false;         // FakeAdminRights=y
  bool autoDelete = false;        // AutoDelete=y
  bool neverDelete = false;       // NeverDelete=y
  bool blockInternet = false;     // ClosedFilePath=InternetAccessDevices
  bool blockNetFiles = false;     // BlockNetworkFiles=y
  bool blockCapture = false;      // BlockScreenCapture=y
  bool bgThrottle = false;        // Host-side BelowNormal priority + upper-half CPU affinity
  std::vector<std::string> extraOpenPaths;   // per-box OpenFilePath
  std::vector<std::string> extraReadPaths;   // per-box ReadFilePath
  std::vector<std::string> extraClosedPaths; // per-box ClosedFilePath
};

class Engine {
public:
  explicit Engine(const std::wstring& overrideBaseDir = L"");
  ~Engine();
  Json handle(const std::string& cmd, const Json& args, HWND ownerHwnd = nullptr);
  void onAppExit();

private:
  // -------- paths --------
  std::wstring baseDir;      // exe dir
  std::wstring sbieDir;      // Sandboxie-Plus dir
  std::wstring gameRoot;     // game root
  std::wstring sandboxRoot;  // Sandboxie FileRootPath base dir (without \%SANDBOX%)
  bool autoStopSbie = false;
  bool autoCloseLauncher = false;
  bool onboarded = false;
  std::wstring configPath;
  std::wstring settingsPath;
  std::wstring notesPath;    // legacy notes.json (auto-migrated)
  std::wstring boxesPath;    // boxes.json (per-box extensible metadata)
  std::wstring templatePath; // templates\jx3_template.ini

  // -------- state --------
  std::mutex stateMu;
  Json config;                               // expanded ({GAME_ROOT} already replaced)
  std::map<std::string, BoxMeta> boxMetas;   // box name -> extensible per-box config
  std::map<std::string, bool> lastRunning;   // from last monitor pass

  // -------- settings/config --------
  void loadSettings();
  void saveSettingsFile();
  std::wstring querySandboxRootFromIni();
  void applySandboxRootToIni(const std::wstring& dir);
  void loadConfig();
  void saveConfigCollapsed(const Json& expandedCfg);
  void loadBoxMetas();
  void saveBoxMetas();
  std::string expandStr(const std::string& s) const;
  std::string collapseStr(const std::string& s) const;

  // -------- sandboxie --------
  std::string sbie(const std::vector<std::wstring>& args);
  std::vector<std::string> listBoxes();
  std::set<DWORD> queryBoxPids(const std::string& box);
  void createBoxWithTemplate(const std::string& name, int index, const BoxMeta* meta = nullptr);
  bool boxExists(const std::string& name);

  // -------- template text --------
  std::string buildTemplateText() const;
  void applyIncomingConfig(const Json& incoming);
  void writeTemplateFromConfig();

  // -------- commands --------
  Json cmdListBoxes();
  Json cmdCreateBox(const Json& a);
  Json cmdUpdateBox(const Json& a);
  Json cmdDeleteBox(const Json& a);
  Json cmdLaunch(const Json& a);
  Json cmdStopBox(const Json& a);
  Json cmdLaunchAll();
  Json cmdStopAll();
  Json cmdToggleGuard(const Json& a);
  Json cmdGetTemplate();
  Json cmdSaveTemplate(const Json& a);
  Json cmdApplyTemplate(const Json& a);
  Json cmdReadTemplateFile();
  Json cmdWriteTemplateFile(const Json& a);
  Json cmdReadSbieIni();
  Json cmdWriteSbieIni(const Json& a);
  Json cmdReadBoxIni(const Json& a);
  Json cmdWriteBoxIni(const Json& a);
  Json cmdMonitor();
  Json cmdSysStats();
  Json cmdGetSettings();
  Json cmdCheckEnv();
  Json cmdGetSummary();
  Json cmdPickDirectory(HWND ownerHwnd);
  Json cmdPickFile(HWND ownerHwnd);
  Json cmdSavePaths(const Json& a);
};

// GUI/engine shared & testable helpers
std::wstring U8ToW(const std::string& s);
std::string WToU8(const std::wstring& w);
std::wstring quoteW(const std::wstring& s);
std::string expandGameRoot(const std::string& s, const std::string& gameRootU8);
std::string collapseGameRoot(const std::string& s, const std::string& gameRootU8);
Json parseTemplateIni(const std::string& text);
bool isValidBoxName(const std::string& name);
std::string normalizeVersionedPaths(const std::string& s);
std::wstring pickFolderDialog(HWND ownerHwnd = nullptr);
std::wstring pickFileDialog(HWND ownerHwnd = nullptr);
