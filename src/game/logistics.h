#ifndef PYS_GAME_LOGISTICS_H
#define PYS_GAME_LOGISTICS_H

struct World;

//推进无人机物流:炉子 requestInput 打开时,基地派无人机从玩家背包取 3Cu+1Sn,
//送到炉子的输入缓冲。deltaSeconds 由主循环给出。返回这一帧是否有无人机/输入变化。
bool updateDroneLogistics(World& world, int playerX, int playerY,
                          int& inventoryCopper, int& inventoryTin,
                          float deltaSeconds);

#endif
