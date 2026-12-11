#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <commdlg.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <shlobj.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <algorithm>
#include <memory>
#include <cmath>
#include <array>
#include <unordered_map>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <cwchar>
#include <cwctype>
#include <cctype>
#include <cstdlib>
#include <thread>
#include <atomic>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include "localization_catalog.h"


using Microsoft::WRL::ComPtr;

namespace {
constexpr wchar_t kClassName[] = L"RLMCNativeLauncherWindow";
struct Color { BYTE r, g, b, a = 255; };
struct Rect { float x, y, w, h; };
enum class Page { Input, Balance, Install, Launch, Remove, Host };
// Centralized semantic palette: edit these tokens to recolor the whole launcher.
namespace Palette {
inline constexpr Color Window{11,20,32}, TitleBar{9,15,23}, Sidebar{12,19,29};
inline constexpr Color Card{18,31,45}, Field{15,25,37}, Button{25,43,60}, Outline{41,66,87};
inline constexpr Color TextPrimary{236,242,248}, TextSecondary{145,161,181}, TextMuted{111,132,153};
inline constexpr Color AccentBlue{69,169,245}, AccentGreen{88,207,121}, AccentAmber{225,175,89}, AccentRed{210,83,96};
inline constexpr Color WarningPanel{58,43,24}, WarningBorder{168,121,54}, WarningText{255,210,138};
inline constexpr Color ActiveCard{21,43,59}, CompleteCard{18,42,36};
inline constexpr Color DialogSurface{15,24,35}, DialogHeader{19,31,45}, DialogBorder{54,78,99};
inline constexpr Color DialogText{179,197,211}, DialogTextStrong{245,250,255};
inline constexpr Color DialogButtonPrimary{35,111,145}, DialogButtonSecondary{28,43,58}, DialogButtonPressed{42,91,119};
}
using namespace Palette;
const Color Bg=Window, Top=TitleBar, Panel=Card, Panel2=Button, Panel3=Field, Border=Outline;
const Color Text=TextPrimary, Muted=TextSecondary, Dim=TextMuted, Blue=AccentBlue, Green=AccentGreen, Amber=AccentAmber, Red=AccentRed;

int ShowLauncherMessageBox(HWND owner, const wchar_t* message, const wchar_t* title, UINT flags);
struct Hit { Rect r; int id; };
struct BalanceParam { const wchar_t* key; const wchar_t* ru; const wchar_t* en; double min; double max; double def; double step; };
constexpr std::array<BalanceParam, 28> kBalanceParams{{
    {L"vehicle_damage_scale", L"Урон Rocket League машине", L"Rocket League car damage scale", .05, 3.0, .65, .05},
    {L"vehicle_damage_max_per_hit", L"Максимальный урон за событие", L"Maximum damage per event", 1, 20, 20, 1},
    {L"water_damping", L"Замедление в воде", L"Water damping", .80, 1.0, .975, .001},
    {L"lava_damping", L"Замедление в лаве", L"Lava damping", .70, 1.0, .925, .001},
    {L"car_water_min_speed", L"Порог скорости машины в воде", L"Car minimum speed in water", 0, 5000, 300, 25},
    {L"car_lava_min_speed", L"Порог скорости машины в лаве", L"Car minimum speed in lava", 0, 5000, 200, 25},
    {L"ball_water_min_speed", L"Порог скорости мяча в воде", L"Ball minimum speed in water", 0, 5000, 450, 25},
    {L"ball_lava_min_speed", L"Порог скорости мяча в лаве", L"Ball minimum speed in lava", 0, 5000, 300, 25},
    {L"car_water_max_speed", L"Ограничение скорости машины в воде", L"Car maximum speed in water", 100, 6000, 1800, 25},
    {L"car_lava_max_speed", L"Ограничение скорости машины в лаве", L"Car maximum speed in lava", 100, 6000, 1100, 25},
    {L"ball_water_max_speed", L"Ограничение скорости мяча в воде", L"Ball maximum speed in water", 100, 6000, 1800, 25},
    {L"ball_lava_max_speed", L"Ограничение скорости мяча в лаве", L"Ball maximum speed in lava", 100, 6000, 1100, 25},
    {L"mob_impact_damage_per_speed", L"Урон сущностям от скорости", L"Entity impact damage per speed", 0, .25, .009, .001},
    {L"mob_impact_damage_max", L"Максимальный урон сущности", L"Maximum entity damage", 0, 100, 20, 1},
    {L"melee_car_knockback_base", L"Базовый толчок машины от удара Стива", L"Base car knockback from Steve", 0, 8000, 450, 25},
    {L"melee_car_knockback_per_level", L"Толчок машины за уровень отбрасывания", L"Car knockback per Knockback level", 0, 8000, 650, 25},
    {L"melee_car_knockback_max", L"Максимальный толчок машины от удара", L"Maximum car melee knockback", 0, 10000, 3500, 50},
    {L"melee_ball_knockback_base", L"Базовый толчок мяча от удара Стива", L"Base ball knockback from Steve", 0, 8000, 750, 25},
    {L"melee_ball_knockback_per_damage", L"Толчок мяча за урон оружия", L"Ball knockback per weapon damage", 0, 8000, 360, 25},
    {L"melee_ball_knockback_per_level", L"Толчок мяча за уровень отбрасывания", L"Ball knockback per Knockback level", 0, 8000, 1250, 25},
    {L"melee_ball_knockback_max", L"Максимальный толчок мяча от удара", L"Maximum ball melee knockback", 0, 10000, 5000, 50},
    {L"arrow_ball_knockback_base", L"Базовый толчок мяча от стрелы", L"Base ball knockback from arrow", 0, 8000, 1200, 25},
    {L"arrow_ball_knockback_per_damage", L"Толчок мяча за урон стрелы", L"Ball knockback per arrow damage", 0, 8000, 350, 25},
    {L"arrow_ball_knockback_max", L"Максимальный толчок мяча от стрелы", L"Maximum ball arrow knockback", 0, 10000, 3500, 50},
    {L"arrow_car_knockback_base", L"Базовый толчок машины от стрелы", L"Base car knockback from arrow", 0, 8000, 350, 25},
    {L"arrow_car_knockback_per_damage", L"Толчок машины за урон стрелы", L"Car knockback per arrow damage", 0, 8000, 30, 5},
    {L"arrow_car_knockback_max", L"Максимальный толчок машины от стрелы", L"Maximum car arrow knockback", 0, 10000, 2000, 50},
    {L"kickoff_lock_ticks", L"Заморозка Стива на старте раунда", L"Steve kickoff movement lock", 1, 120, 60, 1}
}};

class Launcher {
public:
    explicit Launcher(HWND hwnd) : hwnd_(hwnd) {}
    ~Launcher() { StopRouter(); if(balanceCodeEdit_) DestroyWindow(balanceCodeEdit_); if(balanceCodeFont_) DeleteObject(balanceCodeFont_); }
    void AutoStartIfEnabled() { if (autoStartRouter_) StartRouter(true); }
    bool ConfirmClose() { return ConfirmLeaveBalance(); }
    HRESULT Initialize() {
        lang_ = LoadLanguage();
        routerStatus_ = S(L"Передача ввода не запущена", L"Minecraft input is not running");
        hostStatus_ = S(L"Сервер не подключён", L"Server not connected");
        LoadBalance();
        LoadLaunchProgress();
        LoadInstallProgress();
        LoadLaunchWizard();
        autoStartRouter_ = LoadAutoStartRouter();
        LoadPauseHotkey();
        HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), reinterpret_cast<void**>(factory_.GetAddressOf()));
        if (FAILED(hr)) return hr;
        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(writeFactory_.GetAddressOf()));
        if (FAILED(hr)) return hr;
        hr = CreateTextFormats();
        if (FAILED(hr)) return hr;
        hr=CreateTarget();
        if(SUCCEEDED(hr))RefreshCameraSyncState();
        return hr;
    }
    void Resize(UINT pixelWidth, UINT pixelHeight) {
        const UINT currentDpi = GetDpiForWindow(hwnd_);
        if (currentDpi) dpi_ = currentDpi;
        const float scale = 96.0f / static_cast<float>(std::max<UINT>(96, dpi_));
        width_ = static_cast<float>(pixelWidth) * scale;
        height_ = static_cast<float>(pixelHeight) * scale;
        if (target_) {
            target_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
            target_->Resize(D2D1::SizeU(std::max<UINT>(1, pixelWidth), std::max<UINT>(1, pixelHeight)));
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void DpiChanged(UINT newDpi) {
        dpi_ = std::clamp<UINT>(newDpi, 96, 768);
        if (target_) target_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void Render() {
        if (!target_ && FAILED(CreateTarget())) return;
        EnsureLauncherIconBitmap();
        hits_.clear(); target_->BeginDraw(); target_->Clear(Brush(Bg));
        DrawTop(); DrawSidebar(); DrawContent(); DrawLanguageMenu();
        if (target_->EndDraw()==D2DERR_RECREATE_TARGET) { target_.Reset(); launcherIconBitmap_.Reset(); }
    }
    void MouseMove(float x, float y) {
        const float scale = 96.0f / static_cast<float>(std::max<UINT>(96, dpi_));
        mouseX_ = x * scale; mouseY_ = y * scale;
        if (draggingBalance_ >= 0 && (GetKeyState(VK_LBUTTON) & 0x8000)) UpdateBalanceFromX(draggingBalance_, mouseX_);
        else {
            bool valueHot = false;
            if (page_ == Page::Balance) for (const auto& hit : hits_) if (hit.id >= 3000 && hit.id < 3028 && Inside(hit.r, mouseX_, mouseY_)) { valueHot = true; break; }
            SetCursor(LoadCursorW(nullptr, valueHot ? IDC_IBEAM : IDC_ARROW));
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
    void Wheel(short delta) { scroll_ = std::clamp(scroll_ - static_cast<float>(delta / 120) * 66.0f, 0.0f, maxScroll_); InvalidateRect(hwnd_,nullptr,FALSE); }
    bool ConfirmLeaveBalance() {
        if (page_ != Page::Balance || !balanceDirty_) return true;
        const int choice = ShowLauncherMessageBox(hwnd_, S(L"Изменения баланса не сохранены. Сохранить их перед выходом или переходом?", L"Balance changes are not saved. Save them before leaving this page?" ).c_str(), L"RLMC", MB_YESNOCANCEL | MB_ICONWARNING);
        if (choice == IDCANCEL) return false;
        if (choice == IDYES) { SaveBalance(); if (!balanceDirty_) { try { SendViewProbeCommand("BALANCE_RELOAD"); } catch (...) {} } return !balanceDirty_; }
        LoadBalance(); return true;
    }
    void Click(float x,float y) {
        if (languageMenuOpen_) {
            bool insideMenu = x >= 18 && x <= 206 && y >= 108 && y <= 326;
            if (!insideMenu && !(x >= 18 && x <= 150 && y >= 72 && y <= 106)) languageMenuOpen_ = false;
        }
        if (!languageMenuOpen_ && x < 236 && y >= 150) {
            int n = static_cast<int>((y - 150) / 58);
            if (n >= 0 && n < 6) { const Page next = static_cast<Page>(n); if (next != page_ && !ConfirmLeaveBalance()) return; page_ = next; scroll_ = 0; if(page_==Page::Input)RefreshCameraSyncState(); if(page_==Page::Host)RequestHostStatus(); InvalidateRect(hwnd_, nullptr, FALSE); }
            return;
        }
        for (const auto& h : hits_) {
            if (!Inside(h.r, x, y)) continue;
            if (h.id >= 3000 && h.id < 3028) { BeginBalanceEdit(h.id - 3000, h.r); return; }
            if (h.id >= 2000 && h.id < 2028) { UpdateBalanceFromX(h.id - 2000, x); return; }
            Handle(h.id); return;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void MouseDown(float x, float y) {
        if (balanceEdit_) CommitBalanceEdit();
        const float scale = 96.0f / static_cast<float>(std::max<UINT>(96, dpi_)); x *= scale; y *= scale;
        for (const auto& h : hits_) if (h.id >= 2000 && h.id < 2028 && Inside(h.r, x, y)) {
            draggingBalance_ = h.id - 2000; SetCapture(hwnd_); UpdateBalanceFromX(draggingBalance_, x); return;
        }
    }
    void MouseUp(float x, float y) {
        const float scale = 96.0f / static_cast<float>(std::max<UINT>(96, dpi_)); x *= scale; y *= scale;
        if (draggingBalance_ >= 0) { draggingBalance_ = -1; ReleaseCapture(); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        Click(x, y);
    }
    LRESULT HitTest(POINT p) const {
        const float scale = 96.0f / static_cast<float>(std::max<UINT>(96, dpi_));
        const float px = static_cast<float>(p.x) * scale, py = static_cast<float>(p.y) * scale;
        const float border = 8.0f;
        bool left=px<border, right=px>width_-border, top=py<border, bottom=py>height_-border;
        if(top&&left)return HTTOPLEFT; if(top&&right)return HTTOPRIGHT; if(bottom&&left)return HTBOTTOMLEFT; if(bottom&&right)return HTBOTTOMRIGHT;
        if(left)return HTLEFT; if(right)return HTRIGHT; if(top)return HTTOP; if(bottom)return HTBOTTOM;
        if(py<62 && px<width_-138)return HTCAPTION;
        return HTCLIENT;
    }
    bool IsCapturingHotkey() const { return capturingHotkey_; }
    void CaptureKey(int vk) { CapturePauseHotkey(vk); }
    void BeginBalanceEdit(int index, Rect r) {
        if (index < 0 || index >= static_cast<int>(kBalanceParams.size())) return;
        if (balanceEdit_) { CommitBalanceEdit(); }
        const float scale = static_cast<float>(dpi_) / 96.0f;
        const int px = static_cast<int>(std::lround(r.x * scale)), py = static_cast<int>(std::lround(r.y * scale));
        const int pw = static_cast<int>(std::lround(r.w * scale)), ph = static_cast<int>(std::lround(r.h * scale));
        balanceEditIndex_ = index;
        balanceEdit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_CENTER,
            px, py, pw, ph, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(4001)), GetModuleHandleW(nullptr), nullptr);
        if (balanceEdit_) {
            std::wostringstream value; value << std::setprecision(8) << balanceValues_[static_cast<size_t>(index)];
            SetWindowTextW(balanceEdit_, value.str().c_str()); SendMessageW(balanceEdit_, EM_SETSEL, 0, -1); SetFocus(balanceEdit_);
        }
    }
    void CommitBalanceEdit() {
        if (!balanceEdit_) return;
        wchar_t buffer[96]{}; GetWindowTextW(balanceEdit_, buffer, 96);
        wchar_t* end{}; const double parsed = std::wcstod(buffer, &end);
        if (end && end != buffer && *end == L'\0' && std::isfinite(parsed) && balanceEditIndex_ >= 0 && balanceEditIndex_ < static_cast<int>(kBalanceParams.size())) {
            const auto& spec = kBalanceParams[static_cast<size_t>(balanceEditIndex_)];
            balanceValues_[static_cast<size_t>(balanceEditIndex_)] = std::clamp(parsed, spec.min, spec.max); balanceDirty_ = true;
        }
        HWND edit = balanceEdit_; balanceEdit_ = nullptr; balanceEditIndex_ = -1; DestroyWindow(edit); SetFocus(hwnd_); InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void PollState() { Tick(); if (page_ == Page::Host && !hostRefreshPending_ && GetTickCount64() - lastHostRefreshMs_ >= 7000) RequestHostStatus(); }
    void ApplyHostStatus(std::string* payload) {
        hostRefreshPending_ = false; lastHostRefreshMs_ = GetTickCount64();
        if (!payload) return;
        if (payload->rfind("ERROR:", 0) == 0) { hostConnected_ = false; hostPermissions_ = false; hostStatus_ = S(L"Сервер не подключён", L"Server not connected"); }
        else { hostConnected_ = true; hostPermissions_ = payload->find("host=yes") != std::string::npos; hostStatus_ = hostPermissions_ ? S(L"Подключено · права хоста подтверждены", L"Connected · host permissions confirmed") : S(L"Подключено · нет прав хоста", L"Connected · host permissions not granted"); }
        delete payload; InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void SetPage(Page page) { if(page_!=page&&ConfirmLeaveBalance()){page_=page;scroll_=0;if(page_==Page::Host)RequestHostStatus();InvalidateRect(hwnd_,nullptr,FALSE);} }
private:
    static bool Inside(Rect r,float x,float y){return x>=r.x&&x<=r.x+r.w&&y>=r.y&&y<=r.y+r.h;}
    D2D1_COLOR_F Brush(Color c) const{return D2D1::ColorF(c.r/255.f,c.g/255.f,c.b/255.f,c.a/255.f);}
    HRESULT CreateTarget() {
        if (target_) return S_OK;
        RECT rc{}; GetClientRect(hwnd_, &rc);
        const UINT currentDpi = GetDpiForWindow(hwnd_); if (currentDpi) dpi_ = currentDpi;
        HRESULT hr = factory_->CreateHwndRenderTarget(D2D1::RenderTargetProperties(),
            D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(std::max<LONG>(1, rc.right), std::max<LONG>(1, rc.bottom))),
            target_.GetAddressOf());
        if (SUCCEEDED(hr)) target_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
        return hr;
    }
    void EnsureLauncherIconBitmap() {
        if (launcherIconBitmap_ || !target_) return;
        HICON icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
        if (!icon) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = 32;
        info.bmiHeader.biHeight = -32;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr;
        HBITMAP dib = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        HDC memoryDc = CreateCompatibleDC(nullptr);
        if (dib && memoryDc && pixels) {
            HGDIOBJ previous = SelectObject(memoryDc, dib);
            std::memset(pixels, 0, 32u * 32u * 4u);
            DrawIconEx(memoryDc, 0, 0, icon, 32, 32, 0, nullptr, DI_NORMAL);
            target_->CreateBitmap(D2D1::SizeU(32, 32), pixels, 32u * 4u,
                D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                launcherIconBitmap_.GetAddressOf());
            SelectObject(memoryDc, previous);
        }
        if (memoryDc) DeleteDC(memoryDc);
        if (dib) DeleteObject(dib);
        DestroyIcon(icon);
    }
    void Fill(Rect r,Color c,float rad=0){ComPtr<ID2D1SolidColorBrush>b;if(FAILED(target_->CreateSolidColorBrush(Brush(c),&b)))return;auto q=D2D1::RectF(r.x,r.y,r.x+r.w,r.y+r.h);if(rad)target_->FillRoundedRectangle(D2D1::RoundedRect(q,rad,rad),b.Get());else target_->FillRectangle(q,b.Get());}
    void Stroke(Rect r,Color c,float rad=0){ComPtr<ID2D1SolidColorBrush>b;if(FAILED(target_->CreateSolidColorBrush(Brush(c),&b)))return;auto q=D2D1::RectF(r.x,r.y,r.x+r.w,r.y+r.h);if(rad)target_->DrawRoundedRectangle(D2D1::RoundedRect(q,rad,rad),b.Get(),1);else target_->DrawRectangle(q,b.Get(),1);}
    void Txt(const std::wstring& s, float x, float y, float w, float h, Color c, IDWriteTextFormat* f = nullptr) {
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(target_->CreateSolidColorBrush(Brush(c), &brush))) return;
        target_->DrawText(s.c_str(), static_cast<UINT32>(s.size()), f ? f : normal_.Get(),
            D2D1::RectF(x, y, x + w, y + h), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    float MeasureWrappedHeight(const std::wstring& s, float width, float lineHeight = 17.0f, IDWriteTextFormat* f = nullptr) {
        if (!writeFactory_ || s.empty()) return lineHeight;
        ComPtr<IDWriteTextLayout> layout;
        auto* format = f ? f : normal_.Get();
        if (FAILED(writeFactory_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format,
            std::max(1.0f, width), 2400.0f, layout.GetAddressOf()))) return lineHeight;
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(layout->GetMetrics(&metrics))) return lineHeight;
        return std::max<float>(lineHeight, static_cast<float>(std::ceil(metrics.height)) + 2.0f);
    }
    float TxtWrap(const std::wstring& s, float x, float y, float w, Color c, IDWriteTextFormat* f = nullptr, float lineHeight = 17.0f) {
        const float h = MeasureWrappedHeight(s, w, lineHeight, f);
        Txt(s, x, y, w, h + 2.0f, c, f);
        return h;
    }
    void TxtMid(const std::wstring& s, float x, float y, float w, float h, Color c, IDWriteTextFormat* f = nullptr, bool center = false) {
        if (!writeFactory_ || s.empty()) { Txt(s, x, y, w, h, c, f); return; }
        ComPtr<IDWriteTextLayout> layout;
        IDWriteTextFormat* format = f ? f : normal_.Get();
        if (FAILED(writeFactory_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format,
            std::max(1.0f, w), std::max(1.0f, h), layout.GetAddressOf()))) { Txt(s, x, y, w, h, c, f); return; }
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        layout->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(writeFactory_->CreateEllipsisTrimmingSign(format, ellipsis.GetAddressOf()))) {
            const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            layout->SetTrimming(&trimming, ellipsis.Get());
        }
        ComPtr<ID2D1SolidColorBrush> brush;
        if (SUCCEEDED(target_->CreateSolidColorBrush(Brush(c), &brush)))
            target_->DrawTextLayout(D2D1::Point2F(x, y), layout.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    std::wstring S(const wchar_t* ru, const wchar_t* en) const {
        if (lang_ == L"ru") return ru;
        if (lang_ == L"en") return en;
        const auto& catalog = RlmcLocalizationCatalog();
        auto it = catalog.find(ru);
        if (it == catalog.end()) return en;
        size_t index = lang_ == L"es" ? 0 : lang_ == L"de" ? 1 : lang_ == L"fr" ? 2 : 3;
        return it->second[index].empty() ? std::wstring(en) : it->second[index];
    }
    std::wstring LanguageCode() const { return lang_ == L"pt-BR" ? L"PT-BR" : lang_ == L"ru" ? L"RU" : lang_ == L"es" ? L"ES" : lang_ == L"de" ? L"DE" : lang_ == L"fr" ? L"FR" : L"EN"; }
    static std::wstring AppDataPath() {
        wchar_t value[32768]{}; DWORD n = GetEnvironmentVariableW(L"APPDATA", value, static_cast<DWORD>(std::size(value)));
        return n && n < std::size(value) ? std::wstring(value) : std::filesystem::current_path().wstring();
    }
    static std::wstring LocalAppDataPath() {
        wchar_t value[32768]{}; DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", value, static_cast<DWORD>(std::size(value)));
        return n && n < std::size(value) ? std::wstring(value) : AppDataPath();
    }
    static std::wstring ReadUtf8File(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary); if (!in) return {};
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (bytes.empty()) return {};
        int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        UINT codePage = CP_UTF8; DWORD flags = MB_ERR_INVALID_CHARS;
        if (count <= 0) { codePage = CP_ACP; flags = 0; count = MultiByteToWideChar(codePage, flags, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0); }
        if (count <= 0) return {};
        std::wstring result(static_cast<size_t>(count), L'\0');
        MultiByteToWideChar(codePage, flags, bytes.data(), static_cast<int>(bytes.size()), result.data(), count);
        return result;
    }
    static void WriteUtf8File(const std::filesystem::path& path, const std::wstring& value) {
        int count = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
        std::string bytes(static_cast<size_t>(std::max(0, count)), '\0');
        if (count > 0) WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), bytes.data(), count, nullptr, nullptr);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) throw std::runtime_error("Could not write UTF-8 file.");
    }
    static std::wstring LoadLanguage() {
        const auto path = std::filesystem::path(LocalAppDataPath()) / L"RLMC" / L"Launcher" / L"language.txt";
        std::ifstream in(path, std::ios::binary); std::string raw; if (in) std::getline(in, raw);
        std::wstring value(raw.begin(), raw.end());
        std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
        if (value == L"ru" || value == L"en" || value == L"es" || value == L"de" || value == L"fr") return value;
        if (value == L"pt-br") return L"pt-BR";
        return L"en";
    }
    void SaveLanguage() const {
        try {
            auto directory = std::filesystem::path(LocalAppDataPath()) / L"RLMC" / L"Launcher"; std::filesystem::create_directories(directory);
            std::string code; for (wchar_t ch : lang_) code.push_back(static_cast<char>(ch));
            const auto path = directory / L"language.txt"; auto temp = path; temp += L".tmp";
            { std::ofstream out(temp, std::ios::binary | std::ios::trunc); out << code << "\n"; if (!out) throw std::runtime_error("Could not save the selected language."); }
            if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { DeleteFileW(temp.c_str()); throw std::runtime_error("Could not replace the language preference file."); }
        } catch (...) {}
    }
    HRESULT CreateTextFormats() {
        if (!writeFactory_) return E_FAIL;
        const wchar_t* locale = lang_ == L"ru" ? L"ru-RU" : lang_ == L"es" ? L"es-ES" : lang_ == L"de" ? L"de-DE" : lang_ == L"fr" ? L"fr-FR" : lang_ == L"pt-BR" ? L"pt-BR" : L"en-US";
        normal_.Reset(); semi_.Reset(); title_.Reset(); tiny_.Reset();
        auto make = [&](float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out) {
            return writeFactory_->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, size, locale, out.GetAddressOf());
        };
        HRESULT hr = make(13.0f, DWRITE_FONT_WEIGHT_NORMAL, normal_); if (FAILED(hr)) return hr;
        hr = make(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, semi_); if (FAILED(hr)) return hr;
        hr = make(25.0f, DWRITE_FONT_WEIGHT_BOLD, title_); if (FAILED(hr)) return hr;
        hr = make(10.0f, DWRITE_FONT_WEIGHT_BOLD, tiny_); if (FAILED(hr)) return hr;
        normal_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        semi_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        title_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        tiny_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        return S_OK;
    }
    static std::filesystem::path PreferencesDirectory() { return std::filesystem::path(AppDataPath()) / L"RLMC" / L"Launcher"; }
    void LoadLaunchProgress() {
        launchDone_.fill(false);
        std::ifstream in(PreferencesDirectory() / L"launch-progress.txt", std::ios::binary);
        std::string value; if (in) std::getline(in, value);
        for (size_t i = 0; i < launchDone_.size() && i < value.size(); ++i) launchDone_[i] = value[i] == '1';
    }
    void SaveLaunchProgress() const {
        try {
            std::filesystem::create_directories(PreferencesDirectory());
            std::string value; for (bool done : launchDone_) value += done ? '1' : '0';
            std::ofstream out(PreferencesDirectory() / L"launch-progress.txt", std::ios::binary | std::ios::trunc); out << value << "\n";
        } catch (...) {}
    }
    static std::wstring JsonStringValue(const std::string& json, const std::string& key) {
        const std::string marker="\""+key+"\""; size_t p=json.find(marker); if(p==std::string::npos)return {};
        p=json.find(':',p+marker.size()); if(p==std::string::npos)return {};
        ++p; while(p<json.size()&&(json[p]==' '||json[p]=='\t'||json[p]=='\r'||json[p]=='\n'))++p;
        if(p>=json.size()||json[p]!='\"')return {};
        std::wstring result; std::string utf8;
        auto flush=[&](){if(utf8.empty())return;int n=MultiByteToWideChar(CP_UTF8,0,utf8.data(),static_cast<int>(utf8.size()),nullptr,0);if(n>0){size_t old=result.size();result.resize(old+static_cast<size_t>(n));MultiByteToWideChar(CP_UTF8,0,utf8.data(),static_cast<int>(utf8.size()),result.data()+old,n);}else result.append(utf8.begin(),utf8.end());utf8.clear();};
        for(++p;p<json.size();++p){char c=json[p];if(c=='\"'){flush();return result;}if(c=='\\'&&p+1<json.size()){char n=json[++p];if(n=='u'&&p+4<json.size()){flush();unsigned value=0;bool valid=true;for(int j=0;j<4;++j){char h=json[p+1+j];value<<=4;if(h>='0'&&h<='9')value|=static_cast<unsigned>(h-'0');else if(h>='a'&&h<='f')value|=static_cast<unsigned>(h-'a'+10);else if(h>='A'&&h<='F')value|=static_cast<unsigned>(h-'A'+10);else valid=false;}if(valid)result.push_back(static_cast<wchar_t>(value));p+=4;}else if(n=='\\'||n=='\"'||n=='/')utf8.push_back(n);else if(n=='n')utf8.push_back('\n');else if(n=='r')utf8.push_back('\r');else if(n=='t')utf8.push_back('\t');else{utf8.push_back('\\');utf8.push_back(n);}}else utf8.push_back(c);}
        flush();return result;
    }
    static int JsonIntValue(const std::string& json, const std::string& key, int fallback) {
        const std::string marker="\""+key+"\"";size_t p=json.find(marker);if(p==std::string::npos)return fallback;p=json.find(':',p+marker.size());if(p==std::string::npos)return fallback;try{return std::stoi(json.substr(p+1));}catch(...){return fallback;}
    }
    void LoadInstallProgress() {
        std::ifstream in(PreferencesDirectory() / L"install-progress.txt", std::ios::binary);
        std::string line;
        if (in) {
            if (std::getline(in, line)) { try { installStep_ = std::clamp(std::stoi(line), 0, 9); } catch (...) {} }
            if (std::getline(in, line)) installRoute_ = line == "Prism" ? L"Prism" : line == "Manual" ? L"Manual" : L"";
            if (std::getline(in, line)) rocketLeaguePath_.assign(line.begin(), line.end());
            if (std::getline(in, line)) bakkesPluginsPath_.assign(line.begin(), line.end());
        } else {
            std::ifstream settings(PreferencesDirectory().parent_path()/L"launcher-settings.json",std::ios::binary);
            std::string json((std::istreambuf_iterator<char>(settings)),std::istreambuf_iterator<char>());
            installStep_=std::clamp(JsonIntValue(json,"InstallCurrentStep",installStep_),0,9);
            const int oldStepVersion=JsonIntValue(json,"InstallStepVersion",0);if(oldStepVersion<2&&installStep_>=5)installStep_=std::min(9,installStep_+1);
            const auto route=JsonStringValue(json,"MinecraftInstallRoute");if(route==L"Prism"||route==L"Manual")installRoute_=route;
            rocketLeaguePath_=JsonStringValue(json,"RocketLeagueBinPath");bakkesPluginsPath_=JsonStringValue(json,"BakkesPluginsPath");
        }
        if (rocketLeaguePath_.empty()) {
            wchar_t pf86[MAX_PATH]{}, pf[MAX_PATH]{}; GetEnvironmentVariableW(L"ProgramFiles(x86)",pf86,MAX_PATH); GetEnvironmentVariableW(L"ProgramFiles",pf,MAX_PATH);
            std::vector<std::filesystem::path> candidates;
            if(*pf86){candidates.emplace_back(std::filesystem::path(pf86)/L"Steam"/L"steamapps"/L"common"/L"rocketleague"/L"Binaries"/L"Win64");candidates.emplace_back(std::filesystem::path(pf86)/L"Epic Games"/L"rocketleague"/L"Binaries"/L"Win64");}
            if(*pf){candidates.emplace_back(std::filesystem::path(pf)/L"Epic Games"/L"RocketLeague"/L"Binaries"/L"Win64");}
            for(const auto& candidate:candidates)if(std::filesystem::exists(candidate/L"RocketLeague.exe")){rocketLeaguePath_=candidate.wstring();break;}
        }
        if (bakkesPluginsPath_.empty()) { auto defaultPlugins=std::filesystem::path(AppDataPath())/L"bakkesmod"/L"bakkesmod"/L"plugins"; if(std::filesystem::exists(defaultPlugins))bakkesPluginsPath_=defaultPlugins.wstring(); }
        auto paths=ReadUtf8File(PreferencesDirectory()/L"install-paths.txt"); if(!paths.empty()){auto split=paths.find(L'\n');if(split!=std::wstring::npos){rocketLeaguePath_=paths.substr(0,split);bakkesPluginsPath_=paths.substr(split+1);}}
    }
    void LoadLaunchWizard() {
        std::ifstream in(PreferencesDirectory() / L"launch-wizard.txt", std::ios::binary); std::string a,b,c;
        if (std::getline(in,a)) { try { launchStep_=std::clamp(std::stoi(a),0,8); } catch(...){} }
        if (std::getline(in,b)) { try { launchSide_=std::clamp(std::stoi(b),0,2); } catch(...){} }
        if (std::getline(in,c)) { try { launchRole_=std::clamp(std::stoi(c),0,2); } catch(...){} }
    }
    void SaveLaunchWizard() const { try { std::filesystem::create_directories(PreferencesDirectory()); std::ofstream out(PreferencesDirectory()/L"launch-wizard.txt",std::ios::binary|std::ios::trunc); out<<launchStep_<<"\n"<<launchSide_<<"\n"<<launchRole_<<"\n"; } catch(...){} }
    void SaveInstallProgress() const {
        try {
            std::filesystem::create_directories(PreferencesDirectory());
            std::ofstream out(PreferencesDirectory() / L"install-progress.txt", std::ios::binary | std::ios::trunc);
            auto narrow = [](const std::wstring& value) { std::string result; for (wchar_t ch : value) result.push_back(ch < 128 ? static_cast<char>(ch) : '?'); return result; };
            out << installStep_ << "\n" << (installRoute_ == L"Prism" ? "Prism" : installRoute_ == L"Manual" ? "Manual" : "") << "\n";
            out << narrow(rocketLeaguePath_) << "\n" << narrow(bakkesPluginsPath_) << "\n";
            WriteUtf8File(PreferencesDirectory()/L"install-paths.txt",rocketLeaguePath_+L"\n"+bakkesPluginsPath_);
        } catch (...) {}
    }
    bool LoadAutoStartRouter() const {
        std::ifstream in(PreferencesDirectory().parent_path() / L"launcher-settings.json", std::ios::binary);
        std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto key = json.find("\"AutoStartInputRouter\""); if (key == std::string::npos) return true;
        const auto colon = json.find(':', key); if (colon == std::string::npos) return true;
        size_t value = colon + 1; while (value < json.size() && (json[value] == ' ' || json[value] == '\t' || json[value] == '\r' || json[value] == '\n')) ++value;
        if (json.compare(value, 5, "false") == 0) return false;
        return true;
    }
    void LoadPauseHotkey() {
        pauseHotkeyVk_ = VK_F8; pauseHotkeyModifiers_ = 3;
        std::ifstream in(PreferencesDirectory().parent_path() / L"launcher-settings.json", std::ios::binary);
        std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto key = json.find("\"PauseHotkeyKey\"");
        if (key != std::string::npos) {
            const auto colon = json.find(':', key); const auto quote = colon == std::string::npos ? std::string::npos : json.find('\"', colon + 1);
            const auto end = quote == std::string::npos ? std::string::npos : json.find('\"', quote + 1);
            if (quote != std::string::npos && end != std::string::npos) {
                std::string name = json.substr(quote + 1, end - quote - 1);
                for (char& ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                if (name.size() >= 2 && name[0] == 'F') { try { int n = std::stoi(name.substr(1)); if (n >= 1 && n <= 24) pauseHotkeyVk_ = VK_F1 + n - 1; } catch (...) {} }
                else if (name.size() == 1) { SHORT mapped = VkKeyScanW(static_cast<WCHAR>(name[0])); if (mapped != -1) pauseHotkeyVk_ = LOBYTE(mapped); }
                else if (name.size()==2&&name[0]=='D'&&name[1]>='0'&&name[1]<='9') pauseHotkeyVk_='0'+(name[1]-'0');
                else if (name.size()==7&&name.rfind("NUMPAD",0)==0&&name[6]>='0'&&name[6]<='9') pauseHotkeyVk_=VK_NUMPAD0+(name[6]-'0');
                else if (name == "SPACE") pauseHotkeyVk_ = VK_SPACE;
                else if (name == "TAB") pauseHotkeyVk_ = VK_TAB;
                else if (name == "PAUSE") pauseHotkeyVk_ = VK_PAUSE;
                else if (name == "CAPSLOCK") pauseHotkeyVk_ = VK_CAPITAL;
                else if (name == "SNAPSHOT") pauseHotkeyVk_ = VK_SNAPSHOT;
                else if (name == "SCROLL") pauseHotkeyVk_ = VK_SCROLL;
                else if (name == "NUMLOCK") pauseHotkeyVk_ = VK_NUMLOCK;
                else if (name == "LEFT") pauseHotkeyVk_ = VK_LEFT;
                else if (name == "UP") pauseHotkeyVk_ = VK_UP;
                else if (name == "RIGHT") pauseHotkeyVk_ = VK_RIGHT;
                else if (name == "DOWN") pauseHotkeyVk_ = VK_DOWN;
                else if (name == "BACK") pauseHotkeyVk_ = VK_BACK;
                else if (name == "INSERT") pauseHotkeyVk_ = VK_INSERT;
                else if (name == "DELETE") pauseHotkeyVk_ = VK_DELETE;
                else if (name == "HOME") pauseHotkeyVk_ = VK_HOME;
                else if (name == "END") pauseHotkeyVk_ = VK_END;
                else if (name == "PAGEUP") pauseHotkeyVk_ = VK_PRIOR;
                else if (name == "PAGEDOWN") pauseHotkeyVk_ = VK_NEXT;
                else if (name == "ESCAPE") pauseHotkeyVk_ = VK_ESCAPE;
                else if (name == "BACKSPACE") pauseHotkeyVk_ = VK_BACK;
                else if (name == "ENTER") pauseHotkeyVk_ = VK_RETURN;
                else if (name == "MULTIPLY") pauseHotkeyVk_ = VK_MULTIPLY;
                else if (name == "ADD") pauseHotkeyVk_ = VK_ADD;
                else if (name == "SEPARATOR") pauseHotkeyVk_ = VK_SEPARATOR;
                else if (name == "SUBTRACT") pauseHotkeyVk_ = VK_SUBTRACT;
                else if (name == "DECIMAL") pauseHotkeyVk_ = VK_DECIMAL;
                else if (name == "DIVIDE") pauseHotkeyVk_ = VK_DIVIDE;
                else if (name == "CLEAR") pauseHotkeyVk_ = VK_CLEAR;
                else if (name == "SELECT") pauseHotkeyVk_ = VK_SELECT;
                else if (name == "PRINT") pauseHotkeyVk_ = VK_PRINT;
                else if (name == "EXECUTE") pauseHotkeyVk_ = VK_EXECUTE;
                else if (name == "HELP") pauseHotkeyVk_ = VK_HELP;
                else if (name == "APPS") pauseHotkeyVk_ = VK_APPS;
                else if (name == "SLEEP") pauseHotkeyVk_ = VK_SLEEP;
                else if (name == "OEM1") pauseHotkeyVk_ = VK_OEM_1;
                else if (name == "OEMPLUS") pauseHotkeyVk_ = VK_OEM_PLUS;
                else if (name == "OEMCOMMA") pauseHotkeyVk_ = VK_OEM_COMMA;
                else if (name == "OEMMINUS") pauseHotkeyVk_ = VK_OEM_MINUS;
                else if (name == "OEMPERIOD") pauseHotkeyVk_ = VK_OEM_PERIOD;
                else if (name == "OEM2") pauseHotkeyVk_ = VK_OEM_2;
                else if (name == "OEM3") pauseHotkeyVk_ = VK_OEM_3;
                else if (name == "OEM4") pauseHotkeyVk_ = VK_OEM_4;
                else if (name == "OEM5") pauseHotkeyVk_ = VK_OEM_5;
                else if (name == "OEM6") pauseHotkeyVk_ = VK_OEM_6;
                else if (name == "OEM7") pauseHotkeyVk_ = VK_OEM_7;
                else if (name == "OEM8") pauseHotkeyVk_ = VK_OEM_8;
                else if (name == "OEM102") pauseHotkeyVk_ = VK_OEM_102;
                else if (name == "BROWSERBACK") pauseHotkeyVk_ = VK_BROWSER_BACK;
                else if (name == "BROWSERFORWARD") pauseHotkeyVk_ = VK_BROWSER_FORWARD;
                else if (name == "BROWSERREFRESH") pauseHotkeyVk_ = VK_BROWSER_REFRESH;
                else if (name == "BROWSERSTOP") pauseHotkeyVk_ = VK_BROWSER_STOP;
                else if (name == "BROWSERSEARCH") pauseHotkeyVk_ = VK_BROWSER_SEARCH;
                else if (name == "BROWSERFAVORITES") pauseHotkeyVk_ = VK_BROWSER_FAVORITES;
                else if (name == "BROWSERHOME") pauseHotkeyVk_ = VK_BROWSER_HOME;
                else if (name == "VOLUMEMUTE") pauseHotkeyVk_ = VK_VOLUME_MUTE;
                else if (name == "VOLUMEDOWN") pauseHotkeyVk_ = VK_VOLUME_DOWN;
                else if (name == "VOLUMEUP") pauseHotkeyVk_ = VK_VOLUME_UP;
                else if (name == "MEDIANEXTTRACK") pauseHotkeyVk_ = VK_MEDIA_NEXT_TRACK;
                else if (name == "MEDIAPREVIOUSTRACK") pauseHotkeyVk_ = VK_MEDIA_PREV_TRACK;
                else if (name == "MEDIASTOP") pauseHotkeyVk_ = VK_MEDIA_STOP;
                else if (name == "MEDIAPLAYPAUSE") pauseHotkeyVk_ = VK_MEDIA_PLAY_PAUSE;
                else if (name == "LAUNCHMAIL") pauseHotkeyVk_ = VK_LAUNCH_MAIL;
                else if (name == "SELECTMEDIA") pauseHotkeyVk_ = VK_LAUNCH_MEDIA_SELECT;
                else if (name == "LAUNCHAPPLICATION1") pauseHotkeyVk_ = VK_LAUNCH_APP1;
                else if (name == "LAUNCHAPPLICATION2") pauseHotkeyVk_ = VK_LAUNCH_APP2;
            }
        }
        const auto modsKey = json.find("\"PauseHotkeyModifiers\"");
        if (modsKey != std::string::npos) {
            const auto colon = json.find(':', modsKey); if (colon != std::string::npos) { char* end{}; long value = std::strtol(json.c_str() + colon + 1, &end, 10); if (end != json.c_str() + colon + 1 && value >= 0 && value <= 7) pauseHotkeyModifiers_ = static_cast<int>(value); }
        }
    }
    std::wstring PauseHotkeyDisplay() const {
        std::wstring value;
        if (pauseHotkeyModifiers_ & 1) value += L"Ctrl+";
        if (pauseHotkeyModifiers_ & 2) value += L"Shift+";
        if (pauseHotkeyModifiers_ & 4) value += L"Alt+";
        value += VirtualKeyName(pauseHotkeyVk_);
        return value;
    }
    void SaveAutoStartRouter() const {
        try {
            const auto directory = PreferencesDirectory().parent_path(); std::filesystem::create_directories(directory);
            const auto path = directory / L"launcher-settings.json"; std::string json;
            { std::ifstream in(path, std::ios::binary); json.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
            const std::string value = autoStartRouter_ ? "true" : "false";
            const auto key = json.find("\"AutoStartInputRouter\"");
            if (key != std::string::npos) {
                const auto colon = json.find(':', key); if (colon == std::string::npos) return;
                size_t begin = colon + 1; while (begin < json.size() && (json[begin] == ' ' || json[begin] == '\t' || json[begin] == '\r' || json[begin] == '\n')) ++begin;
                size_t end = begin; while (end < json.size() && ((json[end] >= 'a' && json[end] <= 'z') || (json[end] >= 'A' && json[end] <= 'Z'))) ++end;
                if (end == begin) return; json.replace(begin, end - begin, value);
            } else {
                const auto close = json.find_last_of('}');
                if (close == std::string::npos) { if (!json.empty()) return; json = "{\n  \"AutoStartInputRouter\": " + value + "\n}\n"; }
                else {
                    size_t last = close; while (last > 0 && (json[last - 1] == ' ' || json[last - 1] == '\t' || json[last - 1] == '\r' || json[last - 1] == '\n')) --last;
                    const bool empty = last > 0 && json[last - 1] == '{';
                    json.insert(close, std::string(empty ? "\n  \"AutoStartInputRouter\": " : ",\n  \"AutoStartInputRouter\": ") + value + "\n");
                }
            }
            auto temp = path; temp += L".tmp"; { std::ofstream out(temp, std::ios::binary | std::ios::trunc); out.write(json.data(), static_cast<std::streamsize>(json.size())); if (!out) throw std::runtime_error("Could not save launcher preferences."); }
            if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { DeleteFileW(temp.c_str()); throw std::runtime_error("Could not replace launcher preferences."); }
        } catch (...) {}
    }
    bool SavePauseHotkey() const {
        try {
            const auto directory = PreferencesDirectory().parent_path();
            std::filesystem::create_directories(directory);
            const auto path = directory / L"launcher-settings.json";
            std::string json;
            { std::ifstream in(path, std::ios::binary); json.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
            std::string key;
            if (pauseHotkeyVk_ >= VK_F1 && pauseHotkeyVk_ <= VK_F24) key = "F" + std::to_string(pauseHotkeyVk_ - VK_F1 + 1);
            else if (pauseHotkeyVk_ >= 'A' && pauseHotkeyVk_ <= 'Z') key.push_back(static_cast<char>(pauseHotkeyVk_));
            else if (pauseHotkeyVk_ >= '0' && pauseHotkeyVk_ <= '9') key = "D" + std::string(1,static_cast<char>(pauseHotkeyVk_));
            else if (pauseHotkeyVk_ == VK_SPACE) key = "Space";
            else if (pauseHotkeyVk_ == VK_TAB) key = "Tab";
            else if (pauseHotkeyVk_ == VK_PAUSE) key = "Pause";
            else if (pauseHotkeyVk_ == VK_CAPITAL) key = "CapsLock";
            else if (pauseHotkeyVk_ == VK_SNAPSHOT) key = "Snapshot";
            else if (pauseHotkeyVk_ == VK_SCROLL) key = "Scroll";
            else if (pauseHotkeyVk_ == VK_NUMLOCK) key = "NumLock";
            else if (pauseHotkeyVk_ == VK_LEFT) key = "Left";
            else if (pauseHotkeyVk_ == VK_UP) key = "Up";
            else if (pauseHotkeyVk_ == VK_RIGHT) key = "Right";
            else if (pauseHotkeyVk_ == VK_DOWN) key = "Down";
            else if (pauseHotkeyVk_ == VK_INSERT) key = "Insert";
            else if (pauseHotkeyVk_ == VK_DELETE) key = "Delete";
            else if (pauseHotkeyVk_ == VK_HOME) key = "Home";
            else if (pauseHotkeyVk_ == VK_END) key = "End";
            else if (pauseHotkeyVk_ == VK_PRIOR) key = "PageUp";
            else if (pauseHotkeyVk_ == VK_NEXT) key = "PageDown";
            else if (pauseHotkeyVk_ == VK_ESCAPE) key = "Escape";
            else if (pauseHotkeyVk_ == VK_BACK) key = "Back";
            else if (pauseHotkeyVk_ == VK_RETURN) key = "Enter";
            else if (pauseHotkeyVk_ >= VK_NUMPAD0 && pauseHotkeyVk_ <= VK_NUMPAD9) key = "NumPad" + std::to_string(pauseHotkeyVk_ - VK_NUMPAD0);
            else if (pauseHotkeyVk_ == VK_MULTIPLY) key="Multiply"; else if (pauseHotkeyVk_ == VK_ADD) key="Add";
            else if (pauseHotkeyVk_ == VK_SEPARATOR) key="Separator"; else if (pauseHotkeyVk_ == VK_SUBTRACT) key="Subtract";
            else if (pauseHotkeyVk_ == VK_DECIMAL) key="Decimal"; else if (pauseHotkeyVk_ == VK_DIVIDE) key="Divide";
            else if (pauseHotkeyVk_ == VK_CLEAR) key="Clear"; else if (pauseHotkeyVk_ == VK_SELECT) key="Select";
            else if (pauseHotkeyVk_ == VK_PRINT) key="Print"; else if (pauseHotkeyVk_ == VK_EXECUTE) key="Execute";
            else if (pauseHotkeyVk_ == VK_HELP) key="Help"; else if (pauseHotkeyVk_ == VK_APPS) key="Apps";
            else if (pauseHotkeyVk_ == VK_SLEEP) key="Sleep";
            else if (pauseHotkeyVk_ == VK_OEM_1) key="Oem1"; else if (pauseHotkeyVk_ == VK_OEM_PLUS) key="OemPlus";
            else if (pauseHotkeyVk_ == VK_OEM_COMMA) key="OemComma"; else if (pauseHotkeyVk_ == VK_OEM_MINUS) key="OemMinus";
            else if (pauseHotkeyVk_ == VK_OEM_PERIOD) key="OemPeriod"; else if (pauseHotkeyVk_ == VK_OEM_2) key="Oem2";
            else if (pauseHotkeyVk_ == VK_OEM_3) key="Oem3"; else if (pauseHotkeyVk_ == VK_OEM_4) key="Oem4";
            else if (pauseHotkeyVk_ == VK_OEM_5) key="Oem5"; else if (pauseHotkeyVk_ == VK_OEM_6) key="Oem6";
            else if (pauseHotkeyVk_ == VK_OEM_7) key="Oem7"; else if (pauseHotkeyVk_ == VK_OEM_8) key="Oem8";
            else if (pauseHotkeyVk_ == VK_OEM_102) key="Oem102";
            else if (pauseHotkeyVk_ == VK_BROWSER_BACK) key="BrowserBack"; else if (pauseHotkeyVk_ == VK_BROWSER_FORWARD) key="BrowserForward";
            else if (pauseHotkeyVk_ == VK_BROWSER_REFRESH) key="BrowserRefresh"; else if (pauseHotkeyVk_ == VK_BROWSER_STOP) key="BrowserStop";
            else if (pauseHotkeyVk_ == VK_BROWSER_SEARCH) key="BrowserSearch"; else if (pauseHotkeyVk_ == VK_BROWSER_FAVORITES) key="BrowserFavorites";
            else if (pauseHotkeyVk_ == VK_BROWSER_HOME) key="BrowserHome"; else if (pauseHotkeyVk_ == VK_VOLUME_MUTE) key="VolumeMute";
            else if (pauseHotkeyVk_ == VK_VOLUME_DOWN) key="VolumeDown"; else if (pauseHotkeyVk_ == VK_VOLUME_UP) key="VolumeUp";
            else if (pauseHotkeyVk_ == VK_MEDIA_NEXT_TRACK) key="MediaNextTrack"; else if (pauseHotkeyVk_ == VK_MEDIA_PREV_TRACK) key="MediaPreviousTrack";
            else if (pauseHotkeyVk_ == VK_MEDIA_STOP) key="MediaStop"; else if (pauseHotkeyVk_ == VK_MEDIA_PLAY_PAUSE) key="MediaPlayPause";
            else if (pauseHotkeyVk_ == VK_LAUNCH_MAIL) key="LaunchMail"; else if (pauseHotkeyVk_ == VK_LAUNCH_MEDIA_SELECT) key="SelectMedia";
            else if (pauseHotkeyVk_ == VK_LAUNCH_APP1) key="LaunchApplication1"; else if (pauseHotkeyVk_ == VK_LAUNCH_APP2) key="LaunchApplication2";
            else key = "F8";
            auto setString = [&](const std::string& name, const std::string& value) {
                const std::string marker = "\"" + name + "\"";
                const auto at = json.find(marker);
                if (at != std::string::npos) { const auto colon=json.find(':',at+marker.size()); const auto q=colon==std::string::npos?colon:json.find('\"',colon+1); const auto e=q==std::string::npos?q:json.find('\"',q+1); if(q!=std::string::npos&&e!=std::string::npos) json.replace(q+1,e-q-1,value); }
                else { const auto close=json.find_last_of('}'); if(close==std::string::npos) json="{\n  \""+name+"\": \""+value+"\"\n}\n"; else json.insert(close, ",\n  \""+name+"\": \""+value+"\"\n"); }
            };
            auto setInt = [&](const std::string& name, int value) {
                const std::string marker = "\"" + name + "\""; const auto at=json.find(marker);
                if(at!=std::string::npos){const auto colon=json.find(':',at+marker.size());if(colon!=std::string::npos){size_t b=colon+1;while(b<json.size()&&isspace(static_cast<unsigned char>(json[b])))++b;size_t e=b;while(e<json.size()&&isdigit(static_cast<unsigned char>(json[e])))++e;json.replace(b,e-b,std::to_string(value));}}
                else {const auto close=json.find_last_of('}');if(close==std::string::npos)json="{\n  \""+name+"\": "+std::to_string(value)+"\n}\n";else json.insert(close,",\n  \""+name+"\": "+std::to_string(value)+"\n");}
            };
            setString("PauseHotkeyKey", key); setInt("PauseHotkeyModifiers", pauseHotkeyModifiers_);
            auto temp=path;temp+=L".tmp";{std::ofstream out(temp,std::ios::binary|std::ios::trunc);out.write(json.data(),static_cast<std::streamsize>(json.size()));if(!out)throw std::runtime_error("Could not save pause shortcut.");}
            if(!MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)){DeleteFileW(temp.c_str());throw std::runtime_error("Could not update pause shortcut settings.");}
            return true;
        } catch (...) { return false; }
    }
    std::wstring VirtualKeyName(int vk) const {
        if(vk>=VK_F1&&vk<=VK_F24)return L"F"+std::to_wstring(vk-VK_F1+1);
        if((vk>='A'&&vk<='Z')||(vk>='0'&&vk<='9'))return std::wstring(1,static_cast<wchar_t>(vk));
        if(vk>=VK_NUMPAD0&&vk<=VK_NUMPAD9)return L"NumPad"+std::to_wstring(vk-VK_NUMPAD0);
        if(vk==VK_SPACE)return S(L"Пробел",L"Space"); if(vk==VK_TAB)return L"Tab"; if(vk==VK_PAUSE)return L"Pause"; if(vk==VK_CAPITAL)return L"CapsLock"; if(vk==VK_SNAPSHOT)return L"PrintScreen"; if(vk==VK_SCROLL)return L"Scroll"; if(vk==VK_NUMLOCK)return L"NumLock"; if(vk==VK_INSERT)return L"Insert";
        if(vk==VK_DELETE)return L"Delete"; if(vk==VK_HOME)return L"Home"; if(vk==VK_END)return L"End";
        if(vk==VK_PRIOR)return L"PageUp"; if(vk==VK_NEXT)return L"PageDown"; if(vk==VK_LEFT)return L"Left"; if(vk==VK_UP)return L"Up"; if(vk==VK_RIGHT)return L"Right"; if(vk==VK_DOWN)return L"Down"; if(vk==VK_RETURN)return L"Enter";
        if(vk==VK_BACK)return L"Backspace"; if(vk==VK_ESCAPE)return L"Escape";
        wchar_t keyName[128]{};const UINT scan=MapVirtualKeyW(static_cast<UINT>(vk),MAPVK_VK_TO_VSC);if(scan){const LONG keyParam=static_cast<LONG>(scan<<16);const int n=GetKeyNameTextW(keyParam,keyName,static_cast<int>(std::size(keyName)));if(n>0)return keyName;}return L"F8";
    }
    void CapturePauseHotkey(int vk) {
        if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) return;
        int mods=0; if(GetKeyState(VK_CONTROL)&0x8000)mods|=1; if(GetKeyState(VK_SHIFT)&0x8000)mods|=2; if(GetKeyState(VK_MENU)&0x8000)mods|=4;
        if (vk == VK_ESCAPE && mods == 0) { capturingHotkey_ = false; hotkeyCaptureStatus_ = S(L"Изменение отменено", L"Shortcut change cancelled"); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (!mods) { hotkeyCaptureStatus_=S(L"Добавь Ctrl, Shift или Alt к клавише. Esc — отмена.",L"Add Ctrl, Shift or Alt. Esc cancels."); InvalidateRect(hwnd_,nullptr,FALSE); return; }
        const bool supported=(vk>=VK_F1&&vk<=VK_F24)||(vk>='A'&&vk<='Z')||(vk>='0'&&vk<='9')||(vk>=VK_NUMPAD0&&vk<=VK_DIVIDE)||vk==VK_SPACE||vk==VK_TAB||vk==VK_PAUSE||vk==VK_CAPITAL||vk==VK_SNAPSHOT||vk==VK_SCROLL||vk==VK_NUMLOCK||vk==VK_INSERT||vk==VK_DELETE||vk==VK_HOME||vk==VK_END||vk==VK_PRIOR||vk==VK_NEXT||vk==VK_LEFT||vk==VK_UP||vk==VK_RIGHT||vk==VK_DOWN||vk==VK_ESCAPE||vk==VK_BACK||vk==VK_RETURN||vk==VK_CLEAR||vk==VK_SELECT||vk==VK_PRINT||vk==VK_EXECUTE||vk==VK_HELP||vk==VK_APPS||vk==VK_SLEEP||(vk>=VK_OEM_1&&vk<=VK_OEM_8)||vk==VK_OEM_102||(vk>=VK_BROWSER_BACK&&vk<=VK_BROWSER_HOME)||(vk>=VK_VOLUME_MUTE&&vk<=VK_VOLUME_UP)||(vk>=VK_MEDIA_NEXT_TRACK&&vk<=VK_MEDIA_PLAY_PAUSE)||vk==VK_LAUNCH_MAIL||vk==VK_LAUNCH_MEDIA_SELECT||vk==VK_LAUNCH_APP1||vk==VK_LAUNCH_APP2;
        if(!supported){hotkeyCaptureStatus_=S(L"Эта клавиша не поддерживается. Используй F1–F24, буквы, цифры или системные клавиши из списка.",L"This key is not supported. Use F1–F24, letters, digits or a supported system key.");InvalidateRect(hwnd_,nullptr,FALSE);return;}
        const int oldVk=pauseHotkeyVk_,oldMods=pauseHotkeyModifiers_;pauseHotkeyVk_=vk;pauseHotkeyModifiers_=mods;capturingHotkey_=false;
        if(!SavePauseHotkey()){pauseHotkeyVk_=oldVk;pauseHotkeyModifiers_=oldMods;hotkeyCaptureStatus_=S(L"Не удалось сохранить сочетание. Проверь доступ к launcher-settings.json.",L"Could not save the shortcut. Check access to launcher-settings.json.");InvalidateRect(hwnd_,nullptr,FALSE);return;}
        if(routerRunning_){try{const auto cmd="HOTKEY "+std::to_string(vk)+" "+std::to_string(mods);const auto response=SendNamedPipeCommand(LR"(\\.\pipe\RLMCInputRouterControl_v2)",cmd,700);if(response!="OK HOTKEY")hotkeyCaptureStatus_=S(L"Сохранено, но Router не подтвердил сочетание",L"Saved, but Router did not confirm the shortcut");else hotkeyCaptureStatus_=S(L"Комбинация сохранена и применена",L"Shortcut saved and applied");}catch(...){hotkeyCaptureStatus_=S(L"Сохранено; применится при следующем запуске ввода",L"Saved; applies on next input start");}}
        else hotkeyCaptureStatus_=S(L"Комбинация сохранена",L"Shortcut saved");
        InvalidateRect(hwnd_,nullptr,FALSE);
    }
    static std::filesystem::path ExecutableDirectory() {
        wchar_t path[32768]{}; DWORD n = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
        return n && n < std::size(path) ? std::filesystem::path(path).parent_path() : std::filesystem::current_path();
    }
    std::filesystem::path EnsureRouterExecutable() {
        HMODULE module = GetModuleHandleW(nullptr); HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(101), RT_RCDATA);
        if (!resource) {
            const auto base = ExecutableDirectory();
            const std::array<std::filesystem::path, 4> candidates{{base / L"RLMCInputRouter.exe", base / L"tools" / L"RLMCInputRouter.exe", base.parent_path() / L"rlmc_input_router" / L"bin" / L"Release" / L"RLMCInputRouter.exe", base / L"rlmc_input_router" / L"bin" / L"Release" / L"RLMCInputRouter.exe"}};
            for (const auto& candidate : candidates) if (std::filesystem::exists(candidate)) return candidate;
            throw std::runtime_error("The Minecraft input component is not embedded in this launcher and was not found beside it. Rebuild with build_windows.bat.");
        }
        HGLOBAL loaded = LoadResource(module, resource); DWORD size = SizeofResource(module, resource); const auto* data = static_cast<const BYTE*>(LockResource(loaded));
        if (!data || size < 4096u) throw std::runtime_error("The embedded Minecraft input component is missing or invalid.");
        wchar_t local[32768]{}; DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, static_cast<DWORD>(std::size(local)));
        std::filesystem::path cache = n && n < std::size(local) ? std::filesystem::path(local) : std::filesystem::path(AppDataPath());
        cache /= L"RLMC"; cache /= L"Launcher"; cache /= L"Router"; cache /= L"0.1.43"; std::filesystem::create_directories(cache);
        const auto destination = cache / L"RLMCInputRouter.exe";
        bool same = false;
        try { if (std::filesystem::exists(destination) && std::filesystem::file_size(destination) == size) { std::ifstream in(destination, std::ios::binary); std::vector<char> existing((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()); same = existing.size() == size && std::equal(existing.begin(), existing.end(), reinterpret_cast<const char*>(data)); } } catch (...) {}
        if (!same) {
            auto temp = destination; temp += L".tmp"; { std::ofstream out(temp, std::ios::binary | std::ios::trunc); out.write(reinterpret_cast<const char*>(data), size); if (!out) throw std::runtime_error("Could not extract the Minecraft input component."); }
            if (!MoveFileExW(temp.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { DeleteFileW(temp.c_str()); throw std::runtime_error("Could not install the Minecraft input component into the local cache."); }
        }
        return destination;
    }
    void StartRouter(bool quiet = false) {
        if (routerProcess_ && WaitForSingleObject(routerProcess_, 0) == WAIT_TIMEOUT) { routerRunning_ = true; return; }
        if (routerProcess_) { CloseHandle(routerProcess_); routerProcess_ = nullptr; }
        if (routerJob_) { CloseHandle(routerJob_); routerJob_ = nullptr; }
        inputWarningShownThisRun_=false; lastMinecraftMode_=false; routerMinecraftMode_=false;
        try {
            if (WaitNamedPipeW(L"\\\\.\\pipe\\RLMCInputRouterControl_v2", 80)) {
                try { const auto ping = SendNamedPipeCommand(L"\\\\.\\pipe\\RLMCInputRouterControl_v2", "PING", 80); if (ping.rfind("OK RUNNING", 0) == 0) throw std::runtime_error("A separate Minecraft input process is already running. Close it before starting another instance."); } catch (const std::runtime_error& ex) { if (std::string(ex.what()).find("already running") != std::string::npos) throw; }
            }
            const auto executable = EnsureRouterExecutable();
            routerJob_ = CreateJobObjectW(nullptr, nullptr); if (!routerJob_) throw std::runtime_error("Could not create the Minecraft input lifetime job.");
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(routerJob_, JobObjectExtendedLimitInformation, &limits, static_cast<DWORD>(sizeof(limits)))) throw std::runtime_error("Could not configure automatic Minecraft input shutdown.");
            STARTUPINFOW startup{}; startup.cb = static_cast<DWORD>(sizeof(startup)); PROCESS_INFORMATION process{};
            std::wstring command = L"\"" + executable.wstring() + L"\""; std::vector<wchar_t> commandLine(command.begin(), command.end()); commandLine.push_back(L'\0');
            if (!CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, executable.parent_path().c_str(), &startup, &process)) throw std::runtime_error("Windows could not start the Minecraft input component.");
            if (!AssignProcessToJobObject(routerJob_, process.hProcess)) { TerminateProcess(process.hProcess, 1); CloseHandle(process.hThread); CloseHandle(process.hProcess); throw std::runtime_error("Could not bind the Minecraft input process lifetime to the launcher."); }
            routerProcess_ = process.hProcess;
            const DWORD resumeResult = ResumeThread(process.hThread); CloseHandle(process.hThread);
            if (resumeResult == static_cast<DWORD>(-1)) { TerminateProcess(routerProcess_, 1); throw std::runtime_error("Could not resume the Minecraft input process."); }
            bool ready = false;
            for (int attempt = 0; attempt < 100; ++attempt) {
                if (WaitForSingleObject(routerProcess_, 0) == WAIT_OBJECT_0) break;
                try { const auto ping = SendNamedPipeCommand(L"\\\\.\\pipe\\RLMCInputRouterControl_v2", "PING", 150); if (ping.rfind("OK RUNNING", 0) == 0) { ready = true; break; } } catch (...) {}
                Sleep(100);
            }
            if (!ready) { DWORD exitCode=STILL_ACTIVE; GetExitCodeProcess(routerProcess_, &exitCode); if(exitCode!=STILL_ACTIVE) throw std::runtime_error("The Minecraft input component exited before opening its control pipe (exit code "+std::to_string(exitCode)+"). Check %TEMP%\rlmc-input-router.log."); throw std::runtime_error("The Minecraft input component is running but its control pipe did not appear within 10 seconds. Check %TEMP%\rlmc-input-router.log and verify that security software did not block RLMCInputRouter.exe."); }
            const auto hotkeyCommand = "HOTKEY " + std::to_string(pauseHotkeyVk_) + " " + std::to_string(pauseHotkeyModifiers_);
            const auto hotkey = SendNamedPipeCommand(L"\\\\.\\pipe\\RLMCInputRouterControl_v2", hotkeyCommand, 700);
            if (hotkey != "OK HOTKEY") throw std::runtime_error("The Minecraft input component did not accept the configured pause shortcut.");
            routerRunning_ = true; routerPaused_ = false; routerMinecraftMode_=false; routerStatus_ = S(L"Ожидает включения режима Minecraft · клавиша паузы: ", L"Waiting for Minecraft mode · pause shortcut: ") + PauseHotkeyDisplay();
        } catch (const std::exception& ex) {
            if (routerProcess_) { TerminateProcess(routerProcess_, 1); WaitForSingleObject(routerProcess_, 1000); CloseHandle(routerProcess_); routerProcess_ = nullptr; }
            if (routerJob_) { CloseHandle(routerJob_); routerJob_ = nullptr; }
            routerRunning_ = false; routerPaused_ = false; routerMinecraftMode_=false;lastMinecraftMode_=false;
            std::wstring error(ex.what(), ex.what() + strlen(ex.what())); routerStatus_ = error;
            if (!quiet) ShowLauncherMessageBox(hwnd_, error.c_str(), L"RLMC", MB_OK | MB_ICONWARNING);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void StopRouter() {
        if (routerProcess_ && WaitForSingleObject(routerProcess_, 0) == WAIT_TIMEOUT) {
            try { SendNamedPipeCommand(L"\\\\.\\pipe\\RLMCInputRouterControl_v2", "STOP", 300); } catch (...) {}
            if (WaitForSingleObject(routerProcess_, 1200) == WAIT_TIMEOUT) TerminateProcess(routerProcess_, 1);
            WaitForSingleObject(routerProcess_, 1200);
        }
        if (routerProcess_) { CloseHandle(routerProcess_); routerProcess_ = nullptr; }
        if (routerJob_) { CloseHandle(routerJob_); routerJob_ = nullptr; }
        routerRunning_ = false; routerPaused_ = false; routerMinecraftMode_=false;lastMinecraftMode_=false;routerStatus_ = S(L"Передача ввода не запущена", L"Minecraft input is not running");
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void ToggleRouterPause() {
        if (!routerRunning_) { ShowLauncherMessageBox(hwnd_, S(L"Передача ввода сейчас не запущена.", L"Minecraft input is not running.").c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION); return; }
        try {
            const auto status=SendNamedPipeCommand(LR"(\\.\pipe\RLMCInputRouterControl_v2)","PING",350);
            if(status.rfind("OK RUNNING",0)!=0)throw std::runtime_error("Minecraft input is not responding.");
            const bool currentlyPaused=status.find("paused=1")!=std::string::npos;
            const auto result=SendNamedPipeCommand(LR"(\\.\pipe\RLMCInputRouterControl_v2)",currentlyPaused?"RESUME":"PAUSE",700);
            if(result.rfind("OK",0)!=0)throw std::runtime_error("Input Router did not confirm the pause state change.");
            routerPaused_=!currentlyPaused;
            if(currentlyPaused)FocusRocketLeagueWindow();
            PollState();
        }
        catch (const std::exception& ex) { routerStatus_ = std::wstring(ex.what(), ex.what() + strlen(ex.what())); routerMinecraftMode_=false;lastMinecraftMode_=false;ShowLauncherMessageBox(hwnd_, routerStatus_.c_str(), L"RLMC", MB_OK | MB_ICONWARNING); }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void Tick() {
        if(page_==Page::Input && GetTickCount64()-lastCameraRefreshMs_>5000)RefreshCameraSyncState();
        if(routerProcess_ && WaitForSingleObject(routerProcess_,0)==WAIT_OBJECT_0){DWORD exitCode=0;GetExitCodeProcess(routerProcess_,&exitCode);CloseHandle(routerProcess_);routerProcess_=nullptr;if(routerJob_){CloseHandle(routerJob_);routerJob_=nullptr;}routerRunning_=false;routerPaused_=false;routerMinecraftMode_=false;lastMinecraftMode_=false;routerStatus_=S(L"Передача ввода завершилась",L"Input forwarding stopped")+L" ("+std::to_wstring(exitCode)+L")";InvalidateRect(hwnd_,nullptr,FALSE);return;}
        if(!routerRunning_)return;
        try{
            const auto response=SendNamedPipeCommand(LR"(\\.\pipe\RLMCInputRouterControl_v2)","PING",180);
            if(response.rfind("OK RUNNING",0)!=0){routerStatus_=S(L"Процесс запущен, управляющий канал переподключается",L"Process is running; reconnecting to its control channel");routerMinecraftMode_=false;lastMinecraftMode_=false;InvalidateRect(hwnd_,nullptr,FALSE);return;}
            routerPaused_=response.find("paused=1")!=std::string::npos;
            routerMinecraftMode_=response.find("mode=1")!=std::string::npos;
            const bool entered=routerRunning_&&!routerPaused_&&routerMinecraftMode_&&!lastMinecraftMode_;
            lastMinecraftMode_=routerRunning_&&!routerPaused_&&routerMinecraftMode_;
            if(routerPaused_)routerStatus_=S(L"Пауза · обычный ввод Rocket League восстановлен",L"Paused · normal Rocket League input restored");
            else if(routerMinecraftMode_)routerStatus_=S(L"Minecraft получает управление · активный режим",L"Minecraft has control · active mode");
            else routerStatus_=S(L"Ожидает включения режима Minecraft",L"Waiting for Minecraft mode");
            if(entered&&!inputWarningShownThisRun_){inputWarningShownThisRun_=true;std::wstring warning=S(L"Input Router начал передавать клавиатуру и мышь в Minecraft. Пока режим активен, эти нажатия управляют Minecraft, а не Rocket League. Для временной паузы и возврата управления Rocket League нажми {hotkey}.",L"Input Router is now sending keyboard and mouse input to Minecraft. While this mode is active, your inputs control Minecraft instead of Rocket League. Press {hotkey} to pause forwarding and return control to Rocket League.");const auto token=warning.find(L"{hotkey}");if(token!=std::wstring::npos)warning.replace(token,8,PauseHotkeyDisplay());ShowLauncherMessageBox(hwnd_,warning.c_str(),S(L"Передача ввода в Minecraft включена",L"Minecraft input forwarding enabled").c_str(),MB_OK|MB_ICONWARNING|MB_TOPMOST);}
        }catch(...){routerStatus_=S(L"Процесс запущен, управляющий канал переподключается",L"Process is running; reconnecting to its control channel");}
        InvalidateRect(hwnd_,nullptr,FALSE);
    }
    static std::wstring BalancePath() { return AppDataPath() + L"\\bakkesmod\\bakkesmod\\data\\rlmc-balance.ini"; }
    static std::wstring Trim(std::wstring v) { const auto a = v.find_first_not_of(L" \t\r\n"); if (a == std::wstring::npos) return {}; const auto b = v.find_last_not_of(L" \t\r\n"); return v.substr(a, b - a + 1); }
    std::filesystem::path BalanceDefaultsPath() const {
        wchar_t exe[MAX_PATH]{}; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const auto exeDir = std::filesystem::path(exe).parent_path();
        // build\Release\RLMCLauncher.exe is two levels below the folder containing build_windows.bat.
        const auto besideBat = exeDir.parent_path().parent_path() / L"BalanceDefaults.ini";
        if (std::filesystem::exists(besideBat)) return besideBat;
        return exeDir / L"BalanceDefaults.ini";
    }
    void LoadBalanceDefaults() {
        for (size_t i=0;i<kBalanceParams.size();++i) defaultBalanceValues_[i]=kBalanceParams[i].def;
        try { std::wistringstream in(ReadUtf8File(BalanceDefaultsPath())); std::wstring line;
            while (std::getline(in,line)) { auto eq=line.find(L'='); if(eq==std::wstring::npos) continue; auto key=Trim(line.substr(0,eq)); auto raw=Trim(line.substr(eq+1)); auto comment=raw.find_first_of(L"#;"); if(comment!=std::wstring::npos) raw=Trim(raw.substr(0,comment)); wchar_t* tail{}; double v=std::wcstod(raw.c_str(),&tail); if(!tail||tail==raw.c_str()||!std::isfinite(v)) continue;
                for(size_t i=0;i<kBalanceParams.size();++i) if(key==kBalanceParams[i].key) defaultBalanceValues_[i]=std::clamp(v,kBalanceParams[i].min,kBalanceParams[i].max);
            }
        } catch (...) {}
    }
    void EnsureBalanceFile(const std::filesystem::path& path) {
        if (std::filesystem::exists(path)) return;
        HRSRC resource = FindResourceW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(102), RT_RCDATA);
        if (resource) {
            HGLOBAL loaded = LoadResource(GetModuleHandleW(nullptr), resource); DWORD size = SizeofResource(GetModuleHandleW(nullptr), resource);
            const auto* data = static_cast<const char*>(LockResource(loaded));
            if (!data || size == 0) throw std::runtime_error("Embedded BalanceDefaults.ini is invalid.");
            auto temp = path; temp += L".tmp";
            { std::ofstream out(temp, std::ios::binary | std::ios::trunc); out.write(data, static_cast<std::streamsize>(size)); if (!out) throw std::runtime_error("Could not extract BalanceDefaults.ini."); }
            if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { DeleteFileW(temp.c_str()); throw std::runtime_error("Could not install BalanceDefaults.ini."); }
        } else {
            std::wostringstream defaults;
            defaults << L"# RLMC balance configuration\r\n# Edit BalanceDefaults.ini beside the launcher to change factory defaults.\r\n";
            for (size_t i = 0; i < kBalanceParams.size(); ++i) defaults << kBalanceParams[i].key << L"=" << std::setprecision(10) << defaultBalanceValues_[i] << L"\r\n";
            WriteUtf8File(path, defaults.str());
        }
    }
    void LoadBalance() {
        balanceValues_.fill(0.0); LoadBalanceDefaults(); for (size_t i = 0; i < kBalanceParams.size(); ++i) balanceValues_[i] = defaultBalanceValues_[i];
        try {
            const std::filesystem::path path(BalancePath()); std::filesystem::create_directories(path.parent_path());
            EnsureBalanceFile(path);
            std::wistringstream in(ReadUtf8File(path)); std::wstring line;
            while (std::getline(in, line)) { auto comment = line.find_first_of(L"#;"); auto body = line.substr(0, comment); auto eq = body.find(L'='); if (eq == std::wstring::npos) continue; auto key = Trim(body.substr(0, eq)); auto value = Trim(body.substr(eq + 1)); wchar_t* end{}; double parsed = std::wcstod(value.c_str(), &end); if (!end || end == value.c_str() || !std::isfinite(parsed)) continue; for (size_t i = 0; i < kBalanceParams.size(); ++i) if (key == kBalanceParams[i].key) balanceValues_[i] = std::clamp(parsed, kBalanceParams[i].min, kBalanceParams[i].max); }
        } catch (...) {}
        balanceDirty_ = false;
    }
    void SaveBalance() {
        try {
            const std::filesystem::path path(BalancePath()); std::filesystem::create_directories(path.parent_path());
            std::vector<std::wstring> lines; { std::wistringstream in(ReadUtf8File(path)); std::wstring line; while (std::getline(in, line)) lines.push_back(line); }
            std::array<bool, 28> found{};
            for (auto& line : lines) {
                auto eq = line.find(L'='); if (eq == std::wstring::npos) continue; auto key = Trim(line.substr(0, eq));
                for (size_t i = 0; i < kBalanceParams.size(); ++i) if (key == kBalanceParams[i].key) {
                    std::wstring tail = line.substr(eq + 1); auto comment = tail.find_first_of(L"#;"); std::wstring suffix = comment == std::wstring::npos ? L"" : L"  " + tail.substr(comment);
                    size_t leading = tail.find_first_not_of(L" \t"); std::wstring spaces = leading == std::wstring::npos ? L"" : tail.substr(0, leading);
                    std::wostringstream value; value << std::setprecision(8) << balanceValues_[i]; line = line.substr(0, eq + 1) + spaces + value.str() + suffix; found[i] = true; break;
                }
            }
            for (size_t i = 0; i < kBalanceParams.size(); ++i) if (!found[i]) { std::wostringstream line; line << kBalanceParams[i].key << L"=" << std::setprecision(8) << balanceValues_[i]; lines.push_back(line.str()); }
            std::wstring output; for (const auto& line : lines) { output += line; output += L"\r\n"; }
            auto temp = path; temp += L".rlmc.tmp";
            WriteUtf8File(temp, output);
            if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                DeleteFileW(temp.c_str()); throw std::runtime_error("Could not replace the balance file.");
            }
            balanceDirty_ = false;
        } catch (...) { ShowLauncherMessageBox(hwnd_, S(L"Не удалось сохранить файл баланса.", L"Could not save the balance file.").c_str(), L"RLMC", MB_OK | MB_ICONWARNING); }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void UpdateBalanceFromX(int index, float x) {
        if (index < 0 || index >= static_cast<int>(kBalanceParams.size())) return;
        auto it = std::find_if(hits_.begin(), hits_.end(), [index](const Hit& h) { return h.id == 2000 + index; }); if (it == hits_.end()) return;
        const auto& p = kBalanceParams[static_cast<size_t>(index)]; double t = std::clamp((x - it->r.x) / std::max(1.0f, it->r.w), 0.0f, 1.0f);
        double raw = p.min + t * (p.max - p.min); double value = p.min + std::round((raw - p.min) / p.step) * p.step; value = std::clamp(value, p.min, p.max);
        balanceValues_[static_cast<size_t>(index)] = value; balanceDirty_ = true; InvalidateRect(hwnd_, nullptr, FALSE);
    }
    static std::string SendNamedPipeCommand(const wchar_t* pipeName, const std::string& command, DWORD timeoutMs = 2500) {
        // The router creates the next single-instance pipe immediately after closing the
        // previous one. WaitNamedPipe can therefore briefly report FILE_NOT_FOUND between
        // two valid requests; retry until the caller's deadline instead of failing early.
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        HANDLE pipe = INVALID_HANDLE_VALUE;
        DWORD lastError = ERROR_FILE_NOT_FOUND;
        do {
            if (WaitNamedPipeW(pipeName, 80)) {
                pipe = CreateFileW(pipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (pipe != INVALID_HANDLE_VALUE) break;
                lastError = GetLastError();
                if (lastError != ERROR_PIPE_BUSY && lastError != ERROR_FILE_NOT_FOUND) break;
            } else {
                lastError = GetLastError();
                if (lastError != ERROR_FILE_NOT_FOUND && lastError != ERROR_SEM_TIMEOUT && lastError != ERROR_PIPE_BUSY) break;
            }
            Sleep(25);
        } while (GetTickCount64() < deadline);
        if (pipe == INVALID_HANDLE_VALUE) throw std::runtime_error("The RLMC control pipe is unavailable (Windows error " + std::to_string(lastError) + ").");
        struct PipeGuard { HANDLE h; ~PipeGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } guard{pipe};
        std::string request = command + "\n"; DWORD written{};
        if (!WriteFile(pipe, request.data(), static_cast<DWORD>(request.size()), &written, nullptr) || written != static_cast<DWORD>(request.size()))
            throw std::runtime_error("Could not send the RLMC control command.");
        std::string response; response.reserve(256); char ch{}; DWORD read{};
        while (response.size() < 2048u) {
            if (!ReadFile(pipe, &ch, 1, &read, nullptr) || read == 0) break;
            if (ch == '\n') break;
            if (ch != '\r') response.push_back(ch);
        }
        if (response.empty()) throw std::runtime_error("The RLMC component closed the control pipe without a response.");
        if (response.rfind("OK", 0) != 0) throw std::runtime_error(response);
        return response;
    }
    static std::string SendViewProbeCommand(const std::string& command) {
        return SendNamedPipeCommand(L"\\\\.\\pipe\\RLMCViewProbeControl", command, 2500);
    }
    static std::string SendMinecraftCommand(const std::string& command) {
        WSADATA data{}; if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("Winsock initialization failed.");
        struct WsaGuard { ~WsaGuard() { WSACleanup(); } } wsa;
        SOCKET socketHandle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (socketHandle == INVALID_SOCKET) throw std::runtime_error("Could not create the Minecraft admin socket.");
        struct SocketGuard { SOCKET s; ~SocketGuard() { if (s != INVALID_SOCKET) closesocket(s); } } socketGuard{socketHandle};
        DWORD timeout = 2500; setsockopt(socketHandle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)); setsockopt(socketHandle, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_port = htons(31418); if (InetPtonA(AF_INET, "127.0.0.1", &address.sin_addr) != 1) throw std::runtime_error("Could not parse the local Minecraft server address.");
        if (connect(socketHandle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR)
            throw std::runtime_error("Minecraft RLMC server is not responding on 127.0.0.1:31418.");
        std::string request = command + "\n"; int sent = 0;
        while (sent < static_cast<int>(request.size())) { int n = send(socketHandle, request.data() + sent, static_cast<int>(request.size()) - sent, 0); if (n <= 0) throw std::runtime_error("Could not send a command to the Minecraft server."); sent += n; }
        std::string response; char buffer[512]; bool lineComplete = false;
        while (response.size() < 2048u && !lineComplete) {
            int n = recv(socketHandle, buffer, sizeof(buffer), 0); if (n <= 0) break;
            for (int i = 0; i < n; ++i) { if (buffer[i] == '\n') { lineComplete = true; break; } if (buffer[i] != '\r') response.push_back(buffer[i]); }
        }
        if (response.empty()) throw std::runtime_error("Minecraft server returned no response.");
        if (response.rfind("OK|", 0) != 0) throw std::runtime_error("Minecraft server rejected the command: " + response);
        return response;
    }
    void ShowRuntimeResult(const std::wstring& title, const std::string& result) {
        (void)result;
        ShowLauncherMessageBox(hwnd_, S(L"Команда успешно выполнена.", L"The command completed successfully.").c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION);
    }
    void RefreshCameraSyncState() {
        lastCameraRefreshMs_=GetTickCount64();
        try { const auto status=SendNamedPipeCommand(LR"(\\.\pipe\RLMCViewProbeControl)","GET_STATUS",220);cameraSynced_=status.find("camera_sync=on")!=std::string::npos;cameraStatusKnown_=true; }
        catch (...) { cameraStatusKnown_=false; }
    }
    void RunViewProbe(const std::string& command, const wchar_t* title, bool cameraSync) {
        try {
            const std::string result = SendViewProbeCommand(command);
            if (cameraSync) { cameraSynced_ = command == "CAMERA_HIDE_SYNC"; cameraStatusKnown_=true; }
            ShowRuntimeResult(title, result);
        } catch (const std::exception& ex) {
            if(cameraSync)cameraStatusKnown_=false;
            std::wstring message = S(L"Не удалось связаться с View Probe. Убедись, что Rocket League запущена без EAC и BakkesMod загрузил RLMCViewProbe.", L"Could not reach View Probe. Make sure Rocket League is running without EAC and BakkesMod loaded RLMCViewProbe.");
            message += L"\n\n"; message += std::wstring(ex.what(), ex.what() + strlen(ex.what()));
            ShowLauncherMessageBox(hwnd_, message.c_str(), title, MB_OK | MB_ICONWARNING);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void RunMinecraftAdmin(const std::string& command, const wchar_t* title, bool confirm = false) {
        if (!hostPermissions_) { ShowLauncherMessageBox(hwnd_, S(L"Нужны права хоста Minecraft. Обнови состояние после входа в мир от имени хоста.", L"Minecraft host permissions are required. Refresh the status after opening the world as host.").c_str(), title, MB_OK | MB_ICONWARNING); return; }
        if (confirm && ShowLauncherMessageBox(hwnd_, S(L"Снять все эффекты у всех игроков? Это также отключит постоянные эффекты, выданные лаунчером.", L"Clear all effects for every player? This also disables permanent effects managed by the launcher.").c_str(), title, MB_YESNO | MB_ICONWARNING) != IDYES) return;
        try { const auto result = SendMinecraftCommand(command); ShowRuntimeResult(title, result); }
        catch (const std::exception& ex) {
            std::wstring message = S(L"Minecraft-сервер RLMC не отвечает. Убедись, что мир открыт и Fabric-мод RLMC запущен.", L"The RLMC Minecraft server is not responding. Make sure the world is open and the RLMC Fabric mod is running.");
            message += L"\n\n"; message += std::wstring(ex.what(), ex.what() + strlen(ex.what()));
            ShowLauncherMessageBox(hwnd_, message.c_str(), title, MB_OK | MB_ICONWARNING);
        }
    }
    void RequestHostStatus() {
        if (hostRefreshPending_) return;
        hostRefreshPending_ = true;
        lastHostRefreshMs_ = GetTickCount64();
        const HWND target = hwnd_;
        std::thread([target]() {
            auto* result = new std::string;
            try { *result = SendMinecraftCommand("STATUS"); }
            catch (const std::exception& ex) { *result = std::string("ERROR:") + ex.what(); }
            if (!PostMessageW(target, WM_APP + 43, 0, reinterpret_cast<LPARAM>(result))) delete result;
        }).detach();
    }
    void RefreshHostStatus(bool = false) { RequestHostStatus(); }
    void DrawLanguageMenu() {
        if (!languageMenuOpen_) return;
        const float x = 18.0f, y = 108.0f;
        Fill({x, y, 188, 218}, Panel, 10); Stroke({x, y, 188, 218}, Border, 10);
        const wchar_t* codes[] = {L"RU", L"EN", L"ES", L"DE", L"FR", L"PT-BR"};
        const wchar_t* names[] = {L"Русский", L"English", L"Español", L"Deutsch", L"Français", L"Português"};
        const wchar_t* langs[] = {L"ru", L"en", L"es", L"de", L"fr", L"pt-BR"};
        for (int i = 0; i < 6; ++i) { Rect r{x + 7, y + 7.0f + static_cast<float>(i) * 34.0f, 174, 30}; bool active = lang_ == langs[i]; bool hot = Inside(r, mouseX_, mouseY_); if (active) Fill(r, Panel2, 6); else if (hot) Fill(r, Color{35,53,70,255}, 6); if (hot) Stroke(r, Color{57,91,119,255}, 6); TxtMid(codes[i], r.x + 10, r.y + 2, 48, 26, active ? Blue : Muted, semi_.Get()); TxtMid(names[i], r.x + 58, r.y + 2, 105, 26, Text); hits_.push_back({r, 1100 + i}); }
    }
    void DrawLine(float x1, float y1, float x2, float y2, Color c, float width = 1.6f) { ComPtr<ID2D1SolidColorBrush> b; if (SUCCEEDED(target_->CreateSolidColorBrush(Brush(c), &b))) target_->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), b.Get(), width); }
    void DrawCircle(float x, float y, float radius, Color c, bool filled = false) { ComPtr<ID2D1SolidColorBrush> b; if (SUCCEEDED(target_->CreateSolidColorBrush(Brush(c), &b))) { auto e = D2D1::Ellipse(D2D1::Point2F(x, y), radius, radius); if (filled) target_->FillEllipse(e, b.Get()); else target_->DrawEllipse(e, b.Get(), 1.6f); } }
    void DrawNavIcon(int index, float x, float y, Color c) {
        if (index == 0) { Stroke({x, y + 3, 19, 16}, c, 3); for (int r = 0; r < 2; ++r) for (int col = 0; col < 4; ++col) Fill({x + 3.0f + static_cast<float>(col) * 4.0f, y + 6.0f + static_cast<float>(r) * 5.0f, 2, 2}, c, 1); DrawLine(x + 6, y + 16, x + 13, y + 16, c); }
        else if (index == 1) { DrawCircle(x + 10, y + 11, 8, c); DrawLine(x + 10, y + 4, x + 10, y + 18, c); DrawLine(x + 5, y + 9, x + 15, y + 9, c); DrawLine(x + 7, y + 14, x + 13, y + 14, c); }
        else if (index == 2) { Stroke({x + 3, y + 2, 14, 17}, c, 3); DrawLine(x + 10, y + 5, x + 10, y + 13, c); DrawLine(x + 6, y + 9, x + 10, y + 13, c); DrawLine(x + 14, y + 9, x + 10, y + 13, c); }
        else if (index == 3) { DrawLine(x + 5, y + 3, x + 5, y + 19, c); DrawLine(x + 5, y + 3, x + 18, y + 11, c); DrawLine(x + 18, y + 11, x + 5, y + 19, c); }
        else if (index == 4) { Stroke({x + 4, y + 6, 13, 14}, c, 2); DrawLine(x + 2, y + 4, x + 19, y + 4, c); DrawLine(x + 8, y + 2, x + 14, y + 2, c); DrawLine(x + 8, y + 9, x + 8, y + 17, c); DrawLine(x + 13, y + 9, x + 13, y + 17, c); }
        else { Stroke({x + 2, y + 3, 17, 5}, c, 2); Stroke({x + 2, y + 10, 17, 5}, c, 2); Stroke({x + 2, y + 17, 17, 5}, c, 2); DrawCircle(x + 6, y + 5, 1, c, true); DrawCircle(x + 6, y + 12, 1, c, true); DrawCircle(x + 6, y + 19, 1, c, true); }
    }
    void WindowButton(Rect r, int id, int kind, bool danger = false) {
        const bool hot = Inside(r, mouseX_, mouseY_); Fill(r, hot ? (danger ? Color{196,71,82} : Color{38,56,74,255}) : Top, 6); if (danger && !hot) Stroke(r, Border, 6);
        Color c = danger ? Text : Muted; float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        if (kind == 0) DrawLine(cx - 6, cy + 3, cx + 6, cy + 3, c, 1.8f);
        else if (kind == 1) Stroke({cx - 6, cy - 6, 12, 12}, c, 1);
        else { DrawLine(cx - 5, cy - 5, cx + 5, cy + 5, c, 1.8f); DrawLine(cx + 5, cy - 5, cx - 5, cy + 5, c, 1.8f); }
        hits_.push_back({r, id});
    }
    float Button(Rect r,const std::wstring&label,int id,bool primary=true,bool danger=false){
        float textWidth = 0.0f;
        if (writeFactory_ && semi_ && !label.empty()) {
            ComPtr<IDWriteTextLayout> measured;
            if (SUCCEEDED(writeFactory_->CreateTextLayout(label.c_str(), static_cast<UINT32>(label.size()), semi_.Get(), 1200.0f, std::max(1.0f, r.h - 6.0f), measured.GetAddressOf()))) {
                DWRITE_TEXT_METRICS metrics{}; if (SUCCEEDED(measured->GetMetrics(&metrics))) textWidth = metrics.widthIncludingTrailingWhitespace;
            }
        }
        const bool compact = label == L"+" || label == L"−" || label == L"-";
        const float requestedWidth = r.w;
        r.w = compact ? 30.0f : (requestedWidth > 1.0f ? requestedWidth : static_cast<float>(std::clamp<double>(std::ceil(static_cast<double>(textWidth)) + 36.0, 56.0, 440.0)));
        const bool hot=Inside(r,mouseX_,mouseY_);
        Color c=danger?Color{90,45,57}:primary?Blue:Panel2;
        if(hot) c.a=224; // same restrained opacity response as the previous WPF launcher
        Fill(r,c,9);
        if(!primary&&!danger) Stroke(r, hot ? Color{57,82,105,255} : Border,9);
        Color foreground=primary?Color{8,23,37,255}:Text; if(hot)foreground.a=224;
        TxtMid(label,r.x+8,r.y+3,r.w-16,r.h-6,foreground,semi_.Get(),true);
        hits_.push_back({r,id});
        return r.w;
    }
    float FlowButton(float& x,float y,float h,const std::wstring& label,int id,bool primary=true,bool danger=false,float gap=8.0f){
        const float width=Button({x,y,1,h},label,id,primary,danger); x+=width+gap; return width;
    }
    void Card(Rect r,const std::wstring&title,const std::wstring&desc){Fill(r,Panel,12);Stroke(r,Border,12);TxtMid(title,r.x+18,r.y+8,r.w-36,34,Text,semi_.Get());Txt(desc,r.x+18,r.y+46,r.w-36,r.h-54,Muted);}
    void Section(const std::wstring&s,float x,float y){TxtMid(s,x,y-2,700,22,Blue,tiny_.Get());}
    void DrawTop() {
        Fill({0, 0, static_cast<float>(width_), 62}, Top); Fill({0, 61, static_cast<float>(width_), 1}, Border);
        // Use the original launcher icon resource; do not redraw or enlarge its inner mark.
        EnsureLauncherIconBitmap();
        if (launcherIconBitmap_) {
            target_->DrawBitmap(launcherIconBitmap_.Get(), D2D1::RectF(19, 14, 51, 46),
                1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        TxtMid(L"RLMC", 62, 8, 96, 46, Text, title_.Get());
        WindowButton({static_cast<float>(width_) - 132, 15, 34, 32}, 900, 0);
        WindowButton({static_cast<float>(width_) - 91, 15, 34, 32}, 901, 1);
        WindowButton({static_cast<float>(width_) - 50, 15, 34, 32}, 902, 2, true);
    }
    void DrawSidebar(){
        Fill({0,62,236,(float)height_-62},Sidebar); Fill({235,62,1,(float)height_-62},Border);
        Button({18,73,92,30},LanguageCode(),1000,false);
        TxtMid(S(L"РАЗДЕЛЫ",L"SECTIONS"),22,116,180,24,Dim,tiny_.Get());
        const wchar_t*ru[]={L"Ввод Minecraft",L"Баланс",L"Установка",L"Запуск",L"Удаление",L"Админ-панель хоста"};
        const wchar_t*en[]={L"Minecraft input",L"Balance",L"Installation",L"Launch",L"Removal",L"Host dashboard"};
        for(int i=0;i<6;i++){float y=150.0f+static_cast<float>(i)*58.0f;bool active=(int)page_==i; Rect nav{12,y,210,48}; bool hot=Inside(nav,mouseX_,mouseY_); if(active){Fill(nav,Color{26,48,64,255},8);Stroke(nav,Color{58,120,110,255},8);Fill({12,y+9,3,30},Green,2);}else if(hot){Fill(nav,Color{27,45,61,255},8);Stroke(nav,Color{32,52,71,255},8);} DrawNavIcon(i,28,y+12,(active||hot)?Blue:Dim);TxtMid(S(ru[i],en[i]),57,y+8,160,32,(active||hot)?Text:Muted,semi_.Get());}
        const float statusY=static_cast<float>(height_)-91.0f;
        Fill({17,statusY,202,66},Panel,10);Stroke({17,statusY,202,66},Border,10);
        const Color inputDot=routerRunning_?(routerPaused_?Amber:Green):Dim;
        Fill({29,statusY+17,8,8},inputDot,4);
        TxtMid(S(L"Ввод Minecraft",L"Minecraft input"),43,statusY+7,164,26,Text,semi_.Get());
        std::wstring shortStatus=routerRunning_?(routerPaused_?S(L"На паузе",L"Paused"):routerMinecraftMode_?S(L"Управление Minecraft",L"Minecraft active"):S(L"Ожидание Minecraft",L"Waiting for Minecraft")):S(L"Не запущен",L"Not running");
        TxtMid(shortStatus,29,statusY+34,178,22,routerRunning_&&!routerPaused_?Green:Muted,tiny_.Get());
    }
    void Header(const std::wstring& t, const std::wstring& sub) {
        TxtMid(t, 270, 76, width_ - 430, 44, Text, title_.Get());
        TxtMid(sub, 272, 118, width_ - 430, 30, Muted);
    }
    void ContentBegin(){target_->PushAxisAlignedClip(D2D1::RectF(254,158,(float)width_-20,(float)height_-42),D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);}
    void ContentEnd(float fullHeight){target_->PopAxisAlignedClip();maxScroll_=std::max(0.0f,fullHeight-((float)height_-210));scroll_=std::clamp(scroll_,0.0f,maxScroll_);if(maxScroll_>0){float trackH=(float)height_-230;Fill({(float)width_-15,171,4,trackH},Panel2,2);Fill({(float)width_-15,171+(trackH-48)*(scroll_/maxScroll_),4,48},Dim,2);}TxtMid(S(L"Нативный лаунчер RLMC",L"RLMC native launcher"),270,(float)height_-30,400,22,Dim,tiny_.Get());}
    float DrawInput(float x,float y,float w){
        Card({x,y,w,190},S(L"СОСТОЯНИЕ ВВОДА MINECRAFT",L"MINECRAFT INPUT STATUS"),S(L"Передача ввода переносит клавиатуру и мышь из Rocket League в Minecraft. Её можно временно приостановить или полностью остановить.",L"Minecraft input forwarding sends keyboard and mouse input from Rocket League to Minecraft. It can be paused or stopped at any time."));
        Fill({x+18,y+94,9,9},routerRunning_ ? (routerPaused_ ? Amber : Green) : Dim,5);
        TxtMid(routerRunning_ ? (routerPaused_ ? S(L"Передача на паузе", L"Input is paused") : routerMinecraftMode_ ? S(L"Minecraft получает управление",L"Minecraft has control") : S(L"Ожидает Minecraft",L"Waiting for Minecraft")) : S(L"Ожидание запуска",L"Waiting to start"),x+36,y+83,250,28,Text,semi_.Get());
        TxtMid(routerStatus_,x+36,y+108,w-60,24,Muted);
        float bx=x+18;
        if(!routerRunning_) FlowButton(bx,y+145,34,S(L"Запустить ввод",L"Start input"),10);
        else { FlowButton(bx,y+145,34,routerPaused_?S(L"Возобновить",L"Resume"):S(L"Пауза",L"Pause"),11); FlowButton(bx,y+145,34,S(L"Перезапустить ввод",L"Restart input"),12,false); FlowButton(bx,y+145,34,S(L"Остановить",L"Stop"),13,false,true); }
        y+=207;
        Card({x,y,w,154},S(L"УПРАВЛЕНИЕ КАМЕРОЙ И МАШИНОЙ",L"CAMERA AND CAR CONTROL"),!cameraStatusKnown_?S(L"View Probe недоступен — состояние камеры неизвестно.",L"View Probe is unavailable — camera state is unknown."):cameraSynced_?S(L"Камера синхронизирована с Minecraft; машина скрыта.",L"Camera is synchronized with Minecraft; the car is hidden."):S(L"Камера работает в обычном режиме Rocket League.",L"Camera is in normal Rocket League mode."));
        bx=x+18; FlowButton(bx,y+103,32,S(L"Убрать машину и синхронизировать камеру",L"Hide car and sync camera"),14,!cameraSynced_); FlowButton(bx,y+103,32,S(L"Вернуть машину Rocket League",L"Restore Rocket League car"),15,cameraSynced_);
        y+=171;
        Card({x,y,w,164},S(L"ГОРЯЧАЯ КЛАВИША ПАУЗЫ",L"PAUSE SHORTCUT"),S(L"Одно нажатие временно отключает или возобновляет отправку клавиатуры и мыши в Minecraft. Для изменения нажми кнопку и введи комбинацию с Ctrl, Shift или Alt.",L"Press once to pause or resume keyboard and mouse forwarding to Minecraft. To change it, click the button and enter a shortcut with Ctrl, Shift or Alt."));
        Fill({x+18,y+91,230,38},Panel3,8); Stroke({x+18,y+91,230,38},Border,8);
        TxtMid(PauseHotkeyDisplay(),x+28,y+95,210,30,Blue,semi_.Get());
        Button({x+260,y+91,1,38},capturingHotkey_?S(L"Ожидание клавиш…",L"Press shortcut…"):S(L"Изменить сочетание",L"Change shortcut"),17,false);
        TxtWrap(capturingHotkey_?S(L"Нажми сочетание. Esc — отмена.",L"Press a shortcut. Esc cancels."):hotkeyCaptureStatus_,x+18,y+137,w-36,Muted,nullptr,15);
        y+=181;
        Card({x,y,w,132},S(L"АВТОМАТИЧЕСКИЙ ЗАПУСК",L"AUTOMATIC START"),S(L"Можно автоматически запускать передачу ввода при открытии лаунчера. При его закрытии ввод Minecraft останавливается.",L"Input forwarding can start automatically when the launcher opens. Minecraft input stops when the launcher closes."));
        Fill({x+19,y+85,17,17},autoStartRouter_ ? Blue : Panel2,4); Stroke({x+19,y+85,17,17},Blue,4); if (autoStartRouter_) { DrawLine(x+23,y+94,x+27,y+98,Text,1.8f); DrawLine(x+27,y+98,x+33,y+89,Text,1.8f); } TxtMid(S(L"Автоматически включать ввод при запуске лаунчера",L"Start Minecraft input automatically"),x+47,y+80,w-70,30,Text); hits_.push_back({{x+15,y+80,w-30,30},16});
        return y+132+scroll_;
    }
    void DrawBalance(float x, float y, float w) {
        Fill({x,y,w,76}, balanceDirty_ ? Color{66,27,34} : Color{34,43,47}, 11); Stroke({x,y,w,76}, balanceDirty_ ? Red : Color{137,103,54}, 11);
        TxtMid(S(L"БАЛАНС ДОЛЖЕН СОВПАДАТЬ У ВСЕХ ИГРОКОВ", L"ALL PLAYERS MUST USE THE SAME BALANCE"), x+17, y+5, w-34, 25, Color{255,210,138}, semi_.Get());
        TxtMid(balanceDirty_ ? S(L"ЕСТЬ НЕСОХРАНЁННЫЕ ИЗМЕНЕНИЯ", L"UNSAVED CHANGES") : S(L"ИЗМЕНЕНИЯ СОХРАНЕНЫ", L"CHANGES SAVED"), x+17, y+34, w-34, 32, balanceDirty_ ? Red : Green, semi_.Get());
        y += 86; Fill({x,y,w,118},Panel,12); Stroke({x,y,w,118},Border,12);
        Txt(S(L"КОД НАСТРОЕК RLMC",L"RLMC SETTINGS CODE"),x+14,y+5,w-28,22,Text,semi_.Get());
        if(!balanceCodeEdit_){balanceCodeEdit_=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL|ES_READONLY|WS_TABSTOP,0,0,10,10,hwnd_,reinterpret_cast<HMENU>(static_cast<INT_PTR>(4002)),GetModuleHandleW(nullptr),nullptr);if(balanceCodeEdit_){balanceCodeFont_=CreateFontW(-14,0,0,0,FW_MEDIUM,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Segoe UI");SendMessageW(balanceCodeEdit_,WM_SETFONT,reinterpret_cast<WPARAM>(balanceCodeFont_),TRUE);}}
        Fill({x+14,y+30,w-28,30},Color{16,29,42,255},7); Stroke({x+14,y+30,w-28,30},Color{55,112,139,255},7);
        const std::wstring code=MakeBalanceCode();if(balanceCodeEdit_){if(code!=lastBalanceCode_){SetWindowTextW(balanceCodeEdit_,code.c_str());lastBalanceCode_=code;}const float sc=static_cast<float>(dpi_)/96.0f;const bool visible=y+60.0f>=158.0f&&y+30.0f<=height_-42.0f;if(visible)SetWindowPos(balanceCodeEdit_,HWND_TOP,static_cast<int>((x+14)*sc),static_cast<int>((y+30)*sc),static_cast<int>((w-28)*sc),static_cast<int>(30*sc),SWP_NOACTIVATE|SWP_SHOWWINDOW);else ShowWindow(balanceCodeEdit_,SW_HIDE);}
        float actionX=x+14; FlowButton(actionX,y+76,30,S(L"Сохранить",L"Save"),20); FlowButton(actionX,y+76,30,S(L"Сбросить",L"Reset"),21,false,true); FlowButton(actionX,y+76,30,S(L"Копировать",L"Copy"),22,false); FlowButton(actionX,y+76,30,S(L"Вставить",L"Paste"),23,false);
        y += 132;
        const int groupStarts[] = {0, 2, 12, 14, 21, 27};
        const wchar_t* groupRu[] = {L"УРОН МАШИНЕ", L"ВОДА И ЛАВА", L"УРОН СУЩНОСТЯМ", L"БЛИЖНИЙ БОЙ", L"СТРЕЛЫ", L"СТАРТ РАУНДА"};
        const wchar_t* groupEn[] = {L"VEHICLE DAMAGE", L"WATER AND LAVA", L"ENTITY DAMAGE", L"MELEE", L"ARROWS", L"KICKOFF"};
        int groupIndex = 0;
        for (size_t i = 0; i < kBalanceParams.size(); ++i) {
            if (groupIndex < 6 && static_cast<int>(i) == groupStarts[groupIndex]) { Section(S(groupRu[groupIndex], groupEn[groupIndex]), x, y); y += 27; ++groupIndex; }
            const auto& param = kBalanceParams[i]; const float rowH=72.0f; Rect r{x,y,w,rowH}; Fill(r,Panel,8); Stroke(r,Border,8);
            TxtMid(S(param.ru,param.en), x+14, y+5, w-112, 25, Text, semi_.Get());
            std::wostringstream value; value << std::setprecision(6) << balanceValues_[i];
            Fill({x+w-98,y+3,88,29}, Color{22,55,77,255}, 7);
            Stroke({x+w-98,y+3,88,29}, Color{55,132,174,255}, 7);
            TxtMid(value.str(), x+w-92, y+5, 76, 25, Blue, semi_.Get(), true);
            hits_.push_back({{x+w-98,y+3,88,29}, 3000 + static_cast<int>(i)});
            Rect track{x+16, y+47, w-32, 6}; Fill(track, Panel2, 3);
            double ratio = (balanceValues_[i] - param.min) / (param.max - param.min);
            const float knob=track.x + track.w * static_cast<float>(std::clamp(ratio,0.0,1.0));
            Fill({track.x, track.y, knob-track.x, track.h}, Blue, 3); Fill({knob-6, y+42, 12, 16}, Text, 6);
            hits_.push_back({{track.x-6,y+38,track.w+12,26}, 2000 + static_cast<int>(i)});
            y += rowH+7;
        }
    }
    float DrawInstall(float x,float y,float w){
        Fill({x,y,w,112},WarningPanel,11); Stroke({x,y,w,112},WarningBorder,11);
        TxtMid(S(L"ВАЖНО: ЗАПУСК ROCKET LEAGUE БЕЗ EAC",L"IMPORTANT: LAUNCH ROCKET LEAGUE WITHOUT EAC"),x+17,y+8,w-34,25,WarningText,semi_.Get());
        TxtWrap(S(L"Для RLMC запускай Rocket League без Easy Anti-Cheat. Перед запуском с EAC удали ReShade из папки игры и полностью закрой BakkesMod, включая значок в системном трее. Одного переключения режима запуска недостаточно.",L"Run Rocket League without Easy Anti-Cheat for RLMC. Before launching with EAC, remove ReShade from the game folder and fully close BakkesMod, including its system-tray process. Switching launch modes alone is not enough."),x+17,y+39,w-34,WarningText,nullptr,16);
        y+=124;
        Button({x,y,1,34},S(L"Запустить инструкцию заново",L"Restart installation guide"),59,false); y+=46;
        const wchar_t* ru[]={L"Установить BakkesMod и ReShade",L"Первый запуск Rocket League без EAC",L"Найти Rocket League и установить файлы ReShade",L"Установить плагины BakkesMod",L"Включить плагины в BakkesMod",L"Выбрать способ установки Minecraft",L"Установить готовую сборку в Prism Launcher",L"Подготовить обычный Minecraft без Prism",L"Проверить установку Minecraft"};
        const wchar_t* en[]={L"Install BakkesMod and ReShade",L"First Rocket League launch without EAC",L"Locate Rocket League and install ReShade files",L"Install BakkesMod plugins",L"Enable plugins in BakkesMod",L"Choose Minecraft installation method",L"Install the Prism modpack",L"Prepare regular Minecraft without Prism",L"Verify Minecraft installation"};
        const wchar_t* dr[]={
            L"Скачай BakkesMod с официального сайта и запусти установщик. Затем скачай ReShade именно с полной Add-on поддержкой, запусти Setup, выбери RocketLeague.exe в Binaries\\Win64 и установи DirectX 10/11/12. После установки вернись сюда.",
            L"Steam: нажми «Играть» и выбери запуск Rocket League без Easy Anti-Cheat.\n"
            L"Epic Games: Библиотека → три точки рядом с Rocket League → «Запустить без EAC». Если пункта нет: Управление → Параметры запуска → введи -noeac.\n"
            L"Дождись главного меню и полностью выйди из игры.",
            L"Лаунчер ищет Binaries\\Win64 с RocketLeague.exe автоматически. Проверь найденный путь или выбери папку вручную. Затем установи RLMC_Overlay.fx в reshade-shaders\\Shaders и RLMCOverlayAddon.addon64 рядом с RocketLeague.exe.",
            L"Проверь путь к папке plugins BakkesMod или выбери её вручную. Установи RLMCViewProbe.dll и CameraControl.dll в эту папку.",
            L"Открой Rocket League без EAC. Нажми F2 → Plugins → PluginManager и включи оба пункта: RLMCViewProbe и cameracontrol.",
            L"Выбери Prism Launcher для готового архива сборки или другой лаунчер для ручной установки JAR и мира.",
            L"Скопируй RL-MC-Bridge.zip в удобную папку. В Prism выбери «Добавить экземпляр» → «Импорт», укажи архив и дождись импорта.",
            L"Создай отдельную Minecraft 1.21.11 с Fabric Loader 0.19.5 и Fabric API, запусти её один раз. Затем выбери папку minecraft именно этого экземпляра; лаунчер установит JAR в mods и мир в saves.",
            L"Убедись, что RLMC JAR находится в mods выбранного экземпляра, Fabric API установлен, а мир RLMC доступен в saves. Запусти именно эту сборку и проверь, что мир открывается. Не перезаписывай существующий мир с таким же именем."
        };
        const wchar_t* de[]={
            L"Download BakkesMod from its official website and run the installer. Then download the ReShade build with full add-on support, run Setup, select RocketLeague.exe in Binaries\\Win64 and choose DirectX 10/11/12. Return here when both installations are complete.",
            L"Steam: click Play and choose to launch Rocket League without Easy Anti-Cheat.\n"
            L"Epic Games: Library → three dots next to Rocket League → Launch without EAC. If unavailable: Manage → Launch Options → enter -noeac.\n"
            L"Wait for the main menu, then exit the game completely.",
            L"The launcher searches for Binaries\\Win64 containing RocketLeague.exe. Check the detected path or browse manually. Then install RLMC_Overlay.fx into reshade-shaders\\Shaders and RLMCOverlayAddon.addon64 beside RocketLeague.exe.",
            L"Check the BakkesMod plugins folder or select it manually. Install RLMCViewProbe.dll and CameraControl.dll into that folder.",
            L"Open Rocket League without EAC. Press F2 → Plugins → PluginManager and enable both RLMCViewProbe and cameracontrol.",
            L"Choose Prism Launcher for the ready-made archive or another launcher for manual JAR and world installation.",
            L"Copy RL-MC-Bridge.zip to a convenient folder. In Prism choose Add Instance → Import, select the archive and wait for import to finish.",
            L"Create a separate Minecraft 1.21.11 instance with Fabric Loader 0.19.5 and Fabric API, then launch it once. Select that instance's minecraft folder; the launcher copies the JAR to mods and the world to saves.",
            L"Make sure the RLMC JAR is in the selected instance's mods folder, Fabric API is installed and the RLMC world is in saves. Launch this instance and verify that the world opens. Do not overwrite an existing world with the same name."
        };
        const wchar_t* previewRu[]={
            L"Скачивание с официальных сайтов · ReShade — только Add-on",L"Steam или Epic Games · один запуск и полный выход",L"Автопоиск Binaries\\Win64 · установка FX и Add-on",L"Папка plugins · две DLL RLMC",L"F2 → Plugins → PluginManager",L"Prism Launcher или ручная установка",L"Импорт RL-MC-Bridge.zip в Prism",L"Minecraft 1.21.11 · Fabric · JAR и мир",L"Проверка mods и saves перед запуском"
        };
        const wchar_t* previewEn[]={
            L"Official downloads · ReShade must include Add-on support",L"Steam or Epic Games · launch once, then exit",L"Find Binaries\\Win64 · install FX and Add-on",L"BakkesMod plugins folder · two RLMC DLLs",L"F2 → Plugins → PluginManager",L"Prism Launcher or manual installation",L"Import RL-MC-Bridge.zip into Prism",L"Minecraft 1.21.11 · Fabric · JAR and world",L"Verify mods and saves before launch"
        };
        for(int i=0;i<9;i++){
            if((installRoute_==L"Prism" && i==7) || (installRoute_==L"Manual" && i==6) || (installRoute_==L"Prism" && i==8)) continue;
            bool active=i==installStep_, done=i<installStep_;
            const float detailH=MeasureWrappedHeight(S(dr[i],de[i]),w-36,17.0f);
            float controlsH=active?(i==0?142.0f:(i==2||i==3?120.0f:i==4?82.0f:i==5?48.0f:i==7?48.0f:42.0f)):0.0f;
            const float cardH=active?66.0f+detailH+controlsH:94.0f;
            Rect card{x,y,w,cardH};
            Fill(card,active?ActiveCard:done?CompleteCard:Panel,11); Stroke(card,active?Color{64,145,170,255}:done?Color{54,117,87,255}:Border,11);
            Fill({x+15,y+17,30,30},active?Color{45,119,151,255}:done?Color{42,112,78,255}:Panel2,15);
            TxtMid(done?L"✓":std::to_wstring(i+1),x+15,y+16,30,31,Text,semi_.Get(),true);
            TxtMid(S(ru[i],en[i]),x+57,y+7,w-80,25,Text,semi_.Get());
            TxtWrap(S(previewRu[i],previewEn[i]),x+57,y+33,w-80,Muted,nullptr,14);
            if(active){float by=y+61+detailH+10; TxtWrap(S(dr[i],de[i]),x+18,y+61,w-36,Muted,nullptr,17); float bx=x+18;
                if(i==0){
                    FlowButton(bx,by,34,S(L"Скачать BakkesMod",L"Download BakkesMod"),30);
                    FlowButton(bx,by,34,S(L"Скачать ReShade Add-on",L"Download ReShade Add-on"),34,false);
                    by+=42;
                    TxtWrap(S(L"BakkesMod: скачай установщик и запусти его. ReShade: на странице загрузки выбери версию с полной Add-on поддержкой. Запусти Setup, выбери RocketLeague.exe и API DirectX 10/11/12. Не выбирай обычную сборку ReShade без Add-on.",L"BakkesMod: download and run its installer. ReShade: choose the build with full add-on support on the download page. Run Setup, select RocketLeague.exe and the DirectX 10/11/12 API. Do not choose the standard ReShade build without add-on support."),x+18,by,w-36,Muted,nullptr,14);
                    by+=MeasureWrappedHeight(S(L"BakkesMod: скачай установщик и запусти его. ReShade: на странице загрузки выбери версию с полной Add-on поддержкой. Запусти Setup, выбери RocketLeague.exe и API DirectX 10/11/12. Не выбирай обычную сборку ReShade без Add-on.",L"BakkesMod: download and run its installer. ReShade: choose the build with full add-on support on the download page. Run Setup, select RocketLeague.exe and the DirectX 10/11/12 API. Do not choose the standard ReShade build without add-on support."),w-36,14)+6;
                    Button({x+18,by,1,32},S(L"Следующий шаг",L"Next step"),49,false);
                }
                else if(i==1) Button({x+18,by,1,34},S(L"Я запустил игру без EAC и вышел",L"I launched without EAC and exited"),31);
                else if(i==2){Txt(S(L"Папка Binaries\\Win64:",L"Binaries\\Win64 folder:"),x+18,by,w-36,20,Muted);by+=24;TxtMid(rocketLeaguePath_.empty()?S(L"Папка не выбрана",L"No folder selected"):rocketLeaguePath_,x+18,by,w-36,26,Text);by+=31;FlowButton(bx,by,34,S(L"Обзор папки",L"Browse folder"),38,false);FlowButton(bx,by,34,S(L"Установить файлы",L"Install files"),39);}
                else if(i==3){Txt(S(L"Папка plugins BakkesMod:",L"BakkesMod plugins folder:"),x+18,by,w-36,20,Muted);by+=24;TxtMid(bakkesPluginsPath_.empty()?S(L"Папка не выбрана",L"No folder selected"):bakkesPluginsPath_,x+18,by,w-36,26,Text);by+=31;FlowButton(bx,by,34,S(L"Обзор папки",L"Browse folder"),40,false);FlowButton(bx,by,34,S(L"Установить DLL",L"Install DLLs"),41);}
                else if(i==4) Button({x+18,by,1,34},S(L"Плагины включены",L"Plugins enabled"),42);
                else if(i==5){FlowButton(bx,by,34,S(L"Prism Launcher",L"Prism Launcher"),43);FlowButton(bx,by,34,S(L"Другой лаунчер",L"Other launcher"),44,false);}
                else if(i==6) Button({x+18,by,1,34},S(L"Выбрать папку и скопировать архив Prism",L"Choose folder and copy Prism archive"),45);
                else if(i==7){FlowButton(bx,by,34,S(L"Выбрать папку minecraft",L"Select minecraft folder"),46);FlowButton(bx,by,34,S(L"Открыть .minecraft",L"Open .minecraft"),47,false);}
                else Button({x+18,by,1,34},S(L"Завершить установку",L"Finish installation"),48);
            } else TxtMid(done?S(L"ГОТОВО",L"COMPLETE"):S(L"ДАЛЕЕ",L"UP NEXT"),x+w-100,y+10,82,22,done?Green:Dim,tiny_.Get());
            y+=card.h+9;
        }
        if(installStep_>=9) { Card({x,y,w,76},S(L"УСТАНОВКА ЗАВЕРШЕНА",L"INSTALLATION COMPLETE"),S(L"Основные шаги установки пройдены. Можно переходить к подготовке совместной игры.",L"The installation steps are complete. You can continue with session setup.")); y+=85; }
        return y+scroll_;
    }
    float DrawLaunch(float x,float y,float w){
        Button({x,y,1,34},S(L"Запустить инструкцию заново",L"Restart launch guide"),57,false); y+=46;
        const bool reshadePresent=!rocketLeaguePath_.empty()&&std::filesystem::exists(std::filesystem::path(rocketLeaguePath_)/L"dxgi.dll");
        if(!reshadePresent){Card({x,y,w,156},S(L"ПРОВЕРКА RESHADE",L"RESHADE CHECK"),S(L"ReShade не найден рядом с RocketLeague.exe. Установи Add-on сборку и RLMC addon перед продолжением.",L"ReShade was not found beside RocketLeague.exe. Install the Add-on build and RLMC addon before continuing."));Button({x+18,y+83,1,30},S(L"Открыть загрузку ReShade Add-on",L"Open ReShade Add-on download"),112);TxtWrap(S(L"Скачай версию с полной Add-on поддержкой, установи её для RocketLeague.exe, затем вернись во вкладку установки и нажми «Установить файлы».",L"Download the build with full add-on support and install it for RocketLeague.exe. Then return to Installation and click Install files."),x+18,y+119,w-36,Muted,nullptr,14);y+=170;}else{Fill({x,y,w,82},CompleteCard,11);Stroke({x,y,w,82},Green,11);TxtMid(S(L"ПРОВЕРКА RESHADE",L"RESHADE CHECK"),x+18,y+8,w-36,28,Green,semi_.Get());TxtMid(S(L"ReShade обнаружен рядом с RocketLeague.exe. Можно продолжать.",L"ReShade was found beside RocketLeague.exe. You can continue."),x+18,y+39,w-36,30,Text);y+=96;}
        const wchar_t* ru[]={L"Запусти Rocket League",L"Создай матч или подключись к другу",L"Подготовь Rocket League для RLMC",L"Открой Minecraft-мир RLMC",L"Выбери, кем будешь играть",L"Настрой изображение игры",L"Совмести положение Стива",L"Подготовь позицию игрока за машину"};
        const wchar_t* en[]={L"Launch Rocket League",L"Create a match or join a friend",L"Prepare Rocket League for RLMC",L"Open the RLMC Minecraft world",L"Choose your player role",L"Configure the game image",L"Synchronize Steve's position",L"Prepare the car player's position"};
        const wchar_t* descRu[]={L"Без Easy Anti-Cheat · дождись главного меню",L"Выбери обычную арену",L"Подготовка к совместной игре",L"Или подключись к миру друга",L"Стив или машина",L"Включи или выключи эффект RLMC",L"Этот шаг нужен только игроку за Стива",L"Только для игрока, управляющего машиной"};
        const wchar_t* descEn[]={L"Without Easy Anti-Cheat · wait for the main menu",L"Choose a standard arena",L"Prepare for a shared session",L"Or join a friend's world",L"Steve or car",L"Enable or disable the RLMC effect",L"This step is only for the Steve player",L"Only for the player controlling the car"};
        for(int i=0;i<8;i++){bool skipped=(launchRole_==1&&i==7)||(launchRole_==2&&i==6);bool active=i==launchStep_&&!skipped,done=i<launchStep_||skipped;float descH=MeasureWrappedHeight(S(descRu[i],descEn[i]),w-75,15.0f);const float activeExtra=i==1?218.0f:i==6?178.0f:i==4?170.0f:164.0f;float cardH=active?activeExtra+descH:92.0f+descH;Rect r{x,y,w,cardH};Fill(r,active?ActiveCard:done?CompleteCard:Panel,10);Stroke(r,active?Color{64,145,170,255}:done?Color{54,117,87,255}:Border,10);Fill({x+15,y+15,28,28},active?Blue:done?Green:Panel2,14);TxtMid(done?L"✓":std::to_wstring(i+1),x+15,y+14,28,29,Text,semi_.Get(),true);TxtMid(S(ru[i],en[i]),x+55,y+7,w-75,29,Text,semi_.Get());TxtWrap(S(descRu[i],descEn[i]),x+55,y+38,w-75,Muted,nullptr,15);
            if(active){float bx=x+18,by=y+45+descH+9;
                if(i==0){TxtWrap(S(L"Открой Rocket League без Easy Anti-Cheat (EAC). Дождись главного меню и проверь, что BakkesMod запустился вместе с игрой.",L"Open Rocket League without Easy Anti-Cheat (EAC). Wait for the main menu and make sure BakkesMod starts with the game."),bx,by,w-36,Muted,nullptr,15);by+=MeasureWrappedHeight(S(L"Открой Rocket League без Easy Anti-Cheat (EAC). Дождись главного меню и проверь, что BakkesMod запустился вместе с игрой.",L"Open Rocket League without Easy Anti-Cheat (EAC). Wait for the main menu and make sure BakkesMod starts with the game."),w-36,15)+6;Button({bx,by,1,34},S(L"Rocket League запущена без EAC",L"Rocket League is running without EAC"),100);}
                else if(i==1){TxtWrap(S(L"Если создаёшь игру, выбери локальный матч и обычную арену. Если играешь с другом — подключись к его матчу. Специальные режимы и пользовательские арены пока не подходят.",L"If hosting, choose a local match and a standard arena. If playing with a friend, join their match. Special modes and custom arenas are not supported yet."),bx,by,w-36,Muted,nullptr,15);by+=MeasureWrappedHeight(S(L"Если создаёшь игру, выбери локальный матч и обычную арену. Если играешь с другом — подключись к его матчу. Специальные режимы и пользовательские арены пока не подходят.",L"If hosting, choose a local match and a standard arena. If playing with a friend, join their match. Special modes and custom arenas are not supported yet."),w-36,15)+9;const float colW=(w-54.0f)/2.0f;float leftX=bx,rightX=bx+colW+18.0f;Button({leftX,by,colW,34},S(L"Я создаю матч",L"I host the match"),101,true);Button({rightX,by,colW,34},S(L"Я подключаюсь к матчу",L"I join a match"),102,true);if(launchSide_==1)Button({leftX,by+42,colW,32},S(L"Я создал матч",L"I created the match"),103,false);else if(launchSide_==2)Button({rightX,by+42,colW,32},S(L"Я подключился к матчу",L"I joined the match"),103,false);}
                else if(i==2){TxtWrap(S(L"Нажми кнопку ниже. Лаунчер подготовит Rocket League к работе с миром Minecraft. Игра должна быть запущена, оба дополнения BakkesMod включены.",L"Click below to prepare Rocket League for the Minecraft world. The game must be running and both BakkesMod plugins must be enabled."),bx,by,w-36,Muted,nullptr,15);by+=MeasureWrappedHeight(S(L"Нажми кнопку ниже. Лаунчер подготовит Rocket League к работе с миром Minecraft. Игра должна быть запущена, оба дополнения BakkesMod включены.",L"Click below to prepare Rocket League for the Minecraft world. The game must be running and both BakkesMod plugins must be enabled."),w-36,15)+7;Button({bx,by,1,34},S(L"Подготовить Rocket League",L"Prepare Rocket League"),104);}
                else if(i==3){TxtWrap(launchSide_==2?S(L"Запусти Minecraft и подключись к миру друга. Дождись полной загрузки мира.",L"Launch Minecraft and join your friend's world. Wait until it fully loads."):S(L"Открой Minecraft и загрузи подготовленный мир RLMC. Дождись полной загрузки мира.",L"Open Minecraft and load the prepared RLMC world. Wait until it fully loads."),bx,by,w-36,Muted,nullptr,15);by+=MeasureWrappedHeight(launchSide_==2?S(L"Запусти Minecraft и подключись к миру друга. Дождись полной загрузки мира.",L"Launch Minecraft and join your friend's world. Wait until it fully loads."):S(L"Открой Minecraft и загрузи подготовленный мир RLMC. Дождись полной загрузки мира.",L"Open Minecraft and load the prepared RLMC world. Wait until it fully loads."),w-36,15)+7;Button({bx,by,1,34},launchSide_==2?S(L"Я подключился к миру друга",L"I joined my friend's world"):S(L"Я открыл мир RLMC",L"I opened the RLMC world"),105);}
                else if(i==4){TxtWrap(S(L"Выбери свой способ игры. Если хочешь управлять Стивом — выбери первый вариант. Если будешь играть только на машине — второй.",L"Choose how you want to play. Select Steve to control the Minecraft character, or car if you will only drive in Rocket League."),bx,by,w-36,Muted,nullptr,15);by+=MeasureWrappedHeight(S(L"Выбери свой способ игры. Если хочешь управлять Стивом — выбери первый вариант. Если будешь играть только на машине — второй.",L"Choose how you want to play. Select Steve to control the Minecraft character, or car if you will only drive in Rocket League."),w-36,15)+7;FlowButton(bx,by,34,S(L"Я играю за Стива",L"I play as Steve"),106);FlowButton(bx,by,34,S(L"Я играю за машину",L"I play as car"),107,false);}
                else if(i==5){TxtWrap(launchRole_==1?S(L"Если играешь за Стива, включи эффект RLMC_HUD_And_Hand в меню ReShade (обычно оно открывается клавишей Home).",L"If you play as Steve, enable RLMC_HUD_And_Hand in ReShade (usually opened with Home).") : S(L"Если играешь за машину, выключи эффект RLMC_HUD_And_Hand в меню ReShade (обычно оно открывается клавишей Home).",L"If you play as the car, disable RLMC_HUD_And_Hand in ReShade (usually opened with Home)."),bx,by,w-36,Muted,nullptr,15);by+=MeasureWrappedHeight(launchRole_==1?S(L"Если играешь за Стива, включи эффект RLMC_HUD_And_Hand в меню ReShade (обычно оно открывается клавишей Home).",L"If you play as Steve, enable RLMC_HUD_And_Hand in ReShade (usually opened with Home).") : S(L"Если играешь за машину, выключи эффект RLMC_HUD_And_Hand в меню ReShade (обычно оно открывается с Home).",L"If you play as the car, disable RLMC_HUD_And_Hand in ReShade (usually opened with Home)."),w-36,15)+7;Button({bx,by,1,34},S(L"Я настроил ReShade",L"I configured ReShade"),108);}
                else if(i==6){TxtWrap(S(L"Убедись, что мир Minecraft загружен и Стив стоит на нужном месте. Нажми кнопку — лаунчер совместит его положение с Rocket League и вернёт тебя в игру. Позже обычный режим можно вернуть во вкладке «Ввод Minecraft».",L"Make sure the Minecraft world is loaded and Steve is in position. Click to synchronize his position with Rocket League and return to the game. You can restore normal mode later in Minecraft input."),bx,by,w-36,Muted,nullptr,15);by+=MeasureWrappedHeight(S(L"Убедись, что мир Minecraft загружен и Стив стоит на нужном месте. Нажми кнопку — лаунчер совместит его положение с Rocket League и вернёт тебя в игру. Позже обычный режим можно вернуть во вкладке «Ввод Minecraft».",L"Make sure the Minecraft world is loaded and Steve is in position. Click to synchronize his position with Rocket League and return to the game. You can restore normal mode later in Minecraft input."),w-36,15)+7;Button({bx,by,1,34},S(L"Совместить Стива с Rocket League",L"Synchronize Steve with Rocket League"),109);}
                else {TxtWrap(S(L"Подготовь позицию игрока за машиной в Minecraft. Лаунчер телепортирует игрока в начальную точку и вернёт фокус Rocket League.",L"Prepare the car player's position in Minecraft. The launcher teleports the player to the starting point and returns focus to Rocket League."),bx,by,w-36,Muted,nullptr,15);by+=MeasureWrappedHeight(S(L"Подготовь позицию игрока за машиной в Minecraft. Лаунчер телепортирует игрока в начальную точку и вернёт фокус Rocket League.",L"Prepare the car player's position in Minecraft. The launcher teleports the player to the starting point and returns focus to Rocket League."),w-36,15)+7;Button({bx,by,1,34},S(L"Подготовить позицию игрока",L"Prepare player position"),111);}
            } else TxtMid(skipped?S(L"Эта роль не требует шага",L"Not required for this role"):done?S(L"Шаг выполнен",L"Step complete"):S(L"Следующий этап",L"Next step"),x+55,y+45+descH,w-75,20,done?Green:Dim,tiny_.Get()); y+=r.h+9;
        }
        if(launchStep_>=8) { Fill({x,y,w,112},CompleteCard,11); Stroke({x,y,w,112},Green,11); TxtMid(S(L"RLMC ГОТОВ К ИГРЕ",L"RLMC IS READY"),x+18,y+9,w-36,30,Green,semi_.Get()); TxtWrap(S(L"Подготовка завершена. Rocket League и Minecraft могут продолжать работать вместе.",L"Setup is complete. Rocket League and Minecraft can now run together."),x+18,y+42,w-36,Text,nullptr,15); Button({x+18,y+77,1,28},S(L"Открыть админ-панель хоста",L"Open host dashboard"),110); y+=122; if(page_==Page::Launch&&!hostAutoOpenedAfterLaunch_){hostAutoOpenedAfterLaunch_=true;PostMessageW(hwnd_,WM_APP+42,0,0);} }
        return y+scroll_;
    }
    void DrawRemove(float x,float y,float w){Fill({x,y,w,120},Color{55,29,37},12);Stroke({x,y,w,120},Red,12);TxtMid(S(L"УДАЛЕНИЕ RLMC",L"REMOVE RLMC"),x+18,y+8,w-36,32,Text,semi_.Get());TxtWrap(S(L"Выбери подходящий вариант. Частичное удаление подготавливает Rocket League к запуску с официальным EAC. Полное удаление дополнительно убирает компоненты RLMC.",L"Choose an option. Partial removal prepares Rocket League for official EAC. Full removal also removes RLMC components."),x+18,y+46,w-36,Muted,nullptr,15);y+=137;
        Card({x,y,w,130},S(L"ЧАСТИЧНОЕ УДАЛЕНИЕ",L"PARTIAL REMOVAL"),S(L"Удаляет ReShade и завершает BakkesMod, чтобы они не внедрялись в Rocket League при запуске с EAC.",L"Remove ReShade and close BakkesMod so they do not inject into Rocket League when using EAC."));float bx=x+18; FlowButton(bx,y+84,32,S(L"Удалить ReShade",L"Remove ReShade"),60,false); FlowButton(bx,y+84,32,S(L"Закрыть BakkesMod",L"Close BakkesMod"),61,false);y+=147;
        Fill({x,y,w,130},Color{55,29,37},12);Stroke({x,y,w,130},Red,12);TxtMid(S(L"ПОЛНОЕ УДАЛЕНИЕ",L"FULL REMOVAL"),x+18,y+8,w-36,30,Text,semi_.Get());TxtWrap(S(L"Дополнительно удаляет BakkesMod и экземпляр Minecraft RLMC. Остальные миры и сборки Minecraft не затрагиваются.",L"Also removes BakkesMod and the RLMC Minecraft instance. Other Minecraft worlds and modpacks are not affected."),x+18,y+42,w-36,Muted,nullptr,15);Button({x+18,y+84,1,32},S(L"Удалить BakkesMod",L"Uninstall BakkesMod"),62,false,true);
    }
    void DrawHost(float x,float y,float w){
        Card({x,y,w,98},S(L"АДМИН-ПАНЕЛЬ ХОСТА",L"HOST DASHBOARD"),S(L"Команды применяются к открытому Minecraft-миру. Для управления нужен активный сервер RLMC и права хоста.",L"Commands apply to the open Minecraft world. An active RLMC server and host permissions are required."));y+=115;
        Card({x,y,w,170},S(L"СЕРВЕР MINECRAFT",L"MINECRAFT SERVER"),S(L"Состояние подключения обновляется автоматически.",L"Connection status refreshes automatically."));
        Fill({x+18,y+76,8,8},hostConnected_ ? Green : Amber,4); TxtMid(hostStatus_,x+36,y+65,w-60,30,hostConnected_?Green:Muted,semi_.Get());
        float actionX=x+18; FlowButton(actionX,y+112,34,S(L"Обновить состояние",L"Refresh status"),70,false); FlowButton(actionX,y+112,34,S(L"Восстановить арену",L"Restore arena"),71); FlowButton(actionX,y+112,34,S(L"Выдать стартовый сет",L"Give starter kit"),72,false);y+=187;
        Fill({x,y,w,286},Color{18,42,36},12); Stroke({x,y,w,286},Color{54,117,87},12);
        TxtMid(S(L"ПОСТОЯННЫЕ ЭФФЕКТЫ ДЛЯ ВСЕХ ИГРОКОВ",L"PERMANENT EFFECTS FOR ALL PLAYERS"),x+18,y+10,w-36,28,Text,semi_.Get());
        TxtWrap(S(L"Выдай постоянные эффекты скорости и прыгучести. Сервер будет поддерживать их и повторно выдавать после смерти.",L"Give permanent Speed and Jump Boost effects. The server keeps them active and reapplies them after death."),x+18,y+43,w-36,Muted,nullptr,15);
        // Two aligned rows: level controls and grant button share the same baseline.
        TxtMid(S(L"Уровень скорости",L"Speed level"),x+18,y+88,210,32,Text,semi_.Get());
        Button({x+238,y+88,30,32},L"−",76,false); TxtMid(std::to_wstring(speedLevel_),x+270,y+88,38,32,Blue,semi_.Get(),true); Button({x+308,y+88,30,32},L"+",77,false);
        Button({x+365,y+88,1,34},S(L"Выдать скорость",L"Give Speed"),73,false);
        TxtMid(S(L"Уровень прыгучести",L"Jump Boost level"),x+18,y+139,210,32,Text,semi_.Get());
        Button({x+238,y+139,30,32},L"−",78,false); TxtMid(std::to_wstring(jumpLevel_),x+270,y+139,38,32,Blue,semi_.Get(),true); Button({x+308,y+139,30,32},L"+",79,false);
        Button({x+365,y+139,1,34},S(L"Выдать прыгучесть",L"Give Jump Boost"),74,false);
        Button({x+18,y+195,1,34},S(L"Снять все эффекты",L"Clear all effects"),75,false,true);
        TxtWrap(S(L"Снятие удаляет также эффекты, установленные лаунчером.",L"Clearing effects also removes effects managed by the launcher."),x+18,y+238,w-36,Muted,nullptr,14);
    }
    void DrawContent(){Header(PageTitle(),PageSubtitle());float x=270,y=174-scroll_,w=std::max(420.0f,(float)width_-310);if(balanceCodeEdit_&&page_!=Page::Balance)ShowWindow(balanceCodeEdit_,SW_HIDE);ContentBegin();switch(page_){case Page::Input:ContentEnd(DrawInput(x,y,w));break;case Page::Balance:DrawBalance(x,y,w);ContentEnd(174+86+132+6*27+28*79+25);break;case Page::Install:ContentEnd(DrawInstall(x,y,w));break;case Page::Launch:ContentEnd(DrawLaunch(x,y,w));break;case Page::Remove:DrawRemove(x,y,w);ContentEnd(174+137+147+147);break;case Page::Host:DrawHost(x,y,w);ContentEnd(174+115+187+303);break;}}
    std::wstring PageTitle()const{const wchar_t*ru[]={L"Ввод Minecraft",L"Баланс RLMC",L"Установка RLMC",L"Запуск RLMC",L"Удаление RLMC",L"Админ-панель хоста"};const wchar_t*en[]={L"Minecraft input",L"RLMC balance",L"RLMC installation",L"Launch RLMC",L"Remove RLMC",L"Host dashboard"};return S(ru[(int)page_],en[(int)page_]);}
    std::wstring PageSubtitle()const{const wchar_t*ru[]={L"Управление вводом и синхронизацией камеры",L"Настройка игровых параметров Rocket League",L"Установка компонентов и подготовка Minecraft",L"Проверка компонентов и подготовка к матчу",L"Удаление компонентов RLMC",L"Управление Minecraft-сервером"};const wchar_t*en[]={L"Input control and camera synchronization",L"Configure Rocket League gameplay values",L"Install components and prepare Minecraft",L"Check components and prepare for a match",L"Remove RLMC components",L"Minecraft server administration"};return S(ru[(int)page_],en[(int)page_]);}
    std::wstring MakeBalanceCode() const {
        static constexpr wchar_t alphabet[]=L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::array<unsigned char,56> bytes{};
        for(size_t i=0;i<kBalanceParams.size();++i){const auto&p=kBalanceParams[i];const double t=(balanceValues_[i]-p.min)/(p.max-p.min);const unsigned v=static_cast<unsigned>(std::llround(std::clamp(t,0.0,1.0)*65535.0));bytes[i*2]=static_cast<unsigned char>(v>>8);bytes[i*2+1]=static_cast<unsigned char>(v&255);}
        std::wstring out=L"R2";for(size_t i=0;i<bytes.size();i+=3){unsigned a=bytes[i],b=i+1<bytes.size()?bytes[i+1]:0,c=i+2<bytes.size()?bytes[i+2]:0;out.push_back(alphabet[a>>2]);out.push_back(alphabet[((a&3)<<4)|(b>>4)]);out.push_back(i+1<bytes.size()?alphabet[((b&15)<<2)|(c>>6)]:L'=');out.push_back(i+2<bytes.size()?alphabet[c&63]:L'=');}return out;
    }
    void CopyBalanceCode() {
        const std::wstring code = MakeBalanceCode();
        const SIZE_T bytes = (code.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes); if (!mem) return;
        void* ptr = GlobalLock(mem); if (!ptr) { GlobalFree(mem); return; }
        memcpy(ptr, code.c_str(), bytes); GlobalUnlock(mem);
        if (OpenClipboard(hwnd_)) { EmptyClipboard(); SetClipboardData(CF_UNICODETEXT, mem); CloseClipboard(); ShowLauncherMessageBox(hwnd_, S(L"Код баланса скопирован в буфер обмена.", L"Balance code copied to clipboard.").c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION); }
        else GlobalFree(mem);
    }
    void PasteBalanceCode() {
        if(!OpenClipboard(hwnd_))return;HANDLE data=GetClipboardData(CF_UNICODETEXT);const wchar_t* text=data?static_cast<const wchar_t*>(GlobalLock(data)):nullptr;std::wstring code=text?text:L"";if(text)GlobalUnlock(data);CloseClipboard();code=Trim(code);
        auto values=balanceValues_;
        if(code.size()==114&&code.rfind(L"R1",0)==0){for(size_t i=0;i<kBalanceParams.size();++i){const std::wstring part=code.substr(2+i*4,4);wchar_t*tail{};unsigned long encoded=std::wcstoul(part.c_str(),&tail,16);if(!tail||tail==part.c_str()||*tail){ShowLauncherMessageBox(hwnd_,L"Invalid balance code.",L"RLMC",MB_OK|MB_ICONWARNING);return;}const auto&p=kBalanceParams[i];values[i]=p.min+(p.max-p.min)*(static_cast<double>(encoded)/65535.0);}}
        else if(code.size()==78&&code.rfind(L"R2",0)==0){static constexpr wchar_t alphabet[]=L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";std::array<unsigned char,56> bytes{};size_t out=0;for(size_t i=2;i<code.size();i+=4){unsigned v[4]{};for(int j=0;j<4;++j){if(code[i+j]==L'='){v[j]=0;continue;}const wchar_t*q=std::wcschr(alphabet,code[i+j]);if(!q){ShowLauncherMessageBox(hwnd_,L"Invalid balance code.",L"RLMC",MB_OK|MB_ICONWARNING);return;}v[j]=static_cast<unsigned>(q-alphabet);}if(out<56)bytes[out++]=static_cast<unsigned char>((v[0]<<2)|(v[1]>>4));if(out<56&&code[i+2]!=L'=')bytes[out++]=static_cast<unsigned char>((v[1]<<4)|(v[2]>>2));if(out<56&&code[i+3]!=L'=')bytes[out++]=static_cast<unsigned char>((v[2]<<6)|v[3]);}if(out!=56){ShowLauncherMessageBox(hwnd_,L"Invalid balance code.",L"RLMC",MB_OK|MB_ICONWARNING);return;}for(size_t i=0;i<kBalanceParams.size();++i){unsigned encoded=(static_cast<unsigned>(bytes[i*2])<<8)|bytes[i*2+1];const auto&p=kBalanceParams[i];values[i]=p.min+(p.max-p.min)*(static_cast<double>(encoded)/65535.0);}}
        else{ShowLauncherMessageBox(hwnd_,S(L"В буфере обмена нет корректного кода RLMC.",L"Clipboard does not contain a valid RLMC balance code.").c_str(),L"RLMC",MB_OK|MB_ICONWARNING);return;}
        for(size_t i=0;i<kBalanceParams.size();++i){const auto&p=kBalanceParams[i];values[i]=std::clamp(std::round(values[i]/p.step)*p.step,p.min,p.max);}balanceValues_=values;balanceDirty_=true;lastBalanceCode_.clear();InvalidateRect(hwnd_,nullptr,FALSE);
    }
    std::filesystem::path ChooseFolder(const wchar_t* title) {
        BROWSEINFOW browse{}; browse.hwndOwner = hwnd_; browse.lpszTitle = title; browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        PIDLIST_ABSOLUTE item = SHBrowseForFolderW(&browse); if (!item) return {};
        wchar_t path[MAX_PATH]{}; const bool ok = SHGetPathFromIDListW(item, path) != FALSE; CoTaskMemFree(item);
        return ok ? std::filesystem::path(path) : std::filesystem::path{};
    }
    std::filesystem::path ChooseFile(const wchar_t* title, const wchar_t* filter) {
        wchar_t path[MAX_PATH]{}; OPENFILENAMEW dialog{}; dialog.lStructSize = sizeof(dialog); dialog.hwndOwner = hwnd_;
        dialog.lpstrTitle = title; dialog.lpstrFilter = filter; dialog.lpstrFile = path; dialog.nMaxFile = MAX_PATH;
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        return GetOpenFileNameW(&dialog) ? std::filesystem::path(path) : std::filesystem::path{};
    }
    void CopySelectedFileToFolder(const wchar_t* fileTitle, const wchar_t* folderTitle, const wchar_t* filter) {
        const auto source = ChooseFile(fileTitle, filter); if (source.empty()) return;
        const auto folder = ChooseFolder(folderTitle); if (folder.empty()) return;
        const auto destination = folder / source.filename();
        if (!CopyFileW(source.c_str(), destination.c_str(), TRUE)) {
            const DWORD error = GetLastError(); std::wstring msg = S(L"Не удалось скопировать файл. Код Windows: ", L"Could not copy the file. Windows error: ") + std::to_wstring(error);
            ShowLauncherMessageBox(hwnd_, msg.c_str(), L"RLMC", MB_OK | MB_ICONERROR); return;
        }
        ShowLauncherMessageBox(hwnd_, S(L"Файл успешно скопирован.", L"File copied successfully.").c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION);
    }
    void InstallBakkesPlugins() {
        const wchar_t* filter = L"DLL files (*.dll)\0*.dll\0All files (*.*)\0*.*\0\0";
        const auto viewProbe = ChooseFile(S(L"Выбери RLMCViewProbe.dll", L"Select RLMCViewProbe.dll").c_str(), filter); if (viewProbe.empty()) return;
        const auto camera = ChooseFile(S(L"Выбери CameraControl.dll", L"Select CameraControl.dll").c_str(), filter); if (camera.empty()) return;
        const auto folder = ChooseFolder(S(L"Выбери папку plugins BakkesMod", L"Select the BakkesMod plugins folder").c_str()); if (folder.empty()) return;
        if (!CopyFileW(viewProbe.c_str(), (folder / L"RLMCViewProbe.dll").c_str(), TRUE) || !CopyFileW(camera.c_str(), (folder / L"cameracontrol.dll").c_str(), TRUE)) {
            const DWORD error = GetLastError(); ShowLauncherMessageBox(hwnd_, (S(L"Не удалось скопировать плагины. Код Windows: ", L"Could not copy the plugins. Windows error: ") + std::to_wstring(error)).c_str(), L"RLMC", MB_OK | MB_ICONERROR); return;
        }
        ShowLauncherMessageBox(hwnd_, S(L"RLMCViewProbe.dll и CameraControl.dll установлены.", L"RLMCViewProbe.dll and CameraControl.dll installed.").c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION);
    }
    std::filesystem::path ExtractBuildResource(int resourceId, const wchar_t* fileName) {
        HMODULE module=GetModuleHandleW(nullptr); HRSRC resource=FindResourceW(module,MAKEINTRESOURCEW(resourceId),RT_RCDATA);
        if(!resource) throw std::runtime_error("This optional file is not included in the launcher build. Add it to rlmc-launcher-native\\BuildResources and rebuild.");
        HGLOBAL loaded=LoadResource(module,resource);DWORD size=SizeofResource(module,resource);const auto* data=static_cast<const char*>(LockResource(loaded));
        if(!data||!size)throw std::runtime_error("The embedded RLMC build resource is empty or invalid.");
        auto dir=std::filesystem::path(LocalAppDataPath())/L"RLMC"/L"Launcher"/L"BuildResources";std::filesystem::create_directories(dir);auto destination=dir/fileName;
        bool same=false;try{if(std::filesystem::exists(destination)&&std::filesystem::file_size(destination)==size){std::ifstream in(destination,std::ios::binary);std::vector<char> bytes((std::istreambuf_iterator<char>(in)),{});same=bytes.size()==size&&std::equal(bytes.begin(),bytes.end(),data);}}catch(...){}
        if(!same){auto temp=destination;temp+=L".tmp";{std::ofstream out(temp,std::ios::binary|std::ios::trunc);out.write(data,static_cast<std::streamsize>(size));if(!out)throw std::runtime_error("Could not extract an embedded RLMC resource.");}if(!MoveFileExW(temp.c_str(),destination.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)){DeleteFileW(temp.c_str());throw std::runtime_error("Could not install an embedded RLMC resource.");}}
        return destination;
    }
    bool CopyBuildResource(int resourceId,const wchar_t* fileName,const std::filesystem::path& destination) {
        try{const auto source=ExtractBuildResource(resourceId,fileName);std::filesystem::create_directories(destination.parent_path());if(!CopyFileW(source.c_str(),destination.c_str(),FALSE)){const DWORD error=GetLastError();throw std::runtime_error("Could not copy an embedded RLMC resource to the selected folder (Windows error "+std::to_string(error)+").");}return true;}
        catch(const std::exception& ex){std::wstring message(ex.what(),ex.what()+strlen(ex.what()));ShowLauncherMessageBox(hwnd_,message.c_str(),L"RLMC",MB_OK|MB_ICONWARNING);return false;}
    }
    void SaveMinecraftFolder() {
        const auto folder = ChooseFolder(S(L"Выбери папку minecraft экземпляра RLMC", L"Select the RLMC instance minecraft folder").c_str()); if (folder.empty()) return;
        if (_wcsicmp(folder.filename().c_str(), L"minecraft") != 0) {
            if (ShowLauncherMessageBox(hwnd_, S(L"Выбранная папка называется не minecraft. Всё равно сохранить этот путь?", L"The selected folder is not named minecraft. Save this path anyway?").c_str(), L"RLMC", MB_YESNO | MB_ICONWARNING) != IDYES) return;
        }
        try {
            const auto directory = std::filesystem::path(AppDataPath()) / L"RLMC" / L"Launcher"; std::filesystem::create_directories(directory);
            WriteUtf8File(directory / L"minecraft-path.txt", folder.wstring());
            ShowLauncherMessageBox(hwnd_, (S(L"Путь сохранён: ", L"Path saved: ") + folder.wstring()).c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION);
        } catch (const std::exception& ex) { std::wstring msg(ex.what(), ex.what() + strlen(ex.what())); ShowLauncherMessageBox(hwnd_, msg.c_str(), L"RLMC", MB_OK | MB_ICONERROR); }
    }
    void LaunchSelectedInstaller(const wchar_t* title, const wchar_t* filter) {
        wchar_t path[MAX_PATH]{}; OPENFILENAMEW dialog{}; dialog.lStructSize = sizeof(dialog); dialog.hwndOwner = hwnd_;
        dialog.lpstrTitle = title; dialog.lpstrFilter = filter; dialog.lpstrFile = path; dialog.nMaxFile = MAX_PATH;
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (!GetOpenFileNameW(&dialog)) return;
        const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"open", path, nullptr, nullptr, SW_SHOWNORMAL));
        if (result <= 32) ShowLauncherMessageBox(hwnd_, S(L"Не удалось запустить выбранный установщик.", L"Could not launch the selected installer.").c_str(), L"RLMC", MB_OK | MB_ICONERROR);
    }
    void CloseBakkesProcesses() {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) { ShowLauncherMessageBox(hwnd_, S(L"Не удалось получить список процессов Windows.", L"Could not enumerate Windows processes.").c_str(), L"RLMC", MB_OK | MB_ICONERROR); return; }
        PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry); int closed = 0;
        if (Process32FirstW(snapshot, &entry)) do {
            std::wstring name(entry.szExeFile); std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c){ return static_cast<wchar_t>(std::towlower(c)); });
            if (name == L"bakkesmod.exe" || name == L"bakkesmodinjector.exe") {
                HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, entry.th32ProcessID);
                if (process) { if (TerminateProcess(process, 0)) { WaitForSingleObject(process, 1500); ++closed; } CloseHandle(process); }
            }
        } while (Process32NextW(snapshot, &entry));
        CloseHandle(snapshot);
        const std::wstring message = closed ? S(L"Процессы BakkesMod завершены.", L"BakkesMod processes have been closed.") : S(L"Активные процессы BakkesMod не найдены.", L"No running BakkesMod processes were found.");
        ShowLauncherMessageBox(hwnd_, message.c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION);
    }
    void RemoveReShade() {
        if (rocketLeaguePath_.empty() || !std::filesystem::exists(std::filesystem::path(rocketLeaguePath_) / L"RocketLeague.exe")) {
            ShowLauncherMessageBox(hwnd_, S(L"Сначала выбери корректную папку Binaries\\Win64 во вкладке установки.", L"First select a valid Binaries\\Win64 folder in Installation.").c_str(), L"RLMC", MB_OK | MB_ICONWARNING);
            return;
        }
        if (ShowLauncherMessageBox(hwnd_, S(L"Удалить ReShade из выбранной папки Rocket League? Папка reshade-shaders с файлами шейдеров тоже будет удалена.", L"Remove ReShade from the selected Rocket League folder? The reshade-shaders folder and its shader files will also be deleted.").c_str(), L"RLMC", MB_YESNO | MB_ICONWARNING) != IDYES) return;
        const auto game = std::filesystem::path(rocketLeaguePath_);
        std::error_code ec;
        bool removed = false;
        for (const wchar_t* name : {L"dxgi.dll", L"ReShade.ini", L"ReShade.log"}) {
            ec.clear();
            if (std::filesystem::remove(game / name, ec)) removed = true;
        }
        ec.clear();
        if (std::filesystem::exists(game / L"reshade-shaders", ec)) {
            std::filesystem::remove_all(game / L"reshade-shaders", ec);
            if (!ec) removed = true;
        }
        ShowLauncherMessageBox(hwnd_, (removed ? S(L"Файлы ReShade удалены.", L"ReShade files were removed.") : S(L"Файлы ReShade не найдены в выбранной папке.", L"No ReShade files were found in the selected folder.")).c_str(), L"RLMC", MB_OK | (removed ? MB_ICONINFORMATION : MB_ICONWARNING));
    }
    void UninstallBakkesMod() {
        const auto appData = std::filesystem::path(AppDataPath()) / L"bakkesmod";
        wchar_t pf86[MAX_PATH]{}, pf[MAX_PATH]{}; GetEnvironmentVariableW(L"ProgramFiles(x86)", pf86, MAX_PATH); GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH);
        std::vector<std::filesystem::path> roots{appData}; if (*pf86) roots.emplace_back(std::filesystem::path(pf86) / L"BakkesMod"); if (*pf) roots.emplace_back(std::filesystem::path(pf) / L"BakkesMod");
        std::filesystem::path found;
        for (const auto& root : roots) {
            std::error_code ec; if (!std::filesystem::exists(root, ec)) continue;
            std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
            for (; it != end && !ec; it.increment(ec)) if (it->is_regular_file(ec) && _wcsicmp(it->path().filename().c_str(), L"unins000.exe") == 0) { found = it->path(); break; }
            if (!found.empty()) break;
        }
        if (found.empty()) { ShowLauncherMessageBox(hwnd_, S(L"unins000.exe не найден. Удали BakkesMod через Параметры Windows → Приложения → Установленные приложения.", L"unins000.exe was not found. Uninstall BakkesMod through Windows Settings → Apps → Installed apps.").c_str(), L"RLMC", MB_OK | MB_ICONWARNING); return; }
        if (ShowLauncherMessageBox(hwnd_, S(L"Будет запущен деинсталлятор BakkesMod. Продолжить?", L"The BakkesMod uninstaller will be launched. Continue?").c_str(), L"RLMC", MB_YESNO | MB_ICONWARNING) != IDYES) return;
        const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"open", found.c_str(), nullptr, found.parent_path().c_str(), SW_SHOWNORMAL));
        if (result <= 32) ShowLauncherMessageBox(hwnd_, S(L"Не удалось запустить деинсталлятор.", L"Could not launch the uninstaller.").c_str(), L"RLMC", MB_OK | MB_ICONERROR);
    }
    void FocusRocketLeagueWindow() {
        HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);if(snapshot==INVALID_HANDLE_VALUE)return;
        PROCESSENTRY32W e{};e.dwSize=sizeof(e);DWORD pid=0;if(Process32FirstW(snapshot,&e))do{if(_wcsicmp(e.szExeFile,L"RocketLeague.exe")==0){pid=e.th32ProcessID;break;}}while(Process32NextW(snapshot,&e));CloseHandle(snapshot);if(!pid)return;
        struct Search { DWORD pid; HWND window; } search{pid,nullptr};
        EnumWindows([](HWND window,LPARAM value)->BOOL{auto* s=reinterpret_cast<Search*>(value);DWORD owner{};GetWindowThreadProcessId(window,&owner);if(owner==s->pid&&IsWindowVisible(window)&&GetWindow(window,GW_OWNER)==nullptr){s->window=window;return FALSE;}return TRUE;},reinterpret_cast<LPARAM>(&search));
        if(search.window){ShowWindow(search.window,SW_RESTORE);SetForegroundWindow(search.window);}
    }
    void PrepareCarPlayerPosition() {
        WSADATA data{}; if (WSAStartup(MAKEWORD(2,2),&data)!=0) { ShowLauncherMessageBox(hwnd_,L"Winsock initialization failed.",L"RLMC",MB_OK|MB_ICONERROR); return; }
        SOCKET sock=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP); if(sock==INVALID_SOCKET){WSACleanup();ShowLauncherMessageBox(hwnd_,L"Could not create Minecraft control socket.",L"RLMC",MB_OK|MB_ICONERROR);return;}
        DWORD timeout=2500;setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout));
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(31419);InetPtonA(AF_INET,"127.0.0.1",&address.sin_addr);
        if(connect(sock,reinterpret_cast<sockaddr*>(&address),sizeof(address))==SOCKET_ERROR){closesocket(sock);WSACleanup();ShowLauncherMessageBox(hwnd_,S(L"Не удалось подключиться к Minecraft. Убедись, что мир открыт.",L"Could not connect to Minecraft. Make sure the world is open.").c_str(),L"RLMC",MB_OK|MB_ICONWARNING);return;}
        const char request[]="TELEPORT_SELF\n";send(sock,request,static_cast<int>(sizeof(request)-1),0);char response[256]{};int n=recv(sock,response,sizeof(response)-1,0);closesocket(sock);WSACleanup();
        if(n<=0||std::string(response).rfind("OK",0)!=0){ShowLauncherMessageBox(hwnd_,S(L"Minecraft не подтвердил подготовку позиции игрока.",L"Minecraft did not confirm the player position setup.").c_str(),L"RLMC",MB_OK|MB_ICONWARNING);return;}
        launchStep_=8;SaveLaunchWizard();FocusRocketLeagueWindow();InvalidateRect(hwnd_,nullptr,FALSE);
    }
    void Handle(int id) {
        if (id == 31) { installStep_=2; SaveInstallProgress(); InvalidateRect(hwnd_,nullptr,FALSE); return; }
        if (id == 38) { auto f=ChooseFolder(S(L"Выбери папку Binaries\\Win64 с RocketLeague.exe",L"Select Binaries\\Win64 containing RocketLeague.exe").c_str()); if(!f.empty()){rocketLeaguePath_=f.wstring();SaveInstallProgress();} InvalidateRect(hwnd_,nullptr,FALSE); return; }
        if (id == 39) {
            if(rocketLeaguePath_.empty()||!std::filesystem::exists(std::filesystem::path(rocketLeaguePath_)/L"RocketLeague.exe")){ShowLauncherMessageBox(hwnd_,S(L"В выбранной папке нет RocketLeague.exe.",L"RocketLeague.exe was not found in the selected folder.").c_str(),L"RLMC",MB_OK|MB_ICONWARNING);return;}
            const auto game=std::filesystem::path(rocketLeaguePath_);
            const bool fx=CopyBuildResource(209,L"RLMC_Overlay.fx",game/L"reshade-shaders"/L"Shaders"/L"RLMC_Overlay.fx");
            const bool addon=CopyBuildResource(201,L"RLMCOverlayAddon.addon64",game/L"RLMCOverlayAddon.addon64");
            if(fx&&addon){installStep_=3;SaveInstallProgress();ShowLauncherMessageBox(hwnd_,S(L"RLMC_Overlay.fx и RLMCOverlayAddon.addon64 установлены.",L"RLMC_Overlay.fx and RLMCOverlayAddon.addon64 were installed.").c_str(),L"RLMC",MB_OK|MB_ICONINFORMATION);}
            InvalidateRect(hwnd_,nullptr,FALSE);return;
        }
        if (id == 40) { if(bakkesPluginsPath_.empty()) bakkesPluginsPath_=(std::filesystem::path(AppDataPath())/L"bakkesmod"/L"bakkesmod"/L"plugins").wstring(); auto f=ChooseFolder(S(L"Выбери папку plugins BakkesMod",L"Select BakkesMod plugins folder").c_str());if(!f.empty()){bakkesPluginsPath_=f.wstring();SaveInstallProgress();}InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 41) {
            if(bakkesPluginsPath_.empty()||!std::filesystem::exists(bakkesPluginsPath_)){ShowLauncherMessageBox(hwnd_,S(L"Папка plugins не найдена.",L"Plugins folder not found.").c_str(),L"RLMC",MB_OK|MB_ICONWARNING);return;}
            const auto folder=std::filesystem::path(bakkesPluginsPath_);
            const bool a=CopyBuildResource(202,L"RLMCViewProbe.dll",folder/L"RLMCViewProbe.dll");
            const bool b=CopyBuildResource(203,L"CameraControl.dll",folder/L"CameraControl.dll");
            if(a&&b){installStep_=4;SaveInstallProgress();ShowLauncherMessageBox(hwnd_,S(L"RLMCViewProbe.dll и CameraControl.dll установлены.",L"RLMCViewProbe.dll and CameraControl.dll were installed.").c_str(),L"RLMC",MB_OK|MB_ICONINFORMATION);}
            InvalidateRect(hwnd_,nullptr,FALSE);return;
        }
        if (id == 42 || id == 49) { installStep_=std::min(9,installStep_+1);SaveInstallProgress();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 43 || id == 44) { installRoute_=id==43?L"Prism":L"Manual";installStep_=id==43?6:7;SaveInstallProgress();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 45) { auto folder=ChooseFolder(S(L"Выбери папку для RL-MC-Bridge.zip",L"Choose a destination folder for RL-MC-Bridge.zip").c_str());if(folder.empty())return;if(!CopyBuildResource(206,L"RL-MC-Bridge.zip",folder/L"RL-MC-Bridge.zip"))return;ShowLauncherMessageBox(hwnd_,S(L"Архив скопирован. Импортируй его в Prism Launcher → Добавить экземпляр → Импорт.",L"Archive copied. Import it in Prism Launcher → Add instance → Import.").c_str(),L"RLMC",MB_OK|MB_ICONINFORMATION);installStep_=9;SaveInstallProgress();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 46) {
            auto root=ChooseFolder(S(L"Выбери папку minecraft именно созданного экземпляра RLMC",L"Select the minecraft folder of the RLMC instance you created").c_str());if(root.empty())return;
            if(_wcsicmp(root.filename().c_str(),L"minecraft")!=0&&ShowLauncherMessageBox(hwnd_,S(L"Папка называется не minecraft. Продолжить всё равно?",L"The folder is not named minecraft. Continue anyway?").c_str(),L"RLMC",MB_YESNO|MB_ICONWARNING)!=IDYES)return;
            std::error_code ec;std::filesystem::create_directories(root/L"mods",ec);std::filesystem::create_directories(root/L"saves",ec);
            const bool jar=CopyBuildResource(207,L"rlmc-bridge-capture.jar",root/L"mods"/L"rlmc-bridge-capture.jar");
            const bool world=CopyBuildResource(208,L"RLMCworld.zip",root/L"saves"/L"RLMCworld.zip");
            if(!jar||!world)return;
            try{std::filesystem::create_directories(PreferencesDirectory());WriteUtf8File(PreferencesDirectory()/L"minecraft-path.txt",root.wstring());}catch(...){}
            installStep_=8;installRoute_=L"Manual";SaveInstallProgress();ShowLauncherMessageBox(hwnd_,S(L"JAR скопирован в mods, RLMCworld.zip — в saves. Теперь запусти именно эту сборку Minecraft.",L"The JAR was copied to mods and RLMCworld.zip to saves. Now launch this Minecraft instance.").c_str(),L"RLMC",MB_OK|MB_ICONINFORMATION);InvalidateRect(hwnd_,nullptr,FALSE);return;
        }
        if (id == 47) { const auto mc=std::filesystem::path(AppDataPath())/L".minecraft"; ShellExecuteW(hwnd_,L"open",mc.c_str(),nullptr,nullptr,SW_SHOWNORMAL);return; }
        if (id == 48) { auto root=ReadUtf8File(PreferencesDirectory()/L"minecraft-path.txt");if(root.empty()){ShowLauncherMessageBox(hwnd_,S(L"Сначала выбери папку minecraft и скопируй в неё JAR и мир.",L"First select the minecraft folder and copy the JAR and world into it.").c_str(),L"RLMC",MB_OK|MB_ICONWARNING);return;}std::filesystem::path mc(root);bool jarFound=false;std::error_code ec;try{if(std::filesystem::exists(mc/L"mods",ec))for(const auto& f:std::filesystem::directory_iterator(mc/L"mods",ec))if(f.is_regular_file()&&f.path().extension()==L".jar"&&f.path().filename().wstring().find(L"rlmc-bridge-capture")!=std::wstring::npos){jarFound=true;break;}}catch(...){}bool worldFound=std::filesystem::exists(mc/L"saves"/L"RLMCworld.zip");if(!jarFound||!worldFound){ShowLauncherMessageBox(hwnd_,S(L"Проверка не пройдена. Убедись, что RLMC JAR находится в mods, а RLMCworld.zip — в saves выбранной сборки.",L"Verification failed. Make sure the RLMC JAR is in mods and RLMCworld.zip is in saves of the selected instance.").c_str(),L"RLMC",MB_OK|MB_ICONWARNING);return;}installStep_=9;SaveInstallProgress();if(ShowLauncherMessageBox(hwnd_,S(L"JAR и мир найдены. Основные шаги установки пройдены. Перейти во вкладку «Запуск»?",L"The JAR and world were found. Installation is complete. Open the Launch tab?").c_str(),L"RLMC",MB_YESNO|MB_ICONINFORMATION)==IDYES){page_=Page::Launch;scroll_=0;}InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 59) { if(ShowLauncherMessageBox(hwnd_,S(L"Сбросить прогресс установки?",L"Reset installation progress?").c_str(),L"RLMC",MB_YESNO|MB_ICONQUESTION)==IDYES){installStep_=0;installRoute_.clear();SaveInstallProgress();InvalidateRect(hwnd_,nullptr,FALSE);}return; }
        if (id == 112) { ShellExecuteW(hwnd_, L"open", L"https://reshade.me/", nullptr, nullptr, SW_SHOWNORMAL); return; }
        if (id == 100) { launchStep_=1;SaveLaunchWizard();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 101 || id == 102) { launchSide_=id==101?1:2;launchStep_=1;SaveLaunchWizard();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 103) { launchStep_=2;SaveLaunchWizard();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 104) { if(ShowLauncherMessageBox(hwnd_,S(L"Лаунчер включит необходимые компоненты RLMC. Убедись, что Rocket League запущена без EAC и оба дополнения BakkesMod включены.",L"The launcher will enable the required RLMC components. Make sure Rocket League is running without EAC and both BakkesMod plugins are enabled.").c_str(),S(L"Подготовить игру",L"Prepare game").c_str(),MB_YESNO|MB_ICONQUESTION)!=IDYES)return;try { auto result=SendViewProbeCommand("START_SETUP");ShowRuntimeResult(S(L"Подготовка Rocket League",L"Prepare Rocket League"),result);launchStep_=3;SaveLaunchWizard(); } catch(const std::exception& ex){std::wstring m(ex.what(),ex.what()+strlen(ex.what()));ShowLauncherMessageBox(hwnd_,m.c_str(),S(L"Не удалось подготовить Rocket League",L"Could not prepare Rocket League").c_str(),MB_OK|MB_ICONWARNING);}InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 105) { launchStep_=4;SaveLaunchWizard();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 106 || id == 107) { launchRole_=id==106?1:2; if(id==107) StopRouter(); launchStep_=5;SaveLaunchWizard();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 108) { launchStep_=launchRole_==1?6:7;SaveLaunchWizard();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 109) { if(ShowLauncherMessageBox(hwnd_,S(L"Совместить положение Стива с Rocket League? Убедись, что мир Minecraft загружен.",L"Synchronize Steve's position with Rocket League? Make sure the Minecraft world is loaded.").c_str(),S(L"Подготовка Стива",L"Prepare Steve").c_str(),MB_YESNO|MB_ICONQUESTION)!=IDYES)return;try { auto result=SendViewProbeCommand("SYNC_CENTER");ShowRuntimeResult(S(L"Синхронизация Стива",L"Steve synchronization"),result);launchStep_=8;SaveLaunchWizard();FocusRocketLeagueWindow(); } catch(const std::exception& ex){std::wstring m(ex.what(),ex.what()+strlen(ex.what()));ShowLauncherMessageBox(hwnd_,m.c_str(),S(L"Не удалось синхронизировать Стива",L"Could not synchronize Steve").c_str(),MB_OK|MB_ICONWARNING);}InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 110) { page_=Page::Host;scroll_=0;launchStep_=8;hostAutoOpenedAfterLaunch_=true;SaveLaunchWizard();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 111) { PrepareCarPlayerPosition(); return; }
        if (id == 30) { ShellExecuteW(hwnd_, L"open", L"https://bakkesmod.com/download.php", nullptr, nullptr, SW_SHOWNORMAL); return; }
        if (id == 31) { installStep_=2;SaveInstallProgress();InvalidateRect(hwnd_,nullptr,FALSE);return; }
        if (id == 32) { CopySelectedFileToFolder(S(L"Выбери RLMCOverlayAddon.addon64", L"Select RLMCOverlayAddon.addon64").c_str(), S(L"Выбери папку Binaries\\Win64 с RocketLeague.exe", L"Select the Binaries\\Win64 folder containing RocketLeague.exe").c_str(), L"RLMC addon (*.addon64)\0*.addon64\0All files (*.*)\0*.*\0\0"); return; }
        if (id == 33) { InstallBakkesPlugins(); return; }
        if (id == 34) { ShellExecuteW(hwnd_, L"open", L"https://reshade.me/", nullptr, nullptr, SW_SHOWNORMAL); return; }
        if (id == 35) { ShowLauncherMessageBox(hwnd_, S(L"Создай или импортируй экземпляр RLMC в Prism Launcher. После этого выбери его папку minecraft на следующем шаге.", L"Create or import the RLMC instance in Prism Launcher. Then select its minecraft folder in the next step.").c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION); return; }
        if (id == 36) { SaveMinecraftFolder(); return; }
        if (id == 37) {
            const auto path = std::filesystem::path(AppDataPath()) / L"RLMC" / L"Launcher" / L"minecraft-path.txt"; const auto value = ReadUtf8File(path);
            if (value.empty() || !std::filesystem::exists(value)) ShowLauncherMessageBox(hwnd_, S(L"Папка Minecraft ещё не выбрана или больше не существует.", L"The Minecraft folder has not been selected or no longer exists.").c_str(), L"RLMC", MB_OK | MB_ICONWARNING);
            else ShowLauncherMessageBox(hwnd_, (S(L"Путь Minecraft найден: ", L"Minecraft path found: ") + value).c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION); return;
        }
        if (id == 60) { RemoveReShade(); return; }
        if (id == 61) { CloseBakkesProcesses(); return; }
        if (id == 62) { UninstallBakkesMod(); return; }
        if (id == 900) { ShowWindow(hwnd_, SW_MINIMIZE); return; }
        if (id == 901) { ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE); return; }
        if (id == 902) { SendMessageW(hwnd_, WM_CLOSE, 0, 0); return; }
        if (id == 1000) { languageMenuOpen_ = !languageMenuOpen_; InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id >= 1100 && id < 1106) {
            const wchar_t* values[] = {L"ru", L"en", L"es", L"de", L"fr", L"pt-BR"}; lang_ = values[id - 1100];
            languageMenuOpen_ = false; SaveLanguage(); if (FAILED(CreateTextFormats())) { ShowLauncherMessageBox(hwnd_, L"Could not update text rendering for the selected language.", L"RLMC", MB_OK | MB_ICONERROR); } InvalidateRect(hwnd_, nullptr, FALSE); return;
        }
        if (id == 20) {
            SaveBalance(); if (balanceDirty_) return;
            try { const auto result = SendViewProbeCommand("BALANCE_RELOAD"); ShowRuntimeResult(S(L"Баланс сохранён и применён", L"Balance saved and applied"), result); }
            catch (...) { ShowLauncherMessageBox(hwnd_, S(L"Баланс сохранён в файл, но ViewProbe сейчас недоступен. Настройки применятся при следующей загрузке или выполни rlmc_balance_reload в BakkesMod.", L"Balance was saved to disk, but ViewProbe is unavailable. The settings will apply on the next load, or run rlmc_balance_reload in BakkesMod.").c_str(), L"RLMC", MB_OK | MB_ICONINFORMATION); }
            return;
        }
        if (id == 21) { for (size_t i = 0; i < kBalanceParams.size(); ++i) balanceValues_[i] = defaultBalanceValues_[i]; balanceDirty_ = true; InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id == 22) { CopyBalanceCode(); return; }
        if (id == 23) { PasteBalanceCode(); return; }
        if (id >= 50 && id < 56) { launchDone_[static_cast<size_t>(id - 50)] = !launchDone_[static_cast<size_t>(id - 50)]; SaveLaunchProgress(); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id == 57) { if(ShowLauncherMessageBox(hwnd_,S(L"Запустить инструкцию подготовки к игре заново? Текущий прогресс запуска будет сброшен.",L"Restart the launch guide? Current launch progress will be reset.").c_str(),S(L"Перезапуск инструкции",L"Restart guide").c_str(),MB_YESNO|MB_ICONQUESTION)==IDYES){launchStep_=0;launchSide_=0;launchRole_=0;hostAutoOpenedAfterLaunch_=false;SaveLaunchWizard();} InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id == 17) { capturingHotkey_=true; hotkeyCaptureStatus_=S(L"Нажми Ctrl/Shift/Alt + клавиша. Esc — отмена.",L"Press Ctrl/Shift/Alt + a key. Esc cancels."); SetFocus(hwnd_); InvalidateRect(hwnd_,nullptr,FALSE); return; }
        if (id == 10) { StartRouter(); return; }
        if (id == 11) { ToggleRouterPause(); return; }
        if (id == 12) { StopRouter(); StartRouter(); return; }
        if (id == 13) { StopRouter(); return; }
        if (id == 16) { autoStartRouter_ = !autoStartRouter_; SaveAutoStartRouter(); if (autoStartRouter_ && !routerRunning_) StartRouter(true); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id == 14) { RunViewProbe("CAMERA_HIDE_SYNC", S(L"Синхронизация камеры", L"Camera synchronization").c_str(), true); return; }
        if (id == 15) { RunViewProbe("CAMERA_RESTORE", S(L"Возврат камеры", L"Restore camera").c_str(), true); return; }
        if (id == 70) { RequestHostStatus(); return; }
        if (id == 71) { RunMinecraftAdmin("RESTORE_BARRIERS", S(L"Восстановление арены", L"Arena recovery").c_str()); return; }
        if (id == 72) { RunMinecraftAdmin("STARTER_KIT", S(L"Стартовый набор", L"Starter kit").c_str()); return; }
        if (id == 73) { RunMinecraftAdmin("PERMANENT_SPEED|" + std::to_string(speedLevel_), S(L"Эффект скорости", L"Speed effect").c_str()); return; }
        if (id == 74) { RunMinecraftAdmin("PERMANENT_JUMP|" + std::to_string(jumpLevel_), S(L"Эффект прыгучести", L"Jump Boost").c_str()); return; }
        if (id == 76) { speedLevel_ = std::max(1, speedLevel_ - 1); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id == 77) { speedLevel_ = std::min(5, speedLevel_ + 1); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id == 78) { jumpLevel_ = std::max(1, jumpLevel_ - 1); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id == 79) { jumpLevel_ = std::min(5, jumpLevel_ + 1); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (id == 75) { RunMinecraftAdmin("CLEAR_EFFECTS", S(L"Снятие эффектов", L"Clear effects").c_str(), true); return; }
    }
    HWND hwnd_{}; float width_{1240.0f}, height_{820.0f}; UINT dpi_{96}; Page page_{Page::Input}; std::wstring lang_{L"en"}; bool languageMenuOpen_{}; bool balanceDirty_{}; bool routerRunning_{}; bool routerPaused_{}; bool routerMinecraftMode_{}; bool lastMinecraftMode_{}; bool inputWarningShownThisRun_{}; bool cameraSynced_{}; bool cameraStatusKnown_{}; ULONGLONG lastCameraRefreshMs_{}; bool hostConnected_{}; bool hostPermissions_{}; bool hostRefreshPending_{}; ULONGLONG lastHostRefreshMs_{}; bool hostAutoOpenedAfterLaunch_{}; bool autoStartRouter_{true}; bool capturingHotkey_{}; std::wstring hotkeyCaptureStatus_; int speedLevel_{2}; int jumpLevel_{2}; int pauseHotkeyVk_{VK_F8}; int pauseHotkeyModifiers_{3}; HANDLE routerProcess_{}; HANDLE routerJob_{}; int draggingBalance_{-1}; std::wstring routerStatus_{L"Minecraft input is not running."}; std::wstring hostStatus_{L"Server not connected"}; std::array<double,28> balanceValues_{}; std::array<double,28> defaultBalanceValues_{}; HWND balanceEdit_{}; int balanceEditIndex_{-1}; HWND balanceCodeEdit_{}; HFONT balanceCodeFont_{}; std::wstring lastBalanceCode_; std::array<bool,6> launchDone_{}; int installStep_{}; int launchStep_{}; int launchSide_{}; int launchRole_{}; std::wstring installRoute_, rocketLeaguePath_, bakkesPluginsPath_; float mouseX_{-100}, mouseY_{-100}, scroll_{}, maxScroll_{}; std::vector<Hit> hits_;
    ComPtr<ID2D1Factory>factory_;ComPtr<ID2D1HwndRenderTarget>target_;ComPtr<ID2D1Bitmap>launcherIconBitmap_;ComPtr<IDWriteFactory>writeFactory_;ComPtr<IDWriteTextFormat>normal_,semi_,title_,tiny_;
};
struct StyledDialogState { HWND owner{}; int result{IDCANCEL}; int enterResult{IDOK}; COLORREF accent{RGB(88,174,207)}; HFONT font{}; HBRUSH background{}; };
LRESULT CALLBACK StyledDialogProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* state=reinterpret_cast<StyledDialogState*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if(msg==WM_NCCREATE){auto* cs=reinterpret_cast<CREATESTRUCTW*>(lp);state=static_cast<StyledDialogState*>(cs->lpCreateParams);SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(state));}
    if(!state)return DefWindowProcW(hwnd,msg,wp,lp);
    switch(msg){
    case WM_ERASEBKGND:return 1;
    case WM_CTLCOLORSTATIC:{HDC dc=reinterpret_cast<HDC>(wp);SetTextColor(dc,RGB(DialogText.r,DialogText.g,DialogText.b));SetBkColor(dc,RGB(DialogSurface.r,DialogSurface.g,DialogSurface.b));return reinterpret_cast<LRESULT>(state->background);}
    case WM_DRAWITEM:{auto* d=reinterpret_cast<DRAWITEMSTRUCT*>(lp);if(d->CtlType==ODT_BUTTON){const bool primary=d->CtlID==IDOK||d->CtlID==IDYES;const bool pressed=(d->itemState&ODS_SELECTED)!=0;HBRUSH b=CreateSolidBrush(pressed?RGB(DialogButtonPressed.r,DialogButtonPressed.g,DialogButtonPressed.b):primary?RGB(DialogButtonPrimary.r,DialogButtonPrimary.g,DialogButtonPrimary.b):RGB(DialogButtonSecondary.r,DialogButtonSecondary.g,DialogButtonSecondary.b));FillRect(d->hDC,&d->rcItem,b);DeleteObject(b);HBRUSH edge=CreateSolidBrush(RGB(DialogBorder.r,DialogBorder.g,DialogBorder.b));FrameRect(d->hDC,&d->rcItem,edge);DeleteObject(edge);SetBkMode(d->hDC,TRANSPARENT);SetTextColor(d->hDC,RGB(DialogTextStrong.r,DialogTextStrong.g,DialogTextStrong.b));wchar_t label[64]{};GetWindowTextW(d->hwndItem,label,64);DrawTextW(d->hDC,label,-1,&d->rcItem,DT_CENTER|DT_VCENTER|DT_SINGLELINE);return TRUE;}break;}
    case WM_COMMAND: if(LOWORD(wp)==IDOK||LOWORD(wp)==IDYES||LOWORD(wp)==IDNO||LOWORD(wp)==IDCANCEL){state->result=LOWORD(wp);DestroyWindow(hwnd);return 0;}break;
    case WM_KEYDOWN:if(wp==VK_ESCAPE){state->result=IDCANCEL;DestroyWindow(hwnd);return 0;}if(wp==VK_RETURN){state->result=state->enterResult;DestroyWindow(hwnd);return 0;}break;
    case WM_CLOSE:state->result=IDCANCEL;DestroyWindow(hwnd);return 0;
    case WM_PAINT:{PAINTSTRUCT ps{};HDC dc=BeginPaint(hwnd,&ps);RECT rc{};GetClientRect(hwnd,&rc);HBRUSH b=CreateSolidBrush(RGB(DialogSurface.r,DialogSurface.g,DialogSurface.b));FillRect(dc,&rc,b);DeleteObject(b);RECT header{0,0,rc.right,58};HBRUSH hb=CreateSolidBrush(RGB(DialogHeader.r,DialogHeader.g,DialogHeader.b));FillRect(dc,&header,hb);DeleteObject(hb);HBRUSH ab=CreateSolidBrush(state->accent);RECT mark{20,18,24,42};FillRect(dc,&mark,ab);DeleteObject(ab);EndPaint(hwnd,&ps);return 0;}
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
int ShowLauncherMessageBox(HWND owner,const wchar_t* message,const wchar_t* title,UINT flags) {
    static ATOM cls=0;static const wchar_t* className=L"RLMCStyledDialog";
    if(!cls){WNDCLASSEXW wc{sizeof(wc)};wc.lpfnWndProc=StyledDialogProc;wc.hInstance=GetModuleHandleW(nullptr);wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hbrBackground=nullptr;wc.lpszClassName=className;cls=RegisterClassExW(&wc);}
    const std::wstring body=message?message:L"";const std::wstring heading=title?title:L"RLMC";
    HDC screen=GetDC(nullptr);HFONT font=CreateFontW(-MulDiv(12,GetDpiForSystem(),72),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Segoe UI");HGDIOBJ old=SelectObject(screen,font);RECT measure{0,0,460,1000};DrawTextW(screen,body.c_str(),-1,&measure,DT_CALCRECT|DT_WORDBREAK|DT_NOPREFIX);SelectObject(screen,old);ReleaseDC(nullptr,screen);
    const int measuredBodyH=static_cast<int>(measure.bottom-measure.top);const int bodyH=std::clamp<int>(measuredBodyH,42,390);const bool yesNo=(flags&MB_YESNO)==MB_YESNO;const bool yesNoCancel=(flags&MB_YESNOCANCEL)==MB_YESNOCANCEL;const bool okCancel=(flags&MB_OKCANCEL)==MB_OKCANCEL;const int height=58+bodyH+78;const int width=520;
    StyledDialogState state{};state.owner=owner;state.enterResult=(yesNo||yesNoCancel)?IDYES:IDOK;state.font=font;state.background=CreateSolidBrush(RGB(DialogSurface.r,DialogSurface.g,DialogSurface.b));state.accent=(flags&MB_ICONERROR)?RGB(224,111,119):(flags&MB_ICONWARNING)?RGB(225,175,89):RGB(88,174,207);
    const bool topmost=(flags&MB_TOPMOST)!=0;HWND hwnd=CreateWindowExW((topmost?WS_EX_TOPMOST:0),className,heading.c_str(),WS_POPUP|WS_CLIPCHILDREN,CW_USEDEFAULT,CW_USEDEFAULT,width,height,owner,nullptr,GetModuleHandleW(nullptr),&state);
    if(!hwnd){DeleteObject(font);DeleteObject(state.background);return ::MessageBoxW(owner,message,title,flags);}
    RECT wr{};GetWindowRect(hwnd,&wr);int x=0,y=0;if(owner&&IsWindow(owner)){RECT orc{};GetWindowRect(owner,&orc);x=orc.left+(orc.right-orc.left-width)/2;y=orc.top+(orc.bottom-orc.top-height)/2;}else{x=(GetSystemMetrics(SM_CXSCREEN)-width)/2;y=(GetSystemMetrics(SM_CYSCREEN)-height)/2;}SetWindowPos(hwnd,topmost?HWND_TOPMOST:HWND_TOP,x,y,width,height,SWP_SHOWWINDOW|SWP_FRAMECHANGED);const COLORREF noFrame=static_cast<COLORREF>(0xFFFFFFFEu);DwmSetWindowAttribute(hwnd,DWMWA_BORDER_COLOR,&noFrame,sizeof(noFrame));HRGN rounded=CreateRoundRectRgn(0,0,width+1,height+1,22,22);SetWindowRgn(hwnd,rounded,TRUE);
    HWND titleText=CreateWindowExW(0,L"STATIC",heading.c_str(),WS_CHILD|WS_VISIBLE|SS_LEFT,32,14,450,34,hwnd,nullptr,GetModuleHandleW(nullptr),nullptr);SendMessageW(titleText,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
    HWND bodyText=CreateWindowExW(0,L"STATIC",body.c_str(),WS_CHILD|WS_VISIBLE|SS_LEFT|SS_NOPREFIX,28,66,464,bodyH+8,hwnd,nullptr,GetModuleHandleW(nullptr),nullptr);SendMessageW(bodyText,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
    wchar_t localAppData[32768]{};DWORD localLength=GetEnvironmentVariableW(L"LOCALAPPDATA",localAppData,static_cast<DWORD>(std::size(localAppData)));std::string languageCode="en";if(localLength&&localLength<std::size(localAppData)){std::ifstream language(std::filesystem::path(localAppData)/L"RLMC"/L"Launcher"/L"language.txt",std::ios::binary);std::getline(language,languageCode);}
    std::wstring yes=L"Yes",no=L"No",cancel=L"Cancel",ok=L"OK";
    if(languageCode=="ru"){yes=L"Да";no=L"Нет";cancel=L"Отмена";ok=L"Понятно";}
    else if(languageCode=="es"){yes=L"Sí";no=L"No";cancel=L"Cancelar";ok=L"Aceptar";}
    else if(languageCode=="de"){yes=L"Ja";no=L"Nein";cancel=L"Abbrechen";ok=L"OK";}
    else if(languageCode=="fr"){yes=L"Oui";no=L"Non";cancel=L"Annuler";ok=L"OK";}
    else if(languageCode=="pt-BR"){yes=L"Sim";no=L"Não";cancel=L"Cancelar";ok=L"OK";}
    auto addButton=[&](int id,const wchar_t* label,int left,bool isDefault=false){DWORD style=WS_CHILD|WS_VISIBLE|BS_OWNERDRAW|WS_TABSTOP|(isDefault?BS_DEFPUSHBUTTON:0);HWND b=CreateWindowExW(0,L"BUTTON",label,style,left,height-54,108,36,hwnd,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),GetModuleHandleW(nullptr),nullptr);SendMessageW(b,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);};
    if(yesNoCancel){addButton(IDYES,yes.c_str(),width-368,true);addButton(IDNO,no.c_str(),width-248);addButton(IDCANCEL,cancel.c_str(),width-128);}else if(yesNo){addButton(IDYES,yes.c_str(),width-248,true);addButton(IDNO,no.c_str(),width-128);}else if(okCancel){addButton(IDOK,ok.c_str(),width-248,true);addButton(IDCANCEL,cancel.c_str(),width-128);}else addButton(IDOK,ok.c_str(),width-128,true);
    SendMessageW(hwnd,DM_SETDEFID,static_cast<WPARAM>(state.enterResult),0);SetFocus(GetDlgItem(hwnd,state.enterResult));if(owner)EnableWindow(owner,FALSE);ShowWindow(hwnd,SW_SHOW);SetForegroundWindow(hwnd);
    MSG msg{};while(IsWindow(hwnd)&&GetMessageW(&msg,nullptr,0,0)>0){if(!IsDialogMessageW(hwnd,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}}
    if(owner){EnableWindow(owner,TRUE);SetForegroundWindow(owner);}DeleteObject(font);DeleteObject(state.background);return state.result;
}
HBRUSH g_balanceEditBrush=nullptr;
std::unique_ptr<Launcher>g_app;
LRESULT CALLBACK WndProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp){switch(msg){case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: { const int controlId = GetDlgCtrlID(reinterpret_cast<HWND>(lp)); if (controlId == 4001 || controlId == 4002) { HDC dc = reinterpret_cast<HDC>(wp); SetTextColor(dc, RGB(236,242,248)); SetBkColor(dc, RGB(16,29,42)); if (!g_balanceEditBrush) g_balanceEditBrush = CreateSolidBrush(RGB(16,29,42)); return reinterpret_cast<LRESULT>(g_balanceEditBrush); } break; }case WM_CREATE:g_app=std::make_unique<Launcher>(hwnd);if(FAILED(g_app->Initialize()))return -1;SetTimer(hwnd,1,1000,nullptr);PostMessageW(hwnd, WM_APP + 41, 0, 0);return 0;case WM_TIMER:if(wp==1&&g_app)g_app->PollState();return 0;case WM_NCCALCSIZE:if(wp)return 0;break;case WM_NCPAINT:return 0;case WM_NCACTIVATE:if(wp==FALSE){const COLORREF frame=RGB(9,15,23);DwmSetWindowAttribute(hwnd,DWMWA_BORDER_COLOR,&frame,sizeof(frame));}return TRUE;case WM_APP+41:if(g_app)g_app->AutoStartIfEnabled();return 0;case WM_APP+42:if(g_app){g_app->SetPage(Page::Host);}return 0;case WM_APP+43:if(g_app)g_app->ApplyHostStatus(reinterpret_cast<std::string*>(lp));else delete reinterpret_cast<std::string*>(lp);return 0;case WM_SIZE:if(g_app)g_app->Resize(LOWORD(lp),HIWORD(lp));return 0;case WM_PAINT:{PAINTSTRUCT ps{};BeginPaint(hwnd,&ps);if(g_app)g_app->Render();EndPaint(hwnd,&ps);return 0;}case WM_ERASEBKGND:return 1;case WM_KEYDOWN:case WM_SYSKEYDOWN:if(g_app && g_app->IsCapturingHotkey()){g_app->CaptureKey(static_cast<int>(wp));return 0;}break;case WM_COMMAND:if(g_app&&LOWORD(wp)==4001&&HIWORD(wp)==EN_KILLFOCUS){g_app->CommitBalanceEdit();return 0;}break;case WM_MOUSEMOVE:if(g_app)g_app->MouseMove((float)GET_X_LPARAM(lp),(float)GET_Y_LPARAM(lp));return 0;case WM_LBUTTONDOWN:if(g_app)g_app->MouseDown((float)GET_X_LPARAM(lp),(float)GET_Y_LPARAM(lp));return 0;case WM_LBUTTONUP:if(g_app)g_app->MouseUp((float)GET_X_LPARAM(lp),(float)GET_Y_LPARAM(lp));return 0;case WM_MOUSEWHEEL:if(g_app)g_app->Wheel(GET_WHEEL_DELTA_WPARAM(wp));return 0;case WM_CLOSE:if(g_app && !g_app->ConfirmClose())return 0;break;case WM_NCHITTEST:{LRESULT base=DefWindowProcW(hwnd,msg,wp,lp);if(base!=HTCLIENT)return base;if(g_app){POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};ScreenToClient(hwnd,&p);return g_app->HitTest(p);}return HTCLIENT;}case WM_GETMINMAXINFO:{auto* m = reinterpret_cast<MINMAXINFO*>(lp); const UINT dpi = GetDpiForWindow(hwnd); const int scaleDpi = static_cast<int>(dpi ? dpi : 96); m->ptMinTrackSize = {MulDiv(1080, scaleDpi, 96), MulDiv(720, scaleDpi, 96)}; return 0;}case WM_DPICHANGED:{const UINT newDpi = HIWORD(wp);if(g_app)g_app->DpiChanged(newDpi);auto* r = reinterpret_cast<RECT*>(lp);SetWindowPos(hwnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);if(g_app){RECT client{};GetClientRect(hwnd,&client);g_app->Resize(static_cast<UINT>(std::max<LONG>(1,client.right)),static_cast<UINT>(std::max<LONG>(1,client.bottom)));}return 0;}case WM_DESTROY:KillTimer(hwnd,1);g_app.reset();if(g_balanceEditBrush){DeleteObject(g_balanceEditBrush);g_balanceEditBrush=nullptr;}PostQuitMessage(0);return 0;}return DefWindowProcW(hwnd,msg,wp,lp);}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int show){SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);const UINT initialDpi=GetDpiForSystem();const int initialWidth=MulDiv(1240,static_cast<int>(initialDpi?initialDpi:96),96);const int initialHeight=MulDiv(820,static_cast<int>(initialDpi?initialDpi:96),96);WNDCLASSEXW wc{static_cast<UINT>(sizeof(wc))};wc.style=CS_HREDRAW|CS_VREDRAW;wc.lpfnWndProc=WndProc;wc.hInstance=instance;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(1));wc.hIconSm=wc.hIcon;wc.lpszClassName=kClassName;wc.hbrBackground=nullptr;if(!RegisterClassExW(&wc))return 1;HWND hwnd=CreateWindowExW(0,kClassName,L"RLMC Launcher",WS_POPUP|WS_THICKFRAME|WS_MINIMIZEBOX|WS_MAXIMIZEBOX|WS_SYSMENU|WS_CLIPCHILDREN,CW_USEDEFAULT,CW_USEDEFAULT,initialWidth,initialHeight,nullptr,nullptr,instance,nullptr);if(!hwnd)return 2;const COLORREF frameColor=RGB(9,15,23);DwmSetWindowAttribute(hwnd,DWMWA_BORDER_COLOR,&frameColor,sizeof(frameColor));DwmSetWindowAttribute(hwnd,DWMWA_CAPTION_COLOR,&frameColor,sizeof(frameColor));ShowWindow(hwnd,show);UpdateWindow(hwnd);MSG msg{};while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}return(int)msg.wParam;}
