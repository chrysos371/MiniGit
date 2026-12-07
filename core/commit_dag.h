/**
 * ============================================================================
 * commit_dag.h —— 提交历史有向无环图（DAG）+ 分支管理（严蔚敏第 7 章「图」）
 * ============================================================================
 *
 * 数据结构：邻接表思想 —— 每个 CommitNode 用 p1Node/p2Node 指针直接指向父提交，
 *           支持「单父普通提交」与「双父合并提交（Merge Commit）」。
 *
 * 核心算法：
 *   1. 拓扑排序 —— 保证「子提交在上、父提交在下」，用于确定前端纵向行号 row；
 *   2. 启发式泳道分配（Heuristic Lane Assignment）——
 *      主父继承当前泳道（主线笔直），次父开新空闲泳道（分叉），
 *      据此算出每个提交的 lane 列号，前端据此画「地铁线」DAG。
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
 * @brief 提交历史有向无环图（DAG）节点（严蔚敏第 7 章 邻接表思想）
 */
struct CommitNode {
    char id[33];             // Commit 自身 32 位哈希
    char treeHash[33];       // 根 Merkle Tree 哈希
    char parent1[33];        // 主父提交哈希（无则为空）
    char parent2[33];        // 合并父提交哈希（仅 Merge Commit 有效）
    long long timestamp;     // Unix 时间戳
    char message[256];       // 提交说明
    int logicalFileCount;    // 本次提交包含的逻辑文件数量（用于统计去重率）

    CommitNode* p1Node;      // 内存邻接指针：主父提交
    CommitNode* p2Node;      // 内存邻接指针：次父提交
    CommitNode* nextInPool;  // 全局提交单链表指针

    // 图遍历与启发式泳道排版字段
    int topoOrder;           // 拓扑排序序号（子提交序号小于父提交）
    int row;                 // 前端展示行号
    int lane;                // 启发式泳道列号（0, 1, 2...）
};

/**
 * @brief 分支游标链表节点
 */
struct BranchRef {
    char name[64];
    char commitId[33];
    BranchRef* next;
};

/**
 * @brief 完整提交图容器
 */
struct CommitDAG {
    CommitNode* headPool;    // 全部 Commit 链表头
    CommitNode** ordered;    // 拓扑排序后的 Commit 指针数组
    int commitCount;
    HashTable commitMap;     // commit_id -> CommitNode*
    BranchRef* branches;     // 分支链表头
};

void dag_init(CommitDAG* dag);
void dag_free(CommitDAG* dag);

/**
 * @brief 从 .minigit/objects 与 refs/heads 加载整张 Commit DAG 及分支指针
 */
bool dag_load(const char* repoRoot, CommitDAG* dag);

/**
 * @brief 计算拓扑排序（子节点优先）并运行启发式泳道分配算法
 */
void dag_compute_layout(CommitDAG* dag);

/**
 * @brief 基于当前暂存区生成 Merkle 树与新 Commit 对象，并前移分支指针
 */
bool dag_create_commit(const char* repoRoot, const char* message, const char* parent2OrNull,
                       char outCommitId[33], char outTreeHash[33], int* outTreeDedupHits, Str* errMsg);

/**
 * @brief 创建新分支（指向当前 HEAD Commit）
 */
bool dag_create_branch(const char* repoRoot, const char* branchName, Str* errMsg);

#endif // MINIGIT_COMMIT_DAG_H
