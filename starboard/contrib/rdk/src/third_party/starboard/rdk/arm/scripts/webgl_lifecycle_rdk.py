#!/usr/bin/env python3
# Copyright 2026 The Cobalt Authors. All Rights Reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
"""Checks WebGL across app lifecycle changes on an RDK device.

Runs Cobalt as the YouTube Thunder plugin and simulates the Home key (launcher
to front, YouTube hidden, Controller.suspend), then returns. Prints a table
with the page state after return and the Cobalt PSS / Mali GPU memory in the
foreground and background.

Scenarios:
  restore   Test page that handles webglcontextlost/restored, 2 Home cycles.
  aquarium  WebGL Aquarium with default features.
  keep      WebGL Aquarium with CobaltKeepWebGLContextsOnBackground enabled.
  youtube   YouTube TV home (no WebGL), background memory check.

Deploy a Cobalt build first (e.g. deploy_rdk.py --only-lib). The original
YouTube plugin configuration is restored at the end.

Usage Examples:
  python3 starboard/contrib/rdk/src/third_party/starboard/rdk/arm/scripts/webgl_lifecycle_rdk.py
  python3 starboard/contrib/rdk/src/third_party/starboard/rdk/arm/scripts/webgl_lifecycle_rdk.py \
      --device-id <ADB_SERIAL> --scenarios restore,keep

Requires: adb, and `pip install websockets`.
"""

import argparse
import asyncio
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time
import urllib.request

try:
    import websockets
except ImportError:
    sys.exit("pip install websockets")

ADB = os.environ.get("ADB", "adb")
CDP_PORT = 9222  # Remote debugging port on the device.
# Local host port forwarded to the device CDP port.
CDP_HOST_PORT = CDP_PORT
AQUARIUM = "https://webglsamples.org/aquarium/aquarium.html?numFish=100"
YOUTUBE = "https://www.youtube.com/tv"
KEEP_FLAG = "--enable-features=CobaltKeepWebGLContextsOnBackground"
VALID_SCENARIOS = ("restore", "aquarium", "keep", "youtube")

# Test page: a spinning quad that handles context loss the right way.
CTX_PAGE = r"""(() => {
  document.body.style.cssText = 'margin:0;background:#111;color:#fff;font:32px sans-serif';
  document.body.innerHTML = '<canvas id="c" width="800" height="800" style="position:absolute;left:560px;top:140px"></canvas>' +
    '<div id="s" style="position:absolute;left:40px;top:40px"></div>';
  const c = document.getElementById('c'), s = document.getElementById('s');
  window.__ctx = {lost: 0, restored: 0, frames: 0, framesAfterRestore: 0};
  let gl, loc, t0 = performance.now();
  function init() {
    gl = c.getContext('webgl');
    const sh = (t, src) => { const x = gl.createShader(t); gl.shaderSource(x, src); gl.compileShader(x); return x; };
    const p = gl.createProgram();
    gl.attachShader(p, sh(gl.VERTEX_SHADER, 'attribute vec2 p; uniform float a; void main(){ float c=cos(a), s=sin(a); gl_Position=vec4(c*p.x-s*p.y, s*p.x+c*p.y, 0.0, 1.0);}'));
    gl.attachShader(p, sh(gl.FRAGMENT_SHADER, 'precision mediump float; uniform float a; void main(){ gl_FragColor=vec4(0.5+0.5*sin(a),0.5+0.5*cos(a),1.0,1.0);}'));
    gl.linkProgram(p); gl.useProgram(p); loc = gl.getUniformLocation(p, 'a');
    gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-.6,-.6,.6,-.6,-.6,.6,.6,.6]), gl.STATIC_DRAW);
    const pl = gl.getAttribLocation(p, 'p'); gl.enableVertexAttribArray(pl); gl.vertexAttribPointer(pl, 2, gl.FLOAT, false, 0, 0);
  }
  c.addEventListener('webglcontextlost', e => { e.preventDefault(); window.__ctx.lost++; });
  c.addEventListener('webglcontextrestored', () => { window.__ctx.restored++; init(); });
  init();
  (function frame() {
    if (!gl.isContextLost()) {
      gl.clearColor(0.1, 0.1, 0.1, 1); gl.clear(gl.COLOR_BUFFER_BIT);
      gl.uniform1f(loc, (performance.now() - t0) / 500); gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
      window.__ctx.frames++; if (window.__ctx.restored) window.__ctx.framesAfterRestore++;
    }
    const x = window.__ctx;
    s.textContent = 'lost ' + x.lost + ' | restored ' + x.restored + ' | frames ' + x.frames;
    requestAnimationFrame(frame);
  })();
  return 'ok';
})()"""

STATUS_JS = r"""JSON.stringify((() => {
  const c = document.querySelector('canvas');
  let lost = null;
  try { const g = c && (c.getContext('webgl') || c.getContext('webgl2')); lost = g ? g.isContextLost() : null; } catch (e) {}
  const fps = document.getElementById('fps');
  return {title: document.title, contextLost: lost, fps: fps ? fps.innerText : null, ctx: window.__ctx || null};
})())"""


def _rpc_ok(resp):
    return isinstance(resp, dict) and "result" in resp and "error" not in resp


class Device:
    def __init__(self, serial):
        self.serial = serial
        self._forwarded_port = None

    def sh(self, cmd, timeout=60, check=False):
        return subprocess.run([ADB, "-s", self.serial, "shell", cmd], capture_output=True,
                              text=True, timeout=timeout, check=check).stdout

    def rpc(self, method, params=None):
        body = {"jsonrpc": "2.0", "id": 1, "method": method}
        if params is not None:
            body["params"] = params
        payload = shlex.quote(json.dumps(body))
        try:
            out = self.sh(f"curl -s http://127.0.0.1:9998/jsonrpc -d {payload}", check=True).strip()
        except subprocess.CalledProcessError:
            return {}
        try:
            return json.loads(out) if out else {}
        except ValueError:
            return {"raw": out}

    def launch(self, url, extra_args=()):
        self.rpc("Controller.1.deactivate", {"callsign": "YouTube"})
        time.sleep(2.5)
        cfg = self.rpc("Controller.1.configuration@YouTube")["result"]
        cfg["url"] = url
        cfg["sbmainargs"] = [f"--remote-debugging-port={CDP_PORT}", *extra_args]
        self.rpc("Controller.1.configuration@YouTube", cfg)
        self.rpc("Controller.1.activate", {"callsign": "YouTube"})
        res = subprocess.run(
            [ADB, "-s", self.serial, "forward", f"tcp:{CDP_HOST_PORT}", f"tcp:{CDP_PORT}"],
            capture_output=True)
        if res.returncode == 0:
            self._forwarded_port = CDP_HOST_PORT

    def unforward(self):
        if self._forwarded_port is not None:
            subprocess.run(
                [ADB, "-s", self.serial, "forward", "--remove", f"tcp:{self._forwarded_port}"],
                capture_output=True)
            self._forwarded_port = None

    def home(self):
        self.rpc("org.rdk.RDKShell.1.moveToFront", {"client": "residentapp"})
        self.rpc("org.rdk.RDKShell.1.setFocus", {"client": "residentapp"})
        self.rpc("org.rdk.RDKShell.1.setVisibility", {"client": "youtube", "visible": False})
        self.rpc("Controller.1.suspend", {"callsign": "YouTube"})

    def back(self):
        self.rpc("Controller.1.resume", {"callsign": "YouTube"})
        self.rpc("org.rdk.RDKShell.1.setVisibility", {"client": "youtube", "visible": True})
        self.rpc("org.rdk.RDKShell.1.moveToFront", {"client": "youtube"})
        self.rpc("org.rdk.RDKShell.1.setFocus", {"client": "youtube"})

    def mem(self):
        """Cobalt PSS and Mali GPU memory (MB) of the YouTube process."""
        t = self.sh(
            "P=$(for f in /proc/[0-9]*/comm; do grep -qx YouTube $f 2>/dev/null && "
            "{ p=${f%/comm}; echo ${p##*/}; }; done | head -n 1); "
            'if [ -n "$P" ]; then '
            "grep -E '^Pss:' /proc/$P/smaps_rollup; "
            'grep -E "^[0-9a-f]+ +$P " /sys/kernel/debug/mali0/gpu_memory | '
            'awk \'{s+=$3} END {print "MALI_PAGES=" s+0}\'; '
            "fi", timeout=30)
        pss = re.search(r"Pss:\s+(\d+)", t)
        gpu = re.search(r"MALI_PAGES=(\d+)", t)
        return {"pss_mb": round(int(pss.group(1)) / 1024) if pss else None,
                "gpu_mb": round(int(gpu.group(1)) * 4 / 1024) if gpu else None}


async def cdp_eval(expr, timeout=45):
    deadline = time.time() + timeout
    while True:
        try:
            with urllib.request.urlopen(f"http://127.0.0.1:{CDP_HOST_PORT}/json", timeout=3) as r:
                pages = [t for t in json.loads(r.read()) if t.get("type") == "page"
                         and "splash" not in t.get("url", "") and t.get("webSocketDebuggerUrl")]
            if pages:
                break
        except Exception:  # noqa: BLE001
            pass
        if time.time() > deadline:
            raise RuntimeError("no CDP page target")
        await asyncio.sleep(1)
    ws_url = re.sub(r"ws://[^/]+/", f"ws://127.0.0.1:{CDP_HOST_PORT}/", pages[0]["webSocketDebuggerUrl"])
    # ping_interval=None: the renderer is frozen while in background.
    async with websockets.connect(ws_url, open_timeout=10, ping_interval=None, max_size=None) as ws:
        await ws.send(json.dumps({"id": 1, "method": "Runtime.evaluate",
                                  "params": {"expression": expr, "returnByValue": True}}))
        while True:
            msg = json.loads(await asyncio.wait_for(ws.recv(), 25))
            if msg.get("id") == 1:
                if "error" in msg:
                    raise RuntimeError(f"CDP error: {msg['error']}")
                res = msg.get("result", {})
                if "exceptionDetails" in res:
                    raise RuntimeError(f"JS exception: {res['exceptionDetails']}")
                return res.get("result", {}).get("value")


def status():
    v = asyncio.run(cdp_eval(STATUS_JS))
    return json.loads(v) if v else {}


def run_scenario(dev, name, url, extra_args=(), ctx_page=False, cycles=1, bg_secs=30):
    print(f"\n== {name}", flush=True)
    dev.launch(url, extra_args)
    time.sleep(25)
    if ctx_page:
        res = asyncio.run(cdp_eval(CTX_PAGE))
        if res != "ok":
            raise RuntimeError(f"CTX_PAGE setup failed: {res!r}")
        time.sleep(8)
    rows = []
    before = status()
    fg = dev.mem()
    for i in range(1, cycles + 1):
        dev.home()
        time.sleep(bg_secs)
        bg = dev.mem()
        dev.back()
        time.sleep(15)
        after = status()
        print(f"  cycle {i}: fg={fg} bg={bg} before={before} after={after}", flush=True)
        rows.append((name, i, fg, bg, after))
    return rows


def detect_device():
    out = subprocess.run([ADB, "devices"], capture_output=True, text=True).stdout
    devices = [l.split()[0] for l in out.splitlines()[1:] if l.strip().endswith("device")]
    if len(devices) != 1:
        sys.exit(f"Expected one adb device, found {devices}; pass --device-id.")
    return devices[0]


def main():
    global CDP_HOST_PORT
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--device-id", help="ADB serial of the RDK device. "
                    "Auto-detected if exactly one device is attached.")
    ap.add_argument("--scenarios", default=",".join(VALID_SCENARIOS),
                    help="Comma-separated list of scenarios to run "
                         f"({', '.join(VALID_SCENARIOS)}).")
    ap.add_argument("--cdp-host-port", type=int, default=CDP_PORT,
                    help="Host port forwarded to the device DevTools port.")
    ap.add_argument("--backup-file",
                    help="Path to save the original YouTube plugin config backup. "
                         "Defaults to a temporary file removed after restore.")
    args = ap.parse_args()
    scenarios = [s.strip() for s in args.scenarios.split(",") if s.strip()]
    unknown = [s for s in scenarios if s not in VALID_SCENARIOS]
    if not scenarios or unknown:
        ap.error(f"Invalid --scenarios {args.scenarios!r}; valid choices: "
                 f"{', '.join(VALID_SCENARIOS)}")
    CDP_HOST_PORT = args.cdp_host_port
    dev = Device(args.device_id or detect_device())
    orig = dev.rpc("Controller.1.configuration@YouTube")["result"]
    auto_backup = args.backup_file is None
    if auto_backup:
        with tempfile.NamedTemporaryFile(
            mode="w", prefix="youtube_config_backup_", suffix=".json",
            delete=False, encoding="utf-8",
        ) as f:
            json.dump(orig, f)
            backup_path = f.name
    else:
        backup_path = args.backup_file
        with open(backup_path, "w", encoding="utf-8") as f:
            json.dump(orig, f)
    rows = []
    restored = False
    try:
        for s in scenarios:
            if s == "restore":
                rows += run_scenario(dev, s, "about:blank", ctx_page=True, cycles=2, bg_secs=10)
            elif s == "aquarium":
                rows += run_scenario(dev, s, AQUARIUM)
            elif s == "keep":
                rows += run_scenario(dev, s, AQUARIUM, extra_args=(KEEP_FLAG,))
            elif s == "youtube":
                rows += run_scenario(dev, s, YOUTUBE)
    finally:
        try:
            dev.unforward()
        finally:
            try:
                dev.rpc("Controller.1.deactivate", {"callsign": "YouTube"})
                time.sleep(2)
                cfg_resp = dev.rpc("Controller.1.configuration@YouTube", orig)
                act_resp = dev.rpc("Controller.1.activate", {"callsign": "YouTube"})
                restored = _rpc_ok(cfg_resp) and _rpc_ok(act_resp)
            finally:
                if restored:
                    if auto_backup:
                        try:
                            os.unlink(backup_path)
                        except OSError:
                            pass
                else:
                    print(f"Failed to restore YouTube config; backup kept at {backup_path}",
                          file=sys.stderr)
    print("\n| scenario | cycle | fg GPU MB | bg GPU MB | bg PSS MB | after return |")
    print("|---|---|---|---|---|---|")
    for name, i, fg, bg, after in rows:
        ctx = after.get("ctx")
        res = (f"lost {ctx['lost']} / restored {ctx['restored']}" if ctx else
               f"contextLost={after.get('contextLost')} fps={after.get('fps')} title={after.get('title')}")
        print(f"| {name} | {i} | {fg['gpu_mb']} | {bg['gpu_mb']} | {bg['pss_mb']} | {res} |")


if __name__ == "__main__":
    main()
