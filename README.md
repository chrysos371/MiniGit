# MiniGit — 基于内容寻址与有向无环图的轻量级版本控制系统

本项目为《数据结构课程设计》基础骨架工程，采用 **C++ 纯手写核心引擎 + Python 零依赖本地桥接 + Web 可视化沙盒** 三层架构。

## 1. 目录结构与 3 人分工映射

```text
MiniGit/
├── build.bat                 # 一键编译脚本（生成 minigit.exe）
├── core/                     # 纯 C/C++ 核心引擎（除 std::queue 外全部数据结构手写）
│   ├── common.h / common.cpp # 公共基础：手写动态串/顺序表、128位 FNV-1a 哈希、文件 I/O、JSON 转义
│   ├── hash_table.h / .cpp   # 【组员 A】手写链地址法哈希表（严蔚敏第 9 章）
│   ├── merkle_tree.h / .cpp  # 【组员 A】手写孩子-兄弟 Merkle 目录树与 Blob/Tree 对象持久化（第 6 章）
│   ├── repo_store.h / .cpp   # 【组员 A】仓库 init / index 暂存 / status / add / checkout 还原
│   ├── commit_dag.h / .cpp   # 【组员 B】手写邻接表 Commit DAG、拓扑排序与启发式泳道排版（第 7 章）
│   ├── diff_merge.h / .cpp   # 【组员 B】行级哈希 LCS Diff、DAG Merge Base 与三方合并（第 4/7 章）
│   └── main.cpp              # 统一命令行与 --json 输出入口（保证 stdout 仅输出合法 JSON）
├── bridge/
│   └── server.py             # 【组员 C】Python 标准库本地 HTTP 服务（免安装第三方依赖）
└── web/                      # 【组员 C】浏览器交互前端（文件编辑、红绿 Diff、冲突消解、SVG DAG 泳道图）
    ├── index.html
    ├── style.css
    └── app.js
```

## 2. 快速编译与启动

### 编译 C++ 内核
在项目根目录运行：
```bat
build.bat
```
将编译生成 `core/minigit.exe`（或根目录 `minigit.exe`）。

### 启动可视化沙盒
```bat
python bridge/server.py
```
然后浏览器打开 `http://127.0.0.1:8765` 即可使用（默认使用 `./demo_repo` 作为演示工作区）。

## 3. 命令行直接测试（C++ 单元测试方式）

进入测试目录（例如 `demo_repo`）后，可直接命令行调用 `minigit.exe`：
```bat
..\minigit.exe init --json
..\minigit.exe add . --json
..\minigit.exe commit -m "init project" --json
..\minigit.exe branch dev --json
..\minigit.exe checkout dev --json
..\minigit.exe merge main --json
..\minigit.exe inspect --json
```

## 4. 开发约定
- **文件命名**：工作区文件与相对路径仅支持纯 ASCII 字符，禁止空格与制表符 `\t`。
- **stdout 纯净**：`--json` 模式下 `stdout` 仅输出单条合法 JSON，调试日志一律走 `stderr`。
- **模板规范**：`core/` 下禁止使用 `std::vector`、`std::map`、`std::set`、`std::unordered_map`、`std::string`，仅图遍历允许使用 `std::queue`。
