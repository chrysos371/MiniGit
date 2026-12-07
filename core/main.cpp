/**
 * ============================================================================
 * main.cpp —— 命令行入口与 JSON 输出
 * ============================================================================
 * 职责：
 *   - 手写 argv 解析（未用 getopt），按 argv[1] 分发到各命令；
 *   - `--repo <path>` 指定仓库根目录（默认 "."），`--json` 开启 JSON 输出；
 *   - 关键约定：`--json` 模式下 stdout 只输出【单条合法 JSON】，
 *     错误也通过 print_error_json 打成 {"ok":false,"error":...}，
 *     调试日志一律走 stderr，从而保证 server.py 能放心 json.loads；
 *   - append_inspect_json 拼出 inspect 的完整 JSON
 *     （head / stats / branches / status / dag 五大块）。
 *
 * 支持命令：init / add / commit / status / diff / branch / checkout /
 *           merge / inspect / tree
 * ============================================================================
 */
#include "common.h"
#include "hash_table.h"
#include "merkle_tree.h"
#include "repo_store.h"
#include "commit_dag.h"
#include "diff_merge.h"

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

static bool has_flag(int argc, char** argv, const char* flag) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], flag) == 0) return true;
    }
    return false;
}

static const char* get_arg_after(int argc, char** argv, const char* flag) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], flag) == 0) return argv[i + 1];
    }
    return NULL;
}

static void append_inspect_json(const char* repoRoot, Str* out) {
    bool isBr = false;
    char curBranch[64], headCid[33];
    repo_get_head(repoRoot, &isBr, curBranch, headCid);

    char mhPath[512];
    snprintf(mhPath, sizeof(mhPath), "%s/.minigit/MERGE_HEAD", repoRoot);
    bool isMerging = path_exists(mhPath);

    HashTable objTable;
    ht_init(&objTable, 1009);
    int blobCnt = 0, treeCnt = 0, commitCnt = 0;
    scan_objects_into_table(repoRoot, &objTable, &blobCnt, &treeCnt, &commitCnt);

    CommitDAG dag;
    dag_init(&dag);
    dag_load(repoRoot, &dag);
    dag_compute_layout(&dag);

    long long totalLogicalFiles = 0;
    for (int i = 0; i < dag.commitCount; ++i) {
        totalLogicalFiles += dag.ordered[i]->logicalFileCount;
    }
    double dedupPct = 0.0;
    if (totalLogicalFiles > 0 && totalLogicalFiles >= blobCnt) {
        dedupPct = ((double)(totalLogicalFiles - blobCnt) / (double)totalLogicalFiles) * 100.0;
    }

    StatusItem* stItems = NULL;
    int stCnt = 0;
    repo_collect_status(repoRoot, &stItems, &stCnt);

    // 1. head 信息
    str_append(out, "{\"ok\":true,\"head\":{\"is_branch\":");
    str_append(out, isBr ? "true" : "false");
    str_append(out, ",\"branch\":\"");
    json_append_escaped(out, curBranch);
    str_append(out, "\",\"commit\":\"");
    json_append_escaped(out, headCid);
    str_append(out, "\",\"merging\":");
    str_append(out, isMerging ? "true" : "false");
    str_append(out, "}");

    // 2. 底层数据结构透视统计
    char buf[256];
    snprintf(buf, sizeof(buf),
             ",\"stats\":{\"total_logical_files\":%lld,\"unique_blobs_stored\":%d,"
             "\"unique_trees_stored\":%d,\"commit_count\":%d,\"dedup_saved_percent\":%.1f,"
             "\"hash_buckets\":%d,\"hash_collisions\":%d}",
             totalLogicalFiles, blobCnt, treeCnt, commitCnt, dedupPct,
             objTable.bucketCount, objTable.collisionCount);
    str_append(out, buf);

    // 3. 分支列表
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

    // 4. 工作区与暂存区状态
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

    // 5. Commit DAG 泳道排版数据
    str_append(out, ",\"dag\":[");
    for (int i = 0; i < dag.commitCount; ++i) {
        CommitNode* c = dag.ordered[i];
        if (i > 0) str_append(out, ",");
        str_append(out, "{\"id\":\"");
        json_append_escaped(out, c->id);
        str_append(out, "\",\"tree\":\"");
        json_append_escaped(out, c->treeHash);
        str_append(out, "\",\"parents\":[");
        if (c->parent1[0] != '\0') {
            str_append(out, "\""); json_append_escaped(out, c->parent1); str_append(out, "\"");
            if (c->parent2[0] != '\0') {
                str_append(out, ",\""); json_append_escaped(out, c->parent2); str_append(out, "\"");
            }
        }
        str_append(out, "],\"msg\":\"");
        json_append_escaped(out, c->message);
        snprintf(buf, sizeof(buf), "\",\"time\":%lld,\"row\":%d,\"lane\":%d,\"files\":%d,\"branches\":[",
                 c->timestamp, c->row, c->lane, c->logicalFileCount);
        str_append(out, buf);
        bool fb = true;
        for (BranchRef* br = dag.branches; br; br = br->next) {
            if (strcmp(br->commitId, c->id) == 0) {
                if (!fb) str_append(out, ",");
                fb = false;
                str_append(out, "\""); json_append_escaped(out, br->name); str_append(out, "\"");
            }
        }
        str_append(out, "]}");
    }
    str_append(out, "]}");

    free(stItems);
    dag_free(&dag);
    ht_free(&objTable);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        return print_error_json("Usage: minigit <init|add|commit|status|diff|branch|checkout|merge|inspect|tree> [--repo path] [--json]");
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

        if (strcmp(cmd, "inspect") == 0 || strcmp(cmd, "status") == 0) {
            append_inspect_json(repoRoot, &out);
            str_append_char(&out, '\n');
        } else if (strcmp(cmd, "add") == 0) {
            const char* target = (argc >= 3 && argv[2][0] != '-') ? argv[2] : ".";
            int added = 0, removed = 0, dedup = 0;
            if (!repo_add(repoRoot, target, &added, &removed, &dedup, &errMsg)) {
                int r = print_error_json(errMsg.data);
                str_free(&errMsg); str_free(&out);
                return r;
            }
            char buf[256];
            snprintf(buf, sizeof(buf),
                     "{\"ok\":true,\"added_files\":%d,\"removed_files\":%d,\"dedup_hits\":%d}\n",
                     added, removed, dedup);
            str_set(&out, buf);
        } else if (strcmp(cmd, "commit") == 0) {
            const char* msg = get_arg_after(argc, argv, "-m");
            if (!msg || msg[0] == '\0') {
                int r = print_error_json("Commit message (-m) is required");
                str_free(&errMsg); str_free(&out);
                return r;
            }
            char cid[33], tid[33];
            int td = 0;
            if (!dag_create_commit(repoRoot, msg, NULL, cid, tid, &td, &errMsg)) {
                int r = print_error_json(errMsg.data);
                str_free(&errMsg); str_free(&out);
                return r;
            }
            char buf[256];
            snprintf(buf, sizeof(buf),
                     "{\"ok\":true,\"commit_id\":\"%s\",\"tree_hash\":\"%s\",\"tree_dedup_hits\":%d}\n",
                     cid, tid, td);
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
            char cid[33] = {0};
            char brRefPath[512];
            snprintf(brRefPath, sizeof(brRefPath), "%s/.minigit/refs/heads/%s", repoRoot, target);
            if (path_exists(brRefPath)) {
                repo_read_branch(repoRoot, target, cid);
                if (!repo_checkout_commit(repoRoot, cid, target, &errMsg)) {
                    int r = print_error_json(errMsg.data);
                    str_free(&errMsg); str_free(&out);
                    return r;
                }
            } else if (strlen(target) == 32) {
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
        } else if (strcmp(cmd, "diff") == 0) {
            const char* file = (argc >= 3 && argv[2][0] != '-') ? argv[2] : NULL;
            if (!file) {
                int r = print_error_json("File path required for diff");
                str_free(&errMsg); str_free(&out);
                return r;
            }
            char rel[256];
            normalize_rel_path(file, rel, sizeof(rel));

            // 支持 diff <file>（HEAD vs 工作区）或 diff <file> --base <cid1> --target <cid2>
            const char* cid1 = get_arg_after(argc, argv, "--c1");
            const char* cid2 = get_arg_after(argc, argv, "--c2");

            Str oldBytes, newBytes;
            str_init(&oldBytes);
            str_init(&newBytes);

            if (cid1 && cid2) {
                HashTable m1, m2;
                ht_init(&m1, 503); ht_init(&m2, 503);
                repo_load_commit_tree_map(repoRoot, cid1, &m1);
                repo_load_commit_tree_map(repoRoot, cid2, &m2);
                HashEntry* e1 = ht_find(&m1, rel);
                HashEntry* e2 = ht_find(&m2, rel);
                if (e1) object_read_blob(repoRoot, e1->value, &oldBytes);
                if (e2) object_read_blob(repoRoot, e2->value, &newBytes);
                ht_free(&m1); ht_free(&m2);
            } else {
                bool isBr = false; char br[64], headCid[33];
                repo_get_head(repoRoot, &isBr, br, headCid);
                HashTable hm;
                ht_init(&hm, 503);
                repo_load_commit_tree_map(repoRoot, headCid, &hm);
                HashEntry* he = ht_find(&hm, rel);
                if (he) object_read_blob(repoRoot, he->value, &oldBytes);
                ht_free(&hm);

                char full[512];
                snprintf(full, sizeof(full), "%s/%s", repoRoot, rel);
                read_entire_file(full, &newBytes);
            }

            DiffHunk* hunks = NULL;
            int hCnt = 0;
            compute_line_diff(&oldBytes, &newBytes, &hunks, &hCnt);

            str_append(&out, "{\"ok\":true,\"file\":\"");
            json_append_escaped(&out, rel);
            str_append(&out, "\",\"hunks\":[");
            for (int i = 0; i < hCnt; ++i) {
                if (i > 0) str_append(&out, ",");
                const char* tStr = (hunks[i].type == DIFF_ADD) ? "add" :
                                   (hunks[i].type == DIFF_DEL ? "del" : "keep");
                char lineBuf[128];
                snprintf(lineBuf, sizeof(lineBuf), "{\"type\":\"%s\",\"oldLine\":%d,\"newLine\":%d,\"text\":\"",
                         tStr, hunks[i].oldLineNo, hunks[i].newLineNo);
                str_append(&out, lineBuf);
                json_append_escaped(&out, hunks[i].content);
                str_append(&out, "\"}");
            }
            str_append(&out, "]}\n");

            diff_hunks_free(hunks, hCnt);
            str_free(&oldBytes);
            str_free(&newBytes);
        } else if (strcmp(cmd, "merge") == 0) {
            if (has_flag(argc, argv, "--continue")) {
                char mhPath[512];
                snprintf(mhPath, sizeof(mhPath), "%s/.minigit/MERGE_HEAD", repoRoot);
                Str mh;
                str_init(&mh);
                if (!read_entire_file(mhPath, &mh) || mh.len < 32) {
                    str_free(&mh);
                    int r = print_error_json("No merge in progress");
                    str_free(&errMsg); str_free(&out);
                    return r;
                }
                char p2[33] = {0};
                memcpy(p2, mh.data, 32);
                str_free(&mh);

                const char* msg = get_arg_after(argc, argv, "-m");
                char cid[33], tid[33];
                int td = 0;
                if (!dag_create_commit(repoRoot, msg ? msg : "Merge resolved", p2, cid, tid, &td, &errMsg)) {
                    int r = print_error_json(errMsg.data);
                    str_free(&errMsg); str_free(&out);
                    return r;
                }
                char buf[256];
                snprintf(buf, sizeof(buf), "{\"ok\":true,\"mode\":\"continued\",\"merge_commit_id\":\"%s\"}\n", cid);
                str_set(&out, buf);
            } else {
                const char* target = (argc >= 3 && argv[2][0] != '-') ? argv[2] : NULL;
                if (!target) {
                    int r = print_error_json("Target branch name required for merge");
                    str_free(&errMsg); str_free(&out);
                    return r;
                }
                MergeSummary ms;
                if (!execute_merge(repoRoot, target, &ms, &errMsg)) {
                    merge_summary_free(&ms);
                    int r = print_error_json(errMsg.data);
                    str_free(&errMsg); str_free(&out);
                    return r;
                }
                str_append(&out, "{\"ok\":true,\"mode\":\"");
                json_append_escaped(&out, ms.mode);
                str_append(&out, "\",\"base_id\":\"");
                json_append_escaped(&out, ms.baseId);
                str_append(&out, "\",\"target_id\":\"");
                json_append_escaped(&out, ms.targetId);
                str_append(&out, "\",\"conflicts\":[");
                for (int i = 0; i < ms.conflictCount; ++i) {
                    if (i > 0) str_append(&out, ",");
                    ConflictBlock* cb = &ms.conflicts[i];
                    str_append(&out, "{\"file\":\"");
                    json_append_escaped(&out, cb->filePath);
                    str_append(&out, "\",\"ours\":[");
                    for (int k = 0; k < cb->oursLines.count; ++k) {
                        if (k > 0) str_append(&out, ",");
                        str_append(&out, "\""); json_append_escaped(&out, cb->oursLines.items[k].data); str_append(&out, "\"");
                    }
                    str_append(&out, "],\"theirs\":[");
                    for (int k = 0; k < cb->theirsLines.count; ++k) {
                        if (k > 0) str_append(&out, ",");
                        str_append(&out, "\""); json_append_escaped(&out, cb->theirsLines.items[k].data); str_append(&out, "\"");
                    }
                    str_append(&out, "]}");
                }
                str_append(&out, "]}\n");
                merge_summary_free(&ms);
            }
        } else if (strcmp(cmd, "tree") == 0) {
            const char* cid = (argc >= 3 && argv[2][0] != '-') ? argv[2] : NULL;
            char targetCid[33] = {0};
            if (cid && strlen(cid) == 32) {
                snprintf(targetCid, 33, "%s", cid);
            } else {
                bool isBr = false; char br[64];
                repo_get_head(repoRoot, &isBr, br, targetCid);
            }
            HashTable fm;
            ht_init(&fm, 503);
            repo_load_commit_tree_map(repoRoot, targetCid, &fm);
            str_append(&out, "{\"ok\":true,\"commit\":\"");
            json_append_escaped(&out, targetCid);
            str_append(&out, "\",\"entries\":[");
            bool first = true;
            for (int b = 0; b < fm.bucketCount; ++b) {
                for (HashEntry* e = fm.buckets[b]; e; e = e->next) {
                    if (!first) str_append(&out, ",");
                    first = false;
                    char szBuf[64];
                    snprintf(szBuf, sizeof(szBuf), "%zu", e->sizeVal);
                    str_append(&out, "{\"path\":\""); json_append_escaped(&out, e->key);
                    str_append(&out, "\",\"hash\":\""); json_append_escaped(&out, e->value);
                    str_append(&out, "\",\"size\":"); str_append(&out, szBuf); str_append(&out, "}");
                }
            }
            str_append(&out, "]}\n");
            ht_free(&fm);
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
