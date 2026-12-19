// jx3 sandbox console — Win32 host + system WebView2 + async C++ engine
#include <windows.h>
#include <wrl.h>
#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <chrono>
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"
#include "engine.h"

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Callback;

static const wchar_t* kClassName = L"JX3SandboxConsoleWindow";
static const wchar_t* kVirtualHost = L"jx3app.local";
static const UINT WM_APP_CREATE_CONTROLLER = WM_APP + 1;
static const UINT WM_APP_RPC_REPLY = WM_APP + 2;
static const UINT WM_APP_UI_RPC = WM_APP + 3;
static const UINT IDM_TOPMOST = 0x0010;

struct RpcRequest {
  int id = 0;
  std::string cmd;
  Json args;
};

struct App {
  HWND hwnd = nullptr;
  bool topmost = false;
  ComPtr<ICoreWebView2Environment> env;
  ComPtr<ICoreWebView2Controller> controller;
  ComPtr<ICoreWebView2> webview;
  EventRegistrationToken msgToken = {};
  Engine engine;
  std::wstring webDir;
  std::wstring userDataDir;

  // Async RPC worker state
  std::mutex reqMu;
  std::condition_variable reqCv;
  std::deque<RpcRequest> reqQueue;
  bool stopping = false;
  std::thread worker;
  std::thread startSbieThread;

  std::mutex repMu;
  std::deque<std::wstring> repQueue;

  std::mutex uiReqMu;
  std::deque<RpcRequest> uiReqQueue;
};

static App* g_app = nullptr;
static std::wstring g_logPath;

// Optional extra browser args via env var JX3_WV2_ARGS (diagnostics / tuning).
static Microsoft::WRL::ComPtr<CoreWebView2EnvironmentOptions> MakeOptions() {
  auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
  if (options) {
    wchar_t buf[2048];
    DWORD l = GetEnvironmentVariableW(L"JX3_WV2_ARGS", buf, 2048);
    if (l > 0 && l < 2048) options->put_AdditionalBrowserArguments(buf);
  }
  return options;
}

static void dbg(const std::wstring& s) {
  if (g_logPath.empty()) return;
  static std::mutex logMu;
  std::lock_guard<std::mutex> lk(logMu);
  FILE* f = nullptr;
  if (_wfopen_s(&f, g_logPath.c_str(), L"a, ccs=UTF-8") == 0 && f) {
    fputws(s.c_str(), f);
    fputws(L"\n", f);
    fclose(f);
  }
}

static void EnableDarkTitleBar(HWND hwnd) {
  HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
  if (!dwm) return;
  using FnDwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  auto fn = (FnDwmSetWindowAttribute)GetProcAddress(dwm, "DwmSetWindowAttribute");
  if (fn) {
    BOOL dark = TRUE;
    if (FAILED(fn(hwnd, 20, &dark, sizeof(dark)))) {
      fn(hwnd, 19, &dark, sizeof(dark));
    }
  }
  struct MARGINS { int cxLeftWidth; int cxRightWidth; int cyTopHeight; int cyBottomHeight; };
  using FnDwmExtend = HRESULT(WINAPI*)(HWND, const MARGINS*);
  auto fnExt = (FnDwmExtend)GetProcAddress(dwm, "DwmExtendFrameIntoClientArea");
  if (fnExt) {
    MARGINS m{ 0, 0, 1, 0 };
    fnExt(hwnd, &m);
  }
  FreeLibrary(dwm);
}

static void ToggleTopMost(App* app);

static std::wstring ExecuteRpc(App* app, const RpcRequest& req, HWND ownerHwnd) {
  Json resp = Json::object();
  resp["id"] = Json::number(req.id);
  try {
    Json result;
    if (req.cmd == "window_drag") {
      if (ownerHwnd) {
        ReleaseCapture();
        SendMessageW(ownerHwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
      }
      result = Json::nullv();
    } else if (req.cmd == "window_minimize") {
      if (ownerHwnd) ShowWindow(ownerHwnd, SW_MINIMIZE);
      result = Json::nullv();
    } else if (req.cmd == "window_maximize") {
      if (ownerHwnd) ShowWindow(ownerHwnd, IsZoomed(ownerHwnd) ? SW_RESTORE : SW_MAXIMIZE);
      result = Json::boolean(ownerHwnd && IsZoomed(ownerHwnd));
    } else if (req.cmd == "window_close") {
      if (ownerHwnd) PostMessageW(ownerHwnd, WM_CLOSE, 0, 0);
      result = Json::nullv();
    } else if (req.cmd == "window_toggle_topmost") {
      ToggleTopMost(app);
      result = Json::boolean(app->topmost);
    } else if (req.cmd == "window_get_state") {
      Json st = Json::object();
      st["topmost"] = Json::boolean(app->topmost);
      st["maximized"] = Json::boolean(ownerHwnd && IsZoomed(ownerHwnd));
      result = st;
    } else {
      result = app->engine.handle(req.cmd, req.args, ownerHwnd);
    }
    resp["ok"] = Json::boolean(true);
    resp["result"] = result;
  } catch (const std::exception& e) {
    resp["ok"] = Json::boolean(false);
    resp["error"] = Json::string(e.what());
  } catch (...) {
    resp["ok"] = Json::boolean(false);
    resp["error"] = Json::string("未知错误");
  }
  static std::atomic<int> s_rpcLogged{ 0 };
  int seq = ++s_rpcLogged;
  if (seq <= 5) {
    dbg(L"rpc #" + std::to_wstring(seq) + L" cmd=" + U8ToW(req.cmd) +
        L" ok=" + (resp["ok"].asBool(false) ? L"true" : L"false"));
  }
  return U8ToW(resp.dump());
}

static void WorkerLoop(App* app) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  for (;;) {
    RpcRequest req;
    {
      std::unique_lock<std::mutex> lk(app->reqMu);
      app->reqCv.wait(lk, [app]() { return app->stopping || !app->reqQueue.empty(); });
      if (app->stopping && app->reqQueue.empty()) break;
      req = std::move(app->reqQueue.front());
      app->reqQueue.pop_front();
    }
    std::wstring reply = ExecuteRpc(app, req, nullptr);
    {
      std::lock_guard<std::mutex> lk(app->repMu);
      app->repQueue.push_back(std::move(reply));
    }
    if (app->hwnd) PostMessageW(app->hwnd, WM_APP_RPC_REPLY, 0, 0);
  }
  CoUninitialize();
}

static void StartWorker(App* app) {
  app->stopping = false;
  app->worker = std::thread(WorkerLoop, app);
  app->startSbieThread = std::thread([app]() {
    {
      std::unique_lock<std::mutex> lk(app->reqMu);
      if (app->reqCv.wait_for(lk, std::chrono::seconds(3), [app]() { return app->stopping; })) {
        return;
      }
    }
    app->engine.onAppStart();
  });
}

static void StopWorker(App* app) {
  {
    std::lock_guard<std::mutex> lk(app->reqMu);
    app->stopping = true;
    app->reqQueue.clear();
  }
  app->reqCv.notify_all();
  if (app->startSbieThread.joinable()) app->startSbieThread.join();
  if (app->worker.joinable()) app->worker.join();
}

static void FlushReplies(App* app) {
  if (!app || !app->webview) return;
  std::deque<std::wstring> batch;
  {
    std::lock_guard<std::mutex> lk(app->repMu);
    batch.swap(app->repQueue);
  }
  for (const auto& out : batch) {
    app->webview->PostWebMessageAsJson(out.c_str());
  }
}

static void FlushUiRpcs(App* app) {
  if (!app || !app->webview) return;
  std::deque<RpcRequest> batch;
  {
    std::lock_guard<std::mutex> lk(app->uiReqMu);
    batch.swap(app->uiReqQueue);
  }
  for (const auto& req : batch) {
    std::wstring out = ExecuteRpc(app, req, app->hwnd);
    if (app->webview) app->webview->PostWebMessageAsJson(out.c_str());
  }
}

static void HandleMessage(ICoreWebView2WebMessageReceivedEventArgs* args) {
  if (!g_app || !g_app->webview) return;

  LPWSTR raw = nullptr;
  if (FAILED(args->TryGetWebMessageAsString(&raw)) || !raw) return;
  std::wstring ws(raw, wcslen(raw));
  CoTaskMemFree(raw);

  Json msg;
  if (!Json::parse(WToU8(ws), msg) || !msg.isObj()) return;
  RpcRequest req;
  req.id = msg.at("id").i();
  req.cmd = msg.at("cmd").s();
  req.args = msg.at("args");

  // Defer UI / Shell / Window commands out of WebMessageReceived to avoid WebView2 COM re-entrancy.
  if (req.cmd == "pick_directory" || req.cmd == "pick_file" || req.cmd == "open_path" ||
      req.cmd == "open_dir" || req.cmd == "open_tool_dir" || req.cmd == "open_box_dir" ||
      req.cmd == "copy_text" || req.cmd.rfind("window_", 0) == 0) {
    {
      std::lock_guard<std::mutex> lk(g_app->uiReqMu);
      g_app->uiReqQueue.push_back(std::move(req));
    }
    PostMessageW(g_app->hwnd, WM_APP_UI_RPC, 0, 0);
    return;
  }

  {
    std::lock_guard<std::mutex> lk(g_app->reqMu);
    if (g_app->stopping) return;
    g_app->reqQueue.push_back(std::move(req));
  }
  g_app->reqCv.notify_one();
}

static std::wstring LoadEmbeddedHtml() {
  HRSRC hRes = FindResourceW(nullptr, MAKEINTRESOURCEW(101), RT_RCDATA);
  if (!hRes) return L"";
  HGLOBAL hMem = LoadResource(nullptr, hRes);
  if (!hMem) return L"";
  DWORD sz = SizeofResource(nullptr, hRes);
  const char* data = (const char*)LockResource(hMem);
  if (!data || sz == 0) return L"";
  return U8ToW(std::string(data, (size_t)sz));
}

static void CreateController(App* app) {
  if (!app->env) return;
  dbg(L"CreateController: calling env->CreateCoreWebView2Controller hwnd=" +
      std::to_wstring((unsigned long long)(uintptr_t)app->hwnd));
  app->env->CreateCoreWebView2Controller(
      app->hwnd,
      Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
          [app](HRESULT hr2, ICoreWebView2Controller* ctrl) -> HRESULT {
            dbg(L"controller callback hr=" + std::to_wstring((long)hr2));
            if (FAILED(hr2) || !ctrl) {
              wchar_t buf[256];
              swprintf_s(buf, L"创建 WebView2 控制器失败 (HRESULT=0x%08X)。", (unsigned)hr2);
              MessageBoxW(app->hwnd, buf, L"鸽屋咕", MB_ICONERROR);
              return S_OK;
            }
            app->controller = ctrl;
            if (FAILED(ctrl->get_CoreWebView2(&app->webview)) || !app->webview) {
              MessageBoxW(app->hwnd, L"获取 WebView2 实例失败。", L"鸽屋咕", MB_ICONERROR);
              return S_OK;
            }

            ComPtr<ICoreWebView2Settings> settings;
            app->webview->get_Settings(&settings);
            if (settings) {
              settings->put_IsScriptEnabled(TRUE);
              settings->put_AreDefaultScriptDialogsEnabled(TRUE);
              settings->put_IsWebMessageEnabled(TRUE);
              settings->put_AreDevToolsEnabled(TRUE);
            }

            RECT rc{};
            GetClientRect(app->hwnd, &rc);
            ctrl->put_Bounds(rc);

            app->webview->add_WebMessageReceived(
                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                    [](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                      HandleMessage(args);
                      return S_OK;
                    }).Get(), &app->msgToken);

            std::wstring embeddedHtml = LoadEmbeddedHtml();
            if (!embeddedHtml.empty()) {
              app->webview->NavigateToString(embeddedHtml.c_str());
              dbg(L"navigate issued (embedded html)");
            } else {
              ComPtr<ICoreWebView2_3> wv3;
              if (SUCCEEDED(app->webview.As(&wv3)) && wv3) {
                wv3->SetVirtualHostNameToFolderMapping(
                    kVirtualHost, app->webDir.c_str(),
                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
              }
              app->webview->Navigate((std::wstring(L"https://") + kVirtualHost + L"/index.html").c_str());
              dbg(L"navigate issued (external web dir)");
            }
            return S_OK;
          }).Get());
}

static void InitWebView(App* app) {
  dbg(L"InitWebView: CreateCoreWebView2EnvironmentWithOptions udf=" + app->userDataDir);
  {
    LPWSTR ver = nullptr;
    HRESULT hv = GetAvailableCoreWebView2BrowserVersionString(nullptr, &ver);
    dbg(L"browser version hr=" + std::to_wstring((long)hv) + L" ver=" + (ver ? std::wstring(ver) : L"(null)"));
    if (ver) CoTaskMemFree(ver);
  }
  CreateCoreWebView2EnvironmentWithOptions(
      nullptr, app->userDataDir.c_str(), MakeOptions().Get(),
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [app](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            dbg(L"env callback hr=" + std::to_wstring((long)hr));
            if (FAILED(hr) || !env) {
              wchar_t buf[256];
              swprintf_s(buf, L"WebView2 运行时初始化失败 (HRESULT=0x%08X)，请确认已安装 Microsoft Edge WebView2 Runtime。", (unsigned)hr);
              MessageBoxW(app->hwnd, buf, L"鸽屋咕", MB_ICONERROR);
              return S_OK;
            }
            app->env = env;
            PostMessageW(app->hwnd, WM_APP_CREATE_CONTROLLER, 0, 0);
            return S_OK;
          }).Get());
}

static void ToggleTopMost(App* app) {
  if (!app || !app->hwnd) return;
  app->topmost = !app->topmost;
  SetWindowPos(app->hwnd, app->topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
               0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  HMENU sysMenu = GetSystemMenu(app->hwnd, FALSE);
  if (sysMenu) {
    CheckMenuItem(sysMenu, IDM_TOPMOST,
                  MF_BYCOMMAND | (app->topmost ? MF_CHECKED : MF_UNCHECKED));
  }
  SetWindowTextW(app->hwnd, app->topmost ? L"鸽屋咕 [置顶]" : L"鸽屋咕");
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  switch (msg) {
    case WM_NCCALCSIZE:
      if (wParam == TRUE) {
        auto* params = (NCCALCSIZE_PARAMS*)lParam;
        UINT dpi = GetDpiForWindow(hwnd);
        int fx = dpi ? (GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi))
                     : (GetSystemMetrics(SM_CXFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER));
        int fy = dpi ? (GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi))
                     : (GetSystemMetrics(SM_CYFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER));
        params->rgrc[0].left += fx;
        params->rgrc[0].right -= fx;
        params->rgrc[0].bottom -= fy;
        if (IsZoomed(hwnd)) {
          params->rgrc[0].top += fy;
        }
        return 0;
      }
      break;
    case WM_SYSCOMMAND:
      if ((wParam & 0xFFF0) == IDM_TOPMOST) {
        if (g_app) ToggleTopMost(g_app);
        return 0;
      }
      break;
    case WM_APP_CREATE_CONTROLLER:
      if (g_app) CreateController(g_app);
      return 0;
    case WM_APP_RPC_REPLY:
      if (g_app) FlushReplies(g_app);
      return 0;
    case WM_APP_UI_RPC:
      if (g_app) FlushUiRpcs(g_app);
      return 0;
    case WM_GETMINMAXINFO: {
      auto* mmi = (MINMAXINFO*)lParam;
      mmi->ptMinTrackSize.x = 960;
      mmi->ptMinTrackSize.y = 640;
      return 0;
    }
    case WM_SIZE:
      if (g_app && g_app->controller) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        g_app->controller->put_Bounds(rc);
      }
      return 0;
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  App app;
  g_app = &app;

  wchar_t exeBuf[2048];
  DWORD n = GetModuleFileNameW(nullptr, exeBuf, 2048);
  std::wstring exePath(exeBuf, n);
  size_t slash = exePath.find_last_of(L"\\/");
  std::wstring exeDir = slash == std::wstring::npos ? L"." : exePath.substr(0, slash);
  app.webDir = exeDir + L"\\web";
  g_logPath = exeDir + L"\\console.log";
  DeleteFileW(g_logPath.c_str());
  dbg(L"wWinMain enter; exeDir=" + exeDir);

  // Prefer portable exeDir\webview2-data (avoids LocalAppData ACL/sandbox failures);
  // fall back to %LOCALAPPDATA%\GeWuGu\WebView2 if exeDir is read-only.
  std::wstring portableUdf = exeDir + L"\\webview2-data";
  if (CreateDirectoryW(portableUdf.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) {
    app.userDataDir = portableUdf;
  } else {
    wchar_t* localAppData = nullptr;
    size_t len = 0;
    if (_wdupenv_s(&localAppData, &len, L"LOCALAPPDATA") == 0 && localAppData) {
      app.userDataDir = std::wstring(localAppData) + L"\\GeWuGu\\WebView2";
      free(localAppData);
    } else {
      app.userDataDir = portableUdf;
    }
  }
  {
    wchar_t ubuf[1024];
    DWORD ul = GetEnvironmentVariableW(L"JX3_WV2_UDF", ubuf, 1024);
    if (ul > 0 && ul < 1024) app.userDataDir = ubuf;
  }

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = hInst;
  wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
  wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                 LR_DEFAULTCOLOR | LR_SHARED);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = CreateSolidBrush(RGB(11, 13, 17));
  wc.lpszClassName = kClassName;
  RegisterClassExW(&wc);

  RECT rc{ 0, 0, 1280, 840 };
  AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
  HWND hwnd = CreateWindowExW(0, kClassName, L"鸽屋咕",
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT,
                              rc.right - rc.left, rc.bottom - rc.top,
                              nullptr, nullptr, hInst, nullptr);
  if (!hwnd) {
    g_app = nullptr;
    CoUninitialize();
    return 1;
  }
  app.hwnd = hwnd;
  EnableDarkTitleBar(hwnd);
  SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
               SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
  if (HMENU sysMenu = GetSystemMenu(hwnd, FALSE)) {
    AppendMenuW(sysMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sysMenu, MF_STRING, IDM_TOPMOST, L"窗口置顶(&T)");
  }
  dbg(L"window created");

  StartWorker(&app);
  ShowWindow(hwnd, nCmdShow);
  UpdateWindow(hwnd);
  InitWebView(&app);
  dbg(L"message loop entering");

  MSG m;
  while (GetMessageW(&m, nullptr, 0, 0)) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }

  StopWorker(&app);
  app.engine.onAppExit();
  if (app.webview) app.webview->remove_WebMessageReceived(app.msgToken);
  if (app.controller) app.controller->Close();
  app.webview.Reset();
  app.controller.Reset();
  app.env.Reset();
  g_app = nullptr;
  CoUninitialize();
  return 0;
}
