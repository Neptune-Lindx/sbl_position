# 水声声速标定

`sbl_position_demo` 在页面上提供「声速标定」。程序启动时是定位模式，不进入标定。只有按下按钮才开始这一套流程。标定完成并发出 `step3` 之后，再回到定位模式。

Broker 与定位程序相同：`127.0.0.1:1883`，可用 `MQTT_HOST`、`MQTT_PORT` 修改。MQTT 3.1.1，无 TLS、无用户名密码。主题 `sbl/sound-speed/calibrate`，`schema` 固定为 `sbl.sound_speed_calibrate.v1`。QoS 0，不保留。载荷是 UTF-8 JSON，一个对象一条消息，无换行、无空格。键的先后不参与判读。

同一次按下使用同一个 `seq`。`step1`、`step2`、`step3` 都带这个序号。再按一次按钮，序号加一，从 `step1` 重新开始。

```text
mosquitto_sub -h 127.0.0.1 -p 1883 -t sbl/sound-speed/calibrate -V mqttv311
```

```mermaid
sequenceDiagram
    participant Page as 页面
    participant Pos as sbl_position
    participant Eval as 评估程序
    Page->>Pos: 按下声速标定
    Pos->>Eval: step1
    Note over Pos,Eval: 工作模式改为标定，停止解算和 sbl/position
    Eval->>Pos: sbl/rod 只留齐备设备
    Pos->>Pos: 杆臂补偿，选出一对设备
    Pos->>Eval: step2，带发送端和接收端
    Eval->>Pos: 这对设备的水面位置、姿态、杆长，接收端另带 dt
    Pos->>Pos: 水下距离除以 dt，满 10 秒取平均
    Pos->>Eval: step3，带标定声速
    Note over Pos,Eval: 工作模式回到定位
    Eval->>Pos: 恢复 sbl/evaluate 和原来的 sbl/rod
    Pos->>Pos: 重新解算并发布 sbl/position
```

## 启动时

工作模式是「定位」。程序接收 `sbl/evaluate` 的基站、斜距、高度、时间差和报文里的水声声速，用连杆反推 `rx-1`、`rx-3` 的水下站址，按配置解算，并发布 `sbl/position`。页面「声速」一行显示报文里的 `sound_speed_mps`。这个值不参与解算。

按下「声速标定」之后，直到 `step3` 发出之前，工作模式是「标定」。这段时间不拿评估报文做解算，也不发 `sbl/position`。`sbl/rod/position` 仍按收到的连杆发布。

Broker 还没连上时，按下先排队。连上之后按按下顺序发出。发出失败时这一条和还没发出的序号留在队列里，重连后再发。

## step1

按下一次发一条 `step1`。

```json
{"schema":"sbl.sound_speed_calibrate.v1","seq":1,"step":"step1"}
```

评估程序收到后进入标定发送：

- `sbl/evaluate` 停止。斜距、时间差、水下位置和已知高度都不再从这条流发出。
- `sbl/rod` 只留下同时有水面位置、解算姿态和杆长的设备。缺任何一项的设备不发。

定位程序收到这些设备后，用杆臂把每台从水面端补偿到水下端。杆臂在杆体系是 `(0, 0, -杆长)`，用报文里的航向、俯仰、横滚转到船体坐标后，加到水面端上。航向 0° 沿船艏，正角度向右舷。角度单位是度。水面端或姿态缺了的设备不参与选择。

齐备设备正好两台时，直接用这两台的 `id`。三台及以上时，取补偿后水下位置之间直线距离最大的两台。距离相同则保留报文里先出现的一对。这两台再随机分成发送设备和接收设备。

## step2

选出一对之后发一条 `step2`。`transmitter_id` 是发送设备，`receiver_id` 是接收设备，与 `sbl/rod` 里的设备 `id` 相同。

```json
{"schema":"sbl.sound_speed_calibrate.v1","seq":1,"step":"step2","transmitter_id":"rx-3","receiver_id":"rx-1"}
```

评估程序仍停在标定里，`sbl/evaluate` 继续不发。`sbl/rod` 只留这两台，而且两台都要有水面位置、解算姿态和杆长。接收设备在这些字段后面再带 `dt`，单位微秒。这个 `dt` 是两台水下端距离加上标准差 0.15 m 的高斯噪声之后，按评估程序 `config/sound_speed.conf` 里的声速换成的单程时间。负的加噪距离截成 0。

定位程序对报文里每台齐备设备再做一次杆臂补偿。声速只用发送端和接收端的水下直线距离：

```text
sound_speed_mps = 水下距离 / (dt × 10^-6)
```

距离单位米，`dt` 单位微秒，结果单位米/秒。`dt` 不是正数，或距离不是有限正数时，这一秒不计入。从第一次计入开始满 10 秒，把这段时间里的各次声速取算术平均。

## step3

10 秒平均完成后发一条 `step3`。`sound_speed_mps` 是这次标定得到的声速。

```json
{"schema":"sbl.sound_speed_calibrate.v1","seq":1,"step":"step3","sound_speed_mps":1500.878799}
```

发出成功后：

- 本程序工作模式回到「定位」。评估报文、连杆反推、解算和 `sbl/position` 重新打开。
- 页面标定状态写成「标定完成」。标定声速单独写在「声速标定」按钮下面，不改评估卡片里原来的「声速」一行。那一行仍是 `sbl/evaluate` 传回来的 `sound_speed_mps`。
- 评估程序把报文里的 `sound_speed_mps` 写入 `config/sound_speed.conf`，退出标定，恢复原来的 `sbl/evaluate` 和 `sbl/rod`。声速不是有限正数时，评估程序不保存，也不退出标定。

## 字段

| 字段 | 类型 | 出现步骤 | 含义 |
| --- | --- | --- | --- |
| `schema` | string | 全部 | 固定 `sbl.sound_speed_calibrate.v1` |
| `seq` | int | 全部 | 本进程从 1 递增。一次按下一个序号，三步共用 |
| `step` | string | 全部 | `step1`、`step2` 或 `step3` |
| `transmitter_id` | string | `step2` | 发送设备 id |
| `receiver_id` | string | `step2` | 接收设备 id |
| `sound_speed_mps` | number | `step3` | 10 秒平均后的标定声速，米/秒 |

## 页面

按钮在「sbl/evaluate」卡片里，评估报文还没到也能按。

| 位置 | 内容 |
| --- | --- |
| 工作模式 | 启动和 `step3` 之后是「定位」。按下按钮到 `step3` 发出前是「标定」 |
| 声速 | `sbl/evaluate` 传回的水声声速。没有这个字段时显示「无」 |
| 声速标定 | 按钮。按下一次开始一轮 |
| 标定声速 | 只在标定完成后出现，写在按钮下面，单位 m/s |
| 标定状态 | 已排队、等待连杆、标定中、标定完成。标定中会带上已采样次数 |
