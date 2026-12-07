/**
 * MiniGit 前端交互层（浏览器端逻辑）
 * ===================================
 *
 * 这个文件负责把后端返回的 JSON 渲染成界面，并把用户的点击翻译成对后端的调用。
 * 它【不实现任何版本控制算法】——所有逻辑都在 C++ 内核里，这里只是「调用 + 渲染」。
 *
 * 与后端的唯一交互方式：
 *   - 所有 git 命令都走 `apiGit(["command", ...args])` → POST /api/git；
 *   - 文件的读/写/删走 /api/file（GET/POST/DELETE）。
 *
 * 页面布局（对应 index.html 的左右两栏）：
 *   左：文件列表 + 代码编辑器
 *   右：提交历史列表（线性）
 *
 * 全局状态 `state` 只缓存「当前选中文件」，每次操作后统一调 refreshAll() 重新拉取。
 */

// 全局 UI 状态（前端自己的缓存，非持久化）
let state = {
  files: [],           // 工作区文件相对路径列表
  currentFile: ""      // 当前在编辑器里打开的文件
};

/**
 * 在右上角弹出短暂提示条（3.2 秒后自动消失）。
 */
function showToast(msg, isError = false) {
  const el = document.getElementById("toast");
  el.textContent = msg;
  el.className = isError ? "toast error" : "toast";
  clearTimeout(el._timer);
  el._timer = setTimeout(() => el.classList.add("hidden"), 3200);
}

/**
 * 调用后端的唯一 git 通道：POST /api/git，body 为 { args: [...] }。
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
 * 全量刷新：重新拉文件列表 + 提交历史，重绘界面。
 */
async function refreshAll() {
  const [filesRes, logRes] = await Promise.all([
    fetch("/api/files").then(r => r.json()),
    apiGit(["log"])
  ]);

  state.files = filesRes.files || [];
  if (logRes.ok) {
    renderHeader(logRes);
    renderCommits(logRes.commits || [], logRes.head);
    renderFileList(state.files, logRes.status || []);
  } else {
    document.getElementById("headBadge").textContent = "HEAD: 未初始化 (点击 Init)";
    renderCommits([], null);
    renderFileList(state.files, []);
  }

  if (state.currentFile) {
    await openFile(state.currentFile);
  }
}

/**
 * 渲染顶部 HEAD 徽章与分支下拉框。
 */
function renderHeader(data) {
  const h = data.head;
  const label = h.is_branch
    ? `HEAD -> ${h.branch} (${h.commit ? h.commit.slice(0, 8) : "空分支"})`
    : `HEAD (游离: ${h.commit ? h.commit.slice(0, 8) : "空"})`;
  document.getElementById("headBadge").textContent = label;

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
}

/**
 * 渲染左侧文件列表，并给每个文件挂上状态药丸（modified / deleted / untracked）。
 */
function renderFileList(files, statusList) {
  const ul = document.getElementById("fileList");
  ul.innerHTML = "";
  const statusMap = {};
  statusList.forEach(item => {
    if (!statusMap[item.path]) statusMap[item.path] = [];
    statusMap[item.path].push(item.state);
  });

  const allPaths = Array.from(new Set([...files, ...Object.keys(statusMap)])).sort();
  allPaths.forEach(p => {
    const li = document.createElement("li");
    if (p === state.currentFile) li.classList.add("active");

    const nameSpan = document.createElement("span");
    nameSpan.textContent = p;
    li.appendChild(nameSpan);

    const pills = document.createElement("span");
    (statusMap[p] || []).forEach(st => {
      const tag = document.createElement("span");
      tag.className = `status-pill st-${st}`;
      tag.textContent = st;
      pills.appendChild(tag);
    });
    li.appendChild(pills);

    li.onclick = () => openFile(p);
    ul.appendChild(li);
  });
}

/**
 * 在编辑器打开指定文件。
 */
async function openFile(relPath) {
  state.currentFile = relPath;
  document.getElementById("curFileLabel").textContent = relPath;
  const res = await fetch(`/api/file?path=${encodeURIComponent(relPath)}`).then(r => r.json());
  if (res.ok) {
    document.getElementById("codeEditor").value = res.content;
  } else {
    document.getElementById("codeEditor").value = "(该文件已在工作区被删除)";
  }
}

/**
 * 渲染右侧提交历史列表（线性，从新到旧）。
 */
function renderCommits(commits, head) {
  const ul = document.getElementById("commitList");
  document.getElementById("commitMeta").textContent = `${commits.length} commits`;
  ul.innerHTML = "";
  commits.forEach(c => {
    const li = document.createElement("li");
    li.className = "commit-item";
    const isHead = head && head.commit === c.id;
    if (isHead) li.classList.add("head");

    const idSpan = document.createElement("span");
    idSpan.className = "commit-id";
    idSpan.textContent = c.id.slice(0, 8);
    li.appendChild(idSpan);

    const msgSpan = document.createElement("span");
    msgSpan.className = "commit-msg";
    msgSpan.textContent = c.msg;
    li.appendChild(msgSpan);

    const filesSpan = document.createElement("span");
    filesSpan.className = "muted";
    filesSpan.textContent = `${c.files} 文件`;
    li.appendChild(filesSpan);

    // 非 HEAD 提交加「回退」按钮：checkout 到该版本
    if (!isHead) {
      const btn = document.createElement("button");
      btn.className = "btn-xs";
      btn.textContent = "回退";
      btn.onclick = async () => {
        const r = await apiGit(["checkout", c.id]);
        showToast(r.ok ? `已回退到 ${c.id.slice(0, 8)}` : r.error, !r.ok);
        await refreshAll();
      };
      li.appendChild(btn);
    }

    ul.appendChild(li);
  });
}

// ======================================================================
// 按钮事件绑定：每个按钮都是「调 apiGit / fetch -> 弹提示 -> refreshAll」
// ======================================================================

document.getElementById("btnInit").onclick = async () => {
  const r = await apiGit(["init"]);
  showToast(r.ok ? "仓库初始化完成" : r.error, !r.ok);
  await refreshAll();
};

document.getElementById("btnCommit").onclick = async () => {
  const msg = document.getElementById("commitMsg").value.trim();
  if (!msg) return showToast("请输入 Commit 说明", true);
  const r = await apiGit(["commit", "-m", msg]);
  showToast(r.ok ? `提交成功: ${r.commit_id.slice(0, 8)}` : r.error, !r.ok);
  if (r.ok) document.getElementById("commitMsg").value = "";
  await refreshAll();
};

document.getElementById("btnNewBranch").onclick = async () => {
  const name = document.getElementById("newBranchName").value.trim();
  if (!name) return showToast("请输入新分支名", true);
  const r = await apiGit(["branch", name]);
  showToast(r.ok ? `已创建分支: ${name}` : r.error, !r.ok);
  if (r.ok) document.getElementById("newBranchName").value = "";
  await refreshAll();
};

document.getElementById("btnCheckout").onclick = async () => {
  const target = document.getElementById("branchSelect").value;
  if (!target) return;
  const r = await apiGit(["checkout", target]);
  showToast(r.ok ? `已切换至 ${target}` : r.error, !r.ok);
  await refreshAll();
};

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

document.getElementById("btnDeleteFile").onclick = async () => {
  if (!state.currentFile) return;
  const r = await fetch(`/api/file?path=${encodeURIComponent(state.currentFile)}`, { method: "DELETE" }).then(res => res.json());
  showToast(r.ok ? `已从工作区删除 ${state.currentFile}` : r.error, !r.ok);
  await refreshAll();
};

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

document.getElementById("btnRefresh").onclick = refreshAll;

// 页面加载完成即做一次全量刷新
refreshAll();
