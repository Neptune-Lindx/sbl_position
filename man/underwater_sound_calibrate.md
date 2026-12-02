# 水声声速标定

`sbl_position_demo` 在页面上提供「声速标定」。程序启动时是定位模式，不进入标定。只有按下按钮才开始这一套流程。标定完成并发出 `step3` 之后，再回到定位模式。

Broker 与定位程序相同：`127.0.0.1:1883`，可用 `MQTT_HOST`、`MQTT_PORT` 修改。MQTT 3.1.1，无 TLS、无用户名密码。三条命令都发到 `incoming/command/xbox/all`，`group` 为 `xBoxRtkCommand`，`target` 为 `*`。QoS 1，不保留。载荷是 UTF-8 JSON，一个对象一条消息，无换行、无空格。键的先后不参与判读。

同一次按下使用同一个序号。`cmdId` 分别是 `cal-<序号>-step1`、`cal-<序号>-step2`、`cal-<序号>-step3`。再按一次按钮，序号加一，从 `CAL_STEP1` 重新开始。

```text
mosquitto_sub -h 127.0.0.1 -p 1883 -t incoming/command/xbox/all -V mqttv311
```

```mermaid
sequenceDiagram
    participant Page as 页面
    participant Pos as sbl_position
    participant Eval as 评估程序
    Page->>Pos: 按下声速标定
    Pos->>Eval: CAL_STEP1
    Note over Pos,Eval: 工作模式改为标定，停止解算和 sbl/position
    Eval->>Pos: 测量里只留齐备设备的有效连杆
    Pos->>Pos: 杆臂补偿，选出一对设备
    Pos->>Eval: CAL_STEP2，带 transmitterId 和 receiverId
    Eval->>Pos: 这对设备的水面位置、姿态、杆长，接收端另带 tofUs
    Pos->>Pos: 水下距离除以 tofUs，满 120 秒取平均
    Pos->>Eval: CAL_STEP3，带 soundSpeedMmS
    Note over Pos,Eval: 工作模式回到定位
    Eval->>Pos: 恢复定位测量
    Pos->>Pos: 重新解算并发布 sbl/position
```

## 启动时

工作模式是「定位」。程序接收各设备 `xBoxRtkMeasurement` 里的基站、斜距、已知高度、时间差和声速。一座站同时有水面位置、解算姿态和载体杆臂时，用杆臂算出水下站址并显示；否则直接用 `sbl` 里的水下位置。然后按配置解算，并发布 `sbl/position`。页面「声速」一行显示 `soundSpeedMmS / 1000`。这个值不参与解算。

按下「声速标定」之后，直到 `CAL_STEP3` 发出之前，工作模式是「标定」。这段时间不做定位解算，也不发 `sbl/position`。`sbl/rod/position` 仍按收到的连杆发布。

Broker 还没连上时，按下先排队。连上之后按按下顺序发出。发出失败时这一条和还没发出的序号留在队列里，重连后再发。

## step1

按下一次发一条 `CAL_STEP1`。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step1","target":"*","sessionId":"","expiresAt":0,"command":"CAL_STEP1","params":{}}}
```

评估程序收到后进入标定发送：

- 斜距和已知高度不再发送。`tofUs` 和 `rangeMm` 为 0，`used` 为 false，`knownHeightMm` 为 0。
- 同时有水面位置、解算姿态和杆长的设备 `valid` 为 true。缺一项的设备 `valid` 为 false。

定位程序收到这些设备后，用载体杆臂把每台从水面端补偿到水下端。`leverArmX/Y/Z` 在连杆载体坐标里，X 指向杆的右侧，Y 沿航向，Z 向上。用报文里的航向、俯仰、横滚转到船体坐标后，加到水面端上。航向 0° 沿船艏，正角度向右舷。角度单位是度。三轴都缺或全是 0 时，载体杆臂用 `(0, 0, -杆长)`。

参加选择的只有接收杆：设备号是 `rx-` 加上正整数站号，例如 `rx-1`、`rx-4`，大小写不限，并且同时有水面 RTK、姿态和可用的载体杆臂。不限 `rx-1` 到 `rx-3`。机器人、Type B，以及没有这组 RTK 连杆的接收杆都不参加。在这些接收杆里取补偿后水下位置之间直线距离最大的两台。距离相同则保留先出现的一对。这两台再随机分成发送设备和接收设备。不足两台时不发 `CAL_STEP2`。

## step2

选出一对之后发一条 `CAL_STEP2`。`transmitterId` 是发送设备，`receiverId` 是接收设备，与测量里的 `nodeId` 相同。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step2","target":"*","sessionId":"","expiresAt":0,"command":"CAL_STEP2","params":{"transmitterId":"rx-3","receiverId":"rx-1"}}}
```

评估程序仍停在标定里。测量只留这两台，而且两台都要有水面位置、解算姿态和杆长。接收设备的 `tofUs` 是两台水下端距离加上标准差 0.15 m 的高斯噪声之后，按评估程序 `config/sound_speed.conf` 里的声速换成的单程时间，单位微秒。负的加噪距离截成 0。发送设备的 `tofUs` 为 0。

定位程序对这两台再做一次杆臂补偿。声速只用发送端和接收端的水下直线距离：

```text
sound_speed_mps = 水下距离 / (tofUs × 10^-6)
```

距离单位米，`tofUs` 单位微秒，结果单位米/秒。`tofUs` 不是正数，或距离不是有限正数时，这一秒不计入。从第一次计入开始满 120 秒，把这段时间里的各次声速取算术平均。

## step3

120 秒平均完成后发一条 `CAL_STEP3`。`soundSpeedMmS` 是这次标定得到的声速换成毫米/秒后的整数。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step3","target":"*","sessionId":"","expiresAt":0,"command":"CAL_STEP3","params":{"soundSpeedMmS":1500879}}}
```

发出成功后：

- 本程序工作模式回到「定位」。测量、连杆反推、解算和 `sbl/position` 重新打开。
- 页面标定状态写成「标定完成」。标定声速单独写在「声速标定」按钮下面，单位仍是米/秒。不改「测量」卡片里原来的「声速」一行。那一行仍是测量报文里的 `soundSpeedMmS / 1000`。
- 评估程序把 `soundSpeedMmS` 换成米/秒写入 `config/sound_speed.conf`，退出标定，恢复定位发送。声速不是有限正数时，评估程序不保存，也不退出标定。

## 字段

| 字段 | 类型 | 出现步骤 | 含义 |
| --- | --- | --- | --- |
| `command` | string | 全部 | `CAL_STEP1`、`CAL_STEP2` 或 `CAL_STEP3` |
| `cmdId` | string | 全部 | `cal-<序号>-step1` 这一类。一次按下一个序号，三步共用 |
| `target` | string | 全部 | 固定 `*` |
| `params.transmitterId` | string | `CAL_STEP2` | 发送设备 `nodeId` |
| `params.receiverId` | string | `CAL_STEP2` | 接收设备 `nodeId` |
| `params.soundSpeedMmS` | number | `CAL_STEP3` | 120 秒平均后的标定声速，毫米/秒 |

## 页面

按钮在「测量」卡片里，测量还没到也能按。

| 位置 | 内容 |
| --- | --- |
| 工作模式 | 启动和 `CAL_STEP3` 之后是「定位」。按下按钮到 `CAL_STEP3` 发出前是「标定」 |
| 声速 | 测量里的 `soundSpeedMmS / 1000`。没有这个字段时显示「无」 |
| 声速标定 | 按钮。按下一次开始一轮 |
| 标定声速 | 只在标定完成后出现，写在按钮下面，单位 m/s |
| 标定状态 | 已排队、等待连杆、标定中、标定完成。标定中会带上已采样次数 |
