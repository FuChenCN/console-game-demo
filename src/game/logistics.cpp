#include "game/logistics.h"

#include "game/world.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float PHASE_SECONDS = DRONE_PHASE_MS / 1000.0f;   //0.15s,一个 x 或 + 字形
constexpr int BATCH_COPPER = 3;
constexpr int BATCH_TIN = 1;

bool inRange(const DroneBase& base, int x, int y){
    return std::max(std::abs(base.x - x), std::abs(base.y - y)) <= DRONE_RANGE;
}

int cellOf(float value){
    return static_cast<int>(std::lround(value));
}

bool atCell(const Drone& drone, int x, int y){
    return cellOf(drone.x) == x && cellOf(drone.y) == y;
}

void resetMotion(Drone& drone){
    drone.glyph = 0;
    drone.phaseClock = 0;
}

void sendHome(Drone& drone){
    //保留 targetFurnace 直到真正回到基地:返航期间不再给同一炉子派第二架。
    drone.state = DroneState::toBase;
    resetMotion(drone);
}

void parkAtBase(Drone& drone, const DroneBase& base){
    drone.state = DroneState::idle;
    drone.x = static_cast<float>(base.x);
    drone.y = static_cast<float>(base.y);
    drone.cargoCopper = 0;
    drone.cargoTin = 0;
    drone.targetFurnace = 0;
    resetMotion(drone);
}

//逐格前进:先走差距大的轴,再走另一轴。坐标始终是整数。
void stepToward(Drone& drone, int targetX, int targetY){
    int x = cellOf(drone.x);
    int y = cellOf(drone.y);
    const int dx = targetX - x;
    const int dy = targetY - y;
    if(dx == 0 && dy == 0)
        return;
    if(std::abs(dx) >= std::abs(dy))
        x += (dx > 0 ? 1 : -1);
    else
        y += (dy > 0 ? 1 : -1);
    drone.x = static_cast<float>(x);
    drone.y = static_cast<float>(y);
}

//每 0.15s 切一次 x / + 并前进一格:每渲染一次字形走一占位符。
bool phaseReady(Drone& drone, float dt){
    drone.phaseClock += dt;
    bool ready = false;
    while(drone.phaseClock >= PHASE_SECONDS){
        drone.phaseClock -= PHASE_SECONDS;
        drone.glyph ^= 1;
        ready = true;
    }
    return ready;
}

} // namespace

bool updateDroneLogistics(World& world, int playerX, int playerY,
                          int& inventoryCopper, int& inventoryTin,
                          float deltaSeconds){
    const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);
    bool changed = false;

    //1. 推进已经在飞的无人机。
    for(DroneBase& base : world.droneBases){
        for(Drone& drone : base.drones){
            if(drone.state == DroneState::idle){
                drone.x = static_cast<float>(base.x);
                drone.y = static_cast<float>(base.y);
                continue;
            }
            changed = true;
            const bool stepReady = phaseReady(drone, dt);

            if(drone.state == DroneState::toPickup){
                if(!inRange(base, playerX, playerY)){
                    sendHome(drone);
                    continue;
                }
                if(!atCell(drone, playerX, playerY)){
                    if(!stepReady)
                        continue;
                    stepToward(drone, playerX, playerY);
                    if(!atCell(drone, playerX, playerY))
                        continue;
                }
                if(inventoryCopper >= BATCH_COPPER && inventoryTin >= BATCH_TIN){
                    inventoryCopper -= BATCH_COPPER;
                    inventoryTin -= BATCH_TIN;
                    drone.cargoCopper = BATCH_COPPER;
                    drone.cargoTin = BATCH_TIN;
                    drone.state = DroneState::toDrop;
                    resetMotion(drone);
                }
                else{
                    sendHome(drone);
                }
                continue;
            }

            if(drone.state == DroneState::toBase){
                if(atCell(drone, base.x, base.y)){
                    parkAtBase(drone, base);
                    continue;
                }
                if(stepReady)
                    stepToward(drone, base.x, base.y);
                if(atCell(drone, base.x, base.y))
                    parkAtBase(drone, base);
                continue;
            }

            //toDrop:找到目标炉子;炉子没了/出范围就把货退回玩家背包。
            Furnace* furnace = nullptr;
            for(Furnace& candidate : world.furnaces){
                if(candidate.id == drone.targetFurnace){
                    furnace = &candidate;
                    break;
                }
            }
            if(furnace == nullptr || !inRange(base, furnace->x, furnace->y)){
                inventoryCopper += drone.cargoCopper;
                inventoryTin += drone.cargoTin;
                drone.cargoCopper = 0;
                drone.cargoTin = 0;
                sendHome(drone);
                continue;
            }
            if(!atCell(drone, furnace->x, furnace->y)){
                if(!stepReady)
                    continue;
                stepToward(drone, furnace->x, furnace->y);
                if(!atCell(drone, furnace->x, furnace->y))
                    continue;
            }

            const int roomCopper = std::max(0, ALLOY_INPUT_CAP - furnace->inputCopper);
            const int roomTin = std::max(0, ALLOY_INPUT_CAP - furnace->inputTin);
            const int addCopper = std::min(drone.cargoCopper, roomCopper);
            const int addTin = std::min(drone.cargoTin, roomTin);
            furnace->inputCopper += addCopper;
            furnace->inputTin += addTin;
            inventoryCopper += drone.cargoCopper - addCopper;
            inventoryTin += drone.cargoTin - addTin;
            drone.cargoCopper = 0;
            drone.cargoTin = 0;
            sendHome(drone);
        }
    }

    //2. 给开了请求的炉子派一架空闲无人机。
    for(Furnace& furnace : world.furnaces){
        if(!furnace.requestInput)
            continue;
        if(furnace.inputCopper + BATCH_COPPER > ALLOY_INPUT_CAP ||
           furnace.inputTin + BATCH_TIN > ALLOY_INPUT_CAP)
            continue;
        if(inventoryCopper < BATCH_COPPER || inventoryTin < BATCH_TIN)
            continue;

        bool alreadyAssigned = false;
        for(const DroneBase& base : world.droneBases){
            for(const Drone& drone : base.drones){
                if(drone.state != DroneState::idle && drone.targetFurnace == furnace.id){
                    alreadyAssigned = true;
                    break;
                }
            }
            if(alreadyAssigned)
                break;
        }
        if(alreadyAssigned)
            continue;

        for(DroneBase& base : world.droneBases){
            if(!inRange(base, playerX, playerY) || !inRange(base, furnace.x, furnace.y))
                continue;
            const auto drone = std::find_if(base.drones.begin(), base.drones.end(),
                                            [](const Drone& candidate){
                                                return candidate.state == DroneState::idle;
                                            });
            if(drone == base.drones.end())
                continue;
            drone->state = DroneState::toPickup;
            drone->targetFurnace = furnace.id;
            resetMotion(*drone);
            changed = true;
            break;
        }
    }
    return changed;
}
