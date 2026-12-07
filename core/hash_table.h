/**
 * ============================================================================
 * hash_table.h —— 手写链地址法哈希表（严蔚敏第 9 章「查找·散列表」）
 * ============================================================================
 *
 * 用途：全工程的两大索引核心 ——
 *   1. 对象索引：以「32 位十六进制内容指纹」为键，索引 Blob/Tree/Commit 对象，
 *      实现内容寻址去重（写盘前先查表，命中则跳过）。
 *   2. 路径映射：以「相对路径」为键，映射到对应 blob 哈希（index 暂存区、
 *      HEAD 树展开、工作区状态比对等场景）。
 *
 * 实现要点：
 *   - 哈希函数：FNV-1a（64 位）对键取模桶长（桶长取质数 1009 降低聚集）；
 *   - 冲突处理：链地址法（头插法挂单链表），平均查找 O(1)；
 *   - 键为动态分配的 char*，同时兼容定长哈希键与变长路径键；
 *   - collisionCount 记录「插入时发生桶内碰撞」的累计次数，供前端透视面板展示。
 * ============================================================================
 */
#ifndef MINIGIT_HASH_TABLE_H
#define MINIGIT_HASH_TABLE_H

#include "common.h"

/**
 * @brief 对象与路径映射类型枚举
 */
enum HashEntryType {
    HASH_OBJ_BLOB = 0,
    HASH_OBJ_TREE = 1,
    HASH_OBJ_COMMIT = 2,
    HASH_PATH_MAPPING = 3
};

/**
 * @brief 手写链地址法哈希表节点（严蔚敏第 9 章）
 * @note key 采用动态分配，同时支持 32 位对象 Hash 与最长 255 字节路径键
 */
struct HashEntry {
    char* key;          // 键字符串
    int type;           // 节点类型
    char value[64];     // 常用短值缓存（如对象类型或路径对应的 32 位 Hash）
    size_t sizeVal;     // 附加大小信息（如文件字节数）
    void* payload;      // 可选指向外部内存结构体（由外部管理或仅作指针引用）
    HashEntry* next;    // 冲突拉链指针
};

/**
 * @brief 手写链地址法哈希表
 */
struct HashTable {
    HashEntry** buckets; // 桶数组
    int bucketCount;     // 桶容量（建议质数，如 1009）
    int itemCount;       // 当前存储元素个数
    int collisionCount;  // 插入时发生桶内碰撞的累计次数（用于底层透视面板）
};

void ht_init(HashTable* ht, int bucketCount);
void ht_free(HashTable* ht);
HashEntry* ht_find(const HashTable* ht, const char* key);
bool ht_put(HashTable* ht, const char* key, int type, const char* value, size_t sizeVal, void* payload);
bool ht_remove(HashTable* ht, const char* key);

#endif // MINIGIT_HASH_TABLE_H
