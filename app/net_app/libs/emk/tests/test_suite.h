#ifndef EMK_TEST_SUITE_H
#define EMK_TEST_SUITE_H

#include <stddef.h>

typedef struct test_case_result {
    const char *id;
    const char *title;
    const char *apis;
    int passed;
    int checks;
    int fails;
    int elapsed_ms;
    char detail[160];
} test_case_result;

#define EMK_TEST_MAX_CASES 16

int test_suite_count(void);
const char *test_suite_id(int index);
const char *test_suite_title(int index);
const char *test_suite_apis(int index);

/* case_id 为 NULL 或 "all" 时跑全部用例；返回失败用例个数（0 表示全部通过）。 */
int test_suite_run(const char *case_id, test_case_result *results, int max_results, int *out_count);

/* 命令行自测入口，打印结果并返回进程退出码。 */
int test_suite_cli(const char *case_id);

#endif
