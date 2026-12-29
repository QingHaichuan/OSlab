/* 实验十一选做（指导书第 287、289 页）。这个 main 运行在用户态。 */
#include "oslab/app.h"

int main(int argc, char **argv)
{
    /* argv[0] 是 myapp，只接收一个待保存的单词。 */
    if (argc != 2) {
        oslab_write_text("usage: myapp WORD\n");
        return 2;
    }

    static const char name[] = "notes";
    const uint64_t name_len = sizeof name - 1;
    int64_t rc = oslab_sys_file_create(name, name_len);
    /* 已有便签归原作者所有。创建失败时绝不调用覆盖写。 */
    if (rc != 0) {
        oslab_write_text(rc == -OSLAB_EEXIST ? "notes exists\n" : "create failed\n");
        return 1;
    }

    /* 只写单词的实际字节，提示语的换行和字符串终止符都不属于正文。 */
    const char *word = argv[1];
    if (oslab_sys_file_write(name, name_len, word, oslab_strlen(word)) != 0) {
        oslab_write_text("write failed\n");
        return 1;
    }
    return oslab_write_text("saved notes\n") ? 0 : 1;
}
