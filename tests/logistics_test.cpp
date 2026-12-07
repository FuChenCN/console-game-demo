//无人机物流测试:基地/炉子在范围内时从玩家背包取 3Cu+1Sn 送入炉子输入缓冲。
#include "game/logistics.h"
#include "game/world.h"

#include <cstdio>

static int failures = 0;
static void check(const char* what, bool ok){
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    if(!ok) failures++;
}

static void run(World& w, int playerX, int playerY, int& cu, int& tin, int frames){
    for(int i = 0; i < frames; i++)
        updateDroneLogistics(w, playerX, playerY, cu, tin, 0.05f);
}

int main(){
    printf("=== drone input delivery ===\n");
    {
        World w;
        w.init(64, 32, 0, 1u);
        check("base placed", w.placeDroneBase(10, 10) == 1);
        check("base stores eight drones", w.droneBases[0].drones.size() == DRONE_BASE_CAPACITY);
        check("furnace placed", w.placeFurnace(15, 10) == 1);
        w.furnaces[0].requestInput = true;

        int copper = 3;
        int tin = 1;
        run(w, 10, 10, copper, tin, 300);
        check("player paid 3 Cu", copper == 0);
        check("player paid 1 Sn", tin == 0);
        check("furnace received 3 Cu", w.furnaces[0].inputCopper == 3);
        check("furnace received 1 Sn", w.furnaces[0].inputTin == 1);
        check("drone returned to idle", w.droneBases[0].drones[0].state == DroneState::idle);
    }

    printf("\n=== request switch and range ===\n");
    {
        World off;
        off.init(64, 32, 0, 2u);
        off.placeDroneBase(10, 10);
        off.placeFurnace(20, 10);
        int copper = 3;
        int tin = 1;
        run(off, 10, 10, copper, tin, 100);
        check("request off does not move anything",
              copper == 3 && tin == 1 && off.furnaces[0].inputCopper == 0);

        World far;
        far.init(96, 32, 0, 3u);
        far.placeDroneBase(10, 10);
        far.placeFurnace(50, 10);   // x 方向 40 格 > DRONE_RANGE
        far.furnaces[0].requestInput = true;
        copper = 3;
        tin = 1;
        run(far, 10, 10, copper, tin, 100);
        check("furnace outside the 32-cell square is not served",
              copper == 3 && tin == 1 && far.furnaces[0].inputCopper == 0);
    }

    printf("\n=== drone returns to its base ===\n");
    {
        World w;
        w.init(32, 16, 0, 4u);
        w.placeDroneBase(8, 8);
        w.placeFurnace(13, 8);
        w.furnaces[0].requestInput = true;
        int copper = 3;
        int tin = 1;
        for(int i = 0; i < 300 && w.furnaces[0].inputCopper == 0; i++)
            updateDroneLogistics(w, 8, 8, copper, tin, 0.05f);
        check("delivery completed", w.furnaces[0].inputCopper == 3 && w.furnaces[0].inputTin == 1);
        check("drone is on the return leg", w.droneBases[0].drones[0].state == DroneState::toBase);
        for(int i = 0; i < 300; i++)
            updateDroneLogistics(w, 8, 8, copper, tin, 0.05f);
        check("drone parks at the base", w.droneBases[0].drones[0].state == DroneState::idle);
        check("drone position is back at the base",
              w.droneBases[0].drones[0].x == 8.0f && w.droneBases[0].drones[0].y == 8.0f);
    }

    printf("\n=== dispatch skips a busy base ===\n");
    {
        World w;
        w.init(64, 32, 0, 5u);
        w.placeDroneBase(10, 10);
        w.placeDroneBase(15, 10);
        w.placeFurnace(20, 10);
        w.furnaces.front().requestInput = true;
        for(Drone& drone : w.droneBases.front().drones){
            drone.state = DroneState::toBase;
            drone.y += 5;
        }

        int copper = 3;
        int tin = 1;
        run(w, 15, 10, copper, tin, 1);
        const Drone& assigned = w.droneBases.back().drones.front();
        check("second base dispatches its idle drone",
              assigned.state == DroneState::toPickup && assigned.targetFurnace == w.furnaces.front().id);
    }

    printf("\nfailed checks: %d\n", failures);
    return failures == 0 ? 0 : 1;
}
