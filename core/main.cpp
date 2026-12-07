/**
 * ============================================================================
 * main.cpp —— 命令行入口与 JSON 输出
 * ============================================================================
 * 职责：
 *   - 手写 argv 解析（未用 getopt），按 argv[1] 分发到各命令；
 *   - `--repo <path>` 指定仓库根目录（默认 "."）；
 *   - `--json` 模式下 stdout 只输出【单条合法 JSON】，
 *     错误也通过 print_error_json 打成 {"ok":false,"error":...}；
 *   - append_inspect_json 拼出 log 的完整 JSON（head / branches / status / commits）。
 *
 * 支持命令：init / commit / status / branch / checkout / log
 * ============================================================================
 */
#include "common.h"
#include "hash_table.h"
#include "merkle_tree.h"
#include "repo_store.h"
#include "commit_dag.h"

/**
 * @brief 向 stdout 输出标准错误 JSON（严格保证 stdout 仅含单个合法 JSON）
 */
static int print_error_json(const char* err) {
    Str out;
    str_init(&out);
    str_append(&out, "{\"ok\":false,\"error\":\"");
    json_append_escaped(&out, err ? err : "Unknown error");
    str_append(&out, "\"}\n");
    fwrite(out.data, 1, out.len, stdout);
    str_free(&out);
    return 1;
}

static const char* get_arg_after(int argc, char** argv, const char* flag) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], flag) == 0) return argv[i + 1];
    }
    return NULL;
}

static void append_inspect_json(const char* repoRoot, Str* out) {
    bool isBr = false;
    char curBranch[64], headCid[17];
    repo_get_head(repoRoot, &isBr, curBranch, headCid);

    CommitDAG dag;
    dag_init(&dag);
    dag_load(repoRoot, &dag);

    StatusItem* stItems = NULL;
    int stCnt = 0;
    repo_collect_status(repoRoot, &stItems, &stCnt);

    char buf[256];

    // 1. head 信息
    str_append(out, "{\"ok\":true,\"head\":{\"is_branch\":");
    str_append(out, isBr ? "true" : "false");
    str_append(out, ",\"branch\":\"");
    json_append_escaped(out, curBranch);
    str_append(out, "\",\"commit\":\"");
    json_append_escaped(out, headCid);
    str_append(out, "\"}");

    // 2. 分支列表
    str_append(out, ",\"branches\":[");
    bool firstBr = true;
    for (BranchRef* b = dag.branches; b; b = b->next) {
        if (!firstBr) str_append(out, ",");
        firstBr = false;
        str_append(out, "{\"name\":\"");
        json_append_escaped(out, b->name);
        str_append(out, "\",\"commit\":\"");
        json_append_escaped(out, b->commitId);
        str_append(out, "\"}");
    }
    str_append(out, "]");

    // 3. 工作区状态
    str_append(out, ",\"status\":[");
    for (int i = 0; i < stCnt; ++i) {
        if (i > 0) str_append(out, ",");
        str_append(out, "{\"path\":\"");
        json_append_escaped(out, stItems[i].path);
        str_append(out, "\",\"state\":\"");
        json_append_escaped(out, stItems[i].state);
        str_append(out, "\"}");
    }
    str_append(out, "]");

    // 4. 提交历史（线性：从 HEAD 沿 parent1 回溯）
    str_append(out, ",\"commits\":[");
    {
        const char* cur = headCid;
        bool first = true;
        int guard = 0;
        while (cur[0] != '\0' && guard++ < 10000) {
            HashEntry* e = ht_find(&dag.commitMap, cur);
            if (!e) break;
            CommitNode* c = (CommitNode*)e->payload;
            if (!first) str_append(out, ",");
            first = false;
            str_append(out, "{\"id\":\"");
            json_append_escaped(out, c->id);
            str_append(out, "\",\"msg\":\"");
            json_append_escaped(out, c->message);
            snprintf(buf, sizeof(buf), "\",\"time\":%lld,\"files\":%d}", c->timestamp, c->fileCount);
            str_append(out, buf);
            cur = c->parent1;
        }
    }
    str_append(out, "]");

    str_append(out, "}");

    free(stItems);
    dag_free(&dag);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        return print_error_json("Usage: minigit <init|commit|status|branch|checkout|log> [--repo path] [--json]");
    }

    const char* cmd = argv[1];
    const char* repoArg = get_arg_after(argc, argv, "--repo");
    const char* repoRoot = repoArg ? repoArg : ".";

    Str errMsg, out;
    str_init(&errMsg);
    str_init(&out);

    if (strcmp(cmd, "init") == 0) {
        if (!repo_init(repoRoot, &errMsg)) {
            int r = print_error_json(errMsg.data);
            str_free(&errMsg); str_free(&out);
            return r;
        }
        str_set(&out, "{\"ok\":true,\"message\":\"Initialized empty MiniGit repository\"}\n");
    } else {
        if (!repo_is_initialized(repoRoot)) {
            int r = print_error_json("Not a MiniGit repository (run init first)");
            str_free(&errMsg); str_free(&out);
            return r;
        }

        if (strcmp(cmd, "log") == 0 || strcmp(cmd, "inspect") == 0 || strcmp(cmd, "status") == 0) {
            append_inspect_json(repoRoot, &out);
            str_append_char(&out, '\n');
        } else if (strcmp(cmd, "commit") == 0) {
            const char* msg = get_arg_after(argc, argv, "-m");
            if (!msg || msg[0] == '\0') {
                int r = print_error_json("Commit message (-m) is required");
                str_free(&errMsg); str_free(&out);
                return r;
            }
            char cid[17], tid[17];
            if (!dag_create_commit(repoRoot, msg, cid, tid, &errMsg)) {
                int r = print_error_json(errMsg.data);
                str_free(&errMsg); str_free(&out);
                return r;
            }
            char buf[256];
            snprintf(buf, sizeof(buf), "{\"ok\":true,\"commit_id\":\"%s\",\"tree_hash\":\"%s\"}\n", cid, tid);
            str_set(&out, buf);
        } else if (strcmp(cmd, "branch") == 0) {
            const char* brName = (argc >= 3 && argv[2][0] != '-') ? argv[2] : NULL;
            if (!brName) {
                append_inspect_json(repoRoot, &out);
                str_append_char(&out, '\n');
            } else {
                if (!dag_create_branch(repoRoot, brName, &errMsg)) {
                    int r = print_error_json(errMsg.data);
                    str_free(&errMsg); str_free(&out);
                    return r;
                }
                str_append(&out, "{\"ok\":true,\"branch\":\"");
                json_append_escaped(&out, brName);
                str_append(&out, "\"}\n");
            }
        } else if (strcmp(cmd, "checkout") == 0) {
            const char* target = (argc >= 3 && argv[2][0] != '-') ? argv[2] : NULL;
            if (!target) {
                int r = print_error_json("Target branch or commit ID required");
                str_free(&errMsg); str_free(&out);
                return r;
            }
            char cid[17] = {0};
            char brRefPath[512];
            snprintf(brRefPath, sizeof(brRefPath), "%s/.minigit/refs/heads/%s", repoRoot, target);
            if (path_exists(brRefPath)) {
                repo_read_branch(repoRoot, target, cid);
                if (!repo_checkout_commit(repoRoot, cid, target, &errMsg)) {
                    int r = print_error_json(errMsg.data);
                    str_free(&errMsg); str_free(&out);
                    return r;
                }
            } else if (strlen(target) == 16) {
                if (!repo_checkout_commit(repoRoot, target, NULL, &errMsg)) {
                    int r = print_error_json(errMsg.data);
                    str_free(&errMsg); str_free(&out);
                    return r;
                }
            } else {
                int r = print_error_json("Branch or commit not found");
                str_free(&errMsg); str_free(&out);
                return r;
            }
            str_append(&out, "{\"ok\":true,\"target\":\"");
            json_append_escaped(&out, target);
            str_append(&out, "\"}\n");
        } else {
            int r = print_error_json("Unknown command");
            str_free(&errMsg); str_free(&out);
            return r;
        }
    }

    fwrite(out.data, 1, out.len, stdout);
    str_free(&errMsg);
    str_free(&out);
    return 0;
}
