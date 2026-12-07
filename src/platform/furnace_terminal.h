#ifndef PYS_PLATFORM_FURNACE_TERMINAL_H
#define PYS_PLATFORM_FURNACE_TERMINAL_H

#include <cstdint>

//合金炉的独立控制台窗口。窗口只显示机器信息/配方白名单/输入输出,不参与世界模拟。
//配方白名单和"请求输入"开关由窗口和游戏进程通过共享内存双向同步。
bool furnaceTerminalLaunch(int furnaceId, int x, int y, uint8_t recipeMask, bool requestInput);
//返回窗口是否仍打开;打开/刚关闭时都会带出当前的配方白名单与请求开关。
bool furnaceTerminalPoll(int& furnaceId, uint8_t& recipeMask, bool& requestInput);
//把炉内输入/输出缓冲推给已打开的终端;没有窗口时忽略。
void furnaceTerminalPublishState(int bronze, int copper, int tin);
int furnaceTerminalFurnaceId();
bool furnaceTerminalFocus();
void furnaceTerminalShutdown();

//子进程入口:main() 识别 --af-terminal <mapping> 后调用。
int furnaceTerminalRun(const char* mappingName);

#endif
