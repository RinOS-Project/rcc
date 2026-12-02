/*
 * RCC++ - RinOS C++ Compiler
 * Main entry point for C++ compilation
 */

#include "rcc.h"
#include "token.h"
#include "ast.h"
#include "ast_cxx.h"
#include "symtab.h"
#include "codegen.h"
#include "driver_policy.h"
#include "optimize.h"
#include "preproc.h"
#include "build_manifest.h"
#include "verified_codegen.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <getopt.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

/* C++ specific options */
static int g_cxx_standard = 20;  /* C++20 is the RinOS v3 language contract. */

static int compile_current_input(char** argv);
static Preprocessor* cxx_preprocessor_new(char** argv);

#define RCC_CXX_MODULE_MAX_ARTIFACT (16u * 1024u * 1024u)
#define RCC_CXX_MODULE_MAX_TOKENS 1048576u
#define RCC_CXX_MODULE_MAX_IMPORT_DEPTH 128u

typedef struct CxxModuleToken {
    size_t begin;
    size_t end;
    bool identifier;
} CxxModuleToken;

typedef struct CxxModuleBuffer {
    char* data;
    size_t length;
    size_t capacity;
} CxxModuleBuffer;

typedef struct CxxModuleSegment {
    char visibility;
    char* header_path;
    CxxModuleBuffer contents;
} CxxModuleSegment;

typedef struct CxxModuleSegmentList {
    CxxModuleSegment* items;
    size_t count;
    size_t capacity;
} CxxModuleSegmentList;

typedef struct CxxModuleNameList {
    char** items;
    size_t count;
    size_t capacity;
} CxxModuleNameList;

typedef struct CxxModulePendingArtifact {
    char path[RCC_MAX_PATH];
    char* bytes;
    size_t size;
} CxxModulePendingArtifact;

typedef struct CxxModuleLoadContext {
    Preprocessor* preprocessor;
    const char* source_directory;
    const char* input_path;
    const char* current_module;
    const char** include_paths;
    int include_count;
    TargetArch target_arch;
    int standard;
    RccCxxItaniumAbi abi;
    uint64_t macro_state_hash;
    char** argv;
    CxxModuleNameList loaded;
    CxxModuleNameList exposed;
    CxxModuleNameList private_exposed;
    CxxModuleNameList private_records_loaded;
    CxxModuleNameList loaded_headers;
    char* stack[RCC_CXX_MODULE_MAX_IMPORT_DEPTH];
    size_t stack_count;
    char* header_stack[RCC_CXX_MODULE_MAX_IMPORT_DEPTH];
    size_t header_stack_count;
    char error[512];
} CxxModuleLoadContext;

static bool cxx_module_preprocess_header_unit(
    CxxModuleLoadContext* context, const char* header_name,
    const char* importing_path, char** expanded_out,
    char** resolved_path_out, char** canonical_path_out);
static bool cxx_module_import_header_unit(CxxModuleLoadContext* context,
                                          const char* header_name,
                                          const char* importing_path,
                                          CxxModuleBuffer* imports,
                                          uint64_t* fingerprint_out,
                                          CxxModuleSegmentList* segments_out,
                                          bool exported_visibility);
static bool cxx_module_expand_header_unit_graph(
    CxxModuleLoadContext* context, const char* header_name,
    const char* importing_path, bool ignore_loaded_headers,
    CxxModuleNameList* graph_headers,
    CxxModuleNameList* graph_exported_headers,
    CxxModuleBuffer* expanded,
    CxxModuleSegmentList* segments, bool exported_visibility,
    char** canonical_path_out);
static bool cxx_module_header_path_equal(const char* left,
                                         const char* right);
static uint64_t cxx_module_hash(const void* bytes, size_t length);

typedef struct CxxModuleEvent {
    size_t begin;
    size_t end;
    char* import_name;
    char* replacement;
    bool header_unit;
    bool exported_import;
    bool module_declaration;
    bool starts_module_purview;
    bool private_fragment_marker;
    bool import_declaration;
} CxxModuleEvent;

typedef struct CxxModuleEvents {
    CxxModuleEvent* items;
    size_t count;
    size_t capacity;
} CxxModuleEvents;

static CxxModuleNameList g_cxx_module_rebuilding;

typedef struct CxxModuleBatchUnit {
    char input_path[RCC_MAX_PATH];
    char module_name[RCC_MAX_PATH];
    bool has_interface;
    CxxModuleNameList dependencies;
} CxxModuleBatchUnit;

static bool cxx_module_buffer_reserve(CxxModuleBuffer* buffer,
                                      size_t additional) {
    size_t needed;
    size_t capacity;
    char* replacement;
    if (additional > SIZE_MAX - buffer->length - 1u) return false;
    needed = buffer->length + additional + 1u;
    if (needed <= buffer->capacity) return true;
    capacity = buffer->capacity ? buffer->capacity : 256u;
    while (capacity < needed) {
        if (capacity > SIZE_MAX / 2u) {
            capacity = needed;
            break;
        }
        capacity *= 2u;
    }
    replacement = rcc_realloc(buffer->data, capacity);
    if (!replacement) return false;
    buffer->data = replacement;
    buffer->capacity = capacity;
    return true;
}

static bool cxx_module_buffer_append(CxxModuleBuffer* buffer,
                                     const char* bytes, size_t length) {
    if ((!bytes && length) || !cxx_module_buffer_reserve(buffer, length)) {
        return false;
    }
    if (length) memcpy(buffer->data + buffer->length, bytes, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
    return true;
}

static bool cxx_module_buffer_text(CxxModuleBuffer* buffer,
                                   const char* text) {
    return text && cxx_module_buffer_append(buffer, text, strlen(text));
}

static bool cxx_module_segments_append(CxxModuleSegmentList* segments,
                                      char visibility,
                                      const char* header_path,
                                      bool promotion_only,
                                      const char* bytes, size_t length) {
    CxxModuleSegment* segment;
    size_t capacity;
    if (!segments || !header_path || !*header_path || (!bytes && length) ||
        (visibility != 'E' && visibility != 'P')) return false;
    if (promotion_only) {
        bool found = false;
        for (size_t index = 0; index < segments->count; ++index) {
            CxxModuleSegment* existing = &segments->items[index];
            if (!cxx_module_header_path_equal(existing->header_path,
                                              header_path)) continue;
            found = true;
            if (visibility == 'E' && existing->visibility == 'P') {
                existing->visibility = 'E';
            }
        }
        if (found) return true;
    }
    if (length == 0u) return true;
    if (segments->count > 0u &&
        segments->items[segments->count - 1u].visibility == visibility &&
        cxx_module_header_path_equal(
            segments->items[segments->count - 1u].header_path,
            header_path)) {
        return cxx_module_buffer_append(
            &segments->items[segments->count - 1u].contents, bytes, length);
    }
    if (segments->count == segments->capacity) {
        capacity = segments->capacity ? segments->capacity * 2u : 8u;
        if (capacity < segments->capacity ||
            capacity > SIZE_MAX / sizeof(segments->items[0])) return false;
        CxxModuleSegment* replacement = rcc_realloc(
            segments->items, capacity * sizeof(segments->items[0]));
        if (!replacement) return false;
        segments->items = replacement;
        segments->capacity = capacity;
    }
    segment = &segments->items[segments->count];
    memset(segment, 0, sizeof(*segment));
    segment->visibility = visibility;
    segment->header_path = rcc_strdup(header_path);
    if (!cxx_module_buffer_append(&segment->contents, bytes, length)) {
        rcc_free(segment->header_path);
        rcc_free(segment->contents.data);
        memset(segment, 0, sizeof(*segment));
        return false;
    }
    if (!segment->header_path) {
        rcc_free(segment->contents.data);
        memset(segment, 0, sizeof(*segment));
        return false;
    }
    ++segments->count;
    return true;
}

static void cxx_module_segments_clear(CxxModuleSegmentList* segments) {
    if (!segments) return;
    for (size_t index = 0; index < segments->count; ++index) {
        rcc_free(segments->items[index].header_path);
        rcc_free(segments->items[index].contents.data);
    }
    rcc_free(segments->items);
    memset(segments, 0, sizeof(*segments));
}

static bool cxx_module_name_valid(const char* name) {
    const unsigned char* cursor = (const unsigned char*)name;
    bool need_identifier = true;
    if (!name || !*name) return false;
    for (; *cursor; ++cursor) {
        if (*cursor == '.' || *cursor == ':') {
            if (need_identifier) return false;
            need_identifier = true;
        } else if (isalnum(*cursor) || *cursor == '_') {
            need_identifier = false;
        } else {
            return false;
        }
    }
    return !need_identifier;
}

static bool cxx_module_names_add(CxxModuleNameList* list,
                                 const char* name) {
    char** replacement;
    size_t capacity;
    if (!list || !name || !*name) return false;
    for (size_t index = 0; index < list->count; ++index) {
        if (strcmp(list->items[index], name) == 0) return true;
    }
    if (list->count == list->capacity) {
        capacity = list->capacity ? list->capacity * 2u : 8u;
        if (capacity < list->capacity ||
            capacity > SIZE_MAX / sizeof(list->items[0])) return false;
        replacement = rcc_realloc(list->items,
                                  capacity * sizeof(list->items[0]));
        if (!replacement) return false;
        list->items = replacement;
        list->capacity = capacity;
    }
    list->items[list->count] = rcc_strdup(name);
    if (!list->items[list->count]) return false;
    ++list->count;
    return true;
}

static bool cxx_module_name_list_contains(const CxxModuleNameList* list,
                                          const char* name) {
    if (!list || !name) return false;
    for (size_t index = 0; index < list->count; ++index) {
        if (strcmp(list->items[index], name) == 0) return true;
    }
    return false;
}

static void cxx_module_names_clear(CxxModuleNameList* list) {
    if (!list) return;
    for (size_t index = 0; index < list->count; ++index) {
        rcc_free(list->items[index]);
    }
    rcc_free(list->items);
    memset(list, 0, sizeof(*list));
}

static bool cxx_module_events_add(CxxModuleEvents* events, size_t begin,
                                  size_t end, char* import_name,
                                  char* replacement_text,
                                  bool header_unit,
                                  bool exported_import,
                                  bool module_declaration,
                                  bool starts_module_purview,
                                  bool private_fragment_marker,
                                  bool import_declaration) {
    CxxModuleEvent* replacement;
    size_t capacity;
    if (!events || end < begin) return false;
    if (events->count == events->capacity) {
        capacity = events->capacity ? events->capacity * 2u : 8u;
        if (capacity < events->capacity ||
            capacity > SIZE_MAX / sizeof(events->items[0])) return false;
        replacement = rcc_realloc(events->items,
                                  capacity * sizeof(events->items[0]));
        if (!replacement) return false;
        events->items = replacement;
        events->capacity = capacity;
    }
    events->items[events->count].begin = begin;
    events->items[events->count].end = end;
    events->items[events->count].import_name = import_name;
    events->items[events->count].replacement = replacement_text;
    events->items[events->count].header_unit = header_unit;
    events->items[events->count].exported_import = exported_import;
    events->items[events->count].module_declaration = module_declaration;
    events->items[events->count].starts_module_purview =
        starts_module_purview;
    events->items[events->count].private_fragment_marker =
        private_fragment_marker;
    events->items[events->count].import_declaration = import_declaration;
    ++events->count;
    return true;
}

static void cxx_module_events_clear(CxxModuleEvents* events) {
    if (!events) return;
    for (size_t index = 0; index < events->count; ++index) {
        rcc_free(events->items[index].import_name);
        rcc_free(events->items[index].replacement);
    }
    rcc_free(events->items);
    memset(events, 0, sizeof(*events));
}

static bool cxx_module_identifier_start(unsigned char value) {
    return isalpha(value) || value == '_';
}

static bool cxx_module_identifier_part(unsigned char value) {
    return isalnum(value) || value == '_';
}

static bool cxx_module_tokens_add(CxxModuleToken** tokens, size_t* count,
                                  size_t* capacity, size_t begin,
                                  size_t end, bool identifier) {
    CxxModuleToken* replacement;
    size_t new_capacity;
    if (*count >= RCC_CXX_MODULE_MAX_TOKENS) return false;
    if (*count == *capacity) {
        new_capacity = *capacity ? *capacity * 2u : 256u;
        if (new_capacity < *capacity ||
            new_capacity > SIZE_MAX / sizeof((*tokens)[0])) return false;
        replacement = rcc_realloc(*tokens,
                                  new_capacity * sizeof((*tokens)[0]));
        if (!replacement) return false;
        *tokens = replacement;
        *capacity = new_capacity;
    }
    (*tokens)[*count].begin = begin;
    (*tokens)[*count].end = end;
    (*tokens)[*count].identifier = identifier;
    ++*count;
    return true;
}

static size_t cxx_module_skip_quoted(const char* source, size_t length,
                                    size_t quote) {
    char delimiter = source[quote];
    size_t cursor = quote + 1u;
    while (cursor < length) {
        if (source[cursor] == '\\') {
            cursor += cursor + 1u < length ? 2u : 1u;
        } else if (source[cursor++] == delimiter) {
            break;
        }
    }
    return cursor;
}

static size_t cxx_module_skip_raw_string(const char* source, size_t length,
                                         size_t quote) {
    size_t open = quote + 1u;
    size_t delimiter_length;
    size_t cursor;
    while (open < length && source[open] != '(' && source[open] != '\n' &&
           source[open] != '\\' && source[open] != ')') {
        ++open;
    }
    if (open == length || source[open] != '(') return quote + 1u;
    delimiter_length = open - quote - 1u;
    cursor = open + 1u;
    while (cursor < length) {
        if (source[cursor] == ')' &&
            delimiter_length <= length - cursor - 1u &&
            memcmp(source + cursor + 1u, source + quote + 1u,
                   delimiter_length) == 0 &&
            cursor + delimiter_length + 1u < length &&
            source[cursor + delimiter_length + 1u] == '"') {
            return cursor + delimiter_length + 2u;
        }
        ++cursor;
    }
    return length;
}

static bool cxx_module_lex(const char* source, CxxModuleToken** tokens_out,
                           size_t* count_out) {
    size_t length = strlen(source);
    size_t cursor = 0u;
    size_t count = 0u;
    size_t capacity = 0u;
    CxxModuleToken* tokens = NULL;
    while (cursor < length) {
        size_t begin;
        unsigned char value = (unsigned char)source[cursor];
        if (isspace(value)) {
            ++cursor;
            continue;
        }
        if (source[cursor] == '#') {
            size_t line_begin = cursor;
            while (line_begin > 0u && source[line_begin - 1u] != '\n') {
                --line_begin;
            }
            while (line_begin < cursor &&
                   (source[line_begin] == ' ' || source[line_begin] == '\t' ||
                    source[line_begin] == '\r')) ++line_begin;
            if (line_begin == cursor &&
                cursor + 5u <= length &&
                memcmp(source + cursor, "#line", 5u) == 0) {
                while (cursor < length && source[cursor] != '\n') ++cursor;
                continue;
            }
        }
        if (source[cursor] == '/' && cursor + 1u < length &&
            source[cursor + 1u] == '/') {
            cursor += 2u;
            while (cursor < length && source[cursor] != '\n') ++cursor;
            continue;
        }
        if (source[cursor] == '/' && cursor + 1u < length &&
            source[cursor + 1u] == '*') {
            cursor += 2u;
            while (cursor + 1u < length &&
                   !(source[cursor] == '*' && source[cursor + 1u] == '/')) {
                ++cursor;
            }
            if (cursor + 1u < length) cursor += 2u;
            continue;
        }
        if (source[cursor] == 'R' && cursor + 1u < length &&
            source[cursor + 1u] == '"') {
            begin = cursor;
            cursor = cxx_module_skip_raw_string(source, length, cursor + 1u);
            if (cursor <= begin + 1u ||
                !cxx_module_tokens_add(&tokens, &count, &capacity, begin,
                                       cursor, false)) goto fail;
            continue;
        }
        if (source[cursor] == '"' || source[cursor] == '\'') {
            begin = cursor;
            cursor = cxx_module_skip_quoted(source, length, cursor);
            if (!cxx_module_tokens_add(&tokens, &count, &capacity, begin,
                                       cursor, false)) goto fail;
            continue;
        }
        if (cxx_module_identifier_start(value)) {
            begin = cursor++;
            while (cursor < length &&
                   cxx_module_identifier_part(
                       (unsigned char)source[cursor])) ++cursor;
            if (cursor < length && source[cursor] == '"' &&
                ((cursor - begin == 1u && source[begin] == 'R') ||
                 (cursor - begin == 3u &&
                  memcmp(source + begin, "u8R", 3u) == 0) ||
                 (cursor - begin == 2u &&
                  (source[begin] == 'u' || source[begin] == 'U' ||
                   source[begin] == 'L') && source[begin + 1u] == 'R'))) {
                cursor = cxx_module_skip_raw_string(source, length, cursor);
                if (!cxx_module_tokens_add(&tokens, &count, &capacity, begin,
                                           cursor, false)) goto fail;
                continue;
            }
            if (!cxx_module_tokens_add(&tokens, &count, &capacity, begin,
                                       cursor, true)) goto fail;
            continue;
        }
        begin = cursor++;
        if (!cxx_module_tokens_add(&tokens, &count, &capacity, begin,
                                   cursor, false)) goto fail;
    }
    *tokens_out = tokens;
    *count_out = count;
    return true;
fail:
    rcc_free(tokens);
    return false;
}

static bool cxx_module_token_is(const char* source,
                                const CxxModuleToken* token,
                                const char* spelling) {
    size_t length;
    if (!source || !token || !spelling || !token->identifier) return false;
    length = strlen(spelling);
    return token->end - token->begin == length &&
           memcmp(source + token->begin, spelling, length) == 0;
}

static bool cxx_module_append_without_export(const char* source,
                                             size_t begin, size_t end,
                                             CxxModuleBuffer* output) {
    CxxModuleToken* tokens = NULL;
    size_t count = 0u;
    size_t cursor = begin;
    if (end < begin) return false;
    if (!cxx_module_lex(source + begin, &tokens, &count)) return false;
    for (size_t index = 0; index < count; ++index) {
        CxxModuleToken* token = &tokens[index];
        size_t absolute_begin = begin + token->begin;
        size_t absolute_end = begin + token->end;
        if (cxx_module_token_is(source + begin, token, "export")) {
            if (!cxx_module_buffer_append(output, source + cursor,
                                          absolute_begin - cursor)) {
                rcc_free(tokens);
                return false;
            }
            cursor = absolute_end;
        }
    }
    if (!cxx_module_buffer_append(output, source + cursor, end - cursor)) {
        rcc_free(tokens);
        return false;
    }
    rcc_free(tokens);
    return true;
}

static char* cxx_module_copy_span(const char* source, size_t begin,
                                  size_t end) {
    char* copy;
    if (!source || end < begin || end - begin == SIZE_MAX) return NULL;
    copy = rcc_alloc(end - begin + 1u);
    if (!copy) return NULL;
    memcpy(copy, source + begin, end - begin);
    copy[end - begin] = '\0';
    return copy;
}

static bool cxx_module_parse_name(const char* source,
                                 CxxModuleToken* tokens,
                                 size_t first, size_t semicolon,
                                 char** name_out, bool* private_fragment) {
    CxxModuleBuffer name = {0};
    if (!source || !tokens || first > semicolon || !name_out) return false;
    *name_out = NULL;
    if (private_fragment) *private_fragment = false;
    if (first == semicolon) return true; /* global module fragment */
    if (first + 1u < semicolon &&
        source[tokens[first].begin] == ':' &&
        cxx_module_token_is(source, &tokens[first + 1u], "private")) {
        if (private_fragment) *private_fragment = true;
        return true;
    }
    for (size_t index = first; index < semicolon; ++index) {
        if (!tokens[index].identifier &&
            !(tokens[index].end - tokens[index].begin == 1u &&
              (source[tokens[index].begin] == '.' ||
               source[tokens[index].begin] == ':'))) {
            rcc_free(name.data);
            return false;
        }
        if (!cxx_module_buffer_append(&name,
                                      source + tokens[index].begin,
                                      tokens[index].end - tokens[index].begin)) {
            rcc_free(name.data);
            return false;
        }
    }
    if (!name.data || !cxx_module_name_valid(name.data)) {
        rcc_free(name.data);
        return false;
    }
    *name_out = name.data;
    return true;
}

static bool cxx_module_punct(const char* source,
                             const CxxModuleToken* token, char punct) {
    return source && token && !token->identifier &&
           token->end - token->begin == 1u &&
           source[token->begin] == punct;
}

static size_t cxx_module_find_next_semicolon(const char* source,
                                             CxxModuleToken* tokens,
                                             size_t count, size_t first) {
    for (size_t index = first; index < count; ++index) {
        if (cxx_module_punct(source, &tokens[index], ';')) return index;
    }
    return count;
}

static size_t cxx_module_find_matching_brace(const char* source,
                                             CxxModuleToken* tokens,
                                             size_t count, size_t open) {
    size_t depth = 0u;
    for (size_t index = open; index < count; ++index) {
        if (cxx_module_punct(source, &tokens[index], '{')) {
            ++depth;
        } else if (cxx_module_punct(source, &tokens[index], '}')) {
            if (depth == 0u) return count;
            if (--depth == 0u) return index;
        }
    }
    return count;
}

static bool cxx_module_prefix_has(CxxModuleToken* tokens, size_t first,
                                  size_t last, const char* source,
                                  const char* word) {
    for (size_t index = first; index < last; ++index) {
        if (cxx_module_token_is(source, &tokens[index], word)) return true;
    }
    return false;
}

static size_t cxx_module_find_export_declaration_end(
    const char* source, CxxModuleToken* tokens, size_t count,
    size_t first, size_t* body_open_out, size_t* body_close_out) {
    int paren = 0;
    int bracket = 0;
    int brace = 0;
    int template_angle = 0;
    bool saw_paren = false;
    bool saw_assignment = false;
    bool type_or_namespace = false;
    bool template_prefix = false;
    if (body_open_out) *body_open_out = count;
    if (body_close_out) *body_close_out = count;
    for (size_t index = first; index < count; ++index) {
        CxxModuleToken* token = &tokens[index];
        if (paren == 0 && bracket == 0 && brace == 0 &&
            cxx_module_token_is(source, token, "template")) {
            template_prefix = true;
        }
        if (template_prefix && cxx_module_punct(source, token, '<')) {
            ++template_angle;
        } else if (template_angle > 0 &&
                   cxx_module_punct(source, token, '>')) {
            --template_angle;
            if (template_angle == 0) template_prefix = false;
        }
        if (paren == 0 && bracket == 0 && brace == 0 &&
            template_angle == 0) {
            type_or_namespace = type_or_namespace ||
                cxx_module_token_is(source, token, "class") ||
                cxx_module_token_is(source, token, "struct") ||
                cxx_module_token_is(source, token, "union") ||
                cxx_module_token_is(source, token, "enum") ||
                cxx_module_token_is(source, token, "namespace");
            if (cxx_module_punct(source, token, '=')) {
                saw_assignment = true;
            }
            if (cxx_module_punct(source, token, ';')) return index + 1u;
        }
        if (cxx_module_punct(source, token, '(')) {
            if (paren == 0 && brace == 0) saw_paren = true;
            ++paren;
        } else if (cxx_module_punct(source, token, ')') && paren > 0) {
            --paren;
        } else if (cxx_module_punct(source, token, '[')) {
            ++bracket;
        } else if (cxx_module_punct(source, token, ']') && bracket > 0) {
            --bracket;
        } else if (cxx_module_punct(source, token, '{')) {
            if (paren == 0 && bracket == 0 && brace == 0 &&
                saw_paren && !saw_assignment && !type_or_namespace) {
                size_t close = cxx_module_find_matching_brace(
                    source, tokens, count, index);
                if (close == count) return count;
                if (body_open_out) *body_open_out = index;
                if (body_close_out) *body_close_out = close;
                return close + 1u;
            }
            ++brace;
        } else if (cxx_module_punct(source, token, '}') && brace > 0) {
            --brace;
            if (brace == 0 && paren == 0 && bracket == 0 &&
                type_or_namespace) {
                return index + 1u < count &&
                       cxx_module_punct(source, &tokens[index + 1u], ';')
                    ? index + 2u : index + 1u;
            }
        }
    }
    return count;
}

static bool cxx_module_export_span(const char* source,
                                   CxxModuleToken* tokens,
                                   size_t first, size_t end,
                                   size_t body_open, size_t body_close,
                                   CxxModuleBuffer* output);

static bool cxx_module_export_namespace_contents(
    const char* source, CxxModuleToken* tokens, size_t first, size_t end,
    CxxModuleBuffer* output) {
    size_t open = end;
    size_t close;
    size_t cursor;
    size_t byte_cursor;
    if (!source || !tokens || first >= end || !output) return false;
    for (size_t index = first; index < end; ++index) {
        if (cxx_module_punct(source, &tokens[index], '{')) {
            open = index;
            break;
        }
    }
    if (open == end ||
        (close = cxx_module_find_matching_brace(source, tokens, end, open))
            == end ||
        !cxx_module_buffer_append(
            output, source + tokens[first].begin,
            tokens[open].begin - tokens[first].begin) ||
        !cxx_module_buffer_text(output, "{")) {
        return false;
    }
    cursor = open + 1u;
    byte_cursor = tokens[open].end;
    while (cursor < close) {
        size_t declaration_end;
        size_t body_open;
        size_t body_close;
        CxxModuleBuffer declaration = {0};
        if (cxx_module_punct(source, &tokens[cursor], ';')) {
            ++cursor;
            continue;
        }
        declaration_end = cxx_module_find_export_declaration_end(
            source, tokens, close, cursor, &body_open, &body_close);
        if (declaration_end <= cursor || declaration_end > close ||
            !cxx_module_buffer_append(
                output, source + byte_cursor,
                tokens[cursor].begin - byte_cursor) ||
            !cxx_module_export_span(source, tokens, cursor,
                                    declaration_end, body_open, body_close,
                                    &declaration) ||
            !cxx_module_buffer_append(output, declaration.data,
                                      declaration.length)) {
            rcc_free(declaration.data);
            return false;
        }
        rcc_free(declaration.data);
        byte_cursor = tokens[declaration_end - 1u].end;
        cursor = declaration_end;
    }
    return cxx_module_buffer_append(
               output, source + byte_cursor,
               tokens[close].begin - byte_cursor) &&
           cxx_module_buffer_text(output, "}") &&
           cxx_module_buffer_append(
               output, source + tokens[close].end,
               tokens[end - 1u].end - tokens[close].end);
}

static bool cxx_module_export_span(const char* source,
                                   CxxModuleToken* tokens,
                                   size_t first, size_t end,
                                   size_t body_open, size_t body_close,
                                   CxxModuleBuffer* output) {
    size_t begin_byte;
    size_t end_byte;
    bool preserve_body;
    bool is_type_or_alias;
    bool is_function;
    bool is_inline;
    size_t initializer = end;
    if (first >= end || end > SIZE_MAX) return false;
    begin_byte = tokens[first].begin;
    end_byte = tokens[end - 1u].end;
    if (cxx_module_prefix_has(tokens, first, end, source, "namespace")) {
        for (size_t index = first; index < end; ++index) {
            if (cxx_module_punct(source, &tokens[index], '{')) {
                return cxx_module_export_namespace_contents(
                    source, tokens, first, end, output);
            }
        }
    }
    if (body_open < end && body_close < end && body_open < body_close) {
        preserve_body = cxx_module_prefix_has(
            tokens, first, body_open, source, "template") ||
            cxx_module_prefix_has(tokens, first, body_open, source, "inline") ||
            cxx_module_prefix_has(tokens, first, body_open, source, "constexpr") ||
            cxx_module_prefix_has(tokens, first, body_open, source, "consteval") ||
            cxx_module_prefix_has(tokens, first, body_open, source, "class") ||
            cxx_module_prefix_has(tokens, first, body_open, source, "struct") ||
            cxx_module_prefix_has(tokens, first, body_open, source, "union") ||
            cxx_module_prefix_has(tokens, first, body_open, source, "enum") ||
            cxx_module_prefix_has(tokens, first, body_open, source, "namespace");
        if (!preserve_body) {
            if (!cxx_module_buffer_append(
                    output, source + begin_byte,
                    tokens[body_open].begin - begin_byte) ||
                !cxx_module_buffer_text(output, ";\n")) return false;
            return true;
        }
    }
    if (body_open >= end) {
        is_type_or_alias = cxx_module_prefix_has(tokens, first, end, source,
                                                  "template") ||
            cxx_module_prefix_has(tokens, first, end, source, "class") ||
            cxx_module_prefix_has(tokens, first, end, source, "struct") ||
            cxx_module_prefix_has(tokens, first, end, source, "union") ||
            cxx_module_prefix_has(tokens, first, end, source, "enum") ||
            cxx_module_prefix_has(tokens, first, end, source, "namespace") ||
            cxx_module_prefix_has(tokens, first, end, source, "using") ||
            cxx_module_prefix_has(tokens, first, end, source, "typedef") ||
            cxx_module_prefix_has(tokens, first, end, source, "concept") ||
            cxx_module_prefix_has(tokens, first, end, source, "static_assert");
        is_function = false;
        for (size_t index = first; index < end; ++index) {
            if ((cxx_module_punct(source, &tokens[index], '=') ||
                 cxx_module_punct(source, &tokens[index], '{')) &&
                !is_function) {
                break;
            }
            if (cxx_module_punct(source, &tokens[index], '(')) {
                is_function = true;
                break;
            }
        }
        is_inline = cxx_module_prefix_has(tokens, first, end, source, "inline");
        if (!is_type_or_alias && !is_function) {
            for (size_t index = first; index < end; ++index) {
                if (cxx_module_punct(source, &tokens[index], '=') ||
                    cxx_module_punct(source, &tokens[index], '{')) {
                    initializer = index;
                    break;
                }
            }
            if (cxx_module_prefix_has(tokens, first, end, source,
                                      "constexpr") || is_inline) {
                if (!is_inline &&
                    !cxx_module_buffer_text(output, "inline ")) return false;
                if (!cxx_module_buffer_append(output, source + begin_byte,
                                              end_byte - begin_byte)) return false;
                return cxx_module_buffer_text(output, "\n");
            }
            if (!cxx_module_prefix_has(tokens, first, end, source, "extern") &&
                !cxx_module_buffer_text(output, "extern ")) return false;
            if (initializer < end) {
                if (!cxx_module_buffer_append(
                        output, source + begin_byte,
                        tokens[initializer].begin - begin_byte)) return false;
                return cxx_module_buffer_text(output, ";\n");
            }
        }
    }
    if (!cxx_module_buffer_append(output, source + begin_byte,
                                  end_byte - begin_byte)) return false;
    return cxx_module_buffer_text(output, "\n");
}

static bool cxx_module_append_module_namespace_open(
    CxxModuleBuffer* output, const char* module_name) {
    size_t length;
    const char* partition;
    if (!output || !module_name || !*module_name) return false;
    partition = strchr(module_name, ':');
    length = partition ? (size_t)(partition - module_name)
                       : strlen(module_name);
    if (length == 0u ||
        !cxx_module_buffer_text(output,
                                "inline namespace __rcc_module_")) {
        return false;
    }
    for (size_t index = 0; index < length; ++index) {
        char encoded[3];
        int written = snprintf(encoded, sizeof(encoded), "%02x",
                               (unsigned char)module_name[index]);
        if (written != 2 ||
            !cxx_module_buffer_append(output, encoded, 2u)) return false;
    }
    return cxx_module_buffer_text(output, " {\n");
}

static bool cxx_module_append_interface_record(CxxModuleBuffer* records,
                                               char visibility,
                                               const CxxModuleBuffer* content,
                                               const char* module_name) {
    CxxModuleBuffer wrapped = {0};
    const CxxModuleBuffer* stored = content;
    char header[32];
    int header_length;
    if (!records || !content ||
        (visibility != 'E' && visibility != 'P' && visibility != 'H')) {
        return false;
    }
    if (module_name) {
        if (!cxx_module_append_module_namespace_open(&wrapped, module_name) ||
            !cxx_module_buffer_append(&wrapped, content->data,
                                      content->length) ||
            !cxx_module_buffer_text(&wrapped, "\n}\n")) {
            rcc_free(wrapped.data);
            return false;
        }
        stored = &wrapped;
    }
    header_length = snprintf(header, sizeof(header), "%c %lu\n", visibility,
                             (unsigned long)stored->length);
    bool ok = header_length > 0 && (size_t)header_length < sizeof(header) &&
        cxx_module_buffer_append(records, header, (size_t)header_length) &&
        cxx_module_buffer_append(records, stored->data, stored->length) &&
        cxx_module_buffer_text(records, "\n");
    rcc_free(wrapped.data);
    return ok;
}

static bool cxx_module_append_header_unit_records(
    CxxModuleBuffer* records, const char* header_name,
    const CxxModuleSegmentList* segments, uint64_t fingerprint_hash) {
    CxxModuleBuffer state = {0};
    char hash_text[32];
    char count_text[32];
    int hash_length;
    int count_length;
    bool ok = false;
    if (!records || !header_name || !segments || segments->count == 0u) {
        return false;
    }
    hash_length = snprintf(hash_text, sizeof(hash_text), "%016llx",
                           (unsigned long long)fingerprint_hash);
    count_length = snprintf(count_text, sizeof(count_text), "%lu",
                            (unsigned long)segments->count);
    ok = hash_length > 0 && (size_t)hash_length < sizeof(hash_text) &&
        count_length > 0 && (size_t)count_length < sizeof(count_text) &&
        cxx_module_buffer_text(&state, header_name) &&
        cxx_module_buffer_text(&state, "\n") &&
        cxx_module_buffer_append(&state, hash_text, (size_t)hash_length) &&
        cxx_module_buffer_text(&state, "\n") &&
        cxx_module_buffer_append(&state, count_text,
                                 (size_t)count_length) &&
        cxx_module_buffer_text(&state, "\n");
    for (size_t index = 0; ok && index < segments->count; ++index) {
        ok = cxx_module_buffer_text(
                 &state,
                 segments->items[index].visibility == 'E' ? "E " : "P ") &&
            cxx_module_buffer_text(&state,
                                   segments->items[index].header_path) &&
            cxx_module_buffer_text(&state, "\n");
    }
    if (ok) {
        ok = cxx_module_append_interface_record(records, 'H', &state, NULL);
    }
    for (size_t index = 0; ok && index < segments->count; ++index) {
        ok = cxx_module_append_interface_record(
            records, segments->items[index].visibility,
            &segments->items[index].contents, NULL);
    }
    rcc_free(state.data);
    return ok;
}

static bool cxx_module_private_declaration_shareable(
    const char* source, CxxModuleToken* tokens, size_t first, size_t end) {
    if (first >= end) return false;
    for (size_t index = first; index < end; ++index) {
        if (cxx_module_token_is(source, &tokens[index], "static")) {
            return false;
        }
        if (cxx_module_punct(source, &tokens[index], '{') ||
            cxx_module_punct(source, &tokens[index], '=') ||
            cxx_module_punct(source, &tokens[index], ';')) {
            break;
        }
    }
    if (cxx_module_token_is(source, &tokens[first], "namespace") &&
        first + 1u < end && cxx_module_punct(source, &tokens[first + 1u], '{')) {
        return false;
    }
    if (cxx_module_token_is(source, &tokens[first], "extern") &&
        first + 2u < end && !tokens[first + 1u].identifier &&
        source[tokens[first + 1u].begin] == '"' &&
        cxx_module_punct(source, &tokens[first + 2u], '{')) {
        return false;
    }
    return true;
}

static bool cxx_module_export_declaration_valid_depth(
    const char* source, CxxModuleToken* tokens, size_t first, size_t end,
    unsigned depth);

static bool cxx_module_export_sequence_valid(
    const char* source, CxxModuleToken* tokens, size_t first, size_t end,
    unsigned depth) {
    size_t cursor = first;
    if (depth > RCC_CXX_MODULE_MAX_IMPORT_DEPTH) return false;
    while (cursor < end) {
        size_t declaration_end;
        size_t body_open;
        size_t body_close;
        if (cxx_module_punct(source, &tokens[cursor], ';')) {
            ++cursor;
            continue;
        }
        if (cxx_module_token_is(source, &tokens[cursor], "export")) {
            ++cursor;
            if (cursor >= end) return false;
            if (cxx_module_punct(source, &tokens[cursor], '{')) {
                size_t close = cxx_module_find_matching_brace(
                    source, tokens, end, cursor);
                if (close == end ||
                    !cxx_module_export_sequence_valid(
                        source, tokens, cursor + 1u, close, depth + 1u)) {
                    return false;
                }
                cursor = close + 1u;
                if (cursor < end &&
                    cxx_module_punct(source, &tokens[cursor], ';')) {
                    ++cursor;
                }
                continue;
            }
        }
        declaration_end = cxx_module_find_export_declaration_end(
            source, tokens, end, cursor, &body_open, &body_close);
        if (declaration_end <= cursor || declaration_end > end ||
            !cxx_module_export_declaration_valid_depth(
                source, tokens, cursor, declaration_end, depth + 1u)) {
            return false;
        }
        cursor = declaration_end;
    }
    return true;
}

static bool cxx_module_export_declaration_valid_depth(
    const char* source, CxxModuleToken* tokens, size_t first, size_t end,
    unsigned depth) {
    size_t body_open;
    size_t body_close;
    size_t declaration_end;
    bool namespace_definition = false;
    if (first >= end || depth > RCC_CXX_MODULE_MAX_IMPORT_DEPTH) return false;
    for (size_t index = first; index < end; ++index) {
        if (cxx_module_token_is(source, &tokens[index], "static")) {
            return false;
        }
        if (cxx_module_token_is(source, &tokens[index], "namespace") &&
            index + 1u < end &&
            cxx_module_punct(source, &tokens[index + 1u], '{')) {
            return false;
        }
        if (cxx_module_punct(source, &tokens[index], '{') ||
            cxx_module_punct(source, &tokens[index], '=') ||
            cxx_module_punct(source, &tokens[index], ';')) {
            break;
        }
    }
    declaration_end = cxx_module_find_export_declaration_end(
        source, tokens, end, first, &body_open, &body_close);
    if (declaration_end != end || body_open >= end || body_close >= end) {
        return true;
    }
    for (size_t index = first; index < body_open; ++index) {
        if (cxx_module_token_is(source, &tokens[index], "namespace")) {
            namespace_definition = true;
            break;
        }
    }
    return !namespace_definition ||
        cxx_module_export_sequence_valid(source, tokens, body_open + 1u,
                                         body_close, depth + 1u);
}

static bool cxx_module_export_declaration_valid(
    const char* source, CxxModuleToken* tokens, size_t first, size_t end) {
    return cxx_module_export_declaration_valid_depth(source, tokens, first,
                                                     end, 0u);
}

static bool cxx_module_collect_export_block(const char* source,
                                            CxxModuleToken* tokens,
                                            size_t first, size_t close,
                                            const char* module_name,
                                            char* error,
                                            size_t error_capacity,
                                            CxxModuleBuffer* exports) {
    size_t cursor = first;
    while (cursor < close) {
        size_t end;
        size_t body_open;
        size_t body_close;
        if (cxx_module_punct(source, &tokens[cursor], ';')) {
            ++cursor;
            continue;
        }
        if (cxx_module_token_is(source, &tokens[cursor], "export")) {
            ++cursor;
            if (cursor >= close) return false;
        }
        if (cxx_module_punct(source, &tokens[cursor], '{')) return false;
        end = cxx_module_find_export_declaration_end(
            source, tokens, close, cursor, &body_open, &body_close);
        CxxModuleBuffer declaration = {0};
        if (end <= cursor || end > close) return false;
        if (!cxx_module_export_declaration_valid(source, tokens, cursor,
                                                 end)) {
            snprintf(error, error_capacity,
                     "an exported declaration cannot have internal linkage");
            return false;
        }
        if (
            !cxx_module_export_span(source, tokens, cursor, end,
                                    body_open, body_close, &declaration) ||
            !cxx_module_append_interface_record(exports, 'E', &declaration,
                                                module_name)) {
            rcc_free(declaration.data);
            return false;
        }
        rcc_free(declaration.data);
        cursor = end;
    }
    return true;
}

static bool cxx_module_is_header_import(const char* source,
                                        CxxModuleToken* tokens,
                                        size_t first, size_t semicolon) {
    if (first >= semicolon) return false;
    return (!tokens[first].identifier &&
            source[tokens[first].begin] == '"') ||
        cxx_module_punct(source, &tokens[first], '<');
}

static char* cxx_module_parse_header_import(const char* source,
                                            CxxModuleToken* tokens,
                                            size_t first, size_t semicolon) {
    if (!source || !tokens || first >= semicolon) return NULL;
    if (first + 1u == semicolon && !tokens[first].identifier &&
        source[tokens[first].begin] == '"' &&
        tokens[first].end > tokens[first].begin + 1u &&
        source[tokens[first].end - 1u] == '"' &&
        tokens[first].end - tokens[first].begin < RCC_MAX_PATH) {
        return cxx_module_copy_span(source, tokens[first].begin,
                                    tokens[first].end);
    }
    if (cxx_module_punct(source, &tokens[first], '<') &&
        semicolon > first + 2u &&
        cxx_module_punct(source, &tokens[semicolon - 1u], '>')) {
        size_t begin = tokens[first].begin;
        size_t end = tokens[semicolon - 1u].end;
        if (end - begin >= RCC_MAX_PATH) return NULL;
        for (size_t index = first; index < semicolon; ++index) {
            for (size_t offset = tokens[index].begin;
                 offset < tokens[index].end; ++offset) {
                if (source[offset] == '\n' || source[offset] == '\r') {
                    return NULL;
                }
            }
        }
        return cxx_module_copy_span(source, begin, end - begin);
    }
    return NULL;
}

static char* cxx_module_resolve_relative_import(const char* source,
                                                CxxModuleToken* tokens,
                                                size_t first, size_t end,
                                                const char* current_module) {
    CxxModuleBuffer name_buffer = {0};
    char* name;
    size_t length;
    const char* colon;
    size_t prefix_length;
    for (size_t index = first; index < end; ++index) {
        if (!tokens[index].identifier &&
            !(tokens[index].end - tokens[index].begin == 1u &&
              (source[tokens[index].begin] == '.' ||
               source[tokens[index].begin] == ':'))) {
            rcc_free(name_buffer.data);
            return NULL;
        }
        if (!cxx_module_buffer_append(&name_buffer,
                                      source + tokens[index].begin,
                                      tokens[index].end - tokens[index].begin)) {
            rcc_free(name_buffer.data);
            return NULL;
        }
    }
    name = name_buffer.data;
    length = name_buffer.length;
    if (!name || length >= RCC_MAX_PATH) {
        rcc_free(name);
        return NULL;
    }
    if (name[0] == ':') {
        colon = current_module ? strchr(current_module, ':') : NULL;
        prefix_length = colon ? (size_t)(colon - current_module)
                              : (current_module ? strlen(current_module) : 0u);
        if (prefix_length == 0u || prefix_length + length >= RCC_MAX_PATH) {
            rcc_free(name);
            return NULL;
        }
        {
            char* full = rcc_alloc(prefix_length + length + 1u);
            if (!full) {
                rcc_free(name);
                return NULL;
            }
            memcpy(full, current_module, prefix_length);
            memcpy(full + prefix_length, name, length + 1u);
            rcc_free(name);
            name = full;
        }
    }
    return name;
}

static bool cxx_module_partition_is_local(const char* import_name,
                                         const char* current_module) {
    const char* import_partition = import_name ? strchr(import_name, ':') : NULL;
    const char* current_partition = current_module
        ? strchr(current_module, ':') : NULL;
    size_t import_primary_length;
    size_t current_primary_length;
    if (!import_partition) return true;
    if (!current_module) return false;
    import_primary_length = (size_t)(import_partition - import_name);
    current_primary_length = current_partition
        ? (size_t)(current_partition - current_module)
        : strlen(current_module);
    return import_primary_length == current_primary_length &&
        memcmp(import_name, current_module, import_primary_length) == 0;
}

static bool cxx_module_same_primary(const char* left, const char* right) {
    const char* left_partition = left ? strchr(left, ':') : NULL;
    const char* right_partition = right ? strchr(right, ':') : NULL;
    size_t left_length;
    size_t right_length;
    if (!left || !right) return false;
    left_length = left_partition ? (size_t)(left_partition - left)
                                 : strlen(left);
    right_length = right_partition ? (size_t)(right_partition - right)
                                   : strlen(right);
    return left_length == right_length &&
        memcmp(left, right, left_length) == 0;
}

static bool cxx_module_directory_of(const char* path, char* output,
                                    size_t capacity) {
    const char* slash;
    const char* backslash;
    const char* separator;
    size_t length;
    if (!path || !output || capacity == 0u) return false;
    slash = strrchr(path, '/');
    backslash = strrchr(path, '\\');
    separator = slash;
    if (backslash && (!separator || backslash > separator)) {
        separator = backslash;
    }
    if (!separator) return rcc_copy_path(output, capacity, ".");
    length = (size_t)(separator - path);
    if (length == 0u) length = 1u;
    if (length + 1u > capacity) return false;
    memcpy(output, path, length);
    output[length] = '\0';
    return true;
}

static bool cxx_module_absolute_path(const char* path, char* output,
                                     size_t capacity) {
    if (!path || !*path || !output || capacity == 0u ||
        strchr(path, '\n') || strchr(path, '\r')) return false;
#if defined(_WIN32)
    return _fullpath(output, path, capacity) != NULL;
#else
    if (path[0] == '/') return rcc_copy_path(output, capacity, path);
    char current_directory[RCC_MAX_PATH];
    if (!getcwd(current_directory, sizeof(current_directory))) return false;
    size_t directory_length = strlen(current_directory);
    size_t path_length = strlen(path);
    if (directory_length + path_length + 2u > capacity) return false;
    memcpy(output, current_directory, directory_length);
    output[directory_length] = '/';
    memcpy(output + directory_length + 1u, path, path_length + 1u);
    return true;
#endif
}

static bool cxx_module_canonical_path(const char* path, char* output,
                                      size_t capacity) {
    if (!path || !*path || !output || capacity == 0u ||
        strchr(path, '\n') || strchr(path, '\r')) return false;
#if defined(_WIN32)
    return _fullpath(output, path, capacity) != NULL;
#else
    return realpath(path, output) != NULL;
#endif
}

static bool cxx_module_header_path_equal(const char* left,
                                         const char* right) {
    if (!left || !right) return false;
    while (*left && *right) {
        unsigned char left_char = (unsigned char)*left++;
        unsigned char right_char = (unsigned char)*right++;
#if defined(_WIN32)
        if (left_char == '/') left_char = '\\';
        if (right_char == '/') right_char = '\\';
        left_char = (unsigned char)tolower(left_char);
        right_char = (unsigned char)tolower(right_char);
#endif
        if (left_char != right_char) return false;
    }
    return *left == '\0' && *right == '\0';
}

static bool cxx_module_header_paths_contains(const CxxModuleNameList* paths,
                                              const char* path) {
    if (!paths || !path) return false;
    for (size_t index = 0; index < paths->count; ++index) {
        if (cxx_module_header_path_equal(paths->items[index], path)) {
            return true;
        }
    }
    return false;
}

static bool cxx_module_header_paths_add(CxxModuleNameList* paths,
                                       const char* path) {
    if (!paths || !path || !*path) return false;
    if (cxx_module_header_paths_contains(paths, path)) return true;
    return cxx_module_names_add(paths, path);
}

static bool cxx_module_header_stack_contains(
    const CxxModuleLoadContext* context, const char* path) {
    if (!context || !path) return false;
    for (size_t index = 0; index < context->header_stack_count; ++index) {
        if (cxx_module_header_path_equal(context->header_stack[index], path)) {
            return true;
        }
    }
    return false;
}

static uint64_t cxx_module_hash_option(uint64_t hash, unsigned char tag,
                                      const char* value) {
    hash ^= tag;
    hash *= UINT64_C(1099511628211);
    for (const unsigned char* cursor = (const unsigned char*)value;
         cursor && *cursor; ++cursor) {
        hash ^= *cursor;
        hash *= UINT64_C(1099511628211);
    }
    hash ^= 0u;
    hash *= UINT64_C(1099511628211);
    return hash;
}

static uint64_t cxx_module_configuration_hash(void) {
    uint64_t hash = UINT64_C(14695981039346656037);
    char option[32];
    for (int index = 0; index < g_opts.include_count; ++index) {
        hash = cxx_module_hash_option(hash, 'I', g_opts.include_paths[index]);
    }
    for (int index = 0; index < g_opts.define_count; ++index) {
        hash = cxx_module_hash_option(hash, 'D', g_opts.defines[index]);
    }
    for (int index = 0; index < g_opts.undef_count; ++index) {
        hash = cxx_module_hash_option(hash, 'U', g_opts.undefines[index]);
    }
    hash = cxx_module_hash_option(hash, 'F',
                                  g_opts.freestanding ? "1" : "0");
    hash = cxx_module_hash_option(hash, 'N', g_opts.nostdinc ? "1" : "0");
    hash = cxx_module_hash_option(hash, 'S', g_opts.sse_enabled ? "1" : "0");
    hash = cxx_module_hash_option(hash, '2', g_opts.sse2_enabled ? "1" : "0");
    snprintf(option, sizeof(option), "%u", (unsigned)g_opts.cxx_itanium_abi);
    return cxx_module_hash_option(hash, 'A', option);
}

static bool cxx_module_artifact_path(const char* directory,
                                     const char* module_name,
                                     TargetArch target_arch, int standard,
                                     RccCxxItaniumAbi abi,
                                     uint64_t macro_state_hash,
                                     char* output, size_t capacity) {
    size_t directory_length;
    size_t name_length;
    size_t slug_length = 0u;
    char suffix[64];
    int suffix_length;
    size_t needed;
    size_t cursor;
    if (!directory || !module_name || !output || capacity == 0u ||
        !cxx_module_name_valid(module_name)) return false;
    directory_length = strlen(directory);
    name_length = strlen(module_name);
    for (size_t index = 0; index < name_length; ++index) {
        size_t addition = module_name[index] == ':' ? 3u : 1u;
        if (slug_length > SIZE_MAX - addition) return false;
        slug_length += addition;
    }
    suffix_length = snprintf(suffix, sizeof(suffix),
                             ".%s.cxx%d.a%u.m%016llx.v11.rmi",
                             target_arch == ARCH_X64 ? "x64" : "x86",
                             standard, (unsigned)abi,
                             (unsigned long long)macro_state_hash);
    if (suffix_length < 0 || (size_t)suffix_length >= sizeof(suffix) ||
        directory_length > SIZE_MAX - slug_length -
                           (size_t)suffix_length - 2u) return false;
    needed = directory_length + slug_length + (size_t)suffix_length + 2u;
    if (needed >= capacity) return false;
    memcpy(output, directory, directory_length);
    cursor = directory_length;
    if (cursor && output[cursor - 1u] != '/' && output[cursor - 1u] != '\\') {
        output[cursor++] = '/';
    }
    for (size_t index = 0; index < name_length; ++index) {
        if (module_name[index] == ':') {
            memcpy(output + cursor, "%3A", 3u);
            cursor += 3u;
        } else {
            output[cursor++] = module_name[index];
        }
    }
    memcpy(output + cursor, suffix, (size_t)suffix_length + 1u);
    return true;
}

static uint64_t cxx_module_hash(const void* bytes, size_t length) {
    const unsigned char* cursor = bytes;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (size_t index = 0; index < length; ++index) {
        hash ^= cursor[index];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static uint64_t cxx_module_hash_prefixed(const char* prefix,
                                         const void* bytes,
                                         size_t length) {
    const unsigned char* cursor = bytes;
    uint64_t hash = cxx_module_hash(prefix, strlen(prefix));
    for (size_t index = 0; index < length; ++index) {
        hash ^= cursor[index];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static bool cxx_module_build_payload(const char* module_name,
                                     const char* source_path,
                                     const char* source_input_name,
                                     const CxxModuleNameList* dependencies,
                                     const CxxModuleNameList* reexports,
                                     const char* exports, size_t exports_size,
                                     CxxModuleBuffer* payload) {
    if (!cxx_module_buffer_text(payload, module_name) ||
        !cxx_module_buffer_text(payload, "\n") ||
        !cxx_module_buffer_text(payload, source_path) ||
        !cxx_module_buffer_text(payload, "\n") ||
        !cxx_module_buffer_text(payload, source_input_name) ||
        !cxx_module_buffer_text(payload, "\n")) return false;
    for (size_t index = 0; index < dependencies->count; ++index) {
        if (!cxx_module_buffer_text(
                payload,
                cxx_module_name_list_contains(reexports,
                                              dependencies->items[index])
                    ? "R:" : "P:") ||
            !cxx_module_buffer_text(payload, dependencies->items[index]) ||
            !cxx_module_buffer_text(payload, "\n")) return false;
    }
    return cxx_module_buffer_append(payload, exports, exports_size);
}

static bool cxx_module_artifact_bytes(const char* module_name,
                                      const char* source_path,
                                      const char* source_input_name,
                                      const CxxModuleNameList* dependencies,
                                      const CxxModuleNameList* reexports,
                                      const char* exports, size_t exports_size,
                                      const char* preprocessed_source,
                                      uint64_t import_macro_state_hash,
                                      TargetArch target_arch, int standard,
                                      RccCxxItaniumAbi abi,
                                      uint64_t macro_state_hash,
                                      uint64_t dependency_state_hash,
                                      CxxModuleBuffer* artifact) {
    CxxModuleBuffer payload = {0};
    char prefix[160];
    char header[160];
    int prefix_size;
    int header_size;
    unsigned target_bits = target_arch == ARCH_X64 ? 64u : 32u;
    uint64_t source_state_hash = cxx_module_hash(
        preprocessed_source, strlen(preprocessed_source));
    for (size_t byte = 0; byte < sizeof(import_macro_state_hash); ++byte) {
        unsigned char value =
            (unsigned char)(import_macro_state_hash >> (byte * 8u));
        source_state_hash ^= value;
        source_state_hash *= UINT64_C(1099511628211);
    }
    uint64_t artifact_checksum;
    bool ok = false;
    if (!cxx_module_build_payload(module_name, source_path, source_input_name,
                                  dependencies, reexports, exports,
                                  exports_size, &payload)) goto done;
    prefix_size = snprintf(prefix, sizeof(prefix),
                           "RCCBMI11 %u %d %u %016llx %lu %lu %016llx %016llx ",
                           target_bits, standard, (unsigned)abi,
                           (unsigned long long)macro_state_hash,
                           (unsigned long)dependencies->count,
                           (unsigned long)payload.length,
                           (unsigned long long)source_state_hash,
                           (unsigned long long)dependency_state_hash);
    if (prefix_size < 0 || (size_t)prefix_size >= sizeof(prefix)) goto done;
    artifact_checksum = cxx_module_hash_prefixed(
        prefix, payload.data, payload.length);
    header_size = snprintf(header, sizeof(header), "%s%016llx\n", prefix,
                           (unsigned long long)artifact_checksum);
    if (header_size < 0 || (size_t)header_size >= sizeof(header) ||
        !cxx_module_buffer_append(artifact, header, (size_t)header_size) ||
        !cxx_module_buffer_append(artifact, payload.data, payload.length)) {
        goto done;
    }
    ok = true;
done:
    rcc_free(payload.data);
    return ok;
}

static bool cxx_module_read_all(const char* path, char** bytes_out,
                                size_t* size_out) {
    FILE* file;
    long end;
    char* bytes;
    if (!path || !bytes_out || !size_out) return false;
    *bytes_out = NULL;
    *size_out = 0u;
    file = fopen(path, "rb");
    if (!file) return false;
    if (fseek(file, 0, SEEK_END) != 0 || (end = ftell(file)) < 0 ||
        (unsigned long)end > RCC_CXX_MODULE_MAX_ARTIFACT ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    bytes = rcc_alloc((size_t)end + 1u);
    if (!bytes) {
        fclose(file);
        return false;
    }
    {
        bool read_ok = fread(bytes, 1u, (size_t)end, file) == (size_t)end;
        bool close_ok = fclose(file) == 0;
        if (!read_ok || !close_ok) {
            rcc_free(bytes);
            return false;
        }
    }
    bytes[end] = '\0';
    *bytes_out = bytes;
    *size_out = (size_t)end;
    return true;
}

static bool cxx_module_find_artifact_path(CxxModuleLoadContext* context,
                                          const char* module_name,
                                          char* path, size_t capacity) {
    char candidate[RCC_MAX_PATH];
    if (cxx_module_artifact_path(context->source_directory, module_name,
                                 context->target_arch, context->standard,
                                 context->abi, context->macro_state_hash,
                                 candidate, sizeof(candidate))) {
        FILE* file = fopen(candidate, "rb");
        if (file) {
            fclose(file);
            return rcc_copy_path(path, capacity, candidate);
        }
    }
    for (int index = 0; index < context->include_count; ++index) {
        if (!cxx_module_artifact_path(context->include_paths[index],
                                      module_name, context->target_arch,
                                      context->standard, context->abi,
                                      context->macro_state_hash, candidate,
                                      sizeof(candidate))) continue;
        FILE* file = fopen(candidate, "rb");
        if (file) {
            fclose(file);
            return rcc_copy_path(path, capacity, candidate);
        }
    }
    if (cxx_module_artifact_path(".", module_name, context->target_arch,
                                 context->standard, context->abi,
                                 context->macro_state_hash, candidate,
                                 sizeof(candidate))) {
        FILE* file = fopen(candidate, "rb");
        if (file) {
            fclose(file);
            return rcc_copy_path(path, capacity, candidate);
        }
    }
    return false;
}

static bool cxx_module_dependency_state_hash(
    CxxModuleLoadContext* context, const CxxModuleNameList* dependencies,
    uint64_t* hash_out) {
    uint64_t hash = UINT64_C(14695981039346656037);
    if (!context || !dependencies || !hash_out) return false;
    for (size_t index = 0; index < dependencies->count; ++index) {
        char artifact_path[RCC_MAX_PATH];
        char* artifact = NULL;
        size_t artifact_size = 0u;
        uint64_t artifact_hash;
        const unsigned char separator = 0u;
        if (!cxx_module_find_artifact_path(context,
                                           dependencies->items[index],
                                           artifact_path,
                                           sizeof(artifact_path)) ||
            !cxx_module_read_all(artifact_path, &artifact, &artifact_size)) {
            rcc_free(artifact);
            return false;
        }
        for (const unsigned char* name =
                 (const unsigned char*)dependencies->items[index]; *name;
             ++name) {
            hash ^= *name;
            hash *= UINT64_C(1099511628211);
        }
        hash ^= separator;
        hash *= UINT64_C(1099511628211);
        artifact_hash = cxx_module_hash(artifact, artifact_size);
        for (size_t byte = 0; byte < sizeof(artifact_hash); ++byte) {
            hash ^= (unsigned char)(artifact_hash >> (byte * 8u));
            hash *= UINT64_C(1099511628211);
        }
        rcc_free(artifact);
    }
    *hash_out = hash;
    return true;
}

static void cxx_module_name_list_remove(CxxModuleNameList* list,
                                       const char* name) {
    if (!list || !name) return;
    for (size_t index = 0; index < list->count; ++index) {
        if (strcmp(list->items[index], name) != 0) continue;
        rcc_free(list->items[index]);
        if (index + 1u < list->count) {
            memmove(&list->items[index], &list->items[index + 1u],
                    (list->count - index - 1u) * sizeof(list->items[0]));
        }
        --list->count;
        return;
    }
}

static bool cxx_module_source_state_matches(CxxModuleLoadContext* context,
                                           const char* source_path,
                                           const char* source_input_name,
                                           uint64_t expected_hash) {
    Preprocessor* pp;
    char* source;
    const char* preprocessing_path = source_path;
    FILE* file;
    int saved_errors = g_error_count;
    int saved_warnings = g_warning_count;
    uint64_t import_macro_state_hash = 0u;
    bool matches = false;
    if (!context || !context->argv || !source_path || !source_input_name) {
        return false;
    }
    file = fopen(source_input_name, "rb");
    if (file) {
        fclose(file);
        preprocessing_path = source_input_name;
    }
    pp = cxx_preprocessor_new(context->argv);
    if (!pp) {
        g_error_count = saved_errors;
        g_warning_count = saved_warnings;
        return false;
    }
    source = pp_process_file(pp, preprocessing_path);
    if (source && g_error_count == saved_errors &&
        pp_module_import_state_hash(pp, &import_macro_state_hash)) {
        uint64_t source_state_hash = cxx_module_hash(source, strlen(source));
        for (size_t byte = 0; byte < sizeof(import_macro_state_hash); ++byte) {
            unsigned char value =
                (unsigned char)(import_macro_state_hash >> (byte * 8u));
            source_state_hash ^= value;
            source_state_hash *= UINT64_C(1099511628211);
        }
        matches = source_state_hash == expected_hash;
    }
    rcc_free(source);
    pp_free(pp);
    g_error_count = saved_errors;
    g_warning_count = saved_warnings;
    return matches;
}

static bool cxx_module_rebuild_source(CxxModuleLoadContext* context,
                                      const char* source_path,
                                      const char* source_input_name) {
    CompilerOptions saved_options = g_opts;
    int saved_standard = g_cxx_standard;
    int saved_errors = g_error_count;
    int saved_warnings = g_warning_count;
    int result = 1;
    const char* compile_path = source_path;
    FILE* file = source_input_name ? fopen(source_input_name, "rb") : NULL;
    if (file) {
        fclose(file);
        compile_path = source_input_name;
    }
    if (!context || !context->argv || !source_path ||
        !rcc_copy_path(g_opts.input_file, sizeof(g_opts.input_file),
                       compile_path)) goto done;
    g_opts.input_count = 1;
    g_opts.input_files[0] = g_opts.input_file;
    g_opts.output_file[0] = '\0';
    g_opts.output_format = OUTPUT_OBJ;
    g_opts.output_format_explicit = true;
    g_opts.preprocess_only = false;
    g_opts.emit_dependencies = false;
    g_opts.dependency_file[0] = '\0';
    if (!rcc_derive_output_path(g_opts.input_file, ".ro",
                                g_opts.output_file,
                                sizeof(g_opts.output_file))) {
        goto done;
    }
    result = compile_current_input(context->argv);
done:
    g_opts = saved_options;
    g_cxx_standard = saved_standard;
    g_error_count = saved_errors;
    g_warning_count = saved_warnings;
    return result == 0;
}

static bool cxx_module_load_artifact(CxxModuleLoadContext* context,
                                     const char* requested_name,
                                     CxxModuleBuffer* imports,
                                     bool visible) {
    char artifact_path[RCC_MAX_PATH];
    char* bytes = NULL;
    size_t size = 0u;
    unsigned target_bits;
    unsigned abi;
    int standard;
    unsigned long dependency_count_value;
    unsigned long payload_size_value;
    size_t dependency_count;
    size_t payload_size;
    unsigned long long expected_hash;
    unsigned long long source_state_hash;
    unsigned long long dependency_state_hash;
    unsigned long long macro_state_hash;
    int header_bytes = 0;
    char checksum_prefix[128];
    int checksum_prefix_size;
    char* payload;
    char* cursor;
    char* payload_end;
    char* name_end;
    char* source_end;
    char* source_input_end;
    char* module_name = NULL;
    char* source_path = NULL;
    char* source_input_name = NULL;
    CxxModuleNameList dependencies = {0};
    CxxModuleNameList reexports = {0};
    CxxModuleSegmentList pending_header_segments = {0};
    CxxModuleNameList pending_header_visible_paths = {0};
    size_t pending_header_payload_records = 0u;
    bool private_visible = cxx_module_same_primary(
        requested_name, context ? context->current_module : NULL);
    bool rebuilt_stale_artifact = false;
    bool rebuilt_stale_dependency = false;
    bool rebuilt_stale_header = false;
    bool loaded_private_records = false;
    bool ok = false;
    for (size_t index = 0; index < context->stack_count; ++index) {
        if (strcmp(context->stack[index], requested_name) == 0) {
            snprintf(context->error, sizeof(context->error),
                     "cyclic C++ module dependency involving '%s'",
                     requested_name);
            return false;
        }
    }
    if ((visible &&
         cxx_module_name_list_contains(&context->exposed, requested_name) &&
         (!private_visible || cxx_module_name_list_contains(
                                  &context->private_exposed,
                                  requested_name))) ||
        (!visible &&
         cxx_module_name_list_contains(&context->loaded, requested_name) &&
         (!private_visible || cxx_module_name_list_contains(
                                  &context->private_exposed,
                                  requested_name)))) {
        return true;
    }
    if (context->stack_count >= RCC_CXX_MODULE_MAX_IMPORT_DEPTH) {
        snprintf(context->error, sizeof(context->error),
                 "C++ module dependency depth exceeds %u",
                 (unsigned)RCC_CXX_MODULE_MAX_IMPORT_DEPTH);
        return false;
    }
    if (!cxx_module_find_artifact_path(context, requested_name,
                                       artifact_path,
                                       sizeof(artifact_path))) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' was not found (expected %s.rmi)",
                 requested_name, requested_name);
        return false;
    }
reload_artifact:
    if (!cxx_module_read_all(artifact_path, &bytes, &size)) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' could not be read", requested_name);
        goto done;
    }
    pp_record_dependency(context->preprocessor, artifact_path);
    if (sscanf(bytes,
               "RCCBMI11 %u %d %u %llx %lu %lu %llx %llx %llx%n", &target_bits,
               &standard, &abi, &macro_state_hash, &dependency_count_value,
               &payload_size_value, &source_state_hash,
               &dependency_state_hash, &expected_hash, &header_bytes) != 9 ||
        header_bytes <= 0 ||
        payload_size_value > RCC_CXX_MODULE_MAX_ARTIFACT ||
        (size_t)header_bytes >= size || bytes[header_bytes] != '\n' ||
        (size_t)payload_size_value != size - (size_t)header_bytes - 1u) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' is corrupt or has an invalid header",
                 requested_name);
        goto done;
    }
    checksum_prefix_size = snprintf(
        checksum_prefix, sizeof(checksum_prefix),
        "RCCBMI11 %u %d %u %016llx %lu %lu %016llx %016llx ", target_bits,
        standard, abi, macro_state_hash,
        dependency_count_value, payload_size_value, source_state_hash,
        dependency_state_hash);
    if (checksum_prefix_size < 0 ||
        (size_t)checksum_prefix_size >= sizeof(checksum_prefix) ||
        cxx_module_hash_prefixed(checksum_prefix, bytes + header_bytes + 1,
                                 (size_t)payload_size_value) !=
            (uint64_t)expected_hash) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' is corrupt or has an invalid checksum",
                 requested_name);
        goto done;
    }
    dependency_count = (size_t)dependency_count_value;
    payload_size = (size_t)payload_size_value;
    if (target_bits != (context->target_arch == ARCH_X64 ? 64u : 32u) ||
        standard != context->standard || abi != (unsigned)context->abi) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' was built for a different target, C++ mode, or ABI",
                 requested_name);
        goto done;
    }
    if (macro_state_hash != (unsigned long long)context->macro_state_hash) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' was built with different macro or include-path options",
                 requested_name);
        goto done;
    }
    payload = bytes + header_bytes + 1;
    payload_end = payload + payload_size;
    if (memchr(payload, '\0', payload_size)) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' contains a truncated source payload",
                 requested_name);
        goto done;
    }
    name_end = memchr(payload, '\n', (size_t)(payload_end - payload));
    if (!name_end || name_end == payload ||
        (size_t)(name_end - payload) >= RCC_MAX_PATH) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' has an invalid module identity",
                 requested_name);
        goto done;
    }
    module_name = cxx_module_copy_span(payload, 0u,
                                       (size_t)(name_end - payload));
    if (!module_name || strcmp(module_name, requested_name) != 0) {
        snprintf(context->error, sizeof(context->error),
                 "module interface identity does not match import '%s'",
                 requested_name);
        goto done;
    }
    source_end = memchr(name_end + 1, '\n',
                        (size_t)(payload_end - name_end - 1));
    if (!source_end || source_end == name_end + 1 ||
        (size_t)(source_end - name_end - 1) >= RCC_MAX_PATH) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' has an invalid source path",
                 requested_name);
        goto done;
    }
    source_path = cxx_module_copy_span(name_end + 1, 0u,
                                       (size_t)(source_end - name_end - 1));
    if (!source_path) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory reading module source path '%s'",
                 requested_name);
        goto done;
    }
    source_input_end = memchr(source_end + 1, '\n',
                              (size_t)(payload_end - source_end - 1));
    if (!source_input_end || source_input_end == source_end + 1 ||
        (size_t)(source_input_end - source_end - 1) >= RCC_MAX_PATH) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' has an invalid source input name",
                 requested_name);
        goto done;
    }
    source_input_name = cxx_module_copy_span(
        source_end + 1, 0u,
        (size_t)(source_input_end - source_end - 1));
    if (!source_input_name) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory reading module input name '%s'",
                 requested_name);
        goto done;
    }
    if (!rebuilt_stale_artifact &&
        !cxx_module_source_state_matches(context, source_path,
                                         source_input_name,
                                         (uint64_t)source_state_hash)) {
        char module_directory[RCC_MAX_PATH];
        bool rebuild_ok = false;
        if (cxx_module_name_list_contains(&g_cxx_module_rebuilding,
                                          requested_name)) {
            snprintf(context->error, sizeof(context->error),
                     "cyclic stale C++ module rebuild involving '%s'",
                     requested_name);
            goto done;
        }
        if (!cxx_module_names_add(&g_cxx_module_rebuilding,
                                  requested_name)) {
            snprintf(context->error, sizeof(context->error),
                     "out of memory tracking stale module rebuild '%s'",
                     requested_name);
            goto done;
        }
        rebuild_ok = cxx_module_rebuild_source(context, source_path,
                                               source_input_name);
        cxx_module_name_list_remove(&g_cxx_module_rebuilding,
                                    requested_name);
        if (!rebuild_ok ||
            !cxx_module_directory_of(source_path, module_directory,
                                     sizeof(module_directory)) ||
            !cxx_module_artifact_path(module_directory, requested_name,
                                      context->target_arch, context->standard,
                                      context->abi, context->macro_state_hash,
                                      artifact_path, sizeof(artifact_path))) {
            snprintf(context->error, sizeof(context->error),
                     "automatic rebuild of stale module interface '%s' failed",
                     requested_name);
            goto done;
        }
        rebuilt_stale_artifact = true;
        rcc_free(source_path);
        source_path = NULL;
        rcc_free(source_input_name);
        source_input_name = NULL;
        rcc_free(module_name);
        module_name = NULL;
        rcc_free(bytes);
        bytes = NULL;
        size = 0u;
        goto reload_artifact;
    }
    cursor = source_input_end + 1;
    for (size_t dependency_index = 0;
         dependency_index < dependency_count; ++dependency_index) {
        char* line_end = memchr(cursor, '\n', (size_t)(payload_end - cursor));
        char* dependency;
        bool reexported;
        if (!line_end || (size_t)(line_end - cursor) < 3u ||
            (size_t)(line_end - cursor) >= RCC_MAX_PATH) {
            snprintf(context->error, sizeof(context->error),
                     "module interface '%s' has an invalid dependency list",
                     requested_name);
            goto done;
        }
        reexported = cursor[0] == 'R' && cursor[1] == ':';
        if (!reexported && !(cursor[0] == 'P' && cursor[1] == ':')) {
            snprintf(context->error, sizeof(context->error),
                     "module interface '%s' has an invalid dependency visibility marker",
                     requested_name);
            goto done;
        }
        dependency = cxx_module_copy_span(
            cursor, 2u, (size_t)(line_end - cursor));
        if (!dependency || !cxx_module_name_valid(dependency) ||
            !cxx_module_names_add(&dependencies, dependency) ||
            (reexported && !cxx_module_names_add(&reexports, dependency))) {
            rcc_free(dependency);
            snprintf(context->error, sizeof(context->error),
                     "module interface '%s' has an invalid dependency name",
                     requested_name);
            goto done;
        }
        rcc_free(dependency);
        cursor = line_end + 1;
    }
    context->stack[context->stack_count++] = module_name;
    module_name = NULL;
    for (size_t index = 0; index < dependencies.count; ++index) {
        if (!cxx_module_load_artifact(context, dependencies.items[index],
                                      imports,
                                      visible && cxx_module_name_list_contains(
                                          &reexports,
                                          dependencies.items[index]))) goto pop;
    }
    {
        uint64_t current_dependency_state_hash;
        if (!cxx_module_dependency_state_hash(
                context, &dependencies, &current_dependency_state_hash)) {
            snprintf(context->error, sizeof(context->error),
                     "could not fingerprint dependencies of module '%s'",
                     requested_name);
            goto pop;
        }
        if (current_dependency_state_hash !=
            (uint64_t)dependency_state_hash) {
            char module_directory[RCC_MAX_PATH];
            bool rebuild_ok;
            if (rebuilt_stale_dependency) {
                snprintf(context->error, sizeof(context->error),
                         "dependencies of module '%s' changed during automatic rebuild",
                         requested_name);
                goto pop;
            }
            if (cxx_module_name_list_contains(&g_cxx_module_rebuilding,
                                              requested_name)) {
                snprintf(context->error, sizeof(context->error),
                         "cyclic stale C++ module rebuild involving '%s'",
                         requested_name);
                goto pop;
            }
            if (!cxx_module_names_add(&g_cxx_module_rebuilding,
                                      requested_name)) {
                snprintf(context->error, sizeof(context->error),
                         "out of memory tracking stale module rebuild '%s'",
                         requested_name);
                goto pop;
            }
            rebuild_ok = cxx_module_rebuild_source(
                context, source_path, source_input_name);
            cxx_module_name_list_remove(&g_cxx_module_rebuilding,
                                        requested_name);
            if (!rebuild_ok ||
                !cxx_module_directory_of(source_path, module_directory,
                                         sizeof(module_directory)) ||
                !cxx_module_artifact_path(
                    module_directory, requested_name, context->target_arch,
                    context->standard, context->abi,
                    context->macro_state_hash, artifact_path,
                    sizeof(artifact_path))) {
                snprintf(context->error, sizeof(context->error),
                         "automatic rebuild of module '%s' with changed dependencies failed",
                         requested_name);
                goto pop;
            }
            rcc_free(context->stack[--context->stack_count]);
            rebuilt_stale_dependency = true;
            rcc_free(source_path);
            source_path = NULL;
            rcc_free(source_input_name);
            source_input_name = NULL;
            rcc_free(bytes);
            bytes = NULL;
            size = 0u;
            cxx_module_names_clear(&dependencies);
            cxx_module_names_clear(&reexports);
            goto reload_artifact;
        }
    }
    while (cursor < payload_end) {
        char* line_end = memchr(cursor, '\n',
                                (size_t)(payload_end - cursor));
        char length_text[32];
        char* parsed_end;
        unsigned long long record_length;
        size_t digit_count;
        char visibility;
        bool append_record;
        bool hidden_record;
        if (!line_end || (size_t)(line_end - cursor) < 3u ||
            cursor[1] != ' ' ||
            ((visibility = cursor[0]) != 'E' && visibility != 'P' &&
             visibility != 'H') ||
            (pending_header_payload_records > 0u && visibility == 'H')) {
            snprintf(context->error, sizeof(context->error),
                     "module interface '%s' has a malformed declaration record",
                     requested_name);
            goto pop;
        }
        digit_count = (size_t)(line_end - cursor) - 2u;
        if (digit_count == 0u || digit_count >= sizeof(length_text)) {
            snprintf(context->error, sizeof(context->error),
                     "module interface '%s' has an invalid declaration size",
                     requested_name);
            goto pop;
        }
        memcpy(length_text, cursor + 2u, digit_count);
        length_text[digit_count] = '\0';
        errno = 0;
        record_length = strtoull(length_text, &parsed_end, 10);
        if (errno || *parsed_end || record_length > (unsigned long long)(payload_end - line_end - 1)) {
            snprintf(context->error, sizeof(context->error),
                     "module interface '%s' has an invalid declaration size",
                     requested_name);
            goto pop;
        }
        cursor = line_end + 1;
        if (visibility == 'H') {
            char* header_name_end = memchr(cursor, '\n', (size_t)record_length);
            char* header_hash_end = NULL;
            char* header_count_end = NULL;
            char* header_segment_cursor = NULL;
            char header_hash_text[32];
            char header_count_text[32];
            char* parsed_hash_end;
            char* parsed_count_end;
            unsigned long long recorded_header_hash;
            unsigned long long header_record_count_value;
            char* header_name;
            if (!header_name_end || header_name_end == cursor ||
                (size_t)(header_name_end - cursor) >= RCC_MAX_PATH) {
                snprintf(context->error, sizeof(context->error),
                         "module interface '%s' has an invalid header-unit fingerprint",
                         requested_name);
                goto pop;
            }
            header_hash_end = memchr(
                header_name_end + 1, '\n',
                (size_t)(cursor + record_length - header_name_end - 1));
            if (!header_hash_end ||
                (size_t)(header_hash_end - header_name_end - 1) != 16u ||
                header_hash_end >= cursor + record_length) {
                snprintf(context->error, sizeof(context->error),
                         "module interface '%s' has an invalid header-unit fingerprint",
                         requested_name);
                goto pop;
            }
            header_count_end = memchr(
                header_hash_end + 1, '\n',
                (size_t)(cursor + record_length - header_hash_end - 1));
            if (!header_count_end || header_count_end == header_hash_end + 1 ||
                (size_t)(header_count_end - header_hash_end - 1) >=
                    sizeof(header_count_text)) {
                snprintf(context->error, sizeof(context->error),
                         "module interface '%s' has an invalid header-unit record count",
                         requested_name);
                goto pop;
            }
            memcpy(header_hash_text, header_name_end + 1, 16u);
            header_hash_text[16] = '\0';
            errno = 0;
            recorded_header_hash = strtoull(header_hash_text,
                                             &parsed_hash_end, 16);
            if (errno || *parsed_hash_end) {
                snprintf(context->error, sizeof(context->error),
                         "module interface '%s' has an invalid header-unit hash",
                         requested_name);
                goto pop;
            }
            {
                size_t count_length =
                    (size_t)(header_count_end - header_hash_end - 1);
                memcpy(header_count_text, header_hash_end + 1,
                       count_length);
                header_count_text[count_length] = '\0';
            }
            errno = 0;
            header_record_count_value = strtoull(header_count_text,
                                                  &parsed_count_end, 10);
            if (errno || *parsed_count_end || header_record_count_value == 0u ||
                header_record_count_value > RCC_CXX_MODULE_MAX_TOKENS) {
                snprintf(context->error, sizeof(context->error),
                         "module interface '%s' has an invalid header-unit record count",
                         requested_name);
                goto pop;
            }
            pending_header_segments.items = rcc_alloc(
                (size_t)header_record_count_value *
                sizeof(pending_header_segments.items[0]));
            if (!pending_header_segments.items) {
                snprintf(context->error, sizeof(context->error),
                         "out of memory reading header-unit visibility records");
                goto pop;
            }
            memset(pending_header_segments.items, 0,
                   (size_t)header_record_count_value *
                   sizeof(pending_header_segments.items[0]));
            pending_header_segments.capacity =
                (size_t)header_record_count_value;
            header_segment_cursor = header_count_end + 1;
            for (size_t segment_index = 0;
                 segment_index < (size_t)header_record_count_value;
                 ++segment_index) {
                char* segment_line_end = memchr(
                    header_segment_cursor, '\n',
                    (size_t)(cursor + record_length - header_segment_cursor));
                size_t segment_line_length;
                if (!segment_line_end ||
                    (size_t)(segment_line_end - header_segment_cursor) < 4u ||
                    (header_segment_cursor[0] != 'E' &&
                     header_segment_cursor[0] != 'P') ||
                    header_segment_cursor[1] != ' ') {
                    snprintf(context->error, sizeof(context->error),
                             "module interface '%s' has an invalid header-unit visibility record",
                             requested_name);
                    goto pop;
                }
                segment_line_length =
                    (size_t)(segment_line_end - header_segment_cursor) - 2u;
                if (segment_line_length >= RCC_MAX_PATH) {
                    snprintf(context->error, sizeof(context->error),
                             "module interface '%s' has an oversized header-unit path",
                             requested_name);
                    goto pop;
                }
                pending_header_segments.items[segment_index].visibility =
                    header_segment_cursor[0];
                pending_header_segments.items[segment_index].header_path =
                    cxx_module_copy_span(header_segment_cursor, 2u,
                                         segment_line_length + 2u);
                if (!pending_header_segments.items[segment_index].header_path) {
                    snprintf(context->error, sizeof(context->error),
                             "out of memory reading header-unit path");
                    goto pop;
                }
                ++pending_header_segments.count;
                header_segment_cursor = segment_line_end + 1;
            }
            if (header_segment_cursor != cursor + record_length) {
                snprintf(context->error, sizeof(context->error),
                         "module interface '%s' has trailing header-unit metadata",
                         requested_name);
                goto pop;
            }
            header_name = cxx_module_copy_span(
                cursor, 0u, (size_t)(header_name_end - cursor));
            if (!header_name) {
                snprintf(context->error, sizeof(context->error),
                         "out of memory reading module header-unit identity");
                goto pop;
            }
            {
                const char* saved_input_path = context->input_path;
                CxxModuleNameList header_paths = {0};
                CxxModuleBuffer header_expansion = {0};
                bool expanded;
                bool header_paths_match = true;
                context->input_path = source_path;
                expanded = cxx_module_expand_header_unit_graph(
                    context, header_name, source_path, true, &header_paths,
                    NULL, &header_expansion, NULL, true, NULL);
                context->input_path = saved_input_path;
                if (!expanded) {
                    rcc_free(header_name);
                    cxx_module_names_clear(&header_paths);
                    rcc_free(header_expansion.data);
                    goto pop;
                }
                for (size_t segment_index = 0;
                     segment_index < pending_header_segments.count;
                     ++segment_index) {
                    if (!cxx_module_header_paths_contains(
                            &header_paths,
                            pending_header_segments.items[segment_index]
                                .header_path)) {
                        header_paths_match = false;
                        break;
                    }
                }
                if (!rebuilt_stale_header &&
                    (cxx_module_hash(header_expansion.data,
                                     header_expansion.length) !=
                         (uint64_t)recorded_header_hash ||
                     !header_paths_match)) {
                    char module_directory[RCC_MAX_PATH];
                    bool rebuild_ok;
                    cxx_module_names_clear(&header_paths);
                    rcc_free(header_expansion.data);
                    cxx_module_segments_clear(&pending_header_segments);
                    rcc_free(header_name);
                    if (cxx_module_name_list_contains(
                            &g_cxx_module_rebuilding, requested_name)) {
                        snprintf(context->error, sizeof(context->error),
                                 "cyclic stale C++ module rebuild involving '%s'",
                                 requested_name);
                        goto pop;
                    }
                    if (!cxx_module_names_add(&g_cxx_module_rebuilding,
                                              requested_name)) {
                        snprintf(context->error, sizeof(context->error),
                                 "out of memory tracking stale module rebuild '%s'",
                                 requested_name);
                        goto pop;
                    }
                    rebuild_ok = cxx_module_rebuild_source(
                        context, source_path, source_input_name);
                    cxx_module_name_list_remove(&g_cxx_module_rebuilding,
                                                requested_name);
                    if (!rebuild_ok ||
                        !cxx_module_directory_of(source_path,
                                                 module_directory,
                                                 sizeof(module_directory)) ||
                        !cxx_module_artifact_path(
                            module_directory, requested_name,
                            context->target_arch, context->standard,
                            context->abi, context->macro_state_hash,
                            artifact_path, sizeof(artifact_path))) {
                        snprintf(context->error, sizeof(context->error),
                                 "automatic rebuild of module '%s' with changed header units failed",
                                 requested_name);
                        goto pop;
                    }
                    rcc_free(context->stack[--context->stack_count]);
                    rebuilt_stale_header = true;
                    rcc_free(source_path);
                    source_path = NULL;
                    rcc_free(source_input_name);
                    source_input_name = NULL;
                    rcc_free(bytes);
                    bytes = NULL;
                    size = 0u;
                    cxx_module_names_clear(&dependencies);
                    cxx_module_names_clear(&reexports);
                    goto reload_artifact;
                }
                pending_header_payload_records =
                    (size_t)header_record_count_value;
                rcc_free(header_expansion.data);
                cxx_module_names_clear(&header_paths);
            }
            rcc_free(header_name);
        } else {
            hidden_record = visibility == 'P'
                ? !private_visible : !visible;
            append_record = visibility == 'E'
                ? true
                : visibility == 'P' &&
                    (private_visible
                         ? !cxx_module_name_list_contains(
                               &context->private_exposed, requested_name)
                         : !cxx_module_name_list_contains(
                               &context->private_records_loaded,
                               requested_name));
            if (pending_header_payload_records > 0u) {
                size_t segment_index = pending_header_segments.count -
                    pending_header_payload_records;
                CxxModuleSegment* segment =
                    &pending_header_segments.items[segment_index];
                if (segment->visibility != visibility) {
                    snprintf(context->error, sizeof(context->error),
                             "module interface '%s' has mismatched header-unit visibility",
                             requested_name);
                    goto pop;
                }
                if (cxx_module_header_paths_contains(
                        &context->loaded_headers, segment->header_path)) {
                    append_record = false;
                }
            }
            if (append_record) {
                const char* marker = hidden_record || visibility == 'P'
                    ? "#pragma rinos cxx_module private_begin\n"
                    : "#pragma rinos cxx_module semantic_begin\n";
                if (!cxx_module_buffer_text(
                        imports,
                        "#pragma rinos cxx_module imported_begin\n") ||
                    !cxx_module_buffer_text(imports, marker) ||
                    !cxx_module_buffer_append(imports, cursor,
                                              (size_t)record_length) ||
                    !cxx_module_buffer_text(
                        imports,
                        "\n#pragma rinos cxx_module end\n")) {
                    snprintf(context->error, sizeof(context->error),
                             "out of memory importing module '%s'",
                             requested_name);
                    goto pop;
                }
                if (visibility == 'P') loaded_private_records = true;
            }
            if (pending_header_payload_records > 0u) {
                size_t segment_index = pending_header_segments.count -
                    pending_header_payload_records;
                CxxModuleSegment* segment =
                    &pending_header_segments.items[segment_index];
                if (append_record && !hidden_record &&
                    !cxx_module_header_paths_add(
                        &pending_header_visible_paths,
                        segment->header_path)) {
                    snprintf(context->error, sizeof(context->error),
                             "out of memory tracking visible header-unit declarations");
                    goto pop;
                }
                --pending_header_payload_records;
                if (pending_header_payload_records == 0u) {
                    for (size_t header_index = 0;
                         header_index < pending_header_visible_paths.count;
                         ++header_index) {
                        if (!cxx_module_header_paths_add(
                                &context->loaded_headers,
                                pending_header_visible_paths.items[
                                    header_index])) {
                            snprintf(context->error, sizeof(context->error),
                                     "out of memory recording imported header-unit paths");
                            goto pop;
                        }
                    }
                    cxx_module_segments_clear(&pending_header_segments);
                    cxx_module_names_clear(&pending_header_visible_paths);
                }
            }
        }
        cursor += (size_t)record_length;
        if (cursor >= payload_end || *cursor != '\n') {
            snprintf(context->error, sizeof(context->error),
                     "module interface '%s' has a truncated declaration record",
                     requested_name);
            goto pop;
        }
        ++cursor;
    }
    if (pending_header_payload_records != 0u) {
        snprintf(context->error, sizeof(context->error),
                 "module interface '%s' has truncated header-unit records",
                 requested_name);
        goto pop;
    }
    if (visible &&
        !cxx_module_name_list_contains(&context->exposed, requested_name) &&
        !cxx_module_names_add(&context->exposed, requested_name)) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory importing module '%s'", requested_name);
        goto pop;
    }
    if (private_visible &&
        !cxx_module_name_list_contains(&context->private_exposed,
                                       requested_name) &&
        !cxx_module_names_add(&context->private_exposed, requested_name)) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory importing module-private declarations from '%s'",
                 requested_name);
        goto pop;
    }
    if (!cxx_module_names_add(&context->loaded, requested_name)) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory recording module '%s'", requested_name);
        goto pop;
    }
    if (loaded_private_records &&
        !cxx_module_names_add(&context->private_records_loaded,
                              requested_name)) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory tracking reachable declarations from '%s'",
                 requested_name);
        goto pop;
    }
    ok = true;
pop:
    rcc_free(context->stack[--context->stack_count]);
done:
    rcc_free(module_name);
    rcc_free(source_path);
    rcc_free(source_input_name);
    cxx_module_names_clear(&dependencies);
    cxx_module_names_clear(&reexports);
    cxx_module_segments_clear(&pending_header_segments);
    cxx_module_names_clear(&pending_header_visible_paths);
    rcc_free(bytes);
    return ok;
}

static bool cxx_module_resolve_imports(const char* source,
                                       CxxModuleToken* tokens,
                                       size_t token_count,
                                       const char* current_module,
                                       bool module_interface,
                                       CxxModuleLoadContext* load_context,
                                       CxxModuleEvents* events,
                                       CxxModuleNameList* dependencies,
                                       CxxModuleNameList* reexports,
                                       CxxModuleBuffer* exports,
                                       char* error, size_t error_capacity) {
    int brace_depth = 0;
    bool private_fragment = false;
    bool global_fragment = false;
    bool module_purview = false;
    char* declared_module = NULL;
    for (size_t index = 0; index < token_count; ++index) {
        bool exported = cxx_module_token_is(source, &tokens[index], "export");
        size_t keyword_index = exported ? index + 1u : index;
        bool declaration_start = index == 0u ||
            cxx_module_punct(source, &tokens[index - 1u], ';') ||
            cxx_module_punct(source, &tokens[index - 1u], '}');
        bool is_module = keyword_index < token_count &&
            cxx_module_token_is(source, &tokens[keyword_index], "module");
        bool is_import = keyword_index < token_count &&
            cxx_module_token_is(source, &tokens[keyword_index], "import");
        if (brace_depth == 0 && declaration_start && private_fragment &&
            exported) {
            snprintf(error, error_capacity,
                     "export declarations are not permitted in a private module fragment");
            goto fail;
        }
        if (brace_depth == 0 && declaration_start && !private_fragment &&
            (is_module || is_import)) {
            size_t semicolon = cxx_module_find_next_semicolon(
                source, tokens, token_count, keyword_index + 1u);
            size_t event_begin = tokens[index].begin;
            size_t event_end;
            char* name = NULL;
            char* replacement = NULL;
            bool header_unit = false;
            bool module_declaration = false;
            bool starts_module_purview = false;
            bool private_fragment_marker = false;
            bool import_declaration = false;
            if (semicolon == token_count) {
                snprintf(error, error_capacity,
                         "unterminated C++ module or import declaration");
                goto fail;
            }
            event_end = tokens[semicolon].end;
            if (is_module) {
                bool private_marker = false;
                module_declaration = true;
                if (!cxx_module_parse_name(source, tokens,
                                           keyword_index + 1u, semicolon,
                                           &name, &private_marker)) {
                    snprintf(error, error_capacity,
                             "invalid C++ module declaration");
                    goto fail;
                }
                if (private_marker) {
                    if (!module_interface || !declared_module ||
                        strchr(declared_module, ':')) {
                        snprintf(error, error_capacity,
                                 "a private module fragment is only valid in a primary module interface unit");
                        goto fail;
                    }
                    private_fragment = true;
                    private_fragment_marker = true;
                } else if (name) {
                    if (declared_module) {
                        snprintf(error, error_capacity,
                                 "a translation unit may declare only one named module");
                        rcc_free(name);
                        goto fail;
                    }
                    declared_module = name;
                    name = NULL;
                    module_purview = true;
                    starts_module_purview = true;
                    if (global_fragment && strchr(declared_module, ':')) {
                        snprintf(error, error_capacity,
                                 "a module partition cannot follow a global module fragment");
                        goto fail;
                    }
                } else {
                    if (!module_interface || declared_module ||
                        global_fragment) {
                        snprintf(error, error_capacity,
                                 "a global module fragment is only valid before the primary module declaration");
                        goto fail;
                    }
                    global_fragment = true;
                }
                if (!exported && !private_marker && declared_module &&
                    strcmp(declared_module, current_module ? current_module : "") == 0) {
                    /* Module implementation units see the primary interface. */
                    const char* partition = strchr(declared_module, ':');
                    size_t primary_length = partition
                        ? (size_t)(partition - declared_module)
                        : strlen(declared_module);
                    name = cxx_module_copy_span(declared_module, 0u,
                                                primary_length);
                    if (!name || !cxx_module_names_add(dependencies, name)) {
                        rcc_free(name);
                        goto allocation_fail;
                    }
                }
            } else {
                import_declaration = true;
                if ((global_fragment && !module_purview) ||
                    (current_module && !declared_module)) {
                    snprintf(error, error_capacity,
                             "a C++ module import must follow the named module declaration and cannot appear in the global module fragment");
                    goto fail;
                }
                size_t import_first = keyword_index + 1u;
                if (exported && (!module_interface || !declared_module)) {
                    snprintf(error, error_capacity,
                             "export import requires a C++ module interface unit");
                    goto fail;
                }
                if (import_first >= semicolon) {
                    snprintf(error, error_capacity,
                             "empty C++ module import declaration");
                    goto fail;
                }
                if (cxx_module_is_header_import(source, tokens,
                                                import_first, semicolon)) {
                    if (exported && (!module_interface || !declared_module)) {
                        snprintf(error, error_capacity,
                                 "exported header-unit import requires a C++ module interface unit");
                        goto fail;
                    }
                    if (module_interface && !declared_module) {
                        snprintf(error, error_capacity,
                                 "header-unit import in a module interface must follow its module declaration");
                        goto fail;
                    }
                    name = cxx_module_parse_header_import(
                        source, tokens, import_first, semicolon);
                    if (!name) {
                        snprintf(error, error_capacity,
                                 "invalid C++ header-unit import name");
                        goto fail;
                    }
                    header_unit = true;
                    if (module_interface && load_context) {
                        CxxModuleBuffer expanded_header = {0};
                        CxxModuleSegmentList header_segments = {0};
                        uint64_t header_fingerprint = 0u;
                        if (!cxx_module_import_header_unit(
                                load_context, name,
                                load_context->input_path, &expanded_header,
                                &header_fingerprint, &header_segments,
                                exported)) {
                            snprintf(error, error_capacity, "%s",
                                     load_context->error[0]
                                         ? load_context->error
                                         : "could not preprocess module header unit");
                            rcc_free(expanded_header.data);
                            rcc_free(name);
                            cxx_module_segments_clear(&header_segments);
                            goto fail;
                        }
                        if (expanded_header.length > 0u ||
                            header_segments.count > 0u) {
                            if (!cxx_module_append_header_unit_records(
                                    exports, name, &header_segments,
                                    header_fingerprint)) {
                                rcc_free(expanded_header.data);
                                rcc_free(name);
                                cxx_module_segments_clear(&header_segments);
                                goto allocation_fail;
                            }
                            if (expanded_header.length > 0u) {
                                replacement = rcc_strdup(expanded_header.data);
                                if (!replacement) {
                                    rcc_free(expanded_header.data);
                                    rcc_free(name);
                                    cxx_module_segments_clear(
                                        &header_segments);
                                    goto allocation_fail;
                                }
                            }
                        }
                        rcc_free(expanded_header.data);
                        cxx_module_segments_clear(&header_segments);
                        rcc_free(name);
                        name = NULL;
                    }
                } else {
                    name = cxx_module_resolve_relative_import(
                        source, tokens, import_first, semicolon,
                        declared_module ? declared_module : current_module);
                    if (!name || !cxx_module_name_valid(name)) {
                        rcc_free(name);
                        snprintf(error, error_capacity,
                                 "invalid C++ module import name");
                        goto fail;
                    }
                    if (!cxx_module_partition_is_local(
                            name, declared_module ? declared_module
                                                  : current_module)) {
                        snprintf(error, error_capacity,
                                 "module partition '%s' can only be imported by a unit of its owning module",
                                 name);
                        rcc_free(name);
                        goto fail;
                    }
                    if (!cxx_module_names_add(dependencies, name)) {
                        rcc_free(name);
                        goto allocation_fail;
                    }
                    if (exported && !cxx_module_names_add(reexports, name)) {
                        rcc_free(name);
                        goto allocation_fail;
                    }
                }
            }
            if (!cxx_module_events_add(events, event_begin, event_end,
                                       name, replacement, header_unit,
                                       is_import && exported,
                                       module_declaration,
                                       starts_module_purview,
                                       private_fragment_marker,
                                       import_declaration)) {
                rcc_free(name);
                rcc_free(replacement);
                goto allocation_fail;
            }
            index = semicolon;
            continue;
        }
        if (brace_depth == 0 && declaration_start && !private_fragment && exported &&
            keyword_index < token_count &&
            cxx_module_punct(source, &tokens[keyword_index], '{')) {
            size_t close = cxx_module_find_matching_brace(
                source, tokens, token_count, keyword_index);
            CxxModuleBuffer replacement = {0};
            if (!module_interface || !declared_module) {
                snprintf(error, error_capacity,
                         "export declaration requires a C++ module interface unit");
                goto fail;
            }
            if (close == token_count) {
                snprintf(error, error_capacity,
                         "unterminated C++ export block");
                goto fail;
            }
            if (!cxx_module_collect_export_block(
                    source, tokens, keyword_index + 1u, close,
                    declared_module, error, error_capacity, exports) ||
                !cxx_module_append_without_export(
                    source, tokens[keyword_index].end,
                    tokens[close].begin, &replacement) ||
                !cxx_module_buffer_text(exports, "\n") ||
                !cxx_module_events_add(events, tokens[index].begin,
                                       tokens[close].end, NULL,
                                       replacement.data, false, false,
                                       false, false, false, false)) {
                rcc_free(replacement.data);
                goto allocation_fail;
            }
            replacement.data = NULL;
            index = close;
            continue;
        }
        if (brace_depth == 0 && declaration_start && !private_fragment &&
            exported) {
            CxxModuleBuffer declaration = {0};
            size_t body_open;
            size_t body_close;
            if (!module_interface || !declared_module) {
                snprintf(error, error_capacity,
                         "export declaration requires a C++ module interface unit");
                goto fail;
            }
            size_t end = cxx_module_find_export_declaration_end(
                source, tokens, token_count, keyword_index,
                &body_open, &body_close);
            if (end == token_count && body_close == token_count &&
                (token_count == 0u || !cxx_module_punct(
                    source, &tokens[token_count - 1u], ';'))) {
                snprintf(error, error_capacity,
                         "unterminated C++ export declaration");
                goto fail;
            }
            if (!cxx_module_export_declaration_valid(
                    source, tokens, keyword_index, end)) {
                snprintf(error, error_capacity,
                         "an exported declaration cannot have internal linkage");
                goto fail;
            }
            if (!cxx_module_export_span(source, tokens, keyword_index,
                                        end, body_open, body_close,
                                        &declaration) ||
                !cxx_module_append_interface_record(exports, 'E',
                                                    &declaration,
                                                    declared_module) ||
                !cxx_module_events_add(events, tokens[index].begin,
                                       tokens[index].end, NULL, NULL, false,
                                       false, false, false, false, false)) {
                rcc_free(declaration.data);
                goto allocation_fail;
            }
            rcc_free(declaration.data);
            index = end - 1u;
            continue;
        }
        if (brace_depth == 0 && declaration_start && module_purview &&
            module_interface && !private_fragment && !exported) {
            size_t body_open;
            size_t body_close;
            size_t end = cxx_module_find_export_declaration_end(
                source, tokens, token_count, index, &body_open, &body_close);
            CxxModuleBuffer declaration = {0};
            if (end <= index || end > token_count) {
                snprintf(error, error_capacity,
                         "unterminated module-private declaration");
                goto fail;
            }
            if (cxx_module_private_declaration_shareable(
                    source, tokens, index, end) &&
                (!cxx_module_export_span(source, tokens, index, end,
                                         body_open, body_close,
                                         &declaration) ||
                 !cxx_module_append_interface_record(exports, 'P',
                                                     &declaration,
                                                     declared_module))) {
                rcc_free(declaration.data);
                goto allocation_fail;
            }
            rcc_free(declaration.data);
            index = end - 1u;
            continue;
        }
        if (cxx_module_punct(source, &tokens[index], '{')) {
            ++brace_depth;
        } else if (cxx_module_punct(source, &tokens[index], '}') &&
                   brace_depth > 0) {
            --brace_depth;
        }
    }
    rcc_free(declared_module);
    return true;
allocation_fail:
    snprintf(error, error_capacity, "out of memory processing C++ modules");
fail:
    rcc_free(declared_module);
    return false;
}

static bool cxx_module_preprocess_header_unit(CxxModuleLoadContext* context,
                                              const char* header_name,
                                              const char* importing_path,
                                              char** expanded_out,
                                              char** resolved_path_out,
                                              char** canonical_path_out) {
    char directive[RCC_MAX_PATH + 16u];
    char* expanded;
    char* resolved_path = NULL;
    char* canonical_path = NULL;
    Preprocessor* preprocessing_state;
    int directive_length;
    int errors_before;
    if (expanded_out) *expanded_out = NULL;
    if (resolved_path_out) *resolved_path_out = NULL;
    if (canonical_path_out) *canonical_path_out = NULL;
    if (!context || !context->preprocessor || !importing_path ||
        !header_name || !expanded_out || !resolved_path_out ||
        !canonical_path_out) return false;
    directive_length = snprintf(directive, sizeof(directive),
                                "#include %s\n", header_name);
    if (directive_length < 0 ||
        (size_t)directive_length >= sizeof(directive)) {
        snprintf(context->error, sizeof(context->error),
                 "header-unit import name is too long");
        return false;
    }
    preprocessing_state = pp_new_module_header_state(
        context->preprocessor, header_name, importing_path);
    if (!preprocessing_state) {
        snprintf(context->error, sizeof(context->error),
                 "independent header-unit preprocessing state is unavailable");
        return false;
    }
    errors_before = g_error_count;
    expanded = pp_process_string(preprocessing_state, directive,
                                 importing_path);
    if (!expanded || g_error_count != errors_before) {
        rcc_free(expanded);
        pp_free(preprocessing_state);
        snprintf(context->error, sizeof(context->error),
                 "could not preprocess header unit %s", header_name);
        return false;
    }
    if (preprocessing_state->dependency_count <= 0) {
        rcc_free(expanded);
        pp_free(preprocessing_state);
        snprintf(context->error, sizeof(context->error),
                 "could not resolve canonical path for header unit %s",
                 header_name);
        return false;
    }
    {
        char canonical_buffer[RCC_MAX_PATH];
        if (!cxx_module_canonical_path(preprocessing_state->dependencies[0],
                                      canonical_buffer,
                                      sizeof(canonical_buffer))) {
            rcc_free(expanded);
            pp_free(preprocessing_state);
            snprintf(context->error, sizeof(context->error),
                     "could not resolve canonical path for header unit %s",
                     header_name);
            return false;
        }
        resolved_path = rcc_strdup(preprocessing_state->dependencies[0]);
        canonical_path = rcc_strdup(canonical_buffer);
    }
    if (!resolved_path || !canonical_path) {
        rcc_free(expanded);
        rcc_free(resolved_path);
        rcc_free(canonical_path);
        pp_free(preprocessing_state);
        snprintf(context->error, sizeof(context->error),
                 "out of memory recording header-unit identity");
        return false;
    }
    for (int index = 0; index < preprocessing_state->dependency_count;
         ++index) {
        char dependency_path[RCC_MAX_PATH];
        const char* dependency = preprocessing_state->dependencies[index];
        if (!cxx_module_canonical_path(dependency, dependency_path,
                                       sizeof(dependency_path))) {
            pp_record_dependency(context->preprocessor, dependency);
        } else {
            pp_record_dependency(context->preprocessor, dependency_path);
        }
    }
    pp_free(preprocessing_state);
    *expanded_out = expanded;
    *resolved_path_out = resolved_path;
    *canonical_path_out = canonical_path;
    return true;
}

static bool cxx_module_expand_header_unit_imports(
    CxxModuleLoadContext* context, const char* source,
    const char* importing_path, bool ignore_loaded_headers,
    CxxModuleNameList* graph_headers,
    CxxModuleNameList* graph_exported_headers,
    CxxModuleSegmentList* segments, bool exported_visibility,
    bool promotion_only,
    CxxModuleBuffer* expanded) {
    CxxModuleToken* tokens = NULL;
    size_t token_count = 0u;
    size_t cursor = 0u;
    int brace_depth = 0;
    bool ok = false;
    if (!context || !source || !importing_path || !graph_headers ||
        !expanded) return false;
    if (!cxx_module_lex(source, &tokens, &token_count)) {
        snprintf(context->error, sizeof(context->error),
                 "could not tokenize a header unit");
        return false;
    }
    for (size_t index = 0; index < token_count; ++index) {
        bool exported = cxx_module_token_is(source, &tokens[index], "export");
        size_t keyword_index = exported ? index + 1u : index;
        bool declaration_start = index == 0u ||
            cxx_module_punct(source, &tokens[index - 1u], ';') ||
            cxx_module_punct(source, &tokens[index - 1u], '}');
        bool is_import = keyword_index < token_count &&
            cxx_module_token_is(source, &tokens[keyword_index], "import");
        if (brace_depth == 0 && declaration_start && is_import) {
            size_t semicolon = cxx_module_find_next_semicolon(
                source, tokens, token_count, keyword_index + 1u);
            if (semicolon < token_count &&
                cxx_module_is_header_import(source, tokens,
                                            keyword_index + 1u, semicolon)) {
                char* header_name = cxx_module_parse_header_import(
                    source, tokens, keyword_index + 1u, semicolon);
                CxxModuleBuffer nested = {0};
                const char* current_header_path =
                    context->header_stack[context->header_stack_count - 1u];
                bool current_header_loaded =
                    !ignore_loaded_headers &&
                    cxx_module_header_paths_contains(
                        &context->loaded_headers, current_header_path);
                if (!header_name) {
                    snprintf(context->error, sizeof(context->error),
                             "invalid nested C++ header-unit import");
                    rcc_free(tokens);
                    return false;
                }
                if ((!current_header_loaded &&
                     !cxx_module_buffer_append(
                         expanded, source + cursor,
                         tokens[index].begin - cursor)) ||
                    (!current_header_loaded && segments &&
                     !cxx_module_segments_append(
                        segments, exported_visibility ? 'E' : 'P',
                        current_header_path,
                        promotion_only, source + cursor,
                        tokens[index].begin - cursor)) ||
                    !cxx_module_expand_header_unit_graph(
                        context, header_name, importing_path,
                        ignore_loaded_headers, graph_headers,
                        graph_exported_headers, &nested,
                        segments,
                        exported_visibility && exported, NULL) ||
                    !cxx_module_buffer_append(expanded, nested.data,
                                              nested.length)) {
                    rcc_free(header_name);
                    rcc_free(nested.data);
                    rcc_free(tokens);
                    if (!context->error[0]) {
                        snprintf(context->error, sizeof(context->error),
                                 "could not expand nested header unit");
                    }
                    return false;
                }
                rcc_free(header_name);
                rcc_free(nested.data);
                cursor = tokens[semicolon].end;
                index = semicolon;
                continue;
            }
        }
        if (cxx_module_punct(source, &tokens[index], '{')) {
            ++brace_depth;
        } else if (cxx_module_punct(source, &tokens[index], '}') &&
                   brace_depth > 0) {
            --brace_depth;
        }
    }
    {
        const char* current_header_path =
            context->header_stack[context->header_stack_count - 1u];
        bool current_header_loaded = !ignore_loaded_headers &&
            cxx_module_header_paths_contains(&context->loaded_headers,
                                             current_header_path);
        ok = current_header_loaded ||
            cxx_module_buffer_append(expanded, source + cursor,
                                     strlen(source) - cursor);
        if (ok && segments && !current_header_loaded) {
        ok = cxx_module_segments_append(
            segments, exported_visibility ? 'E' : 'P',
            current_header_path,
            promotion_only, source + cursor, strlen(source) - cursor);
        }
    }
    if (!ok) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory expanding a header unit");
    }
    rcc_free(tokens);
    return ok;
}

static bool cxx_module_expand_header_unit_graph(
    CxxModuleLoadContext* context, const char* header_name,
    const char* importing_path, bool ignore_loaded_headers,
    CxxModuleNameList* graph_headers,
    CxxModuleNameList* graph_exported_headers,
    CxxModuleBuffer* expanded,
    CxxModuleSegmentList* segments, bool exported_visibility,
    char** canonical_path_out) {
    char* preprocessed = NULL;
    char* resolved_path = NULL;
    char* canonical_path = NULL;
    char* stack_path = NULL;
    CxxModuleBuffer nested = {0};
    bool promotion_only = false;
    bool ok = false;
    if (canonical_path_out) *canonical_path_out = NULL;
    if (!context || !header_name || !importing_path || !graph_headers ||
        !expanded || !cxx_module_preprocess_header_unit(
            context, header_name, importing_path, &preprocessed,
            &resolved_path, &canonical_path)) {
        return false;
    }
    if (canonical_path_out) {
        *canonical_path_out = rcc_strdup(canonical_path);
        if (!*canonical_path_out) {
            snprintf(context->error, sizeof(context->error),
                     "out of memory recording canonical header-unit path");
            goto done;
        }
    }
    if (cxx_module_header_stack_contains(context, canonical_path)) {
        snprintf(context->error, sizeof(context->error),
                 "cyclic C++ header-unit dependency involving '%s'",
                 canonical_path);
        goto done;
    }
    if (cxx_module_header_paths_contains(graph_headers, canonical_path)) {
        if (!exported_visibility || !graph_exported_headers ||
            cxx_module_header_paths_contains(graph_exported_headers,
                                             canonical_path)) {
            ok = true;
            goto done;
        }
        promotion_only = true;
    } else if (!cxx_module_header_paths_add(graph_headers,
                                             canonical_path)) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory recording header-unit dependency");
        goto done;
    }
    if (exported_visibility && graph_exported_headers &&
        !cxx_module_header_paths_add(graph_exported_headers,
                                     canonical_path)) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory recording exported header-unit dependency");
        goto done;
    }
    if (context->header_stack_count >= RCC_CXX_MODULE_MAX_IMPORT_DEPTH) {
        snprintf(context->error, sizeof(context->error),
                 "C++ header-unit dependency depth exceeds %u",
                 (unsigned)RCC_CXX_MODULE_MAX_IMPORT_DEPTH);
        goto done;
    }
    stack_path = rcc_strdup(canonical_path);
    if (!stack_path) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory tracking header-unit dependency");
        goto done;
    }
    context->header_stack[context->header_stack_count++] = stack_path;
    stack_path = NULL;
    ok = cxx_module_expand_header_unit_imports(
        context, preprocessed, resolved_path, ignore_loaded_headers,
        graph_headers, graph_exported_headers, segments,
        exported_visibility, promotion_only, &nested);
    rcc_free(context->header_stack[--context->header_stack_count]);
    if (ok && !promotion_only &&
        !cxx_module_buffer_append(expanded, nested.data, nested.length)) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory expanding a header unit");
        ok = false;
    }
done:
    rcc_free(stack_path);
    rcc_free(nested.data);
    rcc_free(preprocessed);
    rcc_free(resolved_path);
    rcc_free(canonical_path);
    return ok;
}

static bool cxx_module_import_header_unit(CxxModuleLoadContext* context,
                                          const char* header_name,
                                          const char* importing_path,
                                          CxxModuleBuffer* imports,
                                          uint64_t* fingerprint_out,
                                          CxxModuleSegmentList* segments_out,
                                          bool exported_visibility) {
    CxxModuleNameList fingerprint_headers = {0};
    CxxModuleNameList fingerprint_exported_headers = {0};
    CxxModuleNameList imported_headers = {0};
    CxxModuleBuffer fingerprint = {0};
    CxxModuleBuffer materialized = {0};
    bool ok = false;
    if (!context || !header_name || !importing_path || !imports) return false;
    if (!cxx_module_expand_header_unit_graph(
            context, header_name, importing_path, true,
            &fingerprint_headers, &fingerprint_exported_headers,
            &fingerprint, segments_out,
            exported_visibility, NULL) ||
        !cxx_module_expand_header_unit_graph(
            context, header_name, importing_path, false,
            &imported_headers, NULL, &materialized, NULL, true, NULL)) {
        goto done;
    }
    if (fingerprint_out) {
        *fingerprint_out = cxx_module_hash(fingerprint.data,
                                           fingerprint.length);
    }
    for (size_t index = 0; index < imported_headers.count; ++index) {
        if (!cxx_module_header_paths_add(&context->loaded_headers,
                                         imported_headers.items[index])) {
            snprintf(context->error, sizeof(context->error),
                     "out of memory recording imported header-unit paths");
            goto done;
        }
    }
    if (!cxx_module_buffer_append(imports, materialized.data,
                                  materialized.length)) {
        snprintf(context->error, sizeof(context->error),
                 "out of memory importing header unit %s", header_name);
        goto done;
    }
    ok = true;
done:
    cxx_module_names_clear(&fingerprint_headers);
    cxx_module_names_clear(&fingerprint_exported_headers);
    cxx_module_names_clear(&imported_headers);
    rcc_free(fingerprint.data);
    rcc_free(materialized.data);
    return ok;
}

static bool cxx_module_rewrite_source(const char* source,
                                      CxxModuleEvents* events,
                                      CxxModuleLoadContext* load_context,
                                      const char* module_name,
                                      char** rewritten_out) {
    CxxModuleBuffer rewritten = {0};
    CxxModuleBuffer imports = {0};
    size_t cursor = 0u;
    bool module_unit = module_name && *module_name;
    bool module_purview = false;
    bool namespace_open = false;
    bool module_semantic_open = false;
    if (!source || !events || !rewritten_out) return false;
    *rewritten_out = NULL;
    for (size_t index = 0; index < events->count; ++index) {
        CxxModuleEvent* event = &events->items[index];
        if (event->begin < cursor || event->end > strlen(source)) goto fail;
        if (!cxx_module_buffer_append(&rewritten, source + cursor,
                                      event->begin - cursor)) goto fail;
        if (namespace_open &&
            (event->import_declaration ||
             event->private_fragment_marker)) {
            if (!cxx_module_buffer_text(&rewritten, "\n}\n")) goto fail;
            namespace_open = false;
        }
        if (module_semantic_open &&
            (event->import_declaration ||
             event->private_fragment_marker)) {
            if (!cxx_module_buffer_text(
                    &rewritten,
                    "#pragma rinos cxx_module end\n")) goto fail;
            module_semantic_open = false;
        }
        if (event->import_name) {
            imports.length = 0u;
            if (imports.data) imports.data[0] = '\0';
            bool imported = event->header_unit
                ? cxx_module_import_header_unit(load_context,
                                                event->import_name,
                                                load_context->input_path,
                                                &imports, NULL, NULL, true)
                : cxx_module_load_artifact(load_context, event->import_name,
                                           &imports, true);
            if (!imported) goto fail;
            if (!cxx_module_buffer_append(&rewritten, imports.data,
                                          imports.length)) goto fail;
        }
        if (event->replacement &&
            !cxx_module_buffer_text(&rewritten, event->replacement)) goto fail;
        cursor = event->end;
        if (module_unit && event->module_declaration &&
            event->starts_module_purview) {
            module_purview = true;
            if (!cxx_module_buffer_text(
                    &rewritten,
                    "#pragma rinos cxx_module semantic_begin\n")) goto fail;
            module_semantic_open = true;
            if (!cxx_module_append_module_namespace_open(&rewritten,
                                                         module_name)) goto fail;
            namespace_open = true;
        } else if (module_unit && event->module_declaration &&
                   event->private_fragment_marker && module_purview) {
            if (!cxx_module_buffer_text(
                    &rewritten,
                    "#pragma rinos cxx_module semantic_begin\n")) goto fail;
            module_semantic_open = true;
            if (!cxx_module_append_module_namespace_open(&rewritten,
                                                         module_name)) goto fail;
            namespace_open = true;
        } else if (module_unit && event->import_declaration &&
                   module_purview) {
            if (!cxx_module_buffer_text(
                    &rewritten,
                    "#pragma rinos cxx_module semantic_begin\n")) goto fail;
            module_semantic_open = true;
            if (!cxx_module_append_module_namespace_open(&rewritten,
                                                         module_name)) goto fail;
            namespace_open = true;
        }
    }
    if (!cxx_module_buffer_append(&rewritten, source + cursor,
                                  strlen(source) - cursor)) goto fail;
    if (namespace_open &&
        !cxx_module_buffer_text(&rewritten, "\n}\n")) goto fail;
    if (module_semantic_open &&
        !cxx_module_buffer_text(&rewritten,
                                "#pragma rinos cxx_module end\n")) goto fail;
    *rewritten_out = rewritten.data;
    rcc_free(imports.data);
    return true;
fail:
    rcc_free(imports.data);
    rcc_free(rewritten.data);
    return false;
}

static bool cxx_module_find_unit_identity(const char* source,
                                         CxxModuleToken* tokens,
                                         size_t token_count,
                                         char* module_name,
                                         size_t module_name_capacity,
                                         bool* module_interface,
                                         char* error,
                                         size_t error_capacity) {
    if (!source || (!tokens && token_count) || !module_name ||
        module_name_capacity == 0u ||
        !module_interface || !error || error_capacity == 0u) return false;
    module_name[0] = '\0';
    *module_interface = false;
    for (size_t index = 0; index + 1u < token_count; ++index) {
        bool exported = cxx_module_token_is(source, &tokens[index], "export");
        size_t keyword = exported ? index + 1u : index;
        bool declaration_start = index == 0u ||
            cxx_module_punct(source, &tokens[index - 1u], ';') ||
            cxx_module_punct(source, &tokens[index - 1u], '}');
        if (!declaration_start || keyword >= token_count ||
            !cxx_module_token_is(source, &tokens[keyword], "module")) {
            continue;
        }
        size_t semicolon = cxx_module_find_next_semicolon(
            source, tokens, token_count, keyword + 1u);
        char* parsed_name = NULL;
        bool private_marker = false;
        if (semicolon == token_count ||
            !cxx_module_parse_name(source, tokens, keyword + 1u,
                                   semicolon, &parsed_name,
                                   &private_marker)) {
            snprintf(error, error_capacity, "invalid C++ module declaration");
            return false;
        }
        if (parsed_name) {
            size_t length = strlen(parsed_name);
            if (length >= module_name_capacity) {
                rcc_free(parsed_name);
                snprintf(error, error_capacity, "C++ module name is too long");
                return false;
            }
            memcpy(module_name, parsed_name, length + 1u);
            *module_interface = exported;
            rcc_free(parsed_name);
            return true;
        }
        (void)private_marker;
    }
    return true;
}

static bool cxx_module_prepare(const char* source, Preprocessor* preprocessor,
                               const char* input_path,
                               char** rewritten_out,
                               CxxModulePendingArtifact* pending,
                               CxxModuleLoadContext* load_context,
                               char** argv) {
    CxxModuleToken* tokens = NULL;
    size_t token_count = 0u;
    CxxModuleEvents events = {0};
    CxxModuleNameList dependencies = {0};
    CxxModuleNameList reexports = {0};
    CxxModuleBuffer exports = {0};
    CxxModuleBuffer artifact = {0};
    char source_directory[RCC_MAX_PATH];
    char absolute_source_path[RCC_MAX_PATH];
    char module_name[RCC_MAX_PATH] = {0};
    char error[512] = {0};
    uint64_t dependency_state_hash = 0u;
    uint64_t import_macro_state_hash = 0u;
    bool has_interface = false;
    bool ok = false;
    if (!source || !input_path || !rewritten_out || !pending ||
        !load_context) return false;
    memset(pending, 0, sizeof(*pending));
    *rewritten_out = NULL;
    if (!input_path || strchr(input_path, '\n') || strchr(input_path, '\r') ||
        !cxx_module_directory_of(input_path, source_directory,
                                 sizeof(source_directory)) ||
        !cxx_module_absolute_path(input_path, absolute_source_path,
                                  sizeof(absolute_source_path)) ||
        !cxx_module_lex(source, &tokens, &token_count)) {
        snprintf(error, sizeof(error), "could not scan C++ module source");
        goto done;
    }
    /* Find a named interface declaration first so relative partition imports
     * can resolve even when they precede its export block. */
    if (!cxx_module_find_unit_identity(source, tokens, token_count,
                                       module_name, sizeof(module_name),
                                       &has_interface, error, sizeof(error))) {
        goto done;
    }
    load_context->source_directory = source_directory;
    load_context->input_path = absolute_source_path;
    load_context->argv = argv;
    load_context->current_module = module_name[0] ? module_name : NULL;
    load_context->preprocessor = preprocessor;
    load_context->include_paths = g_opts.include_paths;
    load_context->include_count = g_opts.include_count;
    load_context->target_arch = g_opts.target_arch;
    load_context->standard = g_cxx_standard;
    load_context->abi = g_opts.cxx_itanium_abi;
    load_context->macro_state_hash = cxx_module_configuration_hash();
    if (!cxx_module_resolve_imports(source, tokens, token_count,
                                    module_name[0] ? module_name : NULL,
                                    has_interface, load_context,
                                    &events, &dependencies, &reexports,
                                    &exports,
                                    error, sizeof(error))) {
        goto done;
    }
    if (has_interface) {
        if (load_context->stack_count >= RCC_CXX_MODULE_MAX_IMPORT_DEPTH) {
            snprintf(error, sizeof(error),
                     "C++ module dependency depth exceeds %u",
                     (unsigned)RCC_CXX_MODULE_MAX_IMPORT_DEPTH);
            goto done;
        }
        load_context->stack[load_context->stack_count] =
            rcc_strdup(module_name);
        if (!load_context->stack[load_context->stack_count]) {
            snprintf(error, sizeof(error),
                     "out of memory recording C++ module identity");
            goto done;
        }
        ++load_context->stack_count;
    }
    {
        bool rewrite_ok = cxx_module_rewrite_source(
            source, &events, load_context,
            module_name[0] ? module_name : NULL, rewritten_out);
        if (has_interface) {
            rcc_free(load_context->stack[--load_context->stack_count]);
        }
        if (!rewrite_ok) {
            if (!error[0]) {
                snprintf(error, sizeof(error), "%s",
                         load_context->error[0] ? load_context->error
                                                : "could not rewrite C++ module source");
            }
            goto done;
        }
    }
    if (has_interface) {
        if (!cxx_module_dependency_state_hash(load_context, &dependencies,
                                               &dependency_state_hash)) {
            snprintf(error, sizeof(error),
                     "could not fingerprint C++ module dependencies");
            goto done;
        }
        if (!pp_module_import_state_hash(preprocessor,
                                        &import_macro_state_hash)) {
            snprintf(error, sizeof(error),
                     "could not fingerprint C++ header-unit import macro state");
            goto done;
        }
        if (!cxx_module_artifact_path(source_directory, module_name,
                                      g_opts.target_arch, g_cxx_standard,
                                      g_opts.cxx_itanium_abi,
                                      load_context->macro_state_hash,
                                      pending->path,
                                      sizeof(pending->path)) ||
            !cxx_module_artifact_bytes(module_name, absolute_source_path,
                                       input_path,
                                       &dependencies,
                                       &reexports,
                                       exports.data ? exports.data : "",
                                       exports.length, source,
                                       import_macro_state_hash,
                                       g_opts.target_arch,
                                       g_cxx_standard,
                                       g_opts.cxx_itanium_abi,
                                       load_context->macro_state_hash,
                                       dependency_state_hash,
                                       &artifact)) {
            snprintf(error, sizeof(error),
                     "could not create the C++ module interface artifact");
            goto done;
        }
        pending->bytes = artifact.data;
        pending->size = artifact.length;
        artifact.data = NULL;
    }
    ok = true;
done:
    if (!ok) {
        fprintf(stderr, "rcc++: error: %s\n", error[0] ? error :
                "C++ module processing failed");
        rcc_free(*rewritten_out);
        *rewritten_out = NULL;
    }
    rcc_free(tokens);
    cxx_module_events_clear(&events);
    cxx_module_names_clear(&dependencies);
    cxx_module_names_clear(&reexports);
    rcc_free(exports.data);
    rcc_free(artifact.data);
    cxx_module_names_clear(&load_context->loaded);
    cxx_module_names_clear(&load_context->exposed);
    cxx_module_names_clear(&load_context->private_exposed);
    cxx_module_names_clear(&load_context->private_records_loaded);
    cxx_module_names_clear(&load_context->loaded_headers);
    return ok;
}

static bool cxx_module_publish(CxxModulePendingArtifact* pending) {
    char staged_path[RCC_MAX_PATH];
    FILE* file;
    bool ok;
    if (!pending || !pending->bytes) return true;
    if (!rcc_create_signing_temp(pending->path, "rcc-module", staged_path,
                                 sizeof(staged_path))) return false;
    file = fopen(staged_path, "wb");
    if (!file) {
        (void)remove(staged_path);
        return false;
    }
    ok = fwrite(pending->bytes, 1u, pending->size, file) == pending->size;
    if (fclose(file) != 0) ok = false;
    if (ok) {
#if defined(_WIN32)
        if (remove(pending->path) != 0 && errno != ENOENT) {
            (void)remove(staged_path);
            return false;
        }
#endif
        if (rename(staged_path, pending->path) != 0) {
            (void)remove(staged_path);
            return false;
        }
    }
    if (!ok) (void)remove(staged_path);
    return ok;
}

static void cxx_module_pending_clear(CxxModulePendingArtifact* pending) {
    if (!pending) return;
    rcc_free(pending->bytes);
    memset(pending, 0, sizeof(*pending));
}

static void define_cxx_feature_test_macros(Preprocessor* pp) {
    int standard = g_cxx_standard;

    /* These values describe syntax and semantic paths that RCC++ actually
     * lowers.  They intentionally do not claim a complete hosted standard
     * library or an ABI outside the bounded RinOS profile. */
    pp_define(pp, "__cpp_attributes", "200809L");
    pp_define(pp, "__cpp_decltype", "200707L");
    pp_define(pp, "__cpp_lambdas", "200907L");
    pp_define(pp, "__cpp_static_assert", "200410L");
    pp_define(pp, "__cpp_constexpr",
              standard >= 20 ? "201907L" :
              standard >= 17 ? "201603L" :
              standard >= 14 ? "201304L" : "200704L");
    if (standard >= 14) {
        pp_define(pp, "__cpp_deprecated", "201309L");
        pp_define(pp, "__cpp_init_captures", "201304L");
        pp_define(pp, "__cpp_generic_lambdas",
                  standard >= 20 ? "201707L" : "201304L");
        pp_define(pp, "__cpp_variable_templates", "201304L");
    }
    if (standard >= 17) {
        pp_define(pp, "__cpp_deduction_guides", "201611L");
        pp_define(pp, "__cpp_fold_expressions", "201603L");
        pp_define(pp, "__cpp_nested_namespace_definitions", "201411L");
        pp_define(pp, "__cpp_nontype_template_args", "201411L");
        pp_define(pp, "__cpp_if_constexpr", "201606L");
        pp_define(pp, "__cpp_structured_bindings", "201606L");
        pp_define(pp, "__cpp_inline_variables", "201606L");
        pp_define(pp, "__cpp_nodiscard", "201603L");
        pp_define(pp, "__cpp_range_based_for", "201603L");
    }
    if (standard >= 20) {
        pp_define(pp, "__cpp_aggregate_paren_init", "201902L");
        pp_define(pp, "__cpp_impl_coroutine", "201902L");
        pp_define(pp, "__cpp_consteval", "201811L");
        pp_define(pp, "__cpp_constinit", "201907L");
        pp_define(pp, "__cpp_concepts", "201907L");
        pp_define(pp, "__cpp_char8_t", "201811L");
        pp_define(pp, "__cpp_using_enum", "201907L");
        pp_define(pp, "__cpp_designated_initializers", "201707L");
        pp_define(pp, "__cpp_conditional_explicit", "201806L");
        pp_define(pp, "__cpp_nodiscard", "201907L");
    }
}

static Preprocessor* cxx_preprocessor_new(char** argv) {
    Preprocessor* pp = pp_new();
    if (!pp) return NULL;
    pp->cxx_mode = true;
    pp->cxx_standard = g_cxx_standard;
    /* Keep the operator discoverable to #if defined(...) without letting the
     * ordinary macro expander decide its argument semantics. */
    pp_define(pp, "__has_cpp_attribute", "1");
    for (int index = 0; index < g_opts.include_count; ++index) {
        pp_add_include_path(pp, g_opts.include_paths[index]);
    }
    if (!g_opts.nostdinc) {
        char tool_include[RCC_MAX_PATH];
        char tool_bootstrap_include[RCC_MAX_PATH];
        char installed_include[RCC_MAX_PATH];
        pp_add_include_path(pp, ".");
        pp_add_include_path(pp, "include");
        pp_add_include_path(pp, "include/rcc");
        if (rcc_tool_relative_path(argv[0], "include/rcc", tool_include,
                                   sizeof(tool_include))) {
            pp_add_include_path(pp, tool_include);
        }
        if (rcc_tool_relative_path(argv[0], "bootstrap/include",
                                   tool_bootstrap_include,
                                   sizeof(tool_bootstrap_include))) {
            pp_add_include_path(pp, tool_bootstrap_include);
        }
        if (rcc_tool_relative_path(argv[0], "../include/rcc",
                                   installed_include,
                                   sizeof(installed_include))) {
            pp_add_include_path(pp, installed_include);
        }
        pp_add_include_path(pp, "/rinos/include");
    }
    pp_define(pp, "__cplusplus",
              g_cxx_standard >= 20 ? "202002L" :
              g_cxx_standard >= 17 ? "201703L" :
              g_cxx_standard >= 14 ? "201402L" : "201103L");
    pp_define(pp, "__RCC__", "1");
    pp_define(pp, "__RCXX__", "1");
    pp_define(pp, "__STDC_HOSTED__", g_opts.freestanding ? "0" : "1");
    define_cxx_feature_test_macros(pp);
    for (int index = 0; index < g_opts.define_count; ++index) {
        const char* definition = g_opts.defines[index];
        const char* equals = strchr(definition, '=');
        if (equals) {
            char name[256];
            size_t length = (size_t)(equals - definition);
            if (length >= sizeof(name)) length = sizeof(name) - 1u;
            memcpy(name, definition, length);
            name[length] = '\0';
            pp_define(pp, name, equals + 1);
        } else {
            pp_define(pp, definition, "1");
        }
    }
    for (int index = 0; index < g_opts.undef_count; ++index) {
        pp_undef(pp, g_opts.undefines[index]);
    }
    if (g_opts.freestanding) pp_define(pp, "__FREESTANDING__", "1");
    if (!pp_capture_module_import_baseline(pp)) {
        pp_free(pp);
        return NULL;
    }
    return pp;
}

static bool cxx_module_scan_batch_unit(char** argv, const char* input_path,
                                       CxxModuleBatchUnit* unit) {
    Preprocessor* pp = NULL;
    char* preprocessed = NULL;
    CxxModuleToken* tokens = NULL;
    size_t token_count = 0u;
    CxxModuleEvents events = {0};
    CxxModuleNameList dependencies = {0};
    CxxModuleNameList reexports = {0};
    CxxModuleBuffer exports = {0};
    char error[512] = {0};
    int errors_before = g_error_count;
    bool ok = false;
    if (!argv || !input_path || !unit) return false;
    memset(unit, 0, sizeof(*unit));
    if (!rcc_copy_path(unit->input_path, sizeof(unit->input_path), input_path)) {
        snprintf(error, sizeof(error), "input path is too long");
        goto done;
    }
    pp = cxx_preprocessor_new(argv);
    if (!pp) {
        snprintf(error, sizeof(error), "cannot allocate preprocessor state");
        goto done;
    }
    preprocessed = pp_process_file(pp, input_path);
    if (!preprocessed || g_error_count != errors_before) {
        snprintf(error, sizeof(error), "preprocessing failed");
        goto done;
    }
    if (!cxx_module_lex(preprocessed, &tokens, &token_count)) {
        snprintf(error, sizeof(error), "could not scan preprocessed source");
        goto done;
    }
    if (!cxx_module_find_unit_identity(preprocessed, tokens, token_count,
                                       unit->module_name,
                                       sizeof(unit->module_name),
                                       &unit->has_interface, error,
                                       sizeof(error)) ||
        !cxx_module_resolve_imports(
            preprocessed, tokens, token_count,
            unit->module_name[0] ? unit->module_name : NULL,
            unit->has_interface, NULL, &events, &dependencies, &reexports,
            &exports,
            error, sizeof(error))) {
        goto done;
    }
    unit->dependencies = dependencies;
    memset(&dependencies, 0, sizeof(dependencies));
    ok = true;
done:
    if (!ok) {
        fprintf(stderr, "rcc++: error: cannot scan module dependencies in '%s': %s\n",
                input_path, error[0] ? error : "module scan failed");
    }
    pp_free(pp);
    rcc_free(preprocessed);
    rcc_free(tokens);
    cxx_module_events_clear(&events);
    cxx_module_names_clear(&dependencies);
    cxx_module_names_clear(&reexports);
    rcc_free(exports.data);
    return ok;
}

static void cxx_module_batch_unit_clear(CxxModuleBatchUnit* unit) {
    if (!unit) return;
    cxx_module_names_clear(&unit->dependencies);
    memset(unit, 0, sizeof(*unit));
}

static bool cxx_module_batch_visit(CxxModuleBatchUnit* units,
                                   size_t unit_count, size_t index,
                                   unsigned char* states, size_t* order,
                                   size_t* order_count, char* error,
                                   size_t error_capacity) {
    if (states[index] == 2u) return true;
    if (states[index] == 1u) {
        snprintf(error, error_capacity,
                 "cyclic C++ module input dependency involving '%s'",
                 units[index].module_name[0] ? units[index].module_name
                                              : units[index].input_path);
        return false;
    }
    states[index] = 1u;
    for (size_t dependency_index = 0;
         dependency_index < units[index].dependencies.count;
         ++dependency_index) {
        const char* dependency =
            units[index].dependencies.items[dependency_index];
        for (size_t candidate = 0; candidate < unit_count; ++candidate) {
            if (units[candidate].has_interface &&
                strcmp(units[candidate].module_name, dependency) == 0 &&
                !cxx_module_batch_visit(units, unit_count, candidate,
                                        states, order, order_count, error,
                                        error_capacity)) {
                return false;
            }
        }
    }
    states[index] = 2u;
    order[(*order_count)++] = index;
    return true;
}

static bool cxx_module_order_batch_inputs(char** argv, size_t* order) {
    CxxModuleBatchUnit* units = NULL;
    unsigned char states[RCC_MAX_INPUTS] = {0};
    size_t order_count = 0u;
    char error[512] = {0};
    bool ok = false;
    if (!argv || !order || g_opts.input_count <= 0 ||
        g_opts.input_count > RCC_MAX_INPUTS) return false;
    for (int index = 0; index < g_opts.input_count; ++index) {
        order[index] = (size_t)index;
    }
    if (g_cxx_standard < 20 || g_opts.input_count < 2) return true;
    units = rcc_alloc(sizeof(*units) * (size_t)g_opts.input_count);
    if (!units) {
        fprintf(stderr, "rcc++: error: cannot allocate module input graph\n");
        return false;
    }
    memset(units, 0, sizeof(*units) * (size_t)g_opts.input_count);
    for (int index = 0; index < g_opts.input_count; ++index) {
        if (!cxx_module_scan_batch_unit(argv, g_opts.input_files[index],
                                        &units[index])) goto done;
        if (!units[index].has_interface) continue;
        for (int previous = 0; previous < index; ++previous) {
            if (units[previous].has_interface &&
                strcmp(units[previous].module_name,
                       units[index].module_name) == 0) {
                snprintf(error, sizeof(error),
                         "multiple input files provide module interface '%s'",
                         units[index].module_name);
                fprintf(stderr, "rcc++: error: %s\n", error);
                goto done;
            }
        }
    }
    for (int index = 0; index < g_opts.input_count; ++index) {
        if (!cxx_module_batch_visit(units, (size_t)g_opts.input_count,
                                    (size_t)index, states, order,
                                    &order_count, error, sizeof(error))) {
            fprintf(stderr, "rcc++: error: %s\n", error);
            goto done;
        }
    }
    ok = true;
done:
    for (int index = 0; index < g_opts.input_count; ++index) {
        cxx_module_batch_unit_clear(&units[index]);
    }
    rcc_free(units);
    return ok;
}

/* Print usage for rcc++ */
static void print_usage_cxx(void) {
    printf("RCC++ - RinOS C++ Compiler v%d.%d.%d\n",
           RCC_VERSION_MAJOR, RCC_VERSION_MINOR, RCC_VERSION_PATCH);
    printf("\n");
    printf("Usage: rcc++ [options] <input.cpp> [more-input.cpp ...]\n");
    printf("\n");
    printf("Options:\n");
    printf("  -o <file>       Output file name\n");
    printf("  -c              Compile to .ro v2 object\n");
    printf("  -E              Preprocess only\n");
    printf("  -shared         Create shared library (.rll)\n");
    printf("  -driver         Create driver (.drv)\n");
    printf("  -m32            Generate 32-bit code (default)\n");
    printf("  -m64            Generate 64-bit code\n");
    printf("  -msse/-mno-sse  Enable/disable SSE intrinsics (default: enabled)\n");
    printf("  -msse2/-mno-sse2  Enable/disable SSE2 intrinsics (default: enabled)\n");
    printf("  --target <triple>  i686-unknown-rinos or x86_64-unknown-rinos\n");
    printf("  --manifest <file>  RIN-BUILD-MANIFEST 1 build contract\n");
    printf("  --rinsign/--sign-key/--public-key  Required final v3 signing inputs\n");
    printf("  --sign-profile <p>  Build profile: debug or release\n");
    printf("  -O<level>       Optimization level (0-3)\n");
    printf("  -std=c++<ver>   C++ standard (11, 14, 17, 20)\n");
    printf("  --itanium-abi=gnu|clang18  Select GNU or Clang 18 NTTP mangling\n");
    printf("  -g              Generate debug info\n");
    printf("  -S              Output assembly\n");
    printf("  -fsyntax-only   Parse and check without generating output\n");
    printf("  -I/-D/-U        Include path and macro controls\n");
    printf("  -nostdinc       Don't search standard include paths\n");
    printf("  -MMD/-MF <file> Emit user-header dependencies\n");
    printf("  -Wall/-Werror   Warning controls\n");
    printf("  -ffreestanding  Freestanding environment\n");
    printf("  -fPIC/-fpic     Position-independent code and data references\n");
    printf("  -fPIE/-fpie     Position-independent executable code and data references\n");
    printf("  -frounding-math  Honor dynamic floating-point rounding modes\n");
    printf("  --dynamic-tls/-fdynamic-tls  Use RinOS DTV/__tls_get_addr TLS model\n");
    printf("  -fverified-backend  Use typed-SSA x86 backend when supported\n");
    printf("  -v              Verbose output\n");
    printf("  -h, --help      Show this help\n");
    printf("  --version       Show version\n");
    printf("\n");
    printf("Output formats:\n");
    printf("  .rin            RinOS executable (default)\n");
    printf("  .rll            RinOS shared library\n");
    printf("  .drv            RinOS driver\n");
}

/* Parse C++ specific options */
static int parse_cxx_args(int argc, char** argv) {
    /* Default options */
    g_opts.output_format = OUTPUT_RIN;
    g_opts.target_arch = ARCH_X86;
    g_opts.opt_level = 0;
    g_opts.sse_enabled = true;
    g_opts.sse2_enabled = true;
    g_opts.cxx_itanium_abi = RCC_CXX_ITANIUM_ABI_GNU;
    g_opts.input_count = 0;
    g_opts.syntax_only = false;

    static struct option long_options[] = {
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 'V'},
        {"shared", no_argument, 0, 1},
        {"driver", no_argument, 0, 2},
        {"target", required_argument, 0, 3},
        {"std", required_argument, 0, 4},
        {"rinsign", required_argument, 0, 5},
        {"sign-key", required_argument, 0, 6},
        {"public-key", required_argument, 0, 7},
        {"python", required_argument, 0, 8},
        {"emit-unsigned-v3", no_argument, 0, 9},
        {"MMD", no_argument, 0, 10},
        {"MF", required_argument, 0, 11},
        {"nostdinc", no_argument, 0, 12},
        {"ffreestanding", no_argument, 0, 13},
        {"pedantic", no_argument, 0, 14},
        {"manifest", required_argument, 0, 15},
        {"sign-profile", required_argument, 0, 16},
        {"verified-backend", no_argument, 0, 17},
        {"fverified-backend", no_argument, 0, 17},
        {"fPIC", no_argument, 0, 18},
        {"fpic", no_argument, 0, 18},
        {"fPIE", no_argument, 0, 19},
        {"fpie", no_argument, 0, 19},
        {"fno-PIC", no_argument, 0, 20},
        {"fno-pic", no_argument, 0, 20},
        {"fno-PIE", no_argument, 0, 21},
        {"fno-pie", no_argument, 0, 21},
        {"dynamic-tls", no_argument, 0, 22},
        {"fdynamic-tls", no_argument, 0, 22},
        {"frounding-math", no_argument, 0, 23},
        {"fno-rounding-math", no_argument, 0, 24},
        {"itanium-abi", required_argument, 0, 25},
        {"fsyntax-only", no_argument, 0, 26},
        {0, 0, 0, 0}
    };

    int opt;
    while ((opt = getopt_long_only(argc, argv, "co:O:m:gSEvhwW:I:D:U:", long_options, NULL)) != -1) {
        switch (opt) {
            case 'c':
                g_opts.output_format = OUTPUT_OBJ;
                g_opts.output_format_explicit = true;
                break;
            case 'o':
                if (!rcc_copy_path(g_opts.output_file,
                                   sizeof(g_opts.output_file), optarg)) {
                    fprintf(stderr, "rcc++: error: output path is too long (maximum %u bytes)\n",
                            (unsigned)(sizeof(g_opts.output_file) - 1u));
                    return -1;
                }
                break;
            case 'O':
                if (!rcc_parse_optimization_level(
                        optarg, &g_opts.opt_level)) {
                    fprintf(stderr,
                            "rcc++: error: invalid optimization level "
                            "'-O%s'; expected -O0 through -O3\n", optarg);
                    return -1;
                }
                break;
            case 'm':
                if (strcmp(optarg, "32") == 0) {
                    if (g_opts.target_explicit && g_opts.target_arch != ARCH_X86) {
                        fprintf(stderr, "rcc++: error: conflicting target selections\n");
                        return -1;
                    }
                    g_opts.target_arch = ARCH_X86;
                    g_opts.target_explicit = true;
                } else if (strcmp(optarg, "64") == 0) {
                    if (g_opts.target_explicit && g_opts.target_arch != ARCH_X64) {
                        fprintf(stderr, "rcc++: error: conflicting target selections\n");
                        return -1;
                    }
                    g_opts.target_arch = ARCH_X64;
                    g_opts.target_explicit = true;
                } else if (strcmp(optarg, "sse") == 0) {
                    g_opts.sse_enabled = true;
                } else if (strcmp(optarg, "no-sse") == 0) {
                    g_opts.sse_enabled = false;
                } else if (strcmp(optarg, "sse2") == 0) {
                    g_opts.sse2_enabled = true;
                } else if (strcmp(optarg, "no-sse2") == 0) {
                    g_opts.sse2_enabled = false;
                } else {
                    rcc_fatal("unknown architecture: -m%s", optarg);
                }
                break;
            case 'g':
                g_opts.debug_info = true;
                break;
            case 'S':
                g_opts.output_format = OUTPUT_ASM;
                g_opts.output_format_explicit = true;
                break;
            case 'E':
                g_opts.preprocess_only = true;
                break;
            case 'v':
                g_opts.verbose = true;
                break;
            case 'W':
                if (strcmp(optarg, "error") == 0) {
                    g_opts.warnings_as_errors = true;
                } else if (strcmp(optarg, "all") == 0) {
                    g_opts.wall = true;
                } else {
                    fprintf(stderr, "rcc++: error: unsupported warning option: -W%s\n",
                            optarg);
                    return -1;
                }
                break;
            case 'w':
                g_opts.wall = false;
                break;
            case 'I':
                if (g_opts.include_count >= RCC_MAX_INCLUDES) {
                    fprintf(stderr, "rcc++: error: too many include paths\n");
                    return -1;
                }
                g_opts.include_paths[g_opts.include_count++] = optarg;
                break;
            case 'D':
                if (g_opts.define_count >= RCC_MAX_DEFINES) {
                    fprintf(stderr, "rcc++: error: too many macro definitions\n");
                    return -1;
                }
                g_opts.defines[g_opts.define_count++] = optarg;
                break;
            case 'U':
                if (g_opts.undef_count >= RCC_MAX_DEFINES) {
                    fprintf(stderr, "rcc++: error: too many macro undefinitions\n");
                    return -1;
                }
                g_opts.undefines[g_opts.undef_count++] = optarg;
                break;
            case 'h':
                print_usage_cxx();
                exit(0);
            case 'V':
                printf("rcc++ %d.%d.%d\n",
                       RCC_VERSION_MAJOR, RCC_VERSION_MINOR, RCC_VERSION_PATCH);
                exit(0);
            case 1:  /* --shared */
                g_opts.output_format = OUTPUT_RLL;
                g_opts.output_format_explicit = true;
                break;
            case 2:  /* --driver */
                g_opts.output_format = OUTPUT_DRV;
                g_opts.output_format_explicit = true;
                break;
            case 3: { /* --target */
                TargetArch target_arch;
                if (!rcc_parse_target_triple(optarg, &target_arch)) {
                    fprintf(stderr, "rcc++: error: unsupported target triple: %s\n", optarg);
                    return -1;
                }
                if (g_opts.target_explicit && g_opts.target_arch != target_arch) {
                    fprintf(stderr, "rcc++: error: conflicting target selections\n");
                    return -1;
                }
                g_opts.target_arch = target_arch;
                g_opts.target_explicit = true;
                break;
            }
            case 4: /* --std=c++XX, also accepts the conventional -std form. */
                if (strncmp(optarg, "c++", 3) != 0) {
                    fprintf(stderr, "rcc++: error: unsupported language standard: %s\n", optarg);
                    return -1;
                }
                g_cxx_standard = atoi(optarg + 3);
                if (g_cxx_standard != 11 && g_cxx_standard != 14 &&
                    g_cxx_standard != 17 && g_cxx_standard != 20) {
                    fprintf(stderr, "rcc++: error: unsupported C++ standard: %s\n", optarg);
                    return -1;
                }
                break;
            case 5: g_opts.rinsign_path = optarg; break;
            case 6: g_opts.sign_key = optarg; break;
            case 7: g_opts.public_key = optarg; break;
            case 8: g_opts.python_path = optarg; break;
            case 9: g_opts.emit_unsigned_v3 = true; break;
            case 10: g_opts.emit_dependencies = true; break;
            case 11:
                if (!rcc_copy_path(g_opts.dependency_file,
                                   sizeof(g_opts.dependency_file), optarg)) {
                    fprintf(stderr, "rcc++: error: dependency path is too long (maximum %u bytes)\n",
                            (unsigned)(sizeof(g_opts.dependency_file) - 1u));
                    return -1;
                }
                break;
            case 12: g_opts.nostdinc = true; break;
            case 13: g_opts.freestanding = true; break;
            case 14: g_opts.pedantic = true; break;
            case 15: g_opts.manifest_path = optarg; break;
            case 16:
                if (!rcc_parse_signing_profile(optarg,
                                               &g_opts.signing_profile)) {
                    fprintf(stderr, "rcc++: error: signing profile must be debug or release\n");
                    return -1;
                }
                g_opts.signing_profile_explicit = true;
                break;
            case 17:
                g_opts.verified_backend = true;
                break;
            case 18:
                g_opts.pic = true;
                break;
            case 19:
                g_opts.pie = true;
                break;
            case 20:
                g_opts.pic = false;
                break;
            case 21:
                g_opts.pie = false;
                break;
            case 22:
                g_opts.dynamic_tls = true;
                break;
            case 23:
                g_opts.frounding_math = true;
                break;
            case 24:
                g_opts.frounding_math = false;
                break;
            case 25:
                if (strcmp(optarg, "gnu") == 0) {
                    g_opts.cxx_itanium_abi = RCC_CXX_ITANIUM_ABI_GNU;
                } else if (strcmp(optarg, "clang18") == 0) {
                    g_opts.cxx_itanium_abi = RCC_CXX_ITANIUM_ABI_CLANG18;
                } else {
                    fprintf(stderr,
                            "rcc++: error: unsupported Itanium ABI mode '%s'; "
                            "expected gnu or clang18\n", optarg);
                    return -1;
                }
                break;
            case 26:
                g_opts.syntax_only = true;
                break;
            default:
                return -1;
        }
    }

    /* Get input files.  Multiple inputs are independent compile jobs for
     * -c/-S/-E; final image linking remains the responsibility of rld. */
    if (optind >= argc) {
        fprintf(stderr, "rcc++: error: no input file\n");
        return -1;
    }
    for (int index = optind; index < argc; ++index) {
        if (g_opts.input_count >= RCC_MAX_INPUTS) {
            fprintf(stderr,
                    "rcc++: error: too many input files (maximum %d)\n",
                    RCC_MAX_INPUTS);
            return -1;
        }
        g_opts.input_files[g_opts.input_count++] = argv[index];
        if (g_opts.input_count == 1 &&
            !rcc_copy_path(g_opts.input_file, sizeof(g_opts.input_file),
                           argv[index])) {
            fprintf(stderr,
                    "rcc++: error: input path is too long (maximum %u bytes)\n",
                    (unsigned)(sizeof(g_opts.input_file) - 1u));
            return -1;
        }
    }

    if (g_opts.manifest_path) {
        RccBuildManifest manifest;
        char error[RCC_BUILD_MANIFEST_ERROR_MAX];
        if (!rcc_manifest_load(g_opts.manifest_path, &manifest,
                               error, sizeof(error)) ||
            !rcc_manifest_apply_compiler(&manifest, &g_opts,
                                         error, sizeof(error))) {
            fprintf(stderr, "rcc++: error: %s\n", error);
            return -1;
        }
    }
    if (g_opts.input_count > 1) {
        if (g_opts.output_file[0] != '\0') {
            fprintf(stderr,
                    "rcc++: error: -o cannot name one output for multiple input files\n");
            return -1;
        }
        if (!g_opts.preprocess_only && !g_opts.syntax_only &&
            g_opts.output_format != OUTPUT_OBJ &&
            g_opts.output_format != OUTPUT_ASM) {
            fprintf(stderr,
                    "rcc++: error: multiple input files require -c, -S, or -E\n");
            return -1;
        }
        if (g_opts.emit_dependencies && g_opts.dependency_file[0] != '\0') {
            fprintf(stderr,
                    "rcc++: error: -MF cannot name one dependency file for multiple input files\n");
            return -1;
        }
    }

    if (!rcc_validate_signing_options(
            "rcc++", !g_opts.preprocess_only && !g_opts.syntax_only &&
                     (g_opts.output_format == OUTPUT_RIN ||
                      g_opts.output_format == OUTPUT_RLL ||
                      g_opts.output_format == OUTPUT_DRV))) {
        return -1;
    }
    if (g_opts.verified_backend && !g_opts.preprocess_only &&
        !g_opts.syntax_only &&
        g_opts.output_format != OUTPUT_OBJ) {
        fprintf(stderr,
                "rcc++: error: -fverified-backend currently requires -c\n");
        return -1;
    }
    /* Default output file */
    if (!g_opts.syntax_only && g_opts.input_count == 1 &&
        g_opts.output_file[0] == '\0') {
        const char* ext;
        switch (g_opts.output_format) {
            case OUTPUT_RIN: ext = ".rin"; break;
            case OUTPUT_RLL: ext = ".rll"; break;
            case OUTPUT_DRV: ext = ".drv"; break;
            case OUTPUT_ASM: ext = ".s"; break;
            case OUTPUT_OBJ: ext = ".ro"; break;
            default: ext = ".out"; break;
        }

        if (!rcc_derive_output_path(g_opts.input_file, ext,
                                    g_opts.output_file,
                                    sizeof(g_opts.output_file))) {
            fprintf(stderr, "rcc++: error: derived output path is too long (maximum %u bytes)\n",
                    (unsigned)(sizeof(g_opts.output_file) - 1u));
            return -1;
        }
    }

    /* Preserve the selected source standard for relocatable debug metadata.
     * The parser keeps this in g_cxx_standard; the emitter only sees the
     * common compiler options, so copy it after all command-line/manifest
     * validation and before any translation unit is compiled. */
    g_opts.cxx_standard = g_cxx_standard;
    return 0;
}

/* C++ main function */
static int compile_current_input(char** argv) {
    CxxModulePendingArtifact module_pending = {0};
    type_configure_target(g_opts.target_arch);

    /* Initialize C++ subsystem */
    cxx_init();

    if (g_opts.verbose) {
        printf("Input:  %s\n", g_opts.input_file);
        printf("Output: %s\n", g_opts.output_file);
        printf("Format: %s\n",
               g_opts.output_format == OUTPUT_RIN ? ".rin" :
               g_opts.output_format == OUTPUT_RLL ? ".rll" :
               g_opts.output_format == OUTPUT_DRV ? ".drv" : ".s");
        printf("Target: %s\n", rcc_target_triple(g_opts.target_arch));
        printf("C++:    C++%d\n", g_cxx_standard);
    }

    /* Phase 0: Preprocessing */
    if (g_opts.verbose) {
        printf("Preprocessing...\n");
    }
    Preprocessor* pp = cxx_preprocessor_new(argv);
    if (!pp) {
        fprintf(stderr, "rcc++: error: cannot allocate preprocessor state\n");
        return 1;
    }

    char* pp_source = pp_process_file(pp, g_opts.input_file);
    if (!pp_source || g_error_count > 0) {
        fprintf(stderr, "rcc++: %d error(s) in preprocessing\n", g_error_count);
        rcc_free(pp_source);
        pp_free(pp);
        return 1;
    }
    if (g_opts.emit_dependencies) {
        if (g_opts.dependency_file[0] == '\0') {
            if (!rcc_derive_output_path(g_opts.output_file, ".d",
                                        g_opts.dependency_file,
                                        sizeof(g_opts.dependency_file))) {
                fprintf(stderr, "rcc++: error: derived dependency path is too long (maximum %u bytes)\n",
                        (unsigned)(sizeof(g_opts.dependency_file) - 1u));
                rcc_free(pp_source);
                pp_free(pp);
                return 1;
            }
        }
        if (!pp_write_dependencies(pp, g_opts.output_file, g_opts.input_file,
                                   g_opts.dependency_file)) {
            fprintf(stderr, "rcc++: error: cannot write dependency file: %s\n",
                    g_opts.dependency_file);
            rcc_free(pp_source);
            pp_free(pp);
            return 1;
        }
    }
    if (g_opts.preprocess_only) {
        printf("%s", pp_source);
        rcc_free(pp_source);
        pp_free(pp);
        return 0;
    }

    if (g_cxx_standard >= 20) {
        CxxModuleLoadContext module_context = {0};
        char* module_source = NULL;
        if (!cxx_module_prepare(pp_source, pp, g_opts.input_file,
                                &module_source, &module_pending,
                                &module_context, argv)) {
            rcc_free(pp_source);
            pp_free(pp);
            cxx_module_pending_clear(&module_pending);
            return 1;
        }
        rcc_free(pp_source);
        pp_source = module_source;
        if (g_opts.emit_dependencies &&
            !pp_write_dependencies(pp, g_opts.output_file, g_opts.input_file,
                                   g_opts.dependency_file)) {
            fprintf(stderr, "rcc++: error: cannot update module dependencies: %s\n",
                    g_opts.dependency_file);
            rcc_free(pp_source);
            pp_free(pp);
            cxx_module_pending_clear(&module_pending);
            return 1;
        }
    }

    /* Phase 1: Lexical analysis */
    rcc_lexer_set_cxx_mode(true);
    rcc_lexer_set_cxx_standard(g_cxx_standard);
    if (g_opts.verbose) {
        printf("Lexing...\n");
    }
    TokenList* tokens = rcc_lex_string(pp_source, g_opts.input_file);
    if (g_error_count > 0) {
        fprintf(stderr, "rcc++: %d error(s) in lexical analysis\n", g_error_count);
        tokenlist_free(tokens);
        rcc_free(pp_source);
        pp_free(pp);
        cxx_module_pending_clear(&module_pending);
        return 1;
    }

    if (g_opts.verbose) {
        printf("Tokens: %d\n", tokens->count);
    }

    /* Phase 2: Parsing */
    if (g_opts.verbose) {
        printf("Parsing (C++ mode)...\n");
    }
    rcc_parser_set_cxx_standard(g_cxx_standard);
    AST* ast = rcc_parse_cxx(tokens);
    if (g_error_count > 0) {
        fprintf(stderr, "rcc++: %d error(s) in parsing\n", g_error_count);
        tokenlist_free(tokens);
        rcc_free(pp_source);
        pp_free(pp);
        cxx_module_pending_clear(&module_pending);
        return 1;
    }

    /* Count declarations */
    int decl_count = 0;
    for (DeclList* d = ast->decls; d; d = d->next) {
        decl_count++;
    }

    if (g_opts.verbose) {
        printf("AST: %d top-level declaration(s)\n", decl_count);
    }

    /* Phase 3: Semantic analysis */
    if (g_opts.verbose) {
        printf("Semantic analysis...\n");
    }
    if (!rcc_sema(ast)) {
        fprintf(stderr, "rcc++: %d error(s) in semantic analysis\n", g_error_count);
        tokenlist_free(tokens);
        rcc_free(pp_source);
        pp_free(pp);
        cxx_module_pending_clear(&module_pending);
        return 1;
    }
    if (g_opts.output_format == OUTPUT_DRV &&
        !rcc_validate_driver_policy(ast)) {
        fprintf(stderr, "rcc++: driver policy validation failed\n");
        tokenlist_free(tokens);
        rcc_free(pp_source);
        pp_free(pp);
        cxx_module_pending_clear(&module_pending);
        return 1;
    }
    if (g_opts.syntax_only) {
        if (g_opts.verbose) {
            printf("Syntax-only analysis completed\n");
        }
        tokenlist_free(tokens);
        rcc_free(pp_source);
        pp_free(pp);
        cxx_module_pending_clear(&module_pending);
        return 0;
    }
    if (g_opts.opt_level > 0) {
        if (g_opts.verbose) printf("Optimization (-O%d)...\n", g_opts.opt_level);
        rcc_optimize(ast);
    }

    /* Phase 4: Code generation */
    if (g_opts.verbose) {
        printf("Code generation (%s)...\n",
               g_opts.target_arch == ARCH_X64 ? "x86-64" : "x86-32");
    }
    bool defer_legacy_codegen = g_opts.output_format == OUTPUT_OBJ &&
        g_opts.verified_backend;
    Module* mod = NULL;
    if (!defer_legacy_codegen) {
        if (g_opts.target_arch == ARCH_X64) {
            mod = rcc_codegen64(ast);
        } else {
            mod = rcc_codegen(ast);
        }
        if (!mod || g_error_count > 0) {
            fprintf(stderr,
                    "rcc++: code generation failed with %d error(s)\n",
                    g_error_count);
            if (mod) codegen_free(mod);
            tokenlist_free(tokens);
            rcc_free(pp_source);
            pp_free(pp);
            cxx_module_pending_clear(&module_pending);
            return 1;
        }
    }

    if (g_opts.verbose && mod) {
        printf("Generated: %lu bytes code, %lu bytes data\n",
               (unsigned long)mod->code.size, (unsigned long)mod->data.size);
    }

    /* Phase 5: Output */
    if (g_opts.verbose) {
        printf("Writing output...\n");
    }

    bool emit_ok = false;
    bool final_artifact = g_opts.output_format == OUTPUT_RIN ||
                          g_opts.output_format == OUTPUT_RLL ||
                          g_opts.output_format == OUTPUT_DRV;
    char unsigned_path[RCC_MAX_PATH + 64];
    const char* emit_path = g_opts.output_file;
    if (final_artifact && !g_opts.emit_unsigned_v3) {
        if (!rcc_create_signing_temp(g_opts.output_file, "rcc-unsigned",
                                     unsigned_path, sizeof(unsigned_path))) {
            perror("rcc++: cannot create unsigned staging file");
            if (mod) codegen_free(mod);
            tokenlist_free(tokens);
            rcc_free(pp_source);
            pp_free(pp);
            cxx_module_pending_clear(&module_pending);
            return 1;
        }
        emit_path = unsigned_path;
    }
    switch (g_opts.output_format) {
        case OUTPUT_RIN:
            emit_ok = rcc_emit(mod, emit_path);
            break;
        case OUTPUT_RLL:
            emit_ok = rcc_emit_rll(mod, ast, emit_path);
            break;
        case OUTPUT_DRV:
            emit_ok = rcc_emit_drv(mod, ast, emit_path);
            break;
        case OUTPUT_OBJ:
            if (g_opts.verified_backend) {
                char reason[256];
                size_t verified_functions = 0u;
                RccVerifiedObjectStatus status = rcc_emit_verified_object(
                    ast, g_opts.input_file, emit_path,
                    &verified_functions, reason, sizeof(reason));
                if (status == RCC_VERIFIED_OBJECT_EMITTED) {
                    emit_ok = true;
                    if (g_opts.verbose) {
                        printf("Verified backend: %lu function(s) emitted\n",
                               (unsigned long)verified_functions);
                    }
                } else if (status == RCC_VERIFIED_OBJECT_FALLBACK) {
                    if (g_opts.verbose) {
                        printf("Verified backend fallback: %s\n", reason);
                    }
                    if (!mod) {
                        if (g_opts.target_arch == ARCH_X64) {
                            mod = rcc_codegen64(ast);
                        } else {
                            mod = rcc_codegen(ast);
                        }
                    }
                    if (!mod || g_error_count > 0) {
                        fprintf(stderr,
                                "rcc++: legacy fallback code generation failed with %d error(s)\n",
                                g_error_count);
                    } else {
                        emit_ok = rcc_emit_obj(mod, emit_path);
                    }
                } else {
                    fprintf(stderr,
                            "rcc++: verified backend failed: %s\n", reason);
                }
            } else {
                emit_ok = rcc_emit_obj(mod, emit_path);
            }
            break;
        case OUTPUT_ASM:
            emit_ok = rcc_emit_asm(mod, emit_path);
            break;
        default:
            fprintf(stderr, "rcc++: unsupported output format\n");
            break;
    }
    if (final_artifact && !g_opts.emit_unsigned_v3) {
        if (emit_ok) emit_ok = rcc_run_rinsign(emit_path, g_opts.output_file);
        remove(emit_path);
    }

    if (emit_ok && !cxx_module_publish(&module_pending)) {
        fprintf(stderr, "rcc++: failed to publish C++ module interface '%s'\n",
                module_pending.path);
        emit_ok = false;
    }

    if (!emit_ok) {
        fprintf(stderr, "rcc++: failed to write output\n");
        if (mod) codegen_free(mod);
        tokenlist_free(tokens);
        rcc_free(pp_source);
        pp_free(pp);
        cxx_module_pending_clear(&module_pending);
        return 1;
    }

    const char* fmt_name =
        g_opts.output_format == OUTPUT_RIN ? ".rin" :
        g_opts.output_format == OUTPUT_RLL ? ".rll" :
        g_opts.output_format == OUTPUT_DRV ? ".drv" :
        g_opts.output_format == OUTPUT_OBJ ? ".ro" :
        g_opts.output_format == OUTPUT_ASM ? ".s" : "?";

    printf("rcc++: compiled '%s' -> '%s' (%s, C++%d)\n",
           g_opts.input_file, g_opts.output_file, fmt_name, g_cxx_standard);
    if (mod) {
        printf("       %d tokens, %d declarations, %lu bytes\n",
               tokens->count, decl_count,
               (unsigned long)(mod->code.size + mod->data.size + 64));
    } else {
        printf("       %d tokens, %d declarations, verified object\n",
               tokens->count, decl_count);
    }

    if (mod) codegen_free(mod);
    tokenlist_free(tokens);
    rcc_free(pp_source);
    pp_free(pp);
    cxx_module_pending_clear(&module_pending);
    return 0;
}

int main(int argc, char** argv) {
    const char* extension;
    size_t input_order[RCC_MAX_INPUTS];
    g_opts.cxx_mode = true;
    if (argc < 2) {
        print_usage_cxx();
        return 1;
    }
    if (parse_cxx_args(argc, argv) < 0) return 1;
    if (g_opts.input_count == 1) return compile_current_input(argv);
    if (!cxx_module_order_batch_inputs(argv, input_order)) return 1;

    for (int position = 0; position < g_opts.input_count; ++position) {
        int index = (int)input_order[position];
        if (!rcc_copy_path(g_opts.input_file, sizeof(g_opts.input_file),
                           g_opts.input_files[index])) {
            fprintf(stderr,
                    "rcc++: error: input path is too long (maximum %u bytes)\n",
                    (unsigned)(sizeof(g_opts.input_file) - 1u));
            return 1;
        }
        g_opts.output_file[0] = '\0';
        if (g_opts.output_format == OUTPUT_OBJ) extension = ".ro";
        else if (g_opts.output_format == OUTPUT_ASM) extension = ".s";
        else extension = ".out";
        if (!g_opts.preprocess_only &&
            !rcc_derive_output_path(g_opts.input_file, extension,
                                    g_opts.output_file,
                                    sizeof(g_opts.output_file))) {
            fprintf(stderr,
                    "rcc++: error: derived output path is too long (maximum %u bytes)\n",
                    (unsigned)(sizeof(g_opts.output_file) - 1u));
            return 1;
        }
        g_opts.dependency_file[0] = '\0';
        if (compile_current_input(argv) != 0) return 1;
    }
    return 0;
}
