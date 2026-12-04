/* A program built against an installed EasyC: it includes only <easyc.h>
 * and links the library found by find_package or pkg-config. */
#include <easyc.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    static const char src[] =
        "export int add(int a, int b) { return a + b; }\n";
    ec_State *S = ec_new(NULL);
    ec_Module *m;
    long long sum;
    if (S == NULL)
        return 1;
    if (ec_load(S, "consumer.ec", src, strlen(src), &m) != EC_OK
        || ec_push_int(S, 40) != EC_OK || ec_push_int(S, 2) != EC_OK
        || ec_call(S, m, "add", 2) != EC_OK) {
        fprintf(stderr, "easyc call failed\n");
        ec_free(S);
        return 1;
    }
    sum = (long long)ec_to_int(S, -1);
    printf("easyc %s: add(40, 2) = %lld\n", ec_version(), sum);
    ec_free(S);
    return sum == 42 ? 0 : 1;
}
