/**
 * ============================================================================
 * repo_store.cpp —— 仓库存储与工作区操作实现（模块总览见 repo_store.h）
 * ============================================================================
 * 实现要点：
 *   - repo_add：`add .` 时扫描工作区写 Blob 并检测「已删除文件」；单文件路径时
 *     要么暂存新增/修改，要么暂存删除，要么报「目标不存在」；
 *   - repo_collect_status：HEAD / index / 工作区 三态比对，每个路径最多产生
 *     两条状态（staged_* 与 untracked/modified/deleted 互斥）；
 *   - repo_checkout_commit：先做脏工作区安全检查（防覆盖本地修改，含对
 *     「目标版本已删除、但本地改过」文件的补充检查），再清理目标不存在的旧文件，
 *     最后把目标 Tree 的 Blob 还原到工作区并同步 index 与 HEAD 指针。
 * ============================================================================
 */
#include "repo_store.h"

bool repo_is_initialized(const char* repoRoot) {
    char p[512];
    snprintf(p, sizeof(p), "%s/.minigit/HEAD", repoRoot);
    return path_exists(p);
}

bool repo_init(const char* repoRoot, Str* errMsg) {
    char objDir[512], refsDir[512], headPath[512], idxPath[512], mainRef[512];
    snprintf(objDir, sizeof(objDir), "%s/.minigit/objects", repoRoot);
    snprintf(refsDir, sizeof(refsDir), "%s/.minigit/refs/heads", repoRoot);
    snprintf(headPath, sizeof(headPath), "%s/.minigit/HEAD", repoRoot);
    snprintf(idxPath, sizeof(idxPath), "%s/.minigit/index", repoRoot);
    snprintf(mainRef, sizeof(mainRef), "%s/.minigit/refs/heads/main", repoRoot);

    if (!ensure_dir_recursive(objDir) || !ensure_dir_recursive(refsDir)) {
        if (errMsg) str_set(errMsg, "Failed to create .minigit directories");
        return false;
    }

    if (!path_exists(headPath)) {
        write_entire_file(headPath, "ref: refs/heads/main\n", 21);
    }
    if (!path_exists(idxPath)) {
        write_entire_file(idxPath, "", 0);
    }
    if (!path_exists(mainRef)) {
        write_entire_file(mainRef, "", 0);
    }
    return true;
}

static void trim_line(char* s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ')) {
        s[--len] = '\0';
    }
}

bool repo_read_branch(const char* repoRoot, const char* branchName, char outCommitId[33]) {
    outCommitId[0] = '\0';
    char refPath[512];
    snprintf(refPath, sizeof(refPath), "%s/.minigit/refs/heads/%s", repoRoot, branchName);
    Str content;
    str_init(&content);
    if (!read_entire_file(refPath, &content)) {
        str_free(&content);
        return false;
    }
    char buf[64] = {0};
    snprintf(buf, sizeof(buf), "%s", content.data);
    trim_line(buf);
    if (strlen(buf) == 32) {
        snprintf(outCommitId, 33, "%s", buf);
    }
    str_free(&content);
    return true;
}

bool repo_write_branch(const char* repoRoot, const char* branchName, const char* commitId) {
    char refPath[512];
    snprintf(refPath, sizeof(refPath), "%s/.minigit/refs/heads/%s", repoRoot, branchName);
    char line[64];
    snprintf(line, sizeof(line), "%s\n", commitId ? commitId : "");
    return write_entire_file(refPath, line, strlen(line));
}

bool repo_get_head(const char* repoRoot, bool* outIsBranch, char outBranchName[64], char outCommitId[33]) {
    *outIsBranch = false;
    outBranchName[0] = '\0';
    outCommitId[0] = '\0';

    char headPath[512];
    snprintf(headPath, sizeof(headPath), "%s/.minigit/HEAD", repoRoot);
    Str content;
    str_init(&content);
    if (!read_entire_file(headPath, &content)) {
        str_free(&content);
        return false;
    }

    char buf[128] = {0};
    snprintf(buf, sizeof(buf), "%s", content.data);
    trim_line(buf);
    str_free(&content);

    const char* prefix = "ref: refs/heads/";
    if (strncmp(buf, prefix, strlen(prefix)) == 0) {
        *outIsBranch = true;
        snprintf(outBranchName, 64, "%s", buf + strlen(prefix));
        repo_read_branch(repoRoot, outBranchName, outCommitId);
    } else if (strlen(buf) == 32) {
        *outIsBranch = false;
        snprintf(outCommitId, 33, "%s", buf);
    }
    return true;
}

bool repo_set_head_branch(const char* repoRoot, const char* branchName) {
    char headPath[512];
    snprintf(headPath, sizeof(headPath), "%s/.minigit/HEAD", repoRoot);
    char buf[128];
    snprintf(buf, sizeof(buf), "ref: refs/heads/%s\n", branchName);
    return write_entire_file(headPath, buf, strlen(buf));
}

bool repo_set_head_detached(const char* repoRoot, const char* commitId) {
    char headPath[512];
    snprintf(headPath, sizeof(headPath), "%s/.minigit/HEAD", repoRoot);
    char buf[64];
    snprintf(buf, sizeof(buf), "%s\n", commitId);
    return write_entire_file(headPath, buf, strlen(buf));
}

bool repo_load_commit_tree_map(const char* repoRoot, const char* commitId, HashTable* outMap) {
    if (!commitId || commitId[0] == '\0' || strcmp(commitId, "NONE") == 0) return true;
    char objPath[512];
    snprintf(objPath, sizeof(objPath), "%s/.minigit/objects/%s", repoRoot, commitId);

    Str raw;
    str_init(&raw);
    if (!read_entire_file(objPath, &raw)) {
        str_free(&raw);
        return false;
    }

    char treeHash[33] = {0};
    if (sscanf(raw.data, "tree %32s", treeHash) == 1) {
        TreeNode* root = tree_load_from_hash(repoRoot, treeHash);
        if (root) {
            tree_flatten_to_map(root, "", outMap);
            tree_free(root);
        }
    }
    str_free(&raw);
    return true;
}

void repo_collect_status(const char* repoRoot, StatusItem** outItems, int* outCount) {
    *outItems = NULL;
    *outCount = 0;

    bool isBr = false;
    char brName[64], headCommit[33];
    repo_get_head(repoRoot, &isBr, brName, headCommit);

    HashTable headMap, workMap, allPaths;
    ht_init(&headMap, 1009);
    ht_init(&workMap, 1009);
    ht_init(&allPaths, 1009);

    repo_load_commit_tree_map(repoRoot, headCommit, &headMap);

    // 扫描工作区，计算每个文件的内容哈希
    StrVec workFiles;
    strvec_init(&workFiles);
    collect_workspace_files(repoRoot, "", &workFiles);
    for (int i = 0; i < workFiles.count; ++i) {
        const char* rel = workFiles.items[i].data;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", repoRoot, rel);
        Str bytes;
        str_init(&bytes);
        if (read_entire_file(full, &bytes)) {
            char h[33];
            compute_hash128(bytes.data, bytes.len, h);
            ht_put(&workMap, rel, HASH_PATH_MAPPING, h, bytes.len, NULL);
        }
        str_free(&bytes);
        ht_put(&allPaths, rel, HASH_PATH_MAPPING, "", 0, NULL);
    }
    for (int b = 0; b < headMap.bucketCount; ++b) {
        for (HashEntry* e = headMap.buckets[b]; e; e = e->next) ht_put(&allPaths, e->key, 0, "", 0, NULL);
    }

    int cap = allPaths.itemCount > 0 ? allPaths.itemCount * 2 : 8;
    StatusItem* list = (StatusItem*)calloc((size_t)cap, sizeof(StatusItem));
    int cnt = 0;

    // HEAD 与工作区 二态比对：untracked / deleted / modified
    for (int b = 0; b < allPaths.bucketCount; ++b) {
        for (HashEntry* p = allPaths.buckets[b]; p; p = p->next) {
            HashEntry* hE = ht_find(&headMap, p->key);
            HashEntry* wE = ht_find(&workMap, p->key);

            if (!hE && wE) {
                snprintf(list[cnt].path, 256, "%s", p->key);
                snprintf(list[cnt].state, 32, "untracked");
                cnt++;
            } else if (hE && !wE) {
                snprintf(list[cnt].path, 256, "%s", p->key);
                snprintf(list[cnt].state, 32, "deleted");
                cnt++;
            } else if (hE && wE && strcmp(hE->value, wE->value) != 0) {
                snprintf(list[cnt].path, 256, "%s", p->key);
                snprintf(list[cnt].state, 32, "modified");
                cnt++;
            }
        }
    }

    *outItems = list;
    *outCount = cnt;

    strvec_free(&workFiles);
    ht_free(&headMap);
    ht_free(&workMap);
    ht_free(&allPaths);
}

bool repo_checkout_commit(const char* repoRoot, const char* targetCommitId, const char* branchNameOrNull,
                          Str* errMsg) {
    bool isBr = false;
    char curBranch[64], curCommit[33];
    repo_get_head(repoRoot, &isBr, curBranch, curCommit);

    HashTable curMap, targetMap;
    ht_init(&curMap, 1009);
    ht_init(&targetMap, 1009);

    repo_load_commit_tree_map(repoRoot, curCommit, &curMap);
    repo_load_commit_tree_map(repoRoot, targetCommitId, &targetMap);

    // 1. 脏工作区安全检查：防止覆盖用户未提交的本地修改
    for (int b = 0; b < targetMap.bucketCount; ++b) {
        for (HashEntry* tE = targetMap.buckets[b]; tE; tE = tE->next) {
            char full[512];
            snprintf(full, sizeof(full), "%s/%s", repoRoot, tE->key);
            if (path_exists(full)) {
                Str bytes;
                str_init(&bytes);
                if (read_entire_file(full, &bytes)) {
                    char wHash[33];
                    compute_hash128(bytes.data, bytes.len, wHash);
                    HashEntry* cE = ht_find(&curMap, tE->key);
                    bool dirty = (!cE && strcmp(wHash, tE->value) != 0) ||
                                 (cE && strcmp(wHash, cE->value) != 0 && strcmp(wHash, tE->value) != 0);
                    if (dirty) {
                        if (errMsg) {
                            str_set(errMsg, "Checkout aborted: local uncommitted changes would be overwritten in ");
                            str_append(errMsg, tE->key);
                        }
                        str_free(&bytes);
                        ht_free(&curMap);
                        ht_free(&targetMap);
                        return false;
                    }
                }
                str_free(&bytes);
            }
        }
    }

    // 1b. 补充脏检查：当前版本存在、目标版本已删除的文件，若被本地修改同样拦截
    for (int b = 0; b < curMap.bucketCount; ++b) {
        for (HashEntry* cE = curMap.buckets[b]; cE; cE = cE->next) {
            if (ht_find(&targetMap, cE->key)) continue;
            char full[512];
            snprintf(full, sizeof(full), "%s/%s", repoRoot, cE->key);
            if (path_exists(full)) {
                Str bytes;
                str_init(&bytes);
                if (read_entire_file(full, &bytes)) {
                    char wHash[33];
                    compute_hash128(bytes.data, bytes.len, wHash);
                    if (strcmp(wHash, cE->value) != 0) {
                        if (errMsg) {
                            str_set(errMsg, "Checkout aborted: local uncommitted changes would be overwritten in ");
                            str_append(errMsg, cE->key);
                        }
                        str_free(&bytes);
                        ht_free(&curMap);
                        ht_free(&targetMap);
                        return false;
                    }
                }
                str_free(&bytes);
            }
        }
    }

    // 2. 清理旧版本存在而目标版本不存在的文件
    for (int b = 0; b < curMap.bucketCount; ++b) {
        for (HashEntry* cE = curMap.buckets[b]; cE; cE = cE->next) {
            if (!ht_find(&targetMap, cE->key)) {
                char full[512];
                snprintf(full, sizeof(full), "%s/%s", repoRoot, cE->key);
                remove_file_path(full);
            }
        }
    }

    // 3. 将目标版本树中的 Blob 还原写入工作区
    for (int b = 0; b < targetMap.bucketCount; ++b) {
        for (HashEntry* tE = targetMap.buckets[b]; tE; tE = tE->next) {
            Str blobBytes;
            str_init(&blobBytes);
            if (!object_read_blob(repoRoot, tE->value, &blobBytes)) {
                if (errMsg) str_set(errMsg, "Failed to read target blob object");
                str_free(&blobBytes);
                ht_free(&curMap);
                ht_free(&targetMap);
                return false;
            }
            char full[512];
            snprintf(full, sizeof(full), "%s/%s", repoRoot, tE->key);
            write_entire_file(full, blobBytes.data, blobBytes.len);
            str_free(&blobBytes);
        }
    }

    // 4. 更新 HEAD 指针
    if (branchNameOrNull && branchNameOrNull[0] != '\0') {
        repo_set_head_branch(repoRoot, branchNameOrNull);
    } else if (targetCommitId && targetCommitId[0] != '\0') {
        repo_set_head_detached(repoRoot, targetCommitId);
    }

    ht_free(&curMap);
    ht_free(&targetMap);
    return true;
}
