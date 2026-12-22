// Unit & integration tests for json.h and engine.cpp
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <limits>
#include <string>
#include "../src/engine.h"

static int g_pass = 0;
static int g_fail = 0;

#define EXPECT(cond, msg) do { \
  if (cond) { ++g_pass; } \
  else { ++g_fail; std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " << (msg) << "\n"; } \
} while (0)

static void testJson() {
  Json j;
  EXPECT(Json::parse("{\"a\":1,\"b\":\"你好\",\"c\":[true,false,null]}", j), "basic parse");
  EXPECT(j.isObj() && j.at("a").i() == 1 && j.at("b").s() == "你好", "basic values");
  EXPECT(j.at("c").isArr() && j.at("c").size() == 3, "array values");

  // Reject trailing garbage
  Json bad;
  EXPECT(!Json::parse("{\"a\":1} trailing", bad), "reject trailing garbage");
  EXPECT(!Json::parse("{\"a\":\"\\u123Z\"}", bad), "reject invalid hex escape");
  EXPECT(!Json::parse("", bad), "reject empty string");

  // Surrogate pair (\uD83D\uDE00 -> UTF-8 F0 9F 98 80)
  Json emoji;
  EXPECT(Json::parse("\"\\uD83D\\uDE00\"", emoji), "parse surrogate pair");
  EXPECT(emoji.s() == "\xF0\x9F\x98\x80", "surrogate pair UTF-8");

  // Non-finite numbers serialize safely as null
  Json nf = Json::object();
  nf["nan"] = Json::number(std::numeric_limits<double>::quiet_NaN());
  nf["inf"] = Json::number(std::numeric_limits<double>::infinity());
  std::string dumped = nf.dump();
  Json reparsed;
  EXPECT(Json::parse(dumped, reparsed), "dumped non-finite is valid JSON");
  EXPECT(reparsed.at("nan").isNull() && reparsed.at("inf").isNull(), "non-finite -> null");
}

static void testPathHelpers() {
  std::string root = "D:\\SeasunGame";
  std::string expanded = expandGameRoot("{GAME_ROOT}\\Game\\JX3_WJ\\Pakv4\\*", root);
  EXPECT(expanded == "D:\\SeasunGame\\Game\\JX3_WJ\\Pakv4\\*", "expandGameRoot");

  // Case-insensitive collapse on Windows paths
  EXPECT(collapseGameRoot("D:\\SeasunGame\\SeasunGame.exe", root) == "{GAME_ROOT}\\SeasunGame.exe", "collapse exact");
  EXPECT(collapseGameRoot("d:\\seasungame\\Game\\JX3_WJ\\Pakv4\\*", root) == "{GAME_ROOT}\\Game\\JX3_WJ\\Pakv4\\*", "collapse case-insensitive");
  EXPECT(collapseGameRoot("C:\\Other\\file.dat", root) == "C:\\Other\\file.dat", "collapse unrelated unchanged");

  // quoteW escaping
  EXPECT(quoteW(L"D:\\Sandboxie-Plus\\SbieIni.exe") == L"\"D:\\Sandboxie-Plus\\SbieIni.exe\"", "quoteW simple");
  EXPECT(quoteW(L"D:\\Dir\\") == L"\"D:\\Dir\\\\\"", "quoteW trailing backslash");
  EXPECT(quoteW(L"a\"b") == L"\"a\\\"b\"", "quoteW embedded quote");

  // Box name validation & versioned launcher path wildcarding
  EXPECT(isValidBoxName("JX3_1") && isValidBoxName("Box_A9"), "valid box names");
  EXPECT(!isValidBoxName("") && !isValidBoxName("JX3 1") && !isValidBoxName("沙盒1") && !isValidBoxName("a/b"), "invalid box names");
  EXPECT(normalizeVersionedPaths("{GAME_ROOT}\\SeasunGame_2.0.0.567\\Cache\\WebCacheEx\\*") ==
         "{GAME_ROOT}\\SeasunGame_*\\Cache\\WebCacheEx\\*", "normalize versioned launcher path");
  EXPECT(normalizeVersionedPaths("{GAME_ROOT}\\SeasunGame_*\\Cache\\WebCacheEx\\*") ==
         "{GAME_ROOT}\\SeasunGame_*\\Cache\\WebCacheEx\\*", "keep already-wildcarded launcher path");
}

static void testTemplateIni() {
  std::string ini =
      "; comment\n"
      "[Template]\n"
      "BoxNameTitle = y\n"
      "BoxPrefix = JX3_\n"
      "CopyLimitKb = 2048\n"
      "ReadFilePath = {GAME_ROOT}\\Pakv4\\*\n"
      "DontCopy = {GAME_ROOT}\\zsCache\\*\n"
      "OpenFilePath = %Local AppData%\\NVIDIA\\DXCache\\*\n"
      "CopyAlways = {GAME_ROOT}\\temp\\*\n";
  Json cfg = parseTemplateIni(ini);
  EXPECT(cfg.at("box_name_title").s() == "y", "ini BoxNameTitle");
  EXPECT(cfg.at("box_prefix").s() == "JX3_", "ini BoxPrefix");
  EXPECT(cfg.at("copy_limit_kb").i() == 2048, "ini CopyLimitKb");
  EXPECT(cfg.at("read_paths").size() == 1 && cfg.at("read_paths")[0].s() == "{GAME_ROOT}\\Pakv4\\*", "ini ReadFilePath");
  EXPECT(cfg.at("dont_copy_paths").size() == 1, "ini DontCopy");
  EXPECT(cfg.at("open_paths").size() == 1 && cfg.at("open_paths")[0].s() == "%Local AppData%\\NVIDIA\\DXCache\\*", "ini OpenFilePath");
  EXPECT(cfg.at("copy_always_paths").size() == 1, "ini CopyAlways");
}

static void testEngineIntegration() {
  wchar_t exeBuf[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
  std::wstring exeDir(exeBuf);
  size_t slash = exeDir.find_last_of(L"\\/");
  if (slash != std::wstring::npos) exeDir = exeDir.substr(0, slash);
  std::wstring tmpDir = exeDir + L"\\tmp_cfg_test_" + std::to_wstring(GetCurrentProcessId());
  CreateDirectoryW(tmpDir.c_str(), nullptr);
  std::wstring tmpCfg = tmpDir + L"\\config.json";
  DeleteFileW(tmpCfg.c_str());

  Engine eng(tmpDir);
  DWORD attr = GetFileAttributesW(tmpCfg.c_str());
  EXPECT(attr != INVALID_FILE_ATTRIBUTES, "auto-generated config.json on first start");

  Json s = eng.handle("get_settings", Json::object());
  EXPECT(s.isObj() && !s.at("sbie_dir").s().empty() && !s.at("game_root").s().empty() &&
         !s.at("sandbox_root").s().empty() && !s.has("auto_start_sbie"), "get_settings includes sandbox_root and omits auto_start_sbie");

  Json env = eng.handle("check_env", Json::object());
  EXPECT(env.isObj() && env.at("items").isArr() && env.at("items").size() == 4, "check_env shape");

  Json tpl = eng.handle("get_template", Json::object());
  EXPECT(tpl.isObj() && tpl.at("read_paths").isArr() && tpl.at("read_paths").size() >= 4 &&
         tpl.at("open_paths").isArr() && tpl.at("open_paths").size() >= 5 &&
         tpl.at("dont_copy_paths").size() >= 2 &&
         tpl.at("copy_always_paths").isArr() && tpl.at("copy_limit_kb").i() > 0, "get_template");

  Json stats = eng.handle("sys_stats", Json::object());
  EXPECT(stats.isObj() && stats.at("ram").d() >= 0.0 && stats.at("ram").d() <= 100.0, "sys_stats");

  // Live Sandboxie checks only when Sandboxie-Plus is installed on this machine
  if (env.at("ok").asBool(false)) {
    Json sum = eng.handle("get_summary", Json::object());
    EXPECT(sum.isObj() && sum.at("rules").isObj(), "get_summary");

    Json boxes = eng.handle("list_boxes", Json::object());
    EXPECT(boxes.isArr(), "list_boxes");
    if (boxes.size() > 0) {
      const Json& b0 = boxes[0];
      EXPECT(b0.has("border_color") && b0.has("box_name_title") && b0.has("start_program") &&
             b0.has("copy_limit_kb") && b0.has("drop_admin") && b0.has("auto_delete") &&
             b0.has("bg_throttle"),
             "list_boxes includes extensible BoxMeta fields");
    }

    Json mon = eng.handle("monitor", Json::object());
    EXPECT(mon.isArr(), "monitor");
  }

  if (GetFileAttributesW(L"C:\\Windows\\Sandboxie.ini") != INVALID_FILE_ATTRIBUTES) {
    Json ini = eng.handle("read_sbie_ini", Json::object());
    EXPECT(ini.isObj() && ini.at("path").s() == "C:\\Windows\\Sandboxie.ini" && !ini.at("text").s().empty(), "read_sbie_ini decodes UTF-16LE cleanly");
  }

  bool threw = false;
  try { eng.handle("nonexistent_cmd", Json::object()); }
  catch (const std::exception&) { threw = true; }
  EXPECT(threw, "unknown command throws");

  DeleteFileW(tmpCfg.c_str());
  RemoveDirectoryW(tmpDir.c_str());
}

int main() {
  testJson();
  testPathHelpers();
  testTemplateIni();
  testEngineIntegration();
  std::cout << "Tests passed: " << g_pass << ", failed: " << g_fail << "\n";
  return g_fail == 0 ? 0 : 1;
}
