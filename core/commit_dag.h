/**
 * ============================================================================
 * commit_dag.h —— 提交历史（线性链表）+ 分支管理
 * ============================================================================
 *
 * 数据结构：每个 CommitNode 记录一个提交，用 parent1 指针指向父提交，
 *           所有提交构成一条线性历史链（每个提交只有一个父提交）。
 *
 * 分支管理：BranchRef 单链表记录各分支名 -> 其最新 commit id 的映射，
 *           实际指针持久化在 refs/heads/<branch> 文件里。
 * ============================================================================
 */
#ifndef MINIGIT_COMMIT_DAG_H
#define MINIGIT_COMMIT_DAG_H

#include "common.h"
#include "hash_table.h"
#include "merkle_tree.h"
#include "repo_store.h"

/**
 * @brief 提交节点（线性历史，只有一个父提交）
 */
struct CommitNode {
    char id[17];             // Commit 自身哈希
    char treeHash[17];       // 根 Merkle Tree 哈希
    char parent1[17];        // 父提交哈希（无则为空）
    long long timestamp;     // Unix 时间戳
    char message[256];       // 提交说明
    int fileCount;           // 本次提交包含的文件数量

    CommitNode* nextInPool;  // 全局提交单链表指针
};

/**
 * @brief 分支游标链表节点
 */
struct BranchRef {
    char name[64];
    char commitId[17];
    BranchRef* next;
};

/**
 * @brief 提交历史容器
 */
struct CommitDAG {
    CommitNode* headPool;    // 全部 Commit 链表头
    int commitCount;
    HashTable commitMap;     // commit_id -> CommitNode*
    BranchRef* branches;     // 分支链表头
};

void dag_init(CommitDAG* dag);
void dag_free(CommitDAG* dag);

/**
 * @brief 从 .minigit/objects 与 refs/heads 加载全部提交及分支指针
 */
bool dag_load(const char* repoRoot, CommitDAG* dag);

/**
 * @brief 扫描工作区生成 Merkle 树与新 Commit 对象，并前移分支指针
 */
bool dag_create_commit(const char* repoRoot, const char* message,
                       char outCommitId[17], char outTreeHash[17], Str* errMsg);

/**
 * @brief 创建新分支（指向当前 HEAD Commit）
 */
bool dag_create_branch(const char* repoRoot, const char* branchName, Str* errMsg);

#endif // MINIGIT_COMMIT_DAG_H
