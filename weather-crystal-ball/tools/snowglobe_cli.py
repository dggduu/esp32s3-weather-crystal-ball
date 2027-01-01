#!/usr/bin/env python3
"""SnowGlobe device CLI: configure the device over HTTP, manage littlefs
resources and edit build options.

Pure standard library (no pip installs; image generation needs Pillow).

Device commands (default host http://snowglobe.local, or --host http://192.168.7.1):
  status
  text list | play | stop | reset
  text set --file script.json [--play]
  text set --line "你好" --line "世界" --duration 4000 --in fade --out fade --pos center
  timed-text get | show
  timed-text set [--enable|--disable] [--duration 8] --entry "08:00=记得喝水" ...
  timed-text set --file schedule.txt|timed.json
  dog [list | ACTION]              (sit spin wag bark bow shake dance stretch jump run trot)

LittleFS files on the device (/littlefs):
  file ls [path]
  file upload <local> [remote]
  file download <remote> <local>
  file delete <path>
  file mkdir <path>

Local littlefs staging (./data -> littlefs image, kinds: text timed_text image sequence):
  resource list [kind]
  resource new text <id> --file script.json [--title T --author A]
  resource new text <id> --line "你好" --line "世界" --duration 4000 --in ripple [--no-shadow]
  resource new timed_text <id> --file timed.json
  resource new timed_text <id> --duration-sec 8 --entry "08:00=记得喝水" --entry "21:00=准备睡觉"
  resource new image <id> --image ref/ref.png [--extra "--texture-size 256"]
  resource new sequence <id> --input-dir tools/standee_images [--extra "--texture-size 256"]
  resource select [--device] model|text|timed_text|standee <id>
  resource sync [kind]             (upload ./data files to the device via /api/files/upload)
  resource remove <kind> <id>

Build / script commands (operate on local files):
  gen-text --input script.json [--id ID] [--output .../data/text/<id>.json]
  config show | options | get KEY | set KEY VALUE [--sdkconfig sdkconfig]

Example script.json:
  {"lines": [
    {"text": "雪落无声", "durationMs": 4200, "in": "typewriter", "out": "fade",
     "pos": "center", "x": 180, "y": 180, "font": 0, "color": "#ffffff"}
  ]}
"""

import argparse
import json
import os
import re
import shlex
import sys
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA_ROOT = os.path.join(ROOT, "data")
DEFAULT_HOST = "http://snowglobe.local"
ANIMS = ("typewriter", "fade", "rune", "ripple")
POSITIONS = ("top", "upper", "center", "lower", "bottom", "custom")
RES_KINDS = ("text", "timed_text", "image", "sequence", "standee")


def http_json(host, path, method="GET", body=None, timeout=10.0):
    url = host.rstrip("/") + path
    data = None
    headers = {"Accept": "application/json"}
    if body is not None:
        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", "replace")
            return json.loads(raw) if raw else {"ok": True}
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            j = json.loads(raw)
            raise RuntimeError(j.get("error") or f"HTTP {e.code}")
        except json.JSONDecodeError:
            raise RuntimeError(f"HTTP {e.code}: {raw[:200]}")
    except urllib.error.URLError as e:
        raise RuntimeError(f"无法连接设备 {url}: {e.reason}")


def http_upload(host, remote_path, local_path, timeout=60.0):
    url = host.rstrip("/") + "/api/files/upload?path=" + urllib.parse.quote(remote_path)
    with open(local_path, "rb") as f:
        data = f.read()
    req = urllib.request.Request(
        url, data=data, method="POST",
        headers={"Accept": "application/json", "Content-Type": "application/octet-stream"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", "replace")
            return json.loads(raw) if raw else {"ok": True}
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            raise RuntimeError(json.loads(raw).get("error") or f"HTTP {e.code}")
        except json.JSONDecodeError:
            raise RuntimeError(f"HTTP {e.code}: {raw[:200]}")
    except urllib.error.URLError as e:
        raise RuntimeError(f"无法连接设备 {host}: {e.reason}")


def load_script(path):
    with open(path, "r", encoding="utf-8") as f:
        data = json.load(f)
    if isinstance(data, list):
        return {"lines": data}
    if isinstance(data, dict) and isinstance(data.get("lines"), list):
        return data
    raise SystemExit(f"{path}: expected a JSON object with a 'lines' array")


def normalize_line(d):
    text = str(d.get("text", ""))
    return {
        "text": text,
        "durationMs": int(d.get("durationMs", d.get("duration_ms", 4000))),
        "in": d.get("in", d.get("inAnim", "fade")),
        "out": d.get("out", d.get("outAnim", "fade")),
        "pos": d.get("pos", "center"),
        "x": int(d.get("x", 180)),
        "y": int(d.get("y", 180)),
        "font": int(d.get("font", 0)),
        "color": d.get("color", "#ffffff"),
        "shadow": bool(d.get("shadow", True)),
    }


def print_text_script(j):
    src = j.get("source", "?")
    lines = j.get("lines", [])
    print(f"source: {src}  playing: {j.get('playing')}  current: {j.get('current')}  lines: {len(lines)}")
    for i, l in enumerate(lines, 1):
        print(f"{i:2d}. [{l.get('in')}->{l.get('out')} {l.get('pos')} "
              f"{l.get('durationMs')}ms {l.get('color')}] {l.get('text')}")


# --- sdkconfig editing ------------------------------------------------------
CONFIG_KEYS = {
    "board": {
        "help": "target board implementation: snowglobe_prod_board (default) | snowglobe_board",
        "choices": {
            "snowglobe_prod_board": "CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_PROD_BOARD",
            "snowglobe_board": "CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_BOARD",
        },
    },
    "model": {
        "help": "display mode / diorama model compiled into firmware (Kconfig): house | dog | tree | standee | earth (rebuild after changing)",
        "choices": {
            "house": "CONFIG_SNOWGLOBE_MODEL_HOUSE",
            "dog": "CONFIG_SNOWGLOBE_MODEL_DOG",
            "tree": "CONFIG_SNOWGLOBE_MODEL_TREE",
            "standee": "CONFIG_SNOWGLOBE_MODEL_STANDEE",
            "earth": "CONFIG_SNOWGLOBE_MODEL_EARTH",
        },
    },
    "weather": {"help": "weather feature on/off (Open-Meteo)", "bool": "CONFIG_SNOWGLOBE_FEATURE_WEATHER"},
    "weather-provider": {
        "help": "weather provider compiled into firmware (only visible/used in weather mode): openmeteo",
        "choices": {
            "openmeteo": "CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO",
        },
    },
    "snow-only": {"help": "snow-only mode on/off (mutually exclusive with weather)", "bool": "CONFIG_SNOWGLOBE_SNOW_ONLY"},
    "time": {"help": "SNTP time feature on/off", "bool": "CONFIG_SNOWGLOBE_FEATURE_TIME"},
    "text": {"help": "text overlay mode on/off (modes/text, html + littlefs text data)", "bool": "CONFIG_SNOWGLOBE_FEATURE_TEXT"},
    "timed-text": {"help": "timed text mode on/off (modes/timed_text, html + littlefs timed_text data)", "bool": "CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT"},
    "files": {"help": "model & file manager web page on/off (modes/files)", "bool": "CONFIG_SNOWGLOBE_FEATURE_FILES"},
    "text-click": {"help": "single TouchKey click starts the text overlay on/off", "bool": "CONFIG_SNOWGLOBE_TEXT_CLICK_PLAY"},
    "fixed-time": {"help": "fixed time of day when Time is disabled: dawn|day|dusk|night", "choices": {
        "dawn": "CONFIG_SNOWGLOBE_FIXED_TIME_DAWN",
        "day": "CONFIG_SNOWGLOBE_FIXED_TIME_DAY",
        "dusk": "CONFIG_SNOWGLOBE_FIXED_TIME_DUSK",
        "night": "CONFIG_SNOWGLOBE_FIXED_TIME_NIGHT",
    }},
    "test-season": {"help": "test-mode season: spring|summer|autumn|winter", "choices": {
        "spring": "CONFIG_SNOWGLOBE_TEST_SEASON_SPRING",
        "summer": "CONFIG_SNOWGLOBE_TEST_SEASON_SUMMER",
        "autumn": "CONFIG_SNOWGLOBE_TEST_SEASON_AUTUMN",
        "winter": "CONFIG_SNOWGLOBE_TEST_SEASON_WINTER",
    }},
    "test-mode": {"help": "test mode on/off (8 demo cities, no Wi-Fi; requires weather+time on)", "bool": "CONFIG_SNOWGLOBE_TEST_MODE"},
}


def parse_bool(v):
    v = str(v).lower()
    if v in ("1", "on", "yes", "true", "y"):
        return True
    if v in ("0", "off", "no", "false", "n"):
        return False
    raise SystemExit(f"invalid boolean '{v}' (use on/off)")


def sdk_set(lines, symbol, enabled):
    pat = re.compile(r"^(?:# )?" + re.escape(symbol) + r"(?: is not set|=.*)$")
    newline = f"{symbol}=y" if enabled else f"# {symbol} is not set"
    found = False
    out = []
    for ln in lines:
        if pat.match(ln.strip()):
            if not found:
                out.append(newline)
                found = True
            continue
        out.append(ln)
    if not found:
        out.append(newline)
    return out


def sdk_value(lines, symbol):
    for ln in lines:
        s = ln.strip()
        if s.startswith(symbol + "="):
            return s.split("=", 1)[1]
        if s == f"# {symbol} is not set":
            return "n"
    return "?"


def cmd_config(args):
    path = args.sdkconfig or os.path.join(ROOT, "sdkconfig")
    key = args.action
    if key == "options":
        for k, meta in CONFIG_KEYS.items():
            print(f"{k:12s} {meta['help']}")
        return
    if not os.path.exists(path):
        raise SystemExit(f"sdkconfig not found: {path}")
    with open(path, "r", encoding="utf-8") as f:
        lines = f.read().splitlines()
    if key == "show":
        for k, meta in CONFIG_KEYS.items():
            if "bool" in meta:
                v = sdk_value(lines, meta["bool"])
                print(f"{k:12s} = {'on' if v == 'y' else 'off'}")
            else:
                cur = "?"
                for name, sym in meta["choices"].items():
                    if sdk_value(lines, sym) == "y":
                        cur = name
                if cur == "?":
                    cur = next(iter(meta["choices"]))
                print(f"{k:12s} = {cur}")
        return
    if key == "get":
        if not args.name or args.name not in CONFIG_KEYS:
            raise SystemExit("usage: config get KEY (see 'config options')")
        meta = CONFIG_KEYS[args.name]
        if "bool" in meta:
            print("on" if sdk_value(lines, meta["bool"]) == "y" else "off")
        else:
            for name, sym in meta["choices"].items():
                if sdk_value(lines, sym) == "y":
                    print(name)
                    break
        return
    if key == "set":
        if not args.name or args.name not in CONFIG_KEYS:
            raise SystemExit("config set needs KEY VALUE (see 'config options')")
        meta = CONFIG_KEYS[args.name]
        val = args.value
        if val is None:
            raise SystemExit("config set KEY needs a VALUE")
        if "bool" in meta:
            on = parse_bool(val)
            lines = sdk_set(lines, meta["bool"], on)
            if args.name == "snow-only":
                if on:
                    # Mutually exclusive with weather; test mode needs weather.
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_FEATURE_WEATHER", False)
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_WEATHER_DISABLED", False)
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_TEST_MODE", False)
                else:
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_FEATURE_WEATHER", True)
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_WEATHER_DISABLED", False)
            if args.name == "weather":
                if on:
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_SNOW_ONLY", False)
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_WEATHER_DISABLED", False)
                    # Re-enabling weather needs one provider selected (the
                    # Kconfig choice is hidden while weather is off).
                    provider_syms = CONFIG_KEYS["weather-provider"]["choices"].values()
                    if not any(sdk_value(lines, sym) == "y" for sym in provider_syms):
                        lines = sdk_set(lines, "CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO", True)
                else:
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_SNOW_ONLY", False)
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_WEATHER_DISABLED", True)
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_TEST_MODE", False)
            if args.name == "time" and not on:
                # Test mode demos time slots, so it needs the Time feature.
                lines = sdk_set(lines, "CONFIG_SNOWGLOBE_TEST_MODE", False)
            if args.name == "text" and not on:
                # Click-to-play only exists with the text overlay mode compiled.
                lines = sdk_set(lines, "CONFIG_SNOWGLOBE_TEXT_CLICK_PLAY", False)
            if args.name == "test-mode" and on:
                # Test mode requires both weather and time features.
                lines = sdk_set(lines, "CONFIG_SNOWGLOBE_FEATURE_WEATHER", True)
                lines = sdk_set(lines, "CONFIG_SNOWGLOBE_SNOW_ONLY", False)
                lines = sdk_set(lines, "CONFIG_SNOWGLOBE_WEATHER_DISABLED", False)
                lines = sdk_set(lines, "CONFIG_SNOWGLOBE_FEATURE_TIME", True)
                provider_syms = CONFIG_KEYS["weather-provider"]["choices"].values()
                if not any(sdk_value(lines, sym) == "y" for sym in provider_syms):
                    lines = sdk_set(lines, "CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO", True)
        else:
            if val not in meta["choices"]:
                raise SystemExit(f"invalid value '{val}' for {args.name}; choices: {', '.join(meta['choices'])}")
            for name, sym in meta["choices"].items():
                lines = sdk_set(lines, sym, name == val)
            if args.name == "model" and val != "earth":
                # Runtime availability comes from littlefs /model/<id>.json;
                # make sure the local staging manifest exists for this model.
                titles = {"house": "雪屋", "dog": "小狗", "tree": "四季树", "standee": "立牌"}
                ensure_data_dirs()
                mp = data_path("model", f"{val}.json")
                if not os.path.isfile(mp):
                    with open(mp, "w", encoding="utf-8", newline="\n") as mf:
                        json.dump({"id": val, "title": titles.get(val, val)}, mf,
                                  ensure_ascii=False, indent=2)
                        mf.write("\n")
                    print(f"created model manifest: {mp}")
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(lines) + "\n")
        print(f"updated {path}: {args.name} = {val}")
        print("run build.ps1 (or idf.py build) to apply the Kconfig change")
        return
    raise SystemExit("usage: config show|options|get KEY|set KEY VALUE")


# --- littlefs resource staging (./data/modes/<mode>/...) --------------------
# Each display mode owns its source directory under data/modes/:
#   data/modes/<house|dog|tree|standee>/model/<id>.json -> /model/<id>.json
#   data/modes/snowglobe/common/{text,timed_text}/     -> /text, /timed_text
#   data/modes/standee/standee/                        -> /standee
#   data/modes/earth/earth/                            -> /earth
# data_path() keeps the historical runtime-relative names ("model/x.json",
# "text/y.json", ...) and maps them to the per-mode source locations.
def data_path(*parts):
    if not parts:
        return DATA_ROOT
    head, rest = parts[0], parts[1:]
    if head == "text":
        return os.path.join(DATA_ROOT, "modes", "snowglobe", "common", "text", *rest)
    if head == "timed_text":
        return os.path.join(DATA_ROOT, "modes", "snowglobe", "common", "timed_text", *rest)
    if head == "standee":
        return os.path.join(DATA_ROOT, "modes", "standee", "standee", *rest)
    if head == "model":
        if rest:
            mid = os.path.splitext(rest[0])[0]
            return os.path.join(DATA_ROOT, "modes", mid, "model", *rest)
        return os.path.join(DATA_ROOT, "modes")
    return os.path.join(DATA_ROOT, *parts)


def ensure_data_dirs():
    for d in (data_path("text"), data_path("timed_text"), data_path("standee"),
              data_path("config"), os.path.join(DATA_ROOT, "modes", "earth", "earth")):
        os.makedirs(d, exist_ok=True)
    for mid in ("house", "dog", "tree", "standee"):
        os.makedirs(os.path.dirname(data_path("model", f"{mid}.json")), exist_ok=True)


def write_text_resource(rid, title, lines):
    ensure_data_dirs()
    path = data_path("text", f"{rid}.json")
    doc = {"id": rid, "title": title, "lines": lines}
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, ensure_ascii=False, indent=2)
        f.write("\n")
    return path


def timed_default_times():
    return [(8, 0), (12, 0), (18, 0), (20, 0), (9, 30), (14, 0), (16, 0), (22, 0)]


def normalize_schedule_entry(time_str, text):
    """Return {'time':'HH:MM','text':...} or None when invalid."""
    m = re.match(r"^\s*(\d{1,2}):(\d{2})\s*$", str(time_str or ""))
    if not m:
        return None
    h, mi = int(m.group(1)), int(m.group(2))
    if h > 23 or mi > 59:
        return None
    s = str(text or "").strip()
    if not s:
        return None
    return {"time": f"{h:02d}:{mi:02d}", "text": s}


def parse_entry_arg(spec):
    if "=" not in str(spec):
        raise SystemExit(f"invalid --entry '{spec}' (expected HH:MM=TEXT)")
    t, text = str(spec).split("=", 1)
    e = normalize_schedule_entry(t, text)
    if not e:
        raise SystemExit(f"invalid --entry '{spec}' (expected HH:MM=TEXT, 00:00-23:59)")
    return e


def messages_to_entries(messages):
    out = []
    for i, msg in enumerate(messages):
        if i >= len(timed_default_times()):
            break
        h, mi = timed_default_times()[i]
        e = normalize_schedule_entry(f"{h:02d}:{mi:02d}", msg)
        if e:
            out.append(e)
    return out


def load_schedule_file(path):
    """Return (entries, enabled_or_None, duration_or_None)."""
    with open(path, "r", encoding="utf-8") as f:
        raw = f.read()
    enabled = None
    duration = None
    try:
        data = json.loads(raw)
    except json.JSONDecodeError:
        entries = []
        plain = []
        for ln in raw.splitlines():
            s = ln.strip()
            if not s:
                continue
            m = re.match(r"^(\d{1,2}:\d{2})\s*[=\s]\s*(.+)$", s)
            if m:
                e = normalize_schedule_entry(m.group(1), m.group(2))
                if e:
                    entries.append(e)
            else:
                plain.append(s)
        entries.extend(messages_to_entries(plain))
        return entries[:8], None, None
    if isinstance(data, list):
        return messages_to_entries([str(x) for x in data])[:8], None, None
    if isinstance(data, dict):
        if "enabled" in data:
            enabled = bool(data.get("enabled"))
        if "durationSec" in data:
            duration = int(data.get("durationSec"))
        entries = []
        for item in data.get("entries", []) or []:
            if isinstance(item, dict):
                e = normalize_schedule_entry(item.get("time"), item.get("text") or item.get("message"))
                if e:
                    entries.append(e)
        if not entries and data.get("messages"):
            entries = messages_to_entries([str(x) for x in data.get("messages", [])])
        return entries[:8], enabled, duration
    raise SystemExit(f"invalid timetable file: {path}")


def write_timed_text_resource(rid, title, enabled, duration, entries):
    ensure_data_dirs()
    path = data_path("timed_text", f"{rid}.json")
    doc = {
        "id": rid,
        "title": title,
        "enabled": bool(enabled),
        "durationSec": int(duration),
        "entries": [{"time": e["time"], "text": e["text"]} for e in entries[:8]],
    }
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, ensure_ascii=False, indent=2)
        f.write("\n")
    return path


def read_selection_local():
    sel = {}
    path = data_path("config", "selection.conf")
    try:
        with open(path, "r", encoding="utf-8") as f:
            for ln in f:
                ln = ln.strip()
                if "=" in ln and not ln.startswith("#"):
                    k, v = ln.split("=", 1)
                    sel[k.strip()] = v.strip()
    except OSError:
        pass
    return sel


def write_selection_local(key, value):
    ensure_data_dirs()
    sel = read_selection_local()
    sel[key] = value
    path = data_path("config", "selection.conf")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        for k in ("model", "standee", "text", "timed_text"):
            if k in sel:
                f.write(f"{k}={sel[k]}\n")
    return path


def read_sst_name(path):
    """Return the UTF-8 display name stored in a .sst header (or stem)."""
    try:
        with open(path, "rb") as f:
            head = f.read(104)
        if len(head) >= 104 and head[:4] == b"SST1":
            name = head[72:104].split(b"\0", 1)[0].decode("utf-8", "ignore")
            if name:
                return name
    except OSError:
        pass
    return os.path.splitext(os.path.basename(path))[0]


def resolve_standee_file(rid):
    d = data_path("standee")
    if not os.path.isdir(d):
        return None
    cand = os.path.join(d, rid if rid.endswith(".sst") else rid + ".sst")
    if os.path.isfile(cand):
        return os.path.basename(cand)
    for name in sorted(os.listdir(d)):
        if not name.endswith(".sst"):
            continue
        full = os.path.join(d, name)
        if os.path.splitext(name)[0] == rid or read_sst_name(full) == rid:
            return name
    return None


def list_local_resources(kind=None):
    out = []
    if kind in (None, "text"):
        d = data_path("text")
        if os.path.isdir(d):
            for name in sorted(os.listdir(d)):
                if name.endswith(".json"):
                    out.append(("text", name[:-5], os.path.join(d, name)))
    if kind in (None, "timed_text"):
        d = data_path("timed_text")
        if os.path.isdir(d):
            for name in sorted(os.listdir(d)):
                if name.endswith(".json"):
                    out.append(("timed_text", name[:-5], os.path.join(d, name)))
    if kind in (None, "standee", "image", "sequence"):
        d = data_path("standee")
        if os.path.isdir(d):
            for name in sorted(os.listdir(d)):
                if name.endswith(".sst"):
                    out.append(("standee", name[:-4], os.path.join(d, name)))
    return out


def _load_image_tool(name):
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    try:
        mod = __import__(name)
        return mod
    except SystemExit as e:
        raise SystemExit(str(e) if str(e) else "image tools need Pillow: pip install pillow")


def upload_tree(host, kind=None):
    """Upload every file under ./data (optionally only one kind dir)."""
    if not os.path.isdir(DATA_ROOT):
        raise SystemExit(f"data directory not found: {DATA_ROOT}")
    subdirs = [kind] if kind in ("text", "timed_text", "standee") else ["text", "timed_text", "standee"]
    count = 0
    for sub in subdirs:
        base = data_path(sub)
        if not os.path.isdir(base):
            continue
        for name in sorted(os.listdir(base)):
            full = os.path.join(base, name)
            if not os.path.isfile(full):
                continue
            remote = f"/{sub}/{name}"
            http_upload(host, remote, full)
            print(f"uploaded {remote} ({os.path.getsize(full)} B)")
            count += 1
    print(f"synced {count} file(s) to {host}")


def cmd_file(args):
    act = args.faction
    if act == "ls":
        path = args.path or "/"
        j = http_json(args.host, "/api/files?path=" + urllib.parse.quote(path))
        st = j.get("storage", {})
        print(f"{j.get('path', path)}  used {st.get('used', '?')}/{st.get('total', '?')} bytes")
        for e in j.get("entries", []):
            kind = "DIR " if e.get("dir") else "FILE"
            print(f"  {kind} {e.get('size', 0):9d}  {e.get('name')}")
        return
    if act == "upload":
        remote = args.remote or ("/" + os.path.basename(args.local))
        if not remote.startswith("/"):
            remote = "/" + remote
        j = http_upload(args.host, remote, args.local)
        print(f"uploaded {remote} ({j.get('size', '?')} B)")
        return
    if act == "download":
        path = args.remote if args.remote.startswith("/") else "/" + args.remote
        url = args.host.rstrip("/") + "/api/files/download?path=" + urllib.parse.quote(path)
        with urllib.request.urlopen(url, timeout=60) as resp, open(args.local, "wb") as f:
            f.write(resp.read())
        print(f"downloaded {path} -> {args.local}")
        return
    if act == "delete":
        j = http_json(args.host, "/api/files/delete", "POST", {"path": args.path})
        print("deleted" if j.get("ok") else "failed")
        return
    if act == "mkdir":
        j = http_json(args.host, "/api/files/mkdir", "POST", {"path": args.path})
        print("created" if j.get("ok") else "failed")
        return
    raise SystemExit("usage: file ls|upload|download|delete|mkdir ...")


def cmd_resource(args):
    act = args.raction
    if act == "list":
        rows = list_local_resources(args.kind)
        print(f"{'KIND':11s} {'ID':24s} {'SIZE':>10s}  PATH")
        for kind, rid, path in rows:
            print(f"{kind:11s} {rid[:24]:24s} {os.path.getsize(path):10d}  "
                  f"{os.path.relpath(path, ROOT)}")
        print(f"{len(rows)} resource(s) under {os.path.relpath(DATA_ROOT, ROOT)}")
        return
    if act == "sync":
        upload_tree(args.host, args.kind)
        return
    if act == "remove":
        kind, rid = args.kind, args.id
        if kind in ("image", "sequence", "standee"):
            fname = resolve_standee_file(rid)
            if not fname:
                raise SystemExit(f"standee resource not found: {rid}")
            os.remove(data_path("standee", fname))
            print(f"removed standee/{fname}")
            return
        if kind not in ("text", "timed_text"):
            raise SystemExit("resource remove needs kind text|timed_text|standee|image|sequence")
        path = data_path(kind, f"{rid}.json")
        if not os.path.isfile(path):
            raise SystemExit(f"resource not found: {kind}/{rid}")
        if rid == "default" and not args.force:
            raise SystemExit("refusing to remove default resource (use --force)")
        os.remove(path)
        print(f"removed {kind}/{rid}")
        return
    if act == "select":
        kind, rid = args.kind, args.id
        if kind in ("image", "sequence", "standee"):
            fname = resolve_standee_file(rid)
            if not fname:
                if args.device:
                    # Allow selecting by the display name already on the device.
                    http_json(args.host, "/api/resources/select", "POST",
                              {"kind": "standee", "id": rid})
                    print(f"selected standee on device: {rid}")
                    return
                raise SystemExit(f"standee resource not found: {rid}")
            if args.device:
                display = read_sst_name(data_path("standee", fname))
                http_json(args.host, "/api/resources/select", "POST",
                          {"kind": "standee", "id": display})
                print(f"selected standee on device: {display} ({fname})")
            else:
                p = write_selection_local("standee", fname)
                print(f"selected standee in {p}: {fname}")
                print("run build.ps1 to rebuild/flash the littlefs image, or use --device")
            return
        if kind in ("text", "timed_text"):
            if not os.path.isfile(data_path(kind, f"{rid}.json")):
                raise SystemExit(f"resource not found: {kind}/{rid}")
            if args.device:
                http_json(args.host, "/api/resources/select", "POST",
                          {"kind": kind, "id": rid})
                print(f"selected {kind} on device: {rid}")
            else:
                p = write_selection_local(kind, rid)
                print(f"selected {kind} in {p}: {rid}")
                print("run build.ps1 to rebuild/flash the littlefs image, or use --device")
            return
        if kind == "model":
            if args.device:
                j = http_json(args.host, "/api/resources/select", "POST",
                              {"kind": "model", "id": rid})
                print(f"selected model on device: {rid}")
            else:
                if not os.path.isfile(data_path("model", f"{rid}.json")):
                    raise SystemExit(f"model manifest not found: modes/{rid}/model/{rid}.json "
                                     f"(add data/modes/{rid}/model/{rid}.json to enable it)")
                p = write_selection_local("model", rid)
                print(f"selected model in {p}: {rid}")
            return
        raise SystemExit("resource select needs kind model|text|timed_text|standee|image|sequence")
    if act == "new":
        kind, rid = args.kind, args.id
        if not re.match(r"^[A-Za-z0-9][A-Za-z0-9_-]*$", rid):
            raise SystemExit("resource id must match [A-Za-z0-9][A-Za-z0-9_-]*")
        title = args.title or rid
        if kind == "text":
            if args.file:
                lines = [normalize_line(x) for x in load_script(args.file)["lines"]]
            elif args.line:
                lines = [normalize_line({
                    "text": t, "durationMs": args.duration, "in": args.in_anim,
                    "out": args.out_anim, "pos": args.pos, "x": args.x,
                    "y": args.y, "font": args.font, "color": args.color,
                    "shadow": args.shadow})
                    for t in args.line]
            else:
                raise SystemExit("resource new text needs --file script.json or --line TEXT")
            if not lines:
                raise SystemExit("text resource needs at least one line")
            path = write_text_resource(rid, title, lines)
            print(f"created text/{rid} -> {os.path.relpath(path, ROOT)} ({len(lines)} lines)")
            print("run 'resource sync' / upload via the web page, or build.ps1 to flash the littlefs image")
            return
        if kind == "timed_text":
            enabled = bool(args.enable)
            duration = args.duration_sec
            entries = [parse_entry_arg(x) for x in (args.entry or [])]
            if args.file:
                f_entries, f_enabled, f_duration = load_schedule_file(args.file)
                if f_entries:
                    entries = f_entries
                if f_enabled is not None:
                    enabled = f_enabled
                if f_duration is not None:
                    duration = f_duration
            if not entries and args.message:
                entries = messages_to_entries(args.message)
            if not entries:
                raise SystemExit("resource new timed_text needs --entry HH:MM=TEXT, --message TEXT or --file")
            path = write_timed_text_resource(rid, title, enabled, duration, entries[:8])
            print(f"created timed_text/{rid} -> {os.path.relpath(path, ROOT)}")
            print("run 'resource sync' / upload via the web page, or build.ps1 to flash the littlefs image")
            return
        if kind == "image":
            if not args.image:
                raise SystemExit("resource new image needs --image FILE")
            tool = _load_image_tool("img2standee")
            ensure_data_dirs()
            out = data_path("standee", f"{rid}.sst")
            argv = ["--input", args.image, "--output", out, "--asset-name", rid]
            for ex in args.extra or []:
                argv.extend(shlex.split(ex))
            ns = tool.build_parser().parse_args(argv)
            tool.generate_sst(ns)
            print(f"created standee/{rid}.sst -> {os.path.relpath(out, ROOT)}")
            return
        if kind == "sequence":
            if not args.input_dir:
                raise SystemExit("resource new sequence needs --input-dir DIR")
            single = _load_image_tool("img2standee")
            batch = _load_image_tool("img2standee_batch")
            ensure_data_dirs()
            p = single.build_parser(batch=True)
            p.add_argument("--input-dir", dest="input_dir", default=args.input_dir)
            p.add_argument("--name-prefix", dest="name_prefix", default=f"{rid}_")
            argv = ["--input-dir", args.input_dir, "--output", data_path("standee"),
                    "--name-prefix", f"{rid}_"]
            for ex in args.extra or []:
                argv.extend(shlex.split(ex))
            ns = p.parse_args(argv)
            batch.generate_sst_dir(ns)
            return
        raise SystemExit("resource new needs kind text|timed_text|image|sequence")
    raise SystemExit("usage: resource list|new|remove|select|sync")


# --- device commands --------------------------------------------------------
def cmd_status(args):
    j = http_json(args.host, "/api/status")
    keys = ["mode", "connected", "ssid", "ip", "rssi", "timeSynced", "localTime",
            "cityCount", "weatherCount", "featureWeather", "featureTime",
            "featureSnowOnly", "featureTimedText", "lastError"]
    for k in keys:
        if k in j:
            print(f"{k:18s}: {j[k]}")


def cmd_text(args):
    act = args.action
    if act == "list":
        print_text_script(http_json(args.host, "/api/text"))
    elif act == "play":
        http_json(args.host, "/api/text/play", "POST", {})
        print("play")
    elif act == "stop":
        http_json(args.host, "/api/text/stop", "POST", {})
        print("stopped")
    elif act == "reset":
        http_json(args.host, "/api/text", "POST", {"reset": True})
        print("reset to active text resource")
    elif act == "set":
        if args.file:
            data = load_script(args.file)
            lines = [normalize_line(x) for x in data["lines"]]
        elif args.line:
            lines = [normalize_line({
                "text": t, "durationMs": args.duration, "in": args.in_anim,
                "out": args.out_anim, "pos": args.pos, "x": args.x, "y": args.y,
                "font": args.font, "color": args.color}) for t in args.line]
        else:
            raise SystemExit("text set needs --file or --line")
        body = {"lines": lines, "play": bool(args.play)}
        http_json(args.host, "/api/text", "POST", body)
        print(f"uploaded {len(lines)} lines" + (" and started playback" if args.play else ""))
    else:
        raise SystemExit("usage: text list|play|stop|reset|set ...")


def cmd_timed(args):
    act = args.action
    if act == "get":
        j = http_json(args.host, "/api/timed-text")
        print(f"enabled: {j.get('enabled')}  durationSec: {j.get('durationSec')}  "
              f"active: {j.get('active')}")
        for i, e in enumerate(j.get("entries", []), 1):
            print(f"{i:2d}. {e.get('time', '--:--')}  {e.get('text', '')}")
    elif act == "show":
        http_json(args.host, "/api/timed-text", "POST", {"action": "show"})
        print("shown next reminder")
    elif act == "set":
        body = {}
        entries = None
        if args.entry:
            entries = [parse_entry_arg(x) for x in args.entry]
        if args.file:
            f_entries, f_enabled, f_duration = load_schedule_file(args.file)
            if f_entries:
                entries = f_entries
            if f_enabled is not None and not args.enable and not args.disable:
                body["enabled"] = f_enabled
            if f_duration is not None and args.duration is None:
                body["durationSec"] = f_duration
        if entries is None and args.message:
            entries = messages_to_entries(args.message)
        if entries is not None:
            body["entries"] = entries[:8]
        if args.enable:
            body["enabled"] = True
        if args.disable:
            body["enabled"] = False
        if args.duration is not None:
            body["durationSec"] = args.duration
        if not body:
            raise SystemExit("timed-text set: nothing to change")
        http_json(args.host, "/api/timed-text", "POST", body)
        print("saved timed-text schedule")
    else:
        raise SystemExit("usage: timed-text get|show|set ...")


def cmd_dog(args):
    if args.action:
        http_json(args.host, "/api/dog", "POST", {"action": args.action})
        print(f"dog action: {args.action}")
    else:
        j = http_json(args.host, "/api/dog")
        print(f"model: {j.get('model')}  actions: {', '.join(j.get('actions', []))}")


def cmd_gen_text(args):
    data = load_script(args.input)
    lines = [normalize_line(x) for x in data["lines"]]
    if args.output:
        out_path = args.output
        os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
        if out_path.lower().endswith(".json"):
            with open(out_path, "w", encoding="utf-8", newline="\n") as f:
                json.dump({"id": args.id, "title": args.title or args.id, "lines": lines},
                          f, ensure_ascii=False, indent=2)
                f.write("\n")
        else:
            raise SystemExit("gen-text now writes JSON resources (.json); C++ headers are no longer used")
    else:
        out_path = write_text_resource(args.id, args.title or args.id, lines)
    print(f"wrote {out_path} ({len(lines)} lines)")


def build_parser():
    p = argparse.ArgumentParser(
        prog="snowglobe_cli.py",
        description="SnowGlobe device / build configuration CLI",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__)
    p.add_argument("--host", default=os.environ.get("SNOWGLOBE_HOST", DEFAULT_HOST),
                   help=f"device base URL (default {DEFAULT_HOST})")
    sub = p.add_subparsers(dest="cmd", required=True)

    sp = sub.add_parser("status", help="show device status")
    sp.set_defaults(func=cmd_status)

    sp = sub.add_parser("text", help="text display script: list/play/stop/reset/set")
    sp.add_argument("action", choices=["list", "play", "stop", "reset", "set"])
    sp.add_argument("--file", help="JSON script file {lines:[...]}")
    sp.add_argument("--line", action="append", help="inline line text (repeatable)")
    sp.add_argument("--duration", type=int, default=4000, help="durationMs per line")
    sp.add_argument("--in", dest="in_anim", default="fade", choices=ANIMS)
    sp.add_argument("--out", dest="out_anim", default="fade", choices=ANIMS)
    sp.add_argument("--pos", default="center", choices=POSITIONS)
    sp.add_argument("--x", type=int, default=180)
    sp.add_argument("--y", type=int, default=180)
    sp.add_argument("--font", type=int, default=0, choices=[0, 1, 2, 3])
    sp.add_argument("--color", default="#ffffff")
    sp.add_argument("--play", action="store_true", help="start playback after upload")
    sp.set_defaults(func=cmd_text)

    sp = sub.add_parser("timed-text", help="daily timed text reminders: get/show/set")
    sp.add_argument("action", choices=["get", "show", "set"])
    sp.add_argument("--file", help="schedule JSON or text lines 'HH:MM message' / plain messages")
    sp.add_argument("--entry", action="append",
                    help="schedule entry TIME=文字, e.g. --entry '08:00=记得喝水' (repeatable, max 8)")
    sp.add_argument("--message", action="append",
                    help="legacy: plain message (mapped to default daily times)")
    sp.add_argument("--enable", action="store_true")
    sp.add_argument("--disable", action="store_true")
    sp.add_argument("--duration", type=int, help="seconds on screen")
    sp.set_defaults(func=cmd_timed)

    sp = sub.add_parser("dog", help="dog model actions")
    sp.add_argument("action", nargs="?")
    sp.set_defaults(func=cmd_dog)


    sp = sub.add_parser("file", help="littlefs files on the device: ls/upload/download/delete/mkdir")
    fsub = sp.add_subparsers(dest="faction", required=True)
    fp = fsub.add_parser("ls", help="list a directory on the device")
    fp.add_argument("path", nargs="?", default="/")
    fp = fsub.add_parser("upload", help="upload a local file to the device")
    fp.add_argument("local")
    fp.add_argument("remote", nargs="?")
    fp = fsub.add_parser("download", help="download a file from the device")
    fp.add_argument("remote")
    fp.add_argument("local")
    fp = fsub.add_parser("delete", help="delete a file / empty directory on the device")
    fp.add_argument("path")
    fp = fsub.add_parser("mkdir", help="create a directory on the device")
    fp.add_argument("path")
    sp.set_defaults(func=cmd_file)

    sp = sub.add_parser("gen-text", help="generate a text resource JSON under data/text/")
    sp.add_argument("--input", required=True)
    sp.add_argument("--id", default="default")
    sp.add_argument("--title", default=None)
    sp.add_argument("--output", default=None,
                    help="output JSON (default data/text/<id>.json)")
    sp.set_defaults(func=cmd_gen_text)

    sp = sub.add_parser("resource", help="littlefs resources: list/new/remove/select/sync")
    rsub = sp.add_subparsers(dest="raction", required=True)

    rp = rsub.add_parser("list", help="list local resources under data/")
    rp.add_argument("kind", nargs="?", choices=RES_KINDS)

    rp = rsub.add_parser("sync", help="upload ./data resources to the device (littlefs)")
    rp.add_argument("kind", nargs="?", choices=("text", "timed_text", "standee"))

    rp = rsub.add_parser("select", help="select a resource locally (data/config) or on the device")
    rp.add_argument("kind", choices=("model", "text", "timed_text", "standee", "image", "sequence"))
    rp.add_argument("id")
    rp.add_argument("--device", action="store_true",
                    help="apply on the running device via POST /api/resources/select")
    rp.add_argument("--sdkconfig", help="(unused, kept for compatibility)")

    rp = rsub.add_parser("remove", help="remove a local resource file")
    rp.add_argument("kind", choices=RES_KINDS)
    rp.add_argument("id")
    rp.add_argument("--force", action="store_true")

    rp = rsub.add_parser("new", help="create a resource under data/ (text/timed_text JSON or standee .sst)")
    rp.add_argument("kind", choices=("text", "timed_text", "image", "sequence"))
    rp.add_argument("id")
    rp.add_argument("--title", default=None)
    rp.add_argument("--author", default=os.environ.get("USER", ""))
    rp.add_argument("--version", default="1.0")
    rp.add_argument("--description", default="")
    rp.add_argument("--force", action="store_true")
    rp.add_argument("--file", help="JSON/script input (text script or timed-text config)")
    rp.add_argument("--line", action="append", help="text resource: line text (repeatable)")
    rp.add_argument("--duration", type=int, default=4000, help="text line durationMs")
    rp.add_argument("--in", dest="in_anim", default="fade", choices=ANIMS)
    rp.add_argument("--out", dest="out_anim", default="fade", choices=ANIMS)
    rp.add_argument("--pos", default="center", choices=POSITIONS)
    rp.add_argument("--x", type=int, default=180)
    rp.add_argument("--y", type=int, default=180)
    rp.add_argument("--font", type=int, default=0, choices=[0, 1, 2, 3])
    rp.add_argument("--color", default="#ffffff")
    rp.add_argument("--no-shadow", dest="shadow", action="store_false",
                    help="text resource: disable the text drop shadow")
    rp.set_defaults(shadow=True)
    rp.add_argument("--image", help="image resource: source image file")
    rp.add_argument("--input-dir", help="sequence resource: folder of images")
    rp.add_argument("--extra", action="append", default=[],
                    help="extra flags forwarded to img2standee (repeatable, quote as one arg)")
    rp.add_argument("--message", action="append",
                    help="timed-text resource: legacy plain message (mapped to default times)")
    rp.add_argument("--entry", action="append",
                    help="timed-text resource: TIME=文字 schedule entry (repeatable, max 8)")
    rp.add_argument("--interval", type=int, default=None,
                    help="deprecated hint (ignored: schedules use --entry)")
    rp.add_argument("--duration-sec", dest="duration_sec", type=int, default=8,
                    help="timed-text display seconds")
    rp.add_argument("--enable", action="store_true")
    rp.add_argument("--disable", action="store_true")
    sp.set_defaults(func=cmd_resource)

    sp = sub.add_parser("config", help="inspect / edit sdkconfig options")
    sp.add_argument("action", choices=["show", "options", "get", "set"])
    sp.add_argument("name", nargs="?", help="option key for get/set")
    sp.add_argument("value", nargs="?", help="value for set")
    sp.add_argument("--sdkconfig", help="path to sdkconfig (default <project>/sdkconfig)")
    sp.set_defaults(func=cmd_config)

    return p


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        args.func(args)
    except RuntimeError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
