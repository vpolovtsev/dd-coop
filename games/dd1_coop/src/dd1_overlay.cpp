#include "dd1_overlay.hpp"

#ifndef DD1_SIG_TEST
#include "dd1_runtime.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <tuple>
#include <windowsx.h>

namespace dd1 {
namespace {
constexpr wchar_t className[] = L"DD1CoopLobbyWindow";
constexpr int width = 512, height = 512, lineHeight = 30;
constexpr COLORREF ink = RGB(19, 24, 30), card = RGB(38, 47, 56), gold = RGB(237, 199, 128),
                   ivory = RGB(246, 241, 230), muted = RGB(172, 186, 194),
                   mint = RGB(125, 221, 182), coral = RGB(255, 146, 125);

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring value(static_cast<size_t>(n), L' ');
    if (n) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), value.data(), n);
    return value;
}

std::wstring wide(const char* text) {
    return text ? wide(std::string_view(text)) : std::wstring{};
}

bool gameWindow(HWND window) {
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    return pid == GetCurrentProcessId() && IsWindowVisible(window) && !GetWindow(window, GW_OWNER) &&
           !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW);
}

BOOL CALLBACK findGame(HWND window, LPARAM result) {
    if (!gameWindow(window)) return TRUE;
    *reinterpret_cast<HWND*>(result) = window;
    return FALSE;
}

void copyId(HWND window, std::uint64_t id) {
    if (!id) return;
    const auto text = std::to_wstring(id);
    if (!OpenClipboard(window)) return;
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory) {
        if (auto* dest = GlobalLock(memory)) {
            std::memcpy(dest, text.c_str(), bytes);
            GlobalUnlock(memory);
            if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory)) memory = nullptr;
        }
        if (memory) GlobalFree(memory);
    }
    CloseClipboard();
}

std::string readClipboardLobbyId(HWND window) {
    if (!OpenClipboard(window)) return {};
    std::string out;
    if (HANDLE handle = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* raw = static_cast<const wchar_t*>(GlobalLock(handle))) {
            std::wstring_view text(raw);
            while (!text.empty() && (text.front() == L' ' || text.front() == L'\t' ||
                                     text.front() == L'\r' || text.front() == L'\n'))
                text.remove_prefix(1);
            while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' ||
                                     text.back() == L'\r' || text.back() == L'\n'))
                text.remove_suffix(1);
            if (!text.empty() && text.size() <= 20) {
                bool digits = true;
                for (const wchar_t c : text) {
                    if (c < L'0' || c > L'9') {
                        digits = false;
                        break;
                    }
                    out.push_back(static_cast<char>(c));
                }
                if (!digits) out.clear();
            }
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return out;
}

HFONT font(int size, int weight) {
    return CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

void fill(HDC dc, RECT area, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void label(HDC dc, RECT area, const std::wstring& text, COLORREF color = ivory, UINT align = DT_LEFT) {
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), -1, &area, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | align);
}

struct Button {
    RECT rect;
    const wchar_t* title;
    const char* command;
};

struct HudLine {
    std::wstring text;
    COLORREF color{};
    bool operator==(const HudLine&) const = default;
};

std::vector<HudLine> hudLines(const OverlaySnapshot& view) {
    std::vector<HudLine> lines;
    bool missing{};
    for (const auto& puppet : view.remotePuppets) {
        const auto name = puppet.displayName.empty() ? L"Player" : wide(puppet.displayName);
        switch (puppet.bindingState) {
        case BindingState::MissingSupportPawn:
            missing = true;
            break;
        case BindingState::DifferentArea:
            lines.push_back({std::format(L"{} is in another area (Stage {} vs {})",
                                         name, puppet.stageNo, view.localStageNo), gold});
            break;
        case BindingState::Bound:
            if (puppet.downed) {
                lines.push_back({std::format(L"{}  [DOWN]  \u2014  {:.1f} m", name, puppet.distanceMeters), coral});
            } else if (puppet.maxHp > 0.0f) {
                const bool low = puppet.hp < puppet.maxHp * 0.30f;
                lines.push_back({std::format(L"{}  HP {:.0f}/{:.0f}  \u2014  {:.1f} m",
                                             name, puppet.hp, puppet.maxHp, puppet.distanceMeters),
                                 low ? gold : mint});
            } else {
                lines.push_back({std::format(L"{}  \u2014  {:.1f} m", name, puppet.distanceMeters), mint});
            }
            break;
        case BindingState::WaitingForPose:
            if (puppet.downed) {
                lines.push_back({std::format(L"{}  [DOWN]", name), coral});
            }
            break;
        }
    }
    if (missing) lines.push_back({L"Hire support pawn(s) at a Riftstone so all co-op players appear!", coral});
    for (const auto& entry : view.subtitles)
        lines.push_back({wide(entry.speakerLabel + ": \"" + entry.lineText + "\" " + entry.directionCue), ivory});
    return lines;
}

auto panelFields(const OverlaySnapshot& v) {
    return std::tie(v.backupVerifiedReal, v.guardActive, v.faulted, v.hostSpeaksIn3P, v.audioVoiceEnabled,
                    v.extraPuppetActive, v.extraPuppetName, v.steamLobbyId, v.launchConnectLobbyId,
                    v.pendingInviteLobbyId, v.steamMembersCount, v.activeHumanCount, v.slotRoles,
                    v.state, v.transportMode, v.steamState, v.mainPawnMode);
}

struct Placement {
    RECT rect{};
    bool visible{};

    void update(HWND window, bool show, RECT target) {
        if (!show) {
            if (visible) ShowWindow(window, SW_HIDE);
            visible = false;
            return;
        }
        if (visible && EqualRect(&rect, &target)) return;
        if (SetWindowPos(window, HWND_TOPMOST, target.left, target.top, target.right - target.left,
                         target.bottom - target.top, SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
            rect = target;
            visible = true;
        }
    }
};
constexpr Button buttons[]{
    {{310, 58, 492, 92}, L"Backup & Verify   F5", "verify_backup_default"},
    {{20, 106, 250, 142}, L"Host Steam Co-op   F6", "host_steam"},
    {{262, 106, 492, 142}, L"Invite Friends   F7", "invite_steam"},
    {{398, 150, 492, 180}, L"Copy", "copy"},
    {{278, 190, 356, 223}, L"Join", "join"},
    {{364, 190, 492, 223}, L"Paste & Join", "paste_join"},
    {{20, 234, 492, 266}, L"Join Invited Lobby", "invited"},
    {{20, 360, 250, 394}, L"Host speaks in 3P", "hostVoice"},
    {{262, 360, 492, 394}, L"3D Audible Voice", "audio"},
    {{20, 406, 180, 442}, L"Quick Callout   F8", "voice_emote 6"},
    {{190, 406, 334, 442}, L"Stop Co-op", "stop_coop"},
    {{344, 406, 492, 442}, L"Recover Fault", "recover_fault"}
};

struct Windows {
    Dd1CoopRuntime& runtime;
    HINSTANCE module{};
    HWND game{}, panel{}, bar{}, edit{};
    HFONT body{font(16, FW_MEDIUM)}, heading{font(24, FW_SEMIBOLD)}, subtitle{font(19, FW_SEMIBOLD)};
    OverlaySnapshot view;
    bool open{}, previousOpen{};
    Placement panelPlacement, barPlacement;
    int hovered{-1};
    std::vector<HudLine> lines;
    std::wstring panelMessage;
    bool keys[6]{};
    std::wstring feedback;
    ULONGLONG feedbackUntil{};

    explicit Windows(Dd1CoopRuntime& source) : runtime(source), view(source.overlaySnapshot()) {}
    ~Windows() {
        if (panel) DestroyWindow(panel);
        if (bar) DestroyWindow(bar);
        if (module) UnregisterClassW(className, module);
        DeleteObject(body);
        DeleteObject(heading);
        DeleteObject(subtitle);
    }

    std::uint64_t invitation() const {
        return view.pendingInviteLobbyId ? view.pendingInviteLobbyId : view.launchConnectLobbyId;
    }

    void inform(std::wstring text) {
        feedback = std::move(text);
        feedbackUntil = GetTickCount64() + 2000;
    }

    void closePanel() {
        open = false;
        if (GetForegroundWindow() == panel && gameWindow(game)) SetForegroundWindow(game);
    }

    void act(std::string_view command) {
        if (command == "copy") {
            if (view.steamLobbyId) copyId(panel, view.steamLobbyId);
            return;
        }
        std::string line(command);
        if (command == "join") {
            wchar_t id[22]{};
            GetWindowTextW(edit, id, static_cast<int>(std::size(id)));
            line = "join_steam ";
            for (const wchar_t c : std::wstring_view(id)) {
                if (c < L'0' || c > L'9') return inform(L"Enter a numeric lobby ID");
                line += static_cast<char>(c);
            }
            if (!id[0]) return inform(L"Paste a Steam lobby ID first");
        } else if (command == "paste_join") {
            const auto pasted = readClipboardLobbyId(panel);
            if (pasted.empty()) return inform(L"Copy a numeric lobby ID first");
            line = "join_steam " + pasted;
        } else if (command == "join_quick") {
            if (invitation()) {
                line = "join_steam " + std::to_string(invitation());
            } else {
                const auto pasted = readClipboardLobbyId(panel);
                if (pasted.empty()) return inform(L"Copy a numeric lobby ID first");
                line = "join_steam " + pasted;
            }
        } else if (command == "invited") {
            if (!invitation()) return;
            line = "join_steam " + std::to_string(invitation());
        } else if (command == "hostVoice") {
            line = view.hostSpeaksIn3P ? "set_host_speaks_3p 0" : "set_host_speaks_3p 1";
        } else if (command == "audio") {
            line = view.audioVoiceEnabled ? "set_audio_voice 0" : "set_audio_voice 1";
        }
        if (!runtime.enqueueUserCommand(line)) inform(L"Command queue full");
    }

    void drawPanel(HDC dc) const {
        SelectObject(dc, heading);
        label(dc, {20, 6, 295, 49}, L"Co-op Lobby", gold);
        SelectObject(dc, body);
        label(dc, {210, 6, 492, 49}, wide(view.state + "  /  " + view.transportMode) + L"     F9  Close", muted, DT_RIGHT);
        fill(dc, {20, 48, 492, 49}, card);
        label(dc, {20, 58, 300, 92}, view.backupVerifiedReal ? L"BACKUP   Verified" : L"BACKUP   Auto on Host/Join",
              view.backupVerifiedReal ? mint : gold);
        const auto lobby = view.steamLobbyId ? std::to_wstring(view.steamLobbyId) : wide(view.steamState);
        label(dc, {20, 150, 390, 180}, L"Steam lobby   " + lobby + L"    (" +
              std::to_wstring(view.steamMembersCount) + L"/4)", ivory);
        if (!invitation()) label(dc, {20, 234, 492, 266}, L"No pending Steam invite", muted, DT_CENTER);
        label(dc, {20, 273, 265, 298}, L"PARTY   " + std::to_wstring(view.activeHumanCount) + L"/4", gold);
        label(dc, {245, 273, 492, 298}, view.faulted ? L"Save / Rift guard   Fault" :
              view.guardActive ? L"Save / Rift guard   Active" : L"Save / Rift guard   Idle",
              view.faulted ? coral : view.guardActive ? mint : muted, DT_RIGHT);
        for (unsigned i = 0; i < view.slotRoles.size(); ++i) {
            const int x = 20 + static_cast<int>(i) * 119;
            label(dc, {x, 299, x + 116, 324}, std::to_wstring(i + 1) + L"  " + wide(view.slotRoles[i]));
        }
        label(dc, {20, 325, 240, 351}, L"Main Pawn   " + wide(view.mainPawnMode), muted);
        label(dc, {240, 325, 492, 351}, view.extraPuppetActive ? L"X   " + wide(view.extraPuppetName) :
              L"X   Inactive", view.extraPuppetActive ? mint : muted, DT_RIGHT);
        for (const auto& b : buttons) {
            const std::string_view cmd = b.command;
            if (cmd == "invited" && !invitation()) continue;
            std::wstring title = b.title;
            const bool toggle = cmd == "hostVoice" || cmd == "audio";
            const bool checked = cmd == "hostVoice" ? view.hostSpeaksIn3P : view.audioVoiceEnabled;
            if (toggle) title += checked ? L"   ON" : L"   OFF";
            if (cmd == "invited") title += L"   " + std::to_wstring(invitation());
            fill(dc, b.rect, &b - buttons == hovered ? RGB(66, 77, 86) : card);
            label(dc, b.rect, title, toggle && checked ? mint : cmd == "host_steam" ? gold : ivory, DT_CENTER);
        }
        label(dc, {20, 450, 492, 476}, panelMessage, gold);
        label(dc, {20, 476, 492, 503}, L"F5 Backup   F6 Host   F7 Invite   F8 Callout   F9 Lobby   F10 Join", muted, DT_CENTER);
    }

    void paint(HWND window) const {
        PAINTSTRUCT ps{};
        HDC screen = BeginPaint(window, &ps);
        if (!panel || !bar) {
            EndPaint(window, &ps);
            return;
        }
        RECT area{};
        GetClientRect(window, &area);
        HDC dc = CreateCompatibleDC(screen);
        auto bitmap = CreateCompatibleBitmap(screen, area.right, area.bottom);
        if (dc && bitmap) {
            auto old = SelectObject(dc, bitmap);
            SetBkMode(dc, TRANSPARENT);
            fill(dc, area, ink);
            if (window == panel) drawPanel(dc);
            else {
                SelectObject(dc, subtitle);
                int y = 5;
                for (const auto& line : lines) {
                    label(dc, {10, y, area.right - 10, y + lineHeight}, line.text, line.color, DT_CENTER);
                    y += lineHeight;
                }
            }
            BitBlt(screen, 0, 0, area.right, area.bottom, dc, 0, 0, SRCCOPY);
            SelectObject(dc, old);
        }
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        EndPaint(window, &ps);
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) noexcept {
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto* ui = reinterpret_cast<Windows*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        try {
            if (ui) {
                if (msg == WM_ERASEBKGND) return 1;
                if (msg == WM_PAINT) { ui->paint(hwnd); return 0; }
                if (msg == WM_CLOSE) { ui->closePanel(); return 0; }
                if (hwnd == ui->bar && msg == WM_NCHITTEST) return HTTRANSPARENT;
                if (hwnd == ui->panel && msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
                if (hwnd == ui->panel && msg == WM_LBUTTONDOWN) return 0;
                if (hwnd == ui->panel && msg == WM_LBUTTONUP) {
                    const POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
                    for (const auto& b : buttons)
                        if (PtInRect(&b.rect, point)) ui->act(b.command);
                    return 0;
                }
            }
        } catch (...) { return 0; }
        return DefWindowProcW(hwnd, msg, w, l);
    }

    bool create() {
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                className, &module)) return false;
        WNDCLASSW cls{};
        cls.hInstance = module;
        cls.lpszClassName = className;
        cls.lpfnWndProc = proc;
        cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        if (!RegisterClassW(&cls)) return false;
        constexpr DWORD style = WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        panel = CreateWindowExW(style, className, L"Co-op Lobby", WS_POPUP | WS_CLIPCHILDREN,
                                0, 0, width, height, nullptr, nullptr, module, this);
        bar = CreateWindowExW(style | WS_EX_TRANSPARENT, className, L"Pawn subtitles",
                              WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, module, this);
        if (!panel || !bar) return false;
        SetLayeredWindowAttributes(panel, 0, 248, LWA_ALPHA);
        SetLayeredWindowAttributes(bar, 0, 224, LWA_ALPHA);
        edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_NUMBER | ES_AUTOHSCROLL,
                               20, 190, 248, 33, panel, nullptr, module, nullptr);
        if (!edit) return false;
        SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
        SendMessageW(edit, EM_SETLIMITTEXT, 20, 0);
        return true;
    }

    void update() {
        if (!gameWindow(game)) {
            game = nullptr;
            EnumWindows(findGame, reinterpret_cast<LPARAM>(&game));
        }
        const auto foreground = GetForegroundWindow();
        RECT client{};
        POINT origin{};
        const bool visible = game && !IsIconic(game) && (foreground == game || (open && foreground == panel)) &&
                             GetClientRect(game, &client) && ClientToScreen(game, &origin);
        auto next = runtime.overlaySnapshot();
        auto nextMessage = feedbackUntil > GetTickCount64() ? feedback : wide(next.message);
        const bool panelChanged = panelFields(next) != panelFields(view) || nextMessage != panelMessage;
        panelMessage = std::move(nextMessage);
        view = std::move(next);
        for (int i = 0; i < 6; ++i) {
            const bool down = (GetAsyncKeyState(VK_F5 + i) & 0x8000) != 0;
            const bool hit = down && !keys[i];
            keys[i] = down;
            if (!hit || !visible || view.testHarnessMode) continue;
            if (i == 4) {
                if (open) closePanel();
                else open = true;
            } else {
                constexpr const char* hotkeys[]{
                    "verify_backup_default",
                    "host_steam",
                    "invite_steam",
                    "voice_emote 6",
                    "",
                    "join_quick"
                };
                act(hotkeys[i]);
            }
        }
        const bool show = visible && !view.testHarnessMode;
        const int center = origin.x + client.right / 2;
        const int bottom = origin.y + client.bottom;
        const int top = origin.y + std::max(0L, (client.bottom - height) / 2);
        panelPlacement.update(panel, show && open, {center - width / 2, top, center + width / 2, top + height});
        int nextHovered = -1;
        POINT mouse{};
        if (panelPlacement.visible && GetCursorPos(&mouse) && ScreenToClient(panel, &mouse)) {
            for (int i = 0; i < static_cast<int>(std::size(buttons)); ++i) {
                if (PtInRect(&buttons[i].rect, mouse) &&
                    (invitation() || std::string_view(buttons[i].command) != "invited")) nextHovered = i;
            }
        }
        const bool hoverChanged = hovered != nextHovered;
        hovered = nextHovered;
        if (panelPlacement.visible && (panelChanged || hoverChanged || previousOpen != open))
            InvalidateRect(panel, nullptr, FALSE);
        previousOpen = open;

        auto nextLines = hudLines(view);
        const bool barChanged = nextLines != lines;
        if (barChanged) lines = std::move(nextLines);
        const int barHeight = static_cast<int>(lines.size()) * lineHeight + 10;
        const int w = std::clamp(client.right - 40L, 1L, 1080L);
        // Leave the lobby controls clickable on short displays.
        const int y = bottom - barHeight - 28;
        barPlacement.update(bar, show && !lines.empty() && (!open || y >= top + height),
                            {center - w / 2, y, center - w / 2 + w, y + barHeight});
        if (barPlacement.visible && barChanged) InvalidateRect(bar, nullptr, FALSE);
    }
};

void run(std::stop_token stop, Dd1CoopRuntime& runtime) noexcept {
    try {
        Windows ui(runtime);
        if (!ui.create()) return;
        ui.update();
        while (!stop.stop_requested()) {
            MSG msg{};
            while (!stop.stop_requested() && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) return;
                if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) ui.closePanel();
                else if (msg.hwnd == ui.edit && msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) ui.act("join");
                else {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            ui.update();
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 40, QS_ALLINPUT);
        }
    } catch (...) {
        OutputDebugStringW(L"DD1 co-op overlay stopped\n");
    }
}
} // namespace

void Dd1Overlay::update(Dd1CoopRuntime& runtime, bool enabled) noexcept {
    if (!enabled) {
        worker_ = {};
    } else if (!worker_.joinable()) {
        try { worker_ = std::jthread(run, std::ref(runtime)); }
        catch (...) { OutputDebugStringW(L"DD1 co-op overlay unavailable\n"); }
    }
}
} // namespace dd1
#else
void dd1::Dd1Overlay::update(Dd1CoopRuntime&, bool) noexcept {}
#endif
