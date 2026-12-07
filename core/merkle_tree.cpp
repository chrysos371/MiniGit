/**
 * ============================================================================
 * merkle_tree.cpp —— Merkle 树与对象持久化实现（模块总览见 merkle_tree.h）
 * ============================================================================
 * 实现要点：
 *   - tree_insert_file 按 '/' 切分路径逐级 find_or_insert_child，
 *     兄弟链表始终保持字典序有序（strcmp 比较），保证目录哈希的确定性；
 *   - tree_compute_and_save 后序遍历：先递归所有子目录算出其哈希，
 *     再按「类型 哈希 名字」逐行拼接子节点序列算本目录哈希，落盘前查重，
 *     哈希已存在则整棵子树复用（实现「未改动子目录零冗余」去重）；
 *   - object_read_blob 按 "blob <size>\n" 头部精确读回 body，支持二进制内容；
 *   - classify_and_insert_object 靠首行区分三类对象：
 *       "blob "   -> Blob 对象
 *       "tree "   -> Commit 对象（首行 "tree <hash>"）
 *       "tree\n"  -> Tree 对象（首行单独一个 "tree"）
 * ============================================================================
 */
#include "merkle_tree.h"

#include <io.h>

TreeNode* tree_create_node(const char* name, bool isDir) {
    TreeNode* node = (TreeNode*)calloc(1, sizeof(TreeNode));
    snprintf(node->name, sizeof(node->name), "%s", name ? name : "");
    node->isDir = isDir;
    node->hash[0] = '\0';
    node->sizeVal = 0;
    node->firstChild = NULL;
    node->nextSibling = NULL;
    return node;
}

void tree_free(TreeNode* root) {
    if (!root) return;
    tree_free(root->firstChild);
    tree_free(root->nextSibling);
    free(root);
}

/**
 * @brief 在父目录的子节点链表中按字典序查找或创建子节点
 */
static TreeNode* find_or_insert_child(TreeNode* parent, const char* name, bool isDir) {
    TreeNode* prev = NULL;
    TreeNode* cur = parent->firstChild;
    while (cur) {
        int cmp = strcmp(cur->name, name);
        if (cmp == 0) {
            return cur;
        }
        if (cmp > 0) {
            break; // 保持兄弟链表有序，确保 Merkle 哈希确定性
        }
        prev = cur;
        cur = cur->nextSibling;
    }

    TreeNode* node = tree_create_node(name, isDir);
    node->nextSibling = cur;
    if (prev) prev->nextSibling = node;
    else parent->firstChild = node;
    return node;
}

void tree_insert_file(TreeNode* root, const char* relPath, const char* blobHash, size_t sizeVal) {
    if (!root || !relPath || relPath[0] == '\0') return;
    char copy[512];
    snprintf(copy, sizeof(copy), "%s", relPath);

    TreeNode* curDir = root;
    char* seg = copy;
    while (true) {
        char* slash = strchr(seg, '/');
        if (!slash) {
            // 最后一段为文件名
            TreeNode* leaf = find_or_insert_child(curDir, seg, false);
            snprintf(leaf->hash, sizeof(leaf->hash), "%s", blobHash);
            leaf->sizeVal = sizeVal;
            break;
        }
        *slash = '\0';
        if (seg[0] != '\0') {
            curDir = find_or_insert_child(curDir, seg, true);
        }
        seg = slash + 1;
    }
}

bool object_write_blob(const char* repoRoot, HashTable* objTable, const char* content, size_t len,
                       char outHash[33], bool* outDedupHit) {
    compute_hash128(content ? content : "", len, outHash);

    char objPath[512];
    snprintf(objPath, sizeof(objPath), "%s/.minigit/objects/%s", repoRoot, outHash);

    if ((objTable && ht_find(objTable, outHash) != NULL) || path_exists(objPath)) {
        if (outDedupHit) *outDedupHit = true;
        if (objTable) {
            ht_put(objTable, outHash, HASH_OBJ_BLOB, "blob", len, NULL);
        }
        return true;
    }

    if (outDedupHit) *outDedupHit = false;
    Str diskBuf;
    str_init(&diskBuf);
    char header[64];
    snprintf(header, sizeof(header), "blob %zu\n", len);
    str_append(&diskBuf, header);
    str_append_n(&diskBuf, content, len);

    bool ok = write_entire_file(objPath, diskBuf.data, diskBuf.len);
    str_free(&diskBuf);

    if (ok && objTable) {
        ht_put(objTable, outHash, HASH_OBJ_BLOB, "blob", len, NULL);
    }
    return ok;
}

bool object_read_blob(const char* repoRoot, const char* blobHash, Str* outBytes) {
    char objPath[512];
    snprintf(objPath, sizeof(objPath), "%s/.minigit/objects/%s", repoRoot, blobHash);

    Str raw;
    str_init(&raw);
    if (!read_entire_file(objPath, &raw)) {
        str_free(&raw);
        return false;
    }

    // 解析首行 "blob <content_size>\n"
    const char* nl = (const char*)memchr(raw.data, '\n', raw.len);
    if (!nl || strncmp(raw.data, "blob ", 5) != 0) {
        str_free(&raw);
        return false;
    }

    size_t declaredSize = (size_t)strtoull(raw.data + 5, NULL, 10);
    size_t headerLen = (size_t)(nl - raw.data) + 1;
    size_t avail = (raw.len >= headerLen) ? (raw.len - headerLen) : 0;
    size_t copyLen = (declaredSize <= avail) ? declaredSize : avail;

    str_set_n(outBytes, raw.data + headerLen, copyLen);
    str_free(&raw);
    return true;
}

bool tree_compute_and_save(const char* repoRoot, HashTable* objTable, TreeNode* node, int* outDedupHits) {
    if (!node) return true;
    if (!node->isDir) return true; // 叶子文件哈希已在插入时填入

    // 先后序遍历所有子节点
    Str treeBody;
    str_init(&treeBody);
    str_append(&treeBody, "tree\n");

    TreeNode* child = node->firstChild;
    while (child) {
        if (!tree_compute_and_save(repoRoot, objTable, child, outDedupHits)) {
            str_free(&treeBody);
            return false;
        }
        char line[256];
        snprintf(line, sizeof(line), "%s %s %s\n",
                 child->isDir ? "tree" : "blob", child->hash, child->name);
        str_append(&treeBody, line);
        child = child->nextSibling;
    }

    compute_hash128(treeBody.data, treeBody.len, node->hash);

    char objPath[512];
    snprintf(objPath, sizeof(objPath), "%s/.minigit/objects/%s", repoRoot, node->hash);

    if ((objTable && ht_find(objTable, node->hash) != NULL) || path_exists(objPath)) {
        if (outDedupHits) (*outDedupHits)++;
        if (objTable) ht_put(objTable, node->hash, HASH_OBJ_TREE, "tree", treeBody.len, NULL);
        str_free(&treeBody);
        return true;
    }

    bool ok = write_entire_file(objPath, treeBody.data, treeBody.len);
    if (ok && objTable) {
        ht_put(objTable, node->hash, HASH_OBJ_TREE, "tree", treeBody.len, NULL);
    }
    str_free(&treeBody);
    return ok;
}

static void tree_load_children(const char* repoRoot, const char* treeHash, TreeNode* parent) {
    char objPath[512];
    snprintf(objPath, sizeof(objPath), "%s/.minigit/objects/%s", repoRoot, treeHash);

    Str raw;
    str_init(&raw);
    if (!read_entire_file(objPath, &raw)) {
        str_free(&raw);
        return;
    }

    // Tree 对象按行读至 EOF
    char* p = raw.data;
    char* end = raw.data + raw.len;
    bool firstLine = true;
    while (p < end) {
        char* nl = (char*)memchr(p, '\n', (size_t)(end - p));
        size_t lineLen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (lineLen > 0 && p[lineLen - 1] == '\r') lineLen--;

        char line[512];
        size_t copyN = lineLen < sizeof(line) - 1 ? lineLen : sizeof(line) - 1;
        memcpy(line, p, copyN);
        line[copyN] = '\0';

        if (firstLine) {
            firstLine = false; // 跳过 "tree" 头
        } else if (copyN > 0) {
            char typeStr[16] = {0};
            char hashStr[64] = {0};
            char nameStr[128] = {0};
            if (sscanf(line, "%15s %63s %127s", typeStr, hashStr, nameStr) == 3) {
                bool childIsDir = (strcmp(typeStr, "tree") == 0);
                TreeNode* child = find_or_insert_child(parent, nameStr, childIsDir);
                snprintf(child->hash, sizeof(child->hash), "%s", hashStr);
                if (childIsDir) {
                    tree_load_children(repoRoot, hashStr, child);
                }
            }
        }
        p = nl ? (nl + 1) : end;
    }
    str_free(&raw);
}

TreeNode* tree_load_from_hash(const char* repoRoot, const char* treeHash) {
    if (!treeHash || treeHash[0] == '\0' || strcmp(treeHash, "NONE") == 0) {
        return NULL;
    }
    TreeNode* root = tree_create_node("", true);
    snprintf(root->hash, sizeof(root->hash), "%s", treeHash);
    tree_load_children(repoRoot, treeHash, root);
    return root;
}

void tree_flatten_to_map(const TreeNode* node, const char* prefix, HashTable* outMap) {
    if (!node || !outMap) return;
    TreeNode* child = node->firstChild;
    while (child) {
        char pathBuf[512];
        if (prefix && prefix[0] != '\0') {
            snprintf(pathBuf, sizeof(pathBuf), "%s/%s", prefix, child->name);
        } else {
            snprintf(pathBuf, sizeof(pathBuf), "%s", child->name);
        }

        if (child->isDir) {
            tree_flatten_to_map(child, pathBuf, outMap);
        } else {
            ht_put(outMap, pathBuf, HASH_PATH_MAPPING, child->hash, child->sizeVal, NULL);
        }
        child = child->nextSibling;
    }
}

static void classify_and_insert_object(const char* objDir, const char* fileName, HashTable* objTable,
                                       int* outBlobCount, int* outTreeCount, int* outCommitCount) {
    if (strlen(fileName) != 32) return;
    char full[512];
    snprintf(full, sizeof(full), "%s/%s", objDir, fileName);
    FILE* fp = fopen(full, "rb");
    if (!fp) return;
    char head[64] = {0};
    fgets(head, sizeof(head), fp);
    fclose(fp);

    if (strncmp(head, "blob ", 5) == 0) {
        size_t sz = (size_t)strtoull(head + 5, NULL, 10);
        ht_put(objTable, fileName, HASH_OBJ_BLOB, "blob", sz, NULL);
        if (outBlobCount) (*outBlobCount)++;
    } else if (strncmp(head, "tree ", 5) == 0) {
        // Commit 对象首行为 "tree <32位hash>"
        ht_put(objTable, fileName, HASH_OBJ_COMMIT, "commit", 0, NULL);
        if (outCommitCount) (*outCommitCount)++;
    } else if (strncmp(head, "tree", 4) == 0 && (head[4] == '\n' || head[4] == '\r' || head[4] == '\0')) {
        ht_put(objTable, fileName, HASH_OBJ_TREE, "tree", 0, NULL);
        if (outTreeCount) (*outTreeCount)++;
    }
}

void scan_objects_into_table(const char* repoRoot, HashTable* objTable, int* outBlobCount,
                             int* outTreeCount, int* outCommitCount) {
    if (outBlobCount) *outBlobCount = 0;
    if (outTreeCount) *outTreeCount = 0;
    if (outCommitCount) *outCommitCount = 0;

    char objDir[512];
    snprintf(objDir, sizeof(objDir), "%s/.minigit/objects", repoRoot);
    if (!is_directory(objDir)) return;

    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s/*", objDir);
    struct _finddata_t fd;
    intptr_t handle = _findfirst(pattern, &fd);
    if (handle == -1) return;
    do {
        if (fd.attrib & _A_SUBDIR) continue;
        classify_and_insert_object(objDir, fd.name, objTable, outBlobCount, outTreeCount, outCommitCount);
    } while (_findnext(handle, &fd) == 0);
    _findclose(handle);
}
