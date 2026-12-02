# 定位程序的 MQTT

`sbl_position_demo` 订阅各设备的 `incoming/data/xbox/{SN}`，把同一拍测量收成一轮，解算后把定位结果发到 `sbl/position`。杆臂算出的水下端仍发到 `sbl/rod/position`。站号和声速标定走下行命令，见 [base_id.md](base_id.md) 和 [underwater_sound_calibrate.md](underwater_sound_calibrate.md)。

坐标与评估程序一致：**+X 右舷、+Y 船艏、+Z 向上**，单位米。

上行信封是 `{time, group, data}`。`time` 只作记录，不参与杆臂或声速。未知 `group` 忽略。字段用 lowerCamelCase。

## 连接

| 项 | 值 |
| --- | --- |
| 地址 | `127.0.0.1:1883`，可用 `MQTT_HOST`、`MQTT_PORT` 修改 |
| 协议 | MQTT 3.1.1，无 TLS、无用户名密码 |
| 客户端 ID | `sbl-position` |
| Clean session | true |
| Keepalive | 60 s |
| 订阅 | `incoming/data/xbox/+`，QoS 1 |
| 发布 | `sbl/position`、`sbl/rod/position` 为 QoS 0。`incoming/command/xbox/{SN}` 上的 `SET_BASE_ID`，以及 `incoming/command/xbox/all` 上的 `CAL_STEP1`、`CAL_STEP2`、`CAL_STEP3` 为 QoS 1。都不保留 |
| 行为 | Broker 未就绪或收发中途断开时，每 2 秒重试，直到重新连上并完成订阅。连上后一直收。一轮设备报文到齐后解算一条。进程不因断线退出 |

每台设备单独发布。话题里的 `{SN}` 是 `xbox-` 加上 `data.nodeId`，例如 `xbox-rx-1`。定位程序用话题上的 `{SN}` 回命令。同一拍各设备的报文到齐后合成一轮，`sbl/position` 的 `seq` 由本进程从 1 递增。

订阅本程序发出的结果：

```text
mosquitto_sub -h 127.0.0.1 -p 1883 -t sbl/position -V mqttv311
```

## 从测量报文里取什么

参与定位的 group 是 `xBoxRtkMeasurement`，`data.ver` 为 2。`nodeId` 以 `tx-` 开头的是机器人，其余是基站。一台设备同一拍有多条斜距时会拆成多条测量，水面、水下、姿态和杆长相同，定位程序合成这一台的一条记录。超过 2.5 秒没有新测量的设备从本轮去掉。只剩水下坐标、没有斜距、时间差、站号和连杆的设备也不列入基站状态。

1. 基站水下位置在 `data.sbl.x/y/z`，米。`baseId` 大于 0 才算已带站号，0 表示还没分配。`used` 和 `los` 都为 true、且 `rangeMm` 不是 0 时，斜距参与解算，米等于 `rangeMm / 1000`。`tofUs` 是单程时间，微秒，页面写成时间差，不参与解算。
2. 同一座站同时有 `rtk.valid` 为 true 的水面 `rtk.x/y/z`、`imu` 的三个姿态角，以及载体杆臂 `mount.leverArmX/Y/Z` 时，站址改用杆臂补偿后的水下端。杆臂在连杆载体坐标里，从水面端指向水下端：X 指向杆的右侧，Y 沿航向，Z 向上。按姿态转到船体坐标后加到水面端上。三轴都缺、或全是 0 时，若 `lengthM` 大于 0，仍用 `(0, 0, -lengthM)`。缺水面端或姿态就用 `sbl` 里的水下位置。姿态还没对准时 `rtk.valid` 为 false，即使杆臂仍在，也用水下位置。
3. 机器人的 `sbl.x/y/z` 保持 0，不拿来当站址。双站已知高度是 `sbl.knownHeightMm / 1000`，米。`stations 2` 时没有这个高度就跳过本轮定位。
4. 声速是 `sbl.soundSpeedMmS / 1000`，米/秒。只显示，不参与解算。没有这个数时页面显示「无」。
5. 解算用的站按已完成的站号，不按到达顺序。编号见 [base_id.md](base_id.md)。报文里的 `baseId` 如果有，必须和编号表一致。

`stations 3` 用已完成的 1、2、3 号。`stations 2` 在已完成的站里找坐标不是全 0、斜距不是 0 的站，取 Y 坐标之差的绝对值最大的两座。有效站不足、三站缺号，或双站没有高度，就跳过这一轮的定位发布，继续等下一轮。

双站先在终端打出 `height`，它就是机器人的已知高度，解算位置的 z 与它相同。三站的 `height` 是交点解出的 z。

下面这些仍来自配置文件，不从测量报文覆盖：

| 配置 | 作用 |
| --- | --- |
| `stations` | 选三站三角定位或双站加已知高度 |
| `height_select` | 三站时在高低两个交点里留一个 |
| `side_select` | 双站时基线左/右侧 |
| `slant_range_error`、`base_error_x/y/z` | 本程序自己的极限误差和 1σ |

测量里的基线 `east/north/up`、经纬高、卫星数和深度不参与这次解算。机器人的水平位置仍留在评估端，只有 `knownHeightMm` 在双站时当作已知高度。

`stations 3` 固定用已完成的 1、2、3 号。`stations 2` 每条报文重新选择 Y 差最大的两座有效站，站号较小的作为 A。`occluded_links` 不单独读。被挡住的斜距在 `ranges` 里已经是 `los: false` 或 `used: false`，接收端会丢掉，这座站本轮就不算有效。

## 连杆反推站址

连杆不再单独订阅。一座设备的 `xBoxRtkMeasurement` 里同时有水面位置、姿态和载体杆臂时，站址用杆臂补偿，不取 `sbl.x/y/z`。`mount.leverArmX/Y/Z` 在连杆载体坐标里，从水面端指向水下端。X 指向杆的右侧，Y 沿航向，Z 向上，单位米。先按 `imu.rollDeg`、`imu.pitchDeg`、`imu.yawDeg` 转到船体坐标，水下端等于水面端加上这个向量。航向 0° 沿船艏，正角度向右舷。俯仰、横滚为 0 时载体 Z 铅垂向下。没有这三轴、或三轴全是 0 而 `lengthM` 大于 0 时，载体杆臂用 `(0, 0, -lengthM)`。

水面位置、姿态或载体杆臂缺一，就用 `sbl` 里的水下位置。发送端按设备切换这两种给法，接收端不用改代码。反推出的水下位置用于该站的定位解算，并显示在页面上，同时发到 `sbl/rod/position`。机器人带齐连杆时，算出的水下端也写进这条消息，不参与基站解算。

主题 `sbl/rod/position`。`schema` 固定为 `sbl.rod_position.v1`。`seq` 用本进程这一轮的序号。只带已经反推出来的设备。键的先后不参与判读。

```json
{
  "schema": "sbl.rod_position.v1",
  "seq": 1,
  "bases": [
    { "id": "rx-1", "x": 42.0, "y": -15.0, "z": 13.0 },
    { "id": "rx-3", "x": 42.0, "y": 15.0, "z": 13.0 }
  ]
}
```

```text
mosquitto_sub -h 127.0.0.1 -p 1883 -t sbl/rod/position -V mqttv311
```

| 字段 | 类型 | 含义 |
| --- | --- | --- |
| `schema` | string | 固定 `sbl.rod_position.v1` |
| `seq` | int | 本进程这一轮的序号 |
| `bases[]` | array | 反推出的水下端。凡是同时有水面位置、姿态和载体杆臂的站都在这里，`x`、`y`、`z` 单位米 |

## 定位结果发布

主题 `sbl/position`。载荷是 UTF-8 JSON，一个对象一条消息，无换行、无空格。`schema` 固定为 `sbl.position.v1`。解算失败时也发，只带状态和已有的高度，不带位置和误差。

下面是双站一次成功解算的结构，数字与终端同一条结果一致：

```json
{
  "schema": "sbl.position.v1",
  "seq": 116,
  "transmitter_id": "tx-1",
  "algorithm": "slant_range",
  "base_ids": [1, 2, 0, 0],
  "status": "ok",
  "message": "selected the left solution",
  "solutions": 1,
  "height": 7.092,
  "position": [24.1, -34.579, 7.092],
  "combinations": 256,
  "succeeded": 256,
  "max_error_x": 1.995325,
  "max_error_y": 1.187627,
  "sigma_x": 0.494692,
  "sigma_y": 0.310878
}
```

键的先后不参与判读。线上报文不换行。

| 字段 | 类型 | 含义 |
| --- | --- | --- |
| `schema` | string | 固定 `sbl.position.v1` |
| `seq` | int | 本进程从 1 递增的轮次 |
| `transmitter_id` | string | 这次解算的发射信标 |
| `algorithm` | string | `triangulation` 或 `slant_range` |
| `base_ids` | array | 固定 4 个整数，是这次解算用到的指定站号，按 A、B、C 的顺序放在前面，没用到的位置填 `0`。双站只有前两位，A 是这对站里站号较小的一座。三站为 `[1, 2, 3, 0]`。这里是编号表里的 `base_id`，不是 `rx-1` 这种 `receiver_id` |
| `status` | string | `ok`、`invalid_input`、`no_solution` 等，与终端 `status` 相同 |
| `message` | string | 与终端 `message` 相同 |
| `solutions` | int | 输出的位置个数。正常为 1 |
| `height` | number | 米。双站是已知高度，三站是解出的 z。没有高度时不出现 |
| `position` | array | `[x, y, z]`，米。无解时不出现 |
| `combinations` | int | 极限法端点组合数。未进入误差评估时不出现 |
| `succeeded` | int | 组合里解算成功的点数 |
| `max_error_x`、`max_error_y` | number | 端点组合后最大值与最小值之差的绝对值，米 |
| `max_error_z` | number | 仅三站出现 |
| `sigma_x`、`sigma_y` | number | 标称位置处的 1σ，米 |
| `sigma_z` | number | 仅三站出现 |

`succeeded` 为 0 时不带 `max_error_*` 和 `sigma_*`，终端同时打印 `uncertainty: unavailable`。协方差不可用时仍带 `max_error_*`，不带 `sigma_*`，终端打印 `sigma: unavailable`。

## 声速标定

完整流程见 [underwater_sound_calibrate.md](underwater_sound_calibrate.md)。

页面「测量」卡片上的「声速标定」按钮，按下一次就发一条 `CAL_STEP1`。程序启动时不进入标定，工作模式是「定位」。只有按下这个按钮之后才改为「标定」，直到 `CAL_STEP3` 发出再回到「定位」。三条命令都发到 `incoming/command/xbox/all`，`group` 为 `xBoxRtkCommand`，`target` 为 `*`，QoS 1，不保留。同一次按下的 `cmdId` 分别是 `cal-<序号>-step1`、`cal-<序号>-step2`、`cal-<序号>-step3`。

发出 `CAL_STEP1` 之后，在全部 `rx-` 接收杆里收集同时带水面 RTK、姿态和载体杆臂的设备，不限 `rx-1` 到 `rx-3`。每台都用杆臂从水面端反推水下位置，取水下位置之间距离最大的两台，再随机分发送设备和接收设备，发 `CAL_STEP2`。机器人、Type B 和没有 RTK 连杆的接收杆不参加。再按一次按钮会重新从 `CAL_STEP1` 开始。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step1","target":"*","sessionId":"","expiresAt":0,"command":"CAL_STEP1","params":{}}}
```

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step2","target":"*","sessionId":"","expiresAt":0,"command":"CAL_STEP2","params":{"transmitterId":"rx-3","receiverId":"rx-1"}}}
```

`CAL_STEP2` 发出之后继续收测量。发送设备和接收设备都要有水面位置、姿态和杆长。声速用这两台水下位置之间的距离，除以接收设备的 `tofUs`。`tofUs` 是微秒，距离是米：`sound_speed_mps = 距离 / (tofUs × 10^-6)`。`tofUs` 不是正数，或距离不是有限正数时，这一秒不计入。从第一次计入开始满 120 秒，把这些声速取平均，发一条 `CAL_STEP3`。参数 `soundSpeedMmS` 是平均声速换成的毫米/秒，四舍五入成整数。页面状态写成「标定完成」，显示的仍是米/秒。

`CAL_STEP3` 发出后进入定位模式。按下标定到这条命令发出之前，不做定位解算，也不发 `sbl/position`。`sbl/rod/position` 仍按收到的连杆发布。定位模式恢复之后，重新用测量里的基站、斜距、高度和时间差解算。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step3","target":"*","sessionId":"","expiresAt":0,"command":"CAL_STEP3","params":{"soundSpeedMmS":1500879}}}
```

```text
mosquitto_sub -h 127.0.0.1 -p 1883 -t incoming/command/xbox/all -V mqttv311
```

Broker 还没连上时，按下先排队。连上之后按按下顺序发出。发出失败时这一条和还没发出的序号留在队列里，重连后再发。

## 网页

`sbl_position_demo` 同时在 `127.0.0.1:18080` 提供页面。端口被占用时改用后面的空闲端口，终端 `web:` 一行是实际地址。起始端口用 `WEB_PORT` 修改。页面不另走 MQTT，只显示本程序已经收到和发出的最新状态。

中间是船体坐标系。一座站同时有水面位置、姿态和载体杆臂时画出直角连杆、杆顶坐标轴和水面球，基站卡片写「有连杆」。只有水下位置时只画一个球，卡片写「无连杆」。有站址的基站和机器人位置画在上面。机器人到每一座收到斜距的基站连一条线，线旁标出米数。黄线是本轮解算用到的站，白线是其余收到的斜距。左侧列出连接、「测量」（含水声声速和「声速标定」按钮）、基站斜距和时间差、站号表、「连杆」、`sbl/position`、分配和应答。按下「声速标定」一次，先发 `CAL_STEP1`。随后用齐备设备的水面位置、姿态和杆长反推水下位置，选出一对设备再发 `CAL_STEP2`。再收满 120 秒的水下距离和接收端 `tofUs`，平均后发 `CAL_STEP3`。页面状态显示「标定完成」。这条命令发出后工作模式回到「定位」。
