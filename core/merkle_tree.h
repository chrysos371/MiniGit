/**
 * ============================================================================
 * merkle_tree.h —— Merkle 目录快照树 + 三类对象持久化（严蔚敏第 6 章「树」）
 * ============================================================================
 *
 * 数据结构：孩子-兄弟链表表示法（firstChild / nextSibling），
 *           把扁平的 index 暂存区重建为层级目录树。
 *
 * 核心算法：后序遍历自底向上计算目录哈希（Merkle Hash）——
 *           目录节点的哈希 = 对「排序后的子节点(类型,哈希,名字)序列」算指纹。
 *           由于兄弟链表始终按字典序有序，哈希是确定性的；
 *           落盘前先查哈希表，若已存在相同 Tree 哈希则整棵子树直接复用
 *           （实现「未改动子目录零冗余」的去重效果）。
 *
 * 对象文件三类格式（存于 .minigit/objects/<32位hash>）：
 *   Blob   = "blob <字节数>\n" + 原始字节流（按长度精确读回，可含任意 \n/\0）
 *   Tree   = "tree\n" + 若干行 "<blob|tree> <hash> <名字>"（行分隔，读至 EOF）
 *   Commit = "tree <hash>\nparent1 ..\nparent2 ..\ntime ..\nfiles ..\nmsg .."
 * ============================================================================
 */
#ifndef MINIGIT_MERKLE_TREE_H
#define MINIGIT_MERKLE_TREE_H

#include "common.h"
#include "hash_table.h"

/**
 * @brief Merkle 目录快照树节点（严蔚敏第 6 章 孩子-兄弟链表表示法）
 */
struct TreeNode {
    char name[128];         // 文件名或目录名（纯 ASCII 且无空格）
    bool isDir;             // true=目录(Tree)，false=文件(Blob)
    char hash[33];          // 32 位十六进制指纹 + '\0'
    size_t sizeVal;         // 文件字节大小（目录为 0）
    TreeNode* firstChild;   // 第一个孩子节点
    TreeNode* nextSibling;  // 下一个兄弟节点
};

TreeNode* tree_create_node(const char* name, bool isDir);
void tree_free(TreeNode* root);

/**
 * @brief 按相对路径向孩子-兄弟树插入一个文件叶子节点（按字典序维护兄弟链表）
 */
void tree_insert_file(TreeNode* root, const char* relPath, const char* blobHash, size_t sizeVal);

/**
 * @brief 将 Blob 内容写入 .minigit/objects/（查重跳过已存在对象）
 */
bool object_write_blob(const char* repoRoot, HashTable* objTable, const char* content, size_t len,
                       char outHash[33], bool* outDedupHit);

/**
 * @brief 从 .minigit/objects/<blobHash> 精确读取 content_size 字节的 Blob 正文
 */
bool object_read_blob(const char* repoRoot, const char* blobHash, Str* outBytes);

/**
 * @brief 后序遍历计算并持久化 Merkle 树节点哈希（子树哈希相同自动去重）
 */
bool tree_compute_and_save(const char* repoRoot, HashTable* objTable, TreeNode* node, int* outDedupHits);

/**
 * @brief 从 .minigit/objects/<treeHash> 递归反序列化整棵孩子-兄弟目录树（按行读至 EOF）
 */
TreeNode* tree_load_from_hash(const char* repoRoot, const char* treeHash);

/**
 * @brief 将孩子-兄弟目录树扁平展开为 <相对路径 -> blobHash> 哈希表，便于 O(1) 状态比对
 */
void tree_flatten_to_map(const TreeNode* node, const char* prefix, HashTable* outMap);

/**
 * @brief 扫描 .minigit/objects/ 目录构建内存对象索引表，并统计桶冲突与去重情况
 */
void scan_objects_into_table(const char* repoRoot, HashTable* objTable, int* outBlobCount,
                             int* outTreeCount, int* outCommitCount);

#endif // MINIGIT_MERKLE_TREE_H
