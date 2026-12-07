/**
 * ============================================================================
 * diff_merge.h —— 行级 Diff 与三方合并（严蔚敏第 4 章「串」延伸 + 第 7 章「图」）
 * ============================================================================
 *
 * 本模块是本项目算法密度最高的部分，包含三个核心算法：
 *
 *   1. 行级 LCS Diff（最长公共子序列）——
 *      把文件按行切分，每行预计算 64 位 FNV-1a 指纹，使 LCS 动态规划的
 *      逐字符判等降为 O(1) 整数比较；复杂度 O(mn)（m,n 为行数）。
 *
 *   2. DAG Merge Base（最近公共祖先）——
 *      收集 ours 的全部祖先集合，再从 theirs 出发 BFS，
 *      遇到的第一个共同祖先即为 Merge Base。
 *
 *   3. 三方合并（3-Way Merge）——
 *      文件级先用 blob 哈希快速判断「仅一方改动」，只有双方都改动同一文件
 *      才下沉到行级：以 Base 与两分支的 LCS 对齐锚点切分区间，
 *      区间内「ours==base 取 theirs」「theirs==base 取 ours」「都改且不同 → 冲突」。
 *
 * 冲突结果写入工作区文件（<<<<<<< / ======= / >>>>>>> 标记），
 * 并写 MERGE_HEAD 挂起，待用户解决后 merge --continue 生成双父合并提交。
 * ============================================================================
 */
#ifndef MINIGIT_DIFF_MERGE_H
#define MINIGIT_DIFF_MERGE_H

#include "common.h"
#include "commit_dag.h"

/**
 * @brief 带 64 位整数行指纹的文本行结构（加速 LCS 判等）
 */
struct TextLine {
    char* text;
    uint64_t hash;
};

enum DiffType {
    DIFF_KEEP = 0,
    DIFF_DEL = 1,
    DIFF_ADD = 2
};

struct DiffHunk {
    DiffType type;
    int oldLineNo;
    int newLineNo;
    char* content;
};

struct ConflictBlock {
    char filePath[256];
    int startLineInBase;
    int endLineInBase;
    StrVec oursLines;
    StrVec theirsLines;
};

struct MergeSummary {
    char mode[32];        // "up-to-date", "fast-forward", "merged", "conflict"
    char baseId[33];
    char targetId[33];
    ConflictBlock* conflicts;
    int conflictCount;
    StrVec autoMergedFiles;
};

void diff_hunks_free(DiffHunk* hunks, int count);
void merge_summary_free(MergeSummary* ms);

/**
 * @brief 行级 LCS Diff 算法（严蔚敏第 4 章串比较延伸，利用行哈希 O(1) 判等）
 */
void compute_line_diff(const Str* oldBytes, const Str* newBytes, DiffHunk** outHunks, int* outCount);

/**
 * @brief 在 Commit DAG 上寻找 Merge Base（收集一方祖先，从另一方 BFS 找第一个公共祖先）
 */
bool find_dag_merge_base(const CommitDAG* dag, const char* oursId, const char* theirsId, char outBaseId[33]);

/**
 * @brief 执行完整分支合并（支持 Fast-Forward 与行级三方合并及冲突写盘）
 */
bool execute_merge(const char* repoRoot, const char* targetBranch, MergeSummary* outSummary, Str* errMsg);

#endif // MINIGIT_DIFF_MERGE_H
