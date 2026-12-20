# ESP32-S3 米家 BLE 仿制固件

> 两个可直接编译烧录的工程：**温湿度计 3 Pro**（广播型传感器）和**一板三用补光灯**（GATT 直连），
> 都能被官方米家 App 正常添加、绑定、读写，数据互通。仅供学习研究，禁止商用。

本仓库基于开源项目 [**miot-ble-sdk**](https://github.com/haohaozi328-arch/miot-ble-sdk) 改造，
继承其认证 / spec / MiBeacon 广播协议栈（纯 C11 核心 + NimBLE/mbedTLS 移植层），
本仓库只做**品类借用**和**硬件驱动替换**。

> ⚠️ **仅供学习与研究，禁止商用**（详见 [LICENSE](LICENSE)）。
> 协议格式来自对米家 App 与 BLE 通信的独立逆向研究，仅作互操作性技术记录。
> **与小米公司无关联，未获授权或背书**；`MIoT`/`米家` 为其商标，此处仅作描述性指称。
> 使用前请阅读 [NOTICE.md](NOTICE.md)（用途边界与禁止行为）。
> 不含、也不需要任何 hook / Xposed / Magisk / LSPatch 模块，不修改、不注入米家 App，
> 用户路径上只有**官方原版 App**。

---

## 两个工程

| | ① 温湿度计 3 Pro | ② 一板三用补光灯 |
|---|---|---|
| **目录** | [`esp32/t3pro_adv`](esp32/t3pro_adv) | [`esp32/actuator_adv`](esp32/actuator_adv) |
| **模拟型号** | MJWSD07MMC | 小米汽车磁吸补光灯 `careco.nlight.o654` |
| **PID** | `0x9AB9` | `0x6266` |
| **通道** | MiBeacon V5 加密广播 → 网关解密上云 | 手机 GATT 直连，BLE 广播负责被发现 |
| **实测效果** | 温度 / 湿度 / CO₂ 三数同出，小爱可查 | 一张卡片控电机 / 舵机 / 板载灯并显示湿度、燃气 |
| **详细文档** | [README](esp32/t3pro_adv/README.md) | [README](esp32/actuator_adv/README.md) |

两者都在米家 Android App 上做过实机验证（扫描添加 → 绑定 → 数据互通），
但都**不支持云端下发**（手机不在附近就控制不了）。需要「网关转发 / 小爱语音 / 远程控制」的
是 BLE Mesh 形态，那是另一套配网与身份校验，本仓库不覆盖，见
[docs/mesh-ref/provisioning/](docs/mesh-ref/provisioning/)。

### 工程① 温湿度计 3 Pro

被米家识别为真实的温湿度计 3 Pro，App 里能同时看到温度、湿度、CO₂ 三个读数。

| 外设 | GPIO | 说明 |
|---|---|---|
| BOOT 按键 | IO0 | 短按开按键唤醒窗口（用于添加设备），长按 5s 恢复出厂 |
| DHT11 数据 | IO5 | 温湿度传感器 |
| MQ-2 AO | IO4 | ADC1_CH3，分压换算 CO₂ ppm |

CO₂ 页面读数 = `(400 + 原始分压 mV) / 2`；未接传感器时稳定显示 200ppm 左右。
完整接线、验收清单、FAQ 与踩坑见 [工程 README](esp32/t3pro_adv/README.md)。

### 工程② 一板三用补光灯

烧完板子，米家里就是一台「小米汽车磁吸补光灯」。但 App 上那几个控件实际接的不是灯：

| 你在米家 App 上看到的 | 板上实际干的事 |
|---|---|
| 亮度滑块 | **舵机**（0~180°） |
| 色温滑块 | **板载 WS2812 灯**（2700K 暖黄 → 5000K 冷白） |
| 场景「明亮」 | **电机转** |
| 场景「温馨」 | **开灯** |
| 场景「烛光」 | **关灯 + 电机停** |
| 当前电量 % | **DHT11 湿度** |
| （无控件，仅推送） | 燃气等级（MQ-2） |

这是通过**属性槽位借用**实现的：借用补光灯品类的 spec 属性，把读写回调重新接到自己的硬件上。
一块 ESP32-S3 同时驱动 4 类外设，只需要一个米家设备卡片。接线表、槽位映射、踩坑见
[工程 README](esp32/actuator_adv/README.md)。

---

## 快速开始

需要 [ESP-IDF](https://docs.espressif.com/projects/esp-idf/zh_CN/v6.0/esp32s3/get-started/) **v6.0**，
ESP32-S3（N16R8，16MB Flash）。两个工程的 `sdkconfig.defaults` 已预设好芯片 / Flash / NimBLE 栈 / mbedTLS，
克隆下来直接 build：

```bash
# 工程① 温湿度计 3 Pro
cd esp32/t3pro_adv
idf.py set-target esp32s3
idf.py build
idf.py -p COMx erase-flash      # 仅首次必须整片擦除
idf.py -p COMx flash monitor

# 工程② 一板三用补光灯
cd esp32/actuator_adv
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor    # 不擦 NVS 以保留绑定身份
```

> **烧录要点**：工程①首次必须 `erase-flash`（否则 NVS 残留旧身份会被米家过滤，表现为扫不到）；
> 工程②及两者后续重刷只用 `idf.py flash`，**不要 erase-flash**，否则绑定身份丢失要重新添加。

**米家添加**：App → 右上角 `+` → 添加设备 → 等「附近设备」出现对应型号 → 按提示完成绑定。
工程①在 App 提示按键时**短按一下 BOOT 键**（等价真机按键）；工程②直接走标准认证。

串口出现下面这些行才算绑定完整（缺哪行就卡在哪个阶段）：

```
ECDH keypair ready                              ← 开机预生成 P-256 密钥
REGISTER: did stored (utc=...) bound=1           ← 云端下发 did，绑定成功
*** STD LOGIN COMPLETE (0x21 on 0x0010) ***       ← 会话密钥就绪
*** session established: spec channel ready ***
```

遇到问题先看 [docs/troubleshooting.md](docs/troubleshooting.md) 排障决策树，别改 App、别装模块。

---

## 协议实现

协议栈来自上游 miot-ble-sdk，核心是纯 C11、零依赖，通过米家 App 反汇编 + 空中抓包互证：

- **认证**：REGISTER（ECDH P-256 + 绑定）与 LOGIN（HKDF 会话密钥）状态机
- **加密抽象**：RC4 / HKDF / AES-CCM 五个原语，后端可替换（mbedTLS / OpenSSL）
- **spec v2**：明文帧编解码、属性表驱动 get/set、ag2 可靠传输分帧
- **MiBeacon V5**：加密广播帧 + 对象编码，供不建连接的传感器上报
- **GATT**：12 特征值、0x0010/0x0019/0x001A 通道、F0 版本交换帧

协议细节见 [docs/protocol.md](docs/protocol.md)；已验证的运行环境是 **ESP32-S3 + NimBLE + mbedTLS**
配合米家 Android App 全流程互通。host 单元测试用真机抓包做黄金样本，`cmake && ctest` 即可验证。

---

## 写给 AI 的话

如果你是帮助用户改代码 / 排错的 AI 助手，请先读对应工程的 README 文末「写给 AI 的话」一节
（[工程①](esp32/t3pro_adv/README.md#10-写给-ai-的话) · [工程②](esp32/actuator_adv/README.md#10-写给-ai-的话)）。
三条最重要的铁律：

1. **协议层不要动** —— `src/`、`include/`、`port/esp32/`、`main/gatt_miot.c/.h` 来自上游且已验证。
   遇到「连不上 / 控件无反应 / 读数不出」，问题几乎都在 `app_main.c` 的映射回调、硬件驱动、广播帧内容里。
2. **先抓日志再下结论** —— 用 `idf.py -p COMx monitor` 看 App 下发是否到达
   （`>>> App ...` 日志）。有日志 → 硬件/驱动问题；无日志 → App 没下发（通常是 UI 模板或缓存问题）。
3. **不要 `erase-flash`**，除非用户明确要「恢复出厂 / 重新绑定」。页面连不上时先让用户删米家旧卡片重绑。

---

## 目录结构

```
esp32/t3pro_adv/    工程①：温湿度计 3 Pro（广播型）
esp32/actuator_adv/ 工程②：一板三用补光灯（spec 直连型）
include/miot_ble/   SDK 公共头（来自上游 miot-ble-sdk）
src/                SDK 实现（纯 C11，来自上游）
port/esp32/         ESP32 + NimBLE + mbedTLS 移植层（来自上游）
docs/               protocol.md（协议）/ troubleshooting.md（排障）/ testing.md（验收）
docs/mesh-ref/      BLE Mesh 参考资料（未适配，仅研究）
```

## 文档

- [工程① README](esp32/t3pro_adv/README.md) / [工程② README](esp32/actuator_adv/README.md) —— 各自的完整说明与「写给 AI 的话」
- [QUICKSTART.md](QUICKSTART.md) —— 人类一页纸
- [AGENTS.md](AGENTS.md) —— 给 AI 的执行手册
- [docs/protocol.md](docs/protocol.md) —— 协议文档（认证 / ag2 / spec v2）
- [docs/troubleshooting.md](docs/troubleshooting.md) —— 排障决策树
- [docs/testing.md](docs/testing.md) —— 实机验收清单与踩坑
- [上游 miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk) —— 本仓库的协议栈来源

## License

非商业许可 —— 仅供学习研究，禁止商用，详见 [LICENSE](LICENSE) 与 [NOTICE.md](NOTICE.md)。
