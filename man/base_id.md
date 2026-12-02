# 基站编号分配

`sbl_position` 负责分配和记录站号。设备侧负责收下 `SET_BASE_ID` 并在自己的上行话题回 `xBoxRtkCommandResult`。设备侧不在本仓库实现。

本轮收到的基站测量就是在场的基站，有几座就是几座。不另发一条“一共几个”的消息。

```mermaid
sequenceDiagram
    participant Dev as 设备
    participant Pos as sbl_position
    Dev->>Pos: incoming/data/xbox/{SN} 的 xBoxRtkMeasurement
    Pos->>Pos: 对表，已完成的沿用原号
    Pos->>Dev: incoming/command/xbox/{SN} 的 SET_BASE_ID
    Dev->>Pos: xBoxRtkCommandResult
    Pos->>Pos: 对得上才写成已完成
```

Broker 与定位程序相同：`127.0.0.1:1883`，MQTT 3.1.1，无 TLS、无用户名密码。命令 QoS 1，不保留。

| 方向 | 主题 | group | 谁发 |
| --- | --- | --- | --- |
| 分配请求 | `incoming/command/xbox/{SN}` | `xBoxRtkCommand` | `sbl_position` |
| 完成应答 | `incoming/data/xbox/{SN}` | `xBoxRtkCommandResult` | 设备 |

`{SN}` 取这台设备上行话题里的那一段。评估仿真是 `xbox-` 加上 `nodeId`，例如 `xbox-rx-1`。命令里的 `target` 用 `nodeId`。

## 分配请求

每座还没在报文里带上正确站号的在场基站单独一条。`cmdId` 为 `set-base-<nodeId>-<baseId>`，重发保持不变。已经确认、并且测量里的 `baseId` 已经是这个号时，不再发送。

```json
{"time":0,"group":"xBoxRtkCommand","data":{"ver":1,"cmdId":"set-base-rx-1-1","target":"rx-1","sessionId":"","expiresAt":0,"command":"SET_BASE_ID","params":{"baseId":1}}}
```

| 字段 | 类型 | 含义 |
| --- | --- | --- |
| `command` | string | 固定 `SET_BASE_ID` |
| `target` | string | 设备 `nodeId`，例如 `rx-1` |
| `params.baseId` | int | 本工程分配的站号，从 1 起 |

设备只接受 `target` 等于自己的 `{SN}` 或 `nodeId` 的命令。对不上的请求忽略。

## 完成应答

设备在自己的 `incoming/data/xbox/{SN}` 上发布 `xBoxRtkCommandResult`。

```json
{"time":0,"group":"xBoxRtkCommandResult","data":{"ver":1,"nodeId":"rx-1","cmdId":"set-base-rx-1-1","sessionId":"","command":"SET_BASE_ID","result":0,"reason":""}}
```

| `result` | `reason` | 定位程序 |
| --- | --- | --- |
| `0` | 空串 | 新收下，写成已完成 |
| `0` | `ALREADY_SET` | 已经是同一个号，写成已完成 |
| `7` | 空串或 `ALREADY_SET` | 重复 `cmdId` 的缓存成功结果，写成已完成 |
| 其他 | 例如 `BASE_ID_CONFLICT` | 保持待确认，下次仍发原来的号 |

`nodeId` 必须在编号表里。站号用表里这座站的号核对，不从结果正文里再读一个站号。对不上时不改状态。

```text
mosquitto_sub -h 127.0.0.1 -p 1883 -t 'incoming/command/xbox/+' -V mqttv311
```

## 编号规则

编号表在 `config/base_ids.conf`。程序启动时读取。文件不存在就从 `next_id 1` 开始。

```text
next_id 4
1 rx-1 confirmed
2 rx-2 pending
3 rx-3 confirmed
```

`next_id` 是下一个可分配的号。每一行站记录是 `base_id`、`receiver_id`、状态。状态是 `confirmed` 或 `pending`。`#` 开头的行是注释。

第一次见到某座站的 `nodeId` 时占用当前 `next_id`，状态为 `pending`，然后 `next_id` 加 1。号写入文件后不再修改，也不回收。这座站以后换位置，仍然是原来的号。

后来新出现的 `receiver_id` 才取新的 `next_id`。暂时不在报文里的站留在表里，不把后面的站往前顶。

认站只用 `receiver_id`。坐标只用来解算。

## 解算用哪些号

三站固定用已完成的 1、2、3。1 是 A，2 是 B，3 是 C。

双站不固定 1 和 2。已完成的站里，坐标不是全 0、斜距不是 0，才算本轮有效。有多座有效站时，取 Y 坐标之差的绝对值最大的两座，站号较小的是 A，较大的是 B。Y 差相同则取站号较小的那一对。某一座本轮没有斜距、斜距为 0，或坐标全为 0 时，不进入这次比较。有效站不足两座时不发 `sbl/position`。

斜距取这台设备测量里 `used` 和 `los` 都为真、且不是 0 的 `rangeMm`。还没完成的站不参与这次选择。

三站时，某一号还是 `pending`，或本轮没有这座已完成站的斜距，本条不发 `sbl/position`。终端打印缺的是哪一座。分配请求照常发。
