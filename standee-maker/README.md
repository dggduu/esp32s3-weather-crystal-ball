# Standee Maker — 浏览器端立牌模型转换器（JS 库 + 离线 PWA）

把一张角色图片（透明底 PNG 或白底 JPG/WebP）转换成本项目立牌模式使用的 `.sst` 资源。
转换完全在手机/电脑浏览器里完成（PWA + 纯 JS 库），**不在 ESP32 上运行、也不占用设备内存/CPU**；
生成 `.sst` 后下载并到设备网页上传，或直接通过局域网接口上传到设备。

转换结果与设备端 Python 工具 `weather-crystal-ball/tools/img2standee.py` **逐字节一致**（见下方测试）。

## 目录

| 文件 | 说明 |
| --- | --- |
| `standee_maker.js` | 转换库（UMD，浏览器挂到 `window.StandeeMaker`，Node 可 `require`），无 DOM 依赖 |
| `app.js` | 页面交互：图片解码与缩小、参数表单、预览、下载、设备上传 |
| `index.html` | 应用页面（PWA 入口） |
| `manifest.webmanifest` / `sw.js` / `icons/` | PWA 清单、Service Worker（离线缓存应用外壳）与图标 |
| `tests/` | 与 Python 参考实现的逐字节对照测试（Node + Pillow） |

## 使用

### 1. 打开 / 安装为 PWA

- **本地临时使用**：在本目录执行 `python -m http.server 8080`，手机或电脑浏览器访问 `http://<电脑IP>:8080/`（仅 HTTP，可直接“上传到设备”）。
- **在线使用（推荐）**：仓库内置 GitHub Pages 自动部署工作流（`.github/workflows/standee-maker-pages.yml`），
  只发布 `standee-maker/` 目录。首次使用需在 GitHub 仓库 **Settings → Pages → Build and deployment → Source**
  选择 **GitHub Actions**（只需设置一次），之后每次推送改动 `standee-maker/` 都会自动发布到
  **<https://dggduu.github.io/esp32s3-weather-crystal-ball/>**。
  手机浏览器打开后“添加到主屏幕”，Service Worker 会缓存应用外壳，之后**断网也能使用**（连接设备热点时正好没有外网）。
- **自托管**：把整个 `standee-maker/` 目录复制到任意 HTTPS 静态站点即可。页面全部使用相对路径，
  放在域名子目录下也能正常工作。

### 2. 转换与上传

1. 选择图片（推荐透明底 PNG；白底图会按容差自动抠白底）。大图会先在浏览器内等比缩到 ≤1024 像素再处理。
2. 填写资源名称（字母/数字/下划线/连字符，≤31 字符，同时作为 `.sst` 文件名和设备里的显示名）。
3. 选择贴图分辨率（默认 256×256，128 KB 纹理；`.sst` 约 142 KB）。
4. 点击 **生成 .sst**，预览贴图并查看统计信息（轮廓边数/三角面数/文件大小）。
5. 任选一种保存方式：
   - **下载 .sst 文件**：把文件发到手机/电脑后，在设备网页 `http://192.168.7.1`（或设备 IP）的
     “模型与文件 → 立牌模型资源”里点击“上传 .sst”，再点“使用”。这种方式在任何网络环境下都可用。
   - **上传并切换立牌**：页面以 HTTP/localhost 打开、且与设备在同一局域网（或连着设备热点）时，
     填好设备地址（默认 `http://192.168.7.1`）→“测试连接”→“上传并切换立牌”。
     它会调用设备现有接口 `POST /api/files/upload?path=/standee/<名称>.sst` 和
     `POST /api/resources/select`（`{kind:"standee", id:"<名称>"}`）。
     需要固件开启“模型与文件”（`CONFIG_SNOWGLOBE_FEATURE_FILES`，默认开启）并允许跨域（已内置 CORS 响应头）。
     注意：HTTPS 页面会被浏览器禁止访问局域网 HTTP 设备（混合内容），此时请使用“下载 .sst 文件”。

> 设备对 `.sst` 的约束（库会按同样规则校验）：纹理为 8–512 的 2 的幂，`rimVerts ≤ 4096`，
> `rimIndices ≤ 16384`，文件头为 `SST1`。每台设备最多列出 32 个 `.sst`，littlefs 约 3.94 MB。

## JS 库 API

```js
// 浏览器：<script src="standee_maker.js"></script> → window.StandeeMaker
// Node：const StandeeMaker = require('./standee_maker.js');

const result = StandeeMaker.convert(rgba, width, height, options);
// rgba: Uint8Array/Uint8ClampedArray，RGBA 行优先、自顶向下；width/height 为像素尺寸
// 返回 { sst: Uint8Array, canvas: Uint8Array(S*S*4), alpha: Uint8Array(S*S), info: {...} }
```

`options`（默认值与 `tools/img2standee.py` 一致，`StandeeMaker.defaultOptions()` 可取默认对象）：

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `name` | `'standee'` | 写入 `.sst` 头的显示名（≥31 字节截断，不切半 UTF-8 字符） |
| `size` | `256` | 贴图边长，2 的幂，32–512 |
| `height` | `1.08` | 立牌高度（世界单位），贴图为正方形（宽=高） |
| `thickness` | `0.024` | 侧壁厚度（世界单位） |
| `edgeColor` | `0xf4ece0` | 侧壁颜色（0xRRGGBB 或 `'#rrggbb'`） |
| `edgeGrid` | `64` | Marching Squares 轮廓网格分辨率 |
| `simplify` | `0.008` | RDP 轮廓简化容差（占立牌宽度比例） |
| `maxRimTris` | `140` | 侧壁目标最大三角面数 |
| `smoothIters` | `2` | Laplacian 平滑次数 |
| `alphaThreshold` | `48` | 不透明轮廓的 alpha 阈值（0–255） |
| `bgMode` | `'auto'` | `'auto'`（有透明通道保留，否则抠白底）/ `'white'` / `'none'` |
| `bgTolerance` | `28` | 近白背景 flood fill 容差 |
| `padding` | `0.03` | 贴图透明留边比例 |
| `yOffset` | `0.0` | 相对底座台面的垂直偏移 |
| `mirrorBack` | `true` | 背面镜像 UV |
| `palette` | 见 `defaultOptions()` | 9 个颜色（0xRRGGBB）：天空盒 顶/中上/地平线/底，底座 台面/金边亮/金边暗/柱身/底板 |

转换流程（与 Python 工具逐项对应）：

1. 可选近白背景 flood fill（从四边种子向内扩散，容差 `bgTolerance`）；
2. alpha 阈值求 bbox 并裁剪；
3. 缩放（预乘 alpha → 分离式 Lanczos（Pillow 同款核与缩放规则）→ 反前乘）贴入 S×S 画布（底部对齐，留边 `padding`）；
4. ARGB4444 量化得到纹理（`(a+8)//17` 规则）；
5. 画布 alpha 以双线性降采样到 `edgeGrid`，Marching Squares 提取等值线 → 链接闭环 → 取最大环 → 转世界坐标、逆时针 → Laplacian 平滑 → RDP 简化（自适应容差至 `maxRimTris`）→ 沿轮廓挤出侧壁网格（圆滑/硬边法线混合）；
6. 按 `standee_format.hpp` 写出小端 `.sst`（104 字节头 + 纹理 + 顶点 + 索引）。

## 测试

```sh
python tests/reference_compare.py
```

需要一个带 Pillow 的 Python 解释器以及 PATH 中的 Node。测试构造合成角色图（透明底 PNG、白底 JPEG），
分别用 `tools/img2standee.py` 与 JS 库转换（256/128 自定义参数/512 四种组合），要求**整个 `.sst` 逐字节一致**。

## 注意

- 页面里图片解码用浏览器 Canvas；HEIC 等浏览器不支持的格式请先导出为 JPG/PNG。
- 转换在本地进行，不会上传图片到任何服务器；只有点击“上传并切换立牌”时才会把生成的 `.sst` 发给你填写的设备地址。
- 与 Python 工具的唯一区别：页面为照顾手机内存会先把超过 1024 像素的图等比缩小后再交给库；库本身对传入像素的处理与 Python 完全一致。
