/**
 * ============================================================================
 * diff_merge.cpp —— 行级 Diff / Merge Base / 三方合并实现（总览见 diff_merge.h）
 * ============================================================================
 * 实现要点：
 *   - compute_lcs_alignment：倒序填 LCS DP 表（dp[i][j] = 从第 i/j 行起的
 *     LCS 长度），再正向回溯得到「A 的每行对齐到 B 的哪行或 -1」的 matchA；
 *   - find_dag_merge_base：收集 ours 全部祖先，再从 theirs BFS 找第一个公共祖先；
 *   - three_way_merge_file：以「同时匹配两分支的 base 行」为同步锚点切分区间，
 *     区间内逐三方判定（双方相同 / 仅一方改 / 双方不同 → 冲突）；
 *   - execute_merge：先判 Fast-Forward / up-to-date，真正分叉时文件级用
 *     blob 哈希快速分流（仅一方改动直接采纳），双方都改才下沉到行级三方合并。
 * ============================================================================
 */
#include "diff_merge.h"
#include <queue>

static void split_lines(const Str* content, TextLine** outLines, int* outCount) {
    *outLines = NULL;
    *outCount = 0;
    if (!content || content->len == 0) return;

    int cap = 32;
    TextLine* arr = (TextLine*)malloc(sizeof(TextLine) * (size_t)cap);
    int cnt = 0;

    const char* p = content->data;
    const char* end = content->data + content->len;
    while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (len > 0 && p[len - 1] == '\r') len--;

        if (cnt >= cap) {
            cap *= 2;
            arr = (TextLine*)realloc(arr, sizeof(TextLine) * (size_t)cap);
        }
        arr[cnt].text = (char*)malloc(len + 1);
        if (len > 0) memcpy(arr[cnt].text, p, len);
        arr[cnt].text[len] = '\0';
        arr[cnt].hash = fnv1a_64_seed(arr[cnt].text, len, 14695981039346656037ULL);
        cnt++;

        p = nl ? (nl + 1) : end;
    }

    *outLines = arr;
    *outCount = cnt;
}

static void free_lines(TextLine* lines, int count) {
    if (!lines) return;
    for (int i = 0; i < count; ++i) free(lines[i].text);
    free(lines);
}

static bool lines_match(const TextLine* a, const TextLine* b) {
    return a->hash == b->hash && strcmp(a->text, b->text) == 0;
}

void diff_hunks_free(DiffHunk* hunks, int count) {
    if (!hunks) return;
    for (int i = 0; i < count; ++i) free(hunks[i].content);
    free(hunks);
}

void merge_summary_free(MergeSummary* ms) {
    if (ms->conflicts) {
        for (int i = 0; i < ms->conflictCount; ++i) {
            strvec_free(&ms->conflicts[i].oursLines);
            strvec_free(&ms->conflicts[i].theirsLines);
        }
        free(ms->conflicts);
        ms->conflicts = NULL;
    }
    ms->conflictCount = 0;
    strvec_free(&ms->autoMergedFiles);
}

/**
 * @brief 计算两份行数组的最长公共子序列 (LCS) 矩阵，并填充对齐表 matchA[i] = j（未匹配为 -1）
 */
static void compute_lcs_alignment(const TextLine* A, int m, const TextLine* B, int n, int* matchA) {
    for (int i = 0; i < m; ++i) matchA[i] = -1;
    if (m == 0 || n == 0) return;

    int cols = n + 1;
    int* dp = (int*)calloc((size_t)(m + 1) * (size_t)cols, sizeof(int));

    for (int i = m - 1; i >= 0; --i) {
        for (int j = n - 1; j >= 0; --j) {
            if (lines_match(&A[i], &B[j])) {
                dp[i * cols + j] = 1 + dp[(i + 1) * cols + (j + 1)];
            } else {
                int down = dp[(i + 1) * cols + j];
                int right = dp[i * cols + (j + 1)];
                dp[i * cols + j] = (down >= right) ? down : right;
            }
        }
    }

    int i = 0, j = 0;
    while (i < m && j < n) {
        if (lines_match(&A[i], &B[j])) {
            matchA[i] = j;
            i++;
            j++;
        } else if (dp[(i + 1) * cols + j] >= dp[i * cols + (j + 1)]) {
            i++;
        } else {
            j++;
        }
    }
    free(dp);
}

void compute_line_diff(const Str* oldBytes, const Str* newBytes, DiffHunk** outHunks, int* outCount) {
    TextLine* oldLines = NULL;
    TextLine* newLines = NULL;
    int m = 0, n = 0;
    split_lines(oldBytes, &oldLines, &m);
    split_lines(newBytes, &newLines, &n);

    int* matchOld = (m > 0) ? (int*)malloc(sizeof(int) * (size_t)m) : NULL;
    if (m > 0) compute_lcs_alignment(oldLines, m, newLines, n, matchOld);

    int cap = m + n + 8;
    DiffHunk* hunks = (DiffHunk*)malloc(sizeof(DiffHunk) * (size_t)cap);
    int cnt = 0;

    int i = 0, j = 0;
    while (i < m || j < n) {
        if (i < m && matchOld[i] == -1) {
            hunks[cnt].type = DIFF_DEL;
            hunks[cnt].oldLineNo = i + 1;
            hunks[cnt].newLineNo = -1;
            size_t l = strlen(oldLines[i].text);
            hunks[cnt].content = (char*)malloc(l + 1);
            memcpy(hunks[cnt].content, oldLines[i].text, l + 1);
            cnt++;
            i++;
        } else if (j < n && (i >= m || j < matchOld[i])) {
            hunks[cnt].type = DIFF_ADD;
            hunks[cnt].oldLineNo = -1;
            hunks[cnt].newLineNo = j + 1;
            size_t l = strlen(newLines[j].text);
            hunks[cnt].content = (char*)malloc(l + 1);
            memcpy(hunks[cnt].content, newLines[j].text, l + 1);
            cnt++;
            j++;
        } else if (i < m && j < n && matchOld[i] == j) {
            hunks[cnt].type = DIFF_KEEP;
            hunks[cnt].oldLineNo = i + 1;
            hunks[cnt].newLineNo = j + 1;
            size_t l = strlen(oldLines[i].text);
            hunks[cnt].content = (char*)malloc(l + 1);
            memcpy(hunks[cnt].content, oldLines[i].text, l + 1);
            cnt++;
            i++;
            j++;
        }
    }

    *outHunks = hunks;
    *outCount = cnt;

    if (matchOld) free(matchOld);
    free_lines(oldLines, m);
    free_lines(newLines, n);
}

static void collect_ancestors(CommitNode* start, HashTable* outAncestors) {
    if (!start) return;
    std::queue<CommitNode*> q; // 指导书允许使用队列模板进行图遍历
    q.push(start);
    ht_put(outAncestors, start->id, HASH_OBJ_COMMIT, "", 0, start);

    while (!q.empty()) {
        CommitNode* cur = q.front();
        q.pop();
        if (cur->p1Node && !ht_find(outAncestors, cur->p1Node->id)) {
            ht_put(outAncestors, cur->p1Node->id, HASH_OBJ_COMMIT, "", 0, cur->p1Node);
            q.push(cur->p1Node);
        }
        if (cur->p2Node && !ht_find(outAncestors, cur->p2Node->id)) {
            ht_put(outAncestors, cur->p2Node->id, HASH_OBJ_COMMIT, "", 0, cur->p2Node);
            q.push(cur->p2Node);
        }
    }
}

bool find_dag_merge_base(const CommitDAG* dag, const char* oursId, const char* theirsId, char outBaseId[33]) {
    outBaseId[0] = '\0';
    HashEntry* eo = ht_find(&dag->commitMap, oursId);
    HashEntry* et = ht_find(&dag->commitMap, theirsId);
    if (!eo || !et) return false;

    CommitNode* ours = (CommitNode*)eo->payload;
    CommitNode* theirs = (CommitNode*)et->payload;

    // 收集 ours 的全部祖先集合
    HashTable ancO;
    ht_init(&ancO, 503);
    collect_ancestors(ours, &ancO);

    // 从 theirs 出发 BFS，遇到的第一个共同祖先即 Merge Base
    HashTable visited;
    ht_init(&visited, 503);
    std::queue<CommitNode*> q;
    q.push(theirs);
    ht_put(&visited, theirs->id, HASH_OBJ_COMMIT, "", 0, theirs);

    CommitNode* base = NULL;
    while (!q.empty()) {
        CommitNode* cur = q.front();
        q.pop();
        if (ht_find(&ancO, cur->id)) { base = cur; break; }
        if (cur->p1Node && !ht_find(&visited, cur->p1Node->id)) {
            ht_put(&visited, cur->p1Node->id, HASH_OBJ_COMMIT, "", 0, cur->p1Node);
            q.push(cur->p1Node);
        }
        if (cur->p2Node && !ht_find(&visited, cur->p2Node->id)) {
            ht_put(&visited, cur->p2Node->id, HASH_OBJ_COMMIT, "", 0, cur->p2Node);
            q.push(cur->p2Node);
        }
    }

    if (base) snprintf(outBaseId, 33, "%s", base->id);
    ht_free(&ancO);
    ht_free(&visited);
    return base != NULL;
}

static bool chunks_equal(const TextLine* A, int aStart, int aEnd, const TextLine* B, int bStart, int bEnd) {
    int lenA = aEnd - aStart;
    int lenB = bEnd - bStart;
    if (lenA != lenB) return false;
    for (int k = 0; k < lenA; ++k) {
        if (!lines_match(&A[aStart + k], &B[bStart + k])) return false;
    }
    return true;
}

static void three_way_merge_file(const char* filePath, const char* oursLabel, const char* theirsLabel,
                                 const Str* baseBytes, const Str* oursBytes, const Str* theirsBytes,
                                 Str* outMergedBytes, ConflictBlock** ioConflicts, int* ioConflictCount) {
    TextLine *bLines = NULL, *oLines = NULL, *tLines = NULL;
    int nb = 0, no = 0, nt = 0;
    split_lines(baseBytes, &bLines, &nb);
    split_lines(oursBytes, &oLines, &no);
    split_lines(theirsBytes, &tLines, &nt);

    int* matchO = (nb > 0) ? (int*)malloc(sizeof(int) * (size_t)nb) : NULL;
    int* matchT = (nb > 0) ? (int*)malloc(sizeof(int) * (size_t)nb) : NULL;
    if (nb > 0) {
        compute_lcs_alignment(bLines, nb, oLines, no, matchO);
        compute_lcs_alignment(bLines, nb, tLines, nt, matchT);
    }

    int prevB = -1, prevO = -1, prevT = -1;
    // 以三方均匹配的行作为同步锚点，逐区间合并，末尾多跑一次到哨兵 (nb, no, nt)
    for (int bi = 0; bi <= nb; ++bi) {
        bool isSync = (bi == nb) || (matchO[bi] != -1 && matchT[bi] != -1);
        if (!isSync) continue;

        int nextB = bi;
        int nextO = (bi == nb) ? no : matchO[bi];
        int nextT = (bi == nb) ? nt : matchT[bi];

        int bStart = prevB + 1, bEnd = nextB;
        int oStart = prevO + 1, oEnd = nextO;
        int tStart = prevT + 1, tEnd = nextT;

        bool hasGap = (bStart < bEnd) || (oStart < oEnd) || (tStart < tEnd);
        if (hasGap) {
            if (chunks_equal(oLines, oStart, oEnd, tLines, tStart, tEnd)) {
                for (int k = oStart; k < oEnd; ++k) {
                    str_append(outMergedBytes, oLines[k].text);
                    str_append_char(outMergedBytes, '\n');
                }
            } else if (chunks_equal(oLines, oStart, oEnd, bLines, bStart, bEnd)) {
                // 仅传入分支修改
                for (int k = tStart; k < tEnd; ++k) {
                    str_append(outMergedBytes, tLines[k].text);
                    str_append_char(outMergedBytes, '\n');
                }
            } else if (chunks_equal(tLines, tStart, tEnd, bLines, bStart, bEnd)) {
                // 仅当前分支修改
                for (int k = oStart; k < oEnd; ++k) {
                    str_append(outMergedBytes, oLines[k].text);
                    str_append_char(outMergedBytes, '\n');
                }
            } else {
                // 双方在同一区间发生不同修改 -> 触发冲突标记
                str_append(outMergedBytes, "<<<<<<< ");
                str_append(outMergedBytes, oursLabel);
                str_append_char(outMergedBytes, '\n');
                for (int k = oStart; k < oEnd; ++k) {
                    str_append(outMergedBytes, oLines[k].text);
                    str_append_char(outMergedBytes, '\n');
                }
                str_append(outMergedBytes, "=======\n");
                for (int k = tStart; k < tEnd; ++k) {
                    str_append(outMergedBytes, tLines[k].text);
                    str_append_char(outMergedBytes, '\n');
                }
                str_append(outMergedBytes, ">>>>>>> ");
                str_append(outMergedBytes, theirsLabel);
                str_append_char(outMergedBytes, '\n');

                int idx = *ioConflictCount;
                *ioConflicts = (ConflictBlock*)realloc(*ioConflicts, sizeof(ConflictBlock) * (size_t)(idx + 1));
                ConflictBlock* cb = &(*ioConflicts)[idx];
                memset(cb, 0, sizeof(ConflictBlock));
                snprintf(cb->filePath, sizeof(cb->filePath), "%s", filePath);
                cb->startLineInBase = bStart + 1;
                cb->endLineInBase = bEnd;
                strvec_init(&cb->oursLines);
                strvec_init(&cb->theirsLines);
                for (int k = oStart; k < oEnd; ++k) strvec_push(&cb->oursLines, oLines[k].text);
                for (int k = tStart; k < tEnd; ++k) strvec_push(&cb->theirsLines, tLines[k].text);
                (*ioConflictCount)++;
            }
        }

        if (bi < nb) {
            str_append(outMergedBytes, bLines[bi].text);
            str_append_char(outMergedBytes, '\n');
        }
        prevB = nextB;
        prevO = nextO;
        prevT = nextT;
    }

    if (matchO) free(matchO);
    if (matchT) free(matchT);
    free_lines(bLines, nb);
    free_lines(oLines, no);
    free_lines(tLines, nt);
}

bool execute_merge(const char* repoRoot, const char* targetBranch, MergeSummary* outSummary, Str* errMsg) {
    memset(outSummary, 0, sizeof(MergeSummary));
    strvec_init(&outSummary->autoMergedFiles);

    // 若工作区有未提交修改，禁止直接 merge 以防止覆盖未保存工作
    StatusItem* stItems = NULL;
    int stCnt = 0;
    repo_collect_status(repoRoot, &stItems, &stCnt);
    if (stCnt > 0) {
        if (errMsg) str_set(errMsg, "Please commit or clean local changes before merging");
        free(stItems);
        return false;
    }
    free(stItems);

    bool isBr = false;
    char curBranch[64], oursId[33], theirsId[33];
    repo_get_head(repoRoot, &isBr, curBranch, oursId);
    if (!isBr) {
        if (errMsg) str_set(errMsg, "Cannot merge onto detached HEAD");
        return false;
    }
    if (!repo_read_branch(repoRoot, targetBranch, theirsId) || theirsId[0] == '\0') {
        if (errMsg) str_set(errMsg, "Target branch not found or has no commits");
        return false;
    }
    snprintf(outSummary->targetId, 33, "%s", theirsId);

    CommitDAG dag;
    dag_init(&dag);
    dag_load(repoRoot, &dag);
    dag_compute_layout(&dag);

    char baseId[33];
    if (!find_dag_merge_base(&dag, oursId, theirsId, baseId)) {
        if (errMsg) str_set(errMsg, "No common ancestor found between branches");
        dag_free(&dag);
        return false;
    }
    snprintf(outSummary->baseId, 33, "%s", baseId);

    // 情况 1：target 已是当前祖先 -> 无需合并
    if (strcmp(baseId, theirsId) == 0) {
        snprintf(outSummary->mode, sizeof(outSummary->mode), "up-to-date");
        dag_free(&dag);
        return true;
    }

    // 情况 2：ours 是 target 的祖先 -> Fast-Forward
    if (strcmp(baseId, oursId) == 0) {
        if (!repo_checkout_commit(repoRoot, theirsId, curBranch, errMsg)) {
            dag_free(&dag);
            return false;
        }
        repo_write_branch(repoRoot, curBranch, theirsId);
        snprintf(outSummary->mode, sizeof(outSummary->mode), "fast-forward");
        dag_free(&dag);
        return true;
    }

    // 情况 3：真正分叉 -> 加载三棵树并执行文件级+行级三方合并
    HashTable baseMap, oursMap, theirsMap, allFiles, objTable, newIndex;
    ht_init(&baseMap, 1009);
    ht_init(&oursMap, 1009);
    ht_init(&theirsMap, 1009);
    ht_init(&allFiles, 1009);
    ht_init(&objTable, 1009);
    ht_init(&newIndex, 1009);

    repo_load_commit_tree_map(repoRoot, baseId, &baseMap);
    repo_load_commit_tree_map(repoRoot, oursId, &oursMap);
    repo_load_commit_tree_map(repoRoot, theirsId, &theirsMap);
    scan_objects_into_table(repoRoot, &objTable, NULL, NULL, NULL);

    for (int b = 0; b < baseMap.bucketCount; ++b)
        for (HashEntry* e = baseMap.buckets[b]; e; e = e->next) ht_put(&allFiles, e->key, 0, "", 0, NULL);
    for (int b = 0; b < oursMap.bucketCount; ++b)
        for (HashEntry* e = oursMap.buckets[b]; e; e = e->next) ht_put(&allFiles, e->key, 0, "", 0, NULL);
    for (int b = 0; b < theirsMap.bucketCount; ++b)
        for (HashEntry* e = theirsMap.buckets[b]; e; e = e->next) ht_put(&allFiles, e->key, 0, "", 0, NULL);

    for (int b = 0; b < allFiles.bucketCount; ++b) {
        for (HashEntry* f = allFiles.buckets[b]; f; f = f->next) {
            HashEntry* bE = ht_find(&baseMap, f->key);
            HashEntry* oE = ht_find(&oursMap, f->key);
            HashEntry* tE = ht_find(&theirsMap, f->key);

            const char* bH = bE ? bE->value : "";
            const char* oH = oE ? oE->value : "";
            const char* tH = tE ? tE->value : "";

            char fullPath[512];
            snprintf(fullPath, sizeof(fullPath), "%s/%s", repoRoot, f->key);

            if (strcmp(oH, tH) == 0 || strcmp(tH, bH) == 0) {
                // 保持 Ours（若 Ours 已删除则无需入 index）
                if (oE) ht_put(&newIndex, f->key, HASH_PATH_MAPPING, oH, oE->sizeVal, NULL);
            } else if (strcmp(oH, bH) == 0) {
                // 仅 Theirs 发生修改或删除 -> 自动采纳 Theirs
                if (tE) {
                    Str bytes;
                    str_init(&bytes);
                    object_read_blob(repoRoot, tH, &bytes);
                    write_entire_file(fullPath, bytes.data, bytes.len);
                    ht_put(&newIndex, f->key, HASH_PATH_MAPPING, tH, bytes.len, NULL);
                    str_free(&bytes);
                } else {
                    remove_file_path(fullPath);
                }
                strvec_push(&outSummary->autoMergedFiles, f->key);
            } else {
                // 双方均有改动（含文本修改对比）
                Str baseBytes, oursBytes, theirsBytes, mergedBytes;
                str_init(&baseBytes);
                str_init(&oursBytes);
                str_init(&theirsBytes);
                str_init(&mergedBytes);

                if (bE) object_read_blob(repoRoot, bH, &baseBytes);
                if (oE) object_read_blob(repoRoot, oH, &oursBytes);
                if (tE) object_read_blob(repoRoot, tH, &theirsBytes);

                int beforeConflicts = outSummary->conflictCount;
                three_way_merge_file(f->key, curBranch, targetBranch, &baseBytes, &oursBytes, &theirsBytes,
                                     &mergedBytes, &outSummary->conflicts, &outSummary->conflictCount);

                write_entire_file(fullPath, mergedBytes.data, mergedBytes.len);

                if (outSummary->conflictCount == beforeConflicts) {
                    // 无冲突自动合并：写入新 Blob 并记入暂存区
                    char newBlob[33];
                    bool d = false;
                    object_write_blob(repoRoot, &objTable, mergedBytes.data, mergedBytes.len, newBlob, &d);
                    ht_put(&newIndex, f->key, HASH_PATH_MAPPING, newBlob, mergedBytes.len, NULL);
                    strvec_push(&outSummary->autoMergedFiles, f->key);
                } else {
                    // 存在冲突：暂保留 Ours 指针到 index，待用户解决后重新 add
                    if (oE) ht_put(&newIndex, f->key, HASH_PATH_MAPPING, oH, oE->sizeVal, NULL);
                }

                str_free(&baseBytes);
                str_free(&oursBytes);
                str_free(&theirsBytes);
                str_free(&mergedBytes);
            }
        }
    }

    repo_save_index(repoRoot, &newIndex);

    if (outSummary->conflictCount > 0) {
        // 写入 MERGE_HEAD 挂起合并流程
        char mhPath[512];
        snprintf(mhPath, sizeof(mhPath), "%s/.minigit/MERGE_HEAD", repoRoot);
        char line[64];
        snprintf(line, sizeof(line), "%s\n", theirsId);
        write_entire_file(mhPath, line, strlen(line));
        snprintf(outSummary->mode, sizeof(outSummary->mode), "conflict");
    } else {
        // 无任何冲突：直接生成带双父节点的 Merge Commit
        char msg[128];
        snprintf(msg, sizeof(msg), "Merge branch '%s' into %s", targetBranch, curBranch);
        char newCid[33], newTree[33];
        int td = 0;
        if (!dag_create_commit(repoRoot, msg, theirsId, newCid, newTree, &td, errMsg)) {
            ht_free(&baseMap); ht_free(&oursMap); ht_free(&theirsMap);
            ht_free(&allFiles); ht_free(&objTable); ht_free(&newIndex);
            dag_free(&dag);
            return false;
        }
        snprintf(outSummary->mode, sizeof(outSummary->mode), "merged");
    }

    ht_free(&baseMap); ht_free(&oursMap); ht_free(&theirsMap);
    ht_free(&allFiles); ht_free(&objTable); ht_free(&newIndex);
    dag_free(&dag);
    return true;
}
