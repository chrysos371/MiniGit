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

bool repo_load_index(const char* repoRoot, HashTable* outIndexTable) {
    char idxPath[512];
    snprintf(idxPath, sizeof(idxPath), "%s/.minigit/index", repoRoot);
    Str raw;
    str_init(&raw);
    if (!read_entire_file(idxPath, &raw)) {
        str_free(&raw);
        return true; // 暂存区尚未创建视为空表
    }

    char* p = raw.data;
    char* end = raw.data + raw.len;
    while (p < end) {
        char* nl = (char*)memchr(p, '\n', (size_t)(end - p));
        size_t lineLen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (lineLen > 0 && p[lineLen - 1] == '\r') lineLen--;
        if (lineLen > 0) {
            char line[512];
            size_t copyN = lineLen < sizeof(line) - 1 ? lineLen : sizeof(line) - 1;
            memcpy(line, p, copyN);
            line[copyN] = '\0';

            char pathStr[256] = {0};
            char hashStr[64] = {0};
            size_t sz = 0;
            if (sscanf(line, "%255[^\t]\t%63s\t%zu", pathStr, hashStr, &sz) >= 2) {
                ht_put(outIndexTable, pathStr, HASH_PATH_MAPPING, hashStr, sz, NULL);
            }
        }
        p = nl ? (nl + 1) : end;
    }

    str_free(&raw);
    return true;
}

static int cmp_str_ptr(const void* a, const void* b) {
    const char* sa = *(const char**)a;
    const char* sb = *(const char**)b;
    return strcmp(sa, sb);
}

bool repo_save_index(const char* repoRoot, const HashTable* indexTable) {
    char idxPath[512];
    snprintf(idxPath, sizeof(idxPath), "%s/.minigit/index", repoRoot);

    int n = indexTable->itemCount;
    const char** keys = (n > 0) ? (const char**)malloc(sizeof(const char*) * (size_t)n) : NULL;
    int k = 0;
    for (int i = 0; i < indexTable->bucketCount; ++i) {
        HashEntry* cur = indexTable->buckets[i];
        while (cur) {
            if (k < n) keys[k++] = cur->key;
            cur = cur->next;
        }
    }
    if (k > 1) qsort(keys, (size_t)k, sizeof(const char*), cmp_str_ptr);

    Str out;
    str_init(&out);
    for (int i = 0; i < k; ++i) {
        HashEntry* e = ht_find(indexTable, keys[i]);
        if (e) {
            char line[512];
            snprintf(line, sizeof(line), "%s\t%s\t%zu\n", e->key, e->value, e->sizeVal);
            str_append(&out, line);
        }
    }
    if (keys) free(keys);

    bool ok = write_entire_file(idxPath, out.data, out.len);
    str_free(&out);
    return ok;
}

bool repo_add(const char* repoRoot, const char* targetPath, int* outAddedCount,
              int* outRemovedCount, int* outDedupHits, Str* errMsg) {
    if (outAddedCount) *outAddedCount = 0;
    if (outRemovedCount) *outRemovedCount = 0;
    if (outDedupHits) *outDedupHits = 0;

    HashTable objTable;
    ht_init(&objTable, 1009);
    scan_objects_into_table(repoRoot, &objTable, NULL, NULL, NULL);

    HashTable indexTable;
    ht_init(&indexTable, 1009);
    repo_load_index(repoRoot, &indexTable);

    if (strcmp(targetPath, ".") == 0) {
        // 1. 扫描当前工作区全部 ASCII 合规文件并写入 Blob
        StrVec workFiles;
        strvec_init(&workFiles);
        collect_workspace_files(repoRoot, "", &workFiles);

        HashTable workSet;
        ht_init(&workSet, 1009);

        for (int i = 0; i < workFiles.count; ++i) {
            const char* rel = workFiles.items[i].data;
            ht_put(&workSet, rel, HASH_PATH_MAPPING, "", 0, NULL);

            char full[512];
            snprintf(full, sizeof(full), "%s/%s", repoRoot, rel);
            Str bytes;
            str_init(&bytes);
            if (read_entire_file(full, &bytes)) {
                char blobHash[33];
                bool dedup = false;
                if (object_write_blob(repoRoot, &objTable, bytes.data, bytes.len, blobHash, &dedup)) {
                    if (dedup && outDedupHits) (*outDedupHits)++;
                    HashEntry* prev = ht_find(&indexTable, rel);
                    if (!prev || strcmp(prev->value, blobHash) != 0) {
                        if (outAddedCount) (*outAddedCount)++;
                    }
                    ht_put(&indexTable, rel, HASH_PATH_MAPPING, blobHash, bytes.len, NULL);
                }
            }
            str_free(&bytes);
        }

        // 2. 检测在工作区已被删除的文件，从暂存区中移除
        StrVec toDelete;
        strvec_init(&toDelete);
        for (int b = 0; b < indexTable.bucketCount; ++b) {
            HashEntry* cur = indexTable.buckets[b];
            while (cur) {
                if (!ht_find(&workSet, cur->key)) {
                    strvec_push(&toDelete, cur->key);
                }
                cur = cur->next;
            }
        }
        for (int i = 0; i < toDelete.count; ++i) {
            ht_remove(&indexTable, toDelete.items[i].data);
            if (outRemovedCount) (*outRemovedCount)++;
        }

        strvec_free(&toDelete);
        ht_free(&workSet);
        strvec_free(&workFiles);
    } else {
        char rel[256];
        normalize_rel_path(targetPath, rel, sizeof(rel));
        if (!is_valid_ascii_rel_path(rel)) {
            if (errMsg) str_set(errMsg, "Invalid path: only ASCII without spaces/tabs allowed");
            ht_free(&indexTable);
            ht_free(&objTable);
            return false;
        }
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", repoRoot, rel);
        if (path_exists(full) && !is_directory(full)) {
            Str bytes;
            str_init(&bytes);
            if (!read_entire_file(full, &bytes)) {
                if (errMsg) str_set(errMsg, "Failed to read file");
                str_free(&bytes);
                ht_free(&indexTable);
                ht_free(&objTable);
                return false;
            }
            char blobHash[33];
            bool dedup = false;
            object_write_blob(repoRoot, &objTable, bytes.data, bytes.len, blobHash, &dedup);
            if (dedup && outDedupHits) (*outDedupHits)++;
            ht_put(&indexTable, rel, HASH_PATH_MAPPING, blobHash, bytes.len, NULL);
            if (outAddedCount) (*outAddedCount)++;
            str_free(&bytes);
        } else if (ht_find(&indexTable, rel)) {
            // 文件已从磁盘删除，暂存删除动作
            ht_remove(&indexTable, rel);
            if (outRemovedCount) (*outRemovedCount)++;
        } else {
            if (errMsg) str_set(errMsg, "Target file does not exist");
            ht_free(&indexTable);
            ht_free(&objTable);
            return false;
        }
    }

    bool saved = repo_save_index(repoRoot, &indexTable);
    ht_free(&indexTable);
    ht_free(&objTable);
    return saved;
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

    HashTable headMap, indexMap, workMap, allPaths;
    ht_init(&headMap, 1009);
    ht_init(&indexMap, 1009);
    ht_init(&workMap, 1009);
    ht_init(&allPaths, 1009);

    repo_load_commit_tree_map(repoRoot, headCommit, &headMap);
    repo_load_index(repoRoot, &indexMap);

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
    for (int b = 0; b < indexMap.bucketCount; ++b) {
        for (HashEntry* e = indexMap.buckets[b]; e; e = e->next) ht_put(&allPaths, e->key, 0, "", 0, NULL);
    }

    int cap = allPaths.itemCount > 0 ? allPaths.itemCount * 2 : 8;
    StatusItem* list = (StatusItem*)calloc((size_t)cap, sizeof(StatusItem));
    int cnt = 0;

    for (int b = 0; b < allPaths.bucketCount; ++b) {
        for (HashEntry* p = allPaths.buckets[b]; p; p = p->next) {
            HashEntry* hE = ht_find(&headMap, p->key);
            HashEntry* iE = ht_find(&indexMap, p->key);
            HashEntry* wE = ht_find(&workMap, p->key);

            // 检查暂存态变动 (HEAD vs Index)
            if (!hE && iE) {
                snprintf(list[cnt].path, 256, "%s", p->key);
                snprintf(list[cnt].state, 32, "staged_add");
                cnt++;
            } else if (hE && !iE) {
                snprintf(list[cnt].path, 256, "%s", p->key);
                snprintf(list[cnt].state, 32, "staged_del");
                cnt++;
            } else if (hE && iE && strcmp(hE->value, iE->value) != 0) {
                snprintf(list[cnt].path, 256, "%s", p->key);
                snprintf(list[cnt].state, 32, "staged_mod");
                cnt++;
            }

            // 检查工作区未暂存变动 (Index vs Work)
            if (!iE && wE) {
                snprintf(list[cnt].path, 256, "%s", p->key);
                snprintf(list[cnt].state, 32, "untracked");
                cnt++;
            } else if (iE && !wE) {
                snprintf(list[cnt].path, 256, "%s", p->key);
                snprintf(list[cnt].state, 32, "deleted");
                cnt++;
            } else if (iE && wE && strcmp(iE->value, wE->value) != 0) {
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
    ht_free(&indexMap);
    ht_free(&workMap);
    ht_free(&allPaths);
}

bool repo_checkout_commit(const char* repoRoot, const char* targetCommitId, const char* branchNameOrNull,
                          Str* errMsg) {
    bool isBr = false;
    char curBranch[64], curCommit[33];
    repo_get_head(repoRoot, &isBr, curBranch, curCommit);

    HashTable curMap, targetMap, indexMap;
    ht_init(&curMap, 1009);
    ht_init(&targetMap, 1009);
    ht_init(&indexMap, 1009);

    repo_load_commit_tree_map(repoRoot, curCommit, &curMap);
    repo_load_commit_tree_map(repoRoot, targetCommitId, &targetMap);
    repo_load_index(repoRoot, &indexMap);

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
                    HashEntry* iE = ht_find(&indexMap, tE->key);
                    bool dirtyVsCur = (!cE && strcmp(wHash, tE->value) != 0) ||
                                      (cE && strcmp(wHash, cE->value) != 0 && strcmp(wHash, tE->value) != 0);
                    bool dirtyVsIdx = (iE && strcmp(wHash, iE->value) != 0 && strcmp(wHash, tE->value) != 0);
                    if (dirtyVsCur || dirtyVsIdx) {
                        if (errMsg) {
                            str_set(errMsg, "Checkout aborted: local uncommitted changes would be overwritten in ");
                            str_append(errMsg, tE->key);
                        }
                        str_free(&bytes);
                        ht_free(&curMap);
                        ht_free(&targetMap);
                        ht_free(&indexMap);
                        return false;
                    }
                }
                str_free(&bytes);
            }
        }
    }

    // 1b. 补充脏检查：当前版本存在、目标版本已删除的文件，若被本地修改同样拦截（防止静默丢数据）
    for (int b = 0; b < curMap.bucketCount; ++b) {
        for (HashEntry* cE = curMap.buckets[b]; cE; cE = cE->next) {
            if (ht_find(&targetMap, cE->key)) continue;  // 目标版本仍有该文件，已由上面的检查覆盖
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
                        ht_free(&indexMap);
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

    // 3. 将目标版本树中的 Blob 还原写入工作区（由 C++ 核心完成文件操作）
    for (int b = 0; b < targetMap.bucketCount; ++b) {
        for (HashEntry* tE = targetMap.buckets[b]; tE; tE = tE->next) {
            Str blobBytes;
            str_init(&blobBytes);
            if (!object_read_blob(repoRoot, tE->value, &blobBytes)) {
                if (errMsg) str_set(errMsg, "Failed to read target blob object");
                str_free(&blobBytes);
                ht_free(&curMap);
                ht_free(&targetMap);
                ht_free(&indexMap);
                return false;
            }
            char full[512];
            snprintf(full, sizeof(full), "%s/%s", repoRoot, tE->key);
            write_entire_file(full, blobBytes.data, blobBytes.len);
            str_free(&blobBytes);
        }
    }

    // 4. 同步暂存区 index 与 HEAD 指针
    repo_save_index(repoRoot, &targetMap);
    if (branchNameOrNull && branchNameOrNull[0] != '\0') {
        repo_set_head_branch(repoRoot, branchNameOrNull);
    } else if (targetCommitId && targetCommitId[0] != '\0') {
        repo_set_head_detached(repoRoot, targetCommitId);
    }

    ht_free(&curMap);
    ht_free(&targetMap);
    ht_free(&indexMap);
    return true;
}
