#include "platform/furnace_terminal.h"

#include <windows.h>
#include <conio.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {

//父进程和子进程共用这一块。两边都是同一个 exe,布局一致。
//heartbeat 由游戏进程每帧更新;窗口发现它停了就自己退出,避免父进程崩溃后留下孤儿窗口。
struct FurnaceShared{
    volatile LONG heartbeat;
    volatile LONG recipeMask;
    volatile LONG requestInput;
    volatile LONG outputBronze;
    volatile LONG inputCopper;
    volatile LONG inputTin;
    volatile LONG closeRequested;
    volatile LONG furnaceId;
    volatile LONG posX;
    volatile LONG posY;
};

constexpr LONG RECIPE_ALL = 0x01;   //当前只有青铜这一条配方

struct Session{
    bool open = false;
    HANDLE process = nullptr;
    HANDLE mapping = nullptr;
    FurnaceShared* shared = nullptr;
    int furnaceId = 0;
    std::string title;
    std::string mappingName;
};

Session g;

std::string terminalTitle(int id){
    return "PYS AF-" + std::to_string(id) + " Terminal";
}

void closeSession(){
    if(g.shared){
        UnmapViewOfFile(g.shared);
        g.shared = nullptr;
    }
    if(g.mapping){
        CloseHandle(g.mapping);
        g.mapping = nullptr;
    }
    if(g.process){
        CloseHandle(g.process);
        g.process = nullptr;
    }
    g.open = false;
    g.furnaceId = 0;
    g.title.clear();
    g.mappingName.clear();
}

void drawTerminal(const FurnaceShared& shared, bool requestSelected){
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if(out == nullptr || out == INVALID_HANDLE_VALUE)
        return;

    //新控制台默认宽度可能是 80,76 列加换行刚好不折。
    CONSOLE_SCREEN_BUFFER_INFO info;
    if(GetConsoleScreenBufferInfo(out, &info) && info.dwSize.X < 80){
        COORD size = {80, static_cast<SHORT>(info.dwSize.Y < 20 ? 25 : info.dwSize.Y)};
        SetConsoleScreenBufferSize(out, size);
    }

    const int mask = static_cast<int>(shared.recipeMask) & RECIPE_ALL;
    const bool requestInput = shared.requestInput != 0;
    const int output = static_cast<int>(shared.outputBronze);
    const int inputCopper = static_cast<int>(shared.inputCopper);
    const int inputTin = static_cast<int>(shared.inputTin);
    const int id = static_cast<int>(shared.furnaceId);
    const int px = static_cast<int>(shared.posX);
    const int py = static_cast<int>(shared.posY);

    COORD home = {0, 0};
    SetConsoleCursorPosition(out, home);

    char buf[160];
    char outbuf[160];
    auto line = [&](const char* text, WORD attr = 0){
        const WORD use = attr != 0 ? attr : static_cast<WORD>(FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE);
        SetConsoleTextAttribute(out, use);
        std::snprintf(outbuf, sizeof(outbuf), "%-76s\n", text);
        DWORD written = 0;
        WriteConsoleA(out, outbuf, static_cast<DWORD>(std::strlen(outbuf)), &written, nullptr);
    };
    auto mark = [&](int bit){
        return (mask & (1 << bit)) != 0 ? "[x]" : "[ ]";
    };

    const WORD bright = FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    const WORD warn = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;

    line("============================================================================", bright);
    std::snprintf(buf, sizeof(buf), "  ALLOY FURNACE   AF-%02d", id);
    line(buf, bright);
    line("============================================================================", bright);
    std::snprintf(buf, sizeof(buf), "  POSITION : %d,%d              FOOTPRINT : 3 x 3", px, py);
    line(buf);
    line("  STATE    : WHITELIST ONLY / PRODUCTION PENDING");
    std::snprintf(buf, sizeof(buf), "  INPUT    : CU %d/30   SN %d/30", inputCopper, inputTin);
    line(buf);
    std::snprintf(buf, sizeof(buf), "  OUTPUT   : BRONZE %d/10  (no extraction yet)", output);
    line(buf, warn);
    line("----------------------------------------------------------------------------");
    line("  RECIPE WHITELIST  (only ticked recipes may run)");
    line("");
    std::snprintf(buf, sizeof(buf), "  %c Bronze   3Cu + 1Sn   %s",
                  requestSelected ? ' ' : '>', mark(0));
    line(buf, requestSelected ? 0 : bright);
    line("");
    std::snprintf(buf, sizeof(buf), "  %c Request input (drones deliver Cu/Sn)   %s",
                  requestSelected ? '>' : ' ', requestInput ? "[x]" : "[ ]");
    line(buf, requestSelected ? bright : 0);
    line("");
    line("----------------------------------------------------------------------------");
    line("  Up/Down or W/S select   Enter toggle   Esc close");
    line("");
    line("  Bronze is registered, but this build does not consume ore");
    line("  or produce items yet. Requesting input only fills the buffer.");
    line("");
    line("  Close the window or press Esc to return to the game.");

    //把光标藏到屏幕外,避免它压在最后一行上。
    SetConsoleCursorPosition(out, COORD{0, 22});
    CONSOLE_CURSOR_INFO cursor = {1, FALSE};
    SetConsoleCursorInfo(out, &cursor);
}

} // namespace

int furnaceTerminalRun(const char* mappingName){
    HANDLE mapping = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, mappingName);
    if(mapping == nullptr){
        std::fprintf(stderr, "PYS: cannot open AF terminal state.\n");
        Sleep(2500);
        return 1;
    }
    auto* shared = static_cast<FurnaceShared*>(
        MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FurnaceShared)));
    if(shared == nullptr){
        std::fprintf(stderr, "PYS: cannot map AF terminal state.\n");
        CloseHandle(mapping);
        Sleep(2500);
        return 1;
    }

    const std::string title = terminalTitle(static_cast<int>(shared->furnaceId));
    SetConsoleTitleA(title.c_str());
    LONG lastMask = -1;
    LONG lastRequest = -1;
    LONG lastOutput = -1;
    LONG lastCopper = -1;
    LONG lastTin = -1;
    bool requestSelected = false;

    while(true){
        if(shared->closeRequested != 0)
            break;

        const DWORD now = GetTickCount();
        const DWORD heartbeat = static_cast<DWORD>(shared->heartbeat);
        if(now - heartbeat > 3000)
            break;   //游戏进程没在更新:关掉窗口

        const bool previousSelection = requestSelected;
        if(_kbhit()){
            const int ch = _getch();
            if(ch == 27){
                shared->closeRequested = 1;
                break;
            }
            if(ch == 0 || ch == 224){
                // _getch 用两个字节报告方向键，第二个字节是扫描码。
                const int scanCode = _getch();
                if(scanCode == 72)
                    requestSelected = false;
                if(scanCode == 80)
                    requestSelected = true;
            }
            if(ch == 'w' || ch == 'W')
                requestSelected = false;
            if(ch == 's' || ch == 'S')
                requestSelected = true;
            if(ch == '\r'){
                if(requestSelected)
                    shared->requestInput = shared->requestInput ? 0 : 1;
                else
                    shared->recipeMask ^= RECIPE_ALL;
            }
        }

        const LONG mask = shared->recipeMask;
        const LONG request = shared->requestInput;
        const LONG output = shared->outputBronze;
        const LONG copper = shared->inputCopper;
        const LONG tin = shared->inputTin;
        if(requestSelected != previousSelection ||
           mask != lastMask || request != lastRequest || output != lastOutput ||
           copper != lastCopper || tin != lastTin){
            lastMask = mask;
            lastRequest = request;
            lastOutput = output;
            lastCopper = copper;
            lastTin = tin;
            drawTerminal(*shared, requestSelected);
        }
        Sleep(50);
    }

    UnmapViewOfFile(shared);
    CloseHandle(mapping);
    return 0;
}

bool furnaceTerminalLaunch(int furnaceId, int x, int y, uint8_t recipeMask, bool requestInput){
    if(g.open)
        furnaceTerminalShutdown();

    g.title = terminalTitle(furnaceId);
    g.mappingName = "Local\\PYS_AF_" + std::to_string(GetCurrentProcessId()) + "_" +
                    std::to_string(furnaceId) + "_" + std::to_string(GetTickCount64());

    g.mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                   static_cast<DWORD>(sizeof(FurnaceShared)),
                                   g.mappingName.c_str());
    if(g.mapping == nullptr){
        closeSession();
        return false;
    }
    g.shared = static_cast<FurnaceShared*>(
        MapViewOfFile(g.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FurnaceShared)));
    if(g.shared == nullptr){
        closeSession();
        return false;
    }

    g.shared->heartbeat = static_cast<LONG>(GetTickCount());
    g.shared->recipeMask = static_cast<LONG>(recipeMask) & RECIPE_ALL;
    g.shared->requestInput = requestInput ? 1 : 0;
    g.shared->outputBronze = 0;
    g.shared->inputCopper = 0;
    g.shared->inputTin = 0;
    g.shared->closeRequested = 0;
    g.shared->furnaceId = furnaceId;
    g.shared->posX = x;
    g.shared->posY = y;

    char exe[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, exe, MAX_PATH);
    if(length == 0 || length >= MAX_PATH){
        closeSession();
        return false;
    }
    std::string command = "\"" + std::string(exe) + "\" --af-terminal \"" + g.mappingName + "\"";

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if(!CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE,
                       CREATE_NEW_CONSOLE, nullptr, nullptr, &startup, &process)){
        closeSession();
        return false;
    }
    CloseHandle(process.hThread);

    g.process = process.hProcess;
    g.furnaceId = furnaceId;
    g.open = true;

    //给子进程一点时间把窗口创建出来,然后尝试把它拉到前台。
    Sleep(120);
    furnaceTerminalFocus();
    return true;
}

bool furnaceTerminalPoll(int& furnaceId, uint8_t& recipeMask, bool& requestInput){
    furnaceId = 0;
    recipeMask = 0;
    requestInput = false;
    if(!g.open)
        return false;

    if(g.shared != nullptr){
        InterlockedExchange(&g.shared->heartbeat, static_cast<LONG>(GetTickCount()));
        furnaceId = g.furnaceId;
        recipeMask = static_cast<uint8_t>(g.shared->recipeMask) & 0x01;
        requestInput = g.shared->requestInput != 0;

        const bool closeRequested = g.shared->closeRequested != 0;
        const bool exited = g.process != nullptr &&
                            WaitForSingleObject(g.process, 0) == WAIT_OBJECT_0;
        if(closeRequested || exited){
            closeSession();
            return false;
        }
    }
    return true;
}

void furnaceTerminalPublishState(int bronze, int copper, int tin){
    if(g.open && g.shared != nullptr){
        InterlockedExchange(&g.shared->outputBronze, static_cast<LONG>(bronze));
        InterlockedExchange(&g.shared->inputCopper, static_cast<LONG>(copper));
        InterlockedExchange(&g.shared->inputTin, static_cast<LONG>(tin));
    }
}

int furnaceTerminalFurnaceId(){
    return g.open ? g.furnaceId : 0;
}

bool furnaceTerminalFocus(){
    if(!g.open || g.title.empty())
        return false;
    HWND window = FindWindowA(nullptr, g.title.c_str());
    if(window == nullptr)
        return false;
    return SetForegroundWindow(window) != FALSE;
}

void furnaceTerminalShutdown(){
    if(!g.open){
        closeSession();
        return;
    }
    if(g.shared != nullptr)
        InterlockedExchange(&g.shared->closeRequested, 1);
    if(g.process != nullptr){
        if(WaitForSingleObject(g.process, 400) == WAIT_TIMEOUT)
            TerminateProcess(g.process, 0);
    }
    closeSession();
}
