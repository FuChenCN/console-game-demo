#include "game/world.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace {
//网格是一维的,行优先。(x, y) 到数组下标的换算只允许出现在这一处。
inline size_t cellIndex(int x, int y, int width){
    return static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
}

struct PoolCandidate{
    int cx;
    int cy;
    int size;
};

//单个矿脉的格数范围。太小会变成一堆孤立点,太大在 512x512 上会互相抢地。
constexpr int POOL_MIN_CELLS = 30;
constexpr int POOL_MAX_CELLS = 159;
//中心被占时向外找空位的最大半径。
constexpr int POOL_CENTER_TRIES = 12;

constexpr int DIR_X[4] = {-1, 1, 0, 0};
constexpr int DIR_Y[4] = {0, 0, -1, 1};
}

void World::init(int w, int h, int rate, uint32_t s){
    if(w <= 0 || h <= 0)
        throw std::invalid_argument("world dimensions must be positive");
    if(static_cast<long long>(w) * h > std::numeric_limits<int>::max() / ORE_PER_CELL)
        throw std::invalid_argument("world is too large for ore counters");
    width = w;
    height = h;
    resourceRate = rate;
    seed = s;
    rng.seed(s);
    relayout();
}

void World::relayout(){
    //重铺从同一序列头开始:改密度不会连带把位置也换一套。
    rng.seed(seed);
    cells.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
    oreLeft.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
    discovered.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
    remainResource = 0;
    pools.clear();
    //旧矿池的 id 会全部重排,矿机不能跨图保留,重铺时一律拆掉。
    rigs.clear();
    furnaces.clear();
    furnaceCells.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
    droneBases.clear();
    droneBaseCells.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0);

    const long long area = static_cast<long long>(width) * static_cast<long long>(height);
    const long long target = area * std::clamp(resourceRate, 0, 100) / 100;
    if(target == 0)
        return;
    //target 数的是格子;remainResource 数的是数据量(每格 100),比较时换算一次。
    const long long targetUnits = target * ORE_PER_CELL;

    //候选顺序和生长顺序都与密度无关,只在铺到实际目标格数时停止。
    //这样提高密度时,低密度图的矿格和池 id 都是同一序列的前缀。
    const int candidateCount = static_cast<int>(std::max(64LL, area / 40));
    std::vector<PoolCandidate> candidates;
    candidates.reserve(static_cast<size_t>(candidateCount));
    std::uniform_int_distribution<int> pickX(0, width - 1);
    std::uniform_int_distribution<int> pickY(0, height - 1);
    std::uniform_int_distribution<int> pickSize(POOL_MIN_CELLS, POOL_MAX_CELLS);
    for(int i = 0; i < candidateCount; i++)
        candidates.push_back(PoolCandidate{pickX(rng), pickY(rng), pickSize(rng)});

    std::uniform_int_distribution<int> pickDir(0, 3);
    for(const PoolCandidate& candidate : candidates){
        if(remainResource >= targetUnits || pools.size() >= std::numeric_limits<uint16_t>::max())
            break;

        //中心被别的池占了就沿方框向外找最近的空格;找不到就跳过这条候选。
        uint32_t seedCell = 0;
        bool placed = false;
        for(int radius = 0; radius <= POOL_CENTER_TRIES && !placed; radius++){
            for(int dy = -radius; dy <= radius && !placed; dy++){
                for(int dx = -radius; dx <= radius && !placed; dx++){
                    if(std::abs(dx) != radius && std::abs(dy) != radius)
                        continue;
                    int px = candidate.cx + dx;
                    int py = candidate.cy + dy;
                    if(px < 0 || py < 0 || px >= width || py >= height)
                        continue;
                    const size_t idx = cellIndex(px, py, width);
                    if(cells[idx] == 0){
                        seedCell = static_cast<uint32_t>(idx);
                        placed = true;
                    }
                }
            }
        }
        if(!placed)
            continue;
        //id 是 1 基的,cells 里 0 专门留给空格。
        const uint16_t id = static_cast<uint16_t>(pools.size() + 1);

        OrePool pool;
        pool.id = id;
        //类型按 id 均分,密度变化时前缀池的类型不变。
        pool.kind = static_cast<OreKind>((id - 1) % ORE_KIND_COUNT);
        pool.cx = static_cast<int>(seedCell % static_cast<uint32_t>(width));
        pool.cy = static_cast<int>(seedCell / static_cast<uint32_t>(width));
        pool.capacity = 0;
        pool.remaining = 0;
        pool.nextRegrowAt = 0;

        cells[seedCell] = id;
        oreLeft[seedCell] = ORE_PER_CELL;
        pool.cells.push_back(seedCell);
        remainResource += ORE_PER_CELL;

        //随机游走长团块:每次从已有格子里挑一格,往随机方向扩一格。
        int fails = 0;
        while(static_cast<int>(pool.cells.size()) < candidate.size &&
              remainResource < targetUnits &&
              fails < candidate.size * 4){
            std::uniform_int_distribution<size_t> pickCell(0, pool.cells.size() - 1);
            const uint32_t base = pool.cells[pickCell(rng)];
            const int bx = static_cast<int>(base % static_cast<uint32_t>(width));
            const int by = static_cast<int>(base / static_cast<uint32_t>(width));
            const int dir = pickDir(rng);
            const int nx = bx + DIR_X[dir];
            const int ny = by + DIR_Y[dir];
            if(nx < 0 || ny < 0 || nx >= width || ny >= height){
                fails++;
                continue;
            }
            const size_t ni = cellIndex(nx, ny, width);
            if(cells[ni] != 0){
                fails++;
                continue;
            }
            cells[ni] = id;
            oreLeft[ni] = ORE_PER_CELL;
            pool.cells.push_back(static_cast<uint32_t>(ni));
            remainResource += ORE_PER_CELL;
            fails = 0;
        }
        pool.capacity = static_cast<int>(pool.cells.size()) * ORE_PER_CELL;
        pool.remaining = pool.capacity;
        pools.push_back(std::move(pool));
    }

    //高密度下随机游走会被已占格切碎、长不满。把剩下的空格并给相邻的池,
    //这样 rate=100 仍然铺满整张图,密度语义和旧实现一致。
    if(remainResource < targetUnits){
        bool changed = true;
        bool reached = false;
        while(remainResource < targetUnits && changed && !reached){
            changed = false;
            for(int row = 0; row < height && !reached; row++){
                for(int column = 0; column < width; column++){
                    //补到目标就停,不能任由同一趟扫描靠连锁反应铺满全图。
                    if(remainResource >= targetUnits){
                        reached = true;
                        break;
                    }
                    const size_t idx = cellIndex(column, row, width);
                    if(cells[idx] != 0)
                        continue;
                    uint16_t id = 0;
                    if(column > 0 && cells[idx - 1] != 0)
                        id = cells[idx - 1];
                    else if(column + 1 < width && cells[idx + 1] != 0)
                        id = cells[idx + 1];
                    else if(row > 0 && cells[idx - width] != 0)
                        id = cells[idx - width];
                    else if(row + 1 < height && cells[idx + width] != 0)
                        id = cells[idx + width];
                    if(id == 0)
                        continue;
                    cells[idx] = id;
                    oreLeft[idx] = ORE_PER_CELL;
                    OrePool& pool = pools[id - 1];
                    pool.cells.push_back(static_cast<uint32_t>(idx));
                    pool.capacity += ORE_PER_CELL;
                    pool.remaining += ORE_PER_CELL;
                    remainResource += ORE_PER_CELL;
                    changed = true;
                }
            }
        }
    }
}

bool World::inBounds(int x, int y) const{
    return x >= 0 && x < width && y >= 0 && y < height;
}

bool World::hasResource(int x, int y) const{
    if(!inBounds(x, y))
        return false;
    return cells[cellIndex(x, y, width)] != 0;
}

uint16_t World::poolAt(int x, int y) const{
    if(!inBounds(x, y))
        return 0;
    return cells[cellIndex(x, y, width)];
}

int World::oreLeftAt(int x, int y) const{
    if(!inBounds(x, y))
        return 0;
    return static_cast<int>(oreLeft[cellIndex(x, y, width)]);
}

bool World::oreKindAt(int x, int y, OreKind& kind) const{
    if(!inBounds(x, y))
        return false;
    const uint16_t id = cells[cellIndex(x, y, width)];
    if(id == 0)
        return false;
    kind = pools[id - 1].kind;
    return true;
}

bool World::isDiscovered(int x, int y) const{
    if(!inBounds(x, y))
        return false;
    return discovered[cellIndex(x, y, width)] != 0;
}

int World::scanAll(int x, int y, int radius){
    if(radius < 0 || !inBounds(x, y))
        return 0;

    int revealed = 0;
    const int radiusSquared = radius * radius;
    for(int row = std::max(0, y - radius);
        row <= std::min(height - 1, y + radius); row++){
        const int dy = row - y;
        for(int col = std::max(0, x - radius);
            col <= std::min(width - 1, x + radius); col++){
            const int dx = col - x;
            if(dx * dx + dy * dy > radiusSquared)
                continue;
            const size_t idx = cellIndex(col, row, width);
            if(cells[idx] == 0 || discovered[idx] != 0)
                continue;
            discovered[idx] = 1;
            if(oreLeft[idx] > 0)
                revealed++;
        }
    }
    return revealed;
}

bool World::collectAt(int x, int y){
    if(!hasResource(x, y))
        return false;
    const size_t idx = cellIndex(x, y, width);
    const uint16_t id = cells[idx];
    oreLeft[idx]--;
    pools[id - 1].remaining--;
    remainResource--;
    if(oreLeft[idx] == 0)
        cells[idx] = 0;   //数据挖空了这格才消失
    return true;
}

int World::updatePools(unsigned long long now){
    int grown = 0;
    for(OrePool& pool : pools){
        if(pool.nextRegrowAt == 0){
            //第一次被驱动时才开始计时,World 自己不需要知道"开局时刻"。
            pool.nextRegrowAt = now + ORE_REGROW_MS;
            continue;
        }
        if(now < pool.nextRegrowAt)
            continue;
        //不追补:错过的份额不排成一串,下次仍然从当前时刻重新计 5 分钟。
        pool.nextRegrowAt = now + ORE_REGROW_MS;
        if(pool.remaining >= pool.capacity)
            continue;
        for(const uint32_t idx : pool.cells){
            if(oreLeft[idx] == 0 && furnaceCells[idx] == 0 && droneBaseCells[idx] == 0){
                cells[idx] = pool.id;
                oreLeft[idx] = ORE_PER_CELL;
                pool.remaining += ORE_PER_CELL;
                remainResource += ORE_PER_CELL;
                pool.regrowthVersion++;
                grown++;
                break;
            }
        }
    }
    return grown;
}

bool World::placeRig(int x, int y, unsigned long long now, int stepMs){
    if(!inBounds(x, y) || stepMs <= 0)
        return false;
    const size_t idx = cellIndex(x, y, width);
    const uint16_t id = cells[idx];
    if(id == 0)
        return false;
    for(const Rig& rig : rigs){
        if(rig.x == x && rig.y == y)
            return false;
    }
    //矿机只占这一格,不采地基:数据留在池里,落地后按正常节奏从脚下开始挖。
    rigs.push_back(Rig{x, y, id, now + static_cast<unsigned long long>(stepMs),
                       static_cast<uint32_t>(idx), pools[id - 1].regrowthVersion});
    return true;
}

int World::placeFurnace(int cx, int cy){
    const int half = FURNACE_SIZE / 2;
    if(cx - half < 0 || cy - half < 0 ||
       cx + half >= width || cy + half >= height)
        return 0;
    if(furnaces.size() >= 65534)
        return 0;

    //占位必须是无矿空地,也不能压住矿机或另一台炉子。
    for(int dy = -half; dy <= half; dy++){
        for(int dx = -half; dx <= half; dx++){
            const int px = cx + dx;
            const int py = cy + dy;
            const size_t idx = cellIndex(px, py, width);
            if(cells[idx] != 0 || furnaceCells[idx] != 0 || droneBaseCells[idx] != 0)
                return 0;
            for(const Rig& rig : rigs){
                if(rig.x == px && rig.y == py)
                    return 0;
            }
        }
    }

    const int id = static_cast<int>(furnaces.size()) + 1;
    for(int dy = -half; dy <= half; dy++)
        for(int dx = -half; dx <= half; dx++)
            furnaceCells[cellIndex(cx + dx, cy + dy, width)] = static_cast<uint16_t>(id);
    furnaces.push_back(Furnace{id, cx, cy, ALLOY_RECIPE_ALL, 0, 0, 0, false});
    return id;
}

Furnace* World::furnaceAt(int x, int y){
    if(!inBounds(x, y))
        return nullptr;
    const uint16_t id = furnaceCells[cellIndex(x, y, width)];
    if(id == 0 || id > furnaces.size())
        return nullptr;
    Furnace& furnace = furnaces[id - 1];
    return furnace.id == id ? &furnace : nullptr;
}

const Furnace* World::furnaceAt(int x, int y) const{
    return const_cast<World*>(this)->furnaceAt(x, y);
}

int World::placeDroneBase(int cx, int cy){
    const int half = DRONE_BASE_SIZE / 2;
    if(cx - half < 0 || cy - half < 0 ||
       cx + half >= width || cy + half >= height)
        return 0;
    if(droneBases.size() >= 65534)
        return 0;

    for(int dy = -half; dy <= half; dy++){
        for(int dx = -half; dx <= half; dx++){
            const int px = cx + dx;
            const int py = cy + dy;
            const size_t idx = cellIndex(px, py, width);
            if(cells[idx] != 0 || furnaceCells[idx] != 0 || droneBaseCells[idx] != 0)
                return 0;
            for(const Rig& rig : rigs){
                if(rig.x == px && rig.y == py)
                    return 0;
            }
        }
    }

    const int id = static_cast<int>(droneBases.size()) + 1;
    for(int dy = -half; dy <= half; dy++)
        for(int dx = -half; dx <= half; dx++)
            droneBaseCells[cellIndex(cx + dx, cy + dy, width)] = static_cast<uint16_t>(id);

    DroneBase base;
    base.id = id;
    base.x = cx;
    base.y = cy;
    base.drones.reserve(DRONE_BASE_CAPACITY);
    for(int i = 0; i < DRONE_BASE_CAPACITY; i++)
        base.drones.push_back(Drone{i + 1, static_cast<float>(cx), static_cast<float>(cy)});
    droneBases.push_back(base);
    return id;
}

DroneBase* World::droneBaseAt(int x, int y){
    if(!inBounds(x, y))
        return nullptr;
    const uint16_t id = droneBaseCells[cellIndex(x, y, width)];
    if(id == 0 || id > droneBases.size())
        return nullptr;
    DroneBase& base = droneBases[id - 1];
    return base.id == id ? &base : nullptr;
}

const DroneBase* World::droneBaseAt(int x, int y) const{
    return const_cast<World*>(this)->droneBaseAt(x, y);
}

OreYield World::advanceRigs(unsigned long long now, int stepMs){
    OreYield collected;
    for(Rig& rig : rigs){
        if(now < rig.nextAt)
            continue;
        //和旧机器人一样按当前时间重新排,卡顿掉的份额不追补。
        rig.nextAt = now + static_cast<unsigned long long>(stepMs);
        if(rig.pool == 0 || rig.pool > pools.size())
            continue;
        OrePool& pool = pools[rig.pool - 1];
        if(pool.remaining <= 0)
            continue;

        //目标挖空或矿池回填后才重找,因为回填可能恢复更近的矿格。
        if(cells[rig.targetCell] != pool.id || rig.targetVersion != pool.regrowthVersion){
            int bestDistance = std::numeric_limits<int>::max();
            for(const uint32_t idx : pool.cells){
                if(cells[idx] != pool.id)
                    continue;
                const int cx = static_cast<int>(idx % static_cast<uint32_t>(width));
                const int cy = static_cast<int>(idx / static_cast<uint32_t>(width));
                const int distance = std::abs(cx - rig.x) + std::abs(cy - rig.y);
                if(distance < bestDistance){
                    bestDistance = distance;
                    rig.targetCell = idx;
                }
            }
            if(bestDistance == std::numeric_limits<int>::max())
                continue;
            rig.targetVersion = pool.regrowthVersion;
        }
        oreLeft[rig.targetCell]--;
        pool.remaining--;
        remainResource--;
        if(oreLeft[rig.targetCell] == 0)
            cells[rig.targetCell] = 0;
        collected.add(pool.kind);
    }
    return collected;
}
