/**
 * ============================================================================
 * hash_table.cpp —— 链地址法哈希表实现（模块总览见 hash_table.h 顶部注释）
 * ============================================================================
 * 实现要点：
 *   - ht_index：对 key 做 FNV-1a(64) 再对桶长取模定位桶下标；
 *   - ht_put：键已存在则原地覆盖 value/size/payload 并返回 false（不新增）；
 *             否则新节点头插法挂到桶链，且「桶原本非空」时 collisionCount++，
 *             用于记录发生桶内碰撞的累计次数（前端透视面板展示）；
 *   - ht_remove：摘链并释放 key 与节点；payload 为外部对象指针，不在本层释放。
 *   - 平均查找 O(1)，最坏（全碰撞）退化为 O(n)。
 * ============================================================================
 */
#include "hash_table.h"

/**
 * @brief 计算字符串键对应的桶下标（FNV-1a 模桶长）
 */
static int ht_index(const HashTable* ht, const char* key) {
    uint64_t h = fnv1a_64_seed(key, strlen(key), 14695981039346656037ULL);
    return (int)(h % (uint64_t)ht->bucketCount);
}

void ht_init(HashTable* ht, int bucketCount) {
    ht->bucketCount = (bucketCount > 0) ? bucketCount : 1009;
    ht->itemCount = 0;
    ht->collisionCount = 0;
    ht->buckets = (HashEntry**)calloc((size_t)ht->bucketCount, sizeof(HashEntry*));
}

void ht_free(HashTable* ht) {
    if (!ht->buckets) return;
    for (int i = 0; i < ht->bucketCount; ++i) {
        HashEntry* cur = ht->buckets[i];
        while (cur) {
            HashEntry* nxt = cur->next;
            if (cur->key) free(cur->key);
            free(cur);
            cur = nxt;
        }
    }
    free(ht->buckets);
    ht->buckets = NULL;
    ht->bucketCount = 0;
    ht->itemCount = 0;
    ht->collisionCount = 0;
}

HashEntry* ht_find(const HashTable* ht, const char* key) {
    if (!ht || !ht->buckets || !key) return NULL;
    int idx = ht_index(ht, key);
    HashEntry* cur = ht->buckets[idx];
    while (cur) {
        if (strcmp(cur->key, key) == 0) {
            return cur;
        }
        cur = cur->next;
    }
    return NULL;
}

bool ht_put(HashTable* ht, const char* key, int type, const char* value, size_t sizeVal, void* payload) {
    if (!ht || !ht->buckets || !key) return false;
    int idx = ht_index(ht, key);
    HashEntry* cur = ht->buckets[idx];
    while (cur) {
        if (strcmp(cur->key, key) == 0) {
            // 键已存在则原地覆盖字段
            cur->type = type;
            if (value) {
                snprintf(cur->value, sizeof(cur->value), "%s", value);
            } else {
                cur->value[0] = '\0';
            }
            cur->sizeVal = sizeVal;
            cur->payload = payload;
            return false; // 未新增键
        }
        cur = cur->next;
    }

    // 桶非空时记录一次哈希碰撞
    if (ht->buckets[idx] != NULL) {
        ht->collisionCount++;
    }

    HashEntry* node = (HashEntry*)calloc(1, sizeof(HashEntry));
    size_t klen = strlen(key);
    node->key = (char*)malloc(klen + 1);
    memcpy(node->key, key, klen + 1);
    node->type = type;
    if (value) {
        snprintf(node->value, sizeof(node->value), "%s", value);
    }
    node->sizeVal = sizeVal;
    node->payload = payload;

    // 头插法加入冲突链
    node->next = ht->buckets[idx];
    ht->buckets[idx] = node;
    ht->itemCount++;
    return true;
}

bool ht_remove(HashTable* ht, const char* key) {
    if (!ht || !ht->buckets || !key) return false;
    int idx = ht_index(ht, key);
    HashEntry* cur = ht->buckets[idx];
    HashEntry* prev = NULL;
    while (cur) {
        if (strcmp(cur->key, key) == 0) {
            if (prev) prev->next = cur->next;
            else ht->buckets[idx] = cur->next;
            free(cur->key);
            free(cur);
            ht->itemCount--;
            return true;
        }
        prev = cur;
        cur = cur->next;
    }
    return false;
}
