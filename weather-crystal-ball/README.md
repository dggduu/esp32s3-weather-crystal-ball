# example-esp32s3-echomouth-boe18-mini — 雪景球 + 配网/天气/TouchKey

从 `example-esp32s3-echomouth` 移植并扩展的雪景球工程，运行在：

- 开发板：量产版“基于 ESP32S3 的电子水晶球”（ESP32-S3R8，**8 MB Flash + 8 MB Octal PSRAM**；
  默认板级 `snowglobe_prod_board`，Kconfig `Target board` 默认选中，硬件已由
  `E:/project/esp32/test-helloworld` 调试例程验证）。8 MB Flash 中自定义 4 MB app +
  4032 KB littlefs 分区，立牌/文字资源放文件系统。
  旧的最小开发板 + 模块搭建版本保留为 `snowglobe_board`（`config set board snowglobe_board` 切换）
- 屏幕：BOE 1.8" 360x360 ST77916 QSPI（无触摸，已旋转 180°）
- 输入：GPIO6 铜箔 TouchKey（单击 / 长按）
- 应用：ShapoGFX 3D 雪景球 + 动态城市 HUD（GB2312 全量中文点阵字体）+
  Wi-Fi 配网 + mDNS 网页城市管理（中文城市名自动 Geocoding）+ Open-Meteo HTTPS
  天气（中文天气显示）+ 阿里云 SNTP 校时 + **LittleFS 资源文件系统**（立牌 `.sst`
  模型、文字/定时文字 JSON 资源，网页“模型与文件”模块可上传/删除/选择模型与资源）
- ShapoGFX 使用新版 **1.32.0**（`components/shapo-gfx`，v1.32.0 起环境贴图改为
  等距圆柱投影；本工程只使用环境光、未使用 `MaterialFlags::ENV_MAP` 贴图，无需转换
  纹理；如需兼容 1.31 的圆盘投影可设置 `CONFIG_SHAPOGFX3D_ENV_MAP_DISC=y`）

## 启动与配网流程

1. **未配网**：屏幕显示纯白背景、居中黑字网址（无中文/无非 ASCII 字形）：
   - `http://snowglobe.local`
   - `http://192.168.7.1`
2. 设备开启 SoftAP（SSID `SnowGlobe-Setup`，开放网络）并启动 mDNS 主机名
   `snowglobe`、HTTP 80 端口与 captive DNS（任意域名解析到 `192.168.7.1`）。
3. 手机连接热点后打开上述任一网址，进入 Element Plus 风格的配网页面，可扫描
   Wi-Fi 并提交 SSID/密码。
4. 提交后设备先在 APSTA 模式验证连接（15 s 超时）：失败则恢复 AP 并把错误显示在
   页面；成功则写入 NVS、保持 **APSTA**（SoftAP 继续可用，station 获取 IP），屏幕
   切换到雪景球主场景。
5. Station 连接成功后：
   - 启动 **阿里云 SNTP**：`ntp.aliyun.com`（备用 `ntp1.aliyun.com`）；校时后
     HUD 按所选城市天气响应中的 `utc_offset_seconds` 显示该城市当地时间（天气尚未
     到达时先用设备本地时间 CST-8 兜底，未校时显示 `--:--`），雪景球时间槽按该城市
     当地时间及日出/日落自动切换（未校时且无天气时保持 night）。
   - 后台任务立即通过 Open-Meteo 拉取所有城市天气并缓存，之后每 300 s 刷新；页面
     手动“刷新天气”或城市 CRUD 也会触发刷新。
   - mDNS/HTTP 继续在局域网提供服务，访问 `http://snowglobe.local` 打开城市管理页
     （Element Plus 风格）：城市列表、添加/编辑/删除/设为当前、当前天气与逐时预报、
     刷新天气。
6. 若 Flash 中已有 Wi-Fi 凭据，开机直接进入 Station 连接；连接失败会自动回退到
   AP 配网模式并保留错误提示。

## 引脚定义

### 屏幕（`main/boards/snowglobe_prod_board/board_config.h`，量产板）

| 屏幕信号 | ESP32-S3 GPIO |
|---------|---------------|
| LCD_SCK | GPIO15 |
| LCD_D3  | GPIO13 |
| LCD_D2  | GPIO12 |
| LCD_D1  | GPIO11 |
| LCD_D0  | GPIO10 |
| LCD_CS  | GPIO14 |
| LCD_RST | GPIO9 |
| LCD_BLC | GPIO7 |
| PWR_SCR_EN | GPIO8（**低电平导通**，Q2 P-MOS） |

无 PCA9539：CS/RST/BLC/PWR_EN 全部直连 GPIO；QSPI 默认 40 MHz；面板方向
`BSP_LCD_MIRROR_X=1`、`BSP_LCD_MIRROR_Y=1`（180°）；背光 Q1 NPN 高电平点亮。
量产板与旧开发板唯一屏幕差异：`BOARD_SCR_PWR_EN_ON_LEVEL=0`（旧板为 1）。

### Key 抽象与 TouchKey（`main/key/` + `main/keys/touchkey/`）

- `main/key/include/key.hpp` — 通用按键抽象 `key::Key`：后端只报告消抖后的原始按下状态
  （`samplePressed()`），基类统一做手势解码（`poll()` / `takeEvents()`），输出
  `SHORT` / `LONG`（默认 800 ms）/ `LONG3S`（默认 3000 ms）/ `RELEASE` 事件位。
- `main/keys/touchkey/key_touchkey.{hpp,cpp}` — TouchKey 后端 `key::touchKey()`，封装
  `components/touchkey`（GPIO6 铜箔，`touch_sensor_lowlevel + touch_button + iot_button`）。
  板级代码只依赖 `key::Key`，不再直接调用 `touchkey_*`。
- 调好的硬件参数写在各自板子的 `board_config.h`：
  `BOARD_KEY_THRESHOLD`（归一化阈值 counts）、`BOARD_KEY_DEBOUNCE_ACTIVE` /
  `BOARD_KEY_DEBOUNCE_INACTIVE`（FSM 消抖帧数）、`BOARD_KEY_LONG_MS` /
  `BOARD_KEY_LONG3S_MS`（手势时长）；板子 `run()` 里组装 `key::Config` 并 `key_->init()`。
- 调参流程：用 `E:/project/esp32/project-test-s3-touch`（`tools/touch_tuner.py` 实时波形 /
  校准向导 / Wi-Fi 影响测试）调好阈值与消抖后，点“导出参数(复制到剪贴板)”（CLI：`--export`
  打印到标准输出），得到 `BOARD_KEY_THRESHOLD` / `BOARD_KEY_DEBOUNCE_ACTIVE` /
  `BOARD_KEY_DEBOUNCE_INACTIVE` 三个宏，粘贴到对应板子的 `board_config.h` 后重新编译即可。

手势判定（`key::Key::poll()`，时长来自 `BOARD_KEY_*`）：

| 事件 | 判定条件 | HUD 隐藏（默认） | HUD 显示时 |
|------|----------|------------------|------------|
| 短按 | 按住 < 800 ms 后松开 | **无反应** | 切换下一个城市（仅天气功能开启；Snow-only / 关闭天气无城市 HUD，无动作） |
| 长按 | 按住达到 800 ms（触发一次） | **显示 HUD** | 无动作（供继续按住到 3 s） |
| 长按 3 s | 持续按住达到 3000 ms | 已由 0.8 s 打开 HUD 的那次按住不会误触校准 | **IMU 校准**（0.8 s 重估陀螺零偏 + 视角平滑归零） |
| 自动退出 | HUD 内 6 s 无任何按键操作 | — | 自动隐藏 HUD |

任何按键/松开动作都会重置 6 s 空闲计时。配网白屏阶段不响应按键。
串口调试命令：`cam` 查看当前视角角/零偏/静止状态，`cam reset` 归零视角。

### 电池电压（量产板，基础功能）

- 电路：`VBAT — R9 100k — GPIO4 (BAT_ADC) — R12 100k — GND`，1:1 分压（VBAT = 2 × 引脚
  电压），C26 100nF；GPIO4 = ADC1_CH3，12 dB 衰减，eFuse 曲线拟合校准（失败回退 raw 换算），
  每次 8 次平均。引脚/分压比定义在 `main/boards/snowglobe_prod_board/board_config.h`
  （`BOARD_BAT_*`）。
- 板级 API：`board::Board::batteryVoltage(float &volts)`（门面 `board::batteryVoltage`，
  平台层 `platform::batteryVoltage`）；量产板实现 ADC 采样，旧开发板无电池检测返回 false。
- 应用：`app::update()` 每 2 s 采样一次，`app::batteryPercent()` 按 1S 锂电 3.3 V=0 %、
  4.2 V=100 % 线性换算，推送到 HUD 顶部居中显示电池图标 + 百分比（≤35 % 黄色，≤15 % 红色）；
  无电池板子自动隐藏。串口在首次读到或电压变化 ≥0.05 V 时打印
  `snowglobe: battery x.xx V (NN%)`（≤15 % 追加 `[LOW]`）。
- 背光与待机：背光由 GPIO7 LEDC PWM（10-bit 5 kHz）控制，开机/唤醒时保持熄灭，等首帧
  画面绘制完成后才开始逐渐亮起（约 0.8 s 淡入）；电量低于
  `CONFIG_SNOWGLOBE_BACKLIGHT_LOW_BATTERY_PCT`（Kconfig，默认 25 %）时背光平滑降到 30 %，
  恢复后回到 100 %。`CONFIG_SNOWGLOBE_STANDBY_MODE`（Kconfig，默认关闭）开启后，10 分钟
  无 TouchKey 操作会关闭背光/屏幕并进入 deep sleep，TouchKey（GPIO6 触摸通道）配置为
  deep sleep 唤醒源，触摸唤醒后重启并再次淡入背光。

### IMU（`main/boards/snowglobe_prod_board/board_config.h`，量产板）

| 信号 | GPIO |
|------|------|
| IMU_SDA | GPIO17 |
| IMU_SCL | GPIO18 |
| IMU_INT | GPIO16（预留，当前轮询） |

`main/imu` 提供 `ImuDevice`/`ImuDriver`/`DriverDescriptor` 抽象；量产板
`main/boards/snowglobe_prod_board/imu_lsm6ds3trc` 直接驱动板载 LSM6DS3TR-C
（I2C 地址 0x6A，WHO_AM_I 0x6A，104 Hz，±4 g / ±500 dps），旧开发板
`main/boards/snowglobe_board/imu_mpu6050` 封装 `espressif/mpu6050`（兼容 WHO_AM_I
0x68/0x70/0x71/0x73）。两者只使用三轴加速度/陀螺仪/温度/量程/I2C 轮询这一公共能力。
倾斜改变雪花重力方向、摇晃触发飞雪；陀螺仪驱动环绕观察（Orbit Camera）视角。
IMU 在板上的安装方向属于板级配置，写在各自 `board_config.h` 的
`BOARD_IMU_AXIS_X/Y/Z` 里（见下文）。量产板另预留 MAX98357A I2S 功放
引脚（BCLK=41 / LRCLK=42 / DOUT=40 / SD_MODE=39 / PA_EN=1 低有效，当前应用未使用）。

### IMU 安装方向（板级 `board_config.h` 的 `BOARD_IMU_AXIS_X/Y/Z`）

- 每块板在自己目录的 `board_config.h` 中定义 3 个宏，分别指定指向**屏幕右 (+X) /
  屏幕上 (+Y) / 屏幕外 (+Z)** 的原始 IMU 轴：`+1/+2/+3` = 原始 `+X/+Y/+Z`，
  `-1/-2/-3` = 原始 `-X/-Y/-Z`（`0` 非法；三个绝对值必须互不相同，非法配置回退
  默认值并打印日志）。
  - 量产板 `main/boards/snowglobe_prod_board/board_config.h`：`2 / 1 / -3`
    （LSM6DS3TR-C 贴在 PCB 背面并旋转 90°：raw X 指屏幕上、raw Y 指屏幕右、
    raw -Z 指向屏幕外朝向观看者）。
  - 旧开发板 `main/boards/snowglobe_board/board_config.h`：`1 / 2 / 3`
    （raw X 右、raw Y 上、raw Z 向外）。
  - `main/imu/include/imu_orientation.hpp` 通过 `__has_include("board_config.h")`
    取当前选中板子的定义（`main/CMakeLists.txt` 只把选中板子目录加入 include 路径），
    不再有全局 Kconfig 选项。
- 固件据此得到正交矩阵 R（raw → 屏幕机体坐标系 B），并让 `main/imu` 的
  `AxisMapping` 使用 `sample = -R·raw`：加速度计样本直接是屏幕坐标下的重力方向，
  雪花倾斜/惯性力自动跟随安装方向；`OrbitController` 的安装矩阵取 `-det(R)·I`
  （默认 `diag(-1,-1,-1)`），把陀螺仪角速度转到 B 系供偏航/俯仰积分，渲染层无需知道
  IMU 的安装方式。实现见 `main/imu/include/imu_orientation.hpp`，启动日志打印
  `board: IMU orientation axes (...) signs (...) det ...`。
- 换方向：直接改对应板子的 `board_config.h` 后重新编译。

### IMU 环绕相机（`main/app/orbit_camera.hpp`）

- 去掉原固定往复摆动（`CAM_YAW * sin(...)`），相机以 `lookAt(eye, CAM_TARGET)` 环绕
  目标点旋转，世界本身不转；水平（偏航）由左右转动设备驱动，垂直（俯仰偏移）由上下
  倾斜驱动。
- 参数（`OrbitParams`）：水平/垂直灵敏度 1.0，水平限幅 ±45°，垂直限幅 ±30°，中心死区
  0.5°，低通时间常数 75 ms（均满足给定区间）。响应为**线性 + 硬限位**：角度到达
  ±L 时直接钳制在边界并保持（不再使用柔和逼近曲线），继续同向转动不会越过，
  反向转动立即离开限位（累计角度本身也被钳制，无 windup）。
- 控制链路：陀螺仪角速度 → 3×3 安装矩阵 `mount`（由上面的 Kconfig 方向推导，默认
  `diag(-1,-1,-1)`）→ 机体角速度 → 积分（角度在 ±限幅处硬钳制）→ 死区/灵敏度 → 硬限位
  → 指数低通。**不使用加速度计做俯仰绝对参考**：加速度计只参与静止检测和零偏学习，
  因此转动设备不会产生把视角拉回/回弹到顶部的恢复力；单帧积分 dt 上限 50 ms，
  防止卡顿跳变。
- 陀螺仪零偏与漂移：开机前 1.2 s 静止自校准（期间视角保持 0，完成后不跳变）；静止
  检测（校正后角速度模长 <0.055 rad/s、加速度波动 <0.08 g 并持续 0.3 s）；静止时按
  τ≈1.5 s 缓慢更新零偏，运动时冻结零偏；手动长按 3 s 归零采用最小急动度平滑过渡
  （0.4 s，起止速度为 0，无角度跳变）。
- 性能：整条更新链路为 **Q16.16 定点运算**（`int32` 存储、`int64` 中间量），零堆
  分配；输入边界把浮点采样转成 Q16.16，输出接口再转回弧度/角度。更新路径中没有
  浮点三角/指数/开方：指数用折半后的 Padé [2/2] 近似，限位为整数 clamp。不改变 3D
  光栅化负载（反而少画了底部指示胶囊）。
- 串口调试：`gyro GX GY GZ`（rad/s）注入模拟陀螺仪数据，`cam` / `cam reset`。
- 天空盒（`buildSkyMesh`）：按**世界固定方向、无穷远**渲染，只有相机旋转会让天空在
  屏幕内移动，且移动角等于相机旋转角（不再使用之前偏航 0.3 倍 / 俯仰 0.25 倍的
  缩放“视差”，也没有平移视差）。
  - 天空渐变在每帧的相机朝向幕布（距眼 `SKY_D=20`，仍小于 `CAM_ZFAR`）上分 12 条带，
    每条带的颜色由该屏幕射线对应的**世界仰角**经 `lyFromWorldEl()` 采样 `skyColorAt`
    得到：默认机位下与原渐变逐点一致，相机俯仰时整条渐变按完整角度上下移动。
  - 太阳/月亮、星星、云按默认机位定义的固定世界方向（`skyDirection(az,el)`）建立；
    每帧只用相机旋转基（前/右/上）投影到朝向幕布上，不读取相机位置，因此环绕相机
    平移时不会产生天空视差。星星在可到达的仰角/方位范围内按世界位置分布（200 个
    候选，仅投影可见的，最多 36 颗）；60 个云槽按方位/仰角世界分布并缓慢漂移，可见
    候选里均匀挑选当前覆盖度对应的数量（最多 5 朵）。
  - 幕布始终覆盖整个屏幕 FOV（`halfX/halfY = SKY_D*tan(FOV/2)*1.12`），所以任意
    允许的 `camElev_`/`camYaw_` 下玻璃内都有天空；不再需要旧版按 FOV 动态延伸幕布
    上下边缘的逻辑（旧版在固定幕布越界时曾露出旧帧像素）。
  - 顶点预算：`MAX_SKY_V=416`、`MAX_SKY_I=1024`（渐变 48/72 + 最多 36 颗星 144/216
    + 月亮 43/120 + 5 朵重云 175/450 = 410/858，均留有余量）。

### 粒子惯性扰动力模型

- 力平衡（单位质量）：`dv/dt = gravity + shake_force - drag*v`（外加风场漂移项），
  按实际帧间隔 `dt` 精确指数积分（指数阻尼因子 `exp(-drag*dt)`，`dt` 仅封顶 0.1 s 防穿模，
  正常帧直接使用真实帧间隔）。雪花、雨滴、花瓣/落叶三类 3D 粒子统一受 `Perturb` 作用。
- `gravity`：场景重力强度与方向（下落速度随重力乘子缩放，重力方向随 IMU 倾斜改变）。
- `shake_force`：由 IMU 计算的惯性扰动力。板级加速度为重力向量（g），慢均值（τ=0.6 s）
  作为重力基线，瞬时差值 `a - a_slow` 即设备线加速度产生的惯性力（运动右移粒子滞后左移），
  映射到 3D 世界坐标后按 40 ms 时间常数平滑，平衡速度偏移为 `shake_force / drag`；剧烈惯性
  力还会增加雪团湍流能量。IMU 失效时惯性力快速衰减为 0。
- `drag`：空气阻力系数（基准 1.7 s⁻¹，`Perturb::drag` 可调，雨滴/花瓣按各自终端速度比例缩放）。
- 粒子生命周期：雪花/雨滴/花瓣与落叶改为紧凑池 + 每帧限量的追加式生成；目标数量随天气
  平滑过渡（`snowLoad_`/`rainLoad_`/`seasonLoad_`），不再全池扫描找空位，也不再把碰到
  地面或玻璃的粒子瞬移回顶部。粒子落下、出界或天气转晴时原地淡出，生成时从顶部淡入，
  因此粒度变化不会造成跳变或卡顿。

### Kconfig 配网（`CONFIG_SNOWGLOBE_FEATURE_PROVISION`）

- `main/Kconfig.projbuild` → `Feature switches` → `Wi-Fi provisioning (SoftAP portal, white URL screen)`（默认开启）。
- **依赖天气或时间**：Kconfig `depends on SNOWGLOBE_FEATURE_WEATHER || SNOWGLOBE_FEATURE_TIME`。
  仅 Snow-only / 关闭天气 且 Time（NTP）关闭时，配网选项隐藏并强制关闭（`features.hpp` 同样兜底）。
- 关闭配网时：开机直接进入主场景（不显示白色配网页 / Connecting，不等待 Wi-Fi），
  不启动 SnowGlobe-Setup SoftAP、captive DNS 与 `/api/scan|provision|reprovision` 路由；
  已保存的 Wi-Fi 凭据仍可用于 station 连接（网页管理）。

### Kconfig 测试模式（`CONFIG_SNOWGLOBE_TEST_MODE`）

- `main/Kconfig.projbuild` → `SnowGlobe Application` → `Test mode: demo cities, weather
  types and time slots`（`menuconfig` 勾选后保存；默认关闭）。也可用
  `idf.py menuconfig` 开启后执行 `build.ps1` 编译烧录。
- **依赖天气与时间功能**：`SNOWGLOBE_TEST_MODE` 在 Kconfig 中同时 `depends on
  SNOWGLOBE_FEATURE_WEATHER` 和 `SNOWGLOBE_FEATURE_TIME`。天气来源选择 Snow-only
  或 Disabled（关闭天气显示）、Weather 功能关闭，或 Time 功能关闭时，选项隐藏并
  强制关闭；没有联网功能时不需要测试模式。`features.hpp` 同样做 `TEST_MODE=0`
  兜底。CLI 中开启 `test-mode` 会自动打开 weather 和 time；关闭 weather / time
  或开启 `snow-only` 会自动关闭 `test-mode`。
- 开启后开机直接进入主场景（跳过配网白屏 / Connecting，不等 Wi-Fi），内置 **8 个演示
  城市**，覆盖 8 种天气（晴、多云、阴、雾、雨、雷暴、大雪、小雪等，各城市不同）与全部
  4 个时间段（黎明 dawn、白天 day、黄昏 dusk、夜晚 night）；不写 NVS、不依赖网络缓存。
- HUD 中短按循环切换演示城市，主场景天气与时间段平滑跟随所选演示城市；IMU 视角与
  惯性粒子在测试模式下照常工作。测试数据通过 `Hud::setTestCities()` 注入，与真实城市列表隔离。
- 测试模式 HUD 与天气模式一致：显示演示城市名、逐时天气行和底部城市指示点。Snow-only /
  Weather disabled 模式没有城市/天气 HUD（只保留电池；Time 开启时再加时钟，且在屏幕居中），
  也不能切换城市（短按、串口 `hud next/prev/city`、网页“设为当前”均禁用）。真实天气模式下
  城市名和指示点按当前城市数量以屏幕中心 `CX=180` 居中排布：
  `startX = CX - 0.5 * step * (count - 1)`。
- 测试模式季节编译选项：`CONFIG_SNOWGLOBE_TEST_MODE=y` 时 `main/Kconfig.projbuild` 会
  出现 `Test-mode season` 选择（`SNOWGLOBE_TEST_SEASON_SPRING/SUMMER/AUTUMN/WINTER`），
  默认 **Winter**（与正常启动默认一致）。选定的季节在 `app::setup()` 里以
  `globe.setSeason(..., true)` 立即生效（地面贴图、积雪/植被色调、花瓣/落叶粒子一并
  按该季节初始化）；测试模式启动日志会打印 `season <name>`。运行时仍可用串口
  `season spring|summer|autumn|winter|next` 临时切换。

### Kconfig 功能开关（天气 / 时间）

`main/Kconfig.projbuild` → `SnowGlobe Application` → `Feature switches`：

- `CONFIG_SNOWGLOBE_FEATURE_WEATHER`（默认 `y`）：Open-Meteo 拉取、HUD 逐时预报、
  雪景球使用真实天气。关闭后不发起天气请求（网络任务不刷新、`/api/refresh` 返回
  `天气功能已关闭`），HUD 隐藏城市名、底部 4 行天气与城市指示点（无城市 UI，也不能
  短按切城市，`/api/cities/select` 返回 `天气功能已关闭，无法切换城市`），雪景球使用
  内置默认天气（`defaultWeather()`：晴 12 °C），管理页对应列显示“天气功能已关闭”。
  配网、城市列表与城市增删（含候选查询）仍可用。
- `CONFIG_SNOWGLOBE_FEATURE_TIME`（默认 `y`）：SNTP / HTTP Date 校时、HUD 城市当地
  时间、按当地时间与日出日落自动切换 dawn/day/dusk/night。关闭后不启动 SNTP（也不做
  HTTP Date 兜底与定时重启），HUD 隐藏时钟，管理页状态显示“时间功能已关闭”；雪景球
  保持 Kconfig 选择 `Fixed time of day when Time is disabled`
  （`SNOWGLOBE_FIXED_TIME_DAWN/DAY/DUSK/NIGHT`，默认 Day），串口
  `time dawn|day|dusk|night` 仍可手动切换。
- 两个都关闭时：没有校时/天气网络请求，雪景球固定为默认天气 + 固定时间槽，HUD 只画
  电量（若单独开启 Time 则再画时钟），不显示城市名、城市指示点或天气行（HUD 仍可开关）。
- `CONFIG_SNOWGLOBE_WEATHER_PROVIDER`（choice，`depends on SNOWGLOBE_FEATURE_WEATHER`）：
  选择编译进固件的天气来源实现（当前默认 `SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO`）。
  **只有在 Weather 模式下才会在 menuconfig 中显示并参与编译**；Snow-only / Disabled
  时该 choice 隐藏且不会编译任何 provider。多个来源分别放在 `main/weathers/<name>/`，
  各自导出 `weather::ProviderDescriptor`；新增来源时在 `main/Kconfig.projbuild` 的
  `choice SNOWGLOBE_WEATHER_PROVIDER` 增加选项、在 `main/CMakeLists.txt` 的 weather 模式
  条件块中按 Kconfig 只编译选中的 `weathers/<name>/`，并在 `main/shapogfx_main.cpp`
  里用相同 Kconfig 宏条件注册其 descriptor。CLI 可用
  `python tools/snowglobe_cli.py config set weather-provider openmeteo` 切换。
- 测试模式（`CONFIG_SNOWGLOBE_TEST_MODE=y`）要求天气与时间功能都开启（见上）；
  关闭任一功能时测试模式自动隐藏并强制关闭。
- 修改后执行 `idf.py menuconfig` 保存（或 `idf.py reconfigure`）再
  `idf.py build`；Kconfig 选项会写入 `sdkconfig`。

## 天气查询接口与证书

- `main/weather/`：
  - `weather.hpp`：`app::Sky`、`app::Weather`、`WeatherFx` 映射（原 `main/app` 移入）；
  - `weather_service.hpp`：`weather::Provider` 接口（`fetch` 及可选的 `searchCities`/
    `geocode` 城市解析接口）、`GeoResult`、`ProviderDescriptor` 注册表
    （与 IMU/模型一致的“接口 + 注册”模式）、`weather::Report` 和线程安全缓存；
    `weather::activeProvider()/activeProviderName()` 返回当前编译注册的 Kconfig 选中来源。
- `main/weathers/<provider>/`：具体天气来源实现，Kconfig `choice SNOWGLOBE_WEATHER_PROVIDER`
  只编译选中的目录。当前实现 `main/weathers/openmeteo/`：Open-Meteo HTTPS 后端，
  `weather_openmeteo::descriptor()` 仅在
  `CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO` 时由 `app_main` 注册为唯一 provider
  （网络任务和天气页都通过 `weather::activeProvider()` 使用它，不直接依赖具体来源）。
  请求：
  `https://api.open-meteo.com/v1/forecast`，参数含 `current`（温度/湿度/天气码/风速/
  风向）、`hourly`（温度/天气码）、`daily`（日出/日落）、`wind_speed_unit=ms`、
  `timezone=auto`。返回的 WMO 天气码映射为 `Sky`，逐时取当前小时起 4 条。
- **TLS/请求方式**：与 `test-helloworld` 的 HTTP 测试一致，直接使用完整 URL
  （主机名）调用 `esp_http_client_perform()`，通过 `crt_bundle_attach =
  esp_crt_bundle_attach` 使用 ESP-IDF 内置证书包验证 HTTPS（`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y`），
  由 lwIP 解析 DNS、自动带 SNI 并跟随重定向；不再维护固定证书链文件。先请求 HTTPS，
  失败时再降级为 `http://` URL 重试。
- 城市解析：管理页添加/编辑城市时点击 **查询候选**（回车亦可），请求
  `GET /api/cities/search?q=<城市名>`；天气页通过当前 provider 的
  `Provider::searchCities()` 查询（Open-Meteo 实现调用
  `weather_openmeteo::searchCities()`，参数 `language=zh&count=10`），并在输入无
  `市/省/县/区/州` 后缀时额外合并查询
  `<输入>市` 的候选（解决湖南长沙在 GeoNames 中文名为 `长沙市`、直接搜 `长沙`
  只返回同名镇的问题），按行政区级别与人口排序并去重，最多返回 6 个候选。
  弹窗列出每个候选的名称、省份标签与经纬度，**用户点击某一项后**，浏览器携带
  该候选的 `{name, lat, lon}` 直接调用 `POST /api/cities`（或 `cities/update`）
  保存坐标（不再二次查询）。保留“自动匹配保存”按钮走原 `{name}` 匹配流程。
  provider 不实现 `geocode` 时默认返回“当前天气来源不支持城市搜索”；天气页顶部
  标题/表头/页脚中的来源名称来自 `/api/status` 的 `weatherProvider`。
- 缓存键为城市 ID；HUD 的城市列表来自 `main/city_store`（NVS 持久化，
  默认 北京/上海/成都/哈尔滨，最多 8 个，v1 英文默认名自动迁移），预报与当前
  天气由 `weather::cache` 驱动。`main/app/sarasa_gb.hpp` 为 Sarasa-Bold.ttc
  （Sarasa Gothic SC Bold 字面）的 GB2312 全量 + ASCII 三字号点阵字库
  （`fonts::Sarasa12/21/27`，12/21/27 px，1 bpp），由 `tools/make_fonts.py`
  生成；生成的字库保留在仓库中，原始字体文件不包含在仓库中，版权与许可声明见
  `THIRD_PARTY_NOTICES.md`。
- `main/json_lite/` 为无依赖的小型 JSON 解析器（解析 Open-Meteo 响应与网页
  POST 请求体）。

### 天气中文显示

- 天气数据本身只有 WMO `weather_code`（数字），中文文案在固件本地映射：
  - `app::skyNameCn(Sky)`（`main/weather/src/weather.cpp`）：HUD 逐时行与网页
    `skyLabel` 用的短标签：晴 / 多云 / 阴 / 雾 / 小雪 / 雪 / 大雪 / 雨夹雪 /
    小雨 / 雨 / 大雨 / 雷暴。HUD 每小时条件列（`hud.cpp skyShortName`）已从
    英文缩写（CLEAR/PARTLY…）改为中文（Sarasa GB2312 字体直接渲染）。
  - `app::wmoDescCn(int code)`：完整 WMO 天气码中文描述（0 晴、1 晴间多云、
    2 多云、3 阴、45 雾、48 雾凇、51/53/55 小/中/大毛毛雨、56/57 冻毛毛雨、
    61/63/65 小/中/大雨、66/67 冻雨/强冻雨、71/73/75 小雪/中雪/大雪、77 雪粒、
    80/81/82 小阵雨/阵雨/强阵雨、85/86 小/大阵雪、95 雷阵雨、96/99 雷阵雨伴
    小/大冰雹）。
  - `Weather` / `weather::Hour` 新增 `wmoCode` 字段（provider 填入原始码），
    `/api/weather`、`/api/cities` 返回 `sky`（英文 id，兼容旧字段）、`skyLabel`
    （短中文）、`skyDetail`（WMO 中文详述）、`wmoCode`。
  - 修复 `weather.html` 的 `skyLabel` 映射键（后端 `skyName` 返回
    `partly-cloudy`/`light-snow` 等连字符形式，原 JS 用下划线键导致显示英文）；
    当前天气优先显示 `skyDetail`（如“晴间多云”），逐时 chip 用 `skyLabel`。
- Open-Meteo Forecast API 参数组合实测（2026-12-28 用 curl 验证）：
  - 当前天气（新版，推荐）：`current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m,wind_direction_10m`；
    字段名也接受旧别名 `weathercode`（`current=weathercode` 返回同值）。
  - 逐时：`hourly=temperature_2m,weather_code`（可加 `precipitation_probability` 等）；
    配合 `forecast_days=1&forecast_hours=6` 可截取未来 N 小时，`timezone=auto`
    使 `time` 为当地时间。
  - 逐日：`daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,sunrise,sunset`
    必须配 `timezone=auto`（否则按 GMT 日期）；`forecast_days` 1..16。
  - 旧版当前天气：`current_weather=true` 返回 `current_weather.{temperature,windspeed,
    winddirection,is_day,weathercode}`，默认 km/h 且默认 GMT（需另加
    `timezone=auto&wind_speed_unit=ms`），字段名固定为 `weathercode`；本工程
    已改用新版 `current=` 组合（带 `relative_humidity_2m` 与 `timezone=auto`）。
  - 单位/格式：`temperature_unit=celsius|fahrenheit`、`wind_speed_unit=kmh|ms|mph|kn`、
    `precipitation_unit=mm|inch`、`timeformat=iso8601|unixtime`；本工程使用
    `wind_speed_unit=ms&timezone=auto&forecast_days=1`。
  - 可选扩展变量：`current` 可加 `apparent_temperature,is_day,precipitation,rain,
    showers,snowfall,cloud_cover,pressure_msl,wind_gusts_10m,visibility`；
    `daily` 可加 `uv_index_max,precipitation_sum,wind_speed_10m_max`。本工程只取
    渲染 HUD/雪景球所需字段，响应控制在 16 KB 缓冲区以内。
  - Geocoding 接口 `https://geocoding-api.open-meteo.com/v1/search?name=..&count=10&language=zh&format=json`
    支持 `language=zh` 返回中文地名；Forecast 接口没有文本天气描述字段，中文
    只能由 `weather_code` 本地映射（见上）。

## 模型注册与运行时切换

- `main/model/`：`Model` 接口、`ModelDescriptor`（id + 工厂）与
  `registerModel()`/`modelAt()`/`findModel()` 注册表；`model_builder.hpp` 公共几何工具。
- `main/models/model_house/`、`model_dog/`、`model_tree/`、`model_standee/`：
  每个模式独立目录。固件只编译 Kconfig `Diorama model compiled into the firmware`
  （`main/Kconfig.projbuild` 的 `choice SNOWGLOBE_MODEL`）选中的那一个模型，可在
  `idf.py menuconfig` 或 `python tools/snowglobe_cli.py config set model <id>` 中切换后
  重新编译；选择 dog 时还会一并编入狗狗互动网页和情绪气泡等专属代码。选中模型在运行时
  是否可用仍由 littlefs 清单文件 `/model/<id>.json` 决定（本地暂存 `data/model/<id>.json`）：
  有清单文件即启用该模型（网页“当前模型”卡片和串口 `model` 列表可见、可切换），没有时
  回退到已编译模型；其他未编译模型的清单会被忽略。可选 JSON 字段 `title` 覆盖显示名。
  网页“模型与文件”提供模型清单上传按钮，也可在 LittleFS 文件管理中直接上传/删除。
- 启动模型：优先读取 littlefs `config/selection.conf` 的 `model=`（网页/CLI
  选择后保存），无效或未设置时直接使用 Kconfig 选中的已编译模型。切换立即生效并持久化；
  串口 `model NAME` 同样会写入选择。网页“狗狗互动”模块（`/api/dog`）带 `mode="dog"`
  归属，仅在编译了 dog 模式且当前模型为 dog 时注册并出现在控制台标签页中；其他模型下
  自动隐藏（切换模型后壳页面 2 秒内刷新标签）。
- 立牌模型（`standee`）的图片资源全部来自 littlefs `/standee/*.sst`（见“资源生态”），
  不再编译进固件。
- 狗狗模型（`dog`）：缩放 0.45，在球内地面圆盘上随机选点游走（idle / trot / run /
  jump）；每段路径先做直线可达检查，避开松树树干、雪堆和狗窝占地，不会穿模。
  地面后方带一座木质狗窝（冬季屋顶积雪），狗可走进去、在门口探头，也会自己回窝休息。
- 3D 渲染 arena 为 224 KB（PSRAM）。静态松树、雪堆先于可切换模型提交，三角形缓冲即使
  接近上限也不会再把松树挤掉；`SG_DEBUG_STATS=1` 会打印三角形/span 丢弃计数。

### 立牌模型生成（`tools/img2standee.py`）

- 输入一张角色图（透明 PNG 或白底图），默认输出 **littlefs 立牌二进制资源**
  `data/standee/default.sst`（由 `main/model/include/standee_format.hpp` 定义格式）：
  - 104 字节头（magic `SST1`、版本、flags(mirrorBack)、纹理宽高、宽/高/厚度/
    yOffset、侧边颜色 `edgeColor`、9 个天空盒/底座调色板 ARGB、rim 顶点/索引数、
    32 字节 UTF-8 显示名）；
  - ARGB4444 贴图像素（宽×高×2 字节，小端）；
  - 挤出侧面轮廓顶点（每个 36 字节：pos/normal/uv 8 个 float + ARGB 颜色）与
    `uint16` 索引。
  - 输出路径以 `.hpp` 结尾时仍生成旧版 C++ 头文件（兼容旧流程）。
- 常用参数：`--input`、`--output`（默认 `data/standee/default.sst`）、`--asset-name`
  （写入头部的显示名）、`--texture-size`（默认 256，可选 64/128/256/512）、
  `--model-height`（默认 1.08）、`--rim-thickness`、`--rim-color`、
  `--contour-resolution`、`--contour-simplify`、`--max-rim-tris`、
  `--background-mode` 等；无参数运行进入交互模式（默认输出
  `data/standee/default.sst`）。
- 天空盒颜色：`--sky-top`（顶部）、`--sky-mid`（中上）、`--sky-horizon`（地平线亮色）、
  `--sky-low`（底部）。
- 底座颜色：`--pedestal-top`（顶面/台面）、`--pedestal-gold`（金色饰边亮）、
  `--pedestal-gold-shade`（金色饰边暗）、`--pedestal-body`（柱身主色）、
  `--pedestal-base`（底板/暗部）。
- 这些颜色写入 `.sst` 头部调色板，由 `main/models/model_standee/src/model_standee.cpp`
  在运行时读取；侧边厚度颜色用 `--rim-color`。颜色格式为 `0xRRGGBB` 或 `#RRGGBB`，
  默认值保持原来的配色。
- 例：

  ```sh
  python3 tools/img2standee.py --input ref/ref.png       --sky-top 0x1b2a4a --sky-mid 0x5a4a7a --sky-horizon 0xffcf9e --sky-low 0x2a2030 \
      --pedestal-top 0xf4ece0 --pedestal-gold 0xdcb96b --pedestal-gold-shade 0xb89248 \
      --pedestal-body 0x3e5446 --pedestal-base 0x28362d
  ```

  生成后可重新 `build.ps1` 打包 littlefs 镜像，或直接通过网页“模型与文件”上传
  `default.sst` 并点击“使用”。

### 立牌图片切换（`tools/img2standee_batch.py`）

- 批量转换一个文件夹里的角色图（PNG/JPG/JPEG/WebP/BMP，按文件名自然排序），默认在
  `--output data/standee` 目录生成每图一个 `<序号>_<名称>.sst`（文件名 ASCII 安全，
  头部保存唯一化后的 UTF-8 显示名，避免长中文名截断后重名）；`--output` 以 `.hpp`
  结尾时仍生成旧版图库头文件。
- 源图片默认放在 `tools/standee_images/`；`data/standee/` 当前已由该目录 17 张图生成
  默认 `.sst` 集（约 2.3 MB）。无参数运行进入交互模式（默认输出 `data/standee`）。
- 示例：

  ```sh
  python3 tools/img2standee_batch.py --input-dir tools/standee_images --output data/standee --texture-size 256
  python3 tools/img2standee_batch.py          # 交互模式
  ```

- 运行时行为：`model_standee` 扫描 `/littlefs/standee/*.sst` 并只加载当前图片
  （贴图/rim 缓冲分配在 PSRAM，旧缓冲延迟两轮释放以避免与另一渲染核竞争）。
  当前模型为立牌且 HUD 隐藏时，短按 TouchKey 若文字脚本为空则切换下一张 `.sst`
  （循环）；也可在网页“模型与文件”或串口 `image [next|prev|N]` 切换；每次切换
  都会把选中的 `.sst` 文件名写入 `config/selection.conf`，重启后保持。
- 无任何 `.sst` 时立牌模型仍渲染默认配色的底座/天空盒（不显示立牌），上传后自动
  重新扫描加载。

## 网页 API

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/` | AP 模式返回配网页；Station 模式返回城市/天气管理页 |
| GET | `/api/status` | 当前模式、连接/配网状态、IP、SSID、RSSI、SNTP 状态、错误信息 |
| GET | `/api/scan` | 扫描附近 Wi-Fi（SSID/RSSI/是否加密） |
| POST | `/api/provision` | `{“ssid”:“...”,“password”:“...”}` 提交配网，异步尝试连接 |
| POST | `/api/reprovision` | 清除 NVS 中保存的 Wi-Fi 并回到 AP 配网模式（station 页“重新配网”按钮） |
| GET | `/api/cities` | 城市列表、当前选中项、各城市缓存天气 |
| GET | `/api/cities/search?q=…` | 查询候选城市列表（名称/省份/经纬度，最多 6 项） |
| POST | `/api/cities` | `{“name”,“lat”,“lon”}`（或仅 `{“name”}` 自动匹配）添加城市 |
| POST | `/api/cities/update` | `{“id”,“name”,“lat”,“lon”}`（或 `{“id”,“name”}`）编辑城市 |
| POST | `/api/cities/delete` | `{“id”}` 删除城市（至少保留 1 个） |
| POST | `/api/cities/select` | `{“id”}` 设置 HUD 当前城市 |
| GET | `/api/weather?city=ID` | 读取该城市缓存天气报表（含 `skyLabel`/`skyDetail`/`wmoCode` 中文天气） |
| POST | `/api/refresh` | 立即触发天气刷新 |
| GET | `/api/files?path=/` | 列出 littlefs 目录（名称/目录标记/大小/时间）与存储用量 |
| GET | `/api/files/download?path=/...` | 下载 littlefs 文件 |
| POST | `/api/files/upload?path=/...` | 原始请求体流式上传/覆盖文件（最大 63 字节文件名） |
| POST | `/api/files/mkdir` | `{"path":"/..."}` 新建目录 |
| POST | `/api/files/delete` | `{"path":"/..."}` 删除文件或空目录 |
| GET | `/api/resources` | 当前模型、可选模型、立牌 `.sst`/文字/定时文字资源列表与当前选择、存储用量 |
| POST | `/api/resources/select` | `{"kind":"model|standee|text|timed_text","id":"..."}` 选择并持久化 |

AP 模式下未知路径 302 重定向到 `http://192.168.7.1/`（captive portal）。

## 目录结构

`components/` 只保留通用/第三方库，应用级与板级代码统一放进 `main/`；
原 `components/bsp` 已并入 `main/board`（`board_screen.c/h`、`board_config.h`）。

- `components/shapo-gfx` — ShapoGFX 2D/3D 渲染库（v1.32.0）
- `components/esp_lcd_st77916` — ST77916 QSPI 面板驱动
- `components/touchkey` — GPIO6 铜箔 TouchKey 硬件后端（`touch_sensor_lowlevel + touch_button + iot_button`），支持 `touchkey_init_with_config()` 传入阈值/消抖/按键时间；由 `main/keys/touchkey/` 适配成 `key::Key`
- `main/key/` — **系统级 Key API**：`include/key.hpp`（抽象 `key::Key`、手势解码 `SHORT/LONG/LONG3S/RELEASE`、`key::Config`）+ `src/key.cpp`
- `main/keys/touchkey/` — TouchKey 的 `key::Key` 后端（`key::touchKey()`），参数来自板级 `board_config.h` 的 `BOARD_KEY_*`
- `main/board/` — **系统级 Board API**：`include/board.hpp`（抽象 `board::Board` 类、`BoardDescriptor` 注册表、`board::run/alloc/prepareDisplayMemory/imu/readImu` 等供系统组件调用的接口）+ `src/board.cpp`（注册表与门面，无硬件代码）
- `main/boards/snowglobe_prod_board/` — **量产板**（默认，板名 `snowglobe_prod_board`）：`SnowglobeProdBoard : public board::Board`（帧循环、条带绘制、`board_screen.c`/`board_config.h`/`panel_out` 屏幕输出、TouchKey 采集），挂载 `imu_lsm6ds3trc/` 驱动；`snowglobeProdBoardDescriptor()` 在 `app_main` 注册
- `main/boards/snowglobe_board/` — 旧开发板（最小 ESP32-S3 开发板 + 模块，板名 `snowglobe_board`）：`SnowglobeBoard : public board::Board`，挂载 `imu_mpu6050/` 驱动；`snowglobeBoardDescriptor()` 注册，Kconfig `Target board` 选择编译哪块板（`main/CMakeLists.txt` 只编译选中板子的目录）
- `main/network/` — AP/STA 配网、mDNS、captive DNS、SNTP、天气刷新任务（HTTP 服务在 `main/web/`）
- `main/web/` — 网页核心 `web.cpp/hpp`（HTTP 服务 + 模块注册表）与通用页面 `station_shell.html`、`provision.html`（配网页）
- `main/modes/<mode>/` — 各模式独立目录，自带源码、Web 模块 `web.cpp` 和页面 `<mode>.html`；只有 Kconfig 选中该模式时才编译、嵌入页面并把对应 littlefs 资源打进镜像：
  - `main/modes/snowglobe/` — 雪景球核心模式：`snowglobe.*`（3D 场景）、`hud.*`、`particles.*`、`seasons.*`（始终编译）
  - `main/modes/weather/` — 天气模式：`web.cpp`（城市天气 API，`CONFIG_SNOWGLOBE_FEATURE_WEATHER` 且非仅下雪时编译）、`weather.html`
  - `main/modes/text/` — 文字浮层模式：`text_scene.*`、`text_store.*`、`text_types.hpp`、`klingon_font.hpp`（转换后的 Klingon 架空字体点阵，用于 RuneDecode 替换动画；原始 TTF 不在仓库中，声明见 `THIRD_PARTY_NOTICES.md`）、`web.cpp`、`text.html`；`CONFIG_SNOWGLOBE_FEATURE_TEXT` 选中时才编译并绑定 `data/text/`
  - `main/modes/timed_text/` — 定时文字模式：`timed_text.*`（含自身横幅绘制，不依赖 text 模式）、`web.cpp`、`timed_text.html`；`CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT` 选中时才编译并绑定 `data/timed_text/`
  - `main/modes/dog/` — 狗狗模式（`CONFIG_SNOWGLOBE_MODEL_DOG` 选中时编译）：`dog_bubble.*`、`web.cpp`（`mode="dog"`）、`dog.html`
  - `main/modes/files/` — 模型与文件管理：`web.cpp`、`files.html`；`CONFIG_SNOWGLOBE_FEATURE_FILES` 选中时才编译
- `main/shapogfx_main.cpp` — `app_main`（NVS、城市存储、天气 provider 注册、按 Kconfig 条件注册 Web 模式模块、网络启动）
- `main/Kconfig.projbuild` — 编译进固件的模型选择、功能开关（天气/仅下雪/时间/文字/定时文字/文件管理/单击文字）、背光/待机、测试模式
- `main/storage/` — LittleFS 存储层（挂载 `/littlefs`、路径校验、读写/删除/重命名/目录列表、
  `config/selection.conf` 资源选择持久化、存储用量）
- `main/weather/` — 标准天气接口/映射/Provider 注册表与缓存（`weather.hpp`、`weather_service.hpp`）
- `main/weathers/<name>/` — 具体天气来源实现（与 `main/boards/*`、`main/models/*` 同样的“接口 + 实现”约定）；
  Kconfig `choice SNOWGLOBE_WEATHER_PROVIDER` 只编译选中的目录，目前提供 `openmeteo/`（Open-Meteo HTTPS 实现）
- `main/city_store/` — NVS 城市列表（CRUD/选中项）
- `main/json_lite/` — 轻量 JSON 解析器
- `main/imu/` — 通用 IMU 设备抽象（`ImuDevice`/`ImuDriver`/`DriverDescriptor`/`Sample`，与具体芯片解耦）与 Kconfig 安装方向映射
- `main/boards/snowglobe_prod_board/imu_lsm6ds3trc/` — 量产板 LSM6DS3TR-C 驱动插件，由 `SnowglobeProdBoard::bringUpImu()` 注册到板载 `imu::ImuDevice`
- `main/boards/snowglobe_board/imu_mpu6050/` — 旧开发板 MPU6050 驱动插件，由 `SnowglobeBoard::bringUpImu()` 注册到板载 `imu::ImuDevice`
- `main/model/` — 标准模型接口/注册表（`Model`、`ModelDescriptor`、`ModelBuilder`、
  `standee_format.hpp` 立牌 `.sst` 二进制格式）
- `main/models/*` — 各具体模型实现（由 Kconfig 选择单个编译进固件；选中模型的可用性仍由
  littlefs `/model/<id>.json` 清单决定，standee 的图片资源来自 `/standee/*.sst`）
- `main/app/` — 应用壳：`app.cpp/hpp`（场景合成与交互）、`orbit_camera.hpp`、配网白屏场景、字体（`sarasa_*`）、功能开关 `features.hpp`
- `tools/` — `snowglobe_cli.py` 设备/构建配置 CLI、`img2standee*.py` 立牌资源生成、
  `make_dog_model.py` 狗狗 GLB 处理、`make_fonts.py` 字体生成、
  `standee_images/` 立牌原始图片（不入库）、`host_standee/` 立牌透视 host 验证工具
- `docs/` — `index.html` 功能介绍展示页、`MODELS.md`（模型开发说明）、`SEASONS.md`（四季实现说明）
- `ref/` — 参考资料：狗狗动画原始 GLB、立牌参考图 `ref*.png`、ShapoGFX 示例
- `data/` — littlefs 镜像源目录（`model/*.json` 模型清单、`text/*.json`、`timed_text/*.json`、
  `standee/*.sst`）；构建时 `main/CMakeLists.txt` 只把 Kconfig 选中模式的资源暂存到
  `build/littlefs_data/`（仅选中模型的 `model/<id>.json`、启用 text/timed_text/standee 时的对应目录），
  再交给 `littlefs_create_partition_image()` 打包成 `build/littlefs.bin` 并随 `flash` 一起烧写（原 `main/resources/` 编译期资源已移除）
- `partitions.csv` — 4 MB factory app + 4032 KB littlefs 分区（NVS 0x9000/0x6000，8 MB Flash）

## Board 抽象与注册机制

- 系统组件只依赖 `main/board/include/board.hpp`：
  - 抽象类 `board::Board`：`id()/title()/width()/height()`、`prepareDisplayMemory()`、`alloc()`、`drawFrame()`、`run(App)`、`imu()`、`readImu(imu::Sample&)`。
  - 注册表：`board::registerBoard(BoardDescriptor{id,title,create})`、`boardCount()/boardAt()/findBoard()`、`activeBoard()`。
  - 门面 API：`board::prepareDisplayMemory/alloc/drawFrame/run/imu/readImu` 均转发到当前激活的板子实例。
- 目录约定：`main/board/` 放标准接口，`main/boards/<name>/` 放具体板子；同理 `main/weather/` 标准接口 + `main/weathers/openmeteo/` 具体实现，`main/model/` 标准接口 + `main/models/*` 具体模型。
- 新增板子：在 `main/boards/<name>/` 下实现 `class XxxBoard : public board::Board`，导出 `BoardDescriptor`，在 `main/CMakeLists.txt` 条件编译并在 `app_main` 里 `board::registerBoard(...)`；在 `main/Kconfig.projbuild` 的 `choice SNOWGLOBE_BOARD` 增加选项。
- 当前默认板子 `snowglobe_prod_board`（Kconfig `CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_PROD_BOARD`，`choice SNOWGLOBE_BOARD` 默认值）：`SnowglobeProdBoard` 持有屏幕（ST77916 QSPI，`PWR_EN` 低有效）、TouchKey、双核条带帧循环，以及挂载在板类中的通用 `imu::ImuDevice`；板载 `imu_lsm6ds3trc` 驱动在 `bringUpImu()` 中注册进该设备，上层通过 `board::imu()` 或 `board::readImu(sample)` 读取样本（`App::imu` 回调仍按帧周期上报）。
- 旧开发板 `snowglobe_board`（Kconfig `CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_BOARD`）：`SnowglobeBoard` 结构相同，`PWR_EN` 高有效，板载 `imu_mpu6050` 驱动。

## Web 门户模块机制

`main/web/web.hpp` 提供 `web::registerModule(Module)`：模块声明 `id`、导航标题 `title`、
独立页面 HTML（`/m/<id>`，在 `station_shell.html` 的 iframe 中打开）以及自己的 API 路由表。
模块还可声明 `mode`：所属显示模式（当前 `app::activeModeId()`，即雪景球当前模型 id：
`house`/`tree`/`standee`/`dog`）；为空表示通用模块始终显示，非空时 `GET /api/modules`
只在当前模式匹配时列出该模块（返回 JSON 里带 `mode` 字段，壳页面定时刷新标签，
模式切换后自动出现/隐藏并保留仍可用的当前页面）。
`web::start()` 启动 HTTP 服务并注册核心路由（`/`、`/api/status`、`/api/modules`、`/m/*`）和所有已注册模块的路由。
各显示模式/功能在 `app_main` 启动网络前各自注册；每个模式的源码、Web 模块（`web.cpp`）和页面 HTML 都放在自己的 `main/modes/<mode>/` 目录中，并由 `main/CMakeLists.txt` 按 Kconfig 条件编译/嵌入页面：

| 模式目录 | 模块 id | 页面 | mode | API | Kconfig 开关 |
|---------|---------|------|-----|-----|--------------|
| `modes/weather` | `weather` | 城市天气（原 station.html） | 通用 | `/api/cities*`、`/api/weather`、`/api/refresh` | `SNOWGLOBE_FEATURE_WEATHER`（且非 Snow-only） |
| `modes/text` | `text` | 文字浮层（叠加在 3D 场景上的 2D 浮层） | 通用 | `GET/POST /api/text`、`POST /api/text/play`、`POST /api/text/stop` | `SNOWGLOBE_FEATURE_TEXT` |
| `modes/timed_text` | `timed-text` | 定时文字 | 通用 | `GET/POST /api/timed-text`（`{action:"show"}` 立即显示） | `SNOWGLOBE_FEATURE_TIMED_TEXT` |
| `modes/dog` | `dog` | 狗狗互动（仅 dog 模型激活时显示） | `dog` | `GET/POST /api/dog` | `SNOWGLOBE_MODEL_DOG` |
| `modes/files` | `files` | 模型与文件（模型切换、立牌/文字/定时文字资源选择、littlefs 文件管理） | 通用 | `/api/files*`、`/api/resources*` | `SNOWGLOBE_FEATURE_FILES` |
| （`network` 内部） | `provision` | 配网无页面（根页面 `web/provision.html`） | 通用 | `/api/scan`、`/api/provision`、`/api/reprovision` | `SNOWGLOBE_FEATURE_PROVISION` |

新增一个模式：在 `main/modes/<mode>/` 下放置源码、`web.cpp`（`m.mode` 可为空或设为当前模型 id）和 `<mode>.html`，在 `main/Kconfig.projbuild` 增加开关，在 `main/CMakeLists.txt` 中按该开关条件登记 `SRCS`/`INCLUDE_DIRS`/`EMBED_TXTFILES` 并决定是否把 `data/<mode>/` 绑定进 littlefs 镜像，最后在 `main/shapogfx_main.cpp` 的 `app_main` 中用同一 Kconfig 宏条件调用注册函数；无需改动壳页面或其它模块。

## 新增功能

### 文字浮层（叠加在 3D 场景上）

- 文字不是独立显示模式，而是直接叠加在 3D 雪景球场景（含 HUD）之上的 **2D 浮层**；位置仍用 2D 屏幕坐标指定。
- 默认脚本来自当前选中的 littlefs 资源 `/littlefs/text/<id>.json`（默认 `default`，见“资源生态”），每项字段：`text`（UTF-8 字符串）、
  `durationMs`（整行显示时间）、`inAnim`/`outAnim`（进入/退出动画）、`pos`（Top/Upper/Center/Lower/Bottom/Custom）、
  `x`/`y`（Custom 时的 2D 屏幕像素中心，360x360）、`font`（0 自动 / 1 12px / 2 21px / 3 27px）、`color`（0xRRGGBB）、`shadow`（是否绘制文字阴影，默认 true；网页/CLI `--no-shadow` 可关闭）。
- 每次显示一行；HUD 隐藏时单击 TouchKey（KEY_SHORT）从头开始播放（脚本为空时回退到立牌图库切换）；HUD 显示时短按仍切城市。单击播放由 Kconfig `SNOWGLOBE_TEXT_CLICK_PLAY` 控制（默认开启；关闭后单击仅切换立牌图库图片，串口 `play` / 网页 / CLI 仍可播放）。
- 动画：`Typewriter`（逐字显示/退格消失）、`Fade`（透明渐显/渐隐）、`RuneDecode`（架空文字解码：`main/modes/text/klingon_font.hpp` 的 Klingon 构造字体替换显示，先停留展示一段架空文字再逐字解码，退出时再变回架空文字并淡出；已放慢节奏）、
  `Ripple`（水波起伏浮起并慢慢淡出）。进入/退出动画可分别指定。
- 运行时可从网页“文字浮层”模块或 CLI 保存 NVS 脚本覆盖资源脚本；`reset` 清除 NVS 覆盖并恢复当前选中的 littlefs 资源脚本；网页“模型与文件”可切换 text 资源。
- 串口：`play`、`text [play|stop|reload|status]`。

### 定时文字（`CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT`，默认 y）

- 网页“定时文字”或 CLI 配置：启用开关、每条显示时长（秒）、最多 8 个每日时间点（`HH:MM` + 提醒文字）；保存在 NVS `sgtimed`。
- 到设备本地时间（需网络校时）的设定时间点时，在主场景底部以半透明圆角横幅逐字显示对应文字，到时长后淡出；每条每天只触发一次，**不再按间隔循环播放**。同一分钟多条会排队依次显示；`timed show` / 网页“立即显示下一条”可手动预览。
- 旧 NVS 的间隔/消息列表配置会自动迁移为默认时间点（08:00、12:00、18:00、20:00 等）；旧的 `messages` 格式 timed_text 资源 JSON 也可兼容读取。
- 串口：`timed [on|off|show]`；CLI：`timed-text set --entry "08:00=记得喝水" --entry "21:00=准备睡觉"`。

### 仅下雪模式（`CONFIG_SNOWGLOBE_SNOW_ONLY`）

- 与天气功能放在同一个 Kconfig `choice SNOWGLOBE_WEATHER_SOURCE` 中，**互斥**：可选 Weather（真实天气）、Snow-only（仅下雪）或 Disabled（关闭天气请求，使用内置默认晴天 12°C）。
- Snow-only 且 Time（NTP）关闭时无需 Wi-Fi：`SNOWGLOBE_FEATURE_PROVISION` 自动关闭，开机直接进入主场景，不出现配网白屏/SoftAP。
- 开启后不注册天气 provider、网络任务不发起任何天气请求；雪景球固定为 `Sky::Snow`、-4 °C、微风，始终下雪。与测试模式互斥（测试模式依赖 Weather）。
- CLI：`python tools/snowglobe_cli.py config set snow-only on`（会自动关闭 weather）。

### 狗狗动作与互动（分层状态机 / 场景 / IMU 手势 / 情绪气泡）

- 行为架构（`main/models/model_dog/src/model_dog.cpp`）：轻量级分层状态机 + 加权行为选择 +
  动作调度。所有输入（IMU / TouchKey / 语音 / 串口 / 网页）统一为 `DogEvent`（类型、强度、
  时间戳），经 `DogController`（Behavior FSM / Emotion / Action Scheduler / Behavior Selector）
  驱动骨骼。`DogBehavior`（Idle / Wander / Rest / Interaction / Reaction）、`DogPosture`
  （Stand / Sit / Lie / Sleep）、`DogLocation`（Outside / Inside / Doorway）独立维护，动画只是
  动作而不是行为状态。
- 事件优先级：强 IMU（剧烈摇晃）> 主人交互/语音命令 > 普通 IMU > 情绪驱动 > 自主行为 >
  默认待机；强事件可抢占，睡眠被任何事件打断时先执行 `wake` 再处理该事件；同类事件有冷却，
  `app.cpp` 手势识别带滞回、冷却与互斥窗口；过期事件（>0.35 s）直接丢弃；动作结束后重新
  评估行为；进出狗窝保持位置与可见性一致（门口/屋内/探头）。
- 情绪：`DogEmotion{mood, intensity, decayRate}`（calm / happy / excited / startled / dizzy /
  sleepy / curious / proud），随事件变化并衰减，影响动作权重、骨骼修饰层、气泡与粒子。
- 动作库：`sit spin wag bark bow shake dance stretch jump run trot lie sleep wake sniff dig
  look tilt beg paw roll chew zoomies tail_chase shake_off peek enter exit call`；程序化骨骼
  动作支持 Loop / OneShot / Sequence、平滑过渡、抢占/取消、完成回调与强度参数。所有程序化
  姿态每帧用蒙皮网格最低点对齐地面（`groundLift_`），跳跃片段竖直幅度缩放，避免动作浮空或
  陷入地面；狗窝基座与地面齐平。
- 自主行为：`weight = baseWeight * moodWeight * contextWeight * repeatPenalty`，结合情绪、
  天气（降雪）、时段、静止时间与位置加权选择；保留原有避障/随机游走逻辑并增加回窝目标。
- 交互映射：轻摇=开心摇尾/露肚皮、剧烈摇晃=受惊后退叫+抖雪、单次甩动=回头+邀请玩、
  周期颠动=蹦跳/跳舞、持续倾斜=歪头、持续旋转=追尾巴/眩晕、倒置=翻滚露肚皮、长时间静止=
  趴下/睡觉、睡眠中摇晃=惊醒起身；TouchKey 短按=呼唤/靠近/摇尾、双击=逗狗追雪；语音唤醒=
  看向镜头、语音命令=执行动作（串口 `dog voice wake|ACTION` 可模拟）。
- 场景：狗窝作为 dog 模型的一部分渲染（齐平石基座、木屋身、深色门洞、双坡屋顶 + 冬季雪盖、
  门垫、门牌），占地区域加入避障；狗可走到门口钻入（被门框遮挡）、屋内隐藏、自动探头或
  走出；静止自动从趴下进入睡眠，睡醒后起身。
- 情绪气泡：`main/modes/dog/dog_bubble.*` 把狗头世界坐标投影到屏幕，绘制圆角气泡 +
  尾巴 + 像素图标（❤️/♪/!/?/Zzz/💧/✨/❄），带弹出回弹、悬浮与淡出；Kconfig
  `SNOWGLOBE_DOG_BUBBLE` 可关闭（`SNOWGLOBE_DOG_TOUCH` / `SNOWGLOBE_DOG_BUBBLE`
  仅在 Kconfig 选择 dog 模型时显示在 menuconfig 中）。串口 `dog mood` / `dog status`、
  `/api/dog` 返回当前心情、行为、姿态、位置与动作。
- 也可用网页“狗狗互动”按钮、串口 `dog [ACTION]` / `dog`（列动作）或
  CLI `snowglobe_cli.py dog spin` 触发。

## 资源生态（LittleFS `data/` + 网页/CLI 管理）

资源不再编译进固件，而是保存在 Flash 的 littlefs 分区（挂载点 `/littlefs`，8 MB Flash
布局：4 MB app + 4032 KB littlefs）：

```
/littlefs/
  model/<id>.json           模型清单（house/dog/tree/standee），存在即启用该模型
  standee/<name>.sst        立牌模型资源（每张图一个 .sst，见 standee_format.hpp）
  text/<id>.json            文字浮层脚本（lines 数组）
  timed_text/<id>.json      定时文字默认配置（enabled/durationSec/entries[{time,text}]）
  config/selection.conf     当前选择：model / standee / text / timed_text
  ...                       网页文件管理上传的任意其他文件
```

- **本地暂存目录 `data/`**：结构与 littlefs 一致。构建时 `main/CMakeLists.txt` 先按 Kconfig
  选择把资源复制到 `build/littlefs_data/`（只复制选中模型的 `model/<id>.json`，以及启用了
  text / timed_text / standee 模式时的对应目录），再调用 joltwallet/littlefs 的
  `littlefs_create_partition_image(littlefs ... FLASH_IN_PROJECT)` 生成 `build/littlefs.bin`
  （分区 0x410000/0x3F0000）并加入 `flash_files`，`idf.py flash` / `build.ps1 -Action flash`
  会与 app、分区表一起烧写。修改 `data/` 或 Kconfig 后重新 build 即可重新暂存并打包；
  也可不重新烧写，直接在网页“模型与文件”上传到设备。
- **网页“模型与文件”模块（`modes/files/files.html`）**：
  - 当前模型卡片（house 雪屋 / dog 小狗（若编译）/ tree 四季树 / standee 立牌），点击即切换
    并写入 `config/selection.conf`；
  - 立牌资源列表（上传 `.sst`、使用、删除）、文字脚本列表（上传 `.json`、使用、删除）、
    定时文字资源列表（同上）；
  - 通用 littlefs 文件管理：目录浏览、上传（多文件）、新建文件夹、下载、删除、存储用量条。
  - 上传为原始请求体流式写入 `.part` 临时文件后重命名覆盖；文件变更会提升 storage revision，
    app 在下一帧自动重扫立牌资源并刷新空闲的文字浮层。
- **资源 JSON 格式**：
  - `text/<id>.json`：`{"id":"...","title":"...","lines":[{"text":"...","durationMs":4000,
    "in":"typewriter|fade|rune|ripple","out":"...","pos":"top|upper|center|lower|bottom|custom",
    "x":180,"y":180,"font":0,"color":"#ffffff","shadow":true}, ...]}`（最多 16 行、每行 96 字节）
  - `timed_text/<id>.json`：`{"id":"...","title":"...","enabled":false,"durationSec":8,
    "entries":[{"time":"08:00","text":"记得喝水"},{"time":"21:00","text":"准备睡觉"}]}`
    （最多 8 条，每天到 `time` 本地时间提醒一次；旧 `intervalMin`/`messages` 格式可兼容读取）
  - 旧 NVS 覆盖仍保留：网页“文字浮层/定时文字”保存的配置存 NVS；切换资源时清除覆盖并
    立即生效。若 littlefs 未挂载或没有对应文件，文字/定时文字回退到内置小段默认内容，
    立牌模型仅渲染底座/天空盒。
- **CLI 生成与管理**：
```sh
# 文本 / 定时文字资源 -> data/text/<id>.json、data/timed_text/<id>.json
python tools/snowglobe_cli.py resource new text mytext --file script.json --title "我的文字"
python tools/snowglobe_cli.py resource new text mytext --line "你好" --line "世界" --duration 4000 --in ripple --out fade
python tools/snowglobe_cli.py resource new timed_text mytimer --message "记得喝水" --interval 10 --duration-sec 8 --enable
# 立牌资源 -> data/standee/<id>.sst / <id>_NN_*.sst（需要 Pillow；额外参数用 --extra 透传）
python tools/snowglobe_cli.py resource new image mychar --image ref/ref.png
python tools/snowglobe_cli.py resource new sequence mygallery --input-dir tools/standee_images
# 查看 / 选择 / 同步到设备 / 删除
python tools/snowglobe_cli.py resource list
python tools/snowglobe_cli.py resource select text mytext              # 写入 data/config/selection.conf（下次烧写生效）
python tools/snowglobe_cli.py resource select --device model standee   # 直接切换运行中的设备并持久化
python tools/snowglobe_cli.py resource select --device standee mychar  # 按 .sst 显示名选择立牌图片
python tools/snowglobe_cli.py resource sync                            # 上传 data/ 下全部资源到设备 /littlefs
python tools/snowglobe_cli.py resource remove text mytext
python tools/snowglobe_cli.py file ls /standee                         # 设备 littlefs 文件管理
python tools/snowglobe_cli.py file upload data/standee/x.sst /standee/x.sst
python tools/snowglobe_cli.py file delete /standee/x.sst
```
- 分享流程：把 `data/standee/*.sst` 或 `data/text/*.json` 发给别人 → 对方放入自己的
  `data/` 重新 build 烧写，或直接在网页“模型与文件”上传并选择。

## Python CLI（`tools/snowglobe_cli.py`，仅标准库；图像生成需要 Pillow）

```sh
python tools/snowglobe_cli.py status
python tools/snowglobe_cli.py text list
python tools/snowglobe_cli.py text set --line "你好" --line "世界" --duration 4000 --in ripple --out fade --play
python tools/snowglobe_cli.py text set --file script.json --play
python tools/snowglobe_cli.py text play | stop | reset
python tools/snowglobe_cli.py timed-text set --enable --interval 10 --duration 8 --message "记得喝水" --message "窗外下雪了"
python tools/snowglobe_cli.py timed-text show
python tools/snowglobe_cli.py dog list
python tools/snowglobe_cli.py dog spin
python tools/snowglobe_cli.py gen-text --input script.json --id mytext   # -> data/text/mytext.json
python tools/snowglobe_cli.py file ls / | upload <local> [remote] | download <remote> <local> | delete <path> | mkdir <path>
python tools/snowglobe_cli.py resource list|new|select|sync|remove ...    # 见“资源生态”
python tools/snowglobe_cli.py config show
python tools/snowglobe_cli.py config set snow-only on   # 互斥：自动关闭 weather
python tools/snowglobe_cli.py config set model dog      # 默认启动模型偏好（模型可用性由 littlefs /model/*.json 决定）
python tools/snowglobe_cli.py config set board snowglobe_prod_board   # 默认量产板；旧开发板用 snowglobe_board
```

默认访问 `http://snowglobe.local`，可用 `--host http://192.168.7.1` 或环境变量 `SNOWGLOBE_HOST` 覆盖。
`config set` 修改根目录 `sdkconfig` 后需重新运行 `build.ps1`（或 `idf.py build`）。

## 编译烧录

本机 ESP-IDF v6.1.1。Linux/WSL 下：

```sh
. ~/.espressif/tools/activate_idf_v6.1.1.sh
idf.py reconfigure        # 新增源文件/修改 Kconfig/CMake 后
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor   # 端口按实际修改；原生 USB 用 /dev/ttyACM0
```

Windows 下使用仓库根目录的 `build.ps1`（自动设置本机 IDF 6.1.1 / 工具链环境、
启用 **ccache** 并显式指定并行 `-j`）：

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1                 # 配置+并行编译（默认 24 线程）
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Jobs 16        # 指定并行度
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Reconfigure    # 强制重新 configure
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Action flash -Port COM5
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Action monitor -Port COM5
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Action menuconfig
```

- ccache 目录：`.cache/ccache`（`CCACHE_MAXSIZE=5G`），首次全量编译后再次编译命中缓存；
  可用 `-NoCcache` 临时关闭。
- 若 IDF / 工具安装路径不同：`-IdfPath "D:\path\to\esp-idf" -ToolsPath "E:\path\to\tools"`。
- 仍可直接 `idf.py build`（Ninja 默认已按 CPU 核数并行），但不会自动启用 ccache。

产物：`build/echomouth-boe18-st77916-snowglobe.bin`（不含 dog 模型约 2.86 MiB，
4 MB factory 分区剩余约 1.28 MiB；含 dog 约 3.31 MiB，剩余约 0.71 MiB）以及
`build/littlefs.bin`（4 MB 分区，含默认 17 张立牌 `.sst` + 文字/定时文字 JSON，约 2.3 MiB）。
`flash_files` 自动包含 `0x0` bootloader、`0x8000` 分区表、`0x10000` app、
`0x410000` littlefs，`build.ps1 -Action flash` / `idf.py flash` 会一次烧写全部；
分区表已从旧的 7 MB app 改为 4 MB app + littlefs，旧设备首次烧写需包含分区表与 littlefs。
修改 `sdkconfig.defaults` 后需删除 `sdkconfig` 再编译才会重新生成默认项；修改
`main/Kconfig.projbuild` 后可 `idf.py menuconfig` 选择模型。

关键 `sdkconfig.defaults`：
- 8 MB Flash（4 MB factory app + 4032 KB littlefs 分区，`partitions.csv`），8 MB Octal PSRAM @ 80 MHz
- `CONFIG_SHAPOGFX2D_RIG=y`、`CONFIG_SHAPOGFX2D_ANTIALIAS=y`（1.32.0 骨骼/抗锯齿可用）
- `CONFIG_ESP_HTTP_CLIENT_ENABLE_HTTPS=y`、`CONFIG_MBEDTLS_SSL_PROTO_TLS1_2=y`
- `CONFIG_LWIP_SNTP_MAX_SERVERS=2`、`CONFIG_LWIP_SNTP_STARTUP_DELAY=n`
- `CONFIG_LWIP_TCPIP_TASK_STACK_SIZE=4096`（SNTP/DNS 回调运行在 lwIP tcpip 任务上）
- `CONFIG_LWIP_IPV6=n`（纯 IPv4，避免无 IPv6 地址时的 AAAA 查询）
- 默认日志级别 INFO；**不要默认开启** `CONFIG_LWIP_DEBUG` / Wi-Fi / esp-tls 的
  DEBUG 日志——115200 串口会被刷屏并拖慢/拖超时 SNTP 与 TLS 握手
  （`CONFIG_LOG_MAXIMUM_LEVEL_DEBUG=y` 仍允许运行时按 tag 调高）
- `CONFIG_MDNS_ENABLE_CONSOLE_CLI=n`
- `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`（mbedTLS 缓冲放 PSRAM）

## 显示条带缓冲与内部 RAM

- 屏幕条带缓冲必须放在**内部 DMA RAM**：ESP32-S3 虽支持 SPI DMA 直接读 PSRAM，但在
  40 MHz QSPI + CPU 同时向 PSRAM 绘制时会触发 `spi_master: DMA TX underflow detected`，
  随后 `panel_io_spi_tx_param: recycle spi transactions failed` / `draw_bitmap failed`。
- 条带改为 `STRIP_ROWS = 10`（`main/config.hpp`，同步 `BSP_LCD_STRIP_ROWS=10`）：
  每个缓冲 `360×10×2 = 7200` 字节，2 核 × 双缓冲共 **28.8 KB** 内部 DMA RAM
  （原 20 行需要 57.6 KB）。`main/shapogfx_main.cpp` 在 `net::init()` **之前**调用
  `board::prepareDisplayMemory()` 预分配这 4 个 64 字节对齐缓冲，此时内部 RAM 连续充足；
  `PanelOut::init()` 随后复用，不再二次分配。启动日志：
  `PANEL_OUT: strip buffers: 4 x 7200 bytes in internal DMA RAM (64-byte aligned, need 28800 bytes)`。
- 为给上述缓冲和 Wi-Fi 留出内部 RAM：
  - 网络任务栈（20 KB）用静态 TCB + PSRAM 栈（`xTaskCreateStaticPinnedToCore`，依赖
    `CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM` 与 `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY`），
    日志 `NET: network task stack: 20480 bytes in PSRAM`，无 PSRAM 时自动回退内部栈；
  - mbedTLS 内存分配切换为外部 PSRAM：`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`
    （`sdkconfig.defaults` 已加入；否则 2×16 KB TLS 缓冲会按默认阈值留在内部 RAM，
    HTTPS 天气请求可能内存不足）。

## 上机预期日志

```
I (...) PANEL_OUT: strip buffers: 4 x 7200 bytes in internal DMA RAM (64-byte aligned, need 28800 bytes)
...（显示/IMU 初始化）...
I (...) PANEL_OUT: panel out ready: 360x360, strips of 10 rows, 2 queue(s)
board: 360x360, 36 strips of 10 rows, 2 core(s); internal RAM free ..., PSRAM free ...
I (...) NET: network task stack: 20480 bytes in PSRAM
I (...) NET: SoftAP provisioning mode: SSID 'SnowGlobe-Setup', mDNS http://snowglobe.local, portal http://192.168.7.1/
I (...) NET: mDNS ready: http://snowglobe.local
I (...) NET_HTTP: HTTP server ready on port 80 (mDNS http://snowglobe.local)
# 手机访问并提交配网后：
I (...) NET: provisioning: trying 'MyWiFi'...
I (...) NET_WIFI: got IP 192.168.x.x
I (...) NET: station mode ready: ssid 'MyWiFi', ip 192.168.x.x, mDNS http://snowglobe.local (first connection)
snowglobe: station connected -> main scene
I (...) NET: SNTP started: ntp.aliyun.com
I (...) NET: time synced via SNTP ntp.aliyun.com: 2026-... (CST-8)
I (...) WEATHER_OM: 39.9042,116.4074: -6 C, code 0 -> clear, wind 1.6 m/s from 218 deg
I (...) NET: weather refresh done: 4/4 cities (provider open-meteo)
snowglobe: weather from open-meteo for city 1: clear -6.0 C
```

## 验证与排查

- 配网前白屏显示 `http://snowglobe.local` / `http://192.168.7.1`；若手机浏览器打不开
  `snowglobe.local`，使用 `192.168.7.1`；mDNS 需要手机支持 `.local` 解析。
- 提交错误密码：页面显示 `无法连接 Wi-Fi...` 并恢复 AP；重新提交即可。
- 配网成功后屏幕直接进入雪景球；若停留在白屏，检查串口是否出现 `got IP` /
  `station mode ready`，确认路由器为 2.4 GHz 且信号正常。
- 天气页面一直显示“等待首次天气查询”或添加城市提示查询失败：确认设备已连网、
  天气功能开关已开启（`CONFIG_SNOWGLOBE_FEATURE_WEATHER`），并查看 `WEATHER_OM`
  日志中的 HTTP/TLS 错误（HTTPS 校验依赖正确系统时间）。
- NTP/天气排查要点（本版已处理）：
  - SNTP 回调只置位标志，状态更新/日志在 netTask 执行，避免占用 lwIP tcpip 任务
    的小栈；tcpip 栈提高到 4096。
  - netTask 优先级 6（高于 core1 绘制任务 5），避免 HTTPS/TLS 被持续渲染饿死。
  - 关闭 Wi-Fi modem sleep（`esp_wifi_set_ps(WIFI_PS_NONE)`），APSTA 下降低
    DNS/SNTP/TLS 丢包与延迟。
  - 默认不再打开 Wi-Fi/lwIP/esp-tls DEBUG 日志，避免 115200 串口阻塞导致超时。
  - SNTP 未同步时每 45 s 重启一次，并在 4 s 后以 HTTP Date 兜底，同时轮询
    `esp_sntp_get_sync_status()` 与系统时间作为回调丢失的兜底。
  - **DNS 全部走路由器转发**（不使用 114 / 223.5.5.5 / 119.29.29.29 等外部公共 DNS，
    该网络封锁外网 UDP 53 与到公共 IP 的直连）：主 DNS = DHCP 下发的 DNS（无效时用
    网关 IP），备/第三 DNS = DHCP 备用 DNS 或网关 IP；所有槽位保持一致，DHCP 续租或
    重新配网也不会残留外部 DNS。主 DNS 落在本机 SoftAP 网段 `192.168.7.0/24` 时不采用。
  - DNS 探针使用 `getaddrinfo("api.open-meteo.com")`（实际业务使用的域名）验证路由器
    转发，失败时仅清空 DNS 缓存并通过路由器重试，绝不切换到外部 DNS；captive DNS 只
    绑定 `192.168.7.1`（只应答接入 SoftAP 的客户端）。
  - HTTP 校时失败后会探测 `http://connect.rom.miui.com/generate_204`：返回非 204
    判定为强制门户/HTTP 劫持，日志打印 `captive portal detected ...`，管理页顶部显示
    红色提示“网络需要网页认证（强制门户）”，此时需先用手机/电脑在浏览器登录该 Wi-Fi，
    或更换可正常上网的 2.4 GHz 网络。
  - SNTP 服务器（`ntp.aliyun.com` / `pool.ntp.org` 等候选）先经路由器 DNS 解析，选用
    得到公网 IP 的服务器并以解析出的 IP 启动（在 netTask 中执行，不阻塞 Wi-Fi 事件任务）。
    HTTP Date 兜底首选 `api.open-meteo.com`（该网络下可正常解析到公网 IP 并走 HTTP），
    其余候选为 qq / aliyun / baidu（解析到私有 IP 的域名直接跳过）。
  - Open-Meteo 请求（天气与 Geocoding）直接使用完整 URL + 系统证书包 + `esp_http_client_perform()`：
    先 HTTPS，失败再降级 HTTP；不再自建 DNS/DoH 预解析、直连 IP 或固定证书链，
    与 `test-helloworld/main/test_http.c` 的可用写法保持一致。
  - 开机使用已保存 Wi-Fi 时若首次连接快速失败（如 reason 201 NO_AP_FOUND），15 s 内
    每 5 s 重试一次，避免刚上电扫描未稳定就误回退到配网页。
  - 开机界面：有已保存 Wi-Fi 时先显示白屏 `Connecting...`，连接成功进入主场景，
    失败切到白屏 URL 配网页；没有凭据直接显示 URL 配网页；重新配网回到 URL 页。
  - 默认场景：无网络数据时为晴天 + 白天（`defaultWeather()` = Clear/12°C/12:00，
    未知时间槽默认 day），校时/天气到达后再切换为真实城市时间与天气。
  - 网络阻塞操作（DNS/HTTP/TLS/Geocoding）期间 `net::networkBusy()` 为真，板级
    改为仅用 core0 单核渲染（约 12–15 fps），core1 留给网络任务，避免 TLS/请求
    期间动画整帧卡死；操作完成后恢复双核渲染。
  - 天气刷新按城市成功数决定重试：全部成功 300 s 后再刷，有失败 30 s 后重试。
  - 若仍无法解析/连接：确认上级网络不是强制门户（需网页登录）或劫持 53 端口，
    换一个能正常上网的 2.4 GHz Wi-Fi 验证。`CONFIG_LWIP_MAX_SOCKETS=16`
    给 SNTP + HTTP 校时 + Open-Meteo HTTPS + httpd + mDNS 并发留出余量。
- 模式在编译期由 Kconfig `CONFIG_SNOWGLOBE_MODEL_*` 单选（一次只编入一个模型）；选中模型
  的可用性由 littlefs `/model/<id>.json` 决定（本地 `data/model/<id>.json`），缺少清单时
  回退到已编译的模型，其他未编译模型的清单会被忽略。
- 若出现 `DMA TX underflow` / `panel output failed`：确认运行的是本版固件（条带缓冲应显示为内部 DMA RAM）；若需更高帧率，可在确认内存余量充足后
  调整 `STRIP_ROWS`（例如 12 或 16 行，会增加内部 RAM 占用）。
- HTTPS 使用 ESP-IDF 内置证书包（`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_FULL=y`），
  CA 轮换时随 IDF 更新即可，无需手动替换证书文件。

- 重新配网：station 管理页右上角“重新配网”按钮（POST `/api/reprovision`）会清除
  NVS 中 `wifi` 命名空间、断开 station、停止 SNTP，并回到白屏配网页面；SoftAP
  `SnowGlobe-Setup` 始终开启（APSTA），手机连接热点后访问 `http://192.168.7.1`
  或 `http://snowglobe.local` 重新提交即可。
- SoftAP 网段改为 `192.168.7.0/24`（原 `192.168.4.0/24`）：不少上游强制门户/LAN 占用
  `192.168.4.1`，APSTA 下会与 SoftAP 地址冲突并把上游门户遮蔽成本机 httpd。
- 开机读取已保存 Wi-Fi 失败的修复：`esp_wifi_set_mode(WIFI_MODE_APSTA)` 提前到
  `configureAp()/configureSta()` 之前（`esp_wifi_set_config()` 要求接口已由 mode 启用，
  否则保存的 SSID 会被静默拒绝，导致每次重启都回到配网页）。

## 已知限制

- 原工程中的音频、摄像头、WiFi/BLE 其它协议、OTA、LVGL UI 等未移植。
- 本工程尚未在实机验证（当前无板卡连接）；编译通过，网页与配网逻辑按 ESP-IDF WiFi/
  HTTP/mDNS API 实现。
- 配网成功后 SoftAP 仍保持开启（APSTA），手机可继续通过 `192.168.7.1` 或
  `http://snowglobe.local` 访问；切回原局域网后建议使用 `snowglobe.local`。
- 本板未接 RTC；校时前 HUD 时钟显示 `--:--`；SNTP 校时后若所选城市天气尚未缓存，
  先按设备本地时间（CST-8）和默认日出日落显示时钟/时间槽；天气到达后切换为该城市
  当地时间与日出日落。添加城市时城市查询在 HTTPD 任务中同步执行，最长约 1–3 秒
  （超时上限 15 秒），期间其他网页请求会等待。
- Key（TouchKey）阈值/消抖在对应板子 `board_config.h` 的 `BOARD_KEY_THRESHOLD` /
  `BOARD_KEY_DEBOUNCE_ACTIVE` / `BOARD_KEY_DEBOUNCE_INACTIVE` 调整（可用
  `E:/project/esp32/project-test-s3-touch/tools/touch_tuner.py` 调好后“导出参数”复制粘贴）；
  IMU 安装方向在同文件 `BOARD_IMU_AXIS_X/Y/Z` 调整；电池分压/采样参数在
  `BOARD_BAT_*` 调整。
