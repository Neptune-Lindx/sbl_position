# 水声声速标定

`sbl_position_demo` 在页面上提供「声速标定」。程序启动时是定位模式，不进入标定。只有按下按钮才开始这一套流程。`CAL_STEP3` 角色清单里的每一台都对同一条命令回 `result` 0 之后，再回到定位模式。第一台成功不够。

Broker 与定位程序相同：`127.0.0.1:1883`，可用 `MQTT_HOST`、`MQTT_PORT` 修改。MQTT 3.1.1，无 TLS、无用户名密码。三条标定命令都发到 `incoming/command/xbox/all`，`group` 为 `xBoxRtkCommand`，`target` 为 `*`。QoS 1，不保留。载荷是 UTF-8 JSON，一个对象一条消息，无换行、无空格。键的先后不参与判读。信封 `time` 和 `expiresAt` 为 0。

同一次按下共用 `sessionId`，形如 `cal-<页面序号>`。`data.commandSeq` 每发一条新的标定广播加 1，先写入 `config/cal_session.conf` 再发出。进程重启后接着往上加，不把用过的序号再发一遍。重发沿用原来的 `cmdId`、`commandSeq` 和参数。`cmdId` 分别是 `cal-<序号>-step1`、`cal-<序号>-step2-<方向>`、`cal-<序号>-step3`。再按一次按钮，换一个新的 `sessionId`，从 `CAL_STEP1` 重新开始。

评估程序现在按 V1.0 发测量：`nodeId` 是短名，姿态在 `ahrs`，水面有效看 `surfaceValid`，时间用 `gpsWeek` 和 `itowMs`。定位程序仍能读更早的旧字段。标定命令缺少 `sessionId` 或正整数 `commandSeq` 时，仿真回 `INVALID_PARAMS`，不改变当前配对。`CAL_STEP2` 和 `CAL_STEP3` 的成功回执要等角色对上，最多 10 秒；对不上回 `6`，`reason` 为 `SBL_ROLE_TIMEOUT`。没被点名的杆只停测量。不在本步参加名单里的回执不计入这一轮，例如第三步里名单以外的设备回 `INVALID_ROLE_PLAN` 时，不因此停掉已经参加的杆。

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
    Pos->>Pos: 冻结齐备接收杆，等它们都应答
    Pos->>Eval: CAL_STEP2，带双方 id 和短号，逐个有向配对
    Eval->>Pos: 这一向的水面位置、姿态、杆长，接收端另带 tofUs
    Pos->>Pos: 下一整秒起算，水下距离除以 tofUs，按剩余时间分配各方向采样窗口
    Pos->>Eval: CAL_STEP3，带 soundSpeedMmS 和定位角色清单
    Eval->>Pos: 角色清单里的每一台 result 都为 0
    Note over Pos,Eval: 工作模式回到定位
    Eval->>Pos: 恢复定位测量
    Pos->>Pos: 重新解算并发布 sbl/position
```

## 启动时

工作模式是「定位」。程序接收各设备 `xBoxRtkMeasurement` 里的基站、斜距、已知高度、时间差和声速。一座站同时有水面位置、解算姿态和载体杆臂时，用杆臂算出水下站址并显示；否则直接用 `sbl` 里的水下位置。然后按配置解算，并发布 `sbl/position`。页面「声速」一行显示 `soundSpeedMmS / 1000`。这个值不参与解算。

按下「声速标定」之后，直到角色清单里的每一台都对这条 `CAL_STEP3` 回 `result` 0 之前，工作模式是「标定」。这段时间不做定位解算，也不发 `sbl/position`。`sbl/rod/position` 仍按收到的连杆发布。`reason` 为 `INVALID_SOUND_SPEED`，或其他非 0，都继续停在标定。未选中的杆只该停测量；定位程序不因为暂时没有测量就删掉设备。

Broker 还没连上时，按下先排队。连上之后按按下顺序发出。发出失败时这一条和还没发出的序号留在队列里，重连后再发。

## step1

按下一次发一条 `CAL_STEP1`。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step1","target":"*","sessionId":"cal-1","commandSeq":1,"expiresAt":0,"command":"CAL_STEP1","params":{}}}
```

评估程序收到后进入标定发送：

- 斜距和已知高度不再发送。`tofUs` 和 `rangeMm` 为 0，`used` 为 false，`knownHeightMm` 为 0。
- 同时有水面位置、解算姿态和杆长的设备 `valid` 为 true。缺一项的设备 `valid` 为 false。

定位程序收到这些设备后，用载体杆臂把每台从水面端补偿到水下端。`leverArmX/Y/Z` 在连杆载体坐标里，X 指向杆的右侧，Y 沿航向，Z 向上。用报文里的航向、俯仰、横滚转到船体坐标后，加到水面端上。航向 0° 沿船艏，正角度向右舷。角度单位是度。三轴都缺或全是 0 时，载体杆臂用 `(0, 0, -杆长)`。

参加的只有接收杆：设备号是 `rx-` 加上正整数，例如 `rx-1`、`rx-4`，大小写不限，并且同时有水面 RTK、姿态和可用的载体杆臂。`xbox-rx-1` 先收成短名再判断。不限 `rx-1` 到 `rx-3`。机器人、Type B，以及没有这组 RTK 连杆的接收杆都不参加。

第一次凑够至少两台时，把这组杆冻结。此后不再把新出现的杆加进这一轮。这组里的每一台都对这条 `CAL_STEP1` 回 `result` 0，才开始配对。杆还没出现时不按超时重发。冻结之后若有杆 3 秒内没有应答，最多重发两次，`cmdId` 和 `commandSeq` 不变。某一台回了非 0，就停在标定，不再把这一步当成通过。

配对是这组杆的全部有向组合，共 N×(N−1) 条。杆按 id 字典序，同一发射端的各个方向排在一起。例如 `rx-1`、`rx-2`、`rx-3` 的顺序是 `rx-1→rx-2`、`rx-1→rx-3`、`rx-2→rx-1`、`rx-2→rx-3`、`rx-3→rx-1`、`rx-3→rx-2`。不挑最远的一对。短号在这一轮里按第一次用到的顺序从 1 起分配，同一台杆始终是同一个短号。反向时双方的 id 和短号一起对调。

## step2

每个方向发一条 `CAL_STEP2`。四个参数都要有：双方 `nodeId` 和双方短号。短号是 1 到 65535 的整数。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step2-1","target":"*","sessionId":"cal-1","commandSeq":2,"expiresAt":0,"command":"CAL_STEP2","params":{"transmitterId":"rx-1","transmitterRef":1,"receiverId":"rx-2","receiverRef":2}}}
```

冻结的参加杆都对这条 `cmdId` 回 `result` 0 之后，才打开这一向的采样。采样从测量时钟的下一整秒开始。测量带事件历元时用事件历元，否则用信封时间。打开采样时的那一条不算。10 秒内还有杆没应答时，最多重发两次，参数不变。

声速只用这一向发送端和接收端的水下直线距离，不用斜距：

```text
sound_speed_mps = 水下距离 / (tofUs × 10^-6)
```

距离单位米，`tofUs` 单位微秒，结果单位米/秒。`tofUs` 不是正数，或距离不是有限正数时，这一次不计入。整轮从首次成功发送 CAL_STEP1 开始计时，目标 120 秒，预留最后 3 秒用于 CAL_STEP3。每次换向将剩余采样时间均分给尚未完成的方向，包含换向、等待回执和等待首个样本。三根杆有 6 个方向，每向约 19 秒。每向至少需要一个有效样本。两分钟内未采齐时提示超时，不下发不完整的结果。最终回执延迟时继续按协议等待，收到全部成功回执才恢复定位。全部方向都采完后，把所有计入的声速放在一起取算术平均。

## step3

全部方向平均完成后发一条 `CAL_STEP3`。`soundSpeedMmS` 是这次标定得到的声速换成毫米/秒后的整数。`roles` 里恰好有一台定位发射端，取当前的机器人；有已知高度的优先。它的 `role` 是 `TX`，`selfRef` 与 `emitterRef` 相同。没有机器人时不发这一步，页面写成「等待定位发射端」。其余每台是冻结的接收杆，`role` 是 `RX`，`emitterRef` 指向这台发射端的短号。不用最后一条 `CAL_STEP2` 的临时发射端充当定位发射端。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"cal-1-step3","target":"*","sessionId":"cal-1","commandSeq":8,"expiresAt":0,"command":"CAL_STEP3","params":{"soundSpeedMmS":1500879,"roles":[{"nodeId":"tx-1","role":"TX","selfRef":4,"emitterRef":4},{"nodeId":"rx-1","role":"RX","selfRef":1,"emitterRef":4},{"nodeId":"rx-2","role":"RX","selfRef":2,"emitterRef":4}]}}}
```

发出成功后仍停在标定，等角色清单里的每一台都对这条 `cmdId` 回 `xBoxRtkCommandResult`。同一台重复的结果只记一次。

- 每一台 `result` 都为 0，并且 `reason` 不是 `INVALID_SOUND_SPEED`：工作模式回到「定位」。测量、连杆反推、解算和 `sbl/position` 重新打开。页面标定状态写成「标定完成」。标定声速单独写在「声速标定」按钮下面，单位仍是米/秒。不改「测量」卡片里原来的「声速」一行。那一行仍是测量报文里的 `soundSpeedMmS / 1000`。
- 参加名单里任一 `result` 非 0：留在标定，不写成「标定完成」。`INVALID_SOUND_SPEED` 写成「声速无效」，`SBL_ROLE_TIMEOUT` 写成「角色未确认」，`INVALID_ROLE_PLAN` 写成「角色清单无效」，`STALE_COMMAND` 写成「命令过时」。
- 参加名单里有设备一直没有应答时，10 秒后重发同一条命令，最多两次。仍然缺应答就停在「未确认，保持标定」。名单以外的设备不参加这次等待。

`xBoxRtkState` 里 `syncRequired` 为 true 且带 `syncToken` 时，下一条标定广播之前先向 `incoming/command/xbox/{SN}` 发 `SYNC_SESSION`。`params.syncToken` 用状态里的令牌，`params.baseCommandSeq` 用已经分配过的最大 `commandSeq`。这条命令不占用新的标定序号。`result` 为 0 之后才继续标定广播。定位模式本身不等这条同步。

## 字段

| 字段 | 类型 | 出现步骤 | 含义 |
| --- | --- | --- | --- |
| `command` | string | 全部 | `CAL_STEP1`、`CAL_STEP2` 或 `CAL_STEP3` |
| `sessionId` | string | 全部 | 一次按下的会话，例如 `cal-1` |
| `commandSeq` | number | 全部 | 新广播递增。重试不变。存在 `config/cal_session.conf` |
| `cmdId` | string | 全部 | `cal-<序号>-step1`、`cal-<序号>-step2-<方向>`、`cal-<序号>-step3` |
| `target` | string | 全部 | 标定广播固定 `*` |
| `params.transmitterId` | string | `CAL_STEP2` | 发送设备短名 |
| `params.transmitterRef` | number | `CAL_STEP2` | 发送设备短号 |
| `params.receiverId` | string | `CAL_STEP2` | 接收设备短名 |
| `params.receiverRef` | number | `CAL_STEP2` | 接收设备短号 |
| `params.soundSpeedMmS` | number | `CAL_STEP3` | 全部方向平均后的标定声速，毫米/秒 |
| `params.roles` | array | `CAL_STEP3` | 定位发射端和参加的接收杆 |

## 页面

按钮在「测量」卡片里，测量还没到也能按。

| 位置 | 内容 |
| --- | --- |
| 工作模式 | 启动后是「定位」。按下按钮到角色清单全部 `result` 为 0 之前是「标定」 |
| 声速 | 测量里的 `soundSpeedMmS / 1000`。没有这个字段时显示「无」 |
| 声速标定 | 按钮。按下一次开始一轮 |
| 标定声速 | 只在标定完成后出现，写在按钮下面，单位 m/s |
| 标定状态 | 已排队、等待连杆、标定中、标定完成。采样时显示当前方向序号、总方向数和累计样本数，超时会提示重新标定 |
