#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "platform/launch_args.h"    //命令行与环境变量里的地图尺寸、种子
#include "platform/furnace_terminal.h" //合金炉的独立控制台窗口
#include "platform/console_ctrl.h"   //退出标志与 Ctrl+C/Ctrl+Break 回调
#include "game/world.h"              //矿脉、矿池和矿机
#include "game/logistics.h"          //无人机基地与合金炉输入运输
#include "content/title_assets.h"    //标题页的字模、色板与节奏

using namespace std;

//物品定义:所有可堆叠物品共用一套 use 回调。
struct UseResult{
    bool success;
    bool consume;
    string message;
};

struct ItemDef{
    const char* name;
    const char* label;
    const char* function;
    std::function<UseResult()> use;
};

struct ItemStack{
    const ItemDef* item = nullptr;
    int count = 0;
};

//制作配方:成本按矿种分开;output 是 itemDefs 的下标。
struct Recipe{
    const char* name;
    int costIron;
    int costCopper;
    int costTin;
    int output;
};

inline constexpr int HOTBAR_SLOT_COUNT = 10;
inline constexpr int INVENTORY_SLOT_COUNT = 36;
inline constexpr int INVENTORY_COLS = 9;
inline constexpr int INVENTORY_ROWS = 4;
inline constexpr int ITEM_STACK_MAX = 128;

enum ItemType{
    itemRadar = 0,
    itemMiningRig,
    itemAlloyFurnace,
    itemDroneBase,
    itemRigSpeedup,
    itemTypeCount,
};

int main(int argc, char* argv[]){
    //合金炉终端是这个 exe 的第二个实例:它有自己的新控制台,只画机器信息。
    //必须在参数解析和控制台检查之前分流,不能把它当成游戏进程启动。
    if(argc >= 3 && string(argv[1]) == "--af-terminal")
        return furnaceTerminalRun(argv[2]);

    //帮助文字和参数提示都在取控制台句柄之前输出:它们不需要交互控制台,而且这几种情况本就该立刻退出。
    //文案用英文——宿主终端常是 GBK/936,中文提示有可能显示成乱码,而报错看不清比不报错更糟。
    const char* envSeed = getenv("PYS_SEED");
    LaunchOptions options = parseLaunchArgs(argc,
                                            const_cast<const char* const*>(argv),
                                            envSeed ? envSeed : "",
                                            static_cast<uint32_t>(time(nullptr)));
    if(!options.notice.empty())
        fputs(("PYS: " + options.notice + "\n").c_str(), stderr);
    if(options.showHelp){
        fputs("PYS - console automation game demo\n", stderr);
        fputs("usage: PYS [--seed N] [--size WIDTHxHEIGHT] [--help]\n", stderr);
        fputs("  --seed N    fixed map seed; PYS_SEED also works\n", stderr);
        fprintf(stderr, "  --size WxH  map size, default %dx%d\n", DEFAULT_MAP_W, DEFAULT_MAP_H);
        return 0;
    }

    HANDLE hConsole = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE hInput = GetStdHandle(STD_INPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO consoleInfo;
    DWORD originalInputMode;
    if(!GetConsoleScreenBufferInfo(hConsole, &consoleInfo) ||
       !GetConsoleMode(hInput, &originalInputMode)){
        fputs("PYS requires an interactive Windows console.\n", stderr);
        return 1;
    }
    if(!SetConsoleCtrlHandler(HandleConsoleControl, TRUE)){
        fputs("PYS could not configure console exit handling.\n", stderr);
        return 1;
    }
    DWORD inputMode = (originalInputMode | ENABLE_EXTENDED_FLAGS | ENABLE_WINDOW_INPUT |
                      ENABLE_PROCESSED_INPUT) &
                      ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_QUICK_EDIT_MODE |
                        ENABLE_VIRTUAL_TERMINAL_INPUT);
    if(!SetConsoleMode(hInput, inputMode)){
        SetConsoleCtrlHandler(HandleConsoleControl, FALSE);
        fputs("PYS could not configure console input.\n", stderr);
        return 1;
    }
    CONSOLE_CURSOR_INFO originalCursor;
    bool restoreCursor = GetConsoleCursorInfo(hConsole, &originalCursor) != FALSE;
    CONSOLE_CURSOR_INFO hiddenCursor = {1, FALSE};
    SetConsoleCursorInfo(hConsole, &hiddenCursor);

    //世界状态已收进 game/world.h:网格、矿池与矿机。
    World world;
    //种子用于重建初始矿脉并显示在调试面板;存档还要记录运行期变化和随机引擎状态。
    //没写 --seed / PYS_SEED 时,种子是启动那一刻的时钟值。
    int wantW = options.sizeGiven ? options.mapW : DEFAULT_MAP_W;
    int wantH = options.sizeGiven ? options.mapH : DEFAULT_MAP_H;
    try{
        world.init(wantW, wantH, 6, options.seed);
    }
    catch(const std::invalid_argument&){
        //尺寸填错时退回默认规模继续玩,而不是让控制台程序闪退。
        world.init(DEFAULT_MAP_W, DEFAULT_MAP_H, 6, options.seed);
        fputs("PYS: rejected map size, falling back to the default.\n", stderr);
    }

    //画面坐标相对可见窗口,不修改终端尺寸或窗口样式。
    SMALL_RECT viewport = {-1, -1, -1, -1};
    COORD bufferSize = {};
    CHAR_INFO blank = {};
    blank.Char.AsciiChar = ' ';
    blank.Attributes = consoleInfo.wAttributes;
    vector<CHAR_INFO> frame;
    vector<CHAR_INFO> displayed;
    bool needsPresent = false;
    bool forceRedraw = true;
    //第四个参数是控制台颜色属性,传 -1 表示"不改这个格子的颜色"。
    //lambda 的默认参数不能引用捕获的局部变量,所以这里用 -1 当哨兵;
    //配合 changed 分支里的 fill(frame, blank),不传颜色就等于用终端默认色。
    auto setCell = [&](int column, int row, char value, int attributes = -1){
        if(column >= 0 && column < bufferSize.X && row >= 0 && row < bufferSize.Y){
            int index = row * bufferSize.X + column;
            frame[index].Char.AsciiChar = value;
            if(attributes >= 0)
                frame[index].Attributes = static_cast<BYTE>(attributes);
        }
    };
    auto writeText = [&](int column, int row, const string& text, int width, int attributes = -1){
        int count = min(width, static_cast<int>(text.size()));
        for(int offset = 0; offset < count; offset++)
            setCell(column + offset, row, text[offset], attributes);
    };
    auto present = [&](){
        if(!needsPresent)
            return;
        SMALL_RECT dirty = {bufferSize.X, bufferSize.Y, -1, -1};
        if(forceRedraw){
            dirty = SMALL_RECT{0, 0, static_cast<SHORT>(bufferSize.X - 1),
                                   static_cast<SHORT>(bufferSize.Y - 1)};
        }
        else{
            //比较最终画面,避免把合成过程中的临时变化提交给终端。
            for(int row = 0; row < bufferSize.Y; row++){
                for(int column = 0; column < bufferSize.X; column++){
                    int index = row * bufferSize.X + column;
                    //颜色也要比:只比字符的话,字不变、只变色的动画帧会被当成"没变化"而跳过提交。
                    if(frame[index].Char.AsciiChar == displayed[index].Char.AsciiChar &&
                       frame[index].Attributes == displayed[index].Attributes)
                        continue;
                    dirty.Left = static_cast<SHORT>(min<int>(dirty.Left, column));
                    dirty.Right = static_cast<SHORT>(max<int>(dirty.Right, column));
                    dirty.Top = static_cast<SHORT>(min<int>(dirty.Top, row));
                    dirty.Bottom = static_cast<SHORT>(max<int>(dirty.Bottom, row));
                }
            }
        }
        if(dirty.Left > dirty.Right || dirty.Top > dirty.Bottom){
            needsPresent = false;
            return;
        }
        COORD source = {dirty.Left, dirty.Top};
        SMALL_RECT target = {
            static_cast<SHORT>(viewport.Left + dirty.Left),
            static_cast<SHORT>(viewport.Top + dirty.Top),
            static_cast<SHORT>(viewport.Left + dirty.Right),
            static_cast<SHORT>(viewport.Top + dirty.Bottom)
        };
        SMALL_RECT written = target;
        if(WriteConsoleOutputA(hConsole, frame.data(), bufferSize, source, &written) &&
           written.Left == target.Left && written.Top == target.Top &&
           written.Right == target.Right && written.Bottom == target.Bottom){
            displayed = frame;
            needsPresent = false;
            forceRedraw = false;
        }
        else{
            //窗口可能在查询尺寸和提交之间变化,下一帧保留并重试。
            forceRedraw = true;
        }
    };

    //玩家出生在世界中心。原先写死的 10,10 是按 128x32 那张图定的,放到 512x512 就成了贴左上角。
    int x = world.width / 2;
    int y = world.height / 2;
    //场景:0 采集,1 功能菜单,2 标题。开局停在标题,按 Enter 才进采集页。
    int scene = 2;
    int titlePhase = 0;                                        //当前颜色相位
    unsigned long long titleDeadline = GetTickCount64();       //下次推相位的时刻
    unsigned long long lastDroneTick = GetTickCount64();       //无人机每帧的 delta 时间
    const int SPEED_MAX = 4;       //Rig Speedup 最高做到第 4 档
    //五档步长(毫秒),下标就是已购档数:第 0 档是初始的 1.0s 一格,买到第 4 档变 0.1s。
    const int RIG_SPEED_MS[SPEED_MAX + 1] = {1000, 750, 500, 250, 100};
    //三类矿脉各有一套颜色:满格用亮色,挖过但没挖空的格子换成同色系的暗色。
    //控制台只有 16 色,铜的"橙"用亮黄近似,锡的"青灰"用亮青近似。
    const BYTE ORE_COLORS[ORE_KIND_COUNT] = {
        FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE,        //铁:浅灰
        FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY,   //铜:橙
        FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY,  //锡:青灰
        FOREGROUND_RED | FOREGROUND_GREEN,                          //石:土黄
        FOREGROUND_INTENSITY,                                       //煤:深灰
    };
    const BYTE ORE_COLORS_DIM[ORE_KIND_COUNT] = {
        FOREGROUND_INTENSITY,                                       //铁:深灰
        FOREGROUND_RED | FOREGROUND_GREEN,                          //铜:暗黄
        FOREGROUND_GREEN | FOREGROUND_BLUE,                         //锡:暗青
        FOREGROUND_RED,                                             //石:褐
        FOREGROUND_INTENSITY,                                       //煤:保持深灰,再暗就看不见了
    };
    //每个矿格在屏幕上占 2 列;石头显示 ST,煤显示 C,短符号右补空格。
    const string ORE_LABELS[ORE_KIND_COUNT] = {"Fe", "Cu", "Sn", "ST", "C"};
    const int CELL_COLS = 2;
    const BYTE PLAYER_ATTR = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY;
    const BYTE RIG_ATTR = FOREGROUND_RED | FOREGROUND_BLUE | FOREGROUND_INTENSITY;
    //矿池挖空后矿机只能空转:暗红,和"还在出矿"的品红分开。
    const BYTE RIG_ATTR_IDLE = FOREGROUND_RED;
    //合金炉占位块:暗黄,和矿机/矿格都区分开。
    const BYTE FURNACE_ATTR = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    const BYTE DRONE_BASE_ATTR = FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY;
    const BYTE DRONE_ATTR = FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    const BYTE HOTBAR_ATTR = BACKGROUND_BLUE | FOREGROUND_RED | FOREGROUND_GREEN |
                             FOREGROUND_BLUE | FOREGROUND_INTENSITY;
    //背包按矿种分开计数;制作扣对应矿种。
    int invIron = 0;
    int invCopper = 0;
    int invTin = 0;
    int invStone = 0;
    int invCoal = 0;
    int speedLevel = 0;         //0..SPEED_MAX
    const array<Recipe, 4> recipes = {{
        {"Mining Rig", 60, 30, 10, itemMiningRig},
        {"Alloy Furnace", 120, 60, 20, itemAlloyFurnace},
        {"Drone Base", 200, 100, 50, itemDroneBase},
        {"Rig Speedup", 200, 100, 100, itemRigSpeedup},
    }};
    const array<ItemDef, itemTypeCount> itemDefs = {{
        {"Ore Radar", "RADAR", "reveals hidden ore", [&]() -> UseResult {
             const int revealed = world.scanAll(x, y, ORE_SCAN_RADIUS);
             return {true, false, "Radar: " + to_string(revealed) + " ore revealed"};
         }},
        {"Mining Rig", "RIG", "places a mining rig", [&]() -> UseResult {
             if(!world.hasResource(x, y))
                 return {false, false, "Stand on ore to place a rig"};
             if(!world.placeRig(x, y, GetTickCount64(), RIG_SPEED_MS[speedLevel]))
                 return {false, false, "There is already a rig here"};
             return {true, true, "Mining Rig placed"};
         }},
        {"Alloy Furnace", "AF", "places a 3x3 furnace", [&]() -> UseResult {
             if(world.placeFurnace(x, y) == 0)
                 return {false, false, "Need a clear 3x3 area"};
             return {true, true, "Alloy Furnace placed"};
         }},
        {"Drone Base", "DB", "places a drone base", [&]() -> UseResult {
             if(world.placeDroneBase(x, y) == 0)
                 return {false, false, "Need a clear 3x3 area"};
             return {true, true, "Drone Base placed"};
         }},
        {"Rig Speedup", "SPD", "upgrades rig speed", [&]() -> UseResult {
             if(speedLevel >= SPEED_MAX)
                 return {false, false, "Rig speed is already maxed"};
             speedLevel++;
             return {true, true, "Rig speed upgraded"};
         }},
    }};
    //快捷栏和背包是两套独立的 10 / 36 槽位;快捷栏初始 1 号是雷达。
    array<ItemStack, HOTBAR_SLOT_COUNT> hotbar{};
    hotbar[0] = ItemStack{&itemDefs[itemRadar], 1};
    array<ItemStack, INVENTORY_SLOT_COUNT> inventory{};
    int hotbarSlot = 0;
    int inventorySelection = 0;
    int craftSelection = 0;
    bool craftFocus = false;
    string hotbarNotice;
    unsigned long long hotbarNoticeUntil = 0;

    auto stackEmpty = [](const ItemStack& stack){
        return stack.item == nullptr || stack.count <= 0;
    };
    auto freeCapacity = [&](const ItemDef* item){
        int room = 0;
        for(const ItemStack& stack : inventory){
            if(stackEmpty(stack))
                room += ITEM_STACK_MAX;
            else if(stack.item == item)
                room += max(0, ITEM_STACK_MAX - stack.count);
        }
        return room;
    };
    auto addItem = [&](const ItemDef* item, int count){
        if(item == nullptr || count <= 0)
            return true;
        if(freeCapacity(item) < count)
            return false;
        for(ItemStack& stack : inventory){
            if(stack.item != item || stack.count >= ITEM_STACK_MAX)
                continue;
            const int moved = min(count, ITEM_STACK_MAX - stack.count);
            stack.count += moved;
            count -= moved;
            if(count == 0)
                return true;
        }
        for(ItemStack& stack : inventory){
            if(!stackEmpty(stack))
                continue;
            stack.item = item;
            stack.count = min(count, ITEM_STACK_MAX);
            count -= stack.count;
            if(count == 0)
                return true;
        }
        return true;
    };
    auto inventoryCount = [&](const ItemDef* item){
        int total = 0;
        for(const ItemStack& stack : inventory){
            if(stack.item == item)
                total += stack.count;
        }
        return total;
    };
    auto drawHotbar = [&](int row, int frameWidth){
        const int slotW = clamp(frameWidth / HOTBAR_SLOT_COUNT, 3, 9);
        const int totalW = slotW * HOTBAR_SLOT_COUNT;
        const int startX = max(0, (frameWidth - totalW) / 2);
        for(int index = 0; index < HOTBAR_SLOT_COUNT; index++){
            const ItemStack& stack = hotbar[index];
            const ItemDef* item = stack.item;
            const char digit = index == 9 ? '0' : static_cast<char>('1' + index);
            const int inner = slotW - 2;
            string body(1, digit);
            const string label = item ? item->label : "";
            if(inner >= 3 && !label.empty()){
                body += ' ';
                body += label.substr(0, min(inner - 2, static_cast<int>(label.size())));
            }
            else if(inner == 2 && !label.empty()){
                body += label[0];
            }
            while(static_cast<int>(body.size()) < inner)
                body += ' ';
            writeText(startX + index * slotW, row, "[" + body + "]", slotW,
                      index == hotbarSlot ? HOTBAR_ATTR : -1);
        }
    };
    string menuNotice;
    string playNotice;                              //采集场景的放置反馈(2.5 秒后自动消失)
    unsigned long long playNoticeUntil = 0;
    //调试模式的开门短语。存大写,因为字母键的 wVirtualKeyCode 本身就是大写码,与 Shift 无关。
    const string DEBUG_PHRASE = "OWOISHERE";
    string debugBuffer;             //最近按下的几个字母,只留够匹配短语的长度
    bool debugOn = false;
    int exitCode = 0;
    array<INPUT_RECORD, 64> inputRecords;
    vector<KEY_EVENT_RECORD> keys;
    while(!exitRequested.load(memory_order_relaxed)){
        //只消费本终端的按键,不读取其他窗口中的全局键盘状态。
        keys.clear();
        DWORD pending = 0;
        if(!GetNumberOfConsoleInputEvents(hInput, &pending)){
            exitCode = 1;
            break;
        }
        while(pending > 0 && !exitRequested.load(memory_order_relaxed)){
            DWORD read = 0;
            DWORD count = min<DWORD>(pending, static_cast<DWORD>(inputRecords.size()));
            if(!ReadConsoleInputW(hInput, inputRecords.data(), count, &read) || read == 0){
                exitCode = 1;
                break;
            }
            pending -= read;
            for(DWORD index = 0; index < read; index++){
                const auto& record = inputRecords[index];
                //焦点、鼠标、窗口事件均已消费,不把它们当作退出指令。
                if(record.EventType != KEY_EVENT)
                    continue;
                const auto& key = record.Event.KeyEvent;
                if(key.bKeyDown && !(key.dwControlKeyState &
                   (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED | LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)))
                    keys.push_back(key);
            }
        }
        if(exitCode != 0 || any_of(keys.begin(), keys.end(), [](const KEY_EVENT_RECORD& key){
            return key.wVirtualKeyCode == 'Q';
        }))
            break;
        if(!GetConsoleScreenBufferInfo(hConsole, &consoleInfo)){
            if(GetLastError() == ERROR_INVALID_HANDLE){
                exitCode = 1;
                break;
            }
            Sleep(30);
            continue;
        }
        const SMALL_RECT current = consoleInfo.srWindow;
        bool resized = current.Left != viewport.Left || current.Top != viewport.Top ||
                       current.Right != viewport.Right || current.Bottom != viewport.Bottom;
        if(resized){
            viewport = current;
            bufferSize.X = viewport.Right - viewport.Left + 1;
            bufferSize.Y = viewport.Bottom - viewport.Top + 1;
            frame.assign(static_cast<size_t>(bufferSize.X) * bufferSize.Y, blank);
            displayed = frame;
            forceRedraw = true;
            needsPresent = true;
        }
        int width = bufferSize.X;
        int height = bufferSize.Y;
        bool canPlay = width >= 32 && height >= 12;
        int oldScene = scene;
        int oldX = x;
        int oldY = y;
        int oldRemainResource = world.remainResource;
        //矿机取矿、矿池回填也算状态变化,同样要上报给下面的 changed,否则画面不动。
        bool poolActed = false;
        //放置矿机、提示文字出现/消失同样自己上报。
        bool uiActed = false;
        //调试操作(开启、发钱、改密度)同样要自己上报,不然侧栏不会刷新。
        bool debugActed = false;
        for(const auto& key : keys){
            int code = key.wVirtualKeyCode;
            int repeat = max<int>(1, key.wRepeatCount);
            if(scene == 1 && code == VK_ESCAPE){
                scene = 0;
                continue;
            }
            if(!canPlay)
                continue;
            //调试短语逐键累积,采集和背包场景都能敲。只保留最后 9 个字母,
            //所以中间打错不用整串重来,接着往下敲就行。
            if(code >= 'A' && code <= 'Z'){
                debugBuffer += static_cast<char>(code);
                if(debugBuffer.size() > DEBUG_PHRASE.size())
                    debugBuffer.erase(0, debugBuffer.size() - DEBUG_PHRASE.size());
                if(debugBuffer == DEBUG_PHRASE){
                    //同一个短语兼作开关:再打一遍就关掉。已发的钱和调过的密度不回滚。
                    debugOn = !debugOn;
                    debugBuffer.clear();
                    debugActed = true;
                }
            }
            //调试快捷键只在开启之后才响应。这几个字母本身也在短语里,
            //所以它们会先进缓冲、再被当成命令执行,两者不冲突。
            if(debugOn){
                if(code == 'F'){
                    //调试补给:五类矿各加 10000,不动 Remaining(地图上的矿格不变)。
                    invIron += 10000;
                    invCopper += 10000;
                    invTin += 10000;
                    invStone += 10000;
                    invCoal += 10000;
                    debugActed = true;
                }
                if(code == 'T' && world.resourceRate < 100){
                    //密度调完立刻重铺整张图,否则要等资源自己见底才看得出效果。
                    world.resourceRate++;
                    world.relayout();
                    debugActed = true;
                }
                if(code == 'Y' && world.resourceRate > 0){
                    world.resourceRate--;
                    world.relayout();
                    debugActed = true;
                }
            }
            //标题页只认 Enter 开始采集,其余按键忽略(退出仍由前面 Q 的判断处理,调试键在上面那段处理)。
            if(scene == 2){
                if(code == VK_RETURN)
                    scene = 0;   //scene 一变,下面的 changed 就会触发重绘
                continue;
            }
            if(scene == 0){
                if(code == VK_TAB){
                    scene = 1;
                    menuNotice.clear();
                    continue;
                }
                if(code == 'W' || code == VK_UP) y = max(0, y - repeat);
                if(code == 'S' || code == VK_DOWN) y = min(world.height - 1, y + repeat);
                if(code == 'A' || code == VK_LEFT) x = max(0, x - repeat);
                if(code == 'D' || code == VK_RIGHT) x = min(world.width - 1, x + repeat);
                if((code >= '1' && code <= '9') || code == '0'){
                    hotbarSlot = code == '0' ? 9 : code - '1';
                    const char digit = hotbarSlot == 9 ? '0'
                                                       : static_cast<char>('1' + hotbarSlot);
                    const ItemStack& stack = hotbar[hotbarSlot];
                    const ItemDef* item = stack.item;
                    if(item != nullptr){
                        hotbarNotice = string("[") + digit + "] " + item->name +
                                       " - " + item->function;
                    }
                    else{
                        hotbarNotice = string("[") + digit + "] Empty slot";
                    }
                    hotbarNoticeUntil = GetTickCount64() + 2500;
                    uiActed = true;
                    continue;
                }
                if(code == 'E' || code == VK_SPACE){
                    if(code == 'E'){
                        ItemStack& stack = hotbar[hotbarSlot];
                        if(stack.item != nullptr && stack.item->use){
                            const UseResult result = stack.item->use();
                            playNotice = result.message;
                            playNoticeUntil = GetTickCount64() + 2500;
                            if(result.success && result.consume){
                                stack.count--;
                                if(stack.count <= 0){
                                    stack.item = nullptr;
                                    stack.count = 0;
                                }
                            }
                            uiActed = true;
                            continue;
                        }
                    }
                    bool openedTerminal = false;
                    if(code == 'E'){
                        Furnace* furnace = world.furnaceAt(x, y);
                        if(furnace != nullptr){
                            if(furnaceTerminalFurnaceId() == furnace->id){
                                furnaceTerminalFocus();
                                playNotice = "AF terminal already open";
                            }
                            else if(furnaceTerminalLaunch(furnace->id, furnace->x, furnace->y,
                                                          furnace->recipeMask,
                                                          furnace->requestInput)){
                                playNotice = "AF terminal opened";
                            }
                            else{
                                playNotice = "Could not open AF terminal";
                            }
                            playNoticeUntil = GetTickCount64() + 2500;
                            uiActed = true;
                            openedTerminal = true;
                        }
                    }
                    if(!openedTerminal){
                        OreKind kind;
                        if(world.isDiscovered(x, y) &&
                           world.oreKindAt(x, y, kind) && world.collectAt(x, y)){
                            //按矿种入包:铁/铜/锡分开记。
                            switch(kind){
                            case OreKind::Iron: invIron++; break;
                            case OreKind::Copper: invCopper++; break;
                            case OreKind::Tin: invTin++; break;
                            case OreKind::Stone: invStone++; break;
                            case OreKind::Coal: invCoal++; break;
                            }
                        }
                    }
                }
                continue;
            }

            if(code == VK_TAB){
                if(width >= 64)
                    craftFocus = !craftFocus;
                else
                    craftFocus = false;
                menuNotice.clear();
                uiActed = true;
                continue;
            }
            if(!craftFocus){
                if((code >= '1' && code <= '9') || code == '0'){
                    const int target = code == '0' ? 9 : code - '1';
                    const char digit = target == 9 ? '0' : static_cast<char>('1' + target);
                    ItemStack& inv = inventory[inventorySelection];
                    ItemStack& hot = hotbar[target];
                    if(!stackEmpty(inv) && !stackEmpty(hot)){
                        menuNotice = "Slot occupied";
                    }
                    else if(stackEmpty(inv) && stackEmpty(hot)){
                        menuNotice = "Both slots empty";
                    }
                    else if(!stackEmpty(inv)){
                        hot = inv;
                        inv = ItemStack{};
                        hotbarSlot = target;
                        menuNotice = string("Moved ") + hot.item->name +
                                     " to [" + digit + "]";
                    }
                    else{
                        inv = hot;
                        hot = ItemStack{};
                        menuNotice = string("Moved ") + inv.item->name +
                                     " to slot " + to_string(inventorySelection + 1);
                    }
                    uiActed = true;
                    continue;
                }
                int row = inventorySelection / INVENTORY_COLS;
                int col = inventorySelection % INVENTORY_COLS;
                bool moved = false;
                if(code == VK_LEFT || code == 'A'){
                    col = (col + INVENTORY_COLS - 1) % INVENTORY_COLS;
                    moved = true;
                }
                if(code == VK_RIGHT || code == 'D'){
                    col = (col + 1) % INVENTORY_COLS;
                    moved = true;
                }
                if(code == VK_UP || code == 'W'){
                    row = (row + INVENTORY_ROWS - 1) % INVENTORY_ROWS;
                    moved = true;
                }
                if(code == VK_DOWN || code == 'S'){
                    row = (row + 1) % INVENTORY_ROWS;
                    moved = true;
                }
                if(moved){
                    inventorySelection = row * INVENTORY_COLS + col;
                    menuNotice.clear();
                    uiActed = true;
                }
                continue;
            }

            const int rowStep = (code == VK_DOWN || code == 'S') - (code == VK_UP || code == 'W');
            if(rowStep != 0){
                craftSelection = (craftSelection + rowStep +
                                  static_cast<int>(recipes.size())) %
                                 static_cast<int>(recipes.size());
                menuNotice.clear();
                uiActed = true;
                continue;
            }
            if(code != VK_RETURN)
                continue;

            uiActed = true;
            const Recipe& recipe = recipes[craftSelection];
            const ItemDef& output = itemDefs[recipe.output];
            const int costMultiplier = recipe.output == itemRigSpeedup
                                           ? (1 << speedLevel) : 1;
            const int costIron = recipe.costIron * costMultiplier;
            const int costCopper = recipe.costCopper * costMultiplier;
            const int costTin = recipe.costTin * costMultiplier;
            if(recipe.output == itemRigSpeedup && speedLevel >= SPEED_MAX){
                menuNotice = "Rig speed is already maxed";
            }
            else if(invIron < costIron || invCopper < costCopper ||
                    invTin < costTin){
                menuNotice = "Not enough ore";
            }
            else if(freeCapacity(&output) < 1){
                menuNotice = "Backpack full";
            }
            else{
                invIron -= costIron;
                invCopper -= costCopper;
                invTin -= costTin;
                addItem(&output, 1);
                menuNotice = string("Crafted ") + recipe.name;
            }
        }
        //独立终端窗口可能改了配方白名单:每帧同步回炉子,同时更新心跳/输出缓冲。
        {
            int terminalFurnace = 0;
            uint8_t terminalRecipes = 0;
            bool terminalRequest = false;
            furnaceTerminalPoll(terminalFurnace, terminalRecipes, terminalRequest);
            if(terminalFurnace != 0){
                bool found = false;
                for(Furnace& furnace : world.furnaces){
                    if(furnace.id == terminalFurnace){
                        furnace.recipeMask = terminalRecipes;
                        furnace.requestInput = terminalRequest;
                        furnaceTerminalPublishState(furnace.outputBronze,
                                                    furnace.inputCopper,
                                                    furnace.inputTin);
                        found = true;
                        break;
                    }
                }
                //T/Y 重铺会清空炉子:旧窗口不再对应任何机器,直接关掉。
                if(!found)
                    furnaceTerminalShutdown();
            }
        }
        //矿池和矿机只在采集场景运转;切到背包时冻住,不会在看不见的地方偷偷产出。
        if(canPlay && scene == 0){
            const unsigned long long now = GetTickCount64();
            //先按 5 分钟节奏给未满的池补一格,再让到点的矿机出手。
            const int grown = world.updatePools(now);
            const OreYield mined = world.advanceRigs(now, RIG_SPEED_MS[speedLevel]);
            const unsigned long long droneNow = GetTickCount64();
            const float droneDelta = static_cast<float>(droneNow - lastDroneTick) / 1000.0f;
            lastDroneTick = droneNow;
            const bool dronesChanged = updateDroneLogistics(world, x, y, invCopper, invTin,
                                                            droneDelta);
            invIron += mined.iron;
            invCopper += mined.copper;
            invTin += mined.tin;
            invStone += mined.stone;
            invCoal += mined.coal;
            poolActed = (grown > 0) || (mined.total() > 0) || dronesChanged;
            if(!playNotice.empty() && now >= playNoticeUntil){
                playNotice.clear();
                uiActed = true;
            }
            if(!hotbarNotice.empty() && now >= hotbarNoticeUntil){
                hotbarNotice.clear();
                uiActed = true;
            }
        }
        //标题页每 TITLE_STEPS_MS 推一次颜色相位;不在标题页就不推,免得白耗重绘。
        bool titleAnimated = false;
        if(canPlay && scene == 2){
            unsigned long long titleNow = GetTickCount64();
            if(titleNow >= titleDeadline){
                titleDeadline = titleNow + TITLE_STEPS_MS;
                titlePhase = (titlePhase + 1) % TITLE_COLOR_COUNT;
                titleAnimated = true;
            }
        }
        //制作、选配方、放置和提示变化都通过 uiActed 上报;采集与回填靠 remainResource 比较。
        bool changed = resized || scene != oldScene || x != oldX || y != oldY ||
                       world.remainResource != oldRemainResource ||
                       poolActed || uiActed || debugActed || titleAnimated;
        if(changed){
            fill(frame.begin(), frame.end(), blank);
            needsPresent = true;
            if(!canPlay){
                writeText(0, 0, "Resize terminal: minimum 32 x 12", width);
                writeText(0, 1, "Q Quit", width);
            }
            else if(scene == 2){
                //标题页。同一个色相分两层画:本体是亮色密实的 '#',阴影是暗色稀疏的 '.',各向右下偏一格。
                //密度差叠加亮度差双重拉开,才不会和字体糊成一块;颜色相位按字母错开,整串字横向流动变色。
                const int letterW = 4;
                const int letterH = 5;
                const int gap = 2;   //留两列:阴影会右偏一列,单列间隔会被暗色填满,字母看着粘连
                const int wordW = 7 * (letterW + gap) - gap;   //CONSOLE 占 40 列
                int startX = (width - (wordW + 1)) / 2;         //多留一列给阴影
                int startY = max(1, (height - letterH) / 2 - 2);
                if(width >= wordW + 6){
                    for(int pass = 0; pass < 2; pass++){
                        //pass 0 画暗色阴影(右下各偏一格),pass 1 画亮色本体。
                        //必须分两趟,交错着画会让后画的阴影盖掉前一个字母的主体。
                        bool shadow = (pass == 0);
                        int offset = shadow ? 1 : 0;
                        for(int letter = 0; letter < 7; letter++){
                            BYTE hue = TITLE_COLORS[(letter + titlePhase) % TITLE_COLOR_COUNT];
                            BYTE attr = shadow ? hue : static_cast<BYTE>(hue | FOREGROUND_INTENSITY);
                            const string* glyph = TITLE_GLYPHS[TITLE_LETTERS[letter]];
                            for(int row = 0; row < letterH; row++){
                                for(int col = 0; col < letterW; col++){
                                    if(glyph[row][col] != '#')
                                        continue;
                                    //阴影画成稀疏的 '.',主体是密实的 '#':控制台没有 alpha 通道,
                                    //字符密度差就是能拿到的"半透明"。
                                    setCell(startX + letter * (letterW + gap) + col + offset,
                                            startY + row + offset, shadow ? '.' : '#', attr);
                                }
                            }
                        }
                    }
                }
                else{
                    //窗口放不下 40 列大字,退化成一行带空格的普通字,标题至少还在。
                    writeText(max(0, (width - 13) / 2), startY, "C O N S O L E", width,
                              static_cast<BYTE>(TITLE_COLORS[titlePhase % TITLE_COLOR_COUNT] | FOREGROUND_INTENSITY));
                }
                int hintRow = startY + letterH + 2;
                writeText(max(0, (width - 21) / 2), hintRow, "Press ENTER to start", width);
                writeText(max(0, (width - 8) / 2), hintRow + 1, "PYS demo", width);
                writeText(max(0, (width - 6) / 2), hintRow + 2, "Q Quit", width);
            }
            else if(scene == 0){
                bool sidebar = width >= 80;
                const int bottomHudRows = 5;
                //注意两套尺寸:width / height 是终端窗口大小,world.width / world.height 是地图大小。
                //每个地图格占 2 个屏幕列(Fe/Cu/Sn 两个字),所以横向能看到的格子数只有列数的一半。
                const int hotbarRow = sidebar ? height - 1 : height - bottomHudRows - 1;
                int available = width - (sidebar ? 31 : 0);
                int viewW = min(world.width, available / CELL_COLS);
                int viewH = min(world.height, max(1, hotbarRow));
                int cameraX = clamp(x - viewW / 2, 0, world.width - viewW);
                int cameraY = clamp(y - viewH / 2, 0, world.height - viewH);
                //一个 token 固定占 CELL_COLS 列,短符号右补空格。
                auto writeToken = [&](int column, int row, const string& text, int attr){
                    for(int i = 0; i < CELL_COLS; i++)
                        setCell(column + i, row,
                                i < static_cast<int>(text.size()) ? text[i] : ' ', attr);
                };
                //合金炉先画:3x3 格在屏幕上占 6x3 字符,中间的 AF 会被玩家 @ 盖住。
                //炉子所在格没有矿,后面的矿格循环只跳过空格,不会把这块擦掉。
                static const char FURNACE_ART[FURNACE_SIZE][FURNACE_SIZE * CELL_COLS] = {
                    {'+', '-', 'A', 'F', '-', '+'},
                    {'|', ' ', ' ', ' ', ' ', '|'},
                    {'+', '-', '-', '-', '-', '+'},
                };
                for(const Furnace& furnace : world.furnaces){
                    const int left = furnace.x - FURNACE_SIZE / 2;
                    const int top = furnace.y - FURNACE_SIZE / 2;
                    for(int r = 0; r < FURNACE_SIZE; r++){
                        for(int c = 0; c < FURNACE_SIZE * CELL_COLS; c++){
                            const int screenX = (left - cameraX) * CELL_COLS + c;
                            const int screenY = (top + r) - cameraY;
                            if(screenX < 0 || screenX >= viewW * CELL_COLS ||
                               screenY < 0 || screenY >= viewH)
                                continue;
                            setCell(screenX, screenY, FURNACE_ART[r][c], FURNACE_ATTR);
                        }
                    }
                }
                static const char DRONE_BASE_ART[DRONE_BASE_SIZE][DRONE_BASE_SIZE * CELL_COLS] = {
                    {'+', '-', 'D', 'B', '-', '+'},
                    {'|', ' ', ' ', ' ', ' ', '|'},
                    {'+', '-', '-', '-', '-', '+'},
                };
                for(const DroneBase& base : world.droneBases){
                    const int left = base.x - DRONE_BASE_SIZE / 2;
                    const int top = base.y - DRONE_BASE_SIZE / 2;
                    for(int r = 0; r < DRONE_BASE_SIZE; r++){
                        for(int c = 0; c < DRONE_BASE_SIZE * CELL_COLS; c++){
                            const int screenX = (left - cameraX) * CELL_COLS + c;
                            const int screenY = (top + r) - cameraY;
                            if(screenX < 0 || screenX >= viewW * CELL_COLS ||
                               screenY < 0 || screenY >= viewH)
                                continue;
                            setCell(screenX, screenY, DRONE_BASE_ART[r][c], DRONE_BASE_ATTR);
                        }
                    }
                }
                for(int row = 0; row < viewH; row++){
                    for(int cell = 0; cell < viewW; cell++){
                        const int screenX = cell * CELL_COLS;
                        const int mapX = cameraX + cell;
                        const int mapY = cameraY + row;
                        if(mapX == x && mapY == y){
                            writeToken(screenX, row, "@", PLAYER_ATTR);
                            continue;
                        }
                        const uint16_t poolId = world.poolAt(mapX, mapY);
                        if(poolId == 0 || !world.isDiscovered(mapX, mapY))
                            continue;   //未探测的矿格保持空白
                        //颜色跟着矿脉类型走:铁灰、铜橙、锡青灰、石土黄、煤深灰。
                        //挖过但没挖空的格子换成同色系的暗色,一眼能看出这格被啃过。
                        const int kind = static_cast<int>(world.pools[poolId - 1].kind);
                        const BYTE color = world.oreLeftAt(mapX, mapY) == ORE_PER_CELL
                                               ? ORE_COLORS[kind]
                                               : ORE_COLORS_DIM[kind];
                        writeToken(screenX, row, ORE_LABELS[kind], color);
                    }
                }
                //矿机盖在矿格之上、玩家之下:玩家 @ 优先,重叠时不画矿机。
                for(const Rig& rig : world.rigs){
                    if(rig.x == x && rig.y == y)
                        continue;
                    //跑出视口的矿机不画。
                    if(rig.x < cameraX || rig.x >= cameraX + viewW ||
                       rig.y < cameraY || rig.y >= cameraY + viewH)
                        continue;
                    const int screenX = (rig.x - cameraX) * CELL_COLS;
                    const int screenY = rig.y - cameraY;
                    //两字符 token:和矿格一样占 2 列。池子空了画暗红,还在出矿画品红。
                    const bool hasOre = rig.pool != 0 &&
                                        static_cast<size_t>(rig.pool) <= world.pools.size() &&
                                        world.pools[rig.pool - 1].remaining > 0;
                    writeToken(screenX, screenY, "Rg", hasOre ? RIG_ATTR : RIG_ATTR_IDLE);
                }
                //在飞的无人机画在矿机之上、玩家之下;停机的无人机不画。
                for(const DroneBase& base : world.droneBases){
                    for(const Drone& drone : base.drones){
                        if(drone.state == DroneState::idle)
                            continue;
                        const int mapX = static_cast<int>(std::lround(drone.x));
                        const int mapY = static_cast<int>(std::lround(drone.y));
                        if(mapX == x && mapY == y)
                            continue;
                        if(mapX < cameraX || mapX >= cameraX + viewW ||
                           mapY < cameraY || mapY >= cameraY + viewH)
                            continue;
                        const int screenX = (mapX - cameraX) * CELL_COLS;
                        const int screenY = mapY - cameraY;
                        writeToken(screenX, screenY, string(1, drone.glyph ? '+' : 'x'), DRONE_ATTR);
                    }
                }

                const int hudColumn = sidebar ? viewW * CELL_COLS + 1 : 0;
                const int hudTop = sidebar ? 0 : height - bottomHudRows + 1;
                const int hudWidth = width - hudColumn;
                if(sidebar){
                    for(int row = 0; row < height; row++)
                        setCell(hudColumn - 1, row, '|');
                }
                else{
                    for(int column = 0; column < width; column++)
                        setCell(column, hudTop - 1, '-');
                }
                auto hudLine = [&](int row, const string& text, int attr = -1){
                    writeText(hudColumn, hudTop + row, text, hudWidth, attr);
                };

                const string position = "X:" + to_string(x) + " Y:" + to_string(y);
                const uint16_t underPool = world.poolAt(x, y);
                if(underPool != 0 && underPool <= world.pools.size() &&
                   world.isDiscovered(x, y)){
                    const OrePool& pool = world.pools[underPool - 1];
                    const int color = 4LL * pool.remaining < pool.capacity
                                          ? (FOREGROUND_RED | FOREGROUND_INTENSITY) : -1;
                    hudLine(0, "Vein " + ORE_LABELS[static_cast<int>(pool.kind)] +
                               " " + to_string(pool.remaining) + "/" +
                               to_string(pool.capacity), color);
                }
                else{
                    hudLine(0, position);
                }
                hudLine(1, "[Tab] Bag");
                hudLine(2, "[WASD] [E]");
                if(!playNotice.empty())
                    hudLine(3, playNotice, PLAYER_ATTR);

                if(debugOn && sidebar){
                    hudLine(6, "Debug  " + position, PLAYER_ATTR);
                    hudLine(7, "Seed: " + to_string(world.seed));
                    hudLine(8, "Map: " + to_string(world.width) + " x " + to_string(world.height));
                    hudLine(9, "View: " + to_string(viewW) + " x " + to_string(viewH));
                    hudLine(10, "Remaining: " + to_string(world.remainResource));
                    hudLine(11, "Density: " + to_string(world.resourceRate) + "%");
                    hudLine(12, "Pools: " + to_string(world.pools.size()) +
                                "  Rigs: " + to_string(world.rigs.size()));

                    int kindCount[ORE_KIND_COUNT] = {};
                    for(const OrePool& pool : world.pools)
                        kindCount[static_cast<int>(pool.kind)]++;
                    string poolKinds;
                    for(int kind = 0; kind < ORE_KIND_COUNT; kind++){
                        if(kind != 0)
                            poolKinds += " ";
                        poolKinds += ORE_LABELS[kind] + to_string(kindCount[kind]);
                    }
                    hudLine(13, poolKinds);
                    hudLine(14, "F +10k each  T up  Y down");
                }

                //快捷栏横跨窗口底部;地图高度在布局阶段少留一行给它。
                drawHotbar(hotbarRow, width);
                //选中槽位的名称/用途短暂显示在快捷栏正上方。
                if(!hotbarNotice.empty() && hotbarRow > 0){
                    const int textLen = min(static_cast<int>(hotbarNotice.size()), width);
                    const int textX = max(0, (width - textLen) / 2);
                    writeText(textX, hotbarRow - 1, hotbarNotice, textLen, HOTBAR_ATTR);
                }
            }
            else{
                const bool side = width >= 64;
                const int cols = INVENTORY_COLS;
                const int rows = INVENTORY_ROWS;
                const int craftW = side ? max(28, width / 3) : 0;
                const int gridArea = side ? width - craftW - 2 : width;
                const int slotW = clamp(gridArea / cols, 3, 7);
                const int gridW = slotW * cols;
                const int craftX = side ? gridW + 2 : 0;
                const int craftWidth = side ? width - craftX : width;

                writeText(0, 0, craftFocus ? " Items " : "[Items]", 8,
                          craftFocus ? -1 : PLAYER_ATTR);
                if(side)
                    writeText(craftX, 0, craftFocus ? "[Craft]" : " Craft ", craftWidth,
                              craftFocus ? PLAYER_ATTR : -1);

                for(int index = 0; index < cols * rows; index++){
                    const int gridRow = index / cols;
                    const int gridCol = index % cols;
                    const ItemStack& stack = inventory[index];
                    string box;
                    if(slotW >= 4){
                        const string content = stackEmpty(stack)
                                                   ? to_string(index + 1)
                                                   : string(stack.item->label);
                        const int inner = slotW - 2;
                        const string shown = content.substr(0, inner);
                        const int left = max(0, (inner - static_cast<int>(shown.size())) / 2);
                        box = "[";
                        box.append(left, ' ');
                        box += shown;
                        box.append(inner - left - static_cast<int>(shown.size()), ' ');
                        box += "]";
                    }
                    else{
                        box = stackEmpty(stack)
                                  ? "[ ]"
                                  : string("[") + stack.item->label[0] + "]";
                    }
                    writeText(gridCol * slotW, 1 + gridRow, box, slotW,
                              index == inventorySelection ? HOTBAR_ATTR : -1);
                }

                const ItemStack& selectedStack = inventory[inventorySelection];
                string slotInfo = "Slot " + to_string(inventorySelection + 1) + "  ";
                if(stackEmpty(selectedStack))
                    slotInfo += "Empty";
                else
                    slotInfo += string(selectedStack.item->name) + " x" +
                                to_string(selectedStack.count);
                writeText(0, 6, slotInfo, side ? gridW : width);

                if(side){
                    writeText(craftX, 1, "CRAFT", craftWidth);
                    for(int index = 0; index < static_cast<int>(recipes.size()); index++){
                        const Recipe& recipe = recipes[index];
                        const ItemDef& output = itemDefs[recipe.output];
                        string line = (index == craftSelection ? "> " : "  ") +
                                      string(recipe.name) + "  x" +
                                      to_string(inventoryCount(&output));
                        writeText(craftX, 2 + index, line, craftWidth,
                                  index == craftSelection ? PLAYER_ATTR : -1);
                    }
                    const Recipe& selectedRecipe = recipes[craftSelection];
                    const int multiplier = selectedRecipe.output == itemRigSpeedup
                                               ? (1 << speedLevel) : 1;
                    writeText(craftX, 6, "Fe:" + to_string(invIron) +
                                        " Cu:" + to_string(invCopper) +
                                        " Sn:" + to_string(invTin) +
                                        " ST:" + to_string(invStone) +
                                        " C:" + to_string(invCoal), craftWidth);
                    writeText(craftX, 7, "Cost " +
                                        to_string(selectedRecipe.costIron * multiplier) + "Fe " +
                                        to_string(selectedRecipe.costCopper * multiplier) + "Cu " +
                                        to_string(selectedRecipe.costTin * multiplier) + "Sn", craftWidth);
                }

                if(!menuNotice.empty())
                    writeText(0, 8, menuNotice, width, PLAYER_ATTR);
                if(side){
                    writeText(0, 9, craftFocus ? "W/S Select  Enter Craft"
                                               : "WASD Select  1-0 Transfer", width);
                    writeText(0, 10, "Tab Focus  Esc Back", width);
                }
                else{
                    writeText(0, 9, "Resize to 64+ columns for craft", width);
                    writeText(0, 10, "Esc Back", width);
                }

                //TAB 背包界面也始终显示快捷栏;它与 36 格背包分开。
                drawHotbar(height - 1, width);
            }
        }
        present();
        Sleep(30);
    }
    //游戏退出时也关掉合金炉终端,避免留下一个孤儿控制台窗口。
    furnaceTerminalShutdown();
    //两种退出方式共用此路径,只清除当前可见区域,保留终端滚动历史。
    CONSOLE_SCREEN_BUFFER_INFO exitInfo;
    if(GetConsoleScreenBufferInfo(hConsole, &exitInfo)){
        COORD clearSize = {
            static_cast<SHORT>(exitInfo.srWindow.Right - exitInfo.srWindow.Left + 1),
            static_cast<SHORT>(exitInfo.srWindow.Bottom - exitInfo.srWindow.Top + 1)
        };
        vector<CHAR_INFO> clearFrame(static_cast<size_t>(clearSize.X) * clearSize.Y, blank);
        SMALL_RECT target = exitInfo.srWindow;
        WriteConsoleOutputA(hConsole, clearFrame.data(), clearSize, COORD{0, 0}, &target);
        SetConsoleCursorPosition(hConsole, COORD{exitInfo.srWindow.Left, exitInfo.srWindow.Top});
    }
    if(restoreCursor)
        SetConsoleCursorInfo(hConsole, &originalCursor);
    FlushConsoleInputBuffer(hInput);
    SetConsoleMode(hInput, originalInputMode);
    SetConsoleCtrlHandler(HandleConsoleControl, FALSE);
    return exitCode;
}
