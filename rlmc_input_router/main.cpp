#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winreg.h>
#include <mmsystem.h>
#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "Advapi32.lib")

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {
constexpr wchar_t kWindowClass[] = L"RLMCInputRouterRawInputWindow";
constexpr char kHost[] = "127.0.0.1";
constexpr unsigned short kPort = 31417;
constexpr wchar_t kControlPipeName[] = L"\\\\.\\pipe\\RLMCInputRouterControl_v2";
constexpr auto kSampleInterval = std::chrono::microseconds(8333); // target 120 Hz input sampling; pose remains 60 Hz

std::atomic<int> gMouseDx{0};
std::atomic<int> gMouseDy{0};
std::atomic<int> gMouseButtons{0};
std::atomic<bool> gGuiOpen{false};
std::mutex gInputEventsMutex;
std::deque<std::string> gInputEvents;
std::array<std::atomic_int, 256> gKeysDown{};
std::array<std::atomic_int, 256> gScanCodes{};
std::atomic<bool> gStop{false};
std::atomic<bool> gServerMode{false};
std::atomic<bool> gUserPaused{false};
std::atomic<int> gPauseToggleCount{0};
std::atomic<DWORD> gPauseHotkeyVk{VK_F8};
std::atomic<int> gPauseHotkeyModifiers{3}; // bit 0=Ctrl, bit 1=Shift, bit 2=Alt
std::atomic<bool> gPauseHotkeyLatched{false};
std::atomic<bool> gPauseHotkeyKeyConsumed{false};
std::atomic<bool> gResumeModifierRelease{false};
std::atomic<bool> gCtrlShiftLayoutSwitchInProgress{false};
std::atomic<bool> gAltShiftLayoutSwitchInProgress{false};
std::atomic<bool> gAltShiftShiftWasForwardedToMinecraft{false};
std::atomic<bool> gWinSpaceLayoutSwitchInProgress{false};
std::atomic<ULONG_PTR> gLastForegroundKeyboardLayout{0};
constexpr ULONG_PTR kLayoutSwitchInjectedTag = static_cast<ULONG_PTR>(0x524C4D434C41594FULL);
std::atomic<DWORD> gWindowThreadId{0};
HWND gWindow = nullptr;
HHOOK gKeyboardHook = nullptr;
HHOOK gMouseHook = nullptr;
std::ofstream gLog;
std::mutex gLogMutex;

void Log(const std::string& text) {
    std::lock_guard<std::mutex> lock(gLogMutex);
    if (gLog.is_open()) {
        gLog << text << "\n";
        gLog.flush();
    }
}

// Control records are sent by the network thread itself so they remain ordered with INPUT samples.
bool SendControlLine(SOCKET sock, const std::string& line) {
    std::size_t offset = 0;
    while (offset < line.size()) {
        const int sent = send(sock, line.data() + offset,
                              static_cast<int>(line.size() - offset), 0);
        if (sent <= 0) return false;
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

bool IsCtrlDown() {
    return gKeysDown[VK_LCONTROL].load() || gKeysDown[VK_RCONTROL].load() || gKeysDown[VK_CONTROL].load();
}

bool IsShiftDown() {
    return gKeysDown[VK_LSHIFT].load() || gKeysDown[VK_RSHIFT].load() || gKeysDown[VK_SHIFT].load();
}

bool IsAltDown() {
    return gKeysDown[VK_LMENU].load() || gKeysDown[VK_RMENU].load() || gKeysDown[VK_MENU].load();
}

bool IsAltGrDown() {
    // Windows usually reports AltGr as Right-Alt plus a synthetic Left-Ctrl press.
    return gKeysDown[VK_RMENU].load() && IsCtrlDown();
}

bool IsModifierKey(DWORD vk) {
    return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU;
}

bool IsWindowsKey(DWORD vk) {
    return vk == VK_LWIN || vk == VK_RWIN;
}

bool IsCtrlModifier(DWORD vk) {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL;
}

bool IsShiftModifier(DWORD vk) {
    return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT;
}

bool IsAltModifier(DWORD vk) {
    return vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU;
}

bool IsSystemShortcutKey(DWORD vk) {
    // Keep OS-level escape paths and Windows keyboard-layout switching usable while
    // Minecraft input is active. Ctrl+Shift language switching is detected as a chord
    // before this generic key-capture path.
    if (vk == VK_LWIN || vk == VK_RWIN) return true;
    if (vk == VK_MENU || vk == VK_LMENU) return true; // lets Alt+Tab / Alt+F4 work
    if (vk == VK_RMENU && !IsAltGrDown()) return true; // but keep Right-Alt available for AltGr text input
    if (IsShiftModifier(vk) && IsAltDown() && !IsAltGrDown()) return true; // Windows Alt+Shift language switch
    if (vk == VK_SPACE && (gKeysDown[VK_LWIN].load() || gKeysDown[VK_RWIN].load())) return true; // Win+Space
    if (vk == VK_TAB && IsAltDown()) return true;       // Alt+Tab
    if (vk == VK_F4 && IsAltDown()) return true;        // Alt+F4
    return false;
}

// Language-switch chords are deliberately forwarded without relying on optional registry
// values. Windows 10/11 can use per-user hotkey settings that are absent or represented
// differently across builds; a failed registry probe must never swallow the user's chord.

DWORD HeldCtrlVirtualKey() {
    if (gKeysDown[VK_LCONTROL].load()) return VK_LCONTROL;
    if (gKeysDown[VK_RCONTROL].load()) return VK_RCONTROL;
    if (gKeysDown[VK_CONTROL].load()) return VK_CONTROL;
    return 0;
}

DWORD HeldShiftVirtualKey() {
    if (gKeysDown[VK_LSHIFT].load()) return VK_LSHIFT;
    if (gKeysDown[VK_RSHIFT].load()) return VK_RSHIFT;
    if (gKeysDown[VK_SHIFT].load()) return VK_SHIFT;
    return 0;
}

bool BeginCtrlShiftLanguageSwitch(DWORD currentVk) {
    if (!gServerMode.load() || gUserPaused.load() || gCtrlShiftLayoutSwitchInProgress.load() ||
        !IsCtrlDown() || !IsShiftDown()) return false;

    const DWORD counterpart = IsCtrlModifier(currentVk) ? HeldShiftVirtualKey() : HeldCtrlVirtualKey();
    if (counterpart == 0) return false;

    // The first modifier was captured before the hook could know this was the Windows
    // language-switch chord. Re-inject only that missing key-down so Windows receives
    // Ctrl+Shift; subsequent physical key-up events pass through.
    INPUT injected{};
    injected.type = INPUT_KEYBOARD;
    injected.ki.wVk = static_cast<WORD>(counterpart);
    injected.ki.dwExtraInfo = kLayoutSwitchInjectedTag;
    if (SendInput(1, &injected, sizeof(injected)) != 1) {
        Log("WARNING: SendInput could not forward the Ctrl+Shift language-switch chord.");
        return false;
    }
    gCtrlShiftLayoutSwitchInProgress.store(true);
    Log("Forwarding Ctrl+Shift Windows input-language shortcut.");
    return true;
}

bool BeginAltShiftLanguageSwitch(DWORD currentVk) {
    if (!gServerMode.load() || gUserPaused.load() || gAltShiftLayoutSwitchInProgress.load() ||
        !IsAltModifier(currentVk) || !IsShiftDown() || IsAltGrDown()) return false;

    const DWORD shiftVk = HeldShiftVirtualKey();
    if (shiftVk == 0) return false;

    // Shift was pressed first and its down event was already routed to Minecraft.
    // Re-inject that missing down for Windows, then balance Minecraft's key state when
    // the physical Shift is released so neither side can retain a stuck modifier.
    INPUT injected{};
    injected.type = INPUT_KEYBOARD;
    injected.ki.wVk = static_cast<WORD>(shiftVk);
    injected.ki.dwExtraInfo = kLayoutSwitchInjectedTag;
    if (SendInput(1, &injected, sizeof(injected)) != 1) {
        Log("WARNING: SendInput could not forward the Alt+Shift language-switch chord.");
        return false;
    }
    gAltShiftLayoutSwitchInProgress.store(true);
    gAltShiftShiftWasForwardedToMinecraft.store(true);
    Log("Forwarding Alt+Shift Windows input-language shortcut (Shift was pressed first).");
    return true;
}

HKL GetForegroundKeyboardLayout() {
    HWND foreground = GetForegroundWindow();
    DWORD foregroundProcessId = 0;
    DWORD foregroundThreadId = foreground
        ? GetWindowThreadProcessId(foreground, &foregroundProcessId) : 0;

    // A game's top-level HWND is not guaranteed to be the HWND that owns keyboard focus
    // (overlays, child windows and embedded UI can use a different GUI thread). Query the
    // focused HWND first, then ask Windows for that thread's live input locale on every key.
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    HWND focusedWindow = nullptr;
    if (foregroundThreadId && GetGUIThreadInfo(foregroundThreadId, &gui)) {
        focusedWindow = gui.hwndFocus ? gui.hwndFocus : gui.hwndActive;
    }

    DWORD focusedProcessId = 0;
    DWORD focusedThreadId = focusedWindow
        ? GetWindowThreadProcessId(focusedWindow, &focusedProcessId) : 0;
    if (focusedThreadId == 0) focusedThreadId = foregroundThreadId;

    HKL layout = focusedThreadId ? GetKeyboardLayout(focusedThreadId) : nullptr;
    if (!layout && foregroundThreadId && foregroundThreadId != focusedThreadId)
        layout = GetKeyboardLayout(foregroundThreadId);
    // The collector thread's HKL is only a fallback. It is never preferred over the
    // thread that currently owns the foreground keyboard focus.
    if (!layout) {
        const DWORD collectorThreadId = gWindowThreadId.load();
        layout = collectorThreadId ? GetKeyboardLayout(collectorThreadId) : nullptr;
    }
    if (!layout) layout = GetKeyboardLayout(0);

    const ULONG_PTR value = reinterpret_cast<ULONG_PTR>(layout);
    const ULONG_PTR previous = gLastForegroundKeyboardLayout.exchange(value);
    if (value != 0 && value != previous) {
        std::ostringstream message;
        message << "Active input layout refreshed: hkl=0x" << std::hex << value
                << " foregroundHwnd=0x" << reinterpret_cast<ULONG_PTR>(foreground)
                << " focusHwnd=0x" << reinterpret_cast<ULONG_PTR>(focusedWindow)
                << std::dec << " foregroundPid=" << foregroundProcessId
                << " focusPid=" << focusedProcessId
                << " foregroundTid=" << foregroundThreadId
                << " focusTid=" << focusedThreadId;
        Log(message.str());
    }
    return layout;
}

bool IsMouseButtonEdge(const std::string& eventLine) {
    return eventLine.rfind("MBUTTON ", 0) == 0;
}

bool IsLowPriorityInputEvent(const std::string& eventLine) {
    return eventLine.rfind("CHAR ", 0) == 0 || eventLine.rfind("WHEEL ", 0) == 0 ||
           eventLine.rfind("HWHEEL ", 0) == 0;
}

void QueueInputEvent(const std::string& eventLine) {
    std::lock_guard<std::mutex> lock(gInputEventsMutex);
    constexpr std::size_t kMaxQueuedInputEvents = 1024;
    if (gInputEvents.size() >= kMaxQueuedInputEvents) {
        // LMB/RMB edges are state transitions, not replaceable snapshots. Never evict them
        // to make room for text auto-repeat, wheel notches, or ordinary keyboard records.
        // Prefer dropping text/wheel; if the queue is still full, evict a non-mouse record.
        auto discard = std::find_if(gInputEvents.begin(), gInputEvents.end(), IsLowPriorityInputEvent);
        if (discard == gInputEvents.end()) {
            discard = std::find_if(gInputEvents.begin(), gInputEvents.end(),
                [](const std::string& queued) { return !IsMouseButtonEdge(queued); });
        }
        if (discard != gInputEvents.end()) {
            gInputEvents.erase(discard);
        } else if (!IsMouseButtonEdge(eventLine)) {
            // The backlog is entirely mouse edges; preserve their down/up order over a
            // lower-priority event. This rare path can temporarily exceed the soft cap.
            return;
        }
    }
    gInputEvents.push_back(eventLine);
}

std::string DrainInputEvents() {
    std::lock_guard<std::mutex> lock(gInputEventsMutex);
    std::string batch;
    while (!gInputEvents.empty()) {
        batch += gInputEvents.front();
        gInputEvents.pop_front();
    }
    return batch;
}

void ClearInputEvents() {
    std::lock_guard<std::mutex> lock(gInputEventsMutex);
    gInputEvents.clear();
}

int CurrentGlfwModifiers() {
    int mods = 0;
    if (IsShiftDown()) mods |= 1; // GLFW_MOD_SHIFT
    if (IsCtrlDown()) mods |= 2;  // GLFW_MOD_CONTROL
    if (IsAltDown()) mods |= 4;   // GLFW_MOD_ALT
    if (gKeysDown[VK_LWIN].load() || gKeysDown[VK_RWIN].load()) mods |= 8; // GLFW_MOD_SUPER
    return mods;
}

void QueueTextForKey(DWORD vk, DWORD scanCode) {
    const bool altGr = IsAltGrDown();
    // Don't gate characters on GUI state: T opens chat in Minecraft, but the GUI-state
    // roundtrip takes a tick. Send ordered text events and let Minecraft's current Screen
    // decide whether to consume them. The vanilla chat-opening key's own character is filtered there.
    if ((IsCtrlDown() && !altGr) || (IsAltDown() && !altGr) || IsWindowsKey(vk)) return;
    BYTE keyboardState[256]{};
    for (size_t i = 0; i < gKeysDown.size(); ++i)
        if (gKeysDown[i].load()) keyboardState[i] = 0x80;
    keyboardState[VK_SHIFT] = IsShiftDown() ? 0x80 : 0;
    keyboardState[VK_CONTROL] = IsCtrlDown() ? 0x80 : 0;
    keyboardState[VK_MENU] = IsAltDown() ? 0x80 : 0;
    keyboardState[VK_CAPITAL] = (GetKeyState(VK_CAPITAL) & 1) ? 1 : 0;

    WCHAR chars[8]{};
    const HKL activeLayout = GetForegroundKeyboardLayout();
    const int count = ToUnicodeEx(vk, scanCode & 0xFF, keyboardState, chars, 8, 0, activeLayout);
    if (count <= 0) return; // negative means a dead key; ToUnicodeEx keeps its compose state
    const int mods = CurrentGlfwModifiers();
    for (int i = 0; i < count; ++i) {
        unsigned int cp = static_cast<unsigned int>(chars[i]);
        // ToUnicodeEx returns UTF-16. Combine surrogate pairs so Minecraft receives one real
        // Unicode code point instead of an invalid half-surrogate event.
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i + 1 >= count) continue;
            const unsigned int low = static_cast<unsigned int>(chars[i + 1]);
            if (low < 0xDC00 || low > 0xDFFF) continue;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            ++i;
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            continue;
        }
        if (cp >= 0x20 && cp != 0x7F)
            QueueInputEvent("CHAR " + std::to_string(cp) + " " + std::to_string(mods) + " " +
                std::to_string(vk) + " " + std::to_string(scanCode) + "\n");
    }
}

bool IsInputForwarding() {
    return gServerMode.load() && !gUserPaused.load();
}

void ReleaseCapturedInputState() {
    for (auto& state : gKeysDown) state.store(0);
    gCtrlShiftLayoutSwitchInProgress.store(false);
    gAltShiftLayoutSwitchInProgress.store(false);
    gAltShiftShiftWasForwardedToMinecraft.store(false);
    gWinSpaceLayoutSwitchInProgress.store(false);
    // Keep the live physical mouse mask: LowLevelMouseProc continues tracking edges while paused.
    // The network sampler emits a zero mask during pause, and ROUTER_RESET clears Minecraft state.
    gMouseDx.store(0);
    gMouseDy.store(0);
    ClearInputEvents();
}

void SetPaused(bool paused, const char* source) {
    const bool previous = gUserPaused.exchange(paused);
    if (previous == paused) return;
    if (paused) {
        ReleaseCapturedInputState();
    } else {
        // Preserve the live mouse-button mask on resume; only clear accumulated camera motion.
        gResumeModifierRelease.store(IsCtrlDown() || IsShiftDown() || IsAltDown());
        gMouseDx.store(0);
        gMouseDy.store(0);
        // Do not carry any prior layout snapshot across a pause. Read the currently focused
        // window's input locale again before the next CHAR event is generated.
        gLastForegroundKeyboardLayout.store(0);
        GetForegroundKeyboardLayout();
    }
    gPauseToggleCount.fetch_add(1);
    Log(std::string("Input forwarding ") + (paused ? "PAUSED" : "RESUMED") + " source=" + source + ".");
}

bool PauseHotkeyMatches(DWORD vk) {
    if (vk != gPauseHotkeyVk.load()) return false;
    int modifiers = 0;
    if (IsCtrlDown()) modifiers |= 1;
    if (IsShiftDown()) modifiers |= 2;
    if (IsAltDown()) modifiers |= 4;
    return modifiers == gPauseHotkeyModifiers.load();
}

void SetMouseButton(int bit, bool down) {
    int current = gMouseButtons.load();
    int next;
    do {
        next = down ? (current | bit) : (current & ~bit);
    } while (!gMouseButtons.compare_exchange_weak(current, next));
}

LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode < 0) return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);

    const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
    if (!key) return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);
    // Let the single corrective key we inject for the Ctrl+Shift chord continue to Windows.
    if ((key->flags & LLKHF_INJECTED) != 0 && key->dwExtraInfo == kLayoutSwitchInjectedTag)
        return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);

    if (key->vkCode < gKeysDown.size()) {
        const bool down = wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN;
        const bool up = wParam == WM_KEYUP || wParam == WM_SYSKEYUP;
        if (down || up) {
            const bool wasDown = gKeysDown[key->vkCode].load();
            gKeysDown[key->vkCode].store(down ? 1 : 0);
            const int scan = static_cast<int>(key->scanCode) |
                ((key->flags & LLKHF_EXTENDED) ? 0x100 : 0);

            // Win+Space belongs to Windows. Remember the chord through Space key-up even
            // when Win is released first, so a release is never swallowed by the game hook.
            if (down && key->vkCode == VK_SPACE &&
                (gKeysDown[VK_LWIN].load() || gKeysDown[VK_RWIN].load())) {
                gWinSpaceLayoutSwitchInProgress.store(true);
            }
            if (gWinSpaceLayoutSwitchInProgress.load() && key->vkCode == VK_SPACE) {
                if (up) gWinSpaceLayoutSwitchInProgress.store(false);
                return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);
            }

            // Alt+Shift can be pressed in either order. If Alt is first, let the chord pass;
            // if Shift is first, restore its OS key-down and later balance Minecraft's key-up.
            if (down && IsShiftModifier(key->vkCode) && IsAltDown() && !IsAltGrDown()) {
                gAltShiftLayoutSwitchInProgress.store(true);
                gAltShiftShiftWasForwardedToMinecraft.store(false);
            }
            if (down && IsAltModifier(key->vkCode) && IsShiftDown() && !IsAltGrDown())
                BeginAltShiftLanguageSwitch(key->vkCode);
            if (gAltShiftLayoutSwitchInProgress.load() &&
                (IsAltModifier(key->vkCode) || IsShiftModifier(key->vkCode))) {
                if (up && IsShiftModifier(key->vkCode) &&
                    gAltShiftShiftWasForwardedToMinecraft.exchange(false) && IsInputForwarding()) {
                    QueueInputEvent("KEY " + std::to_string(key->vkCode) + " " +
                        std::to_string(scan) + " U " + std::to_string(CurrentGlfwModifiers()) + "\n");
                }
                if (!IsAltDown() && !IsShiftDown())
                    gAltShiftLayoutSwitchInProgress.store(false);
                return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);
            }

            // Continue a Ctrl+Shift language-switch chord after its missing first key-down
            // has been re-injected. This keeps normal standalone Ctrl/Shift actions captured.
            if (gCtrlShiftLayoutSwitchInProgress.load() &&
                (IsCtrlModifier(key->vkCode) || IsShiftModifier(key->vkCode))) {
                if (IsInputForwarding()) {
                    const char* action = !down ? "U" : (wasDown ? "R" : "D");
                    QueueInputEvent("KEY " + std::to_string(key->vkCode) + " " +
                        std::to_string(scan) + " " + action + " " +
                        std::to_string(CurrentGlfwModifiers()) + "\n");
                }
                const bool allLanguageModifiersUp = !IsCtrlDown() && !IsShiftDown();
                if (allLanguageModifiersUp) gCtrlShiftLayoutSwitchInProgress.store(false);
                return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);
            }

            // On whichever of Ctrl/Shift is pressed second, pass the full
            // language-switch chord to Windows while still forwarding the physical event
            // to Minecraft through the normal input queue.
            if (down && (IsCtrlModifier(key->vkCode) || IsShiftModifier(key->vkCode)) &&
                BeginCtrlShiftLanguageSwitch(key->vkCode)) {
                if (IsInputForwarding()) {
                    const char* action = wasDown ? "R" : "D";
                    QueueInputEvent("KEY " + std::to_string(key->vkCode) + " " +
                        std::to_string(scan) + " " + action + " " +
                        std::to_string(CurrentGlfwModifiers()) + "\n");
                }
                return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);
            }

            // One user-configurable chord toggles pause/resume. Stopping the helper is
            // deliberately owned by the launcher process lifetime, never by a global hotkey.
            if (key->vkCode == gPauseHotkeyVk.load()) {
                if (down && gServerMode.load() && PauseHotkeyMatches(key->vkCode)) {
                    if (!gPauseHotkeyLatched.exchange(true))
                        SetPaused(!gUserPaused.load(), "configured-hotkey");
                    gPauseHotkeyKeyConsumed.store(true);
                    return 1; // Also swallow OS key-repeat for the configured hotkey.
                }
                if (up) {
                    gPauseHotkeyLatched.store(false);
                    if (gPauseHotkeyKeyConsumed.exchange(false)) return 1;
                }
            }

            if (gResumeModifierRelease.load() && IsModifierKey(key->vkCode) && up) {
                if (!IsCtrlDown() && !IsShiftDown() && !IsAltDown()) gResumeModifierRelease.store(false);
                return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);
            }

            if (IsInputForwarding() && !IsSystemShortcutKey(key->vkCode)) {
                const char* action = !down ? "U" : (wasDown ? "R" : "D");
                QueueInputEvent("KEY " + std::to_string(key->vkCode) + " " +
                    std::to_string(scan) + " " + action + " " +
                    std::to_string(CurrentGlfwModifiers()) + "\n");
                // Keep held letters/backspace behaving like native typing, including repeat.
                if (down) QueueTextForKey(key->vkCode, scan);
                return 1;
            }
        }
    }
    return CallNextHookEx(gKeyboardHook, nCode, wParam, lParam);
}

LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode < 0) return CallNextHookEx(gMouseHook, nCode, wParam, lParam);

    const auto* mouse = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
    if (mouse) {
        auto buttonEvent = [&](int button, bool down) {
            SetMouseButton(1 << button, down);
            if (IsInputForwarding())
                QueueInputEvent("MBUTTON " + std::to_string(button) + " " + (down ? "D\n" : "U\n"));
        };
        switch (wParam) {
        case WM_LBUTTONDOWN: buttonEvent(0, true); break;
        case WM_LBUTTONUP:   buttonEvent(0, false); break;
        case WM_RBUTTONDOWN: buttonEvent(1, true); break;
        case WM_RBUTTONUP:   buttonEvent(1, false); break;
        case WM_MBUTTONDOWN: buttonEvent(2, true); break;
        case WM_MBUTTONUP:   buttonEvent(2, false); break;
        case WM_XBUTTONDOWN: buttonEvent((HIWORD(mouse->mouseData) == XBUTTON1) ? 3 : 4, true); break;
        case WM_XBUTTONUP:   buttonEvent((HIWORD(mouse->mouseData) == XBUTTON1) ? 3 : 4, false); break;
        case WM_MOUSEWHEEL: {
            const int delta = static_cast<short>(HIWORD(mouse->mouseData));
            if (IsInputForwarding() && delta != 0) QueueInputEvent("WHEEL " + std::to_string(delta) + "\n");
            break;
        }
        case WM_MOUSEHWHEEL: {
            const int delta = static_cast<short>(HIWORD(mouse->mouseData));
            if (IsInputForwarding() && delta != 0) QueueInputEvent("HWHEEL " + std::to_string(delta) + "\n");
            break;
        }
        default: break;
        }

        // All pointer actions are diverted while Steve input is active. Relative movement itself
        // arrives through WM_INPUT and is interpreted as camera look or a virtual GUI cursor.
        if (IsInputForwarding()) {
            switch (wParam) {
            case WM_MOUSEMOVE:
            case WM_LBUTTONDOWN: case WM_LBUTTONUP:
            case WM_RBUTTONDOWN: case WM_RBUTTONUP:
            case WM_MBUTTONDOWN: case WM_MBUTTONUP:
            case WM_XBUTTONDOWN: case WM_XBUTTONUP:
            case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
                return 1;
            default: break;
            }
        }
    }
    return CallNextHookEx(gMouseHook, nCode, wParam, lParam);
}

LRESULT CALLBACK RawInputWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (message == WM_INPUT) {
        // Raw input can arrive at 1000-8000 Hz. Ignore it entirely while inactive, and keep the
        // active path stack-only: the previous size-query + vector allocation ran once per packet
        // and could starve the low-level hook/message pump on high-polling-rate mice.
        if (!IsInputForwarding()) return DefWindowProcW(hwnd, message, wParam, lParam);
        alignas(RAWINPUT) std::array<BYTE, sizeof(RAWINPUT)> storage{};
        UINT size = static_cast<UINT>(storage.size());
        const UINT read = GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT,
                                           storage.data(), &size, sizeof(RAWINPUTHEADER));
        if (read != static_cast<UINT>(-1) && read >= sizeof(RAWINPUTHEADER) && read <= storage.size()) {
            const auto* raw = reinterpret_cast<const RAWINPUT*>(storage.data());
            if (raw->header.dwType == RIM_TYPEMOUSE &&
                (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                const int dx = raw->data.mouse.lLastX;
                const int dy = raw->data.mouse.lLastY;
                gMouseDx.fetch_add(dx);
                gMouseDy.fetch_add(dy);
            }
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

std::string BuildPressedKeys() {
    if (!IsInputForwarding()) return "-";

    const bool suppressPauseChord = gPauseHotkeyLatched.load() && gPauseHotkeyKeyConsumed.load();
    const DWORD pauseKey = gPauseHotkeyVk.load();
    std::ostringstream output;
    bool first = true;
    int emitted = 0;
    for (int vk = 1; vk < static_cast<int>(gKeysDown.size()) && emitted < 40; ++vk) {
        if (!gKeysDown[vk].load()) continue;
        if (IsWindowsKey(static_cast<DWORD>(vk))) continue;
        if (gWinSpaceLayoutSwitchInProgress.load() && static_cast<DWORD>(vk) == VK_SPACE) continue;
        if (gAltShiftLayoutSwitchInProgress.load() && IsModifierKey(static_cast<DWORD>(vk))) continue;
        if (gCtrlShiftLayoutSwitchInProgress.load() &&
            (IsCtrlModifier(static_cast<DWORD>(vk)) || IsShiftModifier(static_cast<DWORD>(vk)))) continue;
        if (suppressPauseChord && (static_cast<DWORD>(vk) == pauseKey || IsModifierKey(static_cast<DWORD>(vk)))) continue;
        if (gResumeModifierRelease.load() && IsModifierKey(static_cast<DWORD>(vk))) continue;

        if (!first) output << ',';
        first = false;
        output << vk << ':' << gScanCodes[vk].load();
        ++emitted;
    }
    return first ? "-" : output.str();
}

void ProcessModeCommands(SOCKET sock, std::string& incoming) {
    fd_set readSet;
    FD_ZERO(&readSet);
    FD_SET(sock, &readSet);
    timeval timeout{};
    timeout.tv_sec = 0;
    timeout.tv_usec = 0;
    if (select(0, &readSet, nullptr, nullptr, &timeout) <= 0) return;

    char buffer[256];
    const int received = recv(sock, buffer, sizeof(buffer), 0);
    if (received <= 0) return;
    incoming.append(buffer, buffer + received);
    std::size_t newline = std::string::npos;
    while ((newline = incoming.find('\n')) != std::string::npos) {
        std::string command = incoming.substr(0, newline);
        incoming.erase(0, newline + 1);
        for (char& ch : command) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (command == "MODE ON") {
            gServerMode.store(true);
            gGuiOpen.store(false);
            gLastForegroundKeyboardLayout.store(0);
            GetForegroundKeyboardLayout();
            ClearInputEvents();
            Log(std::string("Minecraft enabled Steve-input mode. Configured pause hotkey VK=") +
                std::to_string(gPauseHotkeyVk.load()) + " modifiers=" +
                std::to_string(gPauseHotkeyModifiers.load()) + "; launcher owns process lifetime.");
        } else if (command == "MODE OFF") {
            gServerMode.store(false);
            gUserPaused.store(false);
            gGuiOpen.store(false);
            gLastForegroundKeyboardLayout.store(0);
            gCtrlShiftLayoutSwitchInProgress.store(false);
            gAltShiftLayoutSwitchInProgress.store(false);
            gAltShiftShiftWasForwardedToMinecraft.store(false);
            gWinSpaceLayoutSwitchInProgress.store(false);
            gMouseButtons.store(0);
            gMouseDx.store(0);
            gMouseDy.store(0);
            ClearInputEvents();
            Log("Minecraft disabled Steve-input mode. Normal Rocket League keyboard/mouse input restored.");
        } else if (command == "GUI ON") {
            gGuiOpen.store(true);
        } else if (command == "GUI OFF") {
            gGuiOpen.store(false);
        }
    }
}

std::string HandleLauncherCommand(const std::string& command) {
    std::istringstream input(command);
    std::string verb;
    input >> verb;
    for (char& ch : verb) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));

    if (verb == "PING") {
        return std::string("OK RUNNING mode=") + (gServerMode.load() ? "1" : "0") +
            " paused=" + (gUserPaused.load() ? "1" : "0");
    }
    if (verb == "PAUSE") {
        SetPaused(true, "launcher");
        return "OK PAUSED";
    }
    if (verb == "RESUME") {
        SetPaused(false, "launcher");
        return "OK RESUMED";
    }
    if (verb == "TOGGLE") {
        SetPaused(!gUserPaused.load(), "launcher");
        return gUserPaused.load() ? "OK PAUSED" : "OK RESUMED";
    }
    if (verb == "HOTKEY") {
        unsigned long vk = 0;
        int modifiers = -1;
        if (!(input >> vk >> modifiers) || vk == 0 || vk > 255 || modifiers < 0 || modifiers > 7)
            return "ERROR HOTKEY expects: HOTKEY <virtual-key 1..255> <modifier-mask 0..7>";
        gPauseHotkeyVk.store(static_cast<DWORD>(vk));
        gPauseHotkeyModifiers.store(modifiers);
        gPauseHotkeyLatched.store(false);
        gPauseHotkeyKeyConsumed.store(false);
        Log("Launcher updated pause hotkey: VK=" + std::to_string(vk) +
            " modifiers=" + std::to_string(modifiers) + ".");
        return "OK HOTKEY";
    }
    if (verb == "STOP") {
        Log("Launcher requested Input Router shutdown.");
        gStop.store(true);
        const DWORD tid = gWindowThreadId.load();
        if (tid) PostThreadMessageW(tid, WM_QUIT, 0, 0);
        return "OK STOPPING";
    }
    return "ERROR UNKNOWN COMMAND";
}

void LauncherControlPipeLoop() {
    Log("Launcher control pipe v2 ready: \\\\.\\pipe\\RLMCInputRouterControl_v2.");
    while (!gStop.load()) {
        HANDLE pipe = CreateNamedPipeW(
            kControlPipeName,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES, 512, 512, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            Log("ERROR: CreateNamedPipeW failed for launcher control pipe, Win32=" + std::to_string(error) + ".");
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }

        BOOL connected = ConnectNamedPipe(pipe, nullptr);
        if (!connected) {
            const DWORD error = GetLastError();
            connected = (error == ERROR_PIPE_CONNECTED) ? TRUE : FALSE;
            if (!connected) {
                if (!gStop.load())
                    Log("ERROR: ConnectNamedPipe failed, Win32=" + std::to_string(error) + ".");
                CloseHandle(pipe);
                continue;
            }
        }

        Log("Launcher control pipe v2 client connected.");
        std::string command;
        char ch = 0;
        bool readFailed = false;
        while (!gStop.load() && command.size() < 256) {
            DWORD read = 0;
            if (!ReadFile(pipe, &ch, 1, &read, nullptr) || read == 0) {
                const DWORD error = GetLastError();
                Log("ERROR: launcher control pipe ReadFile failed, Win32=" + std::to_string(error) + ".");
                readFailed = true;
                break;
            }
            if (ch == '\n') break;
            if (ch != '\r') command.push_back(ch);
        }
        if (!readFailed && !command.empty()) {
            Log("Launcher control command received: " + command + ".");
            const std::string response = HandleLauncherCommand(command) + "\n";
            DWORD written = 0;
            if (!WriteFile(pipe, response.data(), static_cast<DWORD>(response.size()), &written, nullptr)) {
                const DWORD error = GetLastError();
                Log("ERROR: launcher control pipe WriteFile failed, Win32=" + std::to_string(error) + ".");
            } else {
                Log("Launcher control response sent: " + response.substr(0, response.size() - 1) + ".");
                // Ensure the client has consumed the short response before disconnecting.
                FlushFileBuffers(pipe);
            }
        } else if (!readFailed) {
            Log("WARNING: launcher control pipe connected but received an empty command.");
        }

        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
    Log("Launcher control pipe v2 stopped.");
}

void NetworkLoop() {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        Log("ERROR: WSAStartup failed.");
        return;
    }

    auto nextSample = std::chrono::steady_clock::now();
    int lastPauseToggleCount = 0;
    while (!gStop.load()) {
        SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(kPort);
        inet_pton(AF_INET, kHost, &address.sin_addr);
        if (connect(sock, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) {
            closesocket(sock);
            const auto now = std::chrono::steady_clock::now();
            if (now - nextSample > std::chrono::seconds(4)) {
                Log("Waiting for Minecraft listener on 127.0.0.1:31417.");
                nextSample = now;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        BOOL noDelay = TRUE;
        setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
        Log("Connected to Minecraft input listener at 127.0.0.1:31417. Waiting for MODE ON.");
        std::string incoming;
        auto nextSendAt = std::chrono::steady_clock::now();

        while (!gStop.load()) {
            ProcessModeCommands(sock, incoming);
            const int toggleCount = gPauseToggleCount.load();
            if (toggleCount != lastPauseToggleCount) {
                lastPauseToggleCount = toggleCount;
                const bool nowPaused = gUserPaused.load();
                Log(nowPaused ? "Input forwarding paused; normal Rocket League input restored." :
                                "Input forwarding resumed; Minecraft bindings active.");
                // The Java bridge mirrors held mouse state into both KeyMapping and MouseHandler.
                // A pause can occur between a mouse DOWN and UP; explicitly re-arm that state on
                // both edges of the toggle, ordered before this loop's next INPUT sample.
                if (!SendControlLine(sock, "ROUTER_RESET\n")) {
                    Log("Could not send router state reset to Minecraft; reconnecting input channel.");
                    break;
                }
                Log("Sent ROUTER_RESET to Minecraft so held keys/buttons are released and re-armed.");
            }

            const bool active = IsInputForwarding();
            if (active) {
                const std::string events = DrainInputEvents();
                std::size_t eventSent = 0;
                while (eventSent < events.size() && !gStop.load()) {
                    const int sent = send(sock, events.data() + eventSent,
                                          static_cast<int>(events.size() - eventSent), 0);
                    if (sent <= 0) break;
                    eventSent += static_cast<std::size_t>(sent);
                }
                if (eventSent != events.size()) break;
            } else {
                ClearInputEvents();
            }
            std::string keys = active ? BuildPressedKeys() : "-";
            const int mouseMask = active ? gMouseButtons.load() : 0;
            int dx = gMouseDx.exchange(0);
            int dy = gMouseDy.exchange(0);
            if (!active) {
                dx = 0;
                dy = 0;
            }

            const std::string line = "INPUT " + keys + " " + std::to_string(mouseMask) + " " +
                                     std::to_string(dx) + " " + std::to_string(dy) + "\n";
            std::size_t sentTotal = 0;
            while (sentTotal < line.size() && !gStop.load()) {
                const int sent = send(sock, line.data() + sentTotal,
                                      static_cast<int>(line.size() - sentTotal), 0);
                if (sent <= 0) break;
                sentTotal += static_cast<std::size_t>(sent);
            }
            if (sentTotal != line.size()) break;

            nextSendAt += kSampleInterval;
            const auto afterSend = std::chrono::steady_clock::now();
            if (nextSendAt < afterSend - kSampleInterval) {
                nextSendAt = afterSend + kSampleInterval;
            }
            std::this_thread::sleep_until(nextSendAt);
        }

        shutdown(sock, SD_BOTH);
        closesocket(sock);
        gServerMode.store(false);
        gUserPaused.store(false);
        gGuiOpen.store(false);
        gCtrlShiftLayoutSwitchInProgress.store(false);
        gAltShiftLayoutSwitchInProgress.store(false);
        gAltShiftShiftWasForwardedToMinecraft.store(false);
        gWinSpaceLayoutSwitchInProgress.store(false);
        ClearInputEvents();
        gMouseButtons.store(0);
        gMouseDx.store(0);
        gMouseDy.store(0);
        if (!gStop.load()) {
            Log("Minecraft input listener disconnected; normal Rocket League input restored; reconnecting.");
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
    WSACleanup();
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    wchar_t logPath[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, logPath);
    if (n > 0 && n < MAX_PATH) {
        std::wstring path(logPath);
        path += L"rlmc-input-router.log";
        gLog.open(path, std::ios::out | std::ios::app);
    }
    Log("RLMCInputRouter starting in safe/inactive mode. It will only suppress input after Minecraft sends MODE ON.");
    Log("Windows input-language shortcuts are forwarded: Win+Space, Alt+Shift and Ctrl+Shift. "
        "Foreground layout is queried from the focused window thread for every character.");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = RawInputWndProc;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        Log("ERROR: Could not register raw input window class.");
        return 1;
    }

    gWindow = CreateWindowExW(0, kWindowClass, L"RLMC Input Collector", WS_OVERLAPPED,
                              0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (!gWindow) {
        Log("ERROR: Could not create hidden raw input window.");
        return 2;
    }

    RAWINPUTDEVICE device{};
    device.usUsagePage = 0x01; // Generic Desktop Controls
    device.usUsage = 0x02;     // Mouse
    device.dwFlags = RIDEV_INPUTSINK;
    device.hwndTarget = gWindow;
    if (!RegisterRawInputDevices(&device, 1, sizeof(device))) {
        Log("ERROR: RegisterRawInputDevices failed.");
        DestroyWindow(gWindow);
        return 3;
    }

    gWindowThreadId.store(GetCurrentThreadId());
    gKeyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, instance, 0);
    gMouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouseProc, instance, 0);
    if (!gKeyboardHook || !gMouseHook) {
        Log("ERROR: Could not install low-level keyboard/mouse hook. Native background input may be incomplete.");
        if (gKeyboardHook) UnhookWindowsHookEx(gKeyboardHook);
        if (gMouseHook) UnhookWindowsHookEx(gMouseHook);
        DestroyWindow(gWindow);
        return 4;
    }

    // The default Windows timer quantum can stretch an 8.33 ms sleep into a much longer
    // interval on some systems. Request 1 ms resolution for the lifetime of the input sampler.
    const MMRESULT timerResolution = timeBeginPeriod(1);
    if (timerResolution != TIMERR_NOERROR) {
        Log("WARNING: timeBeginPeriod(1) failed; 120 Hz sampling may be quantized by Windows timer resolution.");
    }

    MSG queueInit{};
    PeekMessageW(&queueInit, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    std::thread network(NetworkLoop);
    std::thread controlPipe(LauncherControlPipeLoop);

    MSG msg{};
    while (!gStop.load()) {
        const BOOL result = GetMessageW(&msg, nullptr, 0, 0);
        if (result <= 0) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    gStop.store(true);
    if (network.joinable()) network.join();
    // The launcher sends STOP before exiting; when the pipe was never connected the
    // process-level job object still provides a hard lifetime guarantee.
    if (controlPipe.joinable()) controlPipe.join();
    if (gKeyboardHook) UnhookWindowsHookEx(gKeyboardHook);
    if (gMouseHook) UnhookWindowsHookEx(gMouseHook);
    if (gWindow) DestroyWindow(gWindow);
    if (timerResolution == TIMERR_NOERROR) timeEndPeriod(1);
    Log("RLMCInputRouter stopped; global hooks removed.");
    return 0;
}
