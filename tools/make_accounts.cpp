// Prints test accounts: ./make_accounts 200 > accounts.txt
// The tokens are easy to guess, so use these only for testing.
#include <cstdio>
#include <cstdlib>

#include "../engine/types.h"

int main(int argc, char** argv) {
    int n = argc > 1 ? atoi(argv[1]) : 200;
    printf("# user token cash-in-paise shares-of-each-stock\n");
    for (int i = 1; i <= n; i++) {
        printf("%d token-%d 1000000000", i, i);  // Rs 1 crore
        for (int s = 0; s < STOCKS; s++) printf(" 100000");
        printf("\n");
    }
}
