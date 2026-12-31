#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
TouchKey GPIO4 串口调参 + 实时波形示波器 + Wi-Fi 影响测试 + 校准向导 (PC 端工具)

依赖:
    pip install pyserial matplotlib
    (本机 "D:\\programming\\must\\python\\python.exe" 已自带 pyserial 与 matplotlib，可直接运行)

用法:
    # 1. 图形界面模式（实时波形 + 阈值/长短按/消抖在线调节 + Wi-Fi 开关/负载/A-B + 校准向导）
    python tools/touch_tuner.py --port COM5
    python tools/touch_tuner.py            # 只有一个串口时自动选择

    # 2. 纯命令行模式（不需要 matplotlib，只用 pyserial，方便脚本批量执行）
    python tools/touch_tuner.py --port COM5 --cmd "info" --cmd "threshold 120" --cmd "wifi ab 3000 3000 1"

    # 3. 导出当前参数（BOARD_KEY_* 宏片段）到标准输出
    python tools/touch_tuner.py --port COM5 --export
"""

import argparse
import collections
import math
import os
import queue
import re
import sys
import threading
import time

import serial
from serial.tools import list_ports

# ANSI 转义序列（linenoise 回显会带控制码）
ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07]*(?:\x07|\x1b\\)")
TAG_PREFIXES = ("DATA ", "CFG ", "NOW ", "STATS ", "OK ", "ERR ", "EVT ", "WARN ")
DATA_RE = re.compile(r"t=(\d+)\s+amp=(\d+)\s+raw=(\d+)\s+th=(\d+)\s+state=(\d+)")
KV_RE = re.compile(r"(\w+)=([^\s]+)")


def clean_line(raw_text: str) -> str:
    return ANSI_RE.sub("", raw_text).replace("\r", "").rstrip()


def parse_record(line: str):
    """
    从一行串口文本中提取机器可读记录（自动跳过 linenoise 回显、提示符和 ESP_LOG 前缀）。
    返回 (kind, dict_or_str)；非记录行返回 None。
    """
    line = clean_line(line)
    positions = [(line.find(p), p) for p in TAG_PREFIXES if line.find(p) >= 0]
    if not positions:
        return None
    idx, tag = min(positions, key=lambda x: x[0])
    body = line[idx:]
    kind = tag.strip()

    if kind == "DATA":
        m = DATA_RE.search(body)
        if not m:
            return None
        t, amp, raw, th, st = (int(x) for x in m.groups())
        return ("DATA", {"t": t, "amp": amp, "raw": raw, "th": th, "state": st})
    if kind in ("CFG", "NOW", "STATS"):
        d = {}
        for k, v in KV_RE.findall(body):
            try:
                d[k] = int(v)
            except ValueError:
                d[k] = v
        return (kind, d)
    return (kind, body)


def open_serial(port: str, baud: int = 115200) -> serial.Serial:
    """打开串口但不拉 DTR/RTS，避免触发开发板复位导致重新校准。"""
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.dtr = False
    ser.rts = False
    ser.timeout = 0.2
    ser.write_timeout = 1.0
    ser.open()
    ser.reset_input_buffer()
    return ser


# ---------------------------------------------------------------------------
# 校准算法（与 GUI 解耦，便于单独测试）
# ---------------------------------------------------------------------------

# 固件 cmd_threshold 允许的最大阈值。touch_sensor_fsm 在单采样配置（ESP32-S3
# SOC_TOUCH_SAMPLE_CFG_NUM=1）下自动把幅度正限幅设为 1.5 * threshold_active，
# 即 get_data() 返回的 amp 会被钳在 1.5*threshold。测量真实触摸幅度前必须先
# 把阈值临时调到最大值，否则测到的是被限幅的假峰值（默认阈值为 80 时最高只有 120）。
CAL_TEMP_THRESHOLD = 10000


def calc_amp_stats(amps):
    """返回一组 amp 样本的统计量（n/avg/med/p95/p99/max/min）。"""
    vals = sorted(int(a) for a in amps)
    n = len(vals)
    if n == 0:
        return {"n": 0, "avg": 0, "med": 0, "p95": 0, "p99": 0, "max": 0, "min": 0}

    def pct(q):
        idx = max(0, min(n - 1, int(math.ceil(q * n)) - 1))
        return vals[idx]

    return {
        "n": n,
        "avg": int(sum(vals) / n),
        "med": vals[n // 2],
        "p95": pct(0.95),
        "p99": pct(0.99),
        "max": vals[-1],
        "min": vals[0],
    }


def _robust_noise_max(noise):
    """限制单个离群毛刺对阈值的影响：max 最多按 2*p99 计。"""
    p99 = int(noise.get("p99", 0))
    mx = int(noise.get("max", 0))
    return min(mx, p99 * 2)


def calc_press_gate(noise):
    """触摸采样阶段的按压判定门限（未限幅 amp 单位）。"""
    p99 = int(noise.get("p99", 0))
    robust_max = _robust_noise_max(noise)
    return max(40, int(math.ceil(p99 * 2.0 + 10.0)),
               int(math.ceil(robust_max * 1.2 + 5.0)))


def calc_cal_threshold(noise, touch_peak):
    """
    根据负载下底噪统计和未限幅触摸峰值计算阈值。
    约束：
      lower = max(20, 2*p99+10, 1.25*robust_max+5)  —— 高于负载底噪，避免误触发
      upper = floor(touch_peak * 0.5)              —— 低于触摸峰值一半，保证可靠触发
    若 lower > upper 则判定为无法可靠校准（不给出阈值）。
    """
    p99 = int(noise.get("p99", 0))
    robust_max = _robust_noise_max(noise)
    lower = max(20, int(math.ceil(p99 * 2.0 + 10.0)),
                int(math.ceil(robust_max * 1.25 + 5.0)))
    upper = int(math.floor(int(touch_peak) * 0.5))
    feasible = upper >= 20 and lower <= upper
    return {
        "lower": lower,
        "upper": upper,
        "robust_max": robust_max,
        "threshold": min(lower, 10000) if feasible else 0,
        "feasible": feasible,
    }


def pick_port(port_arg):
    ports = list(list_ports.comports())
    if port_arg:
        return port_arg
    if len(ports) == 0:
        sys.exit("未检测到任何串口。请插上开发板 USB，或通过 --port COMx 指定端口。")
    if len(ports) == 1:
        return ports[0].device
    # 多串口时优先猜 USB 转串口设备，否则列出供用户选择
    usb_hints = ("CH340", "CP210", "USB", "Silicon", "JTAG", "UART")
    candidates = [p for p in ports if any(h.lower() in (p.description or "").lower() for h in usb_hints)]
    if len(candidates) == 1:
        return candidates[0].device
    print("检测到多个串口，请用 --port 指定一个：")
    for p in ports:
        print(f"  {p.device}: {p.description}")
    sys.exit(1)


class SerialReader(threading.Thread):
    """后台读串口线程：把解析后的记录和日志行放入队列，不直接操作 UI。"""

    def __init__(self, ser):
        super().__init__(daemon=True)
        self.ser = ser
        self.rec_q = queue.Queue()
        self.log_q = queue.Queue()
        self.stop_event = threading.Event()
        self._buf = b""

    def run(self):
        while not self.stop_event.is_set():
            try:
                chunk = self.ser.read(512)
            except (serial.SerialException, OSError) as e:
                self.log_q.put(f"[串口断开] {e}")
                break
            if not chunk:
                continue
            self._buf += chunk
            # 处理 \n 或单独 \r 分帧（兼容 wave 单行刷新）
            while True:
                nl = self._buf.find(b"\n")
                cr = self._buf.find(b"\r")
                cut = nl if nl >= 0 and (cr < 0 or nl < cr) else cr
                if cut < 0:
                    break
                raw_line = self._buf[:cut]
                # 跳过紧跟的换行
                rest = cut + 1
                if rest < len(self._buf) and self._buf[cut] == ord("\r") and self._buf[rest] == ord("\n"):
                    rest += 1
                self._buf = self._buf[rest:]

                # wave 模式单行含多个 \r 更新，也可能一帧里有多行文本
                text = raw_line.decode("utf-8", errors="ignore")
                for piece in text.split("\r"):
                    piece = piece.strip()
                    if not piece:
                        continue
                    rec = parse_record(piece)
                    if rec:
                        self.rec_q.put(rec)
                    elif piece.startswith("touch>"):
                        # 去掉提示符和命令回显，只保留可能有用的残余内容
                        tail = piece[piece.rfind("touch>") + len("touch>"):].strip()
                        if tail:
                            self.log_q.put(tail)
                    else:
                        self.log_q.put(piece)
        # 冲刷剩余缓冲
        tail = self._buf.decode("utf-8", errors="ignore").strip()
        if tail:
            rec = parse_record(tail)
            if rec:
                self.rec_q.put(rec)


class SerialWriter:
    def __init__(self, ser):
        self.ser = ser
        self.lock = threading.Lock()

    def send(self, cmd: str):
        data = (cmd.strip() + "\r\n").encode("utf-8")
        with self.lock:
            self.ser.write(data)
            self.ser.flush()


# ---------------------------------------------------------------------------
# 纯命令行模式
# ---------------------------------------------------------------------------

def export_header_text(cfg) -> str:
    """Tuned TouchKey parameters as BOARD_KEY_* defines (copy to clipboard)."""
    return (
        f"#define BOARD_KEY_THRESHOLD {cfg.get('th', 0)}\n"
        f"#define BOARD_KEY_DEBOUNCE_ACTIVE {cfg.get('db_a', 0)}\n"
        f"#define BOARD_KEY_DEBOUNCE_INACTIVE {cfg.get('db_i', 0)}\n"
    )


def run_cli(port: str, baud: int, commands, wait: float, export=False):
    ser = open_serial(port, baud)
    writer = SerialWriter(ser)
    reader = SerialReader(ser)
    reader.start()

    # 停止可能正在输出的数据流，避免干扰命令回执
    writer.send("stream stop")
    writer.send("wave stop")
    time.sleep(0.3)
    while not reader.log_q.empty():
        reader.log_q.get_nowait()
    while not reader.rec_q.empty():
        reader.rec_q.get_nowait()

    cfg = None
    try:
        for cmd in commands:
            print(f"touch> {cmd}")
            writer.send(cmd)
            deadline = time.time() + wait
            while time.time() < deadline:
                try:
                    kind, payload = reader.rec_q.get(timeout=0.1)
                    if kind == "CFG" and isinstance(payload, dict):
                        cfg = payload
                    print(f"  {kind}: {payload}")
                except queue.Empty:
                    pass
                while not reader.log_q.empty():
                    line = reader.log_q.get_nowait()
                    if line and not line.startswith("["):
                        print(f"  {line}")
    finally:
        reader.stop_event.set()
        ser.close()

    if cfg is None:
        if export:
            print("ERR: 未收到 CFG（设备 info 回执），无法导出参数")
        return None
    if export:
        print(export_header_text(cfg), end="")
    return cfg


# ---------------------------------------------------------------------------
# GUI 模式
# ---------------------------------------------------------------------------

def run_gui(port: str, baud: int, period_ms: int):
    import tkinter as tk
    from tkinter import ttk, messagebox
    import matplotlib

    matplotlib.use("TkAgg")
    matplotlib.rcParams["font.sans-serif"] = ["Microsoft YaHei", "SimHei", "DejaVu Sans"]
    matplotlib.rcParams["axes.unicode_minus"] = False
    from matplotlib.figure import Figure
    from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg
    from matplotlib.lines import Line2D

    ser = open_serial(port, baud)
    writer = SerialWriter(ser)
    reader = SerialReader(ser)
    reader.start()

    root = tk.Tk()
    root.title(f"TouchKey GPIO4 串口调参 / 示波器 / Wi-Fi 影响测试 - {port} @ {baud}")
    root.geometry("1360x900")
    root.minsize(1120, 760)

    samples = collections.deque(maxlen=6000)   # (t_rel_s, amp, raw, th, state, host_time_s)
    short_marks = collections.deque(maxlen=80) # t_rel_s
    long_marks = collections.deque(maxlen=80)  # t_rel_s
    cfg = {"ch": 4, "th": 80, "long": 1000, "short": 200, "db_a": 1, "db_i": 1}
    stats = {"press": 0, "short": 0, "long": 0, "last_ms": 0, "max_amp": 0}
    state_info = {"amp": 0, "raw": 0, "state": 0, "t_rel": 0.0}
    time_origin = {"t0": None, "last_t": None}
    cfg_seen = {"seen": False}
    app_flags = {"streaming": False, "auto_stream_done": False}

    # Wi-Fi 状态 / A-B 结果 / Wi-Fi 开启时间区间（用于波形底色）
    wifi = {"started": 0, "connected": 0, "ip": "-", "rssi": 0, "load": "off",
            "period_ms": 0, "scans": 0, "scan_aps": 0, "tx": 0}
    wifi_intervals = []   # [ [t_on, t_off_or_None], ... ]
    ab_results = []       # list of dict(phase, ms, samples, amp_avg, amp_max, amp_min, presses)
    ack = {"cal": 0, "threshold": 0, "wifi_on": 0, "wifi_off": 0,
           "wifi_load": 0, "wifi_status": 0}
    last_err = {"text": ""}

    # ---------------- 布局 ----------------
    root.columnconfigure(0, weight=1)
    root.rowconfigure(0, weight=1)

    main_frame = ttk.Frame(root, padding=4)
    main_frame.grid(row=0, column=0, sticky="nsew")
    main_frame.rowconfigure(0, weight=1)
    main_frame.columnconfigure(0, weight=1)

    fig = Figure(figsize=(8.5, 6), dpi=100)
    canvas = FigureCanvasTkAgg(fig, master=main_frame)
    canvas.get_tk_widget().grid(row=0, column=0, sticky="nsew")
    ax_amp = fig.add_subplot(211)
    ax_raw = fig.add_subplot(212, sharex=ax_amp)
    fig.subplots_adjust(hspace=0.28, left=0.07, right=0.98, top=0.93, bottom=0.08)
    ax_amp.set_title("触摸归一化幅度 amp（与阈值同单位）与按键事件")
    ax_amp.set_ylabel("幅度 counts")
    ax_amp.grid(True, alpha=0.3)
    ax_raw.set_title("底层原始计数 raw（基准约 5000，触摸时通常下降）")
    ax_raw.set_ylabel("raw")
    ax_raw.set_xlabel("时间 (s)")
    ax_raw.grid(True, alpha=0.3)

    # 底部：自定义命令输入 + 日志窗口
    cmd_frame = ttk.Frame(main_frame, padding=(0, 4))
    cmd_frame.grid(row=1, column=0, sticky="ew")
    cmd_frame.columnconfigure(1, weight=1)
    ttk.Label(cmd_frame, text="自定义命令:").grid(row=0, column=0, padx=(0, 4))
    custom_var = tk.StringVar()
    custom_entry = ttk.Entry(cmd_frame, textvariable=custom_var)
    custom_entry.grid(row=0, column=1, sticky="ew")

    def send_custom(event=None):
        c = custom_var.get().strip()
        if c:
            writer.send(c)
            append_log(f"-> {c}")
            custom_var.set("")

    ttk.Button(cmd_frame, text="发送", command=send_custom).grid(row=0, column=2, padx=4)
    custom_entry.bind("<Return>", send_custom)

    log_frame = ttk.Frame(main_frame)
    log_frame.grid(row=2, column=0, sticky="nsew")
    log_frame.columnconfigure(0, weight=1)
    main_frame.rowconfigure(2, weight=0)
    log_text = tk.Text(log_frame, height=8, wrap="word", state="disabled", font=("Consolas", 9))
    log_scroll = ttk.Scrollbar(log_frame, command=log_text.yview)
    log_text.configure(yscrollcommand=log_scroll.set)
    log_text.grid(row=0, column=0, sticky="ew")
    log_scroll.grid(row=0, column=1, sticky="ns")

    def append_log(text):
        log_text.configure(state="normal")
        log_text.insert("end", text + "\n")
        # 限制日志行数
        if int(log_text.index("end-1c").split(".")[0]) > 600:
            log_text.delete("1.0", "150.0")
        log_text.see("end")
        log_text.configure(state="disabled")

    # ---------------- 右侧控制面板 ----------------
    side = ttk.Frame(root, padding=8)
    side.grid(row=0, column=1, sticky="ns")

    ttk.Label(side, text=f"端口: {port} ({baud})", font=("Microsoft YaHei", 10, "bold")).pack(anchor="w")
    live_var = tk.StringVar(value="实时数据等待中...")
    ttk.Label(side, textvariable=live_var, justify="left", foreground="#0b5394").pack(anchor="w", pady=(4, 8))

    def entry_row(parent, label, default):
        row = ttk.Frame(parent)
        row.pack(fill="x", pady=2)
        ttk.Label(row, text=label, width=17).pack(side="left")
        var = tk.StringVar(value=str(default))
        ent = ttk.Entry(row, textvariable=var, width=10)
        ent.pack(side="right")
        return var, ent

    # 阈值
    th_box = ttk.LabelFrame(side, text="触摸阈值 threshold", padding=5)
    th_box.pack(fill="x", pady=3)
    th_var, th_ent = entry_row(th_box, "阈值 (counts)", cfg["th"])

    def apply_threshold(val_str=None):
        v = val_str if val_str is not None else th_var.get().strip()
        writer.send(f"threshold {v}")
        append_log(f"-> threshold {v}")

    ttk.Button(th_box, text="应用阈值", command=lambda: apply_threshold()).pack(fill="x", pady=2)

    def suggest_threshold():
        with_data = list(samples)
        if len(with_data) < 30:
            append_log("样本不足，请先流式采集并触摸几次铜箔")
            return
        amps = sorted(p[1] for p in with_data[-600:])
        noise_p90 = amps[int(len(amps) * 0.5)]  # 中位数近似静态底噪（未触摸占多数时）
        peak = amps[-1]
        if peak <= noise_p90 * 1.5 + 20:
            append_log(f"近12秒幅度变化不明显（中位数={noise_p90}, 峰值={peak}），建议手动触摸后再点建议")
            return
        # 底噪上方留 ~1.5 倍余量，取底噪与触摸峰之间偏低位置（兼顾小力触摸灵敏度）
        suggested = int(noise_p90 * 1.8 + (peak - noise_p90) * 0.25)
        suggested = max(10, suggested)
        th_var.set(str(suggested))
        apply_threshold(str(suggested))
        append_log(f"自动建议阈值={suggested}（底噪中位数={noise_p90}, 峰值={peak}）")

    ttk.Button(th_box, text="自动建议阈值(需先触摸几次)", command=suggest_threshold).pack(fill="x", pady=2)

    # 长短按时间
    time_box = ttk.LabelFrame(side, text="长按 / 短按判定时间 (ms)", padding=5)
    time_box.pack(fill="x", pady=3)
    long_var, long_ent = entry_row(time_box, "长按触发 long_ms", cfg["long"])
    short_var, short_ent = entry_row(time_box, "短按窗口 short_ms", cfg["short"])

    def apply_times():
        writer.send(f"long {long_var.get().strip()}")
        writer.send(f"short {short_var.get().strip()}")
        append_log(f"-> long {long_var.get()} / short {short_var.get()}")

    ttk.Button(time_box, text="应用长按/短按参数", command=apply_times).pack(fill="x", pady=3)

    # 消抖
    db_box = ttk.LabelFrame(side, text="FSM 消抖帧数 debounce", padding=5)
    db_box.pack(fill="x", pady=3)
    dba_var, dba_ent = entry_row(db_box, "按下帧数 (0~20)", cfg["db_a"])
    dbi_var, dbi_ent = entry_row(db_box, "松开帧数 (0~20)", cfg["db_i"])

    def apply_debounce():
        writer.send(f"debounce {dba_var.get().strip()} {dbi_var.get().strip()}")
        append_log(f"-> debounce {dba_var.get()} {dbi_var.get()}")

    ttk.Button(db_box, text="应用消抖参数", command=apply_debounce).pack(fill="x", pady=2)

    # 工具按钮
    tool_box = ttk.LabelFrame(side, text="工具", padding=5)
    tool_box.pack(fill="x", pady=4)

    stream_btn_var = tk.StringVar(value="停止波形流 (stream stop)")

    def ensure_stream(on: bool):
        if on and not app_flags["streaming"]:
            writer.send(f"stream {period_ms}")
            app_flags["streaming"] = True
            stream_btn_var.set("停止波形流 (stream stop)")
        elif not on and app_flags["streaming"]:
            writer.send("stream stop")
            app_flags["streaming"] = False
            stream_btn_var.set("开始波形流 (stream 20)")

    def toggle_stream():
        if app_flags["streaming"]:
            ensure_stream(False)
        else:
            ensure_stream(True)

    ttk.Button(tool_box, textvariable=stream_btn_var, command=toggle_stream).pack(fill="x", pady=2)

    misc_row = ttk.Frame(tool_box)
    misc_row.pack(fill="x")
    ttk.Button(misc_row, text="查状态(info)", command=lambda: writer.send("info")).pack(side="left", expand=True, fill="x", padx=1)
    ttk.Button(misc_row, text="清零计数", command=lambda: writer.send("stats_reset")).pack(side="left", expand=True, fill="x", padx=1)

    def clear_plot():
        samples.clear()
        short_marks.clear()
        long_marks.clear()
        wifi_intervals.clear()

    ttk.Button(tool_box, text="清空波形显示", command=clear_plot).pack(fill="x", pady=2)

    def copy_params_to_clipboard():
        text = export_header_text(cfg)
        root.clipboard_clear()
        root.clipboard_append(text)
        root.update()
        append_log(f"已复制参数到剪贴板: th={cfg.get('th')} db={cfg.get('db_a')}/{cfg.get('db_i')}")
        append_log(text.strip())

    ttk.Button(tool_box, text="导出参数(复制到剪贴板)", command=copy_params_to_clipboard).pack(fill="x", pady=2)

    # ---------------- Wi-Fi 影响测试面板 ----------------
    wifi_box = ttk.LabelFrame(side, text="Wi-Fi 影响测试", padding=5)
    wifi_box.pack(fill="x", pady=4)

    wifi_var = tk.StringVar(value="Wi-Fi: OFF   conn=0   ip=-   rssi=0 dBm\n负载: off   scans=0   tx=0")
    ttk.Label(wifi_box, textvariable=wifi_var, justify="left", foreground="#6a1b9a",
              font=("Microsoft YaHei", 8)).pack(anchor="w")

    wrow = ttk.Frame(wifi_box)
    wrow.pack(fill="x", pady=2)
    ttk.Button(wrow, text="开 Wi-Fi", command=lambda: (writer.send("wifi on"), append_log("-> wifi on"))).pack(
        side="left", expand=True, fill="x", padx=1)
    ttk.Button(wrow, text="关 Wi-Fi", command=lambda: (writer.send("wifi off"), append_log("-> wifi off"))).pack(
        side="left", expand=True, fill="x", padx=1)
    ttk.Button(wrow, text="状态", command=lambda: writer.send("wifi status")).pack(
        side="left", expand=True, fill="x", padx=1)

    load_row = ttk.Frame(wifi_box)
    load_row.pack(fill="x", pady=2)
    ttk.Label(load_row, text="负载:", width=5).pack(side="left")
    load_var = tk.StringVar(value="scan")
    for txt in ("off", "scan", "udp"):
        ttk.Radiobutton(load_row, text=txt, value=txt, variable=load_var).pack(side="left", padx=1)
    load_period_var = tk.StringVar(value="200")
    ttk.Entry(load_row, textvariable=load_period_var, width=5).pack(side="left", padx=2)
    ttk.Label(load_row, text="ms").pack(side="left")

    def apply_wifi_load():
        mode = load_var.get()
        if mode == "off":
            writer.send("wifi load off")
            append_log("-> wifi load off")
        else:
            p = load_period_var.get().strip() or "200"
            writer.send(f"wifi load {mode} {p}")
            append_log(f"-> wifi load {mode} {p}")

    ttk.Button(wifi_box, text="应用射频负载", command=apply_wifi_load).pack(fill="x", pady=2)

    ab_row = ttk.Frame(wifi_box)
    ab_row.pack(fill="x", pady=2)
    ttk.Label(ab_row, text="A/B: off").pack(side="left")
    ab_off_var = tk.StringVar(value="5000")
    ttk.Entry(ab_row, textvariable=ab_off_var, width=5).pack(side="left", padx=1)
    ttk.Label(ab_row, text="on").pack(side="left")
    ab_on_var = tk.StringVar(value="5000")
    ttk.Entry(ab_row, textvariable=ab_on_var, width=5).pack(side="left", padx=1)
    ttk.Label(ab_row, text="×").pack(side="left")
    ab_cyc_var = tk.StringVar(value="2")
    ttk.Entry(ab_row, textvariable=ab_cyc_var, width=3).pack(side="left", padx=1)
    ttk.Label(ab_row, text="ms").pack(side="left")

    ab_var = tk.StringVar(value="尚无 A/B 结果")

    def refresh_ab_label():
        lines = []
        for r in ab_results[-6:]:
            lines.append(f"{str(r.get('phase', '?')):>3}: avg={r.get('amp_avg', '-')} "
                         f"max={r.get('amp_max', '-')} min={r.get('amp_min', '-')} "
                         f"press={r.get('presses', '-')}")
        if len(ab_results) >= 2:
            a, b = ab_results[-2], ab_results[-1]
            if a.get("phase") == "off" and b.get("phase") == "on":
                try:
                    lines.append(f"Δavg={int(b['amp_avg']) - int(a['amp_avg']):+d} "
                                 f"Δmax={int(b['amp_max']) - int(a['amp_max']):+d} "
                                 f"Δpress={int(b['presses']) - int(a['presses']):+d}")
                except (KeyError, ValueError, TypeError):
                    pass
        ab_var.set("\n".join(lines) if lines else "尚无 A/B 结果")

    def run_wifi_ab():
        ab_results.clear()
        refresh_ab_label()
        ensure_stream(True)
        cmd = f"wifi ab {ab_off_var.get().strip() or '5000'} {ab_on_var.get().strip() or '5000'} {ab_cyc_var.get().strip() or '2'}"
        writer.send(cmd)
        append_log(f"-> {cmd}")

    ttk.Button(wifi_box, text="自动 A/B 噪声对比 (wifi ab)", command=run_wifi_ab).pack(fill="x", pady=2)
    ttk.Label(wifi_box, textvariable=ab_var, justify="left", font=("Consolas", 8),
              foreground="#333333").pack(anchor="w")

    # ---------------- 校准向导 ----------------
    wiz = {"win": None}

    def open_cal_wizard():
        if wiz["win"] is not None and wiz["win"].winfo_exists():
            wiz["win"].lift()
            return

        win = tk.Toplevel(root)
        win.title("触摸校准向导")
        win.geometry("600x620")
        win.resizable(False, False)
        wiz["win"] = win

        ttk.Label(win, text="触摸校准向导（Wi-Fi 负载下：重校准基准 → 解除限幅采底噪 → 触摸采样 → 计算阈值 → 验证）",
                  font=("Microsoft YaHei", 10, "bold")).pack(anchor="w", padx=12, pady=(10, 4))
        step_var = tk.StringVar(value="准备就绪")
        ttk.Label(win, textvariable=step_var, font=("Microsoft YaHei", 10, "bold"),
                  foreground="#0b5394").pack(anchor="w", padx=12, pady=(4, 2))
        instr_var = tk.StringVar(value="校准将在 Wi-Fi 射频负载下进行；请确认手指离开触摸焊盘，然后点击“开始校准”。")
        ttk.Label(win, textvariable=instr_var, wraplength=560, justify="left",
                  foreground="#333333").pack(anchor="w", padx=12, pady=(0, 4))
        live_wiz_var = tk.StringVar(value="amp=-  raw=-  state=-")
        ttk.Label(win, textvariable=live_wiz_var, font=("Consolas", 9),
                  foreground="#0b5394", justify="left").pack(anchor="w", padx=12, pady=(0, 4))
        prog = ttk.Progressbar(win, mode="indeterminate", length=560)
        prog.pack(padx=12, pady=4, fill="x")

        res_text = tk.Text(win, height=18, width=74, font=("Consolas", 9), state="disabled")
        res_text.pack(padx=12, pady=4, fill="both", expand=True)

        def wiz_log(text):
            res_text.configure(state="normal")
            res_text.insert("end", text + "\n")
            res_text.see("end")
            res_text.configure(state="disabled")

        btn_row = ttk.Frame(win)
        btn_row.pack(fill="x", padx=12, pady=(4, 10))

        st = {
            "phase": "idle", "t0": 0.0, "wall0": 0.0, "after_id": None,
            "running": False, "done": False, "err": None,
            "orig_th": 0, "th_changed": False, "final_applied": False,
            "wifi_mode": "scan", "wifi_period": 200,
            "wifi_status0": 0, "wifi_on0": 0, "wifi_load0": 0, "wifi_last_poll": 0.0,
            "cal0": 0, "th0": 0,
            "noise": {}, "noise_raw_avg": 0, "noise_false": False,
            "touch_gate": 0, "touched": False, "touch_first": None,
            "touch_peak": 0, "touch_max": 0, "touch_n": 0,
            "threshold": 0, "calc": {},
            "idle_false": False, "got_active": False, "active_at": None,
        }

        def collect_since(wall0):
            # 用上位机接收时间划分阶段，避免把上一阶段（例如底噪段）的样本带入当前阶段
            return [p for p in list(samples) if p[5] >= wall0]

        def send_restore_threshold(reason):
            if not st["th_changed"]:
                return None
            st["th_changed"] = False
            orig = int(st.get("orig_th", 0) or 0)
            if orig <= 0:
                return None
            writer.send(f"threshold {orig}")
            cfg["th"] = orig
            th_var.set(str(orig))
            append_log(f"-> threshold {orig}（{reason}，恢复原阈值）")
            return orig

        def finish(ok, summary_lines):
            st["phase"] = "done" if ok else "error"
            st["done"] = True
            st["running"] = False
            prog.stop()
            start_btn.configure(state="normal", text="重新开始")
            step_var.set("校准完成" if ok else "校准未完成")
            instr_var.set("查看下方结果；可点击“重新开始”再次校准，或关闭窗口。")
            summary_lines = list(summary_lines)
            if ok:
                st["th_changed"] = False
            else:
                restored = send_restore_threshold("校准未通过")
                if restored:
                    summary_lines.append(f"已恢复原阈值: {restored}")
            for ln in summary_lines:
                wiz_log(ln)
                append_log("[校准] " + ln)

        def fail(msg):
            st["err"] = msg
            finish(False, ["[FAIL] " + msg])

        def set_phase(phase, title, instr):
            st["phase"] = phase
            st["t0"] = time.time()
            st["wall0"] = st["t0"]
            step_var.set(title)
            instr_var.set(instr)

        def send_hw_cal():
            st["cal0"] = ack["cal"]
            last_err["text"] = ""
            writer.send("cal")
            wiz_log("-> cal（在 Wi-Fi 负载下重新校准硬件基准，请保持手指离开焊盘）")
            set_phase("recal", "步骤 2/7：重新校准硬件基准（Wi-Fi 负载下）",
                      "底层驱动正在把参考值对齐到约 5000 counts，请勿触摸焊盘（约 1~2 秒）…")

        def send_wifi_load():
            mode = st["wifi_mode"]
            period = st["wifi_period"]
            try:
                cur_period = int(wifi.get("period_ms", 0))
            except (TypeError, ValueError):
                cur_period = 0
            if wifi.get("started") == 1 and wifi.get("load") == mode and cur_period == period:
                wiz_log(f"Wi-Fi 负载已开启: {mode} {period} ms（沿用当前负载，无需重启）")
                send_hw_cal()
                return
            st["wifi_load0"] = ack["wifi_load"]
            last_err["text"] = ""
            writer.send(f"wifi load {mode} {period}")
            wiz_log(f"-> wifi load {mode} {period}")
            set_phase("wifi_load", f"步骤 1/7：开启 Wi-Fi 射频负载（{mode} {period} ms）",
                      f"正在开启 Wi-Fi 射频负载（{mode}, 周期 {period} ms）…")

        def finish_verify(timeout):
            p = st["noise"]
            calc = st["calc"]
            peak = st["touch_peak"]
            ok_idle = not st["idle_false"]
            ok_touch = bool(st["got_active"])
            try:
                cur_period = int(wifi.get("period_ms", 0))
            except (TypeError, ValueError):
                cur_period = 0
            wifi_ok = (wifi.get("started") == 1 and wifi.get("load") == st["wifi_mode"]
                       and cur_period == st["wifi_period"])
            lines = [
                f"Wi-Fi 负载: started={wifi.get('started')} load={wifi.get('load')} "
                f"period={wifi.get('period_ms')} ms（校准要求: {st['wifi_mode']} {st['wifi_period']} ms）",
                f"阈值: {st['threshold']}（原 {st.get('orig_th', 0)}；允许范围 {calc.get('lower', 0)}..{calc.get('upper', 0)}）",
                f"负载下底噪: n={p.get('n', 0)} avg={p.get('avg', 0)} med={p.get('med', 0)} "
                f"p95={p.get('p95', 0)} p99={p.get('p99', 0)} max={p.get('max', 0)}",
                f"触摸峰值(未限幅 p90): {peak}（max={st.get('touch_max', 0)}，有效帧={st.get('touch_n', 0)}）",
                f"验证-静置无误触发: {'PASS' if ok_idle else 'FAIL'}",
                f"验证-触摸可触发: {'PASS' if ok_touch else 'FAIL'}"
                + ("（6 秒内未检测到 ACTIVE）" if timeout else ""),
                f"验证-Wi-Fi 负载保持开启: {'PASS' if wifi_ok else 'FAIL'}",
            ]
            ok = ok_idle and ok_touch and wifi_ok
            lines.append("结果: " + ("PASS ✔ 校准完成，参数已生效（Wi-Fi 负载下验证通过）" if ok
                                    else "FAIL ✘ 请查看上述项后重试"))
            finish(ok, lines)

        def start_cal():
            ensure_stream(True)
            res_text.configure(state="normal")
            res_text.delete("1.0", "end")
            res_text.configure(state="disabled")
            # 校准必须在 Wi-Fi 射频负载下完成：若面板选了 off，则自动使用 scan
            mode = load_var.get().strip()
            if mode not in ("scan", "udp"):
                mode = "scan"
                load_var.set("scan")
            try:
                period = int(load_period_var.get().strip())
            except (TypeError, ValueError):
                period = 200
            period = max(5, min(period, 60000))
            load_period_var.set(str(period))
            st.update({
                "running": True, "done": False, "err": None,
                "orig_th": int(cfg.get("th", 0) or 0),
                "th_changed": False, "final_applied": False,
                "wifi_mode": mode, "wifi_period": period, "wifi_last_poll": 0.0,
                "noise": {}, "noise_raw_avg": 0, "noise_false": False,
                "touch_gate": 0, "touched": False, "touch_first": None,
                "touch_peak": 0, "touch_max": 0, "touch_n": 0,
                "threshold": 0, "calc": {},
                "idle_false": False, "got_active": False, "active_at": None,
            })
            start_btn.configure(state="disabled")
            prog.start(12)
            wiz_log(f"开始校准：ch={cfg.get('ch')} 当前阈值 th={cfg.get('th')} 当前消抖 db={cfg.get('db_a')}/{cfg.get('db_i')}")
            wiz_log(f"校准全程在 Wi-Fi 射频负载下进行（{mode} {period} ms）；负载已开启则沿用。")
            wiz_log("说明: FSM 单频幅度限幅=1.5×阈值，步骤 3 会临时把阈值调到 "
                    f"{CAL_TEMP_THRESHOLD} 解除限幅，测得真实触摸幅度后再下发计算出的校准阈值。")
            st["wifi_status0"] = ack["wifi_status"]
            last_err["text"] = ""
            writer.send("wifi status")
            set_phase("wifi_query", "步骤 1/7：确认/开启 Wi-Fi 射频负载",
                      f"正在查询 Wi-Fi 状态，并确保负载 {mode} {period} ms 已开启，请保持手指离开触摸焊盘…")

        def tick():
            if not win.winfo_exists():
                return
            live_wiz_var.set(
                f"amp={state_info['amp']}  raw={state_info['raw']}  "
                f"state={'ACTIVE' if state_info['state'] else 'IDLE'}  th={cfg.get('th')}\n"
                f"Wi-Fi: {'ON' if wifi.get('started') else 'OFF'}  "
                f"load={wifi.get('load', 'off')}({wifi.get('period_ms', 0)} ms)  "
                f"connected={wifi.get('connected', 0)}")
            if not st["running"]:
                st["after_id"] = win.after(100, tick)
                return
            now = time.time()
            elapsed = now - st["t0"]
            phase = st["phase"]

            if phase == "wifi_query":
                if ack["wifi_status"] > st["wifi_status0"] or elapsed >= 1.0:
                    if wifi.get("started") == 1:
                        if st["wifi_mode"] == "udp" and wifi.get("connected") != 1:
                            fail("udp 负载需要 Wi-Fi 已连接 AP（当前 connected=0）。"
                                 "请改用 scan 负载，或确认 menuconfig 中 SSID/密码并等待连接后重试。")
                        else:
                            send_wifi_load()
                    else:
                        st["wifi_on0"] = ack["wifi_on"]
                        last_err["text"] = ""
                        writer.send("wifi on")
                        wiz_log("-> wifi on（开启 Wi-Fi）")
                        set_phase("wifi_on", "步骤 1/7：开启 Wi-Fi 与射频负载",
                                  "正在启动 Wi-Fi STA，请稍候…")

            elif phase == "wifi_on":
                if ack["wifi_on"] > st["wifi_on0"] or wifi.get("started") == 1:
                    if st["wifi_mode"] == "udp":
                        st["wifi_status0"] = ack["wifi_status"]
                        st["wifi_last_poll"] = now
                        writer.send("wifi status")
                        set_phase("wifi_udp_wait", "步骤 1/7：等待 Wi-Fi 连接 AP（udp 负载需要）",
                                  "udp 负载需要先连接 AP，正在等待获取 IP（最多 8 秒）…")
                    else:
                        send_wifi_load()
                elif elapsed > 8.0:
                    fail("开启 Wi-Fi 超时（8 秒内未收到 OK wifi on）。"
                         + (f" 最后错误: {last_err['text']}" if last_err["text"] else ""))

            elif phase == "wifi_udp_wait":
                if wifi.get("connected") == 1:
                    send_wifi_load()
                elif elapsed > 8.0:
                    fail("udp 负载需要 Wi-Fi 已连接 AP，但 8 秒内未连接（connected=0）。"
                         "请改用 scan 负载，或确认 menuconfig 中 TOUCH_WIFI_SSID/PASSWORD 后重试。")
                elif ack["wifi_status"] > st["wifi_status0"] or (now - st["wifi_last_poll"]) >= 0.8:
                    st["wifi_status0"] = ack["wifi_status"]
                    st["wifi_last_poll"] = now
                    writer.send("wifi status")

            elif phase == "wifi_load":
                if ack["wifi_load"] > st["wifi_load0"]:
                    wiz_log(f"Wi-Fi 负载已开启: load={wifi.get('load')} period={wifi.get('period_ms')} ms "
                            f"(started={wifi.get('started')} connected={wifi.get('connected')})")
                    send_hw_cal()
                elif elapsed > 5.0:
                    fail("开启 Wi-Fi 负载超时/失败（5 秒内未收到 OK wifi load）。"
                         + (f" 最后错误: {last_err['text']}" if last_err["text"] else "")
                         + " 请确认 Wi-Fi 已开启；udp 需已连接 AP，否则请使用 scan 负载。")

            elif phase == "recal":
                if ack["cal"] > st["cal0"]:
                    set_phase("settle1", "步骤 2/7：等待基准稳定",
                              "校准完成，等待基准稳定（约 1.2 秒），请保持离开焊盘。")
                elif elapsed > 10.0:
                    fail("等待 'cal done' 超时（10 秒）：请确认固件支持 cal 命令且串口正常；"
                         "Wi-Fi 负载可能使响应变慢。")

            elif phase == "settle1":
                if elapsed >= 1.2:
                    st["th0"] = ack["threshold"]
                    last_err["text"] = ""
                    writer.send(f"threshold {CAL_TEMP_THRESHOLD}")
                    wiz_log(f"-> threshold {CAL_TEMP_THRESHOLD}（临时高阈值：FSM 单频幅度限幅=1.5×阈值，"
                            "先解除限幅才能测得真实触摸幅度）")
                    th_var.set(str(CAL_TEMP_THRESHOLD))
                    set_phase("temp_th", "步骤 3/7：设置临时高阈值（解除幅度限幅）",
                              "正在临时提高阈值以解除 FSM 幅度限幅，请保持离开焊盘…")

            elif phase == "temp_th":
                if ack["threshold"] > st["th0"]:
                    st["th_changed"] = True
                    set_phase("settle2", "步骤 3/7：等待 FSM 稳定",
                              "幅度限幅已解除，等待 FSM 稳定（约 1.0 秒），请保持离开焊盘。")
                elif elapsed > 4.0:
                    fail("设置临时阈值超时（未收到 OK threshold）。"
                         + (f" 最后错误: {last_err['text']}" if last_err["text"] else ""))

            elif phase == "settle2":
                if elapsed >= 1.0:
                    set_phase("noise", "步骤 4/7：采集 Wi-Fi 负载下底噪（4 秒）",
                              "请保持手指完全离开触摸焊盘，正在 Wi-Fi 负载下采集底噪…")

            elif phase == "noise":
                pts = collect_since(st["wall0"])
                if elapsed >= 4.0 and len(pts) >= 20:
                    noise = calc_amp_stats([q[1] for q in pts])
                    st["noise"] = noise
                    st["noise_raw_avg"] = int(sum(q[2] for q in pts) / len(pts))
                    st["noise_false"] = any(q[4] == 1 for q in pts)
                    gate = calc_press_gate(noise)
                    st["touch_gate"] = gate
                    wiz_log(f"负载下底噪: n={noise['n']} avg={noise['avg']} med={noise['med']} "
                            f"p95={noise['p95']} p99={noise['p99']} max={noise['max']} "
                            f"raw_avg={st['noise_raw_avg']}"
                            f"{'（存在 state=1，可能有误触发/碰触）' if st['noise_false'] else ''}")
                    wiz_log(f"触摸检测门限 amp≥{gate}（底噪 p99={noise['p99']}，max={noise['max']}）")
                    st["touched"] = False
                    st["touch_first"] = None
                    st["touch_peak"] = 0
                    st["touch_max"] = 0
                    st["touch_n"] = 0
                    set_phase("touch", "步骤 5/7：触摸采样（幅度未限幅）",
                              f"请用手指按住触摸焊盘约 1~2 秒后松开（amp 需 ≥{gate}，最多等待 12 秒）。")
                elif elapsed > 8.0:
                    fail(f"底噪采集失败（8 秒内仅收到 {len(pts)} 个 DATA 样本）："
                         "串口 DATA 流可能中断，请检查连接后重试。")

            elif phase == "touch":
                pts = collect_since(st["wall0"])
                gate = st["touch_gate"]
                if not st["touched"]:
                    run = 0
                    max_run = 0
                    for q in pts:
                        if q[1] >= gate:
                            run += 1
                            if run > max_run:
                                max_run = run
                        else:
                            run = 0
                    if max_run >= 3:
                        st["touched"] = True
                        st["touch_first"] = now
                        above = sorted(q[1] for q in pts if q[1] >= gate)
                        lvl = above[min(len(above) - 1, int(len(above) * 0.9))] if above else 0
                        wiz_log(f"检测到触摸（连续 ≥3 帧 amp≥{gate}，当前幅度≈{lvl}），请松开…")
                    elif elapsed > 12.0:
                        cur_max = max((q[1] for q in pts), default=0)
                        fail(f"12 秒内未检测到有效触摸（门限 amp≥{gate}，期间最大 amp={cur_max}）。"
                             "请确认焊盘/杜邦线正常，并按住焊盘 1~2 秒后重试。")
                else:
                    hold = now - st["touch_first"]
                    recent = sorted(q[1] for q in pts if q[5] >= now - 0.35)
                    med_recent = recent[len(recent) // 2] if recent else 0
                    release_level = max(gate * 0.5, st["noise"].get("p99", 0) * 1.2)
                    # 至少按住 0.35 秒再判断松开，避免刚按下时窗口里还全是按前底噪而误判为已松开
                    released = hold >= 0.35 and len(recent) >= 3 and med_recent < release_level
                    if released or hold > 3.5:
                        above = sorted(q[1] for q in pts if q[1] >= gate)
                        if above:
                            st["touch_n"] = len(above)
                            st["touch_max"] = above[-1]
                            idx = max(0, min(len(above) - 1, int(math.ceil(len(above) * 0.9)) - 1))
                            st["touch_peak"] = above[idx]
                        if st["touch_peak"] <= 0:
                            fail("触摸采样未获得有效幅度数据，请重新校准。")
                        else:
                            wiz_log(f"触摸采样完成: 有效帧={st['touch_n']} "
                                    f"峰值(p90)={st['touch_peak']} max={st['touch_max']}")
                            set_phase("apply", "步骤 6/7：计算并应用阈值",
                                      "正在根据 Wi-Fi 负载下底噪与未限幅触摸峰值计算建议阈值…")

            elif phase == "apply":
                noise = st["noise"]
                peak = st["touch_peak"]
                res = calc_cal_threshold(noise, peak)
                st["calc"] = res
                wiz_log(f"阈值计算: 底噪 med={noise['med']} p95={noise['p95']} p99={noise['p99']} "
                        f"max={noise['max']}（稳健上限={res['robust_max']}），触摸峰值={peak}")
                if not res["feasible"]:
                    fail(f"无法在 Wi-Fi 负载下可靠区分触摸：要求阈值 ≥{res['lower']}"
                         f"（≥2×底噪 p99 且留余量），但又要 ≤ 触摸峰值的 50%（{res['upper']}）。"
                         "请降低 RF 负载/改善屏蔽与走线，或按压更实后重试。")
                else:
                    suggested = int(res["threshold"])
                    st["threshold"] = suggested
                    st["th0"] = ack["threshold"]
                    last_err["text"] = ""
                    writer.send(f"threshold {suggested}")
                    wiz_log(f"-> threshold {suggested}（≈触摸峰值的 "
                            f"{suggested * 100.0 / max(1, peak):.0f}%，释放阈值为其一半）")
                    append_log(f"-> threshold {suggested}")
                    th_var.set(str(suggested))
                    set_phase("apply_wait", "步骤 6/7：应用阈值",
                              f"正在下发 threshold {suggested} …")

            elif phase == "apply_wait":
                if ack["threshold"] > st["th0"]:
                    st["final_applied"] = True
                    st["th_changed"] = True
                    set_phase("settle3", "步骤 7/7：等待 FSM 生效",
                              "阈值已生效，等待 FSM 稳定（约 1.2 秒），请保持手指离开触摸焊盘。")
                elif elapsed > 4.0:
                    fail("应用阈值超时（未收到 OK threshold）。"
                         + (f" 最后错误: {last_err['text']}" if last_err["text"] else ""))

            elif phase == "settle3":
                if elapsed >= 1.2:
                    set_phase("verify_idle", "验证 1/2：静置无误触发（2 秒）",
                              "请保持手指离开触摸焊盘，观察 Wi-Fi 负载下是否出现误触发。")

            elif phase == "verify_idle":
                pts = collect_since(st["wall0"])
                if any(q[4] == 1 for q in pts):
                    st["idle_false"] = True
                if elapsed >= 2.0:
                    if len(pts) < 10:
                        fail("验证阶段未收到足够的 DATA 样本，请检查串口数据流。")
                    else:
                        wiz_log(f"验证-静置: n={len(pts)} 误触发={'有' if st['idle_false'] else '无'}  "
                                f"最大 amp={max((q[1] for q in pts), default=0)}")
                        set_phase("verify_touch", "验证 2/2：触摸可触发（6 秒内）",
                                  "请按住触摸焊盘约 0.5~1 秒后松开（Wi-Fi 负载保持开启）。")

            elif phase == "verify_touch":
                pts = collect_since(st["wall0"])
                if not st["got_active"] and any(q[4] == 1 for q in pts):
                    st["got_active"] = True
                    st["active_at"] = now
                if st["got_active"]:
                    if (now - st["active_at"]) >= 0.5:
                        finish_verify(False)
                elif elapsed > 6.0:
                    finish_verify(True)

            st["after_id"] = win.after(100, tick)

        start_btn = ttk.Button(btn_row, text="开始校准", command=start_cal)
        start_btn.pack(side="left", padx=2)

        def close_wizard():
            st["running"] = False
            send_restore_threshold("关闭向导")
            if st["after_id"]:
                try:
                    win.after_cancel(st["after_id"])
                except Exception:
                    pass
            wiz["win"] = None
            win.destroy()

        ttk.Button(btn_row, text="关闭", command=close_wizard).pack(side="right", padx=2)
        win.protocol("WM_DELETE_WINDOW", close_wizard)
        st["after_id"] = win.after(100, tick)

    ttk.Button(tool_box, text="校准向导 (Wi-Fi 负载下校准/解除限幅/阈值/验证)", command=open_cal_wizard).pack(fill="x", pady=2)

    # ---------------- 数据处理 ----------------
    def ingest_records():
        got_new_data = False
        while True:
            try:
                kind, payload = reader.rec_q.get_nowait()
            except queue.Empty:
                break
            if kind == "DATA":
                t_ms = payload["t"]
                if time_origin["t0"] is None or (time_origin["last_t"] is not None and t_ms < time_origin["last_t"] - 2000):
                    time_origin["t0"] = t_ms
                    samples.clear()
                time_origin["last_t"] = t_ms
                t_rel = (t_ms - time_origin["t0"]) / 1000.0
                samples.append((t_rel, payload["amp"], payload["raw"], payload["th"],
                                payload["state"], time.time()))
                state_info.update({"amp": payload["amp"], "raw": payload["raw"],
                                   "state": payload["state"], "t_rel": t_rel})
                got_new_data = True
            elif kind == "CFG":
                cfg.update(payload)
                cfg_seen["seen"] = True
                # 如果焦点不在输入框内，同步显示最新生效参数
                for var, ent, key in ((th_var, th_ent, "th"), (long_var, long_ent, "long"),
                                      (short_var, short_ent, "short"), (dba_var, dba_ent, "db_a"),
                                      (dbi_var, dbi_ent, "db_i")):
                    if root.focus_get() is not ent and key in payload:
                        var.set(str(payload[key]))
            elif kind == "NOW":
                state_info.update({"amp": payload.get("amp", 0), "raw": payload.get("raw", 0),
                                   "state": payload.get("state", 0)})
            elif kind == "STATS":
                if "phase" in payload:
                    ab_results.append(payload)
                    append_log(f"[WiFi AB] phase={payload.get('phase')} ms={payload.get('ms')} "
                               f"avg={payload.get('amp_avg')} max={payload.get('amp_max')} "
                               f"min={payload.get('amp_min')} presses={payload.get('presses')}")
                    refresh_ab_label()
                else:
                    stats.update(payload)
            elif kind == "EVT":
                body = payload[3:].strip() if payload.startswith("EVT") else payload
                ts = state_info["t_rel"]
                if body.startswith("short"):
                    short_marks.append(ts)
                elif body.startswith("long_start"):
                    long_marks.append(ts)
                elif body.startswith("wifi on"):
                    wifi_intervals.append([ts, None])
                    wifi["started"] = 1
                elif body.startswith("wifi off"):
                    if wifi_intervals and wifi_intervals[-1][1] is None:
                        wifi_intervals[-1][1] = ts
                    wifi["started"] = 0
                    wifi["connected"] = 0
                    wifi["load"] = "off"
                elif body.startswith("wifi got_ip"):
                    for k, v in KV_RE.findall(body):
                        if k == "ip":
                            wifi["ip"] = v
                    wifi["connected"] = 1
                elif body.startswith("wifi disconnected"):
                    wifi["connected"] = 0
                append_log(f"[事件] {body}")
            elif kind == "OK":
                body = payload[2:].strip() if payload.startswith("OK") else payload
                if body.startswith("wifi"):
                    if body.startswith("wifi on") or body.startswith("wifi already on"):
                        wifi["started"] = 1
                        ack["wifi_on"] += 1
                    elif body.startswith("wifi off"):
                        wifi["started"] = 0
                        wifi["connected"] = 0
                        wifi["load"] = "off"
                        ack["wifi_off"] += 1
                    else:
                        if body.startswith("wifi load="):
                            ack["wifi_load"] += 1
                        elif body.startswith("wifi started="):
                            ack["wifi_status"] += 1
                        for k, v in KV_RE.findall(body):
                            if k in ("started", "connected", "rssi", "period_ms", "scans", "scan_aps", "tx"):
                                try:
                                    wifi[k] = int(v)
                                except ValueError:
                                    pass
                            elif k == "load":
                                wifi["load"] = v
                            elif k == "ip":
                                wifi["ip"] = v
                    append_log("OK: " + body)
                elif body.startswith("cal done"):
                    ack["cal"] += 1
                    append_log("OK: " + body)
                elif body.startswith("threshold="):
                    ack["threshold"] += 1
                    append_log("OK: " + body)
                else:
                    append_log("OK: " + body)
            elif kind == "ERR":
                body = payload[3:].strip() if payload.startswith("ERR") else payload
                last_err["text"] = body
                append_log("ERR: " + body)
            else:
                append_log(f"{kind}: {payload}")

        while True:
            try:
                line = reader.log_q.get_nowait()
            except queue.Empty:
                break
            # 过滤无意义的 linenoise 控制残余
            clean = clean_line(line)
            if clean and not set(clean) <= set("[] \x07"):
                append_log(clean)
        return got_new_data

    def redraw():
        try:
            ingest_records()
        except Exception as e:  # UI 刷新异常不致命，记录后继续
            append_log(f"[GUI] {e}")

        st_text = "已触摸 ACTIVE" if state_info["state"] == 1 else "空闲 IDLE"
        live_var.set(
            f"幅度 amp: {state_info['amp']}   阈值 th: {cfg.get('th', 0)}\n"
            f"原始值 raw: {state_info['raw']}   状态: {st_text}\n"
            f"按下: {stats.get('press', 0)} 次 | 短按: {stats.get('short', 0)} | 长按: {stats.get('long', 0)}\n"
            f"上次按压时长: {stats.get('last_ms', 0)} ms   峰值 amp: {stats.get('max_amp', 0)}"
        )
        wifi_var.set(
            f"Wi-Fi: {'ON' if wifi['started'] else 'OFF'}  conn={wifi['connected']}  "
            f"ip={wifi['ip']}  rssi={wifi['rssi']} dBm\n"
            f"负载: {wifi['load']} ({wifi['period_ms']} ms)  scans={wifi['scans']}  tx={wifi['tx']}"
        )

        if samples:
            data = list(samples)
            t_end = data[-1][0]
            win_s = 15.0
            t_min = max(0.0, t_end - win_s)
            vis = [p for p in data if p[0] >= t_min]
            if not vis:
                vis = data[-2:]
            ts = [p[0] for p in vis]
            amps = [p[1] for p in vis]
            raws = [p[2] for p in vis]
            ths = [p[3] for p in vis]
            states = [p[4] for p in vis]

            ax_amp.clear()
            ax_amp.set_title("触摸归一化幅度 amp（蓝线）与阈值（红虚线），红底=Wi-Fi 开启")
            ax_amp.set_ylabel("幅度 counts")
            ax_amp.grid(True, alpha=0.3)
            # Wi-Fi 开启区间底色
            for iv in wifi_intervals:
                s0 = iv[0]
                s1 = iv[1] if iv[1] is not None else (t_end + 1.0)
                if s1 >= t_min and s0 <= t_min + win_s:
                    ax_amp.axvspan(max(s0, t_min), min(s1, t_min + win_s),
                                   color="#e53935", alpha=0.08, lw=0)
            ax_amp.plot(ts, amps, color="#1565c0", lw=1.5, label="amp")
            ax_amp.plot(ts, ths, color="#d32f2f", ls="--", lw=1.3, label="threshold")
            # 用竖线表示触发区间，开销小、刷新快
            active_t = [t for t, s in zip(ts, states) if s == 1]
            if active_t:
                ax_amp.scatter(active_t, [p[1] for p in vis if p[4] == 1],
                               color="#ef6c00", s=6, alpha=0.5, label="active")
            for m in short_marks:
                if m >= t_min:
                    ax_amp.axvline(m, color="#2e7d32", lw=1.2, alpha=0.85)
            for m in long_marks:
                if m >= t_min:
                    ax_amp.axvline(m, color="#6a1b9a", lw=2.0, alpha=0.9)
            # 图例说明（用空线条避免密集 legend）
            legend_elems = [
                Line2D([0], [0], color="#1565c0", lw=1.5, label="触摸幅度 amp"),
                Line2D([0], [0], color="#d32f2f", ls="--", lw=1.3, label="阈值 threshold"),
                Line2D([0], [0], color="#2e7d32", lw=1.5, label="短按触发"),
                Line2D([0], [0], color="#6a1b9a", lw=2.0, label="长按触发"),
                Line2D([0], [0], color="#e53935", lw=6, alpha=0.25, label="Wi-Fi ON"),
            ]
            ax_amp.legend(handles=legend_elems, loc="upper left", ncol=5, fontsize=8)
            ymax = max(max(amps), max(ths) if ths else 100) * 1.25 + 10
            ax_amp.set_ylim(0, ymax)
            ax_amp.set_xlim(t_min, t_min + win_s)

            ax_raw.clear()
            ax_raw.set_title("底层原始计数 raw（参考，触摸时电容增大）", fontsize=9)
            ax_raw.set_ylabel("raw")
            ax_raw.set_xlabel("时间 (s)")
            ax_raw.grid(True, alpha=0.3)
            ax_raw.plot(ts, raws, color="#455a64", lw=1.1)
            ax_raw.set_xlim(t_min, t_min + win_s)

            canvas.draw_idle()

        root.after(80, redraw)

    # 初始握手：定时请求 info，收到第一条 CFG 说明 REPL 已就绪，自动打开波形流
    writer.send("stream stop")
    writer.send("info")

    def handshake_retry(attempt=0):
        if not cfg_seen["seen"] and attempt < 10:
            writer.send("info")
            root.after(700, lambda: handshake_retry(attempt + 1))

    def auto_stream_tick():
        if cfg_seen["seen"] and not app_flags["auto_stream_done"]:
            app_flags["auto_stream_done"] = True
            writer.send(f"stream {period_ms}")
            app_flags["streaming"] = True
            stream_btn_var.set("停止波形流 (stream stop)")
            append_log(f"REPL 就绪，已自动开启波形流 (周期 {period_ms} ms)")
            writer.send("wifi status")

    root.after(700, lambda: handshake_retry(0))

    def on_close():
        try:
            writer.send("stream stop")
            writer.send("wave stop")
            time.sleep(0.05)
        except Exception:
            pass
        reader.stop_event.set()
        try:
            ser.close()
        except Exception:
            pass
        root.destroy()

    root.protocol("WM_DELETE_WINDOW", on_close)
    append_log(f"已连接 {port} @ {baud}（未触发复位）。若开发板尚在启动校准，请稍等。")
    append_log("提示：绿竖线=短按触发，紫竖线=长按触发，橙点=触摸状态 ACTIVE，红虚线=阈值，红底=Wi-Fi 开启。")
    append_log("提示：校准请点右侧“校准向导”，按提示完成底噪采集/基准重校准/阈值计算/验证。")
    root.after(80, redraw)
    root.after(200, auto_stream_tick)
    root.mainloop()


def main():
    parser = argparse.ArgumentParser(description="TouchKey GPIO4 串口调参 + 实时波形 + Wi-Fi 影响测试工具")
    parser.add_argument("--port", help="串口号，如 COM5（只有一个串口时可省略）")
    parser.add_argument("--baud", type=int, default=115200, help="波特率，默认 115200")
    parser.add_argument("--period", type=int, default=20, help="GUI 波形采样间隔 ms，默认 20 (50Hz)")
    parser.add_argument("--cmd", action="append", default=None,
                        help="命令行模式：发送指定命令（可多次指定 --cmd），不启动 GUI")
    parser.add_argument("--wait", type=float, default=1.2, help="每条命令在 --cmd 模式下的等待回执时间(s)")
    parser.add_argument("--export", action="store_true",
                        help="命令行模式：读取设备当前 CFG 并把参数宏片段（BOARD_KEY_*）打印到标准输出")
    args = parser.parse_args()

    port = pick_port(args.port)
    if args.cmd or args.export:
        cmds = list(args.cmd) if args.cmd else ["info"]
        run_cli(port, args.baud, cmds, args.wait, export=args.export)
    else:
        run_gui(port, args.baud, args.period)


if __name__ == "__main__":
    main()
