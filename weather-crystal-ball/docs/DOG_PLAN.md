# 狗狗例程完善方案 v2 — 场景 / 交互 / 动作 / 情绪气泡设计（参考《任天狗》）

方向：**不做养成数值**（无饥饿/亲密度/训练/比赛/存档）。只做三件事：
1. **场景**：给雪景球里加一个狗窝和配套小道具，让狗有“家”可回、可钻、可趴。
2. **交互**：用 IMU 手势（轻摇、剧晃、倾斜、颠动、旋转、静止）和 TouchKey 触发狗的反应；狗自己也会因静止/天气/时间进入休息。
3. **动作与表现**：补齐趴下/睡觉/嗅/刨/看镜头/歪头等骨骼动作，头顶用 2D 气泡显示当前心情。

> **实现状态（2026-12-30，v2 架构重构）**：Phase 1~4 已落地并构建通过。
> - 架构：`model_dog.cpp` 内实现分层状态机 + 加权行为选择 + 动作调度：所有输入统一为 `DogEvent`（类型/强度/时间戳），`DogBehavior`（Idle/Wander/Rest/Interaction/Reaction）、`DogPosture`（Stand/Sit/Lie/Sleep）、`DogLocation`（Outside/Inside/Doorway）独立维护；`DogEmotion{mood,intensity,decayRate}` 衰减并影响权重/骨骼修饰/气泡/粒子；动作表支持 Loop/OneShot/Sequence、过渡、抢占/取消、完成回调与强度；优先级为 强 IMU > 主人交互/语音 > 普通 IMU > 情绪 > 自主 > 待机，强事件抢占、睡眠先 `wake`、同类冷却、过期事件丢弃、动作结束重评估、进出窝位置/可见性一致。
> - 动作库：`sit spin wag bark bow shake dance stretch jump run trot lie sleep wake sniff dig look tilt beg paw roll chew zoomies tail_chase shake_off peek enter exit call`，全部程序化骨骼 + ROOT 位移，不新增 GLB clip；每帧以蒙皮网格最低点对齐地面（`groundLift_`），跳跃片段竖直幅度缩放，修复趴/坐/打滚等动作浮空或陷地。
> - 自主行为：`weight = baseWeight * moodWeight * contextWeight * repeatPenalty`，结合情绪/降雪/时段/静止/位置；保留避障与随机游走并增加回窝目标。
> - 交互：`app.cpp` IMU 手势（滞回+冷却+互斥窗口）、TouchKey 短按=呼唤 / 双击=逗狗、语音事件（`ModelGesture::VoiceWake/VoiceCommand`，串口 `dog voice` 模拟）、串口 `dog status/gesture/mood`；`/api/dog` 返回 mood/behavior/posture/location/action。
> - 气泡：`main/modes/snowglobe/dog_bubble.*` 像素图标 + 弹出/悬浮/淡出（Kconfig `SNOWGLOBE_DOG_BUBBLE`）。
> - 未做：Phase 5 音频/GLB 新 clip、独立道具（食盆/球/骨头）与网页情景分组仍为可选后续。

现状基础：`main/models/model_dog/src/model_dog.cpp` 已有蒙皮 GLB（Trot/Run/Jump 三段 clip）+ 程序化骨骼动作 8 个（sit/spin/wag/bark/bow/shake/dance/stretch），随机游走带避障（`floorSpotOk/pathClear`，避让 `DRIFTS/TREES`）；`app.cpp` 已有 IMU 读入、摇晃检测（`amag > 1.75g` 或 `gmag > 6 rad/s` → `globe.shake()`）、`shakeAccel_` 传入模型 `updateParticles()`；HUD 与文字叠加已有按 strip 绘制的 2D 管线；无触摸屏、无麦克风、音频未接。

## 1. 场景设计

### 1.1 狗窝（Doghouse）

- **形态**：木质小屋，尖顶（双坡屋顶），正面拱形门洞（门内做暗色内壁），门口一块小雪垫/脚垫，屋顶挂小名牌；屋顶在冬季按 `ctx.snowCover` 叠加雪盖网格，夏季无雪。卡通配色与现有 toon 着色器一致（新增一个顶点色材质或复用 `m.wall/m.snow/trunk` 槽位）。
- **位置**：地面圆盘靠后区域，建议候选 `(0.02, 0, -0.42)` 或 `(-0.38, 0, -0.08)`，实现时用现有 keep-out 规则校验（距 `DRIFT_XZ`、`TREE_XZ`、`FLOOR_R` 均留余量），并把狗窝加入新的避障表 `DOGHOUSE_XZ + HOUSE_R`。
- **尺寸**：约 0.30 宽 × 0.26 深 × 0.30 高（世界单位），门洞宽约 0.13、高约 0.15，狗（scale 0.45）能整体走入并被门框遮挡。
- **交互**：
  - 门洞前设一个“门口位” `DOOR_FRONT`，狗可走到门口 → 转身/低头钻入 → 进入屋内后不再绘制（或仅露尾巴/头）→ 需要时再探出头或走出。
  - 休息/睡觉默认回窝：走到门口 → 进屋或趴在门口脚垫上。
  - 叫它（TouchKey 短按）时从屋里探出头或走出来。
- **实现位置**：作为 dog 模型自身的一部分在 `DogModelImpl::build()` 中提交（不依赖场景，模型被换掉时狗窝一起消失）；静态网格用 `MeshBuf` 在初始化时构建一次，存 PSRAM/静态数组，材质用顶点色 + `toonVertexShader`。

### 1.2 配套道具（轻量、可选）

| 道具 | 作用 | 备注 |
|---|---|---|
| 食盆/水盆 | 装饰 + 狗嗅/舔的交互点 | 可选，不接数值 |
| 小球 | 狗追/拨/叼 | 简单球体，Phase 3 可做“踢球”交互 |
| 骨头 | 趴着啃 | 静态小模型，配合 `chew` 动作 |
| 脚垫 | 门口休息位 | 扁平圆角矩形，贴地 |

原则：道具不挡镜头、不超出玻璃罩、不参与复杂物理。

### 1.3 季节/时间联动

- 冬季：狗窝屋顶、脚垫有雪；狗抖毛时溅雪粒。
- 夏季：屋顶无雪；狗更爱趴门口阴凉处。
- 夜晚：狗更易犯困，气泡出现 `Zzz` 频率提高；白天更活跃。
- 天气：下雪时狗会抬头看雪/追雪花（Phase 2/3）。

## 2. 交互设计

### 2.1 IMU 手势词汇表

在 `app.cpp` 现有 IMU 数据上做一层手势识别（新文件 `main/app/gesture.hpp/.cpp`，输出事件给当前模型）：

| 手势 | 判定（草案） | 狗的反应 | 气泡/粒子 |
|---|---|---|---|
| 轻摇/抚摸 | 持续小幅晃动，加速度 1.1~1.5g 或低角速度，持续 >0.6s | 眯眼享受、歪头、摇尾、身体轻蹭；趴着时被摸会翻身露肚皮 | ❤️ 爱心粒子 + 开心气泡 |
| 剧烈摇晃 | 现有 `amag>1.75g` 或 `gmag>6` 且持续/强度高 | 先受惊（竖耳、后退半步、`bark`），雪停后 `shake` 抖雪；高兴奋时改为 `spin`/`dance`/兴奋绕圈 | `!` 受惊气泡、雪花飞溅、雪屑粒子 |
| 单次甩动 | 单次高加速度尖峰后迅速归零 | `bow` 邀请玩 / 吓一跳回头 | `?` 或 `!` |
| 上下颠动 | 周期性竖直加速度，2~4 Hz，连续 ≥3 次 | 跟着节奏蹦跳（`jump`/`dance`），越颠越兴奋 | 🎵 音符气泡 |
| 持续倾斜 | 重力方向偏离 >35° 并保持 >1s | 顺着坡方向滑步/歪头好奇/侧身站 | `?` 好奇气泡 |
| 旋转/转圈 | 陀螺仪 z 轴持续同向转动 | 追尾巴转圈（`spin` + 头追尾）或跟着转 | 眩晕气泡（转久了） |
| 倒置/翻转 | 重力反号（屏幕朝下/倒拿） | 四脚朝天打滚/露肚皮（`roll` 变体） | 开心或晕眩气泡 |
| 静止 | 无显著 IMU 活动持续 8~15s（依时段/天气） | 从站立 → 趴下（`lie`）→ 困了闭眼睡（`sleep`）；睡着后偶发耳朵/尾巴抽动 | `Zzz` 气泡、缓慢呼吸 |
| 被摇醒 | 睡觉期间剧烈摇晃 | 惊醒、起身、甩头 | `!` 气泡 |

判定要点：
- 用滞回 + 冷却（如剧烈摇晃冷却 0.85s 沿用现有），避免一次动作触发多个事件。
- 事件带强度 `strength`，决定动作幅度、气泡持续时间、粒子数量。
- 双板 IMU 型号不同（量产 LSM6DS3TR-C / 开发板 MPU6050），阈值做成常量表 + 串口 `dog gesture <name> [strength]` 强制触发，便于调试与回归。

### 2.2 TouchKey 交互

| 操作 | 当前行为 | 新行为（仅 dog 模型激活时） |
|---|---|---|
| 短按 | 文字叠加/立牌翻图 | **呼唤/摸头**：狗看向镜头/转头、摇尾、走过来（`come`）；若在屋里则探头或走出；睡着则抬头看你。长按 HUD、3s 重校准、文字叠加优先级不变（Kconfig `SNOWGLOBE_DOG_TOUCH` 可关）。 |
| 连续两次短按 | — | **逗它/丢雪球**：狗兴奋跳起/追雪粒（可 Phase 3 再做） |
| 长按 | HUD | 不变 |

### 2.3 其他入口

- 串口：`dog <action>` 保留并扩展新动作；新增 `dog mood <name>`、`dog gesture <name>`、`dog call` 便于调试。
- 网页 `/api/dog`：GET 返回动作列表 + 当前心情/行为 + 新动作；`modes.html` 按“动作 / 情景（受惊、抚摸、休息、叫来）”分组，不做养成面板。
- 不做：喂食/洗澡/训练/比赛/存档。

## 3. 动作设计

现有：`sit spin wag bark bow shake dance stretch jump run trot`。新增动作沿用 `Act` 程序化骨骼叠加（`rig_.rotate(node, angle, axis)` + root 位移/旋转），不新增 GLB clip；能复用 `NODE_*` 骨骼（ROOT/HIPS/SPINE/HEAD/CHIN/EAR/TAIL/前后腿）。

| 新动作 | 说明 | 实现要点（骨骼） | 时长/循环 |
|---|---|---|---|
| `lie`（趴下） | 前腿前伸、后腿收拢、肚子贴地、头抬起或搭爪 | ROOT 下沉 ~0.16；HIPS/SPINE 反向旋转压平；前腿 upper 前折、后腿折叠；尾巴贴地慢摆 | 过渡 0.5s，保持 |
| `sleep`（睡觉） | 在 `lie` 基础上头枕前爪、耳朵放松、缓慢呼吸 | HEAD 下压 + CHIN 收；SPINE 随正弦轻微起伏（0.25Hz）；偶发耳朵/尾巴抽动 | 循环 |
| `wake`（醒来） | `sleep/lie` → 站起，前腿撑起、伸懒腰 | 过渡 0.7s，可接 `stretch` | 一次性 |
| `sniff`（嗅） | 低头鼻尖贴近地面左右扫、尾巴慢摇 | SPINE/HEAD 下压，HEAD 左右 yaw 正弦；配合鼻子前粒子（可选） | 2s |
| `dig`（刨） | 前爪交替快速刨地，雪屑飞溅 | 前腿 upper/lower 交替快摆；粒子从爪下向后喷雪粒 | 1.5s |
| `look`（看镜头） | 转头看向观众方向、竖耳 | HEAD yaw/pitch 朝相机方向（可用 `ctx.camEye` 算方向）；EAR 竖起 | 保持/2s |
| `tilt`（歪头） | 好奇歪头，左右各一次 | HEAD z 轴 ±0.35，配合单耳上抬 | 1.5s |
| `beg`（作揖/乞求） | 坐姿抬前爪上下摆动 | 先 `sit` 姿态 + 前腿抬起，身体微后仰 | 2s |
| `paw`（握手） | 坐姿伸出一只前爪 | `sit` + 单前腿前伸 | 1.5s |
| `roll`（打滚/露肚皮） | 侧躺翻滚、四脚朝天晃 | ROOT 绕 Z 轴转 ±π/2 + 腿弯曲摆动；或 root roll 360 一圈 | 2s |
| `chew`（啃骨头） | 趴着低头啃 | `lie` + 下巴/头小幅快速点动 | 循环 |
| `zoomies`（兴奋跑） | 短时间高速绕圈/折返跑，急停摇尾 | 状态机：`runMode_` 提速 + 随机目标 + 短间隔；带 `happy` 气泡 | 3~5s |
| `tail_chase`（追尾巴） | 原地转圈、头追尾巴 | `spin` + HEAD 反向 yaw 追随 | 2~3s |
| `peek`（探头） | 从狗窝门内探出头/前半身 | ROOT 移到门口内侧，仅头/前身露出；配合 `look` | 保持 |
| `enter/exit`（进出窝） | 走到门口 → 钻入消失 / 走出 | 路径到 `DOOR_FRONT` → 沿门轴位移进/出，屋内隐藏绘制 | 1~1.5s |
| `shake_off`（抖雪） | 现有 `shake` 增强：抖落雪花 | 复用 `Shake` + 雪屑粒子（受惊/雪后触发） | 1.4s |

### 3.1 行为状态机（替代纯随机游走）

```
Rest(趴/睡)  <-->  Idle(站/坐/嗅/看镜头/歪头)
   |                  |
   |            Wander(走/跑/跳)
   |                  |
   +----------> Trick/React(动作反应：受惊/开心/邀请玩/抖雪...)
   |                  |
   +----------> House(进屋/门口休息/探头/出屋)
```

- **Idle 子行为**：不再等概率抽全部动作；由情绪 + 时段 + 天气加权（如开心→摇尾/蹦跳/追尾；好奇→嗅/歪头；困→趴下/睡）。
- **静止计时**：IMU 静止 + 狗处于 Idle/Wander 结束 → 自动 `lie`，再过一会儿 `sleep`；睡觉默认回窝或原地趴。
- **打断规则**：IMU 强事件 > TouchKey > 当前动作；`lie/sleep` 可被任何强事件打断并播放 `wake`。
- **情绪模型**（瞬时，不持久化）：
  - 枚举：`Calm / Happy / Excited / Startled / Dizzy / Sleepy / Curious / Proud`。
  - 字段：当前情绪、强度 0..1、剩余时间；事件写入并覆盖低优先级情绪；超时衰减回 `Calm`。
  - 情绪只影响：idle 姿态修饰（尾巴摆幅/频率、耳朵角度、头高低）、动作抽取权重、气泡图标/文案。
- **随机游走保留**：`Wander` 子状态沿用现有避障，目标点排除狗窝占地；新增“回窝”目标。

## 4. 情绪气泡设计（2D 覆盖层）

- **锚点**：狗头世界坐标（`headWorldPos()`：狗位置 + 高度 ~0.30 + 朝向偏移）→ 用 `SnowGlobe::project()` 投影到屏幕坐标；夹紧在玻璃罩内（半径 `GLASS_R - 8`），避免出圆屏。
- **绘制**：新增 `DogBubble`（`main/modes/snowglobe/dog_bubble.hpp/.cpp` 或并入 `hud` 管线），在 `globe.draw()` 之后、`hud.draw()` 之前按 strip 绘制，复用 `Graphics2D::fillRoundRect` + 矢量图标。
- **造型**：白色圆角气泡 + 深色描边 + 指向狗头的小尾巴 + 轻微阴影；弹出时 0→1.1→1 回弹缩放，悬浮上下 2px 呼吸，结束淡出。
- **内容**：
  - 图标：❤️ 开心、🎵 兴奋、`!` 受惊、`?` 好奇、`Zzz` 困/睡、💧 晕/汗、✨ 得意、雪花 好奇雪、爪印 想玩。
  - 可选短文案（用现有中文字体，1 行 ≤6 字）：“好困…”、“陪我玩”、“吓我一跳”、“再晃要晕啦”、“喜欢你”。
- **规则**：事件气泡优先并打断当前气泡；`Calm` 不显示；同一气泡冷却 ≥2s；HUD 展开时上移或隐藏避免重叠；`sleep` 时周期性冒 `Zzz` 小气泡。
- **粒子联动**：`ModelParticle` 输出爱心/星星/雪屑/汗滴（现有 `getParticles()` 管线，注意 `MAX_MODEL_PARTICLES` 上限）。

## 5. 架构与文件改动

| 文件 | 改动 |
|---|---|
| `main/app/gesture.hpp/.cpp`（新增） | IMU 手势识别（轻摇/剧晃/甩动/颠动/倾斜/旋转/倒置/静止），输出事件+强度 |
| `main/model/include/model.hpp` | `Model` 增加可选接口：`onInput(const ModelInput&)`（手势/按键/时间）、`mood()`/`bubble()`（锚点+图标+文案+年龄）、`cameraAnchor`；保持默认空实现兼容 house/tree/standee |
| `main/models/model_dog/src/model_dog.cpp` | 行为状态机、情绪、新动作、狗窝/道具网格、进屋遮挡、粒子；可拆分为 `dog_actions.cpp` / `dog_house.cpp` 保持可读 |
| `main/modes/snowglobe/snowglobe.hpp/.cpp` | 暴露 `project(world→screen)`（或 `dogScreenAnchor`）；把模型 input/bubble 数据透传给 app |
| `main/modes/snowglobe/dog_bubble.*`（新增） | 气泡绘制与动画 |
| `main/app/app.cpp` | 手势检测接入 `updatePerturb`；dog 激活时短按改呼唤；调用 `model->onInput()`；串口 `dog gesture/mood/call` |
| `main/web/web_modes.cpp`、`modes.html` | 动作列表按“动作/情景”分组，显示当前心情/行为；不新增养成 API |
| `main/Kconfig.projbuild` | `SNOWGLOBE_DOG_TOUCH`（短按接管，默认 y）、`SNOWGLOBE_DOG_BUBBLE`（气泡开关，默认 y） |
| `docs/DOG_PLAN.md`、`README.md`、`docs/MODELS.md` | 同步方案与模型说明 |

### 关键接口草案

```cpp
struct ModelInput {
  enum Kind : uint8_t { Gesture, Key, TimeOfDay, Weather } kind;
  uint8_t event;      // Gesture: Gentle/Shake/Flick/Bounce/Tilt/Spin/Flip/Still/Wake
  float strength;     // 0..1
  float value;        // 角度/时长等
  uint32_t timeMs;
};

struct ModelBubble {
  bool valid = false;
  g3::vec3f anchor = {};   // 世界坐标（狗头）
  uint8_t icon = 0;        // 0 none, 1 heart, 2 note, 3 exclaim, 4 question, 5 zzz, ...
  char text[24] = {};      // 可选短文案
  float age = 0.0f;        // 秒
  float life = 2.0f;       // 秒
  uint32_t serial = 0;     // 变化时重播弹出动画
};
```

## 6. 分阶段计划

### Phase 1 — 场景：狗窝与道具（P0）
1. 狗窝静态网格 + 材质 + 冬季雪盖；加入避障表与门口位。
2. 进出窝动作（走到门口→钻入隐藏/走出）、门口休息位；可选食盆/球/骨头/脚垫。
3. 季节/时间对屋顶雪盖的影响。

验收：狗能走到门口钻进钻出、被门框正确遮挡；不会穿过狗窝；换其他模型时无残留；两块板构建通过。

### Phase 2 — 动作与行为状态机（P0）
1. 新动作：`lie / sleep / wake / sniff / dig / look / tilt / beg / paw / roll / chew / tail_chase / peek`（先做核心 lie/sleep/wake/sniff/look/tilt，其余跟进）。
2. 行为状态机 + Idle 加权抽取 + 静止自动趴下/睡觉 + 打断规则。
3. 情绪模型与 idle 姿态修饰。

验收：串口可逐个触发动作且无穿模/明显僵硬；静止 10s 内自动趴下、再睡；触摸/摇晃可唤醒。

### Phase 3 — IMU 手势与 TouchKey 交互（P1）
1. `gesture` 检测器（8 类手势）+ 滞回/冷却 + 串口强制触发。
2. 手势→反应映射（轻摇=抚摸、剧晃=受惊/抖雪、颠动=蹦跳、倾斜=歪头/滑步、旋转=追尾、倒置=打滚、静止=休息、睡中被晃=惊醒）。
3. TouchKey 短按=呼唤/摸头（dog 激活时接管，长按 HUD 不变）；双短按=逗它（可后置）。
4. 粒子反馈：爱心、雪屑、星星、汗滴、音符。

验收：每类手势稳定触发对应反应且不连发；双板阈值可通过常量/配置微调；长按 HUD、文字叠加、立牌翻图不回归。

### Phase 4 — 情绪气泡（P1）
1. 世界→屏幕锚点投影 + 气泡绘制（圆角+尾巴+图标+可选短文案+弹出/呼吸/淡出动画）。
2. 事件→气泡映射与优先级/冷却；睡觉周期 `Zzz`；HUD 展开避让；圆屏边界夹紧。
3. 网页/串口显示当前心情与行为（可选）。

验收：气泡稳定跟随狗头、不出圆屏、不遮挡 HUD；事件触发即时显示且不刷屏；关闭 `SNOWGLOBE_DOG_BUBBLE` 编译无回归。

### Phase 5 — 打磨与可选（P2）
1. 新增 GLB clip（可选，若能重导 `roll/down/sleep` 等则替换程序化骨骼）。
2. 音频（可选）：MAX98357A 播放预合成 bark/whine/pant，动作同步，Kconfig 开关。
3. 性能：粒子/网格预算实测，睡眠时降动画更新频率；README/docs 完善。

## 7. 约束与风险

- **投影与遮挡**：气泡锚点需在 `SnowGlobe` 内用现有 `project()`；狗进屋时气泡应隐藏或锚在屋顶。
- **骨骼动作自然度**：`lie/sleep/roll` 需要 root 下沉与多骨骼配合，需逐个对照 GLB 骨骼轴向调参；必要时加过渡混合（`actionEnv` 已有）。
- **TouchKey 冲突**：短按现被文字叠加/立牌占用 → 仅 dog 模型激活且无文字脚本时接管；Kconfig 可关；长按 HUD 不变。
- **IMU 双板差异**：LSM6DS3TR-C vs MPU6050 零偏/噪声不同，手势阈值集中定义并支持串口注入模拟。
- **性能**：狗窝网格与粒子走现有 PSRAM/静态缓冲；气泡 2D 矢量每帧绘制量小，注意与 HUD 同帧时 strip 开销。
- **兼容**：`Model` 新接口全部默认空实现，house/tree/standee 不受影响；`/api/dog` 旧字段/动作名保留。

## 8. 建议落地顺序

1. 先做 Phase 1（狗窝 + 进出窝），场景立起来后所有动作/交互才有“家”。
2. 再做 Phase 2 的 `lie/sleep/wake/look/tilt` + 状态机（不依赖 IMU，串口即可验证）。
3. 接 Phase 3 手势检测与映射，同时加粒子反馈。
4. 最后 Phase 4 气泡，把情绪可视化；Phase 5 按需。
