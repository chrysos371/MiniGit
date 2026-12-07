/**
 * ============================================================================
 * common.cpp —— 公共基础模块实现（模块总览见 common.h 顶部注释）
 * ============================================================================
 * 实现要点：
 *   - Str 扩容采用「容量翻倍」策略，push_back 的摊销时间复杂度 O(1)；
 *   - str_reserve 返回 bool：realloc 失败（OOM）时保持 s 原状返回 false，
 *     各写入调用方据此短路返回，避免「realloc 失败后照写越界」的隐患；
 *   - 双 64 位 FNV-1a：第二路用不同 offsetBasis 异或 len 做轻微混洗，降低对称碰撞；
 *   - json_append_escaped 覆盖引号/反斜杠/退格/换行/制表符及 <0x20 控制字符，
 *     保证拼出来的 stdout 是合法 JSON；
 *   - 路径/文件名统一「纯 ASCII 无空格」，与 index 用 '\t'、Tree 用空格分隔相配合。
 * ============================================================================
 */
#include "common.h"

#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#define MKDIR(p) _mkdir(p)

// ============================================================
// 动态字符串 Str 实现
// ============================================================

void str_init(Str* s) {
    s->cap = 32;
    s->len = 0;
    s->data = (char*)malloc(s->cap);
    if (s->data) {
        s->data[0] = '\0';
    }
}

void str_free(Str* s) {
    if (s->data) {
        free(s->data);
        s->data = NULL;
    }
    s->len = 0;
    s->cap = 0;
}

bool str_reserve(Str* s, size_t needCap) {
    if (s->data && needCap <= s->cap) return true;
    size_t newCap = s->cap ? s->cap : 32;
    while (newCap < needCap) {
        newCap *= 2;
    }
    char* newBuf = (char*)realloc(s->data, newCap);
    if (!newBuf) return false;  // OOM：保持 s 原状，避免调用方写入越界
    s->data = newBuf;
    s->cap = newCap;
    return true;
}

void str_set(Str* s, const char* cstr) {
    if (!cstr) cstr = "";
    str_set_n(s, cstr, strlen(cstr));
}

void str_set_n(Str* s, const char* buf, size_t n) {
    if (!str_reserve(s, n + 1)) return;
    if (n > 0 && buf) {
        memcpy(s->data, buf, n);
    }
    s->len = n;
    s->data[n] = '\0';
}

void str_append(Str* s, const char* cstr) {
    if (!cstr) return;
    str_append_n(s, cstr, strlen(cstr));
}

void str_append_n(Str* s, const char* buf, size_t n) {
    if (n == 0 || !buf) return;
    if (!str_reserve(s, s->len + n + 1)) return;
    memcpy(s->data + s->len, buf, n);
    s->len += n;
    s->data[s->len] = '\0';
}

void str_append_char(Str* s, char ch) {
    if (!str_reserve(s, s->len + 2)) return;
    s->data[s->len++] = ch;
    s->data[s->len] = '\0';
}

bool str_equals(const Str* a, const char* b) {
    if (!a || !a->data || !b) return false;
    return strcmp(a->data, b) == 0;
}

// ============================================================
// 字符串顺序表 StrVec 实现
// ============================================================

void strvec_init(StrVec* v) {
    v->count = 0;
    v->cap = 16;
    v->items = (Str*)malloc(sizeof(Str) * (size_t)v->cap);
}

void strvec_free(StrVec* v) {
    if (v->items) {
        for (int i = 0; i < v->count; ++i) {
            str_free(&v->items[i]);
        }
        free(v->items);
        v->items = NULL;
    }
    v->count = 0;
    v->cap = 0;
}

void strvec_push(StrVec* v, const char* cstr) {
    if (!cstr) cstr = "";
    strvec_push_n(v, cstr, strlen(cstr));
}

void strvec_push_n(StrVec* v, const char* buf, size_t n) {
    if (v->count >= v->cap) {
        int newCap = v->cap ? v->cap * 2 : 16;
        Str* next = (Str*)realloc(v->items, sizeof(Str) * (size_t)newCap);
        if (!next) return;
        v->items = next;
        v->cap = newCap;
    }
    str_init(&v->items[v->count]);
    str_set_n(&v->items[v->count], buf, n);
    v->count++;
}

// ============================================================
// 双 64 位 FNV-1a 内容指纹（非加密，128 位输出 32 hex）
// ============================================================

uint64_t fnv1a_64_seed(const char* data, size_t len, uint64_t offsetBasis) {
    const uint64_t prime = 1099511628211ULL;
    uint64_t h = offsetBasis;
    for (size_t i = 0; i < len; ++i) {
        h ^= (unsigned char)data[i];
        h *= prime;
    }
    return h;
}

void compute_hash128(const char* data, size_t len, char outHex[33]) {
    uint64_t h1 = fnv1a_64_seed(data, len, 14695981039346656037ULL);
    // 第二路采用不同初始偏移与轻微混洗避免简单对称碰撞
    uint64_t h2 = fnv1a_64_seed(data, len, 0x9e3779b97f4a7c15ULL ^ (uint64_t)len);
    static const char hexDigits[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) {
        outHex[i] = hexDigits[(h1 >> ((15 - i) * 4)) & 0xF];
        outHex[16 + i] = hexDigits[(h2 >> ((15 - i) * 4)) & 0xF];
    }
    outHex[32] = '\0';
}

// ============================================================
// JSON 安全转义
// ============================================================

void json_append_escaped(Str* out, const char* raw) {
    if (!raw) return;
    for (size_t i = 0; raw[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)raw[i];
        switch (c) {
            case '\"': str_append(out, "\\\""); break;
            case '\\': str_append(out, "\\\\"); break;
            case '\b': str_append(out, "\\b"); break;
            case '\f': str_append(out, "\\f"); break;
            case '\n': str_append(out, "\\n"); break;
            case '\r': str_append(out, "\\r"); break;
            case '\t': str_append(out, "\\t"); break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", (unsigned int)c);
                    str_append(out, buf);
                } else {
                    str_append_char(out, (char)c);
                }
                break;
        }
    }
}

// ============================================================
// 文件与目录基础操作
// ============================================================

bool path_exists(const char* path) {
    struct _stat st;
    return _stat(path, &st) == 0;
}

bool is_directory(const char* path) {
    struct _stat st;
    if (_stat(path, &st) != 0) return false;
    return (st.st_mode & _S_IFDIR) != 0;
}

bool ensure_dir_recursive(const char* dirPath) {
    if (!dirPath || dirPath[0] == '\0') return true;
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", dirPath);
    size_t len = strlen(tmp);
    for (size_t i = 0; i < len; ++i) {
        if (tmp[i] == '\\') tmp[i] = '/';
    }
    if (len > 1 && tmp[len - 1] == '/') tmp[len - 1] = '\0';

    for (size_t i = 1; tmp[i] != '\0'; ++i) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            // 跳过 Windows 盘符如 "C:"
            if (!(i == 2 && tmp[1] == ':') && !path_exists(tmp)) {
                MKDIR(tmp);
            }
            tmp[i] = '/';
        }
    }
    if (!path_exists(tmp)) {
        MKDIR(tmp);
    }
    return is_directory(tmp);
}

bool read_entire_file(const char* path, Str* outBytes) {
    FILE* fp = fopen(path, "rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0) sz = 0;

    if (!str_reserve(outBytes, (size_t)sz + 1)) {
        fclose(fp);
        return false;
    }
    size_t readN = 0;
    if (sz > 0) {
        readN = fread(outBytes->data, 1, (size_t)sz, fp);
    }
    outBytes->len = readN;
    outBytes->data[readN] = '\0';
    fclose(fp);
    return true;
}

bool write_entire_file(const char* path, const char* data, size_t len) {
    // 若父目录不存在则自动创建
    char parent[512];
    snprintf(parent, sizeof(parent), "%s", path);
    char* lastSlash = NULL;
    for (char* p = parent; *p; ++p) {
        if (*p == '/' || *p == '\\') lastSlash = p;
    }
    if (lastSlash) {
        *lastSlash = '\0';
        ensure_dir_recursive(parent);
    }

    FILE* fp = fopen(path, "wb");
    if (!fp) return false;
    if (len > 0 && data) {
        fwrite(data, 1, len, fp);
    }
    fclose(fp);
    return true;
}

bool remove_file_path(const char* path) {
    if (!path_exists(path)) return true;
    return remove(path) == 0;
}

void normalize_rel_path(const char* input, char* outBuf, size_t outCap) {
    size_t j = 0;
    size_t i = 0;
    if (input[0] == '.' && (input[1] == '/' || input[1] == '\\')) {
        i = 2;
    }
    for (; input[i] != '\0' && j + 1 < outCap; ++i) {
        char c = input[i];
        if (c == '\\') c = '/';
        // 合并重复斜杠
        if (c == '/' && j > 0 && outBuf[j - 1] == '/') continue;
        outBuf[j++] = c;
    }
    if (j > 0 && outBuf[j - 1] == '/') j--;
    outBuf[j] = '\0';
}

bool is_valid_ascii_rel_path(const char* path) {
    if (!path || path[0] == '\0') return false;
    for (size_t i = 0; path[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)path[i];
        // Day 1 约定：仅允许可打印 ASCII，禁止空格、制表符与中文
        if (c <= 0x20 || c >= 0x7F) return false;
    }
    return true;
}

void collect_workspace_files(const char* rootDir, const char* relPrefix, StrVec* outPaths) {
    char pattern[512];
    if (relPrefix && relPrefix[0] != '\0') {
        snprintf(pattern, sizeof(pattern), "%s/%s/*", rootDir, relPrefix);
    } else {
        snprintf(pattern, sizeof(pattern), "%s/*", rootDir);
    }
    struct _finddata_t fd;
    intptr_t handle = _findfirst(pattern, &fd);
    if (handle == -1) return;

    do {
        if (strcmp(fd.name, ".") == 0 || strcmp(fd.name, "..") == 0) continue;
        if (strcmp(fd.name, ".minigit") == 0) continue;

        char relPath[512];
        if (relPrefix && relPrefix[0] != '\0') {
            snprintf(relPath, sizeof(relPath), "%s/%s", relPrefix, fd.name);
        } else {
            snprintf(relPath, sizeof(relPath), "%s", fd.name);
        }

        if (fd.attrib & _A_SUBDIR) {
            collect_workspace_files(rootDir, relPath, outPaths);
        } else {
            if (is_valid_ascii_rel_path(relPath)) {
                strvec_push(outPaths, relPath);
            }
        }
    } while (_findnext(handle, &fd) == 0);
    _findclose(handle);
}
