"""
端到端 CLI 验证脚本：验证 minigit.exe 的所有核心命令与 JSON 输出纯净度。
运行前请先编译生成根目录 minigit.exe（运行 build.bat）。
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.abspath(__file__))
EXE = os.path.join(ROOT, "minigit.exe")
TEST_REPO = os.path.join(ROOT, "_test_repo_tmp")


def run_git(*args, repo=None):
    repo = repo or TEST_REPO
    proc = subprocess.run([EXE, *args, "--repo", repo, "--json"], capture_output=True, text=True)
    if proc.returncode != 0 and not proc.stdout.strip():
        raise RuntimeError(f"Command failed {args}: stderr={proc.stderr}")
    data = json.loads(proc.stdout.strip())
    return data


def fresh_repo():
    """创建并初始化一个独立的临时仓库，供 merge 各分支场景测试使用"""
    d = tempfile.mkdtemp(prefix="minigit_merge_test_")
    run_git("init", repo=d)
    return d


def _write(repo, relpath, content):
    with open(os.path.join(repo, relpath), "w") as f:
        f.write(content)


def test_merge_fast_forward():
    d = fresh_repo()
    _write(d, "a.txt", "hello\n")
    run_git("add", ".", repo=d)
    c1 = run_git("commit", "-m", "c1", repo=d)
    run_git("branch", "feature", repo=d)
    run_git("checkout", "feature", repo=d)
    _write(d, "a.txt", "hello feature\n")
    run_git("add", ".", repo=d)
    c2 = run_git("commit", "-m", "c2", repo=d)
    run_git("checkout", "main", repo=d)
    r = run_git("merge", "feature", repo=d)
    assert r["ok"] and r["mode"] == "fast-forward", r
    assert r["base_id"] == c1["commit_id"], (r["base_id"], c1["commit_id"])
    ins = run_git("inspect", repo=d)
    assert ins["head"]["commit"] == c2["commit_id"], (ins["head"]["commit"], c2["commit_id"])
    print("[PASS] merge fast-forward")
    shutil.rmtree(d)


def test_merge_up_to_date():
    d = fresh_repo()
    _write(d, "a.txt", "hello\n")
    run_git("add", ".", repo=d)
    c1 = run_git("commit", "-m", "c1", repo=d)
    run_git("branch", "feature", repo=d)          # feature 停留在 c1
    _write(d, "a.txt", "hello main\n")
    run_git("add", ".", repo=d)
    run_git("commit", "-m", "c2", repo=d)          # main 领先于 feature
    r = run_git("merge", "feature", repo=d)        # theirs == c1 == base
    assert r["ok"] and r["mode"] == "up-to-date", r
    assert r["base_id"] == c1["commit_id"], (r["base_id"], c1["commit_id"])
    print("[PASS] merge up-to-date")
    shutil.rmtree(d)


def test_merge_file_level_auto():
    d = fresh_repo()
    _write(d, "a.txt", "aaa\n")
    _write(d, "b.txt", "bbb\n")
    _write(d, "c.txt", "ccc\n")
    run_git("add", ".", repo=d)
    run_git("commit", "-m", "c1", repo=d)
    run_git("branch", "feature", repo=d)
    run_git("checkout", "feature", repo=d)
    _write(d, "a.txt", "aaa-feature\n")            # theirs 改 a
    os.remove(os.path.join(d, "c.txt"))            # theirs 删 c
    run_git("add", ".", repo=d)
    run_git("commit", "-m", "c2", repo=d)
    run_git("checkout", "main", repo=d)
    _write(d, "b.txt", "bbb-main\n")               # ours 改 b
    run_git("add", ".", repo=d)
    run_git("commit", "-m", "c3", repo=d)
    r = run_git("merge", "feature", repo=d)
    assert r["ok"] and r["mode"] == "merged", r
    assert r["conflicts"] == [], r
    with open(os.path.join(d, "a.txt")) as f:
        assert f.read() == "aaa-feature\n"
    with open(os.path.join(d, "b.txt")) as f:
        assert f.read() == "bbb-main\n"
    assert not os.path.exists(os.path.join(d, "c.txt"))
    print("[PASS] merge file-level auto (one-side modify + delete)")
    shutil.rmtree(d)


def test_merge_line_level_auto():
    d = fresh_repo()
    _write(d, "app.txt", "line1\nline2\nline3\nline4\n")
    run_git("add", ".", repo=d)
    run_git("commit", "-m", "c1", repo=d)
    run_git("branch", "feature", repo=d)
    run_git("checkout", "feature", repo=d)
    _write(d, "app.txt", "line1_feature\nline2\nline3\nline4\n")
    run_git("add", ".", repo=d)
    run_git("commit", "-m", "c2", repo=d)
    run_git("checkout", "main", repo=d)
    _write(d, "app.txt", "line1\nline2\nline3\nline4_main\n")
    run_git("add", ".", repo=d)
    run_git("commit", "-m", "c3", repo=d)
    r = run_git("merge", "feature", repo=d)
    assert r["ok"] and r["mode"] == "merged", r
    assert r["conflicts"] == [], r
    with open(os.path.join(d, "app.txt")) as f:
        assert f.read() == "line1_feature\nline2\nline3\nline4_main\n", repr(f.read())
    print("[PASS] merge line-level auto (both modify different lines)")
    shutil.rmtree(d)


def main():
    if not os.path.exists(EXE):
        print(f"[SKIP] {EXE} 不存在，请先运行 build.bat 编译")
        sys.exit(1)

    if os.path.exists(TEST_REPO):
        shutil.rmtree(TEST_REPO)
    os.makedirs(TEST_REPO, exist_ok=True)

    # 1. Init & Commit v1
    assert run_git("init")["ok"]
    with open(os.path.join(TEST_REPO, "app.txt"), "w") as f:
        f.write("line1\nline2\nline3\n")
    with open(os.path.join(TEST_REPO, "same.txt"), "w") as f:
        f.write("constant content\n")
    assert run_git("add", ".")["ok"]
    c1 = run_git("commit", "-m", "v1 init")
    assert c1["ok"], c1

    # 2. Branch dev & modify line2
    assert run_git("branch", "dev")["ok"]
    assert run_git("checkout", "dev")["ok"]
    with open(os.path.join(TEST_REPO, "app.txt"), "w") as f:
        f.write("line1\nline2_from_dev\nline3\n")
    assert run_git("add", ".")["ok"]
    c_dev = run_git("commit", "-m", "dev change")
    assert c_dev["ok"], c_dev

    # 3. Checkout main & modify line2 differently -> trigger conflict
    assert run_git("checkout", "main")["ok"]
    with open(os.path.join(TEST_REPO, "app.txt"), "w") as f:
        f.write("line1\nline2_from_main\nline3\n")
    assert run_git("add", ".")["ok"]
    c_main = run_git("commit", "-m", "main change")
    assert c_main["ok"], c_main

    # 4. Merge dev -> expect conflict with base_id == c1["commit_id"]
    m_res = run_git("merge", "dev")
    assert m_res["ok"] and m_res["mode"] == "conflict", m_res
    assert m_res["base_id"] == c1["commit_id"], (m_res["base_id"], c1["commit_id"])
    assert len(m_res["conflicts"]) == 1, m_res

    # 5. Resolve conflict & continue merge
    with open(os.path.join(TEST_REPO, "app.txt"), "w") as f:
        f.write("line1\nline2_from_main\nline2_from_dev\nline3\n")
    assert run_git("add", "app.txt")["ok"]
    m_cont = run_git("merge", "--continue", "-m", "merged dev")
    assert m_cont["ok"] and m_cont["mode"] == "continued", m_cont

    # 5b. Verify diff between c1 and c_dev
    diff_res = run_git("diff", "app.txt", "--c1", c1["commit_id"], "--c2", c_dev["commit_id"])
    assert diff_res["ok"]
    diff_types = [h["type"] for h in diff_res["hunks"]]
    assert "del" in diff_types and "add" in diff_types, diff_res

    # 6. Test file deletion tracking
    os.remove(os.path.join(TEST_REPO, "same.txt"))
    ins = run_git("inspect")
    assert ins["ok"]
    states = {(s["path"], s["state"]) for s in ins["status"]}
    assert ("same.txt", "deleted") in states, states

    assert run_git("add", ".")["removed_files"] == 1
    assert run_git("commit", "-m", "remove same.txt")["ok"]

    final_ins = run_git("inspect")
    assert final_ins["ok"]
    assert final_ins["stats"]["commit_count"] == 5, final_ins["stats"]
    merge_nodes = [n for n in final_ins["dag"] if n["id"] == m_cont["merge_commit_id"]]
    assert len(merge_nodes) == 1 and len(merge_nodes[0]["parents"]) == 2, merge_nodes

    # ---- 补充：merge happy-path 分支测试（fast-forward / up-to-date / 文件级自动合并 / 行级自动合并）----
    test_merge_fast_forward()
    test_merge_up_to_date()
    test_merge_file_level_auto()
    test_merge_line_level_auto()

    print("[PASS] All MiniGit core E2E tests passed!")
    print("Stats:", json.dumps(final_ins["stats"], ensure_ascii=False))

    shutil.rmtree(TEST_REPO)


if __name__ == "__main__":
    main()
