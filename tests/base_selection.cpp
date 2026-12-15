#include "sbl/base_id.hpp"

#include <cmath>
#include <iostream>
#include <limits>

using namespace sbl;

LayoutReceiver station(int id, Vec3 position, double range) {
    LayoutReceiver r;
    r.receiver_id = "rx-" + std::to_string(id);
    r.base_id = id;
    r.has_base_id = r.has_position = r.has_range = true;
    r.position = position;
    r.range = range;
    return r;
}

#define CHECK(test) do { if (!(test)) { std::cerr << __LINE__ << " failed: " #test << '\n'; return 1; } } while (false)

int main(int argc, char** argv) {
    CHECK(argc == 2);
    BaseRegistry registry(argv[1]);
    std::string error;
    CHECK(registry.load(error));
    SolveRequest request;
    request.triangulation.set_height_select(triangulation::HeightSelect::Lower);
    UsedBaseIds used;
    const auto select = [&](const std::vector<LayoutReceiver>& rows) {
        return apply_confirmed_bases(registry, rows, request, used, error);
    };
    const auto ids = [&](int a, int b, int c) {
        return used.id[0] == a && used.id[1] == b && used.id[2] == c && used.id[3] == 0;
    };

    // 现场第 112 拍，3 号已离线。
    const auto a = station(1, {42.000182, -14.999874, 12.999916}, 21.914);
    const auto b = station(2, {32.000041, -12.000335, 13.000027}, 17.033);
    const auto d = station(4, {32.000229, 14.999786, 13.000143}, 41.404);
    auto c = station(3, d.position, d.range);
    CHECK(select({d, c, b, a}) && ids(1, 2, 3));
    c.state_stale = true;
    CHECK(select({d, c, b, a}) && ids(1, 2, 4));
    const auto result = solve_request(request);
    CHECK(result.solution_count == 1);
    const auto p = result.solutions[0];
    std::cout << p.x << ' ' << p.y << ' ' << p.z << '\n';
    CHECK(std::abs(p.x - 24.084) < .001 && std::abs(p.y + 24.874) < .001 && std::abs(p.z - 5.143) < .001);

    c.state_stale = false;
    c.base_id = 9;
    CHECK(select({a,b,c,d}) && ids(1,2,4));
    c.base_id = 3;
    c.has_base_id = false;
    CHECK(select({a,b,c,d}) && ids(1,2,4));
    c.has_base_id = true;
    c.has_position = false;
    CHECK(select({a,b,c,d}) && ids(1,2,4));
    c.has_position = true;
    for (double range : {0., -1., std::numeric_limits<double>::infinity(), 0.01}) {
        c.range = range;
        CHECK(select({a,b,c,d}) && ids(1,2,4));
    }
    CHECK(select({a,b,c}) && solve_request(request).status == Status::NoSolution);
    CHECK(!select({a,b,station(5,d.position,d.range)}) && ids(0,0,0));
    const auto x = station(2,{1,1,1},5);
    const auto y = station(3,{2,1,1},5);
    const auto z = station(4,{3,1,1},5);
    const auto w = station(6,{1,4,1},5);
    CHECK(!select({x,y,z}));
    CHECK(select({z,w,x,y}) && ids(2,3,6));
    request.stations = StationCount::Two;
    CHECK(select({z,w,x,y}) && ids(2,6,0));
}
