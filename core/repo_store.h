/**
 * ============================================================================
 * repo_store.h —— 仓库存储与工作区操作（init / index / status / add / checkout）
 * ============================================================================
 *
 * 负责管理 .minigit/ 目录结构与「工作区 <-> 版本库」之间的文件流转：
 *
 *   - 元数据文件：HEAD（符号引用或游离 commit id）、MERGE_HEAD（合并挂起标记）、
 *                 refs/heads/<branch>（各分支游标）、index（暂存区）。
 *   - index 暂存区：每行 "<相对路径>\t<blob_hash>\t<字节数>"，用哈希表在内存中表示。
 *
 * 核心操作：
 *   add      —— 读文件算指纹、去重写 Blob、更新 index（含暂存删除）；
 *   status   —— HEAD / index / 工作区 三态比对，识别 6 类状态；
 *   checkout —— 由 C++ 内核直接把目标 Tree 还原到工作区，
 *              含「脏工作区安全检查」防止覆盖未提交修改，及旧文件清理。
 *
 * 设计边界：工作区文件的版本还原（新增/覆盖/删除）全部由 C++ 内核完成，
 *           Python 层只负责把网页编辑器内容写回工作区。
 * ============================================================================
 */
#ifndef MINIGIT_REPO_STORE_H
#define MINIGIT_REPO_STORE_H

#include "common.h"
#include "hash_table.h"
#include "merkle_tree.h"

/**
 * @brief 文件状态条目，用于 status 命令输出与前端状态角标展示
 */
struct StatusItem {
    char path[256];
    char state[32]; // "untracked", "modified", "deleted", "staged_add", "staged_mod", "staged_del"
};

bool repo_is_initialized(const char* repoRoot);
bool repo_init(const char* repoRoot, Str* errMsg);

/**
 * @brief 读取当前 HEAD（符号引用指向分支，或游离 Commit ID）
 */
bool repo_get_head(const char* repoRoot, bool* outIsBranch, char outBranchName[64], char outCommitId[33]);
bool repo_set_head_branch(const char* repoRoot, const char* branchName);
bool repo_set_head_detached(const char* repoRoot, const char* commitId);
bool repo_read_branch(const char* repoRoot, const char* branchName, char outCommitId[33]);
bool repo_write_branch(const char* repoRoot, const char* branchName, const char* commitId);

/**
 * @brief 读写 .minigit/index 暂存区文件（映射关系：相对路径 -> blobHash）
 */
bool repo_load_index(const char* repoRoot, HashTable* outIndexTable);
bool repo_save_index(const char* repoRoot, const HashTable* indexTable);

/**
 * @brief 将文件改动或删除暂存到 index（支持 add . 或单文件路径）
 */
bool repo_add(const char* repoRoot, const char* targetPath, int* outAddedCount,
              int* outRemovedCount, int* outDedupHits, Str* errMsg);

/**
 * @brief 从任意 Commit ID 读出其根树哈希并展开为路径哈希表
 */
bool repo_load_commit_tree_map(const char* repoRoot, const char* commitId, HashTable* outMap);

/**
 * @brief 计算工作区与 index、HEAD 的三态差异（识别新增/修改/删除/已暂存）
 */
void repo_collect_status(const char* repoRoot, StatusItem** outItems, int* outCount);

/**
 * @brief 由 C++ 内核直接将目标 Tree 还原至工作区（含脏工作区安全校验与旧文件清理）
 */
bool repo_checkout_commit(const char* repoRoot, const char* targetCommitId, const char* branchNameOrNull,
                          Str* errMsg);

#endif // MINIGIT_REPO_STORE_H
