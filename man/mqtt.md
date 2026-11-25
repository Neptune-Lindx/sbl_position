# 定位程序的 MQTT

`sbl_position_demo` 做两件事：订阅评估程序的 `sbl/evaluate`，解算后把终端上的定位结果发到 `sbl/position`。基站站号的分配和应答见 [base_id.md](base_id.md)。

坐标与评估程序一致：**+X 右舷、+Y 船艏、+Z 向上**，单位米。

## 连接

| 项 | 值 |
| --- | --- |
| 地址 | `127.0.0.1:1883`，可用 `MQTT_HOST`、`MQTT_PORT` 修改 |
| 协议 | MQTT 3.1.1，无 TLS、无用户名密码 |
| 客户端 ID | `sbl-position` |
| Clean session | true |
| Keepalive | 60 s |
| 订阅 | `sbl/evaluate`、`sbl/base/ack`、`sbl/rod`，QoS 0 |
| 发布 | `sbl/position`、`sbl/base/assign`、`sbl/rod/position`、`sbl/sound-speed/calibrate`，QoS 0，不保留 |
| 行为 | Broker 未就绪或收发中途断开时，每 2 秒重试，直到重新连上并完成订阅。连上后一直收，每解算一条就发一条。进程不因断线退出 |

评估程序大约每秒重复最近一次评估。接收端对每一条都解算并转发，`seq` 沿用评估报文的序号。

订阅本程序发出的结果：

```text
mosquitto_sub -h 127.0.0.1 -p 1883 -t sbl/position -V mqttv311
```

## 从评估报文里取什么

接受 `schema` 为 `sbl.evaluate.v1` 或 `sbl.evaluate.v2` 的对象。

基站和斜距的对应关系：

1. 在 `results` 里优先取 `ok` 为 true、且 `role` 为 `robot` 的那一条。没有成功的 `robot` 时用第一条成功结果。评估端自己解算失败但机器人结果里仍有 `ranges` 时，也用这一条。三维模式只有两座站时会把 `ok` 标成 false，双站仍用其中的斜距和 `z`。
2. 这条结果的 `ranges` 里，只保留 `used` 和 `los` 都为 true 的斜距参与解算。`range_m` 是几何斜距，米。`dt` 是这条斜距的水声单程时间差，整数，微秒。页面按基站列出全部结果里指向这座站的 `dt`，带上发射端编号。不参与解算。一座站没有任何 `dt` 时显示「无」。
3. 用 `receiver_id` 到 `layout.receivers` 里找 Type A 的坐标和整数 `base_id`。`rx-1`、`rx-3` 不读报文里的 `x`、`y`、`z`，站址由连杆反推。其余站仍用报文坐标。还没分到号时没有 `base_id`。同一座站两处都有时必须相同。
4. 解算用的站按已完成的站号，不按数组顺序。编号见 [base_id.md](base_id.md)。报文里的 `base_id` 必须和编号表一致。
5. `stations 2` 时取已知高度，单位米。`sbl.evaluate.v2` 把机器人的 x、y 留在发布端，高度在该条结果的 `z`，`layout.transmitters` 里同一信标也只有 `z`。接收端先用结果的 `z`，没有再用信标的 `z`，再没有才用 `position` 的第三个数。
6. `sound_speed_mps` 是水声声速，米/秒。评估程序每条报文读取 `config/sound_speed.conf`，缺省或写坏时用 1500。接收端记下并显示在页面上，不参与解算。没有这个字段，或不是有限数时，页面显示「无」。

`stations 3` 用已完成的 1、2、3 号。`stations 2` 在已完成的站里找坐标不是全 0、斜距不是 0 的站，取 Y 坐标之差的绝对值最大的两座。有效站不足两座、三站缺号，或双站时没有高度，就跳过这一条报文的定位发布，继续等下一条。

双站先在终端打出 `height`，它就是报文里的已知高度，解算位置的 z 与它相同。三站的 `height` 是交点解出的 z。

下面这些仍来自配置文件，不从评估报文覆盖：

| 配置 | 作用 |
| --- | --- |
| `stations` | 选三站三角定位或双站加已知高度 |
| `height_select` | 三站时在高低两个交点里留一个 |
| `side_select` | 双站时基线左/右侧 |
| `slant_range_error`、`base_error_x/y/z` | 本程序自己的极限误差和 1σ |

评估报文里的 `layout.mode`、`sigma_r`、`type_a_site_sigma` 和 `results[].sigma` 不参与这次解算。发射信标的 x、y 仍是评估真值，不当作定位结果；只有它的 z 在双站时当作已知高度。

`stations 3` 固定用已完成的 1、2、3 号。`stations 2` 每条报文重新选择 Y 差最大的两座有效站，站号较小的作为 A。`occluded_links` 不单独读。被挡住的斜距在 `ranges` 里已经是 `los: false` 或 `used: false`，接收端会丢掉，这座站本轮就不算有效。

## 连杆反推站址

另订阅 `sbl/rod`（`sbl.rod.v1`）。`rx-1` 和 `rx-3` 的站址不取 `sbl/evaluate` 里的坐标。杆臂在杆体系是 `(0, 0, -杆长)`，转到船体坐标后从出水端指向水下端。水下端等于出水端加上这个杆臂。姿态用报文里的解算角：航向 `yaw_deg`、俯仰 `pitch_deg`、横滚 `roll_deg`，单位度。航向 0° 沿船艏，正角度向右舷。

出水端或姿态为 null 时，这座站本轮没有站址，不参与定位。反推出的位置用于这两座站的定位解算，并发到 `sbl/rod/position`。

主题 `sbl/rod/position`。`schema` 固定为 `sbl.rod_position.v1`。`seq` 沿用所收 `sbl/rod` 的序号。只带已经反推出来的站。键的先后不参与判读。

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
| `seq` | int | 沿用 `sbl/rod` 的 `seq` |
| `bases[]` | array | 反推出的水下端。`id` 为 `rx-1` 或 `rx-3`，`x`、`y`、`z` 单位米 |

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
| `seq` | int | 沿用所收评估报文的 `seq` |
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

页面「sbl/evaluate」卡片上的「声速标定」按钮，按下一次就发一条 `step1`。程序启动时不进入标定，工作模式是「定位」：立刻接收评估报文、用连杆反推站址、解算并发布 `sbl/position`。只有按下这个按钮之后才改为「标定」，直到 `step3` 发出再回到「定位」。发出 `step1` 之后，接收 `sbl/rod` 里同时带水面位置、解算姿态和杆长的设备。每台都用杆臂从水面端反推水下位置。正好两台时就用这两台的 `id`。三台及以上时，取补偿后水下位置之间距离最大的两台。这两台随机分一台为发送设备、一台为接收设备，再发一条 `step2`。同一次标定的 `seq` 与刚才的 `step1` 相同。再按一次按钮会重新从 `step1` 开始。

主题 `sbl/sound-speed/calibrate`。载荷是 UTF-8 JSON，一个对象一条消息，无换行、无空格。`schema` 固定为 `sbl.sound_speed_calibrate.v1`。QoS 0，不保留。键的先后不参与判读。

```json
{"schema":"sbl.sound_speed_calibrate.v1","seq":1,"step":"step1"}
```

```json
{"schema":"sbl.sound_speed_calibrate.v1","seq":1,"step":"step2","transmitter_id":"rx-3","receiver_id":"rx-1"}
```

| 字段 | 类型 | 含义 |
| --- | --- | --- |
| `schema` | string | 固定 `sbl.sound_speed_calibrate.v1` |
| `seq` | int | 本进程从 1 递增。一次按下对应一个序号。随后的 `step2`、`step3` 沿用这次 `step1` 的序号 |
| `step` | string | `step1` 开始标定。`step2` 给出选中的一对设备。`step3` 标定完成 |
| `transmitter_id` | string | 仅 `step2`。发送设备 id，与 `sbl/rod` 里的设备 `id` 相同 |
| `receiver_id` | string | 仅 `step2`。接收设备 id |
| `sound_speed_mps` | number | 仅 `step3`。标定完成的声速，米/秒 |

`step2` 发出之后，继续收 `sbl/rod`。发送设备和接收设备都要有水面位置、解算姿态和杆长。每台都做杆臂补偿，得到水下位置。声速用这两台水下位置之间的距离，除以接收设备的 `dt`。`dt` 是微秒，距离是米：`sound_speed_mps = 距离 / (dt × 10^-6)`。`dt` 不是正数，或距离不是有限正数时，这一秒不计入。从第一次计入开始满 10 秒，把这些声速取平均，发一条 `step3`。页面状态写成「标定完成」，并显示这个平均声速。

`step3` 发出后进入定位模式。按下标定到这条 `step3` 发出之前，不接收评估报文做解算，也不发 `sbl/position`。定位模式恢复之后，之前的定位功能重新打开：接收 `sbl/evaluate` 的基站、斜距、高度、时间差和水声声速，用连杆反推 `rx-1`、`rx-3`，按配置解算，并发布 `sbl/position`。页面工作模式显示「定位」。评估程序收到这条 `step3` 后也会退出标定，恢复原来的 `sbl/evaluate` 和 `sbl/rod`。

```json
{"schema":"sbl.sound_speed_calibrate.v1","seq":1,"step":"step3","sound_speed_mps":1500.0}
```

```text
mosquitto_sub -h 127.0.0.1 -p 1883 -t sbl/sound-speed/calibrate -V mqttv311
```

Broker 还没连上时，按下先排队。连上之后按按下顺序发出。发出失败时这一条和还没发出的序号留在队列里，重连后再发。

## 网页

`sbl_position_demo` 同时在 `127.0.0.1:18080` 提供页面。端口被占用时改用后面的空闲端口，终端 `web:` 一行是实际地址。起始端口用 `WEB_PORT` 修改。页面不另走 MQTT，只显示本程序已经收到和发出的最新状态。

中间是船体坐标系。有站址的基站和机器人位置画在上面。机器人到每一座收到斜距的基站连一条线，线旁标出 `range_m`。黄线是本轮解算用到的站，白线是其余收到的斜距。左侧列出连接、`sbl/evaluate`（含水声声速和「声速标定」按钮）、基站斜距和时间差 `dt`、站号表、`sbl/rod`、`sbl/position`、分配和应答。按下「声速标定」一次，先发 `step1`。随后用 `sbl/rod` 里齐备设备的水面位置、姿态和杆长反推水下位置，选出一对设备再发 `step2`，带上 `transmitter_id` 和 `receiver_id`。再收满 10 秒的水下距离和接收端 `dt`，平均后发 `step3`，带上标定完成的 `sound_speed_mps`。页面状态显示「标定完成」。`step3` 发出后工作模式回到「定位」，重新接收评估报文并发布定位结果。
