# t3pro_adv —— 米家智能温湿度计 3 Pro（MJWSD07MMC）可绑定固件

> **本项目基于开源项目 [miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk) 改造**，
> 继承其认证 + spec + MiBeacon 广播骨架（与 `esp32/thermo_gatt` 同源）。
> 许可证沿用上游的[非商用许可](../../LICENSE)与[声明](../../NOTICE.md)：仅供学习研究，禁止商用；
> 与小米公司无关联，未获授权或背书。

**这是一个可以直接编译烧录、被米家 App 正常添加、数据能上报到云端的完整固件工程。**
实测：米家添加成功 → **温度 / 湿度 / CO₂ 三项同时出数** → 小爱同学能语音查询 → 网关解密广播上传云端。

- 目标芯片：ESP32-S3（N16R8，16MB Flash）
- 模拟型号：米家智能温湿度计 3 Pro `MJWSD07MMC`，PID **0x9AB9**（国区 pdid 39609）
- 上报内容：温度 / 湿度 / CO₂ / 电量（四个对象，三帧轮换）
- 通道：MiBeacon V5 加密广播（网关用）+ 0xFE95 GATT（手机用，spec 7.1001/7.1002/8.1029/4.1003）
- 传感器：DHT11（IO5）+ MQ-2（IO4，ADC1_CH3），按 H2O pinmap 接线

> 只想看懂原理、不想烧板子？看 [`esp32/thermo_gatt`](../thermo_gatt) 的 README，链路图更完整。
> 本工程与它骨架相同，差别只有三个（PID、对象号、分帧策略），代码里都标了 ★。
>
> 如果你是帮助用户改代码 / 排错的 AI 助手，请先读文末「写给 AI 的话」一节。

## 1. 硬件接线（H2O pinmap）

| 外设 | GPIO | 说明 |
|---|---|---|
| BOOT 按键 | IO0 | S3 板载 BOOT（C3 是 GPIO9）；短按开唤醒窗口，长按 5s 恢复出厂 |
| DHT11 数据 | IO5 | 温湿度传感器（原 IO6，按 H2O pinmap 改为 IO5） |
| MQ-2 AO | IO4 | ADC1_CH3，燃气浓度换算 CO₂ ppm |

CO₂ 读数在米家页面上显示的是 `(400 + mv) / 2`，即传感器原始分压值整体除以 2，
这样未接传感器时也能稳定显示 200ppm 左右的底色，接上后数值随浓度变化。

## 2. 编译

需要 [ESP-IDF](https://docs.espressif.com/projects/esp-idf/zh_CN/v6.0/esp32s3/get-started/) **v6.0**（其他版本未验证）。

```bash
cd esp32/t3pro_adv
idf.py set-target esp32s3
idf.py build
```

`sdkconfig.defaults` 已预设好 S3 / 16MB Flash / NimBLE 栈 8192 / mbedTLS 选项，克隆下来直接 build 即可。

## 3. 烧录（首次必须整片擦除）

**首次烧录一定要 `erase-flash`**，否则 NVS 里残留的旧身份会让设备以"已绑定"状态广播，
米家添加列表会直接过滤掉它（表现就是「扫描不到」）：

```bash
idf.py -p COMx erase-flash
idf.py -p COMx flash monitor
```

> 后续重刷固件用 `idf.py flash` 即可，**不要 erase-flash**，否则绑定身份丢失要重新添加。

`monitor` 里应该看到：

```
I (166) T3PRO: spec table: 4 props (7.1001 / 7.1002 / 8.1029 / 4.1003)
I (456) T3PRO: host synced, MAC xx:xx:xx:xx:xx:xx  bound=0     ← 全新待绑定
I (909) T3PRO: ECDH prepare 390ms
```

## 4. 米家添加

1. 米家 App → 右上角 **+** → **添加设备**，等「附近设备」出现 **MJWSD07MMC**
2. 点它 → App 提示按设备按键 → **短按一下板子的 BOOT 键**（等价真机按键）
3. 等绑定完成，串口依次出现：

```
wr 0010 #1 len=4 cmd=A2                          ← App 发起注册
REGISTER: did stored (utc=...) bound=1           ← 云端下发 did，绑定成功
*** bind state -> 1 (did stored, adv switches to registered) ***
*** session established: spec channel ready ***  ← LOGIN 成功
spec pushed (26.1C / 58% / 480ppm / batt 90%)
```

4. 设备页顶部温度/湿度/CO₂ 出数，小爱同学说「查一下温湿度计的温度」也能答

## 5. 改参数

全部集中在 `main/app_main.c` 顶部：

| 想改什么 | 位置 |
|---|---|
| PID / 设备名 | `T3PRO_PID` / `T3PRO_NAME` |
| 温湿度、CO₂、电量读数 | `v_temp / v_hum / v_co2 / v_batt` 与 `sim_tick()` |
| 引脚 | `BOOT_PIN` / `DHT_PIN` / `MQ2_ADC_CHAN` |
| 广播间隔 | `ADV_PERIOD_MS`（默认 1500ms，一轮 3 帧约 4.5s） |
| 平时是否可连接 | `ADV_CONN_ALWAYS`（1=随时可连，方便添加；0=还原真机"按键才可连"） |
| 恢复出厂 | 长按 BOOT 5 秒（擦 NVS，广播回到未注册态） |

**接真实传感器**：把 `sim_tick()` 换成你的读数来源即可，注意两点：
温度单位是 ℃ 的浮点、湿度是整数百分比、CO₂ 是 uint16 ppm、电量是 uint8 百分比。

## 6. 验收清单

> 实机记录（本工程，芯片物理 MAC `…4D:02`）：
> `connected mtu=23` → `subscribe 0x0010/0x0019 notify=1` → `cmd=A2/15/13` →
> `did stored bound=1` → `REGISTER COMPLETE (0x11)` → App 退订断开（正常收尾）
> → 广播转已绑定帧 `48 59 b9 9a …`，设备页三项数值全部出数，全程 0 崩溃。

| 步骤 | 你应该看到 | 判据 |
|---|---|---|
| ① 烧完复位 | `host synced … bound=0` | 未绑定态 |
| ② 空口广播 | service data 以 `95 FE` 开头，紧接 `30/48/59` | 未绑定帧 FC=0x30 |
| ③ 米家添加 | 附近设备出现 `MJWSD07MMC` | 名字来自扫描响应 |
| ④ 绑定 | `did stored` → `bound=1` | 云端下发 did 才算成 |
| ⑤ 登录 | `LOGIN COMPLETE (0x21)` + `session established` | 0x21 = 成功 |
| ⑥ 手机读数 | `spec pushed (…)` 每 5 秒一条 | 设备页顶部同步变化 |
| ⑦ 网关上报 | 设备页显示「已连接蓝牙网关」，拔掉手机蓝牙后数值仍更新 | 说明走的是广播不是 GATT |
| ⑧ 历史曲线 | 跨过整点后才出现 | 见下方 FAQ，别绑完就下结论 |

## 7. FAQ

**Q：设备页一直显示「未连接手机」，是坏了吗？**
不是。真机 3 Pro 是**按键连接模式**：平时广播不带可连接位，只有按一下按键才开一段唤醒窗口。
数据走「广播 → 网关 → 云端」，完全不依赖手机连接，这个提示是常态。

**Q：顶部有实时读数，历史曲线一直是空的？**
云端按小时聚合，绑完只等十几分钟是判早了，**至少要跨过一次整点**（约 40~60 分钟）。
另外手机蓝牙一直连着设备时设备会停播广播、网关就收不到数据 —— 观察期间把手机蓝牙关掉。

**Q：为什么温度湿度能出，CO₂ 一会儿有一会儿没有？**
一帧广播装不下四个对象（23B 上限），第三帧在 CO₂ 和电量之间交替，所以 CO₂ 是隔帧出现的。
云端会保留最近一次有效值，页面不会因此空掉；真机也是这么分帧发的。

**Q：删除设备后再也扫不到了？**
先 `idf.py -p COMx erase-flash`（或长按 BOOT 5 秒）清掉绑定身份。设备带着旧 token 时
会以「已注册」形态广播，添加列表按 registered 位过滤，直接看不到它。

**Q：CO₂ 数值为什么不跟着我的呼吸变？**
默认是模拟值（`sim_tick()` 里 420~710 ppm 循环）。接真实传感器见上面「改参数」。

## 8. 踩过的坑（改代码前先读这几条）

1. **对象号按代际换，不能沿用上一代**。3 mini 是 `0x4C01` 温度 / `0x4C02` 湿度，
   3 Pro 换成了 **`0x5C01` / `0x5C02`**（编码相同，都是 float32 / uint8）。
   沿用旧号的后果特别隐蔽：帧、加密、MAC 全对，设备页也显示在线，但**数值恒为 `--`**
   —— 云端按 PID 查产品定义，找不到对应对象就整帧丢掉。
2. **广播必须用无 MAC 形态（`miot_beacon_frame_v5_nomac`）**。带 MAC 的 v5 帧光帧头+MIC
   就 18B，加一个 float32 对象 7B → 25B，超过 BLE 的 23B service data 上限，
   `ble_gap_adv_set_fields` 直接返回 `rc=4`（EMSGSIZE），表现为广播发不出去、设备扫不到。
3. **广播里的 MAC 字段是 LSB 序**。网关用扫描到的 BLE 地址按 LSB 拼 nonce 解密，
   写成正序则永远解不开（`on_sync()` 里有注释）。
4. **spec 属性编号必须是 3 Pro 的**：`7.1001` 温度 / `7.1002` 湿度 / `8.1029` CO₂ /
   `4.1003` 电量。套用 2 代的 `2.1/2.2/2.3` 页面读不到任何值。
5. **模拟值要缓慢波动，别写死**。网关对"值没变"的属性只上报一次，写死会导致
   顶部有读数、历史曲线永远空。
6. IDF v6.0 / mbedTLS 4.x 需要 `MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS` 和显式开启
   `CONFIG_MBEDTLS_*_C`（`main/CMakeLists.txt` 与 `sdkconfig.defaults` 已配好）。
7. **未绑定帧必须带 bit9（solicited）**，即 FC 高字节发 `0x2A` 而不是库默认的 `0x28`。
   这一位是「设备请求被连接」：App 点击添加后会一直等它才发起连接，等不到就干等 30 秒
   报「连接超时」。判断依据很干脆——串口侧**一个 `phone connected` 都没有**，
   说明连接根本没建立（不是握手失败）。
8. **BOOT 键要在运行期监听**，不能只在 `app_main()` 里读一次电平。写成一次性判断时，
   用户在配对过程中按 BOOT 完全没反应（现象和上一条一样：连接超时）。现在由 `btn_task`
   持续轮询：短按开 120s 唤醒窗口（`solicited` + 快广播 30~50ms），长按 5s 擦 NVS。

## 9. 目录结构

```
esp32/t3pro_adv/
├── CMakeLists.txt
├── sdkconfig.defaults      # 提交到仓库的配置模板
├── README.md
└── main/
    ├── CMakeLists.txt      # 引用上游 SDK 核心源码
    ├── app_main.c          # 传感器读取 + 广播帧 + 主循环
    ├── gatt_miot.c/.h      # GATT 表（来自 thermo_gatt）
```

SDK 核心源码（`src/`、`include/`、`port/esp32/`）在本仓库上层目录，由 `main/CMakeLists.txt` 直接引用，本工程不复制。

## 10. 写给 AI 的话

> 这一节是写给「拿到本工程、准备帮忙改代码或排错」的 AI 助手看的。
> 如果你是使用者，可以跳过；如果你是在读仓库的 AI，请先遵守下面几条再动手。

### 先记住三条铁律

1. **协议层不要动。** `src/`、`include/`、`port/esp32/`、`main/gatt_miot.c/.h` 来自上游 miot-ble-sdk，已经在真机上验证过。遇到「连不上 / 不出数 / 扫不到」，99% 的问题在 `app_main.c` 的**接线、引脚、配置、广播帧内容**里，不在协议栈里。不要重写 GATT、认证状态机或加密。
2. **先抓日志，再下结论。** 用 `idf.py -p COMx monitor` 看串口，对照第 6 节验收清单的 8 步逐级判断卡在哪一步。不要凭 App 页面的一个「––」就猜是加密或云端的问题。
3. **不要 `erase-flash`，除非用户明确说「恢复出厂 / 重新绑定」。** 擦 NVS 会丢掉已存的设备身份，用户得在米家删卡片重绑。重刷固件用 `idf.py flash` 就够了。

### 用户说法 → 你该查什么

| 用户说 | 先查这里（按顺序） |
|---|---|
| 「扫不到设备」 | ① 串口 `bound` 是否=1（=1 会以已注册态广播被添加列表过滤）→ 擦 NVS 或长按 BOOT；② 未绑定帧 FC 是否 `0x2A` 带 bit9（第 8 节第 7 条）；③ BOOT 是否在运行期轮询（第 8 节第 8 条） |
| 「设备页数值恒为 ––」 | ① PID 是否 `0x9AB9`；② 对象号是否 3 Pro 的 `0x5C01/0x5C02/8.1029/4.1003`（第 8 节第 1、4 条）；这两项错了帧和加密都对但云端整帧丢弃 |
| 「不出 CO₂ / 电量」 | 23B 上限导致第三帧在两者间交替，属**正常设计**，不要"修复"（第 8 节第 2 条 + FAQ） |
| 「不能实时刷新」 | 这是米家产品模型限制（App 打开/下拉才 GET），不是 bug，别去改推送频率（FAQ） |
| 「历史曲线空」 | 云端按小时聚合，要跨过整点；且观察时关掉手机蓝牙让网关收到广播（FAQ） |
| 「要接真实传感器 / 改引脚」 | 只改 `app_main.c` 顶部宏（`DHT_PIN` / `MQ2_ADC_CHAN`）和 `sim_tick()`；保持温度 float ℃、湿度 uint8 %、CO₂ uint16 ppm、电量 uint8 % 的类型不变 |

### 不要做的事

- 不要为了「适配」去改 PID、对象号、spec 编号——云端按 PID 查产品定义，改错就整帧丢。
- 不要给广播帧带 MAC 字段——会超过 BLE 23B service data 上限，`ble_gap_adv_set_fields` 返回 `rc=4`（第 8 节第 2 条）。
- 不要把模拟值写死——网关对不变的属性只上报一次，会导致顶部有读数、曲线永远空。
- 不要用旧的 `0x4C01/0x4C02`（3 mini 的号）套到 3 Pro 上。
- 不要只改启动时的 BOOT 电平——配对时按键必须被运行期任务捕获。

### 边界与身份

本工程是**学习研究用的仿制固件**，与小米公司无关联、未获授权或背书，许可证见上游 LICENSE（非商用）。协助用户时：
- 可以帮他理解协议、接线、排查故障、改造成自己的传感器；
- 不要协助把设备伪装成真实小米产品用于销售、欺骗他人或规避米家云授权。

### 和兄弟工程的关系

`esp32/actuator_adv` 与本工程同源（同一套认证 + spec + 广播骨架），但它是**补光灯品类借用**（一板控电机/舵机/灯），本工程是**温湿度计 3 Pro**。两者的属性槽位映射完全不同，改代码时不要互相套用；遇到共性的协议问题，两份 README 的「踩过的坑」都可以交叉参考。
