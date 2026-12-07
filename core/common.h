/**
 * ============================================================================
 * common.h —— 公共基础模块（整个内核的「地基」，不依赖任何业务模块）
 * ============================================================================
 *
 * 本模块提供全工程复用的最底层设施：
 *
 *   1. Str    —— 手写动态字符串（严蔚敏第 4 章「串」的堆分配存储表示）
 *               字段 data(堆缓冲, 恒以 '\0' 结尾) / len(有效长度) / cap(容量)。
 *               替代 std::string，是 JSON 拼接、对象读写、行切分的通用载体。
 *
 *   2. StrVec —— 手写动态字符串顺序表（严蔚敏第 2 章「线性表」的顺序存储）
 *               保存文件行列表、相对路径列表、冲突双方行等变长字符串集合。
 *
 *   3. 128 位内容指纹 —— 双 64 位 FNV-1a 拼接（第 9 章哈希思想）
 *               非加密哈希，输出 32 位十六进制串，用于内容寻址与去重。
 *
 *   4. JSON 安全转义 + 文件/目录 I/O + 路径校验 —— 支撑内核通信与磁盘落盘。
 *
 * 内存约定：所有结构「谁申请谁释放」，str_init/str_free 等成对出现。
 * ============================================================================
 */
#ifndef MINIGIT_COMMON_H
#define MINIGIT_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief 手写动态字符串结构（替代 std::string，符合严蔚敏串顺序存储思想）
 */
struct Str {
    char* data;   // 字符缓冲区（始终以 '\0' 结尾）
    size_t len;   // 当前有效字节长度
    size_t cap;   // 已分配缓冲区总容量
};

/**
 * @brief 手写动态字符串数组（顺序表，用于保存文件行列表或相对路径列表）
 */
struct StrVec {
    Str* items;   // 元素首地址
    int count;    // 当前元素个数
    int cap;      // 已分配容量
};

// -------------------- 动态串基本操作 --------------------
void str_init(Str* s);
void str_free(Str* s);
bool str_reserve(Str* s, size_t needCap);
void str_set(Str* s, const char* cstr);
void str_set_n(Str* s, const char* buf, size_t n);
void str_append(Str* s, const char* cstr);
void str_append_n(Str* s, const char* buf, size_t n);
void str_append_char(Str* s, char ch);
bool str_equals(const Str* a, const char* b);

// -------------------- 字符串顺序表基本操作 --------------------
void strvec_init(StrVec* v);
void strvec_free(StrVec* v);
void strvec_push(StrVec* v, const char* cstr);
void strvec_push_n(StrVec* v, const char* buf, size_t n);

// -------------------- 128 位非加密内容指纹 (双 64 位 FNV-1a) --------------------
uint64_t fnv1a_64_seed(const char* data, size_t len, uint64_t offsetBasis);
void compute_hash128(const char* data, size_t len, char outHex[33]);

// -------------------- JSON 安全转义与基础文件/目录 I/O --------------------
void json_append_escaped(Str* out, const char* raw);
bool path_exists(const char* path);
bool is_directory(const char* path);
bool ensure_dir_recursive(const char* dirPath);
bool read_entire_file(const char* path, Str* outBytes);
bool write_entire_file(const char* path, const char* data, size_t len);
bool remove_file_path(const char* path);
void normalize_rel_path(const char* input, char* outBuf, size_t outCap);
bool is_valid_ascii_rel_path(const char* path);
void collect_workspace_files(const char* rootDir, const char* relPrefix, StrVec* outPaths);

#endif // MINIGIT_COMMON_H
