# miot-ble-sdk

> ⚠️ **本项目仅供学习与研究，禁止商用**（详见 [LICENSE](LICENSE)）。
> 协议格式来自对米家 App 与 BLE 通信的独立逆向研究，仅作互操作性技术记录。
> **与小米公司无关联，未获授权或背书**；`MIoT`/`米家` 为其商标，此处仅作描述性指称。
> 使用前请阅读 [NOTICE.md](NOTICE.md)（用途边界与禁止行为）。
>
> **本项目不含、也不需要任何 hook / Xposed / Magisk / LSPatch 模块，不修改、不注入
> 米家 App。** 设备能否被接受，只取决于设备端协议是否正确；用户路径上只有
> **官方原版 App**。仓库内开源的两个 ESP32 工程（见[设备清单](#设备清单)）
> 均可直接编译烧录，无需任何模块。

米家（MIoT）BLE Spec v2 设备端 SDK —— 纯 C11 协议核心 + NimBLE/mbedTLS 移植层，
配套两个从真机逆向验证、可直接烧录的 ESP32-S3 工程。

核心价值：**所有协议格式均通过米家 App 反汇编（com.miot.spec 包 ud5/gyb/kt4 解析器）+ 空中抓包互证实测验证**，包括多个公开资料从未记载、决定 App 能否解析帧的关键格式细节（见 [docs/protocol.md](docs/protocol.md) §4.2）。

```
┌──────────────────────────────────────────────────────────┐
│  你的产品逻辑（本项目：温湿度计 3 Pro / 一板三用补光灯）      │
├──────────────────────────────────────────────────────────┤
│  miot_profiles 已验证设备档案（见下方设备清单的 2 个工程）      │
│  miot_beacon   MiBeacon v5 加密广播帧（不建连接的传感器）      │
├──────────────────────────────────────────────────────────┤
│  miot_device   组合层：加密通道+分派+属性表+主动上报           │
│  ├─ miot_spec   Spec v2 明文帧编解码（纯函数，可host测试）     │
│  ├─ miot_props  属性表驱动执行器（get/set 自动处理）           │
│  ├─ miot_ag2    ag2 可靠传输层（START/ACK/DATA 分帧）         │
│  └─ miot_crypto 加密抽象（RC4/HKDF/ECDH/AES-CCM，后端可替换）  │
├──────────────────────────────────────────────────────────┤
│  miot_auth     标准认证（REGISTER 绑定 + LOGIN 会话密钥）      │
├──────────────────────────────────────────────────────────┤
│  miot_port  移植层接口（notify / 时间 / RNG / 日志）           │
├──────────────────────────────────────────────────────────┤
│  平台：ESP32-S3 + NimBLE + mbedTLS（本仓库工程所用）           │
└──────────────────────────────────────────────────────────┘
```

## 特性

- **零依赖核心**：纯 C11，不依赖 OS、BLE 协议栈、加密库
- **加密后端可替换**：`miot_crypto_ops_t` 函数指针对接 mbedTLS / OpenSSL / 任意实现（参考 [port/esp32](port/esp32)）
- **host 单元测试**：用空中抓包实证帧做黄金样本，`cmake && ctest` 即可验证
- **表驱动属性**：注册一张 `miot_prop_t` 表，get/set 自动处理（类型转换/范围夹取/权限校验/副作用回调）
- **完整认证链路**：REGISTER（ECDH P-256 + 绑定）与 LOGIN（纯对称 HKDF）状态机全部内置

## 目录结构

```
include/miot_ble/   SDK 公共头（auth / device / spec / props / ag2 / crypto / beacon / profiles / port）
src/                对应实现（纯 C11，无 OS 依赖）
port/esp32/         ESP32 + NimBLE + mbedTLS 移植参考
esp32/t3pro_adv/    工程①：温湿度计 3 Pro（广播型）
esp32/actuator_adv/ 工程②：一板三用补光灯（spec 直连型）
examples/           协议演示（host 编译，打印帧/解析结果）
test/               黄金样本单测（样本即真机抓包）
tools/              build_all.sh（全量编译门禁）/ read_serial.py / serial_tap.py
docs/               protocol.md（协议）/ testing.md（实机验收 + 踩坑）
docs/mesh-ref/      BLE Mesh 参考资料 + provisioning/（配网协议逆向笔记 7 篇）
tools/mesh/         mesh 侧工具：多帧重组熵分析 / btsnoop 解析 / 私钥派生验证
```

## 快速开始

### 只想验证协议（不需要硬件）

```bash
cmake -B build && cmake --build build && ctest --test-dir build
./build/example-thermometer    # 打印一帧 properties_changed
```

### 烧到板子上（两个工程二选一）

两个工程都基于 **ESP32-S3（16MB Flash）**，`sdkconfig.defaults` 已把目标芯片、
NimBLE 栈（8192）、mbedTLS 等全部预设好。装好 ESP-IDF **v6.0**（`idf.py --version` 能出版本号）后：

```bash
# 工程① 温湿度计 3 Pro（广播型，MiBeacon）
cd miot-ble-sdk/esp32/t3pro_adv
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor          # Windows 写 COMx，macOS/Linux 写 /dev/tty.usbmodem*

# 工程② 一板三用补光灯（spec 直连型）
cd miot-ble-sdk/esp32/actuator_adv
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

> **工程①首次烧录需整片擦除**：`idf.py -p COMx erase-flash`；工程②及两者后续重刷
> 只用 `idf.py flash`，**不要 erase-flash**，否则绑定身份丢失要重新添加设备。

`monitor` 里应该看到（以工程①为例）：

```
I (456) T3PRO: host synced, MAC xx:xx:xx:xx:xx:xx  bound=0     ← 全新待绑定
I (909) T3PRO: ECDH prepare 390ms
```

`bound=0` → 设备处于未绑定广播状态，App 能扫到；绑定成功后变 `bound=1`，
App 建立会话后打印 `session established`。三态的含义见 [docs/troubleshooting.md](docs/troubleshooting.md)。

**板载 BOOT 键**（IO0）：工程①短按 = 开按键唤醒窗口（等价真机按键，用于添加设备）；
工程②短按 = 切电机；两者长按 5 秒 = 清 NVS 恢复出厂。

绑定 + 会话建立时，串口按这个顺序打印（每一行都对应一个协议阶段，缺哪行就卡在哪）：

```
ECDH keypair ready                              ← 开机预生成 P-256 密钥
wr 0010 #1 len=4 cmd=A2                          ← App 发起注册
REGISTER: did stored (utc=...) bound=1           ← 云端下发 did，绑定成功
*** STD LOGIN COMPLETE (0x21 on 0x0010) ***       ← 会话密钥就绪，spec 通道打通
*** session established: spec channel ready ***
```

遇到问题先看 [docs/troubleshooting.md](docs/troubleshooting.md)，
别改 App、别装模块——那不在本项目的路径上。

### 最小设备代码

SDK 的用法与具体设备无关：初始化认证层 → 注册属性表 → GATT 写回调转发 → 主循环 `poll`。
两个工程都是这个骨架，完整可运行代码见各自的 `main/app_main.c`。核心几行：

```c
#include "miot_ble/miot_auth.h"
#include "miot_ble/miot_device.h"

/* 认证层（0x0010 + 0x0019） */
static miot_auth_t auth;
miot_auth_prepare(&auth);                   // 开机预生成 ECDH（约 390ms）

/* 设备层（0x001A）：注册属性表后 spec 自动处理 get/set */
static miot_device_t dev;
miot_device_init(&dev, &port);
miot_device_attach(&dev, props, prop_count, NULL, NULL, NULL);

/* GATT 写回调转发 */
void on_0010_write(const uint8_t *d, size_t n) { miot_auth_on_0010(&auth, d, n); }
void on_0019_write(const uint8_t *d, size_t n) { miot_auth_on_0019(&auth, d, n); }
void on_001A_write(const uint8_t *d, size_t n) { miot_device_on_rx(&dev, d, n); }

/* 主循环 50~100ms 一次 */
miot_auth_poll(&auth, now_ms());
if (miot_auth_is_logged_in(&auth))
    miot_device_set_session_keys(&dev, miot_auth_session_keys(&auth));

/* 属性变化 → 一行代码主动上报（App 实测解析通过） */
miot_spec_value_t v = { .siid = 5, .piid = 1003, .type = MIOT_TYPE_U8, .val.u8 = humidity };
miot_device_send_props_changed(&dev, &v, 1);
```

人类一页纸版本：[QUICKSTART.md](QUICKSTART.md)；让 AI 代劳的版本：[AGENTS.md](AGENTS.md)，
两个工程的 README 里还各有一章「写给 AI 的话」。

## 设备清单

> **范围说明**：本仓库开源两个可直接编译烧录的 ESP32 工程，覆盖两种 BLE 形态——
> **温湿度计 3 Pro** 走 MiBeacon 加密广播（网关解密上云），**一板三用补光灯**走手机 GATT 直连。
> 两者都在米家 Android App 上做过实机验证（扫描添加 → 绑定 → 数据互通），
> 但都**不支持云端下发**（手机不在附近就控制不了）。
> 需要「网关转发 / 小爱语音 / 远程控制」的是 **BLE Mesh** 形态，那是另一套配网与身份校验，
> 本 SDK 不覆盖，协议分析与实测边界见 [docs/mesh-ref/provisioning/](docs/mesh-ref/provisioning/)。
> 两者的完整对比见 [docs/mesh-ref/README.md](docs/mesh-ref/README.md)。

2 个工程，均在米家 Android App 上做过实机验证（扫描添加 → 绑定 → 数据互通）：

- ✅ 实测通过
- 能否用**官方原版 App（无模块、未 root）**添加，逐条对照 → [docs/clean-app-matrix.md](docs/clean-app-matrix.md)
- 逐设备回归步骤与踩坑 → [docs/testing.md](docs/testing.md)

| # | 设备 | 型号 / spec | PID | 通道 | 状态 | 工程 |
|---|------|-------------|-----|------|------|------|
| 1 | 温湿度计 3 Pro | MJWSD07MMC | `0x9AB9` | 广播（按键唤醒） | ✅ 温/湿/CO₂ 三数同出，小爱可查 | [`t3pro_adv`](esp32/t3pro_adv) |
| 2 | 一板三用补光灯（小米汽车磁吸补光灯） | `careco.nlight.o654` | `0x6266` | spec 直连 | ✅ 亮度→舵机 / 色温→板载灯 / 场景→电机与灯 / 电量→湿度，set→回推闭环 | [`actuator_adv`](esp32/actuator_adv) |

**入门推荐**：温湿度计 3 Pro —— 按键唤醒、三数同出，README 里协议与踩坑记录最全，最适合当模板改新型号。

### 两种通道（决定「能不能绑、数据怎么走」）

| 通道 | 建连接？ | 绑定 / 数据路径 | 对应设备 |
|---|---|---|---|
| **广播型** | 否（只在绑定时连一下） | MiBeacon v5 加密广播 → 网关解密上云 | 温湿度计 3 Pro（`t3pro_adv`） |
| **spec 连接型** | 是 | 标准认证（ECDH P-256 REGISTER + HKDF LOGIN）→ spec v2 通道收发 | 一板三用补光灯（`actuator_adv`） |

### 五个必踩的坑

| 坑 | 现象 | 出处 |
|---|---|---|
| **MAC 必须派生** | 直接烧物理 MAC，米家去重后扫不到（像是「设备已被添加」） | [`t3pro_adv` README](esp32/t3pro_adv/README.md) §8 |
| **对象号按代际换** | 用错对象号＝能绑、数据恒为 `--`。3 mini 是 `0x4C01/0x4C02`，3 Pro 换成 `0x5C01/0x5C02` | [`t3pro_adv` README](esp32/t3pro_adv/README.md) §8 |
| **广播帧带 MAC 会超长** | 帧头+MIC+对象超 BLE 的 23B service data 上限，`ble_gap_adv_set_fields` 返回 `rc=4`，设备扫不到 | [`t3pro_adv` README](esp32/t3pro_adv/README.md) §8 |
| **登录通道污染** | 登录帧与 spec 帧混用 0x0019/0x001A，F0 版本交换帧发错通道 → App 1s 断开 | [`actuator_adv` README](esp32/actuator_adv/README.md) §8 |
| **NimBLE 栈要 8192** | F0 帧在 host 任务栈开 ~1.7KB，默认 4096B 直接 stack protection fault，表现为「连接失败」 | [`actuator_adv` README](esp32/actuator_adv/README.md) §8 |

另：**验证时先关掉 App 设备页**——页面打开会占住 BLE 连接，网关收不到广播，会误判「设备不上报」。

## 已知边界（明确未适配）

| 项 | 结论 | 原因 |
|----|------|------|
| **legacy PSK 绑定**（部分老型号） | ⚠️ 已实现·未实测 | 与标准认证**同构**（同一 ECDH P-256，换 `smartcfg-*` HKDF 标签，多一帧 `0x04 dev_sign`）。代码在 `miot_auth`（`MIOT_AUTH_MODE_PSK`，默认 `AUTO` 由启动帧自动判定），`test/test_psk.c` 覆盖状态流转。**缺的是真机验证** → 实测结果请用 [PSK 实测 issue 模板](.github/ISSUE_TEMPLATE/psk-field-test.yml)，串口日志必填 |
| 「手机网络异常」/ `设备绑定账号失败 (104,did=…)` | ⚠️ 见 FAQ | 云端查不到该 did 的产品档案（自造 did、PID 不符、或 92B 帧未解出）。**与网络无关**，见 [docs/troubleshooting.md](docs/troubleshooting.md) Q1 |
| 门锁 / security-chip 类 | ❌ 硬墙 | 云端强制 X.509 芯片证书链（`securityChip=1`），无法借壳 |
| **BLE Mesh 形态**（要云端下发 / 远程控制） | ❌ 硬墙·另开一路 | mesh 配网要求设备用**私钥**签 `pkg4`，服务器验签；私钥产线随机烧录、空口不泄露、派生假设已证伪。协议细节与实测边界见 [docs/mesh-ref/provisioning/](docs/mesh-ref/provisioning/)，要做 mesh 产品只能走官方模组（自带合法证书） |
| 「未连接蓝牙网关」提示 | ⚠️ 环境侧 | 网关/云端设备缓存问题，插拔网关 + 重启 App 可解；固件侧无拒连记录（多台复现） |
| 3 Pro「未连接手机」/ 手机连不上 | ℹ️ 正常设计 | 真机 3 Pro 是**按键连接模式**：平时不发可连接广播，只有按键后才置 `solicited=1` 开 120s 唤醒窗口。App 平时显示「未连接手机」是常态，数据走广播→网关，**不依赖手机连接**；`t3pro_adv` 用 BOOT 键等价模拟按键 |
| App 打开设备页即重启（`MEPC=0`） | ✅ 已修 | `MIOT_SPEC_MAX_ARGS=6` 装不下 3 Pro 一次 GET 的 8 个属性，越界写覆盖返回地址。现为 12，且解析层强制钳制 `argc` |
| 补光灯页面控件不全 | ℹ️ UI 模板限制 | 品类页面固定渲染，RW 属性不一定都有控件；7.1 `on` 并入亮度滑块，场景按钮借作 4 态开关。详见 [`actuator_adv` README](esp32/actuator_adv/README.md) |
| 补光灯读数不实时刷新 | ℹ️ 产品设计 | App 只在打开/下拉页面时 GET 并渲染，Notify 推送只 ACK。详见 [`actuator_adv` README](esp32/actuator_adv/README.md) |

## 接口一览

| 模块 | 职责 | 关键 API |
|------|------|----------|
| `miot_port` | 移植层回调 | `send_notify` / `time_now` / `random` / `log` |
| `miot_auth` | 标准认证 | `init` / `prepare` / `on_0010` / `on_0019` / `poll` / `on_disconnect` |
| `miot_device` | 组合层 | `init` / `attach` / `set_session_keys` / `on_rx` / `send_event` / `send_props_changed` |
| `miot_spec` | 帧编解码 | `build_event` / `build_props_changed` / `build_get/set_reply` / `build_action_reply` / `parse` |
| `miot_props` | 属性表 | `miot_prop_t` 注册表 + `find` / `encode` / `apply` |
| `miot_ag2` | 可靠传输 | `rx` / `send`（18B 分帧，512B 重组） |
| `miot_crypto` | 加密抽象 | `set_ops`（hmac/ccm/ecdh 5 原语）+ rc4/mixA/mixB/hkdf/ccm 工具 |
| `miot_beacon` | 广播帧 | `miot_beacon_frame_v5` + 对象编码（`miot_beacon_obj_*`），覆盖广播型传感器 |
| `miot_profiles` | 设备档案 | 设备档案的 init/report 函数（工程见[设备清单](#设备清单)） |

## 已验证的运行环境

- **ESP32-S3 + NimBLE + mbedTLS**（本仓库两个工程所用，米家 Android App 全流程互通：
  扫描添加 → 绑定（REGISTER）→ 设备初始化 → 登录（LOGIN）→ spec 读写 / 广播上报 → App 端解析成功）
- host 单元测试：CMake + CTest（黄金样本即真机抓包）

## 文档

- [esp32/t3pro_adv/README.md](esp32/t3pro_adv/README.md) —— 工程①温湿度计 3 Pro：接线、槽位映射、验收、**写给 AI 的话**
- [esp32/actuator_adv/README.md](esp32/actuator_adv/README.md) —— 工程②一板三用补光灯：硬件控制映射、踩坑、**写给 AI 的话**
- [AGENTS.md](AGENTS.md) —— **给 AI 的执行手册**：装环境 → 建工程 → 编译烧录 → 验收
- [QUICKSTART.md](QUICKSTART.md) —— 人类一页纸
- [docs/troubleshooting.md](docs/troubleshooting.md) —— 排障决策树（104 / 扫不到 / 连不上 / 无数据）
- [docs/clean-app-matrix.md](docs/clean-app-matrix.md) —— 官方原版 App 可绑定矩阵（标准认证 vs PSK）
- [docs/psk-auth.md](docs/psk-auth.md) —— legacy PSK（帧格式 / 已实现的状态机 / 实测开关）
- [docs/protocol.md](docs/protocol.md) —— 协议文档（认证流程 / ag2 / spec v2 帧格式）
- [docs/testing.md](docs/testing.md) —— 实机验证清单与踩坑汇总
- [docs/mesh-ref/](docs/mesh-ref/) —— **BLE Mesh 资料集**：官方接入文档、协议要点汇总、网关侧解析脚本
- [docs/mesh-ref/provisioning/](docs/mesh-ref/provisioning/) —— **BLE Mesh 配网协议逆向笔记**（7 篇）
- [tools/mesh/](tools/mesh/) —— mesh 工具：多帧重组 + 熵值分析、btsnoop 解析、私钥派生假设验证
- [tools/build_all.sh](tools/build_all.sh) —— 一轮编译 `esp32/` 下全部工程的构建门禁，专治「改了共享函数签名、某个工程静默编译不过」
- [.github/ISSUE_TEMPLATE/](.github/ISSUE_TEMPLATE/) —— 实测记录模板（PSK / 标准认证），串口日志必填
- [test/test_spec.c](test/test_spec.c) —— 黄金样本即实测帧
- [test/test_psk.c](test/test_psk.c) —— PSK 状态机单测（帧序列 / 模式分流 / KDF 标签）

## License

非商业许可 —— 仅供学习研究，禁止商用，详见 [LICENSE](LICENSE)。
