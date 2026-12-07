/**
 * ============================================================================
 * commit_dag.cpp —— Commit DAG 与分支管理实现（模块总览见 commit_dag.h）
 * ============================================================================
 * 实现要点：
 *   - dag_load：扫描 objects/ 下 32 位十六进制文件，仅把首行为 "tree " 的
 *     当作 Commit 解析（Blob/Tree 对象会被 parse_commit_file 拒绝），
 *     解析后建立 p1Node/p2Node 邻接指针，并读 refs/heads 建立分支链表；
 *   - dag_compute_layout：Kahn 式拓扑排序（节点入度 = 指向它的子提交数，
 *     入度为 0 的「叶子/最新提交」先出队，保证子在上、父在下），
 *     再用 activeLanes[] 启发式分配泳道（主父继承当前列、次父开新列）；
 *   - dag_create_commit：从 index 建 Merkle 树并落盘，写 Commit 对象，
 *     前移当前分支指针（游离 HEAD 则写 detached）。
 * ============================================================================
 */
#include "commit_dag.h"
#include <time.h>

#include <io.h>

void dag_init(CommitDAG* dag) {
    dag->headPool = NULL;
    dag->ordered = NULL;
    dag->commitCount = 0;
    ht_init(&dag->commitMap, 1009);
    dag->branches = NULL;
}

void dag_free(CommitDAG* dag) {
    CommitNode* c = dag->headPool;
    while (c) {
        CommitNode* nxt = c->nextInPool;
        free(c);
        c = nxt;
    }
    dag->headPool = NULL;
    if (dag->ordered) {
        free(dag->ordered);
        dag->ordered = NULL;
    }
    dag->commitCount = 0;
    ht_free(&dag->commitMap);

    BranchRef* b = dag->branches;
    while (b) {
        BranchRef* nxt = b->next;
        free(b);
        b = nxt;
    }
    dag->branches = NULL;
}

static bool parse_commit_file(const char* repoRoot, const char* commitId, CommitNode* node) {
    char objPath[512];
    snprintf(objPath, sizeof(objPath), "%s/.minigit/objects/%s", repoRoot, commitId);
    Str raw;
    str_init(&raw);
    if (!read_entire_file(objPath, &raw)) {
        str_free(&raw);
        return false;
    }

    // 确认首行是 "tree <32位hash>"（区分于 Tree 对象的 "tree\n"）
    if (strncmp(raw.data, "tree ", 5) != 0) {
        str_free(&raw);
        return false;
    }

    memset(node, 0, sizeof(CommitNode));
    snprintf(node->id, sizeof(node->id), "%s", commitId);

    // Commit 对象按行读至 EOF
    char* p = raw.data;
    char* end = raw.data + raw.len;
    while (p < end) {
        char* nl = (char*)memchr(p, '\n', (size_t)(end - p));
        size_t lineLen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (lineLen > 0 && p[lineLen - 1] == '\r') lineLen--;

        char line[512];
        size_t copyN = lineLen < sizeof(line) - 1 ? lineLen : sizeof(line) - 1;
        memcpy(line, p, copyN);
        line[copyN] = '\0';

        if (strncmp(line, "tree ", 5) == 0) {
            snprintf(node->treeHash, sizeof(node->treeHash), "%s", line + 5);
        } else if (strncmp(line, "parent1 ", 8) == 0) {
            if (strcmp(line + 8, "NONE") != 0) {
                snprintf(node->parent1, sizeof(node->parent1), "%s", line + 8);
            }
        } else if (strncmp(line, "parent2 ", 8) == 0) {
            if (strcmp(line + 8, "NONE") != 0) {
                snprintf(node->parent2, sizeof(node->parent2), "%s", line + 8);
            }
        } else if (strncmp(line, "time ", 5) == 0) {
            node->timestamp = strtoll(line + 5, NULL, 10);
        } else if (strncmp(line, "files ", 6) == 0) {
            node->logicalFileCount = atoi(line + 6);
        } else if (strncmp(line, "msg ", 4) == 0) {
            snprintf(node->message, sizeof(node->message), "%s", line + 4);
        }

        p = nl ? (nl + 1) : end;
    }

    str_free(&raw);
    return node->treeHash[0] != '\0';
}

static void load_branches(const char* repoRoot, CommitDAG* dag) {
    char refsDir[512];
    snprintf(refsDir, sizeof(refsDir), "%s/.minigit/refs/heads", repoRoot);
    if (!is_directory(refsDir)) return;

    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s/*", refsDir);
    struct _finddata_t fd;
    intptr_t handle = _findfirst(pattern, &fd);
    if (handle == -1) return;
    do {
        if (fd.attrib & _A_SUBDIR) continue;
        char cid[33] = {0};
        repo_read_branch(repoRoot, fd.name, cid);
        BranchRef* br = (BranchRef*)calloc(1, sizeof(BranchRef));
        snprintf(br->name, sizeof(br->name), "%s", fd.name);
        snprintf(br->commitId, sizeof(br->commitId), "%s", cid);
        br->next = dag->branches;
        dag->branches = br;
    } while (_findnext(handle, &fd) == 0);
    _findclose(handle);
}

bool dag_load(const char* repoRoot, CommitDAG* dag) {
    char objDir[512];
    snprintf(objDir, sizeof(objDir), "%s/.minigit/objects", repoRoot);
    if (!is_directory(objDir)) return false;

    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s/*", objDir);
    struct _finddata_t fd;
    intptr_t handle = _findfirst(pattern, &fd);
    if (handle != -1) {
        do {
            if ((fd.attrib & _A_SUBDIR) || strlen(fd.name) != 32) continue;
            CommitNode* node = (CommitNode*)calloc(1, sizeof(CommitNode));
            if (parse_commit_file(repoRoot, fd.name, node)) {
                node->nextInPool = dag->headPool;
                dag->headPool = node;
                ht_put(&dag->commitMap, node->id, HASH_OBJ_COMMIT, "commit", 0, node);
                dag->commitCount++;
            } else {
                free(node);
            }
        } while (_findnext(handle, &fd) == 0);
        _findclose(handle);
    }

    // 建立 DAG 邻接指针 parent1 / parent2
    for (CommitNode* c = dag->headPool; c; c = c->nextInPool) {
        if (c->parent1[0] != '\0') {
            HashEntry* e = ht_find(&dag->commitMap, c->parent1);
            c->p1Node = e ? (CommitNode*)e->payload : NULL;
        }
        if (c->parent2[0] != '\0') {
            HashEntry* e = ht_find(&dag->commitMap, c->parent2);
            c->p2Node = e ? (CommitNode*)e->payload : NULL;
        }
    }

    load_branches(repoRoot, dag);
    return true;
}

void dag_compute_layout(CommitDAG* dag) {
    int n = dag->commitCount;
    if (n <= 0) return;

    CommitNode** all = (CommitNode**)malloc(sizeof(CommitNode*) * (size_t)n);
    int* childInDeg = (int*)calloc((size_t)n, sizeof(int));
    bool* visited = (bool*)calloc((size_t)n, sizeof(bool));

    int idx = 0;
    for (CommitNode* c = dag->headPool; c; c = c->nextInPool) {
        c->topoOrder = idx; // 临时用作索引
        all[idx++] = c;
    }

    // 统计每个提交有多少子提交指向它（用于“子提交在上、父提交在下”的拓扑排序）
    for (int i = 0; i < n; ++i) {
        if (all[i]->p1Node) childInDeg[all[i]->p1Node->topoOrder]++;
        if (all[i]->p2Node) childInDeg[all[i]->p2Node->topoOrder]++;
    }

    dag->ordered = (CommitNode**)malloc(sizeof(CommitNode*) * (size_t)n);
    for (int step = 0; step < n; ++step) {
        int best = -1;
        for (int i = 0; i < n; ++i) {
            if (!visited[i] && childInDeg[i] == 0) {
                if (best == -1 || all[i]->timestamp > all[best]->timestamp) {
                    best = i;
                }
            }
        }
        if (best == -1) {
            // 兜底防异常
            for (int i = 0; i < n; ++i) {
                if (!visited[i]) { best = i; break; }
            }
        }
        visited[best] = true;
        CommitNode* cur = all[best];
        cur->topoOrder = step;
        cur->row = step;
        dag->ordered[step] = cur;

        if (cur->p1Node) {
            for (int j = 0; j < n; ++j) {
                if (all[j] == cur->p1Node) { childInDeg[j]--; break; }
            }
        }
        if (cur->p2Node) {
            for (int j = 0; j < n; ++j) {
                if (all[j] == cur->p2Node) { childInDeg[j]--; break; }
            }
        }
    }

    // 启发式泳道分配（Heuristic Lane Assignment）
    const int MAX_LANES = 64;
    char activeLanes[64][33];
    memset(activeLanes, 0, sizeof(activeLanes));

    for (int step = 0; step < n; ++step) {
        CommitNode* c = dag->ordered[step];
        int myLane = -1;

        // 查找是否有上游子提交已经为我预约了泳道
        for (int l = 0; l < MAX_LANES; ++l) {
            if (activeLanes[l][0] != '\0' && strcmp(activeLanes[l], c->id) == 0) {
                if (myLane == -1) myLane = l;
                else activeLanes[l][0] = '\0'; // 多条合并线在此交汇，释放多余泳道
            }
        }
        if (myLane == -1) {
            for (int l = 0; l < MAX_LANES; ++l) {
                if (activeLanes[l][0] == '\0') {
                    myLane = l;
                    break;
                }
            }
            if (myLane == -1) myLane = 0;
        }
        c->lane = myLane;
        activeLanes[myLane][0] = '\0';

        // 主父提交优先继承当前泳道，保持主线笔直
        if (c->parent1[0] != '\0') {
            bool alreadyTracked = false;
            for (int l = 0; l < MAX_LANES; ++l) {
                if (strcmp(activeLanes[l], c->parent1) == 0) {
                    alreadyTracked = true;
                    break;
                }
            }
            if (!alreadyTracked) {
                snprintf(activeLanes[myLane], 33, "%s", c->parent1);
            }
        }

        // 次父提交（Merge）若尚未追踪则分配最小空闲泳道
        if (c->parent2[0] != '\0') {
            bool alreadyTracked = false;
            for (int l = 0; l < MAX_LANES; ++l) {
                if (strcmp(activeLanes[l], c->parent2) == 0) {
                    alreadyTracked = true;
                    break;
                }
            }
            if (!alreadyTracked) {
                for (int l = 0; l < MAX_LANES; ++l) {
                    if (activeLanes[l][0] == '\0') {
                        snprintf(activeLanes[l], 33, "%s", c->parent2);
                        break;
                    }
                }
            }
        }
    }

    free(all);
    free(childInDeg);
    free(visited);
}

bool dag_create_commit(const char* repoRoot, const char* message, const char* parent2OrNull,
                       char outCommitId[33], char outTreeHash[33], int* outTreeDedupHits, Str* errMsg) {
    if (outTreeDedupHits) *outTreeDedupHits = 0;

    HashTable objTable, indexTable;
    ht_init(&objTable, 1009);
    ht_init(&indexTable, 1009);
    scan_objects_into_table(repoRoot, &objTable, NULL, NULL, NULL);
    repo_load_index(repoRoot, &indexTable);

    // 1. 构建孩子-兄弟 Merkle 目录树并后序求哈希落盘
    TreeNode* root = tree_create_node("", true);
    int fileCnt = 0;
    for (int b = 0; b < indexTable.bucketCount; ++b) {
        for (HashEntry* e = indexTable.buckets[b]; e; e = e->next) {
            tree_insert_file(root, e->key, e->value, e->sizeVal);
            fileCnt++;
        }
    }

    int dedupHits = 0;
    if (!tree_compute_and_save(repoRoot, &objTable, root, &dedupHits)) {
        if (errMsg) str_set(errMsg, "Failed to save Merkle tree objects");
        tree_free(root);
        ht_free(&indexTable);
        ht_free(&objTable);
        return false;
    }
    if (outTreeDedupHits) *outTreeDedupHits = dedupHits;
    snprintf(outTreeHash, 33, "%s", root->hash);
    tree_free(root);

    // 2. 读取当前 HEAD 作为 parent1
    bool isBr = false;
    char brName[64], headCid[33];
    repo_get_head(repoRoot, &isBr, brName, headCid);

    long long nowTs = (long long)time(NULL);
    Str commitBody;
    str_init(&commitBody);
    char buf[512];
    snprintf(buf, sizeof(buf), "tree %s\n", outTreeHash);
    str_append(&commitBody, buf);
    snprintf(buf, sizeof(buf), "parent1 %s\n", headCid[0] ? headCid : "NONE");
    str_append(&commitBody, buf);
    snprintf(buf, sizeof(buf), "parent2 %s\n", (parent2OrNull && parent2OrNull[0]) ? parent2OrNull : "NONE");
    str_append(&commitBody, buf);
    snprintf(buf, sizeof(buf), "time %lld\n", nowTs);
    str_append(&commitBody, buf);
    snprintf(buf, sizeof(buf), "files %d\n", fileCnt);
    str_append(&commitBody, buf);
    snprintf(buf, sizeof(buf), "msg %s\n", message ? message : "");
    str_append(&commitBody, buf);

    compute_hash128(commitBody.data, commitBody.len, outCommitId);

    char objPath[512];
    snprintf(objPath, sizeof(objPath), "%s/.minigit/objects/%s", repoRoot, outCommitId);
    bool ok = write_entire_file(objPath, commitBody.data, commitBody.len);
    str_free(&commitBody);

    if (!ok) {
        if (errMsg) str_set(errMsg, "Failed to write commit object");
        ht_free(&indexTable);
        ht_free(&objTable);
        return false;
    }

    // 3. 更新当前分支游标或游离 HEAD
    if (isBr) {
        repo_write_branch(repoRoot, brName, outCommitId);
    } else {
        repo_set_head_detached(repoRoot, outCommitId);
    }

    // 若存在合并挂起状态文件 MERGE_HEAD，则清理
    char mergeHeadPath[512];
    snprintf(mergeHeadPath, sizeof(mergeHeadPath), "%s/.minigit/MERGE_HEAD", repoRoot);
    remove_file_path(mergeHeadPath);

    ht_free(&indexTable);
    ht_free(&objTable);
    return true;
}

bool dag_create_branch(const char* repoRoot, const char* branchName, Str* errMsg) {
    if (!is_valid_ascii_rel_path(branchName) || strchr(branchName, '/') != NULL) {
        if (errMsg) str_set(errMsg, "Invalid branch name");
        return false;
    }
    char refPath[512];
    snprintf(refPath, sizeof(refPath), "%s/.minigit/refs/heads/%s", repoRoot, branchName);
    if (path_exists(refPath)) {
        if (errMsg) str_set(errMsg, "Branch already exists");
        return false;
    }

    bool isBr = false;
    char curBr[64], headCid[33];
    repo_get_head(repoRoot, &isBr, curBr, headCid);
    if (headCid[0] == '\0') {
        if (errMsg) str_set(errMsg, "Cannot create branch before initial commit");
        return false;
    }
    return repo_write_branch(repoRoot, branchName, headCid);
}
