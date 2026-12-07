/**
 * MiniGit 前端交互层（浏览器端逻辑）
 * ===================================
 *
 * 这个文件负责把后端返回的 JSON 渲染成界面，并把用户的点击翻译成对后端的调用。
 * 它【不实现任何版本控制算法】——所有 git 逻辑都在 C++ 内核里，这里只是「调用 + 渲染」。
 *
 * 与后端的唯一交互方式：
 *   - 所有 git 命令都走 `apiGit(["command", ...args])` → POST /api/git；
 *   - 文件的读/写/删走 /api/file（GET/POST/DELETE）。
 *
 * 页面布局（对应 index.html 的三栏 + 底部面板）：
 *   左：文件列表 + 代码编辑器（可切换「编辑 / Diff」两个标签页）
 *   右：SVG Commit DAG 泳道图（点击节点可查看该提交的文件树）
 *   底：数据结构去重透视面板（逻辑文件数 / 唯一 Blob / 去重率 / 哈希桶冲突）
 *
 * 全局状态 `state` 只缓存「当前选中文件」和「最新一次 inspect 结果」，
 * 每次操作后统一调 refreshAll() 从后端重新拉取，保证界面与磁盘一致。
 */

// 泳道配色：一条分支一种颜色，最多 6 条，超出则循环取模复用
const LANE_COLORS = ["#58a6ff", "#3fb950", "#d29922", "#f778ba", "#a371f7", "#ff7b72"];

// 全局 UI 状态（前端自己的缓存，非持久化）
let state = {
  files: [],           // 工作区文件相对路径列表
  currentFile: "",     // 当前在编辑器里打开的文件
  inspect: null,       // 最近一次 inspect 的完整返回（含 head/stats/dag/status）
  selectedCommit: "",  // 用户在 DAG 上点选的提交 id
  lastConflicts: []    // 最近一次合并的冲突列表（预留，实际由 renderConflicts 直接渲染）
};

/**
 * 在右上角弹出短暂提示条（3.2 秒后自动消失）。
 * @param {string}  msg     提示文本
 * @param {boolean} isError true 时用红色错误样式，false 用普通样式
 */
function showToast(msg, isError = false) {
  const el = document.getElementById("toast");
  el.textContent = msg;
  el.className = isError ? "toast error" : "toast";
  clearTimeout(el._timer);                                    // 重置上一次的隐藏计时器
  el._timer = setTimeout(() => el.classList.add("hidden"), 3200);
}

/**
 * 调用后端的唯一 git 通道：POST /api/git，body 为 { args: [...] }。
 * 后端会把 args 转成 minigit.exe 的命令行，再把 stdout JSON 原样返回。
 * @param {string[]} args 例如 ["commit", "-m", "v1"]
 * @returns {Promise<object>} 后端返回的 JSON 对象
 */
async function apiGit(args) {
  const res = await fetch("/api/git", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ args })
  });
  return res.json();
}

/**
 * 全量刷新：重新拉文件列表 + inspect，重绘所有面板。
 * 这是所有按钮操作后统一调用的「收尾动作」，保证界面 = 磁盘真实状态。
 */
async function refreshAll() {
  // Promise.all 并发请求文件列表和仓库状态（两个互不依赖，可并行）
  const [filesRes, inspectRes] = await Promise.all([
    fetch("/api/files").then(r => r.json()),
    apiGit(["inspect"])
  ]);

  state.files = filesRes.files || [];
  if (inspectRes.ok) {
    // 仓库已初始化：正常渲染
    state.inspect = inspectRes;
    renderHeaderAndStats(inspectRes);
    renderDAG(inspectRes.dag || [], inspectRes.head);
    renderFileList(state.files, inspectRes.status || []);
    // 首次加载时，自动选中 HEAD 指向的提交展示其文件树
    if (!state.selectedCommit && inspectRes.head.commit) {
      loadCommitTree(inspectRes.head.commit);
    }
  } else {
    // 仓库未初始化：显示引导文案，清空 DAG
    document.getElementById("headBadge").textContent = "HEAD: 未初始化 (点击 Init)";
    renderFileList(state.files, []);
    renderDAG([], null);
  }

  // 若当前有打开的文件，刷新后重新载入其最新内容
  if (state.currentFile) {
    await openFile(state.currentFile);
  }
}

/**
 * 渲染顶部 HEAD 徽章、分支下拉框、底部去重统计面板。
 * @param {object} data inspect 的完整返回
 */
function renderHeaderAndStats(data) {
  const h = data.head;
  // HEAD 徽章：区分「正常分支」和「游离 HEAD」，并标注是否处于合并冲突中
  const label = h.is_branch
    ? `HEAD -> ${h.branch} (${h.commit ? h.commit.slice(0, 8) : "空分支"})`
    : `HEAD (游离: ${h.commit ? h.commit.slice(0, 8) : "空"})`;
  document.getElementById("headBadge").textContent = label + (h.merging ? " [合并冲突中]" : "");

  // 重建分支下拉框，并尽量保留用户当前选择
  const sel = document.getElementById("branchSelect");
  const prevVal = sel.value;
  sel.innerHTML = "";
  (data.branches || []).forEach(b => {
    const opt = document.createElement("option");
    opt.value = b.name;
    opt.textContent = b.name;
    sel.appendChild(opt);
  });
  if (prevVal) sel.value = prevVal;

  // 底部数据结构透视面板：逻辑文件数 / 唯一 Blob / 去重率 / 哈希桶与冲突
  const s = data.stats;
  document.getElementById("statLogical").textContent = s.total_logical_files;
  document.getElementById("statBlobs").textContent = s.unique_blobs_stored;
  document.getElementById("statDedup").textContent = `${s.dedup_saved_percent}%`;
  document.getElementById("statHash").textContent = `${s.hash_buckets} / ${s.hash_collisions}`;

  // 不在合并冲突中时，隐藏冲突消解面板
  if (!h.merging) {
    document.getElementById("conflictPanel").classList.add("hidden");
  }
}

/**
 * 渲染左侧文件列表，并给每个文件挂上状态药丸（modified / staged / deleted ...）。
 * @param {string[]} files      工作区实际存在的文件路径
 * @param {object[]} statusList inspect 返回的 status 数组 [{path, state}]
 */
function renderFileList(files, statusList) {
  const ul = document.getElementById("fileList");
  ul.innerHTML = "";
  // 把 status 数组按 path 聚合：一个文件可能有多个状态（如 staged_mod + modified）
  const statusMap = {};
  statusList.forEach(item => {
    if (!statusMap[item.path]) statusMap[item.path] = [];
    statusMap[item.path].push(item.state);
  });

  // 合并「工作区文件」和「有状态的文件」去重排序，保证被删除但已暂存的文件也显示
  const allPaths = Array.from(new Set([...files, ...Object.keys(statusMap)])).sort();
  allPaths.forEach(p => {
    const li = document.createElement("li");
    if (p === state.currentFile) li.classList.add("active");

    const nameSpan = document.createElement("span");
    nameSpan.textContent = p;
    li.appendChild(nameSpan);

    // 状态药丸：st-xxx 是 style.css 里预定义的 class（不同状态不同颜色）
    const pills = document.createElement("span");
    (statusMap[p] || []).forEach(st => {
      const tag = document.createElement("span");
      tag.className = `status-pill st-${st}`;
      tag.textContent = st;
      pills.appendChild(tag);
    });
    li.appendChild(pills);

    li.onclick = () => openFile(p);  // 点击文件名在右侧编辑器打开
    ul.appendChild(li);
  });
}

/**
 * 在右侧编辑器打开指定文件。
 * @param {string} relPath 文件相对路径
 */
async function openFile(relPath) {
  state.currentFile = relPath;
  document.getElementById("curFileLabel").textContent = relPath;
  const res = await fetch(`/api/file?path=${encodeURIComponent(relPath)}`).then(r => r.json());
  if (res.ok) {
    document.getElementById("codeEditor").value = res.content;
  } else {
    // 文件已被从工作区删除，但可能仍被 index/HEAD 跟踪：提示可暂存删除
    document.getElementById("codeEditor").value = "(该文件已在工作区被删除，可点击 add 暂存删除操作)";
  }
  // 若当前在 Diff 标签页，同步刷新 diff 视图
  if (!document.getElementById("tabDiff").classList.contains("hidden")) {
    await refreshDiff();
  }
}

/**
 * 刷新 Diff 标签页：调 minigit diff（HEAD vs 工作区），渲染红绿行级差异。
 */
async function refreshDiff() {
  if (!state.currentFile) return;
  const res = await apiGit(["diff", state.currentFile]);
  const box = document.getElementById("diffViewer");
  box.innerHTML = "";
  if (!res.ok) {
    box.textContent = res.error;
    return;
  }
  (res.hunks || []).forEach(h => {
    const row = document.createElement("div");
    row.className = `diff-line ${h.type}`;   // type: add / del / keep，对应红/绿/灰
    const ln = document.createElement("span");
    ln.className = "diff-ln";
    // 行号前缀：del 用 -，add 用 +，keep 用普通行号
    ln.textContent = h.type === "del" ? `-${h.oldLine}` : (h.type === "add" ? `+${h.newLine}` : `${h.newLine}`);
    const txt = document.createElement("span");
    txt.textContent = h.text;
    row.appendChild(ln);
    row.appendChild(txt);
    box.appendChild(row);
  });
}

/**
 * 渲染右侧 Commit DAG 泳道图（本项目「地铁线」可视化的核心）。
 *
 * 后端已经算好每个提交的 {row, lane}：
 *   - row  = 拓扑排序后的纵向位置（子提交在上、父提交在下）
 *   - lane = 启发式泳道列号（主分支一条直线，分叉开新列）
 * 前端只负责把 (lane, row) 映射成 SVG 坐标，画圆点 + 连贝塞尔曲线。
 *
 * @param {object[]} dag  inspect 返回的 dag 数组
 * @param {object}   head 当前 HEAD 信息（用于给 HEAD 提交画白色描边）
 */
function renderDAG(dag, head) {
  const svg = document.getElementById("dagSvg");
  document.getElementById("dagMeta").textContent = `${dag.length} commits`;
  svg.innerHTML = "";
  if (!dag.length) return;

  // 布局参数：每行 54px，每泳道 34px 宽
  const rowH = 54;
  const laneW = 34;
  const padX = 36;   // 左侧留白
  const padY = 30;   // 顶部留白
  const posMap = {};

  // 1. 先算每个提交的坐标：x 由 lane 决定，y 由 row（即数组下标）决定
  dag.forEach((c, idx) => {
    posMap[c.id] = { x: padX + c.lane * laneW, y: padY + idx * rowH, c };
  });

  // 2. 根据最大泳道号计算 SVG 画布尺寸，并设置 viewBox 以支持缩放
  const maxLane = Math.max(...dag.map(c => c.lane), 1);
  const svgW = Math.max(460, padX + (maxLane + 2) * laneW + 260);
  const svgH = Math.max(260, padY + dag.length * rowH + 20);
  svg.setAttribute("viewBox", `0 0 ${svgW} ${svgH}`);
  svg.style.height = `${svgH}px`;

  // 3. 先画连线（必须在节点之前，否则连线会压在圆点上）
  //    用三次贝塞尔曲线连接 child -> parent，中间控制点取两者 y 的中点，
  //    让分叉/汇合呈现出平滑的「S 形」曲线。
  dag.forEach(c => {
    const p1 = posMap[c.id];
    (c.parents || []).forEach((pid, pIdx) => {
      const p2 = posMap[pid];
      if (!p2) return;
      const path = document.createElementNS("http://www.w3.org/2000/svg", "path");
      const midY = (p1.y + p2.y) / 2;
      // M 起点  C(控制点1 控制点2 终点)：控制点 x 分别取两端 x，形成竖直切线进入/离开
      const d = `M ${p1.x} ${p1.y} C ${p1.x} ${midY}, ${p2.x} ${midY}, ${p2.x} ${p2.y}`;
      path.setAttribute("d", d);
      path.setAttribute("fill", "none");
      // 连线颜色：第一个父用本节点泳道色（主线），第二个父用目标泳道色（汇合线）
      path.setAttribute("stroke", LANE_COLORS[(pIdx === 0 ? c.lane : p2.c.lane) % LANE_COLORS.length]);
      path.setAttribute("stroke-width", "2.5");
      svg.appendChild(path);
    });
  });

  // 4. 再画节点（圆点）和右侧的文字说明（短 hash + [分支名] + 提交说明）
  const textStartX = padX + (maxLane + 1) * laneW + 18;  // 文字统一从最右泳道右侧起排
  dag.forEach(c => {
    const pos = posMap[c.id];
    const color = LANE_COLORS[c.lane % LANE_COLORS.length];
    const g = document.createElementNS("http://www.w3.org/2000/svg", "g");
    g.style.cursor = "pointer";
    g.onclick = () => loadCommitTree(c.id);   // 点节点 => 下方显示该提交文件树

    // 圆点：HEAD 提交画白色描边加粗，选中的提交半径放大
    const circle = document.createElementNS("http://www.w3.org/2000/svg", "circle");
    circle.setAttribute("cx", pos.x);
    circle.setAttribute("cy", pos.y);
    circle.setAttribute("r", state.selectedCommit === c.id ? "9" : "7");
    circle.setAttribute("fill", color);
    circle.setAttribute("stroke", head && head.commit === c.id ? "#ffffff" : "#0c1015");
    circle.setAttribute("stroke-width", head && head.commit === c.id ? "3" : "2");
    g.appendChild(circle);

    // 文字标签：`<7位短hash>  [分支名...] <提交说明>`
    const text = document.createElementNS("http://www.w3.org/2000/svg", "text");
    text.setAttribute("x", textStartX);
    text.setAttribute("y", pos.y + 4);
    text.setAttribute("fill", "#e6edf3");
    text.setAttribute("font-size", "12");
    text.setAttribute("font-family", "Consolas, monospace");
    const brTags = (c.branches || []).map(b => `[${b}]`).join(" ");
    text.textContent = `${c.id.slice(0, 7)}  ${brTags ? brTags + " " : ""}${c.msg}`;
    g.appendChild(text);

    svg.appendChild(g);
  });
}

/**
 * 点选某个提交后，展示该提交快照里的文件树（左下角面板）。
 * @param {string} commitId 提交 id（32 位十六进制）
 */
async function loadCommitTree(commitId) {
  state.selectedCommit = commitId;
  document.getElementById("selectedCommitLabel").textContent = commitId.slice(0, 8);
  document.getElementById("btnCheckoutSelected").classList.remove("hidden");  // 显示「切换到该提交」按钮

  const res = await apiGit(["tree", commitId]);
  const box = document.getElementById("treeEntries");
  box.innerHTML = "";
  if (!res.ok) {
    box.textContent = res.error;
    return;
  }
  (res.entries || []).forEach(e => {
    const row = document.createElement("div");
    row.className = "tree-row";
    row.innerHTML = `<span>${e.path}</span><span class="muted">${e.hash.slice(0, 12)} (${e.size} B)</span>`;
    box.appendChild(row);
  });
  // 重绘 DAG，让选中的节点高亮（半径变大）
  if (state.inspect) renderDAG(state.inspect.dag || [], state.inspect.head);
}

/**
 * 渲染合并冲突消解面板（三选一按钮）。
 * @param {object[]} conflicts 后端 merge 返回的 conflicts 数组 [{file, ours[], theirs[]}]
 */
function renderConflicts(conflicts) {
  const panel = document.getElementById("conflictPanel");
  const list = document.getElementById("conflictList");
  list.innerHTML = "";
  if (!conflicts || !conflicts.length) {
    panel.classList.add("hidden");
    return;
  }
  panel.classList.remove("hidden");

  conflicts.forEach(c => {
    const card = document.createElement("div");
    card.className = "conflict-card";
    card.innerHTML = `<div><strong>${c.file}</strong></div>`;

    // 左右两栏对比 Ours（当前分支）与 Theirs（被合并分支）的冲突内容
    const cols = document.createElement("div");
    cols.className = "conflict-cols";
    cols.innerHTML = `
      <div class="conflict-box"><strong>Ours (当前):</strong>\n${c.ours.join("\n")}</div>
      <div class="conflict-box"><strong>Theirs (传入):</strong>\n${c.theirs.join("\n")}</div>
    `;
    card.appendChild(cols);

    // 三个解决按钮：保留 Ours / 采用 Theirs / 双方都保留
    const btns = document.createElement("div");
    btns.style.display = "flex";
    btns.style.gap = "6px";
    [
      ["保留 Ours", c.ours.join("\n") + "\n"],
      ["采用 Theirs", c.theirs.join("\n") + "\n"],
      ["双方都保留", [...c.ours, ...c.theirs].join("\n") + "\n"]
    ].forEach(([label, resolved]) => {
      const b = document.createElement("button");
      b.className = "btn-xs";
      b.textContent = label;
      b.onclick = async () => {
        // 解决流程：读文件 -> 用正则把「<<<<<<< ... >>>>>>> ...」冲突段替换成所选版本
        //  -> 写回文件 -> add 暂存 -> 刷新
        const fRes = await fetch(`/api/file?path=${encodeURIComponent(c.file)}`).then(r => r.json());
        if (fRes.ok) {
          // 正则说明：
          //   <<<<<<< [^\\n]*\\n  匹配冲突开始标记（ours 分支名，C++ 内核写的是当前分支名）
          //   [\\s\\S]*?            非贪婪匹配到第一个结束标记（[\\s\\S] 可跨行）
          //   >>>>>>> [^\\n]*\\n?   匹配结束标记（theirs 分支名）
          const updated = fRes.content.replace(/<<<<<<< [^\n]*\n[\s\S]*?>>>>>>> [^\n]*\n?/, resolved);
          await fetch("/api/file", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ path: c.file, content: updated })
          });
          await apiGit(["add", c.file]);
          showToast(`已写入解决结果并暂存: ${c.file}`);
          await refreshAll();
        }
      };
      btns.appendChild(b);
    });
    card.appendChild(btns);
    list.appendChild(card);
  });
}

// ======================================================================
// 按钮事件绑定：每个按钮都是「调 apiGit / fetch -> 弹提示 -> refreshAll」
// ======================================================================

// 初始化空仓库
document.getElementById("btnInit").onclick = async () => {
  const r = await apiGit(["init"]);
  showToast(r.ok ? "仓库初始化完成" : r.error, !r.ok);
  await refreshAll();
};

// 暂存所有改动（add .）
document.getElementById("btnAddAll").onclick = async () => {
  const r = await apiGit(["add", "."]);
  showToast(r.ok ? `暂存成功 (新增/修改 ${r.added_files}, 删除 ${r.removed_files}, 去重命中 ${r.dedup_hits})` : r.error, !r.ok);
  await refreshAll();
};

// 提交（commit -m）
document.getElementById("btnCommit").onclick = async () => {
  const msg = document.getElementById("commitMsg").value.trim();
  if (!msg) return showToast("请输入 Commit 说明", true);
  const r = await apiGit(["commit", "-m", msg]);
  showToast(r.ok ? `提交成功: ${r.commit_id.slice(0, 8)}` : r.error, !r.ok);
  if (r.ok) document.getElementById("commitMsg").value = "";
  await refreshAll();
};

// 新建分支（branch <name>）
document.getElementById("btnNewBranch").onclick = async () => {
  const name = document.getElementById("newBranchName").value.trim();
  if (!name) return showToast("请输入新分支名", true);
  const r = await apiGit(["branch", name]);
  showToast(r.ok ? `已创建分支: ${name}` : r.error, !r.ok);
  if (r.ok) document.getElementById("newBranchName").value = "";
  await refreshAll();
};

// 切换分支（checkout <分支>）
document.getElementById("btnCheckout").onclick = async () => {
  const target = document.getElementById("branchSelect").value;
  if (!target) return;
  const r = await apiGit(["checkout", target]);
  showToast(r.ok ? `已切换至 ${target}` : r.error, !r.ok);
  await refreshAll();
};

// 切换到在 DAG 上点选的提交（游离 HEAD）
document.getElementById("btnCheckoutSelected").onclick = async () => {
  if (!state.selectedCommit) return;
  const r = await apiGit(["checkout", state.selectedCommit]);
  showToast(r.ok ? `已切换至提交 ${state.selectedCommit.slice(0, 8)}` : r.error, !r.ok);
  await refreshAll();
};

// 合并分支（merge <分支>），若产生冲突则渲染冲突消解面板
document.getElementById("btnMerge").onclick = async () => {
  const target = document.getElementById("branchSelect").value;
  if (!target) return;
  const r = await apiGit(["merge", target]);
  if (!r.ok) return showToast(r.error, true);
  if (r.mode === "conflict") {
    showToast(`合并存在冲突，Base=${r.base_id.slice(0, 8)}，请在下方消解！`, true);
    renderConflicts(r.conflicts);
  } else {
    showToast(`合并完成 (${r.mode}, Base=${r.base_id.slice(0, 8)})`);
  }
  await refreshAll();
};

// 完成冲突合并（merge --continue），生成双父节点合并提交
document.getElementById("btnContinueMerge").onclick = async () => {
  const r = await apiGit(["merge", "--continue", "-m", "Merge conflict resolved"]);
  showToast(r.ok ? `合并提交已生成: ${r.merge_commit_id.slice(0, 8)}` : r.error, !r.ok);
  if (r.ok) document.getElementById("conflictPanel").classList.add("hidden");
  await refreshAll();
};

// 保存编辑器当前文件内容
document.getElementById("btnSaveFile").onclick = async () => {
  if (!state.currentFile) return;
  const content = document.getElementById("codeEditor").value;
  const r = await fetch("/api/file", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ path: state.currentFile, content })
  }).then(res => res.json());
  showToast(r.ok ? `已保存 ${state.currentFile}` : r.error, !r.ok);
  await refreshAll();
};

// 暂存单个文件（add <file>）
document.getElementById("btnStageFile").onclick = async () => {
  if (!state.currentFile) return;
  const r = await apiGit(["add", state.currentFile]);
  showToast(r.ok ? `已暂存 ${state.currentFile}` : r.error, !r.ok);
  await refreshAll();
};

// 从工作区删除当前文件（delete /api/file）
document.getElementById("btnDeleteFile").onclick = async () => {
  if (!state.currentFile) return;
  const r = await fetch(`/api/file?path=${encodeURIComponent(state.currentFile)}`, { method: "DELETE" }).then(res => res.json());
  showToast(r.ok ? `已从工作区删除 ${state.currentFile}` : r.error, !r.ok);
  await refreshAll();
};

// 新建文件（弹窗输入相对路径）
document.getElementById("btnNewFile").onclick = async () => {
  const name = prompt("请输入新文件路径 (纯 ASCII 无空格，如 src/util.h):");
  if (!name) return;
  const r = await fetch("/api/file", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ path: name.trim(), content: "// new file\n" })
  }).then(res => res.json());
  showToast(r.ok ? `已创建 ${name}` : r.error, !r.ok);
  if (r.ok) state.currentFile = name.trim();
  await refreshAll();
};

// 手动刷新按钮
document.getElementById("btnRefresh").onclick = refreshAll;

// 顶部标签页切换：编辑 / Diff
document.querySelectorAll(".tab").forEach(btn => {
  btn.onclick = async () => {
    document.querySelectorAll(".tab").forEach(t => t.classList.remove("active"));
    btn.classList.add("active");
    const target = btn.dataset.tab;
    document.getElementById("tabEditor").classList.toggle("hidden", target !== "editor");
    document.getElementById("tabDiff").classList.toggle("hidden", target !== "diff");
    if (target === "diff") await refreshDiff();
  };
});

// 页面加载完成即做一次全量刷新（渲染初始状态）
refreshAll();
