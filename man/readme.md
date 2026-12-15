# 编译与操作

本工程用 C++17 和 CMake 3.16 及以上编译。在仓库根目录执行下面的命令。算法原理见 [triangulation.md](triangulation.md)。

## 编译

一次编译同时包含两套定位算法，运行时由配置文件里的 `stations` 选择：

```bash
cmake -S . -B build
cmake --build build
```

生成两个程序：

| 程序 | 作用 |
|---|---|
| `build/sbl_position_demo` | 读配置中的算法和误差，从 MQTT 取基站与斜距并解算 |
| `build/sbl_range_check` | 用基站和已知流动站核对三条斜距 |

只重编其中一个：

```bash
cmake --build build --target sbl_position_demo
cmake --build build --target sbl_range_check
```

## 切换算法

在 `config/triangulation.conf` 里改 `stations`，不用重新编译。

| `stations` | 算法 | 配置里还需要 | MQTT 提供 |
|---|---|---|---|
| `3` | 三站斜距三角定位 | `height_select` | 三座在线且编号已确认的有效站的坐标和斜距 |
| `2` | 双站斜距加已知高度 | `side_select` | 两座有效已完成站的坐标和斜距，以及发射信标的 z |

`height_select` 取 `higher` 或 `lower`。`side_select` 取 `left` 或 `right`，`left` 是水平面内沿 A→B 的左侧。另一种算法用到的配置项可以留在文件里，程序只读取当前 `stations` 需要的项。基站坐标和斜距不写在配置里，见 [mqtt_sbl_position.md](mqtt_sbl_position.md)。

## 运行定位

先让评估程序把各设备的 `xBoxRtkMeasurement` 发到本机 `127.0.0.1:1883` 的 `incoming/data/xbox/{SN}`，再在仓库根目录执行。省略路径时使用 `config/triangulation.conf`：

```bash
./build/sbl_position_demo
./build/sbl_position_demo config/triangulation.conf
```

程序启动后在本机打开坐标系页面，浏览器访问 `http://127.0.0.1:18080`。这个端口被占用时会改用后面的空闲端口，终端里的 `web:` 一行是实际地址。也可以用环境变量 `WEB_PORT` 指定起始端口。页面中间画出基站、机器人和每一条收到的斜距，斜距旁标出米数。左侧是连接、评估、水声声速、声速标定、各站斜距和时间差、连杆、定位结果和站号应答的最新状态。程序启动后默认是定位模式，接收各设备测量并发布定位结果。一座站同时有水面位置、姿态和载体杆臂时，用杆臂算出水下站址并显示；只有水下位置时直接用这个位置。按下声速标定才进入标定。`CAL_STEP3` 角色清单里的每一台都回 `result` 0 之后才回到定位模式。业务身份是短名 `nodeId`，话题仍用 `xbox-` 加这个短名。标定步骤见 [underwater_sound_calibrate.md](underwater_sound_calibrate.md)。连接卡片上的「开始采集」再按一次变成「停止采集」。采集期间，每条收到的设备报文按短名 `nodeId` 分目录写入本次采集文件夹，`tx-` 和定位结果写入同一次采集里的 `robot/`。页面「采集状态」下面写出这次的文件夹名称和绝对路径。文件名带保存时刻，精确到毫秒。拖动画面旋转，滚轮缩放。

程序启动时在 `/home/neptune-lindx/src/C/sbl_position/log/` 新建一个日志文件，文件名带启动时刻，形如 `YYYYMMDD_HHMMSS_mmm.log`。终端上的标准输出和标准错误按原样写入这个文件。进程退出时关闭它。下一次启动另建一个文件。

程序连上 Broker 后一直等待报文。基站站号见 [base_id.md](base_id.md)。三站按站号升序选择首个有解的有效组合。双站每条报文在已完成的站里取 Y 坐标之差绝对值最大的两座有效站，站号较小的作为 A。有效站不足，或所需站号还没确认时，不发定位结果。可以解算时，用其中的斜距和高度解算一次，在终端打印，并按 `sbl.position.v1` 发到主题 `sbl/position`。地址可用环境变量 `MQTT_HOST`、`MQTT_PORT` 修改。字段见 [mqtt_sbl_position.md](mqtt_sbl_position.md)。

`stations 3` 时按 `height_select` 输出一个位置，并单独打出解出的 `height`。`stations 2` 时流动站高度用机器人测量里的 `knownHeightMm`，先打出这个 `height`，再按 `side_select` 输出基线一侧的一个位置。

两种模式都要配置误差界限，单位米：

| 配置项 | 含义 |
|---|---|
| `slant_range_error` | 每条斜距的误差。极限法里是界限，协方差里是 1σ |
| `base_error_x`、`base_error_y`、`base_error_z` | 每个基站对应坐标分量的误差，两种评估共用 |

程序同时输出两种结果。`max_error_x/y/z` 是端点组合后最大值与最小值之差的绝对值。`sigma_x/y/z` 是标称位置处线性化协方差的 1σ。三站输出 x、y、z。双站只输出 x、y。计算思想见 [triangulation.md](triangulation.md) 的「定位误差评估」。

配置打不开、缺项或数值无法解析时退出码为 2。Broker 还没起来，或收发中途断开时，每 2 秒重试，不退出。单条报文无法解算时打印错误并继续等待下一条。

## 运行斜距核对

`sbl_range_check` 从配置文件读取三个基站、已知流动站和三条已知斜距，算出几何斜距后再比较。坐标和斜距的单位都是米。省略路径时使用 `config/range_check.conf`。

```bash
./build/sbl_range_check
./build/sbl_range_check config/range_check.conf
```

| 配置项 | 含义 |
|---|---|
| `base_a`、`base_b`、`base_c` | 三个基站坐标 |
| `rover` | 已知流动站坐标 |
| `slant_range_a`、`slant_range_b`、`slant_range_c` | 三条已知斜距 |
| `tolerance` | 允许的最大偏差，米。省略时为 `0.001` |

样例配置中流动站是 (3, 4, 5)，三条已知斜距是 `sqrt(50)`、`9`、`sqrt(29)`，结果应为通过。三条偏差都不超过容差时退出码为 0，否则为 1。配置打不开、缺项或数值无法解析时退出码为 2。帮助信息：

```bash
./build/sbl_range_check --help
```
