// Standalone C program linked against helper.o by build.ess.

#include <stdio.h>

extern int helper_add(int a, int b);

int main(void)
{
    printf("c_app: %d\n", helper_add(3, 4));
    return 0;
}
