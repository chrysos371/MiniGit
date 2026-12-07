# -*- coding: utf-8 -*-
"""
MiniGit 桥接服务（后端 HTTP 层）
================================

这个文件是整个项目的「中间层」。它【不实现任何版本控制逻辑】，只做两件事：

  1. 把浏览器发来的 HTTP 请求，翻译成对 C++ 内核 `minigit.exe` 的子进程调用；
  2. 把 `minigit.exe` 打印到 stdout 的 JSON 结果，原样转回给浏览器。

为什么用标准库 `http.server` 而不是 FastAPI / Flask？
  因为这一层是刻意做成「零依赖的哑胶水」——只有 5 个路由、单用户、
  localhost 演示场景。引入框架属于对不存在的需求做过度设计。
  标准库方案保证「裸装 Python + python bridge/server.py」一行就能跑，
  团队协作、答辩演示都不会被 pip install / 依赖版本问题坑到。

整体数据流（以「前端点一次 Commit」为例）：

  浏览器 app.js
    │  POST /api/git   body={"args":["commit","-m","v1"]}
    ▼
  server.py 的 do_POST -> run_minigit()
    │  subprocess.run([minigit.exe, "commit", "-m", "v1", "--repo", ..., "--json"])
    ▼
  minigit.exe（C++ 内核，无状态，即起即退）
    │  读写 .minigit/ 磁盘仓库
    │  stdout 打印 {"ok":true,"commit_id":"...","tree_hash":"..."}
    ▼
  server.py 捕获 stdout -> json.loads -> 返回给浏览器
    │
    ▼
  浏览器 app.js 解析后 refreshAll() 刷新 DAG 泳道图
"""

import json
import os
import subprocess
import sys
import urllib.parse
from http.server import BaseHTTPRequestHandler, HTTPServer


# ---------------------------------------------------------------------------
# 路径常量：全部根据本文件自身位置推导，避免硬编码绝对路径（换机器也能跑）
# ---------------------------------------------------------------------------

# ROOT_DIR = 项目根目录（本文件的上一级目录，即 MiniGit/）
ROOT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# WEB_DIR = 前端静态资源目录（MiniGit/web/）
WEB_DIR = os.path.join(ROOT_DIR, "web")

# DEFAULT_REPO = 默认演示工作区（MiniGit/demo_repo/）
# 注意：这是「仓库根目录」，里面既有用户的工作区文件，也有 .minigit/ 版本库元数据
DEFAULT_REPO = os.path.join(ROOT_DIR, "demo_repo")

# EXE_PATH = C++ 内核可执行文件（MiniGit/minigit.exe）
EXE_PATH = os.path.join(ROOT_DIR, "minigit.exe")


def ensure_demo_repo():
    """
    初始化默认演示工作区及示例文件（仅在目录尚不存在时创建）。

    作用：保证浏览器一打开页面就有可操作的示例项目，不用手动 mkdir / init。
    幂等：如果 demo_repo 已经存在（比如用户已经 init 过、提交过），
          这里直接跳过，【绝不覆盖】用户已有的版本库和文件。
    """
    if not os.path.exists(DEFAULT_REPO):
        os.makedirs(DEFAULT_REPO, exist_ok=True)
        # 示例文件 1：README
        with open(os.path.join(DEFAULT_REPO, "README.md"), "w", encoding="utf-8") as f:
            f.write("# MiniGit Demo Project\nLine 2: Welcome to data structures lab.\n")
        # 示例文件 2：一个嵌套在 src/ 里的 C++ 源文件，用来演示「子目录快照」
        src_dir = os.path.join(DEFAULT_REPO, "src")
        os.makedirs(src_dir, exist_ok=True)
        with open(os.path.join(src_dir, "main.cpp"), "w", encoding="utf-8") as f:
            f.write(
                "#include <stdio.h>\n\n"
                "int add(int a, int b) {\n"
                "    return a + b;\n"
                "}\n\n"
                "int main() {\n"
                "    printf(\"Result: %d\\n\", add(2, 3));\n"
                "    return 0;\n"
                "}\n"
            )


def safe_repo_file_path(rel_path: str) -> str:
    """
    把前端传来的「相对路径」安全地解析成「工作区内的绝对路径」。

    安全边界（与 C++ 内核里 is_valid_ascii_rel_path 的约定保持一致）：
      1. 路径分隔符统一成 '/'，并去掉开头的 '/'（防绝对路径注入）；
      2. 拒绝任何包含 ".." 的分段（防目录穿越，如 "../../etc/passwd"）；
      3. 拒绝非可打印 ASCII（空格、制表符、中文等）——
         因为 index 用 `\t` 分隔、Tree 用空格分隔，这些字符会破坏解析；
      4. 最终解析出的绝对路径必须落在 DEFAULT_REPO 之内（双保险）。

    返回：DEFAULT_REPO 内的绝对路径。
    异常：路径非法时抛 ValueError，由调用方捕获并返回 400。
    """
    # 1. 统一分隔符 + 去掉前导斜杠
    rel_path = rel_path.replace("\\", "/").lstrip("/")
    if not rel_path or ".." in rel_path.split("/"):
        raise ValueError("Invalid relative path")

    # 2. 只允许可打印 ASCII（0x20 < ch < 0x7F），与 C++ 内核约定一致
    for ch in rel_path:
        if ord(ch) <= 0x20 or ord(ch) >= 0x7F:
            raise ValueError("Path must be ASCII without spaces/tabs")

    # 3. 拼绝对路径，并确认仍在工作区内（防符号链接 / 大小写等绕过）
    full = os.path.abspath(os.path.join(DEFAULT_REPO, rel_path))
    if not full.startswith(os.path.abspath(DEFAULT_REPO)):
        raise ValueError("Path escapes workspace")
    return full


def run_minigit(args):
    """
    调用 C++ 内核并解析其 JSON 输出（本层最核心的函数）。

    参数：
      args: 命令行参数列表，例如 ["commit", "-m", "v1"]。

    过程：
      1. 拼接完整命令：[minigit.exe] + args + ["--repo", DEFAULT_REPO, "--json"]；
      2. subprocess.run 同步等待子进程结束（阻塞——minigit 是毫秒级无状态调用）；
      3. 解析 stdout 的 JSON；解析失败时返回带 error 的结果而不是崩溃；
      4. 若 C++ 内核往 stderr 打了调试日志，附到返回结果的 stderr_log 字段里。

    关键点：`--json` 保证 C++ 的 stdout 是「唯一一个合法 JSON」，
    所以这里能放心 json.loads；日志都走 stderr，不会污染 stdout。
    """
    if not os.path.exists(EXE_PATH):
        return {"ok": False, "error": f"minigit.exe not found at {EXE_PATH}. Run build.bat first."}

    # 用 list 传参而不是拼 shell 字符串 => 天然免疫命令注入
    cmd = [EXE_PATH] + args + ["--repo", DEFAULT_REPO, "--json"]

    # capture_output=True 同时捕获 stdout/stderr；text=True 按文本解码；
    # errors="replace" 防止个别非法字节导致整个解码崩掉
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")

    stdout_text = proc.stdout.strip()
    try:
        data = json.loads(stdout_text) if stdout_text else {"ok": False, "error": "Empty stdout from minigit.exe"}
    except json.JSONDecodeError as e:
        # 理论上前端 C++ 已保证 stdout 是合法 JSON，这里只是兜底防御
        data = {"ok": False, "error": f"Invalid JSON from C++ engine: {e}", "raw_stdout": stdout_text}

    # 把 C++ 侧 stderr 的调试日志透传给前端，便于排错（不打断正常流程）
    if proc.stderr.strip():
        data["stderr_log"] = proc.stderr.strip()

    return data


class MiniGitHandler(BaseHTTPRequestHandler):
    """
    HTTP 请求处理器：负责把请求路由到「静态文件」或「API」，并把结果写成 JSON。

    继承 BaseHTTPRequestHandler：每来一个请求，框架就 new 一个本类实例，
    然后按 HTTP 方法分发到 do_GET / do_POST / do_DELETE。
    同一个实例只服务一个请求，所以实例属性可以放心用。
    """

    # ---------------------------------------------------------------
    # 通用响应工具
    # ---------------------------------------------------------------

    def _send_json(self, obj, code=200):
        """把 dict 序列化成 JSON 响应（带正确的 Content-Type / Content-Length）。"""
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")  # ensure_ascii=False 让中文可读
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _send_file(self, file_path, content_type):
        """把磁盘上的静态文件（html/css/js）按二进制原样返回给浏览器。"""
        if not os.path.exists(file_path):
            self.send_error(404)
            return
        with open(file_path, "rb") as f:
            data = f.read()
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    # ---------------------------------------------------------------
    # GET：读操作（静态页面 / 文件列表 / 文件内容）
    # ---------------------------------------------------------------

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)

        # --- 静态资源：前端三件套 ---
        if parsed.path == "/" or parsed.path == "/index.html":
            return self._send_file(os.path.join(WEB_DIR, "index.html"), "text/html; charset=utf-8")
        if parsed.path == "/style.css":
            return self._send_file(os.path.join(WEB_DIR, "style.css"), "text/css; charset=utf-8")
        if parsed.path == "/app.js":
            return self._send_file(os.path.join(WEB_DIR, "app.js"), "application/javascript; charset=utf-8")

        # --- API：列出工作区所有文件（递归，跳过 .minigit 元数据目录）---
        if parsed.path == "/api/files":
            ensure_demo_repo()
            files = []
            for root, dirs, filenames in os.walk(DEFAULT_REPO):
                # 原地过滤：让 os.walk 不要继续下探 .minigit 目录
                dirs[:] = [d for d in dirs if d != ".minigit"]
                for fn in filenames:
                    full = os.path.join(root, fn)
                    rel = os.path.relpath(full, DEFAULT_REPO).replace("\\", "/")
                    files.append(rel)
            files.sort()
            return self._send_json({"ok": True, "files": files})

        # --- API：读取单个文件内容（?path=xxx）---
        if parsed.path == "/api/file":
            qs = urllib.parse.parse_qs(parsed.query)
            rel = qs.get("path", [""])[0]
            try:
                full = safe_repo_file_path(rel)
                if not os.path.exists(full):
                    return self._send_json({"ok": False, "error": "File does not exist"})
                with open(full, "r", encoding="utf-8", errors="replace") as f:
                    content = f.read()
                return self._send_json({"ok": True, "path": rel, "content": content})
            except Exception as e:
                # 路径非法 / 越界 / 读失败 => 400 + 错误信息
                return self._send_json({"ok": False, "error": str(e)}, 400)

        self.send_error(404)

    # ---------------------------------------------------------------
    # POST：写操作（保存文件 / 执行 git 命令）
    # ---------------------------------------------------------------

    def do_POST(self):
        parsed = urllib.parse.urlparse(self.path)

        # 读请求体并解析成 JSON（长度不足 1 时给个空对象兜底）
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8") if length > 0 else "{}"
        try:
            payload = json.loads(raw)
        except json.JSONDecodeError:
            return self._send_json({"ok": False, "error": "Invalid JSON body"}, 400)

        # --- API：保存 / 新建文件（网页编辑器的「保存」按钮走这里）---
        if parsed.path == "/api/file":
            try:
                full = safe_repo_file_path(payload.get("path", ""))
                os.makedirs(os.path.dirname(full), exist_ok=True)  # 自动建父目录
                # newline="\n" 统一换行为 LF，避免 Windows 下写成 \r\n 影响行级 diff
                with open(full, "w", encoding="utf-8", newline="\n") as f:
                    f.write(payload.get("content", ""))
                return self._send_json({"ok": True})
            except Exception as e:
                return self._send_json({"ok": False, "error": str(e)}, 400)

        # --- API：执行任意 MiniGit 命令（前端所有按钮最终都汇聚到这里）---
        if parsed.path == "/api/git":
            ensure_demo_repo()
            args = payload.get("args", [])
            if not isinstance(args, list) or not args:
                return self._send_json({"ok": False, "error": "args list required"}, 400)
            res = run_minigit([str(a) for a in args])
            return self._send_json(res)

        self.send_error(404)

    # ---------------------------------------------------------------
    # DELETE：删除工作区文件
    # ---------------------------------------------------------------

    def do_DELETE(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path == "/api/file":
            qs = urllib.parse.parse_qs(parsed.query)
            rel = qs.get("path", [""])[0]
            try:
                full = safe_repo_file_path(rel)
                if os.path.exists(full):
                    os.remove(full)
                return self._send_json({"ok": True})
            except Exception as e:
                return self._send_json({"ok": False, "error": str(e)}, 400)
        self.send_error(404)


if __name__ == "__main__":
    # 启动入口：默认端口 8765，也可 `python server.py <port>` 指定
    ensure_demo_repo()
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    # 绑定 127.0.0.1：只监听本机回环，不暴露到局域网 / 公网
    server = HTTPServer(("127.0.0.1", port), MiniGitHandler)
    print(f"[MiniGit Bridge] Serving Web UI at http://127.0.0.1:{port}")
    print(f"[MiniGit Bridge] Workspace directory: {DEFAULT_REPO}")
    server.serve_forever()
